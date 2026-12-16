//  Description:
//
//		render.c -- compose what a client sees and send the difference.
//
//		Borders are drawn from a coverage map of the window: every cell not
//		covered by a pane is a border cell, and its box-drawing character is
//		chosen from which of its four neighbours are border cells too.  That
//		gives correct joints (├ ┬ ┼ ...) for any layout without having to
//		walk the layout tree.
//
//		The client terminal runs with autowrap off (see client.c), so
//		writing the bottom-right cell never scrolls the screen.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "copy.h"
#include "format.h"
#include "menu.h"
#include "options.h"
#include "render.h"
#include "shells.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define REN_STYLE_MASK  ( (uint16_t)~( VT_ATTR_WIDE | VT_ATTR_TAIL ) )

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

/** One window's entry in the status line. */
typedef struct
{
	char      *text;
	fmt_style  st;
	int        width;
	wt_window *w;
} ren_entry;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

// Box drawing by neighbour mask: bit 0 up, 1 down, 2 left, 3 right.
static const uint32_t ren_box_chars[16] =
{
	0x00B7, 0x2502, 0x2502, 0x2502, 0x2500, 0x2518, 0x2510, 0x2524,
	0x2500, 0x2514, 0x250C, 0x251C, 0x2500, 0x2534, 0x252C, 0x253C
};

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void ren_strip_controls( char *s );
static void ren_cell_style( vt_cell *cell, const fmt_style *st );
static void ren_unpair( ren_frame *f, int x, int y );
static int ren_styled_skip( ren_frame *f, int x, int y, int maxw, int skip, const char *s,
                            fmt_style *st, const fmt_style *base );
static void ren_apply_style_text( const char *text, size_t len, fmt_style *st, const fmt_style *base );
static void ren_window( wt_client *c, ren_frame *f, wt_window *w, int wy0 );
static void ren_pane( ren_frame *f, wt_pane *p, int wy0, int maxx, int maxy );
static void ren_status( wt_client *c, ren_frame *f, int row );
static void ren_sgr( util_buf *out, const vt_cell *cell );
static int ren_same_style( const vt_cell *a, const vt_cell *b );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Remove control characters (C0, DEL, UTF-8 C1) from a string in place.
  *
  * The window title is sent inside an OSC string to the outer terminal;
  * a BEL, ESC or 8-bit ST in it (pane titles and directories reach it
  * through formats) would end that string and start another sequence.
  *
  * @param  s String.
  * @retval None.
  */
static void ren_strip_controls( char *s )
{
	unsigned char *r = (unsigned char *)s, *w = (unsigned char *)s;

	while ( *r != '\0' )
	{
		if ( r[0] == 0xC2 && r[1] >= 0x80 && r[1] <= 0x9F )
		{
			r += 2;
		}
		else if ( *r < 0x20 || *r == 0x7F )
		{
			r++;
		}
		else
		{
			*w++ = *r++;
		}
	}
	*w = '\0';
}

/**
  * @brief  Set a cell's colours and attributes from a style.
  * @param  cell Cell.
  * @param  st Style.
  * @retval None.
  */
static void ren_cell_style( vt_cell *cell, const fmt_style *st )
{
	cell->fg = st->fg;
	cell->bg = st->bg;
	cell->attr = (uint16_t)( ( cell->attr & ( VT_ATTR_WIDE | VT_ATTR_TAIL ) ) | ( st->attr & REN_STYLE_MASK ) );
}

/**
  * @brief  If a cell is half of a wide character, blank the other half.
  * @param  f Frame.
  * @param  x Column of the cell about to be overwritten.
  * @param  y Row.
  * @retval None.
  */
static void ren_unpair( ren_frame *f, int x, int y )
{
	vt_cell *cell;

	if ( x < 0 || y < 0 || x >= f->sx || y >= f->sy )
	{
		return;
	}
	cell = &f->cells[y * f->sx + x];
	if ( ( cell->attr & VT_ATTR_TAIL ) && x > 0 )
	{
		cell[-1].ch = ' ';
		cell[-1].attr &= (uint16_t)~VT_ATTR_WIDE;
	}
	else if ( ( cell->attr & VT_ATTR_WIDE ) && x + 1 < f->sx )
	{
		cell[1].ch = ' ';
		cell[1].attr &= (uint16_t)~VT_ATTR_TAIL;
	}
}

/**
  * @brief  Apply the inside of a #[...] to a style; "default" means the base style.
  * @param  text Style text.
  * @param  len Length.
  * @param  st Style to change.
  * @param  base Style "default" returns to.
  * @retval None.
  */
static void ren_apply_style_text( const char *text, size_t len, fmt_style *st, const fmt_style *base )
{
	char word[64];
	size_t i = 0, n;

	while ( i < len )
	{
		while ( i < len && ( text[i] == ',' || text[i] == ' ' ) )
		{
			i++;
		}
		for ( n = 0; i + n < len && text[i + n] != ',' && text[i + n] != ' '; n++ )
		{
		}
		if ( n == 0 )
		{
			break;
		}
		if ( n >= sizeof word )
		{
			n = sizeof word - 1;
		}
		memcpy( word, text + i, n );
		word[n] = '\0';
		i += n;
		if ( strcmp( word, "default" ) == 0 )
		{
			*st = *base;
		}
		else
		{
			fmt_style_parse( word, st );
		}
	}
}

/**
  * @brief  Draw styled text, skipping its first columns (status scrolling).
  * @param  f Frame.
  * @param  x Start column.
  * @param  y Row.
  * @param  maxw Maximum columns to draw.
  * @param  skip Columns of the text to skip first.
  * @param  s Text with #[...] sequences.
  * @param  st Current style, updated.
  * @param  base Style "#[default]" returns to.
  * @retval Columns drawn.
  */
static int ren_styled_skip( ren_frame *f, int x, int y, int maxw, int skip, const char *s,
                            fmt_style *st, const fmt_style *base )
{
	size_t len = strlen( s ), i = 0;
	const char *end;
	uint32_t cp;
	int k, cw, drawn = 0;

	while ( i < len && drawn < maxw )
	{
		if ( s[i] == '#' && s[i + 1] == '[' )
		{
			end = strchr( s + i + 2, ']' );
			if ( end != NULL )
			{
				ren_apply_style_text( s + i + 2, (size_t)( end - s - i - 2 ), st, base );
				i = (size_t)( end - s ) + 1;
				continue;
			}
		}
		// "##" is a literal '#' (status formats double the '#' of values
		// so text from a pane cannot pose as a style).
		k = s[i] == '#' && s[i + 1] == '#' ? 2 : util_utf8_decode( s + i, len - i, &cp );
		if ( k <= 0 )
		{
			break;
		}
		if ( k == 2 && s[i] == '#' )
		{
			cp = '#';
		}
		i += (size_t)k;
		cw = util_wcwidth( cp );
		if ( cw == 0 )
		{
			continue;
		}
		if ( skip > 0 )
		{
			skip -= cw;
			continue;
		}
		if ( drawn + cw > maxw )
		{
			break;
		}
		ren_put( f, x + drawn, y, cp, st );
		drawn += cw;
	}
	return drawn;
}

/**
  * @brief  Draw one pane's content (terminal or copy-mode view).
  * @param  f Frame.
  * @param  p Pane.
  * @param  wy0 Frame row of the window's top.
  * @param  maxx Window width (clip).
  * @param  maxy Window height (clip).
  * @retval None.
  */
static void ren_pane( ren_frame *f, wt_pane *p, int wy0, int maxx, int maxy )
{
	const sh_profile *prof = sh_find( p->profile );
	fmt_style mode, own;
	vt_cell cell, *dst;
	char pos[32];
	int r, x, fx, fy, top, absy, hist = vt_history_size( p->term ), n;

	fmt_style_option( "mode-style", &mode );
	// The profile's colours (Windows PowerShell's blue) stand in for the
	// default ones, as they do in that shell's own console window.
	fmt_style_default( &own );
	if ( prof != NULL && prof->style[0] != '\0' )
	{
		fmt_style_parse( prof->style, &own );
	}
	top = p->copy != NULL ? p->copy->top : hist;
	for ( r = 0; r < p->sy && p->yoff + r < maxy; r++ )
	{
		fy = wy0 + p->yoff + r;
		if ( fy < 0 || fy >= f->sy )
		{
			continue;
		}
		absy = top + r;
		for ( x = 0; x < p->sx && p->xoff + x < maxx; x++ )
		{
			fx = p->xoff + x;
			if ( fx >= f->sx )
			{
				break;
			}
			vt_get_cell( p->term, x, absy, &cell );
			if ( p->term->mode_reverse )
			{
				cell.attr ^= VT_ATTR_REVERSE;
			}
			// A wide character cut by the pane edge would spill into the border.
			if ( ( ( cell.attr & VT_ATTR_WIDE ) && ( x + 1 >= p->sx || fx + 1 >= f->sx ) )
			  || ( ( cell.attr & VT_ATTR_TAIL ) && x == 0 ) )
			{
				cell.ch = ' ';
				cell.attr &= (uint16_t)~( VT_ATTR_WIDE | VT_ATTR_TAIL );
			}
			if ( cell.ch == 0 && !( cell.attr & VT_ATTR_TAIL ) )
			{
				cell.ch = ' ';
			}
			if ( cell.fg == VT_COLOR_DEFAULT )
			{
				cell.fg = own.fg;
			}
			if ( cell.bg == VT_COLOR_DEFAULT )
			{
				cell.bg = own.bg;
			}
			if ( p->copy != NULL && copy_is_selected( p, x, absy ) )
			{
				ren_cell_style( &cell, &mode );
			}
			dst = &f->cells[fy * f->sx + fx];
			*dst = cell;
		}
	}
	if ( p->copy != NULL )
	{
		copy_position( p, pos, sizeof pos );
		n = (int)strlen( pos );
		if ( n <= p->sx )
		{
			ren_text( f, p->xoff + p->sx - n, wy0 + p->yoff, n, pos, &mode );
		}
	}
}

/**
  * @brief  Draw a window: panes and borders.
  * @param  c Client.
  * @param  f Frame.
  * @param  w Window.
  * @param  wy0 Frame row of the window's top.
  * @retval None.
  */
static void ren_window( wt_client *c, ren_frame *f, wt_window *w, int wy0 )
{
	fmt_style bst, ast, dots;
	uint8_t *mask;
	wt_pane *p, *act = w->zoomed != NULL ? w->zoomed : w->active;
	int sx = UTIL_MIN( w->sx, f->sx ), sy = UTIL_MIN( w->sy, f->sy - wy0 ), x, y, i, m, active;

	(void)c;
	if ( sy <= 0 || sx <= 0 )
	{
		return;
	}
	fmt_style_option( "pane-border-style", &bst );
	fmt_style_option( "pane-active-border-style", &ast );
	fmt_style_default( &dots );

	// Area of a larger client outside the (smaller) window.
	for ( y = wy0; y < f->sy && y < wy0 + ( f->sy - wy0 ); y++ )
	{
		for ( x = 0; x < f->sx; x++ )
		{
			if ( x >= w->sx || y - wy0 >= w->sy )
			{
				ren_put( f, x, y, 0x00B7, &dots );
			}
		}
	}

	if ( w->zoomed != NULL )
	{
		ren_pane( f, w->zoomed, wy0, sx, sy );
		return;
	}

	mask = util_calloc( (size_t)sx * (size_t)sy, 1 );
	for ( i = 0; i < w->npanes; i++ )
	{
		p = w->panes[i];
		for ( y = p->yoff; y < p->yoff + p->sy && y < sy; y++ )
		{
			for ( x = p->xoff; x < p->xoff + p->sx && x < sx; x++ )
			{
				mask[y * sx + x] = 1;
			}
		}
	}
	for ( y = 0; y < sy; y++ )
	{
		for ( x = 0; x < sx; x++ )
		{
			if ( mask[y * sx + x] )
			{
				continue;
			}
			m = 0;
			if ( y > 0 && !mask[( y - 1 ) * sx + x] )
			{
				m |= 1;
			}
			if ( y + 1 < sy && !mask[( y + 1 ) * sx + x] )
			{
				m |= 2;
			}
			if ( x > 0 && !mask[y * sx + x - 1] )
			{
				m |= 4;
			}
			if ( x + 1 < sx && !mask[y * sx + x + 1] )
			{
				m |= 8;
			}
			active = act != NULL && x >= act->xoff - 1 && x <= act->xoff + act->sx
			      && y >= act->yoff - 1 && y <= act->yoff + act->sy && w->npanes > 1;
			ren_put( f, x, wy0 + y, ren_box_chars[m], active ? &ast : &bst );
		}
	}
	free( mask );
	for ( i = 0; i < w->npanes; i++ )
	{
		ren_pane( f, w->panes[i], wy0, sx, sy );
	}
}

/**
  * @brief  Draw the status line: status-left, window list, status-right.
  * @param  c Client.
  * @param  f Frame.
  * @param  row Frame row.
  * @retval None.
  */
static void ren_status( wt_client *c, ren_frame *f, int row )
{
	wt_session *s = c->sess;
	fmt_style base, st, ws;
	ren_entry *e;
	fmt_ctx fc;
	const char *justify = opt_str( "status-justify" ), *sep = opt_str( "window-status-separator" );
	char *left, *right;
	int i, n, lw, rw, avail, total = 0, x0, x, cur_x0 = 0, cur_x1 = 0, offset = 0, sepw, w, drawn, ll, rl;

	fmt_style_option( "status-style", &base );
	ren_fill( f, 0, row, f->sx, 1, &base );
	c->nranges = 0;
	if ( s == NULL )
	{
		return;
	}
	fmt_ctx_fill( &fc, c, s, NULL, NULL );
	fc.status = 1;  // styled text: values cannot carry styles (fmt_add_value)

	left = fmt_expand( opt_str( "status-left" ), &fc, 1 );
	right = fmt_expand( opt_str( "status-right" ), &fc, 1 );
	ll = opt_num( "status-left-length" );
	rl = opt_num( "status-right-length" );
	lw = UTIL_MIN( ren_styled_width( left ), ll );
	rw = UTIL_MIN( ren_styled_width( right ), rl );
	if ( lw + rw > f->sx )
	{
		rw = UTIL_MAX( 0, f->sx - lw );
	}

	st = base;
	fmt_style_parse( opt_str( "status-left-style" ), &st );
	lw = ren_styled_skip( f, 0, row, lw, 0, left, &st, &base );
	st = base;
	fmt_style_parse( opt_str( "status-right-style" ), &st );
	ren_styled_skip( f, f->sx - rw, row, rw, 0, right, &st, &base );

	// Window list.
	n = s->nwins;
	e = util_calloc( (size_t)( n > 0 ? n : 1 ), sizeof *e );
	sepw = util_str_width( sep );
	for ( i = 0; i < n; i++ )
	{
		wt_window *win = s->wins[i];
		const char *fmtopt = win == s->cur ? "window-status-current-format" : "window-status-format";

		fmt_ctx_fill( &fc, c, s, win, NULL );
		fc.status = 1;
		e[i].text = fmt_expand( opt_str( fmtopt ), &fc, 1 );
		e[i].w = win;
		ws = base;
		fmt_style_parse( opt_str( "window-status-style" ), &ws );
		if ( win == s->cur )
		{
			fmt_style_parse( opt_str( "window-status-current-style" ), &ws );
		}
		else if ( win == s->last )
		{
			fmt_style_parse( opt_str( "window-status-last-style" ), &ws );
		}
		if ( win != s->cur && ( win->flags & WT_WINF_BELL ) )
		{
			fmt_style_parse( opt_str( "window-status-bell-style" ), &ws );
		}
		else if ( win != s->cur && ( win->flags & WT_WINF_ACTIVITY ) )
		{
			fmt_style_parse( opt_str( "window-status-activity-style" ), &ws );
		}
		e[i].st = ws;
		e[i].width = ren_styled_width( e[i].text );
		if ( win == s->cur )
		{
			cur_x0 = total;
			cur_x1 = total + e[i].width;
		}
		total += e[i].width + ( i + 1 < n ? sepw : 0 );
	}
	avail = f->sx - lw - rw;
	x0 = lw;
	if ( total <= avail )
	{
		if ( strcmp( justify, "centre" ) == 0 || strcmp( justify, "absolute-centre" ) == 0 )
		{
			x0 = lw + ( avail - total ) / 2;
		}
		else if ( strcmp( justify, "right" ) == 0 )
		{
			x0 = lw + avail - total;
		}
	}
	else if ( avail > 2 )
	{
		// Too long: scroll so the current window is visible, with < > markers.
		if ( cur_x1 > avail - 1 )
		{
			offset = cur_x1 - ( avail - 1 );
		}
		if ( cur_x0 < offset + 1 )
		{
			offset = UTIL_MAX( 0, cur_x0 - 1 );
		}
	}
	x = 0;
	for ( i = 0; i < n && avail > 0; i++ )
	{
		int start = x - offset, vis0, vis1;

		w = e[i].width;
		vis0 = UTIL_MAX( start, 0 );
		vis1 = UTIL_MIN( start + w, avail );
		if ( vis1 > vis0 )
		{
			st = e[i].st;
			drawn = ren_styled_skip( f, x0 + vis0, row, vis1 - vis0, vis0 - start, e[i].text, &st, &e[i].st );
			if ( c->nranges < (int)UTIL_ARRAY_LEN( c->ranges ) )
			{
				c->ranges[c->nranges].x0 = x0 + vis0;
				c->ranges[c->nranges].x1 = x0 + vis0 + drawn;
				c->ranges[c->nranges].wid = e[i].w->id;
				c->nranges++;
			}
		}
		x += w;
		if ( i + 1 < n )
		{
			start = x - offset;
			if ( start >= 0 && start + sepw <= avail )
			{
				st = base;
				ren_styled_skip( f, x0 + start, row, sepw, 0, sep, &st, &base );
			}
			x += sepw;
		}
	}
	if ( total > avail && avail > 2 )
	{
		if ( offset > 0 )
		{
			ren_put( f, x0, row, '<', &base );
		}
		if ( total - offset > avail )
		{
			ren_put( f, x0 + avail - 1, row, '>', &base );
		}
	}
	for ( i = 0; i < n; i++ )
	{
		free( e[i].text );
	}
	free( e );
	free( left );
	free( right );
}

/**
  * @brief  Append an SGR sequence for a cell's style.
  * @param  out Buffer.
  * @param  cell Cell.
  * @retval None.
  */
static void ren_sgr( util_buf *out, const vt_cell *cell )
{
	static const struct { uint16_t bit; const char *code; } attrs[] =
	{
		{ VT_ATTR_BOLD, ";1" }, { VT_ATTR_DIM, ";2" }, { VT_ATTR_ITALIC, ";3" },
		{ VT_ATTR_UNDERLINE, ";4" }, { VT_ATTR_BLINK, ";5" }, { VT_ATTR_REVERSE, ";7" },
		{ VT_ATTR_HIDDEN, ";8" }, { VT_ATTR_STRIKE, ";9" },
	};
	uint32_t v;
	size_t i;

	util_buf_adds( out, "\x1b[0" );
	for ( i = 0; i < UTIL_ARRAY_LEN( attrs ); i++ )
	{
		if ( cell->attr & attrs[i].bit )
		{
			util_buf_adds( out, attrs[i].code );
		}
	}
	v = VT_COLOR_VALUE( cell->fg );
	if ( VT_COLOR_KIND( cell->fg ) == 1 )
	{
		if ( v < 8 )
		{
			util_buf_addf( out, ";%u", 30 + v );
		}
		else if ( v < 16 )
		{
			util_buf_addf( out, ";%u", 90 + v - 8 );
		}
		else
		{
			util_buf_addf( out, ";38;5;%u", v );
		}
	}
	else if ( VT_COLOR_KIND( cell->fg ) == 2 )
	{
		util_buf_addf( out, ";38;2;%u;%u;%u", ( v >> 16 ) & 0xFF, ( v >> 8 ) & 0xFF, v & 0xFF );
	}
	v = VT_COLOR_VALUE( cell->bg );
	if ( VT_COLOR_KIND( cell->bg ) == 1 )
	{
		if ( v < 8 )
		{
			util_buf_addf( out, ";%u", 40 + v );
		}
		else if ( v < 16 )
		{
			util_buf_addf( out, ";%u", 100 + v - 8 );
		}
		else
		{
			util_buf_addf( out, ";48;5;%u", v );
		}
	}
	else if ( VT_COLOR_KIND( cell->bg ) == 2 )
	{
		util_buf_addf( out, ";48;2;%u;%u;%u", ( v >> 16 ) & 0xFF, ( v >> 8 ) & 0xFF, v & 0xFF );
	}
	util_buf_addc( out, 'm' );
}

/**
  * @brief  Compare the visible style of two cells.
  * @param  a Cell.
  * @param  b Cell.
  * @retval 1 if they draw with the same SGR.
  */
static int ren_same_style( const vt_cell *a, const vt_cell *b )
{
	return a->fg == b->fg && a->bg == b->bg && ( a->attr & REN_STYLE_MASK ) == ( b->attr & REN_STYLE_MASK );
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

int ren_status_row( const wt_client *c )
{
	if ( !opt_flag( "status" ) || c->sy < 2 )
	{
		return -1;
	}
	return strcmp( opt_str( "status-position" ), "top" ) == 0 ? 0 : c->sy - 1;
}

int ren_window_row( const wt_client *c )
{
	return ren_status_row( c ) == 0 ? 1 : 0;
}

void ren_put( ren_frame *f, int x, int y, uint32_t ch, const fmt_style *st )
{
	vt_cell *cell;
	int w = util_wcwidth( ch );

	if ( x < 0 || y < 0 || x >= f->sx || y >= f->sy )
	{
		return;
	}
	if ( w == 2 && x + 1 >= f->sx )
	{
		ch = ' ';
		w = 1;
	}
	// Overwriting half of a wide character blanks its other half, so the
	// diff never sends a head whose tail is gone (or the reverse).
	ren_unpair( f, x, y );
	if ( w == 2 )
	{
		ren_unpair( f, x + 1, y );
	}
	cell = &f->cells[y * f->sx + x];
	// No control characters reach the outer terminal, C1 included (an
	// 8-bit CSI or OSC there would start an escape sequence).
	cell->ch = ch < 0x20 || ( ch >= 0x7F && ch <= 0x9F ) ? ' ' : ch;
	cell->fg = st->fg;
	cell->bg = st->bg;
	cell->attr = (uint16_t)( st->attr & REN_STYLE_MASK );
	if ( w == 2 )
	{
		cell->attr |= VT_ATTR_WIDE;
		cell[1] = *cell;
		cell[1].ch = 0;
		cell[1].attr = (uint16_t)( ( cell->attr & REN_STYLE_MASK ) | VT_ATTR_TAIL );
	}
}

int ren_text( ren_frame *f, int x, int y, int maxw, const char *s, const fmt_style *st )
{
	size_t len = strlen( s ), i = 0;
	uint32_t cp;
	int k, cw, drawn = 0;

	while ( i < len )
	{
		k = util_utf8_decode( s + i, len - i, &cp );
		if ( k <= 0 )
		{
			break;
		}
		i += (size_t)k;
		cw = util_wcwidth( cp );
		if ( cw == 0 )
		{
			continue;
		}
		if ( drawn + cw > maxw )
		{
			break;
		}
		ren_put( f, x + drawn, y, cp, st );
		drawn += cw;
	}
	return drawn;
}

int ren_styled( ren_frame *f, int x, int y, int maxw, const char *s, fmt_style *st )
{
	fmt_style base = *st;

	return ren_styled_skip( f, x, y, maxw, 0, s, st, &base );
}

int ren_styled_width( const char *s )
{
	size_t len = strlen( s ), i = 0;
	const char *end;
	uint32_t cp;
	int k, w = 0;

	while ( i < len )
	{
		if ( s[i] == '#' && s[i + 1] == '[' && ( end = strchr( s + i + 2, ']' ) ) != NULL )
		{
			i = (size_t)( end - s ) + 1;
			continue;
		}
		if ( s[i] == '#' && s[i + 1] == '#' )
		{
			i += 2;  // a literal '#'
			w++;
			continue;
		}
		k = util_utf8_decode( s + i, len - i, &cp );
		if ( k <= 0 )
		{
			break;
		}
		i += (size_t)k;
		w += util_wcwidth( cp );
	}
	return w;
}

void ren_fill( ren_frame *f, int x, int y, int w, int h, const fmt_style *st )
{
	int i, j;

	for ( j = y; j < y + h; j++ )
	{
		for ( i = x; i < x + w; i++ )
		{
			ren_put( f, i, j, ' ', st );
		}
	}
}

void ren_box( ren_frame *f, int x, int y, int w, int h, const fmt_style *st )
{
	int i;

	for ( i = x + 1; i < x + w - 1; i++ )
	{
		ren_put( f, i, y, 0x2500, st );
		ren_put( f, i, y + h - 1, 0x2500, st );
	}
	for ( i = y + 1; i < y + h - 1; i++ )
	{
		ren_put( f, x, i, 0x2502, st );
		ren_put( f, x + w - 1, i, 0x2502, st );
	}
	ren_put( f, x, y, 0x250C, st );
	ren_put( f, x + w - 1, y, 0x2510, st );
	ren_put( f, x, y + h - 1, 0x2514, st );
	ren_put( f, x + w - 1, y + h - 1, 0x2518, st );
}

void ren_compose( wt_client *c, ren_frame *f )
{
	wt_session *s = c->sess;
	wt_window *w = s != NULL ? s->cur : NULL;
	wt_pane *p;
	fmt_style def, msg;
	int i, row, wy0;

	fmt_style_default( &def );
	for ( i = 0; i < f->sx * f->sy; i++ )
	{
		f->cells[i].ch = ' ';
		f->cells[i].fg = VT_COLOR_DEFAULT;
		f->cells[i].bg = VT_COLOR_DEFAULT;
		f->cells[i].attr = 0;
		f->cells[i].pad = 0;
	}
	f->cursor_on = 0;
	f->cursor_style = 0;
	row = ren_status_row( c );
	wy0 = ren_window_row( c );
	if ( w != NULL )
	{
		ren_window( c, f, w, wy0 );
		p = w->zoomed != NULL ? w->zoomed : w->active;
		if ( p != NULL )
		{
			if ( p->copy != NULL )
			{
				f->cx = p->xoff + p->copy->cx;
				f->cy = wy0 + p->yoff + p->copy->cy;
				f->cursor_on = 1;
			}
			else if ( p->term->mode_cursor_visible && !p->dead )
			{
				f->cx = p->xoff + p->term->cx;
				f->cy = wy0 + p->yoff + p->term->cy;
				f->cursor_on = 1;
				f->cursor_style = p->term->cursor_style;
			}
			if ( f->cx >= w->sx || f->cy - wy0 >= w->sy || f->cy >= f->sy || f->cx >= f->sx
			  || ( row >= 0 && f->cy == row ) )
			{
				f->cursor_on = 0;
			}
		}
	}
	if ( row >= 0 )
	{
		ren_status( c, f, row );
	}
	if ( c->message != NULL )
	{
		fmt_style_option( "message-style", &msg );
		row = row >= 0 ? row : f->sy - 1;
		ren_fill( f, 0, row, f->sx, 1, &msg );
		ren_text( f, 0, row, f->sx, c->message, &msg );
	}
	if ( c->overlay != NULL )
	{
		menu_draw( c, f );
	}
}

char *ren_frame_text( const ren_frame *f )
{
	util_buf b;
	size_t start;
	int x, y;

	util_buf_init( &b );
	for ( y = 0; y < f->sy; y++ )
	{
		start = b.len;
		for ( x = 0; x < f->sx; x++ )
		{
			if ( f->cells[y * f->sx + x].attr & VT_ATTR_TAIL )
			{
				continue;
			}
			util_buf_add_utf8( &b, f->cells[y * f->sx + x].ch != 0 ? f->cells[y * f->sx + x].ch : ' ' );
		}
		while ( b.len > start && b.data[b.len - 1] == ' ' )
		{
			b.data[--b.len] = '\0';
		}
		util_buf_addc( &b, '\n' );
	}
	return util_buf_detach( &b );
}

void ren_client( wt_client *c )
{
	ren_frame f;
	util_buf out;
	vt_cell *prev, *cell, last;
	fmt_ctx fc;
	char *title;
	int x, y, cx = -1, cy = -1, have_style = 0, full, n;

	memset( &f, 0, sizeof f );
	f.sx = c->sx;
	f.sy = c->sy;
	f.cells = util_calloc( (size_t)f.sx * (size_t)f.sy, sizeof *f.cells );
	ren_compose( c, &f );

	util_buf_init( &out );
	full = c->redraw || c->frame == NULL || c->frame_sx != f.sx || c->frame_sy != f.sy;
	util_buf_adds( &out, "\x1b[?25l" );
	if ( full )
	{
		util_buf_adds( &out, "\x1b[0m\x1b[H\x1b[2J" );
	}
	prev = full ? NULL : c->frame;
	memset( &last, 0, sizeof last );
	for ( y = 0; y < f.sy; y++ )
	{
		for ( x = 0; x < f.sx; x++ )
		{
			cell = &f.cells[y * f.sx + x];
			n = ( cell->attr & VT_ATTR_WIDE ) && x + 1 < f.sx && ( cell[1].attr & VT_ATTR_TAIL ) ? 2 : 1;
			if ( prev != NULL && memcmp( cell, &prev[y * f.sx + x], n * sizeof *cell ) == 0 )
			{
				x += n - 1;
				continue;
			}
			if ( cell->attr & VT_ATTR_TAIL )
			{
				// The wide character to its left was unchanged; repaint it whole.
				if ( x == 0 )
				{
					continue;
				}
				x--;
				cell = &f.cells[y * f.sx + x];
				n = 2;
				if ( !( cell->attr & VT_ATTR_WIDE ) )
				{
					x++;
					continue;
				}
			}
			if ( cx != x || cy != y )
			{
				util_buf_addf( &out, "\x1b[%d;%dH", y + 1, x + 1 );
			}
			if ( !have_style || !ren_same_style( cell, &last ) )
			{
				ren_sgr( &out, cell );
				last = *cell;
				have_style = 1;
			}
			util_buf_add_utf8( &out, cell->ch >= 0x20 ? cell->ch : ' ' );
			x += n - 1;
			cx = x + 1;
			cy = y;
		}
	}
	util_buf_adds( &out, "\x1b[0m" );
	if ( f.cursor_style != c->cursor_style )
	{
		util_buf_addf( &out, "\x1b[%d q", f.cursor_style );
		c->cursor_style = f.cursor_style;
	}
	if ( f.cursor_on )
	{
		util_buf_addf( &out, "\x1b[%d;%dH\x1b[?25h", f.cy + 1, f.cx + 1 );
	}
	if ( opt_flag( "set-titles" ) && c->sess != NULL )
	{
		fmt_ctx_fill( &fc, c, NULL, NULL, NULL );
		title = fmt_expand( opt_str( "set-titles-string" ), &fc, 1 );
		ren_strip_controls( title );
		if ( strcmp( title, c->title ) != 0 )
		{
			util_strlcpy( c->title, title, sizeof c->title );
			util_buf_addf( &out, "\x1b]2;%s\x07", title );
		}
		free( title );
	}
	srv_client_send( c, PROTO_OUTPUT, out.data, out.len );
	util_buf_free( &out );
	free( c->frame );
	c->frame = f.cells;
	c->frame_sx = f.sx;
	c->frame_sy = f.sy;
	c->redraw = 0;
	c->dirty = 0;
}
