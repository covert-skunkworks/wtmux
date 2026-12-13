//  Description:
//
//		menu.c -- per-client overlays: menus (including the shell chooser),
//		the command prompt, confirm-before, choose-tree, display-panes,
//		output views and the clock.
//
//		Commands chosen in an overlay run after the overlay is closed, so a
//		command that opens another overlay (a prompt opening a menu, say)
//		does not have the new one freed underneath it.
//
//		The big digits used by the clock and display-panes are tmux's 5x5
//		block font, drawn as coloured blanks so they look the same in any
//		console font.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cmd.h"
#include "copy.h"
#include "format.h"
#include "menu.h"
#include "options.h"
#include "render.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define MENU_HISTORY  100

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

// 5x5 block font: digits, then ':', 'A', 'P', 'M'.
static const char *menu_font[14][5] =
{
	{ "xxxxx", "x   x", "x   x", "x   x", "xxxxx" },
	{ "    x", "    x", "    x", "    x", "    x" },
	{ "xxxxx", "    x", "xxxxx", "x    ", "xxxxx" },
	{ "xxxxx", "    x", "xxxxx", "    x", "xxxxx" },
	{ "x   x", "x   x", "xxxxx", "    x", "    x" },
	{ "xxxxx", "x    ", "xxxxx", "    x", "xxxxx" },
	{ "xxxxx", "x    ", "xxxxx", "x   x", "xxxxx" },
	{ "xxxxx", "    x", "    x", "    x", "    x" },
	{ "xxxxx", "x   x", "xxxxx", "x   x", "xxxxx" },
	{ "xxxxx", "x   x", "xxxxx", "    x", "xxxxx" },
	{ "     ", "  x  ", "     ", "  x  ", "     " },
	{ "xxxxx", "x   x", "xxxxx", "x   x", "x   x" },
	{ "xxxxx", "x   x", "xxxxx", "x    ", "x    " },
	{ "x   x", "xx xx", "x x x", "x   x", "x   x" },
};

static char *menu_history[MENU_HISTORY];
static int   menu_nhistory;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static menu_overlay *menu_new( wt_client *c, int type );
static void menu_run( wt_client *c, const char *cmd );
static void menu_box( const wt_client *c, const menu_overlay *m, int *x, int *y, int *w, int *h );
static void menu_move( menu_overlay *m, int dir );
static void menu_choose( wt_client *c, int i );
static void menu_menu_key( wt_client *c, key_code key );
static char *menu_prompt_text( const menu_overlay *m );
static void menu_prompt_insert( menu_overlay *m, uint32_t cp );
static void menu_prompt_set( menu_overlay *m, const char *s );
static void menu_prompt_key( wt_client *c, key_code key );
static void menu_tree_build( wt_client *c, menu_overlay *m );
static void menu_tree_key( wt_client *c, key_code key );
static void menu_tree_select( wt_client *c, const menu_tree_row *r );
static void menu_view_key( wt_client *c, key_code key );
static void menu_big_char( ren_frame *f, int x, int y, int ch, const fmt_style *st );
static void menu_draw_menu( wt_client *c, ren_frame *f );
static void menu_draw_prompt( wt_client *c, ren_frame *f );
static void menu_draw_tree( wt_client *c, ren_frame *f );
static void menu_draw_panes( wt_client *c, ren_frame *f );
static void menu_draw_view( wt_client *c, ren_frame *f );
static void menu_draw_clock( wt_client *c, ren_frame *f );
static int menu_area( const wt_client *c, int *y0, int *h );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Replace a client's overlay with a new empty one.
  * @param  c Client.
  * @param  type MENU_*.
  * @retval The new overlay.
  */
static menu_overlay *menu_new( wt_client *c, int type )
{
	menu_overlay *m;
	wt_pane *p = srv_client_pane( c );

	menu_close( c );
	m = util_calloc( 1, sizeof *m );
	m->type = type;
	m->pane_id = p != NULL ? p->id : -1;
	m->x = -1;
	m->y = -1;
	c->overlay = m;
	c->dirty = 1;
	return m;
}

/**
  * @brief  Run a command for a client as if from a key binding.
  * @param  c Client.
  * @param  cmd Command text.
  * @retval None.
  */
static void menu_run( wt_client *c, const char *cmd )
{
	cmd_ctx ctx;

	cmd_ctx_init( &ctx, c, CMD_CTX_KEY );
	cmd_run_string( &ctx, cmd );
	cmd_ctx_finish( &ctx );
	cmd_ctx_free( &ctx );
}

/**
  * @brief  Rows available for full-screen overlays (the window area).
  * @param  c Client.
  * @param  y0 Receives the first row.
  * @param  h Receives the number of rows.
  * @retval Width of the area.
  */
static int menu_area( const wt_client *c, int *y0, int *h )
{
	*y0 = ren_window_row( c );
	*h = c->sy - ( ren_status_row( c ) >= 0 ? 1 : 0 );
	return c->sx;
}

/**
  * @brief  Geometry of a menu box.
  * @param  c Client.
  * @param  m Menu overlay.
  * @param  x Receives the left column.
  * @param  y Receives the top row.
  * @param  w Receives the width.
  * @param  h Receives the height.
  * @retval None.
  */
static void menu_box( const wt_client *c, const menu_overlay *m, int *x, int *y, int *w, int *h )
{
	char key[32];
	int i, iw;

	*w = m->title != NULL ? ren_styled_width( m->title ) + 4 : 0;
	for ( i = 0; i < m->nitems; i++ )
	{
		if ( m->items[i].name == NULL )
		{
			continue;
		}
		iw = util_str_width( m->items[i].name ) + 4;
		if ( m->items[i].key != KEY_NONE )
		{
			key_name( m->items[i].key, key, sizeof key );
			iw += util_str_width( key ) + 3;
		}
		*w = UTIL_MAX( *w, iw );
	}
	*w = UTIL_MIN( *w, c->sx );
	*h = UTIL_MIN( m->nitems + 2, c->sy );
	*x = m->x >= 0 ? UTIL_MIN( m->x, c->sx - *w ) : ( c->sx - *w ) / 2;
	*y = m->y >= 0 ? UTIL_MIN( m->y, c->sy - *h ) : ( c->sy - *h ) / 2;
}

/**
  * @brief  Move the menu selection, skipping separators.
  * @param  m Menu overlay.
  * @param  dir +1 or -1.
  * @retval None.
  */
static void menu_move( menu_overlay *m, int dir )
{
	int i, s = m->sel;

	for ( i = 0; i < m->nitems; i++ )
	{
		s = ( s + dir + m->nitems ) % m->nitems;
		if ( m->items[s].name != NULL && m->items[s].name[0] != '\0' )
		{
			m->sel = s;
			return;
		}
	}
}

/**
  * @brief  Run a menu entry and close the menu.
  * @param  c Client.
  * @param  i Entry index.
  * @retval None.
  */
static void menu_choose( wt_client *c, int i )
{
	char *cmd;

	if ( i < 0 || i >= c->overlay->nitems || c->overlay->items[i].cmd == NULL )
	{
		return;
	}
	cmd = util_strdup( c->overlay->items[i].cmd );
	menu_close( c );
	menu_run( c, cmd );
	free( cmd );
}

/**
  * @brief  Key handling for menus.
  * @param  c Client.
  * @param  key Key.
  * @retval None.
  */
static void menu_menu_key( wt_client *c, key_code key )
{
	menu_overlay *m = c->overlay;
	int i;

	for ( i = 0; i < m->nitems; i++ )
	{
		if ( m->items[i].key == key && m->items[i].cmd != NULL )
		{
			menu_choose( c, i );
			return;
		}
	}
	switch ( key )
	{
		case KEY_UP: case 'k': case 'p' | KEY_CTRL: case KEY_BTAB:
			menu_move( m, -1 );
			break;
		case KEY_DOWN: case 'j': case 'n' | KEY_CTRL: case KEY_TAB:
			menu_move( m, 1 );
			break;
		case KEY_HOME: case 'g':
			m->sel = m->nitems - 1;
			menu_move( m, 1 );
			break;
		case KEY_END: case 'G':
			m->sel = 0;
			menu_move( m, -1 );
			break;
		case KEY_ENTER: case ' ':
			menu_choose( c, m->sel );
			return;
		case KEY_ESCAPE: case 'q': case 'c' | KEY_CTRL: case 'g' | KEY_CTRL:
			menu_close( c );
			return;
		default:
			return;
	}
	c->dirty = 1;
}

/**
  * @brief  Prompt input as UTF-8.
  * @param  m Prompt overlay.
  * @retval Newly allocated text.
  */
static char *menu_prompt_text( const menu_overlay *m )
{
	util_buf b;
	int i;

	util_buf_init( &b );
	for ( i = 0; i < m->len; i++ )
	{
		util_buf_add_utf8( &b, m->text[i] );
	}
	return util_buf_detach( &b );
}

/**
  * @brief  Insert a character at the prompt cursor.
  * @param  m Prompt overlay.
  * @param  cp Code point.
  * @retval None.
  */
static void menu_prompt_insert( menu_overlay *m, uint32_t cp )
{
	if ( m->len + 1 >= m->cap )
	{
		m->cap = m->cap ? m->cap * 2 : 64;
		m->text = util_realloc( m->text, (size_t)m->cap * sizeof *m->text );
	}
	memmove( &m->text[m->cursor + 1], &m->text[m->cursor], (size_t)( m->len - m->cursor ) * sizeof *m->text );
	m->text[m->cursor++] = cp;
	m->len++;
}

/**
  * @brief  Replace the prompt input.
  * @param  m Prompt overlay.
  * @param  s UTF-8 text.
  * @retval None.
  */
static void menu_prompt_set( menu_overlay *m, const char *s )
{
	size_t len = strlen( s );
	uint32_t cp;
	int k;

	m->len = 0;
	m->cursor = 0;
	while ( len > 0 )
	{
		k = util_utf8_decode( s, len, &cp );
		if ( k <= 0 )
		{
			break;
		}
		menu_prompt_insert( m, cp );
		s += k;
		len -= (size_t)k;
	}
}

/**
  * @brief  Key handling for the command prompt and confirm-before.
  * @param  c Client.
  * @param  key Key.
  * @retval None.
  */
static void menu_prompt_key( wt_client *c, key_code key )
{
	menu_overlay *m = c->overlay;
	const cmd_entry *table;
	char name[32], *text, *cmd, *tmpl;
	int i, n, matches, single;

	c->dirty = 1;
	if ( m->type == MENU_CONFIRM && m->confirm_fn != NULL )
	{
		menu_confirm_fn fn = m->confirm_fn;
		void *data = m->confirm_data;

		m->confirm_data = NULL;  // owned here now, not by the overlay
		menu_close( c );
		if ( key == 'y' || key == 'Y' )
		{
			fn( c, data );
		}
		free( data );
		return;
	}
	if ( m->type == MENU_CONFIRM )
	{
		cmd = util_strdup( m->tmpl );
		menu_close( c );
		if ( key == 'y' || key == 'Y' )
		{
			menu_run( c, cmd );
		}
		free( cmd );
		return;
	}
	if ( m->pflags & MENU_PF_SINGLE )
	{
		if ( key == KEY_ESCAPE || key == ( 'c' | KEY_CTRL ) )
		{
			menu_close( c );
			return;
		}
		key_name( key, name, sizeof name );
		tmpl = m->tmpl != NULL ? util_strdup( m->tmpl ) : NULL;
		menu_close( c );
		if ( tmpl != NULL )
		{
			cmd = cmd_template( tmpl, name );
			menu_run( c, cmd );
			free( cmd );
			free( tmpl );
		}
		return;
	}
	switch ( key )
	{
		case KEY_ENTER:
			text = menu_prompt_text( m );
			if ( text[0] != '\0' )
			{
				if ( menu_nhistory == MENU_HISTORY )
				{
					free( menu_history[0] );
					memmove( &menu_history[0], &menu_history[1], ( MENU_HISTORY - 1 ) * sizeof menu_history[0] );
					menu_nhistory--;
				}
				menu_history[menu_nhistory++] = util_strdup( text );
			}
			tmpl = m->tmpl != NULL ? util_strdup( m->tmpl ) : NULL;
			menu_close( c );
			if ( tmpl != NULL )
			{
				cmd = cmd_template( tmpl, text );
				menu_run( c, cmd );
				free( cmd );
				free( tmpl );
			}
			else if ( text[0] != '\0' )
			{
				menu_run( c, text );
			}
			free( text );
			return;
		case KEY_ESCAPE: case 'c' | KEY_CTRL: case 'g' | KEY_CTRL:
			menu_close( c );
			return;
		case KEY_LEFT: case 'b' | KEY_CTRL:
			if ( m->cursor > 0 )
			{
				m->cursor--;
			}
			return;
		case KEY_RIGHT: case 'f' | KEY_CTRL:
			if ( m->cursor < m->len )
			{
				m->cursor++;
			}
			return;
		case KEY_HOME: case 'a' | KEY_CTRL:
			m->cursor = 0;
			return;
		case KEY_END: case 'e' | KEY_CTRL:
			m->cursor = m->len;
			return;
		case KEY_BSPACE: case 'h' | KEY_CTRL:
			if ( m->cursor > 0 )
			{
				memmove( &m->text[m->cursor - 1], &m->text[m->cursor], (size_t)( m->len - m->cursor ) * sizeof *m->text );
				m->cursor--;
				m->len--;
			}
			return;
		case KEY_DC: case 'd' | KEY_CTRL:
			if ( m->cursor < m->len )
			{
				memmove( &m->text[m->cursor], &m->text[m->cursor + 1], (size_t)( m->len - m->cursor - 1 ) * sizeof *m->text );
				m->len--;
			}
			return;
		case 'u' | KEY_CTRL:
			memmove( &m->text[0], &m->text[m->cursor], (size_t)( m->len - m->cursor ) * sizeof *m->text );
			m->len -= m->cursor;
			m->cursor = 0;
			return;
		case 'k' | KEY_CTRL:
			m->len = m->cursor;
			return;
		case 'w' | KEY_CTRL:
			n = m->cursor;
			while ( n > 0 && m->text[n - 1] == ' ' )
			{
				n--;
			}
			while ( n > 0 && m->text[n - 1] != ' ' )
			{
				n--;
			}
			memmove( &m->text[n], &m->text[m->cursor], (size_t)( m->len - m->cursor ) * sizeof *m->text );
			m->len -= m->cursor - n;
			m->cursor = n;
			return;
		case KEY_UP: case 'p' | KEY_CTRL:
			if ( menu_nhistory > 0 && m->hist_pos < menu_nhistory )
			{
				m->hist_pos++;
				menu_prompt_set( m, menu_history[menu_nhistory - m->hist_pos] );
			}
			return;
		case KEY_DOWN: case 'n' | KEY_CTRL:
			if ( m->hist_pos > 1 )
			{
				m->hist_pos--;
				menu_prompt_set( m, menu_history[menu_nhistory - m->hist_pos] );
			}
			else
			{
				m->hist_pos = 0;
				menu_prompt_set( m, "" );
			}
			return;
		case KEY_TAB:
			// Complete the command name when typing a command.
			if ( m->tmpl != NULL )
			{
				return;
			}
			text = menu_prompt_text( m );
			if ( strchr( text, ' ' ) != NULL )
			{
				free( text );
				return;
			}
			table = cmd_table( &n );
			matches = 0;
			single = -1;
			for ( i = 0; i < n; i++ )
			{
				if ( util_has_prefix( table[i].name, text ) )
				{
					matches++;
					single = i;
				}
			}
			if ( matches == 1 )
			{
				cmd = util_printf( "%s ", table[single].name );
				menu_prompt_set( m, cmd );
				free( cmd );
			}
			free( text );
			return;
		default:
			if ( ( key & ( KEY_CTRL | KEY_META ) ) == 0 && ( key & KEY_BASE_MASK ) < KEY_SPECIAL && key >= 0x20 )
			{
				menu_prompt_insert( m, key & KEY_BASE_MASK );
			}
			return;
	}
}

/**
  * @brief  Fill choose-tree rows from the current sessions.
  * @param  c Client.
  * @param  m Tree overlay.
  * @retval None.
  */
static void menu_tree_build( wt_client *c, menu_overlay *m )
{
	wt_session *s;
	int i, j, n = 0, cap = 16;

	(void)c;
	free( m->rows );
	m->rows = util_malloc( (size_t)cap * sizeof *m->rows );
	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		if ( n + s->nwins + 1 >= cap )
		{
			cap = ( n + s->nwins + 1 ) * 2;
			m->rows = util_realloc( m->rows, (size_t)cap * sizeof *m->rows );
		}
		m->rows[n].kind = 0;
		m->rows[n].id = s->id;
		m->rows[n].depth = 0;
		n++;
		if ( m->tree_mode == MENU_TREE_WINDOWS || m->expanded_sid == s->id )
		{
			for ( j = 0; j < s->nwins; j++ )
			{
				m->rows[n].kind = 1;
				m->rows[n].id = s->wins[j]->id;
				m->rows[n].depth = 1;
				n++;
			}
		}
	}
	m->nrows = n;
	if ( m->sel >= n )
	{
		m->sel = n > 0 ? n - 1 : 0;
	}
}

/**
  * @brief  Switch the client to a tree row's session / window.
  * @param  c Client.
  * @param  r Row.
  * @retval None.
  */
static void menu_tree_select( wt_client *c, const menu_tree_row *r )
{
	wt_session *s;
	wt_window *w;

	if ( r->kind == 0 )
	{
		s = srv_session_by_id( r->id );
		menu_close( c );
		if ( s != NULL )
		{
			srv_client_attach( c, s );
		}
		return;
	}
	w = srv_window_by_id( r->id );
	menu_close( c );
	if ( w != NULL )
	{
		srv_session_select( w->sess, w );
		if ( c->sess != w->sess )
		{
			srv_client_attach( c, w->sess );
		}
	}
}

/**
  * @brief  Key handling for choose-tree.
  * @param  c Client.
  * @param  key Key.
  * @retval None.
  */
static void menu_tree_key( wt_client *c, key_code key )
{
	menu_overlay *m = c->overlay;
	menu_tree_row r;
	wt_session *s;
	wt_window *w;
	char *cmd;
	int y0, h;

	menu_area( c, &y0, &h );
	c->dirty = 1;
	if ( m->nrows == 0 )
	{
		menu_close( c );
		return;
	}
	switch ( key )
	{
		case KEY_UP: case 'k': case 'p' | KEY_CTRL:
			m->sel = ( m->sel + m->nrows - 1 ) % m->nrows;
			break;
		case KEY_DOWN: case 'j': case 'n' | KEY_CTRL:
			m->sel = ( m->sel + 1 ) % m->nrows;
			break;
		case KEY_PPAGE:
			m->sel = UTIL_MAX( 0, m->sel - h / 2 );
			break;
		case KEY_NPAGE:
			m->sel = UTIL_MIN( m->nrows - 1, m->sel + h / 2 );
			break;
		case KEY_HOME: case 'g':
			m->sel = 0;
			break;
		case KEY_END: case 'G':
			m->sel = m->nrows - 1;
			break;
		case KEY_RIGHT: case 'l': case '+':
			if ( m->rows[m->sel].kind == 0 )
			{
				m->expanded_sid = m->rows[m->sel].id;
				menu_tree_build( c, m );
			}
			break;
		case KEY_LEFT: case 'h': case '-':
			if ( m->tree_mode == MENU_TREE_SESSIONS )
			{
				if ( m->rows[m->sel].kind == 1 )
				{
					w = srv_window_by_id( m->rows[m->sel].id );
					while ( m->sel > 0 && m->rows[m->sel].kind != 0 )
					{
						m->sel--;
					}
					(void)w;
				}
				m->expanded_sid = -1;
				menu_tree_build( c, m );
			}
			break;
		case KEY_ENTER:
			r = m->rows[m->sel];
			menu_tree_select( c, &r );
			return;
		case 'x':
			r = m->rows[m->sel];
			if ( r.kind == 0 && ( s = srv_session_by_id( r.id ) ) != NULL )
			{
				cmd = util_printf( "kill-session -t '$%d'", s->id );
				menu_close( c );
				menu_open_confirm( c, "Kill session? (y/n)", cmd );
				free( cmd );
			}
			else if ( r.kind == 1 && ( w = srv_window_by_id( r.id ) ) != NULL )
			{
				cmd = util_printf( "kill-window -t @%d", w->id );
				menu_close( c );
				menu_open_confirm( c, "Kill window? (y/n)", cmd );
				free( cmd );
			}
			return;
		case KEY_ESCAPE: case 'q': case 'c' | KEY_CTRL: case 'g' | KEY_CTRL:
			menu_close( c );
			return;
		default:
			if ( key >= '0' && key <= '9' && (int)( key - '0' ) < m->nrows )
			{
				r = m->rows[key - '0'];
				menu_tree_select( c, &r );
			}
			return;
	}
}

/**
  * @brief  Key handling for the output view.
  * @param  c Client.
  * @param  key Key.
  * @retval None.
  */
static void menu_view_key( wt_client *c, key_code key )
{
	menu_overlay *m = c->overlay;
	int y0, h, maxtop;

	menu_area( c, &y0, &h );
	maxtop = UTIL_MAX( 0, m->nlines - h );
	c->dirty = 1;
	switch ( key )
	{
		case KEY_UP: case 'k': case 'p' | KEY_CTRL: case 'y' | KEY_CTRL:
			m->top--;
			break;
		case KEY_DOWN: case 'j': case 'n' | KEY_CTRL: case 'e' | KEY_CTRL:
			m->top++;
			break;
		case KEY_PPAGE: case 'b' | KEY_CTRL: case 'u' | KEY_CTRL:
			m->top -= h;
			break;
		case KEY_NPAGE: case ' ': case 'f' | KEY_CTRL: case 'd' | KEY_CTRL:
			m->top += h;
			break;
		case KEY_HOME: case 'g':
			m->top = 0;
			break;
		case KEY_END: case 'G':
			m->top = maxtop;
			break;
		default:
			menu_close( c );
			return;
	}
	m->top = UTIL_MAX( 0, UTIL_MIN( m->top, maxtop ) );
}

/**
  * @brief  Draw one 5x5 block character.
  * @param  f Frame.
  * @param  x Left column.
  * @param  y Top row.
  * @param  ch Index into menu_font.
  * @param  st Style (its background colours the blocks).
  * @retval None.
  */
static void menu_big_char( ren_frame *f, int x, int y, int ch, const fmt_style *st )
{
	int i, j;

	for ( j = 0; j < 5; j++ )
	{
		for ( i = 0; i < 5; i++ )
		{
			if ( menu_font[ch][j][i] == 'x' )
			{
				ren_put( f, x + i, y + j, ' ', st );
			}
		}
	}
}

/**
  * @brief  Draw a menu.
  * @param  c Client.
  * @param  f Frame.
  * @retval None.
  */
static void menu_draw_menu( wt_client *c, ren_frame *f )
{
	menu_overlay *m = c->overlay;
	fmt_style base, sel, border, st;
	char key[40];
	int x, y, w, h, i, kw, tw;

	menu_box( c, m, &x, &y, &w, &h );
	fmt_style_option( "menu-style", &base );
	fmt_style_option( "menu-selected-style", &sel );
	fmt_style_option( "menu-border-style", &border );
	ren_fill( f, x, y, w, h, &base );
	ren_box( f, x, y, w, h, &border );
	if ( m->title != NULL && m->title[0] != '\0' )
	{
		const char *t = m->title;

		tw = ren_styled_width( t );
		st = base;
		if ( util_has_prefix( t, "#[align=centre]" ) || util_has_prefix( t, "#[align=center]" ) )
		{
			ren_styled( f, x + ( w - tw - 2 ) / 2, y, w - 2, t, &st );
		}
		else
		{
			ren_styled( f, x + 1, y, w - 2, t, &st );
		}
	}
	for ( i = 0; i < m->nitems && i < h - 2; i++ )
	{
		if ( m->items[i].name == NULL || m->items[i].name[0] == '\0' )
		{
			int k;

			ren_put( f, x, y + 1 + i, 0x251C, &border );
			for ( k = 1; k < w - 1; k++ )
			{
				ren_put( f, x + k, y + 1 + i, 0x2500, &border );
			}
			ren_put( f, x + w - 1, y + 1 + i, 0x2524, &border );
			continue;
		}
		st = i == m->sel ? sel : base;
		ren_fill( f, x + 1, y + 1 + i, w - 2, 1, &st );
		ren_text( f, x + 2, y + 1 + i, w - 4, m->items[i].name, &st );
		if ( m->items[i].key != KEY_NONE )
		{
			char kn[32];

			key_name( m->items[i].key, kn, sizeof kn );
			snprintf( key, sizeof key, "(%s)", kn );
			kw = util_str_width( key );
			ren_text( f, x + w - 2 - kw, y + 1 + i, kw, key, &st );
		}
	}
}

/**
  * @brief  Draw the command prompt / confirm question in the status line.
  * @param  c Client.
  * @param  f Frame.
  * @retval None.
  */
static void menu_draw_prompt( wt_client *c, ren_frame *f )
{
	menu_overlay *m = c->overlay;
	fmt_style st;
	char *text;
	int row = ren_status_row( c ), pw, i, cx, x, skip = 0;

	if ( row < 0 )
	{
		row = f->sy - 1;
	}
	fmt_style_option( "message-style", &st );
	ren_fill( f, 0, row, f->sx, 1, &st );
	pw = ren_text( f, 0, row, f->sx, m->prompt != NULL ? m->prompt : ":", &st );
	if ( m->type == MENU_CONFIRM )
	{
		return;
	}
	cx = 0;
	for ( i = 0; i < m->cursor; i++ )
	{
		cx += util_wcwidth( m->text[i] );
	}
	// Keep the cursor visible in long input by scrolling the text.
	if ( pw + cx >= f->sx )
	{
		skip = pw + cx - f->sx + 1;
	}
	text = menu_prompt_text( m );
	x = pw;
	for ( i = 0; i < m->len && x < f->sx; i++ )
	{
		int cw = util_wcwidth( m->text[i] );

		if ( skip > 0 )
		{
			skip -= cw;
			continue;
		}
		ren_put( f, x, row, m->text[i], &st );
		x += cw;
	}
	free( text );
	f->cx = UTIL_MIN( pw + cx, f->sx - 1 );
	f->cy = row;
	f->cursor_on = 1;
	f->cursor_style = 0;
}

/**
  * @brief  Draw choose-tree with a preview of the selected window.
  * @param  c Client.
  * @param  f Frame.
  * @retval None.
  */
static void menu_draw_tree( wt_client *c, ren_frame *f )
{
	menu_overlay *m = c->overlay;
	fmt_style def, sel, box;
	wt_session *s;
	wt_window *w = NULL;
	wt_pane *p;
	vt_cell cell;
	char line[512], flags[16];
	int y0, h, sx, list_h, top, row, px, py, pw, ph, x, y;

	menu_tree_build( c, m );
	sx = menu_area( c, &y0, &h );
	fmt_style_default( &def );
	fmt_style_option( "mode-style", &sel );
	fmt_style_option( "pane-active-border-style", &box );
	ren_fill( f, 0, y0, sx, h, &def );
	list_h = h > 12 ? h / 2 : h;
	top = m->sel >= list_h ? m->sel - list_h + 1 : 0;
	for ( row = 0; row < list_h && top + row < m->nrows; row++ )
	{
		menu_tree_row *r = &m->rows[top + row];

		if ( r->kind == 0 )
		{
			s = srv_session_by_id( r->id );
			if ( s == NULL )
			{
				continue;
			}
			snprintf( line, sizeof line, "(%d) %s %s: %d windows%s", top + row,
			          m->tree_mode == MENU_TREE_WINDOWS || m->expanded_sid == s->id ? "-" : "+",
			          s->name, s->nwins, c->sess == s ? " (attached)" : "" );
		}
		else
		{
			wt_window *ww = srv_window_by_id( r->id );

			if ( ww == NULL )
			{
				continue;
			}
			fmt_window_flags( ww, flags, sizeof flags );
			p = ww->active;
			snprintf( line, sizeof line, "(%d)   \xe2\x94\x9c\xe2\x94\x80> %d: %s%s (%d panes) \"%s\"", top + row,
			          ww->idx, ww->name, flags, ww->npanes, p != NULL ? p->term->title : "" );
		}
		if ( top + row == m->sel )
		{
			ren_fill( f, 0, y0 + row, sx, 1, &sel );
		}
		ren_text( f, 0, y0 + row, sx, line, top + row == m->sel ? &sel : &def );
	}
	if ( list_h == h || m->nrows == 0 )
	{
		return;
	}
	// Preview of the selected window's active pane.
	if ( m->rows[m->sel].kind == 1 )
	{
		w = srv_window_by_id( m->rows[m->sel].id );
	}
	else if ( ( s = srv_session_by_id( m->rows[m->sel].id ) ) != NULL )
	{
		w = s->cur;
	}
	if ( w == NULL || w->active == NULL )
	{
		return;
	}
	p = w->active;
	py = y0 + list_h;
	ph = h - list_h;
	pw = sx;
	px = 0;
	ren_box( f, px, py, pw, ph, &box );
	snprintf( line, sizeof line, " %s:%d %s ", w->sess->name, w->idx, w->name );
	ren_text( f, px + 2, py, pw - 4, line, &box );
	for ( y = 0; y < ph - 2 && y < p->term->rows; y++ )
	{
		for ( x = 0; x < pw - 2 && x < p->term->cols; x++ )
		{
			vt_get_cell( p->term, x, vt_history_size( p->term ) + y, &cell );
			if ( cell.attr & ( VT_ATTR_WIDE | VT_ATTR_TAIL ) )
			{
				cell.ch = ' ';
				cell.attr &= (uint16_t)~( VT_ATTR_WIDE | VT_ATTR_TAIL );
			}
			f->cells[( py + 1 + y ) * f->sx + px + 1 + x] = cell;
		}
	}
}

/**
  * @brief  Draw pane numbers over each pane (display-panes).
  * @param  c Client.
  * @param  f Frame.
  * @retval None.
  */
static void menu_draw_panes( wt_client *c, ren_frame *f )
{
	wt_window *w = c->sess != NULL ? c->sess->cur : NULL;
	fmt_style st, act;
	wt_pane *p;
	char num[16];
	int i, k, n, wy0 = ren_window_row( c ), cx, cy, width;
	uint32_t col;

	if ( w == NULL )
	{
		return;
	}
	fmt_style_default( &st );
	fmt_style_default( &act );
	if ( fmt_colour_parse( opt_str( "display-panes-colour" ), &col ) == 0 )
	{
		st.bg = col;
		st.fg = col;
	}
	if ( fmt_colour_parse( opt_str( "display-panes-active-colour" ), &col ) == 0 )
	{
		act.bg = col;
		act.fg = col;
	}
	for ( i = 0; i < w->npanes; i++ )
	{
		p = w->panes[i];
		if ( w->zoomed != NULL && p != w->zoomed )
		{
			continue;
		}
		snprintf( num, sizeof num, "%d", srv_pane_index( p ) );
		n = (int)strlen( num );
		width = n * 6 - 1;
		cx = p->xoff + ( p->sx - width ) / 2;
		cy = wy0 + p->yoff + ( p->sy - 5 ) / 2;
		if ( p->sx >= width && p->sy >= 5 )
		{
			for ( k = 0; k < n; k++ )
			{
				menu_big_char( f, cx + k * 6, cy, num[k] - '0', p == w->active ? &act : &st );
			}
		}
		else
		{
			fmt_style fg = p == w->active ? act : st;

			fg.bg = VT_COLOR_DEFAULT;
			ren_text( f, p->xoff + ( p->sx - n ) / 2, wy0 + p->yoff + p->sy / 2, n, num, &fg );
		}
	}
}

/**
  * @brief  Draw the output view.
  * @param  c Client.
  * @param  f Frame.
  * @retval None.
  */
static void menu_draw_view( wt_client *c, ren_frame *f )
{
	menu_overlay *m = c->overlay;
	fmt_style def, mode;
	char pos[32];
	int y0, h, sx, i, n;

	sx = menu_area( c, &y0, &h );
	fmt_style_default( &def );
	fmt_style_option( "mode-style", &mode );
	ren_fill( f, 0, y0, sx, h, &def );
	for ( i = 0; i < h && m->top + i < m->nlines; i++ )
	{
		ren_text( f, 0, y0 + i, sx, m->lines[m->top + i], &def );
	}
	snprintf( pos, sizeof pos, "[%d/%d]", m->top, UTIL_MAX( 0, m->nlines - h ) );
	n = (int)strlen( pos );
	ren_text( f, sx - n, y0, n, pos, &mode );
	f->cursor_on = 0;
}

/**
  * @brief  Draw the big clock over the window area.
  * @param  c Client.
  * @param  f Frame.
  * @retval None.
  */
static void menu_draw_clock( wt_client *c, ren_frame *f )
{
	fmt_style def, st;
	time_t now = time( NULL );
	struct tm *tmv = localtime( &now );
	char text[16];
	int y0, h, sx, i, n, x, y, width, idx, hour;
	uint32_t col;

	sx = menu_area( c, &y0, &h );
	fmt_style_default( &def );
	fmt_style_default( &st );
	if ( fmt_colour_parse( opt_str( "clock-mode-colour" ), &col ) == 0 )
	{
		st.bg = col;
		st.fg = col;
	}
	ren_fill( f, 0, y0, sx, h, &def );
	hour = tmv->tm_hour;
	if ( strcmp( opt_str( "clock-mode-style" ), "12" ) == 0 )
	{
		hour = hour % 12 == 0 ? 12 : hour % 12;
		snprintf( text, sizeof text, "%d:%02d%s", hour, tmv->tm_min, tmv->tm_hour < 12 ? "AM" : "PM" );
	}
	else
	{
		snprintf( text, sizeof text, "%02d:%02d", hour, tmv->tm_min );
	}
	n = (int)strlen( text );
	width = n * 6 - 1;
	if ( sx < width || h < 5 )
	{
		fmt_style fg = st;

		fg.bg = VT_COLOR_DEFAULT;
		ren_text( f, ( sx - n ) / 2, y0 + h / 2, n, text, &fg );
		f->cursor_on = 0;
		return;
	}
	x = ( sx - width ) / 2;
	y = y0 + ( h - 5 ) / 2;
	for ( i = 0; i < n; i++ )
	{
		if ( text[i] >= '0' && text[i] <= '9' )
		{
			idx = text[i] - '0';
		}
		else if ( text[i] == ':' )
		{
			idx = 10;
		}
		else
		{
			idx = text[i] == 'A' ? 11 : text[i] == 'P' ? 12 : 13;
		}
		menu_big_char( f, x + i * 6, y, idx, &st );
	}
	f->cursor_on = 0;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void menu_open_menu( wt_client *c, const char *title, menu_item *items, int n, int x, int y )
{
	menu_overlay *m;
	fmt_ctx fc;

	if ( n == 0 )
	{
		free( items );
		return;
	}
	m = menu_new( c, MENU_MENU );
	if ( title != NULL )
	{
		fmt_ctx_fill( &fc, c, NULL, NULL, NULL );
		fc.status = 1;  // drawn with styles (ren_styled)
		m->title = fmt_expand( title, &fc, 0 );
	}
	m->items = items;
	m->nitems = n;
	m->x = x;
	m->y = y;
	m->sel = -1;
	menu_move( m, 1 );
}

void menu_open_prompt( wt_client *c, const char *prompt, const char *initial,
                       const char *tmpl, int flags )
{
	menu_overlay *m = menu_new( c, MENU_PROMPT );

	m->prompt = prompt != NULL ? util_printf( "%s ", prompt ) : util_strdup( ":" );
	m->tmpl = tmpl != NULL ? util_strdup( tmpl ) : NULL;
	m->pflags = flags;
	menu_prompt_set( m, initial != NULL ? initial : "" );
}

void menu_open_confirm( wt_client *c, const char *prompt, const char *cmd )
{
	menu_overlay *m = menu_new( c, MENU_CONFIRM );

	m->prompt = util_strdup( prompt );
	m->tmpl = util_strdup( cmd );
}

void menu_open_confirm_fn( wt_client *c, const char *prompt, menu_confirm_fn fn, void *data )
{
	menu_overlay *m = menu_new( c, MENU_CONFIRM );

	m->prompt = util_strdup( prompt );
	m->tmpl = util_strdup( "" );
	m->confirm_fn = fn;
	m->confirm_data = data;
}

void menu_open_tree( wt_client *c, int mode )
{
	menu_overlay *m = menu_new( c, MENU_TREE );
	int i;

	m->tree_mode = mode;
	m->expanded_sid = -1;
	menu_tree_build( c, m );
	for ( i = 0; i < m->nrows; i++ )
	{
		if ( ( mode == MENU_TREE_WINDOWS && m->rows[i].kind == 1 && c->sess != NULL && c->sess->cur != NULL
		       && m->rows[i].id == c->sess->cur->id )
		  || ( mode == MENU_TREE_SESSIONS && m->rows[i].kind == 0 && c->sess != NULL && m->rows[i].id == c->sess->id ) )
		{
			m->sel = i;
		}
	}
}

void menu_open_panes( wt_client *c )
{
	menu_overlay *m = menu_new( c, MENU_PANES );

	m->until = util_now_ms() + (uint64_t)opt_num( "display-panes-time" );
}

void menu_open_view( wt_client *c, const char *text )
{
	menu_overlay *m = menu_new( c, MENU_VIEW );
	const char *p = text, *nl;

	while ( *p != '\0' )
	{
		nl = strchr( p, '\n' );
		m->lines = util_realloc( m->lines, (size_t)( m->nlines + 1 ) * sizeof *m->lines );
		m->lines[m->nlines++] = nl != NULL ? util_strndup( p, (size_t)( nl - p ) ) : util_strdup( p );
		if ( nl == NULL )
		{
			break;
		}
		p = nl + 1;
	}
}

void menu_open_clock( wt_client *c )
{
	menu_new( c, MENU_CLOCK );
}

void menu_close( wt_client *c )
{
	if ( c->overlay == NULL )
	{
		return;
	}
	menu_free( c->overlay );
	c->overlay = NULL;
	c->dirty = 1;
}

void menu_free( menu_overlay *m )
{
	int i;

	if ( m == NULL )
	{
		return;
	}
	for ( i = 0; i < m->nitems; i++ )
	{
		free( m->items[i].name );
		free( m->items[i].cmd );
	}
	free( m->items );
	free( m->title );
	free( m->prompt );
	free( m->text );
	free( m->tmpl );
	free( m->confirm_data );
	free( m->rows );
	for ( i = 0; i < m->nlines; i++ )
	{
		free( m->lines[i] );
	}
	free( m->lines );
	free( m );
}

void menu_key( wt_client *c, key_code key )
{
	menu_overlay *m = c->overlay;
	wt_window *w;
	int i, idx;

	switch ( m->type )
	{
		case MENU_MENU:
			menu_menu_key( c, key );
			break;
		case MENU_PROMPT: case MENU_CONFIRM:
			menu_prompt_key( c, key );
			break;
		case MENU_TREE:
			menu_tree_key( c, key );
			break;
		case MENU_VIEW:
			menu_view_key( c, key );
			break;
		case MENU_PANES:
			w = c->sess != NULL ? c->sess->cur : NULL;
			menu_close( c );
			if ( w != NULL && key >= '0' && key <= '9' )
			{
				idx = (int)( key - '0' ) - opt_num( "pane-base-index" );
				for ( i = 0; i < w->npanes; i++ )
				{
					if ( i == idx )
					{
						srv_window_select( w, w->panes[i] );
					}
				}
			}
			break;
		default:
			menu_close( c );
			break;
	}
}

int menu_mouse( wt_client *c, int x, int y, int button )
{
	menu_overlay *m = c->overlay;
	int bx, by, bw, bh, i, y0, h;

	if ( m->type == MENU_MENU )
	{
		menu_box( c, m, &bx, &by, &bw, &bh );
		if ( button == 64 || button == 65 )
		{
			menu_move( m, button == 64 ? -1 : 1 );
			c->dirty = 1;
			return 1;
		}
		if ( x < bx || x >= bx + bw || y < by || y >= by + bh )
		{
			menu_close( c );
			return 1;
		}
		i = y - by - 1;
		// i < bh - 2: a menu cut to the screen height has items that are not drawn.
		if ( i >= 0 && i < m->nitems && i < bh - 2 && m->items[i].name != NULL && m->items[i].name[0] != '\0' )
		{
			menu_choose( c, i );
		}
		return 1;
	}
	if ( m->type == MENU_TREE )
	{
		menu_area( c, &y0, &h );
		if ( button == 64 || button == 65 )
		{
			menu_tree_key( c, button == 64 ? KEY_UP : KEY_DOWN );
			return 1;
		}
		i = y - y0 + ( m->sel >= ( h > 12 ? h / 2 : h ) ? m->sel - ( h > 12 ? h / 2 : h ) + 1 : 0 );
		if ( y >= y0 && i >= 0 && i < m->nrows && y - y0 < ( h > 12 ? h / 2 : h ) )
		{
			menu_tree_row r = m->rows[i];

			menu_tree_select( c, &r );
		}
		return 1;
	}
	if ( m->type == MENU_VIEW )
	{
		if ( button == 64 || button == 65 )
		{
			menu_view_key( c, button == 64 ? KEY_UP : KEY_DOWN );
		}
		return 1;
	}
	if ( m->type == MENU_PROMPT || m->type == MENU_CONFIRM )
	{
		return 0;
	}
	menu_close( c );
	return 0;
}

void menu_draw( wt_client *c, ren_frame *f )
{
	switch ( c->overlay->type )
	{
		case MENU_MENU:
			menu_draw_menu( c, f );
			break;
		case MENU_PROMPT: case MENU_CONFIRM:
			menu_draw_prompt( c, f );
			break;
		case MENU_TREE:
			menu_draw_tree( c, f );
			f->cursor_on = 0;
			break;
		case MENU_PANES:
			menu_draw_panes( c, f );
			break;
		case MENU_VIEW:
			menu_draw_view( c, f );
			break;
		case MENU_CLOCK:
			menu_draw_clock( c, f );
			break;
		default:
			break;
	}
}

uint64_t menu_tick( wt_client *c, uint64_t now )
{
	menu_overlay *m = c->overlay;

	if ( m->type == MENU_PANES )
	{
		if ( now >= m->until )
		{
			menu_close( c );
			return 0;
		}
		return m->until;
	}
	if ( m->type == MENU_CLOCK )
	{
		if ( now >= m->until )
		{
			c->dirty = 1;
			m->until = now + 1000 - now % 1000;
		}
		return m->until;
	}
	return 0;
}
