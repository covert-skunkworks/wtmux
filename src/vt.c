//  Description:
//
//		vt.c -- the terminal emulator behind every pane.
//
//		The byte stream from the pseudo console runs through a VT500-style
//		state machine after Paul Williams' "A parser for DEC's ANSI-compatible
//		video terminals".  The states and what moves between them:
//
//		  state          entered by                 left by
//		  ground         CAN, SUB, any final byte   ESC
//		  escape         ESC (from any state)       final, '[', ']', 'P' ...
//		  escape-inter   0x20-0x2F after ESC        final 0x30-0x7E
//		  csi-entry      ESC [                      parameter, prefix, final
//		  csi-param      0-9 ; : or < = > ?         final 0x40-0x7E
//		  csi-inter      0x20-0x2F inside a CSI     final 0x40-0x7E
//		  csi-ignore     malformed CSI              final (not dispatched)
//		  osc-string     ESC ]                      BEL, or ESC (ESC \ is ST)
//		  dcs-entry      ESC P                      final -> dcs-pass
//		  dcs-pass       DCS final byte             ESC, CAN, SUB
//		  sos-ignore     ESC X, ESC ^, ESC _        ESC, CAN, SUB
//
//		Deliberate differences from the original diagram:
//
//		  - Bytes 0x80-0xFF are never C1 controls.  ConPTY speaks UTF-8, so
//		    in ground they are decoded as UTF-8 (malformed input becomes
//		    U+FFFD) and inside an OSC string they are collected as text.
//		  - ':' inside a CSI is a sub-parameter separator, so the ITU T.416
//		    colour forms (38:2::r:g:b) and 4:x underline styles work instead
//		    of discarding the whole sequence.
//		  - DCS passthrough and DCS ignore are one state: no DCS is
//		    implemented, so both just discard the payload until ST.
//
//		Printable ASCII in ground is copied into the line a run at a time,
//		which is what keeps "cat bigfile" from being parser-bound.
//
//		Scrolling moves vt_line structs, never cells.  A line scrolled off
//		the top of the main screen hands its cell array to the history ring
//		as is, and once the ring is full the evicted oldest line's array is
//		recycled as the new blank line, so steady-state scrolling does not
//		allocate at all.
//
//		The cursor never sits past the last column.  After the last column
//		is written it stays there with pending_wrap set (DECAWM's deferred
//		wrap); the next printable character performs the wrap.
//
//		CSI parameters are stored in t->params as
//
//		  bits 0-15   value (clamped to 65535)
//		  bit  16     EMPTY: no digits given, so the command's default applies
//		  bit  17     SUB: introduced by ':' (a sub-parameter of the previous)
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdlib.h>
#include <string.h>

#include "vt.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define VT_REPLY_MAX        4096  // replies (DA, DSR) collected before the server sends them

// Parser states.
#define VT_ST_GROUND        0
#define VT_ST_ESCAPE        1
#define VT_ST_ESCAPE_INTER  2
#define VT_ST_CSI_ENTRY     3
#define VT_ST_CSI_PARAM     4
#define VT_ST_CSI_INTER     5
#define VT_ST_CSI_IGNORE    6
#define VT_ST_OSC           7
#define VT_ST_DCS_ENTRY     8
#define VT_ST_DCS_PASS      9
#define VT_ST_SOS_IGNORE    10  // SOS, PM and APC strings

// CSI parameter encoding, see the file header.
#define VT_PARAM_VALUE      0xFFFF
#define VT_PARAM_EMPTY      0x10000
#define VT_PARAM_SUB        0x20000

#define VT_OSC_MAX          65536  // longest OSC payload kept, the rest dropped

#define VT_ATTR_HALVES      ( VT_ATTR_WIDE | VT_ATTR_TAIL )

#define VT_ATTR_SET( a, f ) ( ( a ) = (uint16_t)( ( a ) | ( f ) ) )
#define VT_ATTR_CLR( a, f ) ( ( a ) = (uint16_t)( ( a ) & ~( f ) ) )

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

// What a reset screen is made of.
static const vt_cell vt_cell_default =
{
	' ', VT_COLOR_DEFAULT, VT_COLOR_DEFAULT, 0, 0
};

// DEC special graphics (the VT100 line-drawing set) for 0x60 '`' .. 0x7E '~'.
static const uint16_t vt_dec_graphics[] =
{
	0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1,  // `abcdefg
	0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C, 0x23BA,  // hijklmno
	0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C,  // pqrstuvw
	0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,          // xyz{|}~
};

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static int vt_clamp( int v, int lo, int hi );
static void vt_fill( vt_cell *c, int n, const vt_cell *v );
static vt_cell vt_blank( const vt_term *t );
static void vt_line_init( vt_line *l, int cols );
static vt_line *vt_lines_new( int n, int cols );
static void vt_lines_free( vt_line *lines, int n );
static void vt_line_set_width( vt_line *l, int cols );
static void vt_cell_unwide( vt_cell *c );
static void vt_unwide( vt_line *l, int x0, int x1 );
static void vt_erase( vt_term *t, int y, int x0, int x1 );
static void vt_erase_lines( vt_term *t, int y0, int y1 );
static void vt_hist_push( vt_term *t, vt_line *l );
static void vt_reverse_lines( vt_line *l, int n );
static void vt_rotate( vt_line *l, int n, int k );
static void vt_scroll_up( vt_term *t, int top, int bottom, int n, int to_hist );
static void vt_scroll_down( vt_term *t, int top, int bottom, int n );
static void vt_index( vt_term *t );
static void vt_reverse_index( vt_term *t );
static void vt_move_to( vt_term *t, int x, int y );
static void vt_move_origin( vt_term *t, int x, int y );
static void vt_cursor_up( vt_term *t, int n );
static void vt_cursor_down( vt_term *t, int n );
static void vt_saved_reset( vt_saved *s );
static void vt_save_cursor( vt_term *t );
static void vt_restore_cursor( vt_term *t );
static void vt_tabs_reset( vt_term *t );
static void vt_tab_forward( vt_term *t, int n );
static void vt_tab_back( vt_term *t, int n );
static void vt_wrap( vt_term *t );
static uint32_t vt_map_charset( const vt_term *t, uint32_t cp );
static void vt_print( vt_term *t, uint32_t cp );
static void vt_print_ascii( vt_term *t, const unsigned char *s, size_t n );
static void vt_insert_cells( vt_term *t, int n );
static void vt_delete_cells( vt_term *t, int n );
static void vt_erase_display( vt_term *t, int mode );
static void vt_erase_line( vt_term *t, int mode );
static void vt_decaln( vt_term *t );
static void vt_set_alt( vt_term *t, int on );
static void vt_set_private_mode( vt_term *t, int mode, int on );
static void vt_set_ansi_mode( vt_term *t, int mode, int on );
static void vt_soft_reset( vt_term *t );
static void vt_clear_seq( vt_term *t );
static void vt_collect( vt_term *t, int c );
static void vt_csi_param( vt_term *t, int c );
static int vt_param( const vt_term *t, int i, int def );
static int vt_count( const vt_term *t, int i );
static int vt_sgr_next( const vt_term *t, int i );
static int vt_sgr_color( const vt_term *t, int i, uint32_t *out );
static void vt_sgr( vt_term *t );
static void vt_csi_dispatch( vt_term *t, int f );
static void vt_esc_dispatch( vt_term *t, int f );
static int vt_hex( int c );
static int vt_b64( int c );
static void vt_osc_title( vt_term *t, const char *s );
static int vt_cwd_ok( const char *path );
static void vt_cwd_from_posix( vt_term *t, const char *p );
static void vt_osc_cwd( vt_term *t, const char *s );
static void vt_osc_cwd_windows( vt_term *t, const char *s );
static void vt_osc_clip( vt_term *t, const char *s );
static void vt_osc_dispatch( vt_term *t );
static void vt_execute( vt_term *t, int c );
static int vt_utf8_need( int lead );
static void vt_put_cp( vt_term *t, uint32_t cp );
static void vt_utf8_byte( vt_term *t, int c );
static void vt_byte( vt_term *t, int c );
static int vt_resize_rows( vt_term *t, vt_line **pl, int nrows, int keep,
                           int to_hist );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Clamp a value to a range.
  * @param  v Value.
  * @param  lo Lowest allowed value.
  * @param  hi Highest allowed value (must be >= lo).
  * @retval v limited to lo .. hi.
  */
static int vt_clamp( int v, int lo, int hi )
{
	if ( v < lo )
	{
		return lo;
	}
	if ( v > hi )
	{
		return hi;
	}
	return v;
}

/**
  * @brief  Fill cells with one value.
  * @param  c First cell.
  * @param  n Number of cells.
  * @param  v Value to store in each.
  * @retval None.
  */
static void vt_fill( vt_cell *c, int n, const vt_cell *v )
{
	int i;

	for ( i = 0; i < n; i++ )
	{
		c[i] = *v;
	}
}

/**
  * @brief  The cell erase operations write.
  *
  * Erased cells take the current background colour (xterm's BCE), which
  * full-screen programs rely on to paint coloured areas with ED / EL.
  *
  * @param  t Terminal.
  * @retval A blank cell with the pen's background.
  */
static vt_cell vt_blank( const vt_term *t )
{
	vt_cell c = vt_cell_default;

	c.bg = t->pen.bg;
	return c;
}

/**
  * @brief  Allocate a blank line.
  * @param  l Line to initialise (its old contents are not freed).
  * @param  cols Number of cells.
  * @retval None.
  */
static void vt_line_init( vt_line *l, int cols )
{
	l->cells = util_malloc( (size_t)cols * sizeof *l->cells );
	l->ncells = cols;
	l->wrapped = 0;
	vt_fill( l->cells, cols, &vt_cell_default );
}

/**
  * @brief  Allocate an array of blank lines.
  * @param  n Number of lines.
  * @param  cols Cells per line.
  * @retval The new array.
  */
static vt_line *vt_lines_new( int n, int cols )
{
	vt_line *lines = util_calloc( (size_t)n, sizeof *lines );
	int i;

	for ( i = 0; i < n; i++ )
	{
		vt_line_init( &lines[i], cols );
	}
	return lines;
}

/**
  * @brief  Free an array of lines and their cells.
  * @param  lines Array, may be NULL.
  * @param  n Number of lines.
  * @retval None.
  */
static void vt_lines_free( vt_line *lines, int n )
{
	int i;

	if ( lines == NULL )
	{
		return;
	}
	for ( i = 0; i < n; i++ )
	{
		free( lines[i].cells );
	}
	free( lines );
}

/**
  * @brief  Truncate or extend a line to a new width.
  * @param  l Line.
  * @param  cols New number of cells.
  * @retval None.
  */
static void vt_line_set_width( vt_line *l, int cols )
{
	if ( l->ncells == cols )
	{
		return;
	}
	l->cells = util_realloc( l->cells, (size_t)cols * sizeof *l->cells );
	if ( cols > l->ncells )
	{
		vt_fill( l->cells + l->ncells, cols - l->ncells, &vt_cell_default );
	}
	else if ( l->cells[cols - 1].attr & VT_ATTR_WIDE )
	{
		vt_cell_unwide( &l->cells[cols - 1] );  // its right half was cut off
	}
	l->ncells = cols;
}

/**
  * @brief  Turn one half of a double-width character into a blank.
  * @param  c Cell.
  * @retval None.
  */
static void vt_cell_unwide( vt_cell *c )
{
	c->ch = ' ';
	VT_ATTR_CLR( c->attr, VT_ATTR_HALVES );
}

/**
  * @brief  Prepare cells x0 .. x1-1 to be overwritten or removed.
  *
  * A double-width character straddling either edge of the range would be
  * left with only one half; the surviving half is blanked.  With x0 == x1
  * this splits the line between x0-1 and x0 (used by ICH).
  *
  * @param  l Line.
  * @param  x0 First cell of the range.
  * @param  x1 One past the last cell of the range.
  * @retval None.
  */
static void vt_unwide( vt_line *l, int x0, int x1 )
{
	vt_cell *c = l->cells;

	if ( x0 > 0 && x0 < l->ncells && ( c[x0].attr & VT_ATTR_TAIL ) )
	{
		if ( c[x0 - 1].attr & VT_ATTR_WIDE )
		{
			vt_cell_unwide( &c[x0 - 1] );
		}
		vt_cell_unwide( &c[x0] );
	}
	if ( x1 > 0 && x1 < l->ncells && ( c[x1 - 1].attr & VT_ATTR_WIDE ) )
	{
		vt_cell_unwide( &c[x1 - 1] );
		if ( c[x1].attr & VT_ATTR_TAIL )
		{
			vt_cell_unwide( &c[x1] );
		}
	}
}

/**
  * @brief  Erase cells x0 .. x1-1 of a screen line with the erase colour.
  * @param  t Terminal.
  * @param  y Screen row.
  * @param  x0 First cell (clamped).
  * @param  x1 One past the last cell (clamped).
  * @retval None.
  */
static void vt_erase( vt_term *t, int y, int x0, int x1 )
{
	vt_line *l = &t->screen[y];
	vt_cell b = vt_blank( t );

	if ( x0 < 0 )
	{
		x0 = 0;
	}
	if ( x1 > l->ncells )
	{
		x1 = l->ncells;
	}
	if ( x0 >= x1 )
	{
		return;
	}
	vt_unwide( l, x0, x1 );
	vt_fill( l->cells + x0, x1 - x0, &b );
}

/**
  * @brief  Erase whole screen lines y0 .. y1-1.
  * @param  t Terminal.
  * @param  y0 First row.
  * @param  y1 One past the last row.
  * @retval None.
  */
static void vt_erase_lines( vt_term *t, int y0, int y1 )
{
	vt_cell b = vt_blank( t );
	int y;

	for ( y = y0; y < y1; y++ )
	{
		vt_fill( t->screen[y].cells, t->screen[y].ncells, &b );
		t->screen[y].wrapped = 0;
	}
}

/**
  * @brief  Move a screen line into the history ring.
  *
  * The line's cell array goes into the ring untouched, so history lines
  * keep the width they were written at.  The screen line gets the evicted
  * oldest line's array when the ring is full, a fresh one otherwise; its
  * contents are undefined and the caller must clear or free it.
  *
  * @param  t Terminal.
  * @param  l Screen line to move; receives a replacement of t->cols cells.
  * @retval None.
  */
static void vt_hist_push( vt_term *t, vt_line *l )
{
	vt_line *slot;
	vt_cell *spare = NULL;
	int spare_n = 0;

	if ( t->hist_cap <= 0 )
	{
		return;
	}
	if ( t->hist_len < t->hist_cap )
	{
		slot = &t->hist[( t->hist_start + t->hist_len ) % t->hist_cap];
		t->hist_len++;
	}
	else
	{
		slot = &t->hist[t->hist_start];
		t->hist_start = ( t->hist_start + 1 ) % t->hist_cap;
		spare = slot->cells;
		spare_n = slot->ncells;
	}
	*slot = *l;
	if ( spare == NULL )
	{
		spare = util_malloc( (size_t)t->cols * sizeof *spare );
	}
	else if ( spare_n != t->cols )
	{
		spare = util_realloc( spare, (size_t)t->cols * sizeof *spare );
	}
	l->cells = spare;
	l->ncells = t->cols;
	l->wrapped = 0;
	t->hist_pushed++;
}

/**
  * @brief  Reverse the order of an array of lines.
  * @param  l First line.
  * @param  n Number of lines.
  * @retval None.
  */
static void vt_reverse_lines( vt_line *l, int n )
{
	vt_line tmp;
	int i;

	for ( i = 0; i < n / 2; i++ )
	{
		tmp = l[i];
		l[i] = l[n - 1 - i];
		l[n - 1 - i] = tmp;
	}
}

/**
  * @brief  Rotate an array of lines left so that line k becomes the first.
  * @param  l First line.
  * @param  n Number of lines.
  * @param  k Rotation, 0 < k < n (anything else does nothing).
  * @retval None.
  */
static void vt_rotate( vt_line *l, int n, int k )
{
	vt_line tmp;

	if ( k <= 0 || k >= n )
	{
		return;
	}
	if ( k == 1 )
	{
		// the linefeed case, worth a cheaper path
		tmp = l[0];
		memmove( l, l + 1, (size_t)( n - 1 ) * sizeof *l );
		l[n - 1] = tmp;
		return;
	}
	vt_reverse_lines( l, k );
	vt_reverse_lines( l + k, n - k );
	vt_reverse_lines( l, n );
}

/**
  * @brief  Scroll rows top .. bottom up, blank lines entering at the bottom.
  * @param  t Terminal.
  * @param  top First row of the region.
  * @param  bottom Last row of the region.
  * @param  n Number of lines (clamped to the region height).
  * @param  to_hist 1 if lines leaving row 0 of the main screen go to history.
  * @retval None.
  */
static void vt_scroll_up( vt_term *t, int top, int bottom, int n, int to_hist )
{
	int h = bottom - top + 1, i;

	if ( n <= 0 || h <= 0 )
	{
		return;
	}
	if ( n > h )
	{
		n = h;
	}
	if ( to_hist && top == 0 && !t->alt_active )
	{
		for ( i = 0; i < n; i++ )
		{
			vt_hist_push( t, &t->screen[i] );
		}
	}
	vt_rotate( t->screen + top, h, n );
	vt_erase_lines( t, bottom - n + 1, bottom + 1 );
}

/**
  * @brief  Scroll rows top .. bottom down, blank lines entering at the top.
  * @param  t Terminal.
  * @param  top First row of the region.
  * @param  bottom Last row of the region.
  * @param  n Number of lines (clamped to the region height).
  * @retval None.
  */
static void vt_scroll_down( vt_term *t, int top, int bottom, int n )
{
	int h = bottom - top + 1;

	if ( n <= 0 || h <= 0 )
	{
		return;
	}
	if ( n > h )
	{
		n = h;
	}
	vt_rotate( t->screen + top, h, h - n );
	vt_erase_lines( t, top, top + n );
}

/**
  * @brief  IND / LF: move down a line, scrolling at the bottom margin.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_index( vt_term *t )
{
	t->pending_wrap = 0;
	if ( t->cy == t->bottom )
	{
		vt_scroll_up( t, t->top, t->bottom, 1, 1 );
	}
	else if ( t->cy < t->rows - 1 )
	{
		t->cy++;
	}
}

/**
  * @brief  RI: move up a line, scrolling down at the top margin.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_reverse_index( vt_term *t )
{
	t->pending_wrap = 0;
	if ( t->cy == t->top )
	{
		vt_scroll_down( t, t->top, t->bottom, 1 );
	}
	else if ( t->cy > 0 )
	{
		t->cy--;
	}
}

/**
  * @brief  Move the cursor to an absolute screen position.
  * @param  t Terminal.
  * @param  x Column (clamped).
  * @param  y Row (clamped).
  * @retval None.
  */
static void vt_move_to( vt_term *t, int x, int y )
{
	t->cx = vt_clamp( x, 0, t->cols - 1 );
	t->cy = vt_clamp( y, 0, t->rows - 1 );
	t->pending_wrap = 0;
}

/**
  * @brief  Move the cursor as CUP does, honouring origin mode.
  * @param  t Terminal.
  * @param  x Column, 0-based.
  * @param  y Row, 0-based; relative to the scroll region under DECOM.
  * @retval None.
  */
static void vt_move_origin( vt_term *t, int x, int y )
{
	if ( t->mode_origin )
	{
		y = vt_clamp( y + t->top, t->top, t->bottom );
	}
	vt_move_to( t, x, y );
}

/**
  * @brief  CUU: move up, stopping at the top margin if inside the region.
  * @param  t Terminal.
  * @param  n Number of rows.
  * @retval None.
  */
static void vt_cursor_up( vt_term *t, int n )
{
	int lim = ( t->cy >= t->top ) ? t->top : 0;

	vt_move_to( t, t->cx, UTIL_MAX( t->cy - n, lim ) );
}

/**
  * @brief  CUD: move down, stopping at the bottom margin if inside the region.
  * @param  t Terminal.
  * @param  n Number of rows.
  * @retval None.
  */
static void vt_cursor_down( vt_term *t, int n )
{
	int lim = ( t->cy <= t->bottom ) ? t->bottom : t->rows - 1;

	vt_move_to( t, t->cx, UTIL_MIN( t->cy + n, lim ) );
}

/**
  * @brief  Reset a saved-cursor slot to what DECRC restores when unset.
  * @param  s Slot.
  * @retval None.
  */
static void vt_saved_reset( vt_saved *s )
{
	memset( s, 0, sizeof *s );
	s->pen = vt_cell_default;
}

/**
  * @brief  DECSC: save the cursor into the slot of the active screen.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_save_cursor( vt_term *t )
{
	vt_saved *s = t->alt_active ? &t->saved_alt : &t->saved;

	s->cx = t->cx;
	s->cy = t->cy;
	s->pending_wrap = t->pending_wrap;
	s->origin = t->mode_origin;
	s->pen = t->pen;
	s->charset[0] = t->charset[0];
	s->charset[1] = t->charset[1];
	s->gl = t->gl;
}

/**
  * @brief  DECRC: restore the cursor from the slot of the active screen.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_restore_cursor( vt_term *t )
{
	const vt_saved *s = t->alt_active ? &t->saved_alt : &t->saved;

	vt_move_to( t, s->cx, s->cy );
	// a resize in between may have moved the cursor off the edge it was at
	t->pending_wrap = s->pending_wrap && t->mode_autowrap
	                  && t->cx == s->cx && t->cx == t->cols - 1;
	t->mode_origin = s->origin;
	t->pen = s->pen;
	t->charset[0] = s->charset[0];
	t->charset[1] = s->charset[1];
	t->gl = s->gl;
}

/**
  * @brief  Set a tab stop every 8 columns.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_tabs_reset( vt_term *t )
{
	int x;

	for ( x = 0; x < t->cols; x++ )
	{
		t->tabs[x] = (uint8_t)( x > 0 && x % 8 == 0 );
	}
}

/**
  * @brief  HT / CHT: advance to the n-th next tab stop (or the last column).
  * @param  t Terminal.
  * @param  n Number of tab stops.
  * @retval None.
  */
static void vt_tab_forward( vt_term *t, int n )
{
	int x = t->cx;

	while ( n-- > 0 && x < t->cols - 1 )
	{
		x++;
		while ( x < t->cols - 1 && !t->tabs[x] )
		{
			x++;
		}
	}
	t->cx = x;
	t->pending_wrap = 0;
}

/**
  * @brief  CBT: go back to the n-th previous tab stop (or column 0).
  * @param  t Terminal.
  * @param  n Number of tab stops.
  * @retval None.
  */
static void vt_tab_back( vt_term *t, int n )
{
	int x = t->cx;

	while ( n-- > 0 && x > 0 )
	{
		x--;
		while ( x > 0 && !t->tabs[x] )
		{
			x--;
		}
	}
	t->cx = x;
	t->pending_wrap = 0;
}

/**
  * @brief  Perform a deferred autowrap: mark the line and start the next.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_wrap( vt_term *t )
{
	t->screen[t->cy].wrapped = 1;
	t->cx = 0;
	vt_index( t );
}

/**
  * @brief  Map a printable ASCII character through the active character set.
  * @param  t Terminal.
  * @param  cp Character, 0x20 .. 0x7E.
  * @retval The character to display.
  */
static uint32_t vt_map_charset( const vt_term *t, uint32_t cp )
{
	if ( t->charset[t->gl] == 1 && cp >= 0x60 && cp <= 0x7E )
	{
		return vt_dec_graphics[cp - 0x60];
	}
	return cp;
}

/**
  * @brief  Print one character at the cursor.
  * @param  t Terminal.
  * @param  cp Code point, already mapped through the character set.
  * @retval None.
  */
static void vt_print( vt_term *t, uint32_t cp )
{
	vt_line *l;
	vt_cell *c;
	int w;

	w = ( cp < 0x300 ) ? 1 : util_wcwidth( cp );
	if ( w == 0 || ( w == 2 && t->cols < 2 ) )
	{
		return;  // no combining support; a 1-column pane cannot show it
	}
	if ( t->pending_wrap )
	{
		vt_wrap( t );
	}
	if ( w == 2 && t->cx == t->cols - 1 )
	{
		if ( t->mode_autowrap )
		{
			vt_erase( t, t->cy, t->cx, t->cols );
			vt_wrap( t );
		}
		else
		{
			t->cx = t->cols - 2;
		}
	}
	if ( t->mode_insert )
	{
		vt_insert_cells( t, w );
	}
	l = &t->screen[t->cy];
	vt_unwide( l, t->cx, t->cx + w );
	c = &l->cells[t->cx];
	c->ch = cp;
	c->fg = t->pen.fg;
	c->bg = t->pen.bg;
	c->attr = t->pen.attr;
	c->pad = 0;
	if ( w == 2 )
	{
		VT_ATTR_SET( c->attr, VT_ATTR_WIDE );
		c[1] = c[0];
		c[1].ch = 0;
		c[1].attr = (uint16_t)( t->pen.attr | VT_ATTR_TAIL );
	}
	t->cx += w;
	if ( t->cx >= t->cols )
	{
		t->cx = t->cols - 1;
		t->pending_wrap = t->mode_autowrap;
	}
	t->last_char = cp;
}

/**
  * @brief  Print a run of printable ASCII (the fast path).
  *
  * Only valid while G0/G1 selection is ASCII and insert mode is off; the
  * caller checks.  Copies as much as fits on the current line in one go.
  *
  * @param  t Terminal.
  * @param  s Characters, each 0x20 .. 0x7E.
  * @param  n Number of characters.
  * @retval None.
  */
static void vt_print_ascii( vt_term *t, const unsigned char *s, size_t n )
{
	vt_line *l;
	vt_cell *c;
	vt_cell v = t->pen;
	int k, i;

	v.pad = 0;
	while ( n > 0 )
	{
		if ( t->pending_wrap )
		{
			vt_wrap( t );
		}
		l = &t->screen[t->cy];
		k = t->cols - t->cx;
		if ( (size_t)k > n )
		{
			k = (int)n;
		}
		vt_unwide( l, t->cx, t->cx + k );
		c = l->cells + t->cx;
		for ( i = 0; i < k; i++ )
		{
			v.ch = s[i];
			c[i] = v;
		}
		t->cx += k;
		s += k;
		n -= (size_t)k;
		t->last_char = s[-1];
		if ( t->cx < t->cols )
		{
			continue;
		}
		t->cx = t->cols - 1;
		if ( t->mode_autowrap )
		{
			t->pending_wrap = 1;
		}
		else if ( n > 0 )
		{
			// without autowrap the rest all land on the last column in turn
			v.ch = s[n - 1];
			l->cells[t->cx] = v;
			t->last_char = v.ch;
			n = 0;
		}
	}
}

/**
  * @brief  ICH: insert blank cells at the cursor, shifting the rest right.
  * @param  t Terminal.
  * @param  n Number of cells.
  * @retval None.
  */
static void vt_insert_cells( vt_term *t, int n )
{
	vt_line *l = &t->screen[t->cy];
	vt_cell b = vt_blank( t );
	int x = t->cx;

	t->pending_wrap = 0;
	n = UTIL_MIN( n, t->cols - x );
	vt_unwide( l, x, x );
	memmove( l->cells + x + n, l->cells + x,
	         (size_t)( t->cols - x - n ) * sizeof *l->cells );
	vt_fill( l->cells + x, n, &b );
	if ( l->cells[t->cols - 1].attr & VT_ATTR_WIDE )
	{
		vt_cell_unwide( &l->cells[t->cols - 1] );  // pushed off the edge
	}
}

/**
  * @brief  DCH: delete cells at the cursor, shifting the rest left.
  * @param  t Terminal.
  * @param  n Number of cells.
  * @retval None.
  */
static void vt_delete_cells( vt_term *t, int n )
{
	vt_line *l = &t->screen[t->cy];
	vt_cell b = vt_blank( t );
	int x = t->cx;

	t->pending_wrap = 0;
	n = UTIL_MIN( n, t->cols - x );
	vt_unwide( l, x, x + n );
	memmove( l->cells + x, l->cells + x + n,
	         (size_t)( t->cols - x - n ) * sizeof *l->cells );
	vt_fill( l->cells + t->cols - n, n, &b );
}

/**
  * @brief  ED: erase in display.
  * @param  t Terminal.
  * @param  mode 0 cursor to end, 1 start to cursor, 2 all, 3 history.
  * @retval None.
  */
static void vt_erase_display( vt_term *t, int mode )
{
	switch ( mode )
	{
		case 0:
			vt_erase( t, t->cy, t->cx, t->cols );
			t->screen[t->cy].wrapped = 0;
			vt_erase_lines( t, t->cy + 1, t->rows );
			break;
		case 1:
			vt_erase_lines( t, 0, t->cy );
			vt_erase( t, t->cy, 0, t->cx + 1 );
			break;
		case 2:
			vt_erase_lines( t, 0, t->rows );
			break;
		case 3:
			vt_clear_history( t );  // xterm: scrollback only, not the screen
			break;
		default:
			return;
	}
	t->pending_wrap = 0;
}

/**
  * @brief  EL: erase in line.
  * @param  t Terminal.
  * @param  mode 0 cursor to end, 1 start to cursor, 2 whole line.
  * @retval None.
  */
static void vt_erase_line( vt_term *t, int mode )
{
	switch ( mode )
	{
		case 0:
			vt_erase( t, t->cy, t->cx, t->cols );
			t->screen[t->cy].wrapped = 0;
			break;
		case 1:
			vt_erase( t, t->cy, 0, t->cx + 1 );
			break;
		case 2:
			vt_erase( t, t->cy, 0, t->cols );
			t->screen[t->cy].wrapped = 0;
			break;
		default:
			return;
	}
	t->pending_wrap = 0;
}

/**
  * @brief  DECALN: fill the screen with 'E', reset margins, home the cursor.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_decaln( vt_term *t )
{
	vt_cell e = vt_cell_default;
	int y;

	e.ch = 'E';
	for ( y = 0; y < t->rows; y++ )
	{
		vt_fill( t->screen[y].cells, t->cols, &e );
		t->screen[y].wrapped = 0;
	}
	t->top = 0;
	t->bottom = t->rows - 1;
	vt_move_to( t, 0, 0 );
}

/**
  * @brief  Switch between the main and the alternate screen.
  *
  * The alternate screen is cleared on entry, so it never shows what the
  * previous full-screen program left behind.
  *
  * @param  t Terminal.
  * @param  on 1 for the alternate screen, 0 for the main one.
  * @retval None.
  */
static void vt_set_alt( vt_term *t, int on )
{
	if ( on == t->alt_active )
	{
		return;
	}
	t->alt_active = on;
	t->screen = on ? t->alt_screen : t->main_screen;
	if ( on )
	{
		vt_erase_lines( t, 0, t->rows );
	}
	t->pending_wrap = 0;
}

/**
  * @brief  DECSET / DECRST one private mode.
  * @param  t Terminal.
  * @param  mode Mode number; unknown ones are ignored.
  * @param  on 1 to set, 0 to reset.
  * @retval None.
  */
static void vt_set_private_mode( vt_term *t, int mode, int on )
{
	switch ( mode )
	{
		case 1:
			t->mode_cursor_keys = on;
			break;
		case 5:
			t->mode_reverse = on;
			break;
		case 6:
			t->mode_origin = on;
			vt_move_origin( t, 0, 0 );
			break;
		case 7:
			t->mode_autowrap = on;
			if ( !on )
			{
				t->pending_wrap = 0;
			}
			break;
		case 25:
			t->mode_cursor_visible = on;
			break;
		case VT_MOUSE_X10:
		case VT_MOUSE_NORMAL:
		case VT_MOUSE_BUTTON:
		case VT_MOUSE_ANY:
			t->mouse_mode = on ? mode : VT_MOUSE_NONE;
			break;
		case 1004:
			t->mode_focus = on;
			break;
		case 1006:
			t->mouse_sgr = on;
			break;
		case 2004:
			t->mode_bracketed_paste = on;
			break;
		case 47:
		case 1047:
			vt_set_alt( t, on );
			break;
		case 1048:
			if ( on )
			{
				vt_save_cursor( t );
			}
			else
			{
				vt_restore_cursor( t );
			}
			break;
		case 1049:
			if ( on && !t->alt_active )
			{
				vt_save_cursor( t );
				vt_set_alt( t, 1 );
			}
			else if ( !on && t->alt_active )
			{
				vt_set_alt( t, 0 );
				vt_restore_cursor( t );
			}
			break;
		default:
			break;
	}
}

/**
  * @brief  SM / RM one ANSI mode.
  * @param  t Terminal.
  * @param  mode Mode number; only 4 (IRM) and 20 (LNM) are known.
  * @param  on 1 to set, 0 to reset.
  * @retval None.
  */
static void vt_set_ansi_mode( vt_term *t, int mode, int on )
{
	if ( mode == 4 )
	{
		t->mode_insert = on;
	}
	else if ( mode == 20 )
	{
		t->mode_newline = on;
	}
}

/**
  * @brief  DECSTR soft reset: modes, pen, margins and charsets, not the screen.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_soft_reset( vt_term *t )
{
	t->mode_insert = 0;
	t->mode_origin = 0;
	t->mode_autowrap = 1;
	t->mode_cursor_visible = 1;
	t->mode_cursor_keys = 0;
	t->mode_keypad = 0;
	t->pen = vt_cell_default;
	t->top = 0;
	t->bottom = t->rows - 1;
	t->charset[0] = 0;
	t->charset[1] = 0;
	t->gl = 0;
	t->pending_wrap = 0;
	vt_saved_reset( &t->saved );
	vt_saved_reset( &t->saved_alt );
}

/**
  * @brief  Forget the parameters and intermediates of the last sequence.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_clear_seq( vt_term *t )
{
	t->nparams = 0;
	t->param_started = 0;
	t->ninter = 0;
	t->prefix = 0;
}

/**
  * @brief  Collect an intermediate byte (0x20 .. 0x2F).
  * @param  t Terminal.
  * @param  c Byte.
  * @retval None.
  */
static void vt_collect( vt_term *t, int c )
{
	if ( t->ninter < (int)sizeof t->inter )
	{
		t->inter[t->ninter] = (char)c;
	}
	if ( t->ninter <= (int)sizeof t->inter )
	{
		t->ninter++;  // past the array only counts, so dispatch sees "too many"
	}
}

/**
  * @brief  Accumulate a CSI parameter byte: a digit, ';' or ':'.
  * @param  t Terminal.
  * @param  c Byte.
  * @retval None.
  */
static void vt_csi_param( vt_term *t, int c )
{
	int *p;
	int v;

	if ( t->nparams == 0 )
	{
		t->params[0] = VT_PARAM_EMPTY;
		t->nparams = 1;
		t->param_started = 1;
	}
	if ( c == ';' || c == ':' )
	{
		if ( t->nparams < VT_MAX_PARAMS )
		{
			t->params[t->nparams++] = VT_PARAM_EMPTY
			                          | ( c == ':' ? VT_PARAM_SUB : 0 );
		}
		else
		{
			t->param_started = 0;  // too many: the rest are dropped
		}
		return;
	}
	if ( !t->param_started )
	{
		return;
	}
	p = &t->params[t->nparams - 1];
	v = ( *p & VT_PARAM_VALUE ) * 10 + ( c - '0' );
	*p = ( *p & VT_PARAM_SUB ) | UTIL_MIN( v, VT_PARAM_VALUE );
}

/**
  * @brief  Get a CSI parameter.
  * @param  t Terminal.
  * @param  i Parameter index.
  * @param  def Value if the parameter is missing or empty.
  * @retval The parameter value.
  */
static int vt_param( const vt_term *t, int i, int def )
{
	if ( i >= t->nparams || ( t->params[i] & VT_PARAM_EMPTY ) )
	{
		return def;
	}
	return t->params[i] & VT_PARAM_VALUE;
}

/**
  * @brief  Get a count parameter, where missing and 0 both mean 1.
  * @param  t Terminal.
  * @param  i Parameter index.
  * @retval The count, at least 1.
  */
static int vt_count( const vt_term *t, int i )
{
	int v = vt_param( t, i, 1 );

	return v == 0 ? 1 : v;
}

/**
  * @brief  Find the parameter after i and its ':' sub-parameters.
  * @param  t Terminal.
  * @param  i Parameter index.
  * @retval Index of the next parameter that is not a sub-parameter.
  */
static int vt_sgr_next( const vt_term *t, int i )
{
	i++;
	while ( i < t->nparams && ( t->params[i] & VT_PARAM_SUB ) )
	{
		i++;
	}
	return i;
}

/**
  * @brief  Parse an extended colour starting at SGR 38 / 48 / 58.
  *
  * Accepts 38;5;n and 38;2;r;g;b, and the colon forms 38:5:n, 38:2:r:g:b
  * and 38:2:cs:r:g:b (the T.416 form with a colour-space id, often empty).
  *
  * @param  t Terminal.
  * @param  i Index of the 38 / 48 / 58 parameter.
  * @param  out Receives the colour; untouched if the colour is malformed.
  * @retval Index of the first parameter after the colour.
  */
static int vt_sgr_color( const vt_term *t, int i, uint32_t *out )
{
	int next = vt_sgr_next( t, i );
	int n = next - i - 1, kind, k;

	if ( n > 0 )
	{
		kind = vt_param( t, i + 1, 0 );
		if ( kind == 5 && n >= 2 )
		{
			*out = VT_COLOR_IDX( vt_clamp( vt_param( t, i + 2, 0 ), 0, 255 ) );
		}
		else if ( kind == 2 && n >= 4 )
		{
			k = ( n >= 5 ) ? i + 3 : i + 2;
			*out = VT_COLOR_RGB( vt_clamp( vt_param( t, k, 0 ), 0, 255 ),
			                     vt_clamp( vt_param( t, k + 1, 0 ), 0, 255 ),
			                     vt_clamp( vt_param( t, k + 2, 0 ), 0, 255 ) );
		}
		return next;
	}
	kind = vt_param( t, i + 1, -1 );
	if ( kind == 5 )
	{
		if ( i + 2 < t->nparams )
		{
			*out = VT_COLOR_IDX( vt_clamp( vt_param( t, i + 2, 0 ), 0, 255 ) );
		}
		return i + 3;
	}
	if ( kind == 2 )
	{
		if ( i + 4 < t->nparams )
		{
			*out = VT_COLOR_RGB( vt_clamp( vt_param( t, i + 2, 0 ), 0, 255 ),
			                     vt_clamp( vt_param( t, i + 3, 0 ), 0, 255 ),
			                     vt_clamp( vt_param( t, i + 4, 0 ), 0, 255 ) );
		}
		return i + 5;
	}
	return i + 2;
}

/**
  * @brief  SGR: apply the collected parameters to the pen.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_sgr( vt_term *t )
{
	uint32_t ignored;
	int i = 0, p, next;

	if ( t->nparams == 0 )
	{
		t->pen = vt_cell_default;
		return;
	}
	while ( i < t->nparams )
	{
		p = vt_param( t, i, 0 );
		next = vt_sgr_next( t, i );
		switch ( p )
		{
			case 0:
				t->pen = vt_cell_default;
				break;
			case 1:
				VT_ATTR_SET( t->pen.attr, VT_ATTR_BOLD );
				break;
			case 2:
				VT_ATTR_SET( t->pen.attr, VT_ATTR_DIM );
				break;
			case 3:
				VT_ATTR_SET( t->pen.attr, VT_ATTR_ITALIC );
				break;
			case 4:
				if ( next > i + 1 && vt_param( t, i + 1, 0 ) == 0 )
				{
					VT_ATTR_CLR( t->pen.attr, VT_ATTR_UNDERLINE );  // 4:0
				}
				else
				{
					VT_ATTR_SET( t->pen.attr, VT_ATTR_UNDERLINE );
				}
				break;
			case 5:
			case 6:
				VT_ATTR_SET( t->pen.attr, VT_ATTR_BLINK );
				break;
			case 7:
				VT_ATTR_SET( t->pen.attr, VT_ATTR_REVERSE );
				break;
			case 8:
				VT_ATTR_SET( t->pen.attr, VT_ATTR_HIDDEN );
				break;
			case 9:
				VT_ATTR_SET( t->pen.attr, VT_ATTR_STRIKE );
				break;
			case 21:
				// double underline, shown as a single one
				VT_ATTR_SET( t->pen.attr, VT_ATTR_UNDERLINE );
				break;
			case 22:
				VT_ATTR_CLR( t->pen.attr, VT_ATTR_BOLD | VT_ATTR_DIM );
				break;
			case 23:
				VT_ATTR_CLR( t->pen.attr, VT_ATTR_ITALIC );
				break;
			case 24:
				VT_ATTR_CLR( t->pen.attr, VT_ATTR_UNDERLINE );
				break;
			case 25:
				VT_ATTR_CLR( t->pen.attr, VT_ATTR_BLINK );
				break;
			case 27:
				VT_ATTR_CLR( t->pen.attr, VT_ATTR_REVERSE );
				break;
			case 28:
				VT_ATTR_CLR( t->pen.attr, VT_ATTR_HIDDEN );
				break;
			case 29:
				VT_ATTR_CLR( t->pen.attr, VT_ATTR_STRIKE );
				break;
			case 38:
				next = vt_sgr_color( t, i, &t->pen.fg );
				break;
			case 39:
				t->pen.fg = VT_COLOR_DEFAULT;
				break;
			case 48:
				next = vt_sgr_color( t, i, &t->pen.bg );
				break;
			case 49:
				t->pen.bg = VT_COLOR_DEFAULT;
				break;
			case 58:
				next = vt_sgr_color( t, i, &ignored );  // underline colour
				break;
			default:
				if ( p >= 30 && p <= 37 )
				{
					t->pen.fg = VT_COLOR_IDX( p - 30 );
				}
				else if ( p >= 40 && p <= 47 )
				{
					t->pen.bg = VT_COLOR_IDX( p - 40 );
				}
				else if ( p >= 90 && p <= 97 )
				{
					t->pen.fg = VT_COLOR_IDX( p - 90 + 8 );
				}
				else if ( p >= 100 && p <= 107 )
				{
					t->pen.bg = VT_COLOR_IDX( p - 100 + 8 );
				}
				break;
		}
		i = next;
	}
}

/**
  * @brief  Execute a complete CSI sequence.
  * @param  t Terminal (parameters, prefix and intermediates collected).
  * @param  f Final byte.
  * @retval None.
  */
static void vt_csi_dispatch( vt_term *t, int f )
{
	int i, n, y, on;

	if ( t->ninter > 0 )
	{
		if ( t->ninter != 1 || t->prefix != 0 )
		{
			return;
		}
		if ( t->inter[0] == ' ' && f == 'q' )
		{
			n = vt_param( t, 0, 0 );
			if ( n <= 6 )
			{
				t->cursor_style = n;  // DECSCUSR
			}
		}
		else if ( t->inter[0] == '!' && f == 'p' )
		{
			vt_soft_reset( t );  // DECSTR
		}
		return;
	}
	if ( t->prefix == '?' )
	{
		if ( f == 'h' || f == 'l' )
		{
			on = ( f == 'h' );
			for ( i = 0; i < t->nparams; i++ )
			{
				if ( !( t->params[i] & VT_PARAM_EMPTY ) )
				{
					vt_set_private_mode( t, t->params[i] & VT_PARAM_VALUE, on );
				}
			}
		}
		else if ( f == 'J' )
		{
			// DECSED / DECSEL: no cell is ever protected, so plain ED / EL
			vt_erase_display( t, vt_param( t, 0, 0 ) );
		}
		else if ( f == 'K' )
		{
			vt_erase_line( t, vt_param( t, 0, 0 ) );
		}
		return;
	}
	if ( t->prefix == '>' )
	{
		if ( f == 'c' && vt_param( t, 0, 0 ) == 0 && t->reply.len < VT_REPLY_MAX )
		{
			util_buf_adds( &t->reply, "\033[>84;0;0c" );
		}
		return;
	}
	if ( t->prefix != 0 )
	{
		return;
	}
	switch ( f )
	{
		case '@':
			vt_insert_cells( t, vt_count( t, 0 ) );
			break;
		case 'A':
			vt_cursor_up( t, vt_count( t, 0 ) );
			break;
		case 'B':
		case 'e':
			vt_cursor_down( t, vt_count( t, 0 ) );
			break;
		case 'C':
		case 'a':
			vt_move_to( t, t->cx + vt_count( t, 0 ), t->cy );
			break;
		case 'D':
			vt_move_to( t, t->cx - vt_count( t, 0 ), t->cy );
			break;
		case 'E':
			vt_cursor_down( t, vt_count( t, 0 ) );
			t->cx = 0;
			break;
		case 'F':
			vt_cursor_up( t, vt_count( t, 0 ) );
			t->cx = 0;
			break;
		case 'G':
		case '`':
			vt_move_to( t, vt_count( t, 0 ) - 1, t->cy );
			break;
		case 'H':
		case 'f':
			vt_move_origin( t, vt_count( t, 1 ) - 1, vt_count( t, 0 ) - 1 );
			break;
		case 'I':
			vt_tab_forward( t, vt_count( t, 0 ) );
			break;
		case 'J':
			vt_erase_display( t, vt_param( t, 0, 0 ) );
			break;
		case 'K':
			vt_erase_line( t, vt_param( t, 0, 0 ) );
			break;
		case 'L':
			if ( t->cy >= t->top && t->cy <= t->bottom )
			{
				vt_scroll_down( t, t->cy, t->bottom, vt_count( t, 0 ) );
				vt_move_to( t, 0, t->cy );
			}
			break;
		case 'M':
			if ( t->cy >= t->top && t->cy <= t->bottom )
			{
				vt_scroll_up( t, t->cy, t->bottom, vt_count( t, 0 ), 0 );
				vt_move_to( t, 0, t->cy );
			}
			break;
		case 'P':
			vt_delete_cells( t, vt_count( t, 0 ) );
			break;
		case 'S':
			vt_scroll_up( t, t->top, t->bottom, vt_count( t, 0 ), 1 );
			break;
		case 'T':
			if ( t->nparams <= 1 )  // more is xterm's mouse highlight tracking
			{
				vt_scroll_down( t, t->top, t->bottom, vt_count( t, 0 ) );
			}
			break;
		case 'X':
			vt_erase( t, t->cy, t->cx, t->cx + vt_count( t, 0 ) );
			t->pending_wrap = 0;
			break;
		case 'Z':
			vt_tab_back( t, vt_count( t, 0 ) );
			break;
		case 'b':
			if ( t->last_char != 0 )
			{
				// At most the rest of the line, as tmux does: eight bytes of
				// "\e[65535b" must not cost 65535 prints (each a memmove of
				// the line in insert mode) on the server's only thread.
				for ( n = UTIL_MIN( vt_count( t, 0 ), UTIL_MAX( t->cols - t->cx, 1 ) ); n > 0; n-- )
				{
					vt_print( t, t->last_char );
				}
			}
			break;
		case 'c':
			if ( vt_param( t, 0, 0 ) == 0 && t->reply.len < VT_REPLY_MAX )
			{
				util_buf_adds( &t->reply, "\033[?1;2c" );
			}
			break;
		case 'd':
			vt_move_origin( t, t->cx, vt_count( t, 0 ) - 1 );
			break;
		case 'g':
			n = vt_param( t, 0, 0 );
			if ( n == 0 )
			{
				t->tabs[t->cx] = 0;
			}
			else if ( n == 3 )
			{
				memset( t->tabs, 0, (size_t)t->cols );
			}
			break;
		case 'h':
		case 'l':
			for ( i = 0; i < t->nparams; i++ )
			{
				vt_set_ansi_mode( t, vt_param( t, i, 0 ), f == 'h' );
			}
			break;
		case 'm':
			vt_sgr( t );
			break;
		case 'n':
			n = vt_param( t, 0, 0 );
			if ( t->reply.len >= VT_REPLY_MAX )
			{
				break;  // a flood of queries; the program is not reading anyway
			}
			if ( n == 5 )
			{
				util_buf_adds( &t->reply, "\033[0n" );
			}
			else if ( n == 6 )
			{
				y = t->mode_origin ? t->cy - t->top : t->cy;
				util_buf_addf( &t->reply, "\033[%d;%dR", y + 1, t->cx + 1 );
			}
			break;
		case 'r':
			n = vt_param( t, 1, 0 );
			if ( n == 0 || n > t->rows )
			{
				n = t->rows;
			}
			i = vt_count( t, 0 );
			if ( i < n )
			{
				t->top = i - 1;
				t->bottom = n - 1;
				vt_move_origin( t, 0, 0 );
			}
			break;
		case 's':
			if ( t->nparams == 0 )
			{
				vt_save_cursor( t );
			}
			break;
		case 'u':
			vt_restore_cursor( t );
			break;
		default:
			break;  // includes 't' window operations
	}
}

/**
  * @brief  Execute a complete escape sequence.
  * @param  t Terminal (intermediates collected).
  * @param  f Final byte.
  * @retval None.
  */
static void vt_esc_dispatch( vt_term *t, int f )
{
	if ( t->ninter > 1 )
	{
		return;
	}
	if ( t->ninter == 1 )
	{
		switch ( t->inter[0] )
		{
			case '(':
				t->charset[0] = ( f == '0' );
				break;
			case ')':
				t->charset[1] = ( f == '0' );
				break;
			case '#':
				if ( f == '8' )
				{
					vt_decaln( t );
				}
				break;
			default:
				break;
		}
		return;
	}
	switch ( f )
	{
		case '7':
			vt_save_cursor( t );
			break;
		case '8':
			vt_restore_cursor( t );
			break;
		case 'D':
			vt_index( t );
			break;
		case 'E':
			t->cx = 0;
			vt_index( t );
			break;
		case 'M':
			vt_reverse_index( t );
			break;
		case 'c':
			vt_reset( t );
			break;
		case 'H':
			t->tabs[t->cx] = 1;
			break;
		case '=':
			t->mode_keypad = 1;
			break;
		case '>':
			t->mode_keypad = 0;
			break;
		default:
			break;  // includes '\' (ST) closing a string
	}
}

/**
  * @brief  Value of a hexadecimal digit.
  * @param  c Character.
  * @retval 0 .. 15, or -1 if c is not a hex digit.
  */
static int vt_hex( int c )
{
	if ( c >= '0' && c <= '9' )
	{
		return c - '0';
	}
	if ( c >= 'a' && c <= 'f' )
	{
		return c - 'a' + 10;
	}
	if ( c >= 'A' && c <= 'F' )
	{
		return c - 'A' + 10;
	}
	return -1;
}

/**
  * @brief  Value of a base64 digit.
  * @param  c Character.
  * @retval 0 .. 63, or -1 if c is not in the base64 alphabet.
  */
static int vt_b64( int c )
{
	if ( c >= 'A' && c <= 'Z' )
	{
		return c - 'A';
	}
	if ( c >= 'a' && c <= 'z' )
	{
		return c - 'a' + 26;
	}
	if ( c >= '0' && c <= '9' )
	{
		return c - '0' + 52;
	}
	if ( c == '+' )
	{
		return 62;
	}
	if ( c == '/' )
	{
		return 63;
	}
	return -1;
}

/**
  * @brief  OSC 0 / 2: set the window title.
  * @param  t Terminal.
  * @param  s New title, UTF-8; cut at a character boundary if too long.
  * @retval None.
  */
static void vt_osc_title( vt_term *t, const char *s )
{
	char out[sizeof t->title], enc[4];
	size_t n = 0, len = strlen( s );
	uint32_t cp;
	int k, e;

	while ( len > 0 )
	{
		k = util_utf8_decode( s, len, &cp );
		if ( k <= 0 )
		{
			break;
		}
		s += k;
		len -= (size_t)k;
		// The title is drawn on the status line and, with set-titles, sent
		// to the outer terminal: no control characters, C1 (U+0080-U+009F,
		// the 8-bit CSI / OSC / ST) included.  Each character is encoded
		// again, so invalid UTF-8 is stored as U+FFFD, never as raw bytes.
		if ( cp < 0x20 || ( cp >= 0x7F && cp <= 0x9F ) )
		{
			continue;
		}
		e = util_utf8_encode( cp, enc );
		if ( n + (size_t)e >= sizeof out )
		{
			break;  // full: cut at a character boundary
		}
		memcpy( out + n, enc, (size_t)e );
		n += (size_t)e;
	}
	out[n] = '\0';
	if ( strcmp( t->title, out ) == 0 )
	{
		return;
	}
	memcpy( t->title, out, n + 1 );
	t->title_changed = 1;
}

/**
  * @brief  Whether a directory reported by a program (OSC 7 / 9;9) may be used.
  *
  * Pane output is untrusted: a remote host or a printed file can send these
  * sequences, and the directory is where the next new pane starts.  A UNC
  * path there ("\\host\share") would make wtmux open that share, sending
  * the user's Windows credentials to the host.  So only local drive paths
  * ("C:\...") without control characters are accepted.
  *
  * @param  path Candidate path.
  * @retval 1 if acceptable, 0 otherwise.
  */
static int vt_cwd_ok( const char *path )
{
	const unsigned char *s = (const unsigned char *)path;

	if ( !( ( s[0] >= 'A' && s[0] <= 'Z' ) || ( s[0] >= 'a' && s[0] <= 'z' ) ) || s[1] != ':' || s[2] != '\\' )
	{
		return 0;
	}
	for ( ; *s != '\0'; s++ )
	{
		if ( *s < 0x20 || *s == 0x7F || ( s[0] == 0xC2 && s[1] >= 0x80 && s[1] <= 0x9F ) )
		{
			return 0;
		}
	}
	return 1;
}

/**
  * @brief  Store a '/'-separated path as the Windows working directory.
  *
  * "/C:/x" and the MSYS form "/c/x" become "C:\x".  Anything that does not
  * end up as a local drive path is ignored (see vt_cwd_ok).
  *
  * @param  t Terminal.
  * @param  p Absolute path, already percent-decoded.
  * @retval None.
  */
static void vt_cwd_from_posix( vt_term *t, const char *p )
{
	char out[sizeof t->cwd];
	size_t n = 0;
	int drive = 0;

	if ( p[0] == '/'
	     && ( ( p[1] >= 'a' && p[1] <= 'z' ) || ( p[1] >= 'A' && p[1] <= 'Z' ) ) )
	{
		if ( p[2] == ':' && ( p[3] == '/' || p[3] == '\\' || p[3] == '\0' ) )
		{
			drive = p[1];
			p += 3;
		}
		else if ( p[2] == '/' || p[2] == '\0' )
		{
			drive = p[1];
			p += 2;
		}
	}
	if ( drive != 0 )
	{
		out[n++] = (char)( ( drive >= 'a' ) ? drive - 'a' + 'A' : drive );
		out[n++] = ':';
		if ( *p == '\0' )
		{
			out[n++] = '\\';
		}
	}
	for ( ; *p != '\0'; p++ )
	{
		if ( n + 1 >= sizeof out )
		{
			return;  // too long to be useful
		}
		out[n++] = (char)( ( *p == '/' ) ? '\\' : *p );
	}
	if ( n == 0 )
	{
		return;
	}
	out[n] = '\0';
	if ( vt_cwd_ok( out ) )
	{
		memcpy( t->cwd, out, n + 1 );
	}
}

/**
  * @brief  OSC 7: working directory as a file:// URL.
  * @param  t Terminal.
  * @param  s Payload, "file://host/path" with the path percent-encoded.
  * @retval None.
  */
static void vt_osc_cwd( vt_term *t, const char *s )
{
	char path[sizeof t->cwd];
	const char *p;
	size_t n = 0;
	int hi, lo;

	if ( strncmp( s, "file://", 7 ) != 0 )
	{
		return;
	}
	p = strchr( s + 7, '/' );  // skip the host name
	if ( p == NULL )
	{
		return;
	}
	while ( *p != '\0' )
	{
		if ( n + 1 >= sizeof path )
		{
			return;
		}
		hi = ( p[0] == '%' ) ? vt_hex( p[1] ) : -1;
		lo = ( hi >= 0 ) ? vt_hex( p[2] ) : -1;
		if ( lo >= 0 )
		{
			path[n++] = (char)( hi * 16 + lo );
			p += 3;
		}
		else
		{
			path[n++] = *p++;
		}
	}
	path[n] = '\0';
	vt_cwd_from_posix( t, path );
}

/**
  * @brief  OSC 9;9: working directory as a Windows path (ConEmu / WT form).
  * @param  t Terminal.
  * @param  s The path, optionally in double quotes.
  * @retval None.
  */
static void vt_osc_cwd_windows( vt_term *t, const char *s )
{
	char path[sizeof t->cwd];
	size_t n = strlen( s );

	if ( n >= 2 && s[0] == '"' && s[n - 1] == '"' )
	{
		s++;
		n -= 2;
	}
	if ( n == 0 || n >= sizeof t->cwd )
	{
		return;
	}
	memcpy( path, s, n );
	path[n] = '\0';
	if ( vt_cwd_ok( path ) )
	{
		memcpy( t->cwd, path, n + 1 );
	}
}

/**
  * @brief  OSC 52: set the clipboard.
  * @param  t Terminal.
  * @param  s Payload, "selection;base64-data"; a "?" query is ignored.
  * @retval None.
  */
static void vt_osc_clip( vt_term *t, const char *s )
{
	const char *d = strchr( s, ';' );
	unsigned acc = 0, ch;
	int bits = 0, v;

	if ( d == NULL || strcmp( d + 1, "?" ) == 0 )
	{
		return;
	}
	util_buf_reset( &t->clip );
	util_buf_add( &t->clip, "", 0 );  // data is never NULL, even when empty
	for ( d++; *d != '\0' && *d != '='; d++ )
	{
		v = vt_b64( (unsigned char)*d );
		if ( v < 0 )
		{
			continue;  // line breaks and other noise
		}
		acc = ( ( acc << 6 ) | (unsigned)v ) & 0xFFFFu;
		bits += 6;
		if ( bits >= 8 )
		{
			bits -= 8;
			ch = ( acc >> bits ) & 0xFFu;
			// Text only: control characters on the clipboard would act as
			// keystrokes wherever it is pasted next.
			if ( ( ch < 0x20 && ch != '\t' && ch != '\n' && ch != '\r' ) || ch == 0x7F )
			{
				continue;
			}
			util_buf_addc( &t->clip, (char)ch );
		}
	}
	t->clip_pending = 1;
}

/**
  * @brief  Execute a complete OSC string held in t->str.
  * @param  t Terminal.
  * @retval None.
  */
static void vt_osc_dispatch( vt_term *t )
{
	const char *s = t->str.data;
	int cmd = 0, digits = 0;

	if ( s == NULL )
	{
		return;
	}
	for ( ; *s >= '0' && *s <= '9'; s++ )
	{
		if ( cmd < 100000 )
		{
			cmd = cmd * 10 + ( *s - '0' );
		}
		digits++;
	}
	if ( digits == 0 || ( *s != ';' && *s != '\0' ) )
	{
		return;
	}
	if ( *s == ';' )
	{
		s++;
	}
	switch ( cmd )
	{
		case 0:
		case 2:
			vt_osc_title( t, s );
			break;
		case 7:
			vt_osc_cwd( t, s );
			break;
		case 9:
			if ( s[0] == '9' && s[1] == ';' )
			{
				vt_osc_cwd_windows( t, s + 2 );
			}
			break;
		case 52:
			vt_osc_clip( t, s );
			break;
		default:
			break;  // includes 1 (icon name)
	}
}

/**
  * @brief  Execute a C0 control character.
  * @param  t Terminal.
  * @param  c Control character, 0x00 .. 0x1F (ESC, CAN and SUB excluded).
  * @retval None.
  */
static void vt_execute( vt_term *t, int c )
{
	switch ( c )
	{
		case 0x07:
			t->bells++;
			break;
		case 0x08:
			t->pending_wrap = 0;
			if ( t->cx > 0 )
			{
				t->cx--;
			}
			break;
		case 0x09:
			vt_tab_forward( t, 1 );
			break;
		case 0x0A:
		case 0x0B:
		case 0x0C:
			vt_index( t );
			if ( t->mode_newline )
			{
				t->cx = 0;
			}
			break;
		case 0x0D:
			t->cx = 0;
			t->pending_wrap = 0;
			break;
		case 0x0E:
			t->gl = 1;
			break;
		case 0x0F:
			t->gl = 0;
			break;
		default:
			break;
	}
}

/**
  * @brief  Length of the UTF-8 sequence a lead byte starts.
  * @param  lead First byte.
  * @retval 2 .. 4, or 0 if lead cannot start a sequence.
  */
static int vt_utf8_need( int lead )
{
	if ( lead >= 0xC0 && lead <= 0xDF )
	{
		return 2;
	}
	if ( lead >= 0xE0 && lead <= 0xEF )
	{
		return 3;
	}
	if ( lead >= 0xF0 && lead <= 0xF7 )
	{
		return 4;
	}
	return 0;
}

/**
  * @brief  Print a decoded non-ASCII code point.
  * @param  t Terminal.
  * @param  cp Code point; UTF-8 encoded C1 controls are dropped.
  * @retval None.
  */
static void vt_put_cp( vt_term *t, uint32_t cp )
{
	if ( cp >= 0x80 && cp <= 0x9F )
	{
		return;
	}
	vt_print( t, cp );
}

/**
  * @brief  Feed one byte >= 0x80 in ground state to the UTF-8 decoder.
  * @param  t Terminal.
  * @param  c Byte.
  * @retval None.
  */
static void vt_utf8_byte( vt_term *t, int c )
{
	uint32_t cp = 0xFFFD;
	int need;

	if ( ( c & 0xC0 ) == 0x80 )
	{
		if ( t->utf8_len == 0 )
		{
			vt_print( t, 0xFFFD );  // stray continuation byte
			return;
		}
		t->utf8[t->utf8_len++] = (char)c;
		need = vt_utf8_need( (unsigned char)t->utf8[0] );
		if ( t->utf8_len < need )
		{
			return;
		}
		util_utf8_decode( t->utf8, (size_t)need, &cp );
		t->utf8_len = 0;
		vt_put_cp( t, cp );
		return;
	}
	if ( t->utf8_len > 0 )
	{
		t->utf8_len = 0;
		vt_print( t, 0xFFFD );  // the previous sequence was cut short
	}
	if ( vt_utf8_need( c ) == 0 )
	{
		vt_print( t, 0xFFFD );
		return;
	}
	t->utf8[0] = (char)c;
	t->utf8_len = 1;
}

/**
  * @brief  Run one byte through the state machine (anything but ground text).
  * @param  t Terminal.
  * @param  c Byte.
  * @retval None.
  */
static void vt_byte( vt_term *t, int c )
{
	if ( c == 0x18 || c == 0x1A )
	{
		t->state = VT_ST_GROUND;  // CAN / SUB abort any sequence
		return;
	}
	if ( c == 0x1B )
	{
		if ( t->state == VT_ST_OSC )
		{
			vt_osc_dispatch( t );  // the '\' of ST is then a harmless ESC final
		}
		vt_clear_seq( t );
		t->state = VT_ST_ESCAPE;
		return;
	}
	switch ( t->state )
	{
		case VT_ST_GROUND:
			if ( c < 0x20 )
			{
				vt_execute( t, c );
			}
			break;
		case VT_ST_ESCAPE:
			if ( c < 0x20 )
			{
				vt_execute( t, c );
			}
			else if ( c < 0x30 )
			{
				vt_collect( t, c );
				t->state = VT_ST_ESCAPE_INTER;
			}
			else if ( c == '[' )
			{
				t->state = VT_ST_CSI_ENTRY;
			}
			else if ( c == ']' )
			{
				util_buf_reset( &t->str );
				t->state = VT_ST_OSC;
			}
			else if ( c == 'P' )
			{
				t->state = VT_ST_DCS_ENTRY;
			}
			else if ( c == 'X' || c == '^' || c == '_' )
			{
				t->state = VT_ST_SOS_IGNORE;
			}
			else if ( c < 0x7F )
			{
				t->state = VT_ST_GROUND;
				vt_esc_dispatch( t, c );
			}
			break;
		case VT_ST_ESCAPE_INTER:
			if ( c < 0x20 )
			{
				vt_execute( t, c );
			}
			else if ( c < 0x30 )
			{
				vt_collect( t, c );
			}
			else if ( c < 0x7F )
			{
				t->state = VT_ST_GROUND;
				vt_esc_dispatch( t, c );
			}
			break;
		case VT_ST_CSI_ENTRY:
		case VT_ST_CSI_PARAM:
			if ( c < 0x20 )
			{
				vt_execute( t, c );
			}
			else if ( c < 0x30 )
			{
				vt_collect( t, c );
				t->state = VT_ST_CSI_INTER;
			}
			else if ( c < 0x3C )
			{
				vt_csi_param( t, c );
				t->state = VT_ST_CSI_PARAM;
			}
			else if ( c < 0x40 )
			{
				if ( t->state == VT_ST_CSI_ENTRY )
				{
					t->prefix = (char)c;
					t->state = VT_ST_CSI_PARAM;
				}
				else
				{
					t->state = VT_ST_CSI_IGNORE;  // a prefix after parameters
				}
			}
			else if ( c < 0x7F )
			{
				t->state = VT_ST_GROUND;
				vt_csi_dispatch( t, c );
			}
			break;
		case VT_ST_CSI_INTER:
			if ( c < 0x20 )
			{
				vt_execute( t, c );
			}
			else if ( c < 0x30 )
			{
				vt_collect( t, c );
			}
			else if ( c < 0x40 )
			{
				t->state = VT_ST_CSI_IGNORE;
			}
			else if ( c < 0x7F )
			{
				t->state = VT_ST_GROUND;
				vt_csi_dispatch( t, c );
			}
			break;
		case VT_ST_CSI_IGNORE:
			if ( c < 0x20 )
			{
				vt_execute( t, c );
			}
			else if ( c >= 0x40 && c < 0x7F )
			{
				t->state = VT_ST_GROUND;
			}
			break;
		case VT_ST_OSC:
			if ( c == 0x07 )
			{
				t->state = VT_ST_GROUND;
				vt_osc_dispatch( t );
			}
			else if ( c >= 0x20 && c != 0x7F && t->str.len < VT_OSC_MAX )
			{
				util_buf_addc( &t->str, (char)c );
			}
			break;
		case VT_ST_DCS_ENTRY:
			if ( c >= 0x40 && c < 0x7F )
			{
				t->state = VT_ST_DCS_PASS;
			}
			break;
		default:
			break;  // DCS payload, SOS / PM / APC: discarded until ST
	}
}

/**
  * @brief  Change the number of rows of one screen.
  *
  * Shrinking first removes lines from the top, as many as it takes to keep
  * row keep on screen (into the history if to_hist), then drops lines from
  * the bottom.  Growing appends blank lines.  t->rows is still the old
  * height and t->cols the current width.
  *
  * @param  t Terminal.
  * @param  pl The screen's line array; may be reallocated.
  * @param  nrows New number of rows.
  * @param  keep Row that must stay on screen.
  * @param  to_hist 1 to move lines removed from the top into the history.
  * @retval Number of lines removed from the top.
  */
static int vt_resize_rows( vt_term *t, vt_line **pl, int nrows, int keep,
                           int to_hist )
{
	vt_line *l = *pl;
	int orows = t->rows, shift = 0, i;

	if ( nrows > orows )
	{
		l = util_realloc( l, (size_t)nrows * sizeof *l );
		for ( i = orows; i < nrows; i++ )
		{
			vt_line_init( &l[i], t->cols );
		}
		*pl = l;
		return 0;
	}
	keep = vt_clamp( keep, 0, orows - 1 );
	if ( keep >= nrows )
	{
		shift = keep - nrows + 1;
	}
	for ( i = 0; i < shift; i++ )
	{
		if ( to_hist )
		{
			vt_hist_push( t, &l[i] );
		}
		free( l[i].cells );
	}
	for ( i = shift + nrows; i < orows; i++ )
	{
		free( l[i].cells );
	}
	memmove( l, l + shift, (size_t)nrows * sizeof *l );
	*pl = util_realloc( l, (size_t)nrows * sizeof *l );
	return shift;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

vt_term *vt_create( int cols, int rows, int hist_limit )
{
	vt_term *t = util_calloc( 1, sizeof *t );

	t->cols = UTIL_MAX( cols, 1 );
	t->rows = UTIL_MAX( rows, 1 );
	t->main_screen = vt_lines_new( t->rows, t->cols );
	t->alt_screen = vt_lines_new( t->rows, t->cols );
	t->screen = t->main_screen;
	t->hist_cap = UTIL_MAX( hist_limit, 0 );
	if ( t->hist_cap > 0 )
	{
		t->hist = util_calloc( (size_t)t->hist_cap, sizeof *t->hist );
	}
	t->tabs = util_malloc( (size_t)t->cols );
	util_buf_init( &t->str );
	util_buf_init( &t->reply );
	util_buf_init( &t->clip );
	vt_reset( t );
	return t;
}

void vt_destroy( vt_term *t )
{
	if ( t == NULL )
	{
		return;
	}
	vt_clear_history( t );
	free( t->hist );
	vt_lines_free( t->main_screen, t->rows );
	vt_lines_free( t->alt_screen, t->rows );
	free( t->tabs );
	util_buf_free( &t->str );
	util_buf_free( &t->reply );
	util_buf_free( &t->clip );
	free( t );
}

void vt_write( vt_term *t, const char *data, size_t len )
{
	const unsigned char *p = (const unsigned char *)data;
	size_t i = 0, j, k;
	int c;

	if ( t == NULL || len == 0 )
	{
		return;
	}
	t->dirty = 1;
	while ( i < len )
	{
		c = p[i];
		if ( t->state != VT_ST_GROUND )
		{
			vt_byte( t, c );
			i++;
			continue;
		}
		if ( c >= 0x80 )
		{
			vt_utf8_byte( t, c );
			i++;
			continue;
		}
		if ( t->utf8_len > 0 )
		{
			t->utf8_len = 0;
			vt_print( t, 0xFFFD );  // a sequence cut short by plain ASCII
		}
		if ( c < 0x20 || c == 0x7F )
		{
			vt_byte( t, c );
			i++;
			continue;
		}
		j = i + 1;
		while ( j < len && p[j] >= 0x20 && p[j] < 0x7F )
		{
			j++;
		}
		if ( t->charset[t->gl] == 0 && !t->mode_insert )
		{
			vt_print_ascii( t, p + i, j - i );
		}
		else
		{
			for ( k = i; k < j; k++ )
			{
				vt_print( t, vt_map_charset( t, p[k] ) );
			}
		}
		i = j;
	}
}

void vt_resize( vt_term *t, int cols, int rows )
{
	int shift, y;

	cols = UTIL_MAX( cols, 1 );
	rows = UTIL_MAX( rows, 1 );
	if ( cols == t->cols && rows == t->rows )
	{
		return;
	}
	if ( rows != t->rows )
	{
		// while the alternate screen is up, the main cursor is the 1049 save
		y = t->alt_active ? t->saved.cy : t->cy;
		shift = vt_resize_rows( t, &t->main_screen, rows, y, 1 );
		t->saved.cy = UTIL_MAX( t->saved.cy - shift, 0 );
		if ( !t->alt_active )
		{
			t->cy -= shift;
		}
		vt_resize_rows( t, &t->alt_screen, rows, 0, 0 );
		t->rows = rows;
	}
	if ( cols != t->cols )
	{
		for ( y = 0; y < t->rows; y++ )
		{
			vt_line_set_width( &t->main_screen[y], cols );
			vt_line_set_width( &t->alt_screen[y], cols );
		}
		t->tabs = util_realloc( t->tabs, (size_t)cols );
		t->cols = cols;
	}
	t->screen = t->alt_active ? t->alt_screen : t->main_screen;
	vt_tabs_reset( t );
	t->top = 0;
	t->bottom = t->rows - 1;
	vt_move_to( t, t->cx, t->cy );
	t->dirty = 1;
}

void vt_set_history_limit( vt_term *t, int limit )
{
	vt_line *nh = NULL;
	int keep, drop, i;

	limit = UTIL_MAX( limit, 0 );
	if ( limit == t->hist_cap )
	{
		return;
	}
	keep = UTIL_MIN( t->hist_len, limit );
	drop = t->hist_len - keep;
	for ( i = 0; i < drop; i++ )
	{
		free( t->hist[( t->hist_start + i ) % t->hist_cap].cells );
	}
	if ( limit > 0 )
	{
		nh = util_calloc( (size_t)limit, sizeof *nh );
		for ( i = 0; i < keep; i++ )
		{
			nh[i] = t->hist[( t->hist_start + drop + i ) % t->hist_cap];
		}
	}
	free( t->hist );
	t->hist = nh;
	t->hist_cap = limit;
	t->hist_start = 0;
	t->hist_len = keep;
	t->dirty = 1;
}

void vt_clear_history( vt_term *t )
{
	int i;

	for ( i = 0; i < t->hist_len; i++ )
	{
		free( t->hist[( t->hist_start + i ) % t->hist_cap].cells );
	}
	t->hist_len = 0;
	t->hist_start = 0;
	t->dirty = 1;
}

void vt_reset( vt_term *t )
{
	int y;

	for ( y = 0; y < t->rows; y++ )
	{
		vt_fill( t->main_screen[y].cells, t->cols, &vt_cell_default );
		t->main_screen[y].wrapped = 0;
		vt_fill( t->alt_screen[y].cells, t->cols, &vt_cell_default );
		t->alt_screen[y].wrapped = 0;
	}
	t->screen = t->main_screen;
	t->alt_active = 0;
	t->cx = 0;
	t->cy = 0;
	t->pending_wrap = 0;
	t->pen = vt_cell_default;
	t->top = 0;
	t->bottom = t->rows - 1;
	vt_saved_reset( &t->saved );
	vt_saved_reset( &t->saved_alt );
	t->mode_cursor_keys = 0;
	t->mode_keypad = 0;
	t->mode_autowrap = 1;
	t->mode_origin = 0;
	t->mode_insert = 0;
	t->mode_newline = 0;
	t->mode_cursor_visible = 1;
	t->mode_reverse = 0;
	t->mode_bracketed_paste = 0;
	t->mode_focus = 0;
	t->mouse_mode = VT_MOUSE_NONE;
	t->mouse_sgr = 0;
	t->cursor_style = 0;
	vt_tabs_reset( t );
	t->charset[0] = 0;
	t->charset[1] = 0;
	t->gl = 0;
	t->state = VT_ST_GROUND;
	vt_clear_seq( t );
	util_buf_reset( &t->str );
	t->utf8_len = 0;
	t->last_char = 0;
	t->dirty = 1;
}

int vt_history_size( const vt_term *t )
{
	return t->alt_active ? 0 : t->hist_len;
}

int vt_total_lines( const vt_term *t )
{
	return vt_history_size( t ) + t->rows;
}

const vt_line *vt_get_line( const vt_term *t, int y )
{
	int hs = vt_history_size( t );

	if ( y < 0 )
	{
		return NULL;
	}
	if ( y < hs )
	{
		return &t->hist[( t->hist_start + y ) % t->hist_cap];
	}
	y -= hs;
	if ( y < t->rows )
	{
		return &t->screen[y];
	}
	return NULL;
}

void vt_get_cell( const vt_term *t, int x, int y, vt_cell *out )
{
	const vt_line *l = vt_get_line( t, y );

	if ( l == NULL || x < 0 || x >= l->ncells )
	{
		*out = vt_cell_default;
		return;
	}
	*out = l->cells[x];
}
