//  Description:
//
//		input.c -- keyboard and mouse input from attached clients.
//
//		Key handling follows tmux: the prefix key switches the client to
//		the "prefix" table for one key (or for repeat-time after a bind -r
//		key); a pane in copy mode uses the copy-mode or copy-mode-vi table;
//		otherwise "root" bindings are checked and anything unbound goes to
//		the pane.
//
//		Keys for a pane are collected and written in one go at the end of
//		each input batch.  A paste in Windows Terminal arrives as thousands
//		of key events, and one pipe write per character would make large
//		pastes crawl.
//
//		Mouse handling follows tmux's default mouse bindings: click selects
//		a pane, dragging a border resizes, dragging in a pane selects text,
//		double / triple click selects a word / line, the wheel scrolls
//		through copy mode, and clicking the status line selects a window.
//		Programs that enable mouse tracking get the events instead, unless
//		Shift is held.  The right button pastes the Windows clipboard
//		(mouse-right-click option).
//
//		A selection is copied the Windows console way by default: it stays
//		highlighted until Enter or the right button copies it, Esc drops
//		it, and any other key drops it and goes to the pane as usual.
//		mouse-copy release copies on release instead, as tmux does.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdlib.h>
#include <string.h>

#include "clip.h"
#include "cmd.h"
#include "copy.h"
#include "menu.h"
#include "options.h"
#include "render.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define INP_BTN_LEFT     0x0001u  // FROM_LEFT_1ST_BUTTON_PRESSED
#define INP_BTN_RIGHT    0x0002u  // RIGHTMOST_BUTTON_PRESSED
#define INP_BTN_MIDDLE   0x0004u  // FROM_LEFT_2ND_BUTTON_PRESSED
#define INP_MOUSE_MOVED  0x0001u
#define INP_MOUSE_WHEEL  0x0004u
#define INP_CLICK_MS     500
#define INP_WHEEL_LINES  3

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static util_buf  inp_pending;       // keys collected for inp_pending_pane
static int       inp_pending_pane = -1;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void inp_flush( void );
static void inp_send_key( wt_pane *p, key_code key );
static void inp_run( wt_client *c, const char *cmd );
static void inp_mouse( wt_client *c, const proto_event *ev );
static void inp_mouse_send( wt_pane *p, int button, int x, int y, int release, int motion, uint32_t state );
static int inp_wants_mouse( const wt_pane *p, uint32_t state );
static wt_pane *inp_pane_at( wt_client *c, int x, int wy );
static void inp_wheel( wt_client *c, int x, int y, int up, uint32_t state );
static void inp_press( wt_client *c, int x, int y, int button, uint32_t state );
static void inp_motion( wt_client *c, int x, int y, uint32_t state );
static void inp_release( wt_client *c, int x, int y, int button, uint32_t state );
static void inp_paste_clipboard( wt_client *c, wt_pane *p );
static int inp_copy_on_release( void );
static void inp_copy_selection( wt_pane *p );
static void inp_hold_selection( wt_client *c, wt_pane *p );
static int inp_selection_key( wt_pane *p, key_code key );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Write collected pane keys.
  * @retval None.
  */
static void inp_flush( void )
{
	wt_pane *p;

	if ( inp_pending.len > 0 && inp_pending_pane >= 0 )
	{
		p = srv_pane_by_id( inp_pending_pane );
		if ( p != NULL )
		{
			srv_pane_write( p, inp_pending.data, inp_pending.len );
		}
	}
	util_buf_reset( &inp_pending );
	inp_pending_pane = -1;
}

/**
  * @brief  Queue a key for a pane.
  * @param  p Pane.
  * @param  key Key.
  * @retval None.
  */
static void inp_send_key( wt_pane *p, key_code key )
{
	if ( inp_pending_pane != p->id )
	{
		inp_flush();
		inp_pending_pane = p->id;
	}
	key_encode( key, p->term->mode_cursor_keys, &inp_pending );
}

/**
  * @brief  Run a bound command for a client.
  * @param  c Client.
  * @param  cmd Command text.
  * @retval None.
  */
static void inp_run( wt_client *c, const char *cmd )
{
	cmd_ctx ctx;

	inp_flush();
	cmd_ctx_init( &ctx, c, CMD_CTX_KEY );
	cmd_run_string( &ctx, cmd );
	cmd_ctx_finish( &ctx );
	cmd_ctx_free( &ctx );
}

/**
  * @brief  Whether a pane's program should receive mouse events.
  * @param  p Pane.
  * @param  state Control key state (Shift bypasses the program).
  * @retval 1 if it wants them.
  */
static int inp_wants_mouse( const wt_pane *p, uint32_t state )
{
	return p != NULL && p->copy == NULL && p->term->mouse_mode != VT_MOUSE_NONE
	    && ( state & KEY_CS_SHIFT ) == 0;
}

/**
  * @brief  Send a mouse event to a pane's program in the encoding it asked for.
  * @param  p Pane.
  * @param  button 0 left, 1 middle, 2 right, 64 / 65 wheel.
  * @param  x Column in the pane.
  * @param  y Row in the pane.
  * @param  release Non-zero for a release.
  * @param  motion Non-zero for motion.
  * @param  state Control key state.
  * @retval None.
  */
static void inp_mouse_send( wt_pane *p, int button, int x, int y, int release, int motion, uint32_t state )
{
	util_buf b;
	int code = button, mode = p->term->mouse_mode;

	if ( mode == VT_MOUSE_X10 && ( release || motion ) )
	{
		return;
	}
	// A drag that leaves the pane reports its edge, never negative or
	// out-of-range positions (which the legacy encoding turns into control bytes).
	x = UTIL_MAX( 0, UTIL_MIN( x, p->sx - 1 ) );
	y = UTIL_MAX( 0, UTIL_MIN( y, p->sy - 1 ) );
	if ( motion && mode != VT_MOUSE_ANY && !( mode == VT_MOUSE_BUTTON && button != 3 ) )
	{
		return;
	}
	if ( state & KEY_CS_SHIFT )
	{
		code += 4;
	}
	if ( state & ( KEY_CS_LEFT_ALT | KEY_CS_RIGHT_ALT ) )
	{
		code += 8;
	}
	if ( state & ( KEY_CS_LEFT_CTRL | KEY_CS_RIGHT_CTRL ) )
	{
		code += 16;
	}
	if ( motion )
	{
		code += 32;
	}
	util_buf_init( &b );
	if ( p->term->mouse_sgr )
	{
		util_buf_addf( &b, "\x1b[<%d;%d;%d%c", code, x + 1, y + 1, release ? 'm' : 'M' );
	}
	else
	{
		if ( release )
		{
			code = ( code & ~3 ) | 3;
		}
		util_buf_adds( &b, "\x1b[M" );
		util_buf_addc( &b, (char)( 32 + UTIL_MIN( code, 223 ) ) );
		util_buf_addc( &b, (char)( 33 + UTIL_MIN( x, 222 ) ) );
		util_buf_addc( &b, (char)( 33 + UTIL_MIN( y, 222 ) ) );
	}
	inp_flush();
	srv_pane_write( p, b.data, b.len );
	util_buf_free( &b );
}

/**
  * @brief  Pane under a position in the window area.
  * @param  c Client.
  * @param  x Column.
  * @param  wy Row relative to the window area.
  * @retval Pane, or NULL (border or outside).
  */
static wt_pane *inp_pane_at( wt_client *c, int x, int wy )
{
	wt_window *w = c->sess != NULL ? c->sess->cur : NULL;
	lay_cell *leaf;

	if ( w == NULL || wy < 0 || x < 0 || x >= w->sx || wy >= w->sy )
	{
		return NULL;
	}
	if ( w->zoomed != NULL )
	{
		return w->zoomed;
	}
	leaf = lay_leaf_at( w->root, x, wy );
	return leaf != NULL ? leaf->pane : NULL;
}

/**
  * @brief  Whether mouse selections are copied on release (tmux) rather
  *         than on Enter (Windows console).
  * @retval 1 for mouse-copy release.
  */
static int inp_copy_on_release( void )
{
	return strcmp( opt_str( "mouse-copy" ), "release" ) == 0;
}

/**
  * @brief  Copy a pane's selection to the clipboard and leave copy mode.
  * @param  p Pane in copy mode.
  * @retval None.
  */
static void inp_copy_selection( wt_pane *p )
{
	copy_copy_selection( p, 0 );
	copy_exit( p );
	srv_redraw_window( p->win );
}

/**
  * @brief  Keep a finished mouse selection until Enter copies it.
  * @param  c Client.
  * @param  p Pane in copy mode.
  * @retval None.
  */
static void inp_hold_selection( wt_client *c, wt_pane *p )
{
	p->copy->mouse_sel = 1;
	srv_client_message( c, "Enter or right-click copies, Esc cancels" );
	srv_redraw_window( p->win );
}

/**
  * @brief  A key while a mouse selection waits (mouse-copy enter).
  *
  * Enter copies.  Esc drops the selection.  Any other key drops it too and,
  * if copy mode was only entered for the selection, leaves copy mode and
  * goes on to the pane as usual, so typing after a stray selection is not
  * swallowed by copy mode.
  *
  * @param  p Pane with a waiting selection.
  * @param  key Key.
  * @retval 1 if the key was used up, 0 to handle it as usual.
  */
static int inp_selection_key( wt_pane *p, key_code key )
{
	int by_mouse = p->copy->by_mouse;

	if ( key == KEY_ENTER )
	{
		inp_copy_selection( p );
		return 1;
	}
	p->copy->mouse_sel = 0;
	p->copy->sel_active = 0;
	if ( by_mouse )
	{
		copy_exit( p );
	}
	srv_redraw_window( p->win );
	return key == KEY_ESCAPE;
}

/**
  * @brief  Paste the Windows clipboard (or the newest buffer) into a pane.
  * @param  c Client that clicked (asked before a multi-line paste).
  * @param  p Pane.
  * @retval None.
  */
static void inp_paste_clipboard( wt_client *c, wt_pane *p )
{
	char *text = clip_get();

	if ( text == NULL && srv_state.nbuffers > 0 )
	{
		text = util_strdup( srv_state.buffers[0] );
	}
	if ( text != NULL )
	{
		inp_flush();
		srv_pane_paste_ask( c, p, text, 1, 0 );
		free( text );
	}
}

/**
  * @brief  Mouse wheel.
  * @param  c Client.
  * @param  x Column.
  * @param  y Row.
  * @param  up 1 for wheel up, 0 for down.
  * @param  state Control key state.
  * @retval None.
  */
static void inp_wheel( wt_client *c, int x, int y, int up, uint32_t state )
{
	int wy = y - ren_window_row( c );
	wt_pane *p;

	if ( y == ren_status_row( c ) )
	{
		inp_run( c, up ? "previous-window" : "next-window" );
		return;
	}
	p = inp_pane_at( c, x, wy );
	if ( p == NULL )
	{
		return;
	}
	if ( inp_wants_mouse( p, state ) )
	{
		inp_mouse_send( p, up ? 64 : 65, x - p->xoff, wy - p->yoff, 0, 0, state );
		return;
	}
	if ( !opt_flag( "mouse" ) )
	{
		return;
	}
	if ( p->copy == NULL )
	{
		if ( !up )
		{
			return;
		}
		copy_enter( p, COPY_EXIT_BOTTOM | COPY_BY_MOUSE );
	}
	copy_scroll( p, up ? INP_WHEEL_LINES : -INP_WHEEL_LINES );
	srv_redraw_window( p->win );
}

/**
  * @brief  Mouse button press.
  * @param  c Client.
  * @param  x Column.
  * @param  y Row.
  * @param  button 0 left, 1 middle, 2 right.
  * @param  state Control key state.
  * @retval None.
  */
static void inp_press( wt_client *c, int x, int y, int button, uint32_t state )
{
	wt_window *w = c->sess->cur;
	int wy = y - ren_window_row( c ), i, mode;
	uint64_t now = util_now_ms();
	lay_cell *edge;
	wt_pane *p;

	if ( button == 0 )
	{
		if ( now - c->click_time < INP_CLICK_MS && x == c->click_x && y == c->click_y )
		{
			c->click_count++;
		}
		else
		{
			c->click_count = 1;
		}
		c->click_time = now;
		c->click_x = x;
		c->click_y = y;
	}

	if ( y == ren_status_row( c ) )
	{
		if ( button == 0 && opt_flag( "mouse" ) )
		{
			for ( i = 0; i < c->nranges; i++ )
			{
				if ( x >= c->ranges[i].x0 && x < c->ranges[i].x1 )
				{
					int k;

					// The window may have gone since the status line was drawn.
					for ( k = 0; k < c->sess->nwins; k++ )
					{
						if ( c->sess->wins[k]->id == c->ranges[i].wid )
						{
							srv_session_select( c->sess, c->sess->wins[k] );
						}
					}
					break;
				}
			}
		}
		return;
	}
	if ( w == NULL )
	{
		return;
	}
	p = inp_pane_at( c, x, wy );
	if ( p == NULL )
	{
		edge = w->zoomed == NULL && wy >= 0 ? lay_edge_at( w->root, x, wy ) : NULL;
		if ( edge != NULL && button == 0 && opt_flag( "mouse" ) )
		{
			// Remember where the border is, not the layout cell: the tree can
			// be rebuilt (a pane exits, another client changes the layout)
			// while the button is held.
			c->drag = WT_DRAG_BORDER;
			c->drag_win = w->id;
			c->drag_x = x;
			c->drag_y = wy;
		}
		return;
	}
	if ( opt_flag( "mouse" ) && w->active != p )
	{
		srv_window_select( w, p );
	}
	if ( inp_wants_mouse( p, state ) )
	{
		inp_mouse_send( p, button, x - p->xoff, wy - p->yoff, 0, 0, state );
		c->drag = WT_DRAG_PASS;
		c->drag_pane = p;
		c->drag_button = button;
		return;
	}
	if ( !opt_flag( "mouse" ) )
	{
		return;
	}
	if ( button == 2 || button == 1 )
	{
		if ( button == 2 && strcmp( opt_str( "mouse-right-click" ), "menu" ) == 0 )
		{
			const key_binding *b = key_lookup( "prefix", '>' );

			if ( b != NULL )
			{
				inp_run( c, b->cmd );
			}
		}
		else if ( button == 2 && p->copy != NULL && p->copy->mouse_sel
		       && strcmp( opt_str( "mouse-right-click" ), "paste" ) == 0 )
		{
			// With a selection waiting, the right button copies it, as in
			// the Windows console and Windows Terminal.
			inp_copy_selection( p );
		}
		else if ( button == 1 || strcmp( opt_str( "mouse-right-click" ), "paste" ) == 0 )
		{
			if ( p->copy != NULL )
			{
				copy_exit( p );
			}
			inp_paste_clipboard( c, p );
		}
		return;
	}
	c->drag_pane = p;
	c->drag_x = x - p->xoff;
	c->drag_y = wy - p->yoff;
	if ( c->click_count >= 2 )
	{
		// Double click selects a word, triple click a line, as tmux does;
		// copied at once (mouse-copy release) or on Enter.
		mode = c->click_count == 2 ? COPY_SEL_WORD : COPY_SEL_LINE;
		if ( p->copy == NULL )
		{
			copy_enter( p, COPY_BY_MOUSE );
		}
		copy_mouse_start( p, c->drag_x, c->drag_y, mode );
		c->drag = WT_DRAG_NONE;
		if ( inp_copy_on_release() )
		{
			inp_copy_selection( p );
		}
		else
		{
			inp_hold_selection( c, p );
		}
		return;
	}
	// A plain click only clears a selection (and leaves copy mode if the
	// mouse entered it); a selection starts once the mouse actually moves
	// (see WT_DRAG_CLICK in inp_motion).
	if ( p->copy != NULL && p->copy->sel_active )
	{
		if ( p->copy->mouse_sel && p->copy->by_mouse )
		{
			copy_exit( p );
		}
		else
		{
			p->copy->sel_active = 0;
			p->copy->mouse_sel = 0;
		}
		srv_redraw_window( w );
	}
	c->drag = WT_DRAG_CLICK;
}

/**
  * @brief  Mouse motion.
  * @param  c Client.
  * @param  x Column.
  * @param  y Row.
  * @param  state Control key state.
  * @retval None.
  */
static void inp_motion( wt_client *c, int x, int y, uint32_t state )
{
	wt_window *w = c->sess->cur;
	int wy = y - ren_window_row( c ), delta, moved, across;
	wt_pane *p = c->drag_pane;
	lay_cell *cell;

	switch ( c->drag )
	{
		case WT_DRAG_BORDER:
			// Find the border again each time; give up if it is gone.
			cell = w != NULL && w->id == c->drag_win && w->zoomed == NULL
			     ? lay_edge_at( w->root, c->drag_x, c->drag_y ) : NULL;
			if ( cell == NULL || cell->parent == NULL )
			{
				c->drag = WT_DRAG_NONE;
				return;
			}
			across = cell->parent->type == LAY_LEFTRIGHT;
			delta = across ? x - c->drag_x : wy - c->drag_y;
			if ( delta == 0 )
			{
				return;
			}
			moved = lay_move_edge( cell, delta );
			if ( across )
			{
				c->drag_x += moved;
			}
			else
			{
				c->drag_y += moved;
			}
			if ( moved != 0 )
			{
				srv_window_layout_changed( w );
				srv_changed();
			}
			return;

		case WT_DRAG_CLICK:
			if ( p == NULL || ( x - p->xoff == c->drag_x && wy - p->yoff == c->drag_y ) )
			{
				return;
			}
			copy_enter( p, COPY_BY_MOUSE );
			p->copy->mouse_sel = 0;  // set again when the button is released
			copy_mouse_start( p, c->drag_x, c->drag_y, COPY_SEL_CHAR );
			c->drag = WT_DRAG_SELECT;
			copy_mouse_extend( p, x - p->xoff, wy - p->yoff );
			srv_redraw_window( p->win );
			return;

		case WT_DRAG_SELECT:
			if ( p != NULL && p->copy != NULL )
			{
				copy_mouse_extend( p, x - p->xoff, wy - p->yoff );
				srv_redraw_window( p->win );
			}
			return;

		case WT_DRAG_PASS:
			if ( p != NULL )
			{
				inp_mouse_send( p, c->drag_button, x - p->xoff, wy - p->yoff, 0, 1, state );
			}
			return;

		default:
			p = inp_pane_at( c, x, wy );
			if ( p != NULL && p->term->mouse_mode == VT_MOUSE_ANY && inp_wants_mouse( p, state ) )
			{
				inp_mouse_send( p, 3, x - p->xoff, wy - p->yoff, 0, 1, state );
			}
			return;
	}
}

/**
  * @brief  Mouse button release.
  * @param  c Client.
  * @param  x Column.
  * @param  y Row.
  * @param  button 0 left, 1 middle, 2 right.
  * @param  state Control key state.
  * @retval None.
  */
static void inp_release( wt_client *c, int x, int y, int button, uint32_t state )
{
	int wy = y - ren_window_row( c );
	wt_pane *p = c->drag_pane;

	if ( c->drag == WT_DRAG_PASS && p != NULL )
	{
		inp_mouse_send( p, button, x - p->xoff, wy - p->yoff, 1, 0, state );
	}
	else if ( c->drag == WT_DRAG_SELECT && p != NULL && p->copy != NULL && button == 0 )
	{
		if ( inp_copy_on_release() )
		{
			inp_copy_selection( p );  // tmux's default MouseDragEnd1Pane
		}
		else
		{
			inp_hold_selection( c, p );
		}
	}
	else if ( c->drag == WT_DRAG_NONE )
	{
		p = inp_pane_at( c, x, wy );
		if ( inp_wants_mouse( p, state ) )
		{
			inp_mouse_send( p, button, x - p->xoff, wy - p->yoff, 1, 0, state );
		}
	}
	c->drag = WT_DRAG_NONE;
	c->drag_win = -1;
	c->drag_pane = NULL;
}

/**
  * @brief  Handle one console mouse event.
  * @param  c Client.
  * @param  ev Event.
  * @retval None.
  */
static void inp_mouse( wt_client *c, const proto_event *ev )
{
	static const uint32_t bits[3] = { INP_BTN_LEFT, INP_BTN_MIDDLE, INP_BTN_RIGHT };
	uint32_t now_b = ev->buttons & 0xFFFFu, prev = c->mouse_buttons;
	int i, x = ev->x, y = ev->y;

	if ( c->sess == NULL )
	{
		return;
	}
	if ( ev->flags & INP_MOUSE_WHEEL )
	{
		int up = (int16_t)( ev->buttons >> 16 ) > 0;

		if ( c->overlay != NULL && menu_mouse( c, x, y, up ? 64 : 65 ) )
		{
			return;
		}
		inp_wheel( c, x, y, up, ev->state );
		return;
	}
	c->mouse_buttons = now_b;
	for ( i = 0; i < 3; i++ )
	{
		if ( ( now_b & bits[i] ) && !( prev & bits[i] ) )
		{
			if ( c->overlay != NULL )
			{
				if ( menu_mouse( c, x, y, i ) )
				{
					continue;
				}
			}
			inp_press( c, x, y, i, ev->state );
		}
		// A menu item or a binding run by the click may have killed the
		// session or detached the client; the rest of this event has no
		// session to act on.
		if ( c->sess == NULL || ( c->flags & WT_CF_GONE ) )
		{
			return;
		}
	}
	if ( ( ev->flags & INP_MOUSE_MOVED ) && c->overlay == NULL )
	{
		inp_motion( c, x, y, ev->state );
	}
	for ( i = 0; i < 3; i++ )
	{
		if ( !( now_b & bits[i] ) && ( prev & bits[i] ) )
		{
			inp_release( c, x, y, i, ev->state );
		}
	}
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void inp_events( wt_client *c, const proto_event *ev, int n )
{
	wt_pane *p;
	uint32_t cp;
	key_code key;
	int i, r;

	for ( i = 0; i < n && !( c->flags & WT_CF_GONE ); i++ )
	{
		switch ( ev[i].type )
		{
			case PROTO_EV_KEY:
				if ( !ev[i].down )
				{
					break;
				}
				cp = ev[i].ch;
				if ( cp >= 0xD800 && cp <= 0xDBFF )
				{
					c->surrogate = cp;
					break;
				}
				if ( cp >= 0xDC00 && cp <= 0xDFFF )
				{
					if ( c->surrogate == 0 )
					{
						break;
					}
					cp = 0x10000 + ( ( c->surrogate - 0xD800 ) << 10 ) + ( cp - 0xDC00 );
					c->surrogate = 0;
				}
				key = key_from_console( ev[i].vk, cp, ev[i].state );
				if ( key == KEY_NONE )
				{
					break;
				}
				for ( r = 0; r < ( ev[i].repeat > 0 ? ev[i].repeat : 1 ); r++ )
				{
					inp_key( c, key );
				}
				break;

			case PROTO_EV_MOUSE:
				inp_mouse( c, &ev[i] );
				break;

			case PROTO_EV_FOCUS:
				p = srv_client_pane( c );
				if ( p != NULL && p->term->mode_focus && opt_flag( "focus-events" ) )
				{
					inp_flush();
					srv_pane_write( p, ev[i].down ? "\x1b[I" : "\x1b[O", 3 );
				}
				break;

			default:
				break;
		}
	}
	inp_flush();
}

void inp_flush_keys( void )
{
	inp_flush();
}

void inp_key( wt_client *c, key_code key )
{
	wt_pane *p = srv_client_pane( c );
	const key_binding *b;
	key_code prefix, prefix2;
	uint64_t now = util_now_ms();
	char table[32];
	int repeating;

	if ( c->message != NULL )
	{
		free( c->message );
		c->message = NULL;
		c->dirty = 1;
	}
	if ( c->overlay != NULL )
	{
		inp_flush();
		menu_key( c, key );
		return;
	}
	if ( c->repeat_until != 0 && now > c->repeat_until )
	{
		c->repeat_until = 0;
		c->key_table[0] = '\0';
		c->dirty = 1;
	}
	if ( c->key_table[0] != '\0' )
	{
		util_strlcpy( table, c->key_table, sizeof table );
		b = key_lookup( table, key );
		repeating = c->repeat_until != 0;
		if ( b == NULL || ( repeating && !b->repeat ) )
		{
			c->key_table[0] = '\0';
			c->repeat_until = 0;
			c->dirty = 1;
			if ( !repeating )
			{
				return;  // unbound key after the prefix is swallowed, as in tmux
			}
		}
		else
		{
			if ( b->repeat )
			{
				c->repeat_until = now + (uint64_t)opt_num( "repeat-time" );
			}
			else
			{
				c->key_table[0] = '\0';
				c->repeat_until = 0;
			}
			c->dirty = 1;
			inp_run( c, b->cmd );
			return;
		}
	}

	prefix = key_parse( opt_str( "prefix" ) );
	prefix2 = key_parse( opt_str( "prefix2" ) );
	if ( ( key == prefix && prefix != KEY_NONE ) || ( key == prefix2 && prefix2 != KEY_NONE ) )
	{
		inp_flush();
		util_strlcpy( c->key_table, "prefix", sizeof c->key_table );
		c->repeat_until = 0;
		c->dirty = 1;
		return;
	}
	if ( p != NULL && p->copy != NULL && p->copy->mouse_sel && inp_selection_key( p, key ) )
	{
		return;
	}
	if ( p != NULL && p->copy != NULL )
	{
		b = key_lookup( strcmp( opt_str( "mode-keys" ), "vi" ) == 0 ? "copy-mode-vi" : "copy-mode", key );
		if ( b != NULL )
		{
			inp_run( c, b->cmd );
		}
		return;
	}
	b = key_lookup( "root", key );
	if ( b != NULL )
	{
		inp_run( c, b->cmd );
		return;
	}
	if ( p != NULL && !p->dead )
	{
		inp_send_key( p, key );
	}
}
