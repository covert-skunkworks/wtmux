//  Description:
//
//		copy.c -- copy mode: scroll back through a pane, select and copy.
//
//		The commands mirror tmux's copy-mode command names (send-keys -X ...)
//		so tmux key tables and user bindings work unchanged.  Copying always
//		lands in a paste buffer and, through srv_buffer_push(), on the
//		Windows clipboard.
//
//		Words follow the word-separators option: a word is a run of
//		characters that are neither spaces nor separators, and a run of
//		separators counts as a word of its own, like vi.  Searches are
//		case-insensitive unless the search text contains an upper-case
//		letter.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "copy.h"
#include "options.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define COPY_CLASS_SPACE  0
#define COPY_CLASS_SEP    1
#define COPY_CLASS_WORD   2

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static uint32_t copy_char( const wt_pane *p, int x, int y );
static int copy_line_len( const wt_pane *p, int y );
static int copy_class( uint32_t ch, int big );
static int copy_abs_y( const copy_mode *cm );
static void copy_clamp( wt_pane *p );
static void copy_goto( wt_pane *p, int x, int y );
static int copy_step( const wt_pane *p, int *x, int *y, int dir );
static int copy_class_at( const wt_pane *p, int x, int y, int big );
static void copy_next_word( wt_pane *p, int big );
static void copy_next_word_end( wt_pane *p, int big );
static void copy_previous_word( wt_pane *p, int big );
static void copy_word_bounds( const wt_pane *p, int x, int y, int *x0, int *x1 );
static void copy_order( const copy_mode *cm, int *x1, int *y1, int *x2, int *y2 );
static int copy_search( wt_pane *p, const char *text, int back );
static int copy_jump( wt_pane *p, char type, uint32_t ch );
static void copy_paragraph( wt_pane *p, int dir );
static void copy_text_range( const wt_pane *p, int y, int x0, int x1, util_buf *out );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Character at a position (space for blanks and wide tails).
  * @param  p Pane.
  * @param  x Column.
  * @param  y Absolute line.
  * @retval Code point.
  */
static uint32_t copy_char( const wt_pane *p, int x, int y )
{
	vt_cell c;

	vt_get_cell( p->term, x, y, &c );
	if ( ( c.attr & VT_ATTR_TAIL ) || c.ch == 0 )
	{
		return ' ';
	}
	return c.ch;
}

/**
  * @brief  Length of a line without trailing blanks.
  * @param  p Pane.
  * @param  y Absolute line.
  * @retval Columns up to the last non-blank, 0 for an empty line.
  */
static int copy_line_len( const wt_pane *p, int y )
{
	const vt_line *l = vt_get_line( p->term, y );
	int n;

	if ( l == NULL )
	{
		return 0;
	}
	for ( n = l->ncells; n > 0; n-- )
	{
		if ( l->cells[n - 1].ch != ' ' && l->cells[n - 1].ch != 0 )
		{
			break;
		}
	}
	return n;
}

/**
  * @brief  Character class for word motions.
  * @param  ch Code point.
  * @param  big Non-zero for W/B/E motions (only spaces separate).
  * @retval COPY_CLASS_*.
  */
static int copy_class( uint32_t ch, int big )
{
	const char *seps;

	if ( ch == ' ' || ch == '\t' || ch == 0 )
	{
		return COPY_CLASS_SPACE;
	}
	if ( big )
	{
		return COPY_CLASS_WORD;
	}
	seps = opt_str( "word-separators" );
	if ( ch < 128 && strchr( seps, (int)ch ) != NULL )
	{
		return COPY_CLASS_SEP;
	}
	return COPY_CLASS_WORD;
}

/**
  * @brief  Absolute line of the copy cursor.
  * @param  cm Copy state.
  * @retval Line index.
  */
static int copy_abs_y( const copy_mode *cm )
{
	return cm->top + cm->cy;
}

/**
  * @brief  Keep the view inside the history and the cursor inside the pane.
  * @param  p Pane in copy mode.
  * @retval None.
  */
static void copy_clamp( wt_pane *p )
{
	copy_mode *cm = p->copy;
	int hist = vt_history_size( p->term ), total = vt_total_lines( p->term );

	if ( cm->top > hist )
	{
		cm->top = hist;
	}
	if ( cm->top < 0 )
	{
		cm->top = 0;
	}
	cm->oy = hist - cm->top;
	if ( cm->cy >= p->term->rows )
	{
		cm->cy = p->term->rows - 1;
	}
	if ( cm->top + cm->cy >= total )
	{
		cm->cy = total - 1 - cm->top;
	}
	if ( cm->cy < 0 )
	{
		cm->cy = 0;
	}
	if ( cm->cx >= p->term->cols )
	{
		cm->cx = p->term->cols - 1;
	}
	if ( cm->cx < 0 )
	{
		cm->cx = 0;
	}
}

/**
  * @brief  Move the cursor to an absolute position, scrolling to show it.
  * @param  p Pane in copy mode.
  * @param  x Column.
  * @param  y Absolute line.
  * @retval None.
  */
static void copy_goto( wt_pane *p, int x, int y )
{
	copy_mode *cm = p->copy;
	int total = vt_total_lines( p->term );

	if ( y < 0 )
	{
		y = 0;
	}
	if ( y >= total )
	{
		y = total - 1;
	}
	if ( y < cm->top )
	{
		cm->top = y;
	}
	else if ( y >= cm->top + p->term->rows )
	{
		cm->top = y - p->term->rows + 1;
	}
	cm->cy = y - cm->top;
	cm->cx = x;
	copy_clamp( p );
}

/**
  * @brief  Step one character forward or back, crossing line ends.
  * @param  p Pane.
  * @param  x Column, updated.
  * @param  y Absolute line, updated.
  * @param  dir +1 or -1.
  * @retval 0 if moved, -1 at the start / end of the buffer.
  */
static int copy_step( const wt_pane *p, int *x, int *y, int dir )
{
	int total = vt_total_lines( p->term ), len;

	if ( dir > 0 )
	{
		len = copy_line_len( p, *y );
		if ( *x < len )
		{
			( *x )++;
			return 0;
		}
		if ( *y + 1 >= total )
		{
			return -1;
		}
		( *y )++;
		*x = 0;
		return 0;
	}
	if ( *x > 0 )
	{
		( *x )--;
		if ( *x > copy_line_len( p, *y ) )
		{
			*x = copy_line_len( p, *y );
		}
		return 0;
	}
	if ( *y == 0 )
	{
		return -1;
	}
	( *y )--;
	*x = copy_line_len( p, *y );
	return 0;
}

/**
  * @brief  Class of the character at a position; line ends count as space.
  * @param  p Pane.
  * @param  x Column.
  * @param  y Absolute line.
  * @param  big W/B/E mode.
  * @retval COPY_CLASS_*.
  */
static int copy_class_at( const wt_pane *p, int x, int y, int big )
{
	if ( x >= copy_line_len( p, y ) )
	{
		return COPY_CLASS_SPACE;
	}
	return copy_class( copy_char( p, x, y ), big );
}

/**
  * @brief  vi "w" / "W": start of the next word.
  * @param  p Pane in copy mode.
  * @param  big W mode.
  * @retval None.
  */
static void copy_next_word( wt_pane *p, int big )
{
	int x = p->copy->cx, y = copy_abs_y( p->copy );
	int cls = copy_class_at( p, x, y, big );

	if ( cls != COPY_CLASS_SPACE )
	{
		while ( copy_class_at( p, x, y, big ) == cls && copy_step( p, &x, &y, 1 ) == 0 )
		{
		}
	}
	while ( copy_class_at( p, x, y, big ) == COPY_CLASS_SPACE && copy_step( p, &x, &y, 1 ) == 0 )
	{
	}
	copy_goto( p, x, y );
}

/**
  * @brief  vi "e" / "E": end of the current or next word.
  * @param  p Pane in copy mode.
  * @param  big E mode.
  * @retval None.
  */
static void copy_next_word_end( wt_pane *p, int big )
{
	int x = p->copy->cx, y = copy_abs_y( p->copy ), cls, nx, ny;

	if ( copy_step( p, &x, &y, 1 ) != 0 )
	{
		return;
	}
	while ( copy_class_at( p, x, y, big ) == COPY_CLASS_SPACE && copy_step( p, &x, &y, 1 ) == 0 )
	{
	}
	cls = copy_class_at( p, x, y, big );
	for ( ;; )
	{
		nx = x;
		ny = y;
		if ( copy_step( p, &nx, &ny, 1 ) != 0 || ny != y || copy_class_at( p, nx, ny, big ) != cls )
		{
			break;
		}
		x = nx;
	}
	copy_goto( p, x, y );
}

/**
  * @brief  vi "b" / "B": start of the previous word.
  * @param  p Pane in copy mode.
  * @param  big B mode.
  * @retval None.
  */
static void copy_previous_word( wt_pane *p, int big )
{
	int x = p->copy->cx, y = copy_abs_y( p->copy ), cls, nx, ny;

	if ( copy_step( p, &x, &y, -1 ) != 0 )
	{
		return;
	}
	while ( copy_class_at( p, x, y, big ) == COPY_CLASS_SPACE && copy_step( p, &x, &y, -1 ) == 0 )
	{
	}
	cls = copy_class_at( p, x, y, big );
	for ( ;; )
	{
		nx = x;
		ny = y;
		if ( copy_step( p, &nx, &ny, -1 ) != 0 || ny != y || copy_class_at( p, nx, ny, big ) != cls )
		{
			break;
		}
		x = nx;
	}
	copy_goto( p, x, y );
}

/**
  * @brief  Columns of the word under a position.
  * @param  p Pane.
  * @param  x Column.
  * @param  y Absolute line.
  * @param  x0 Receives the first column.
  * @param  x1 Receives the last column.
  * @retval None.
  */
static void copy_word_bounds( const wt_pane *p, int x, int y, int *x0, int *x1 )
{
	int cls = copy_class_at( p, x, y, 0 ), len = copy_line_len( p, y );

	*x0 = x;
	*x1 = x;
	if ( cls == COPY_CLASS_SPACE )
	{
		return;
	}
	while ( *x0 > 0 && copy_class_at( p, *x0 - 1, y, 0 ) == cls )
	{
		( *x0 )--;
	}
	while ( *x1 + 1 < len && copy_class_at( p, *x1 + 1, y, 0 ) == cls )
	{
		( *x1 )++;
	}
}

/**
  * @brief  Selection corners in reading order.
  * @param  cm Copy state.
  * @param  x1 Receives the first column.
  * @param  y1 Receives the first line.
  * @param  x2 Receives the last column.
  * @param  y2 Receives the last line.
  * @retval None.
  */
static void copy_order( const copy_mode *cm, int *x1, int *y1, int *x2, int *y2 )
{
	int ax = cm->sel_x, ay = cm->sel_y, bx = cm->cx, by = copy_abs_y( cm );

	if ( ay < by || ( ay == by && ax <= bx ) )
	{
		*x1 = ax;
		*y1 = ay;
		*x2 = bx;
		*y2 = by;
	}
	else
	{
		*x1 = bx;
		*y1 = by;
		*x2 = ax;
		*y2 = ay;
	}
}

/**
  * @brief  Search for text and move the cursor to the match.
  * @param  p Pane in copy mode.
  * @param  text UTF-8 search text.
  * @param  back Search backwards.
  * @retval 0 if found, -1 if not.
  */
static int copy_search( wt_pane *p, const char *text, int back )
{
	uint32_t pat[256], ch;
	size_t len = strlen( text );
	int n = 0, k, fold = 1, total = vt_total_lines( p->term );
	int x, y, start_y, cols = p->term->cols, i, j, pass;

	while ( len > 0 && n < (int)UTIL_ARRAY_LEN( pat ) )
	{
		k = util_utf8_decode( text, len, &ch );
		if ( k <= 0 )
		{
			break;
		}
		if ( iswupper( (wint_t)ch ) )
		{
			fold = 0;  // smart case
		}
		pat[n++] = ch;
		text += k;
		len -= (size_t)k;
	}
	if ( n == 0 )
	{
		return -1;
	}
	start_y = copy_abs_y( p->copy );
	for ( pass = 0; pass < 2; pass++ )
	{
		for ( i = 0; i < total; i++ )
		{
			y = back ? start_y - i : start_y + i;
			if ( pass == 1 )
			{
				y = back ? total - 1 - i : i;
			}
			if ( y < 0 || y >= total )
			{
				break;
			}
			for ( j = 0; j <= cols - n; j++ )
			{
				x = back ? cols - n - j : j;
				if ( pass == 0 && i == 0 && ( back ? x >= p->copy->cx : x <= p->copy->cx ) )
				{
					continue;
				}
				for ( k = 0; k < n; k++ )
				{
					ch = copy_char( p, x + k, y );
					if ( fold ? towlower( (wint_t)ch ) != towlower( (wint_t)pat[k] ) : ch != pat[k] )
					{
						break;
					}
				}
				if ( k == n )
				{
					copy_goto( p, x, y );
					return 0;
				}
			}
		}
		if ( !opt_flag( "wrap-search" ) )
		{
			break;
		}
	}
	return -1;
}

/**
  * @brief  vi f / F / t / T within the current line.
  * @param  p Pane in copy mode.
  * @param  type 'f', 'F', 't' or 'T'.
  * @param  ch Character to find.
  * @retval 0 if found, -1 if not.
  */
static int copy_jump( wt_pane *p, char type, uint32_t ch )
{
	int y = copy_abs_y( p->copy ), x = p->copy->cx, len = copy_line_len( p, y ), i;

	if ( type == 'f' || type == 't' )
	{
		for ( i = x + ( type == 't' ? 2 : 1 ); i < len; i++ )
		{
			if ( copy_char( p, i, y ) == ch )
			{
				copy_goto( p, type == 't' ? i - 1 : i, y );
				return 0;
			}
		}
		return -1;
	}
	for ( i = x - ( type == 'T' ? 2 : 1 ); i >= 0; i-- )
	{
		if ( copy_char( p, i, y ) == ch )
		{
			copy_goto( p, type == 'T' ? i + 1 : i, y );
			return 0;
		}
	}
	return -1;
}

/**
  * @brief  Move to the next / previous empty line ({ and }).
  * @param  p Pane in copy mode.
  * @param  dir +1 or -1.
  * @retval None.
  */
static void copy_paragraph( wt_pane *p, int dir )
{
	int y = copy_abs_y( p->copy ), total = vt_total_lines( p->term );

	// Skip the empty lines we are on, then find the next empty one.
	while ( y + dir >= 0 && y + dir < total && copy_line_len( p, y ) == 0 )
	{
		y += dir;
	}
	while ( y + dir >= 0 && y + dir < total && copy_line_len( p, y ) != 0 )
	{
		y += dir;
	}
	copy_goto( p, 0, y );
}

/**
  * @brief  Append the text of columns x0..x1 of a line.
  * @param  p Pane.
  * @param  y Absolute line.
  * @param  x0 First column.
  * @param  x1 Last column (inclusive).
  * @param  out Buffer.
  * @retval None.
  */
static void copy_text_range( const wt_pane *p, int y, int x0, int x1, util_buf *out )
{
	const vt_line *l = vt_get_line( p->term, y );
	size_t start = out->len;
	int x;

	if ( l == NULL )
	{
		return;
	}
	for ( x = x0; x <= x1 && x < l->ncells; x++ )
	{
		if ( l->cells[x].attr & VT_ATTR_TAIL )
		{
			continue;
		}
		util_buf_add_utf8( out, l->cells[x].ch != 0 ? l->cells[x].ch : ' ' );
	}
	while ( out->len > start && out->data[out->len - 1] == ' ' )
	{
		out->data[--out->len] = '\0';
	}
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void copy_enter( wt_pane *p, int flags )
{
	copy_mode *cm = p->copy;

	if ( cm == NULL )
	{
		cm = util_calloc( 1, sizeof *cm );
		cm->hist_len = vt_history_size( p->term );
		cm->top = cm->hist_len;
		cm->cx = p->term->cx;
		cm->cy = p->term->cy;
		cm->want_x = cm->cx;
		cm->pushed = p->term->hist_pushed;
		cm->exit_bottom = ( flags & COPY_EXIT_BOTTOM ) != 0;
		cm->by_mouse = ( flags & COPY_BY_MOUSE ) != 0;
		p->copy = cm;
		copy_clamp( p );
	}
	if ( flags & COPY_PAGE_UP )
	{
		cm->top -= p->term->rows;
		copy_clamp( p );
	}
	srv_redraw_window( p->win );
}

void copy_exit( wt_pane *p )
{
	if ( p->copy == NULL )
	{
		return;
	}
	free( p->copy );
	p->copy = NULL;
	srv_redraw_window( p->win );
}

void copy_sync( wt_pane *p )
{
	copy_mode *cm = p->copy;
	int hist = vt_history_size( p->term );
	int64_t pushed = (int64_t)( p->term->hist_pushed - cm->pushed );
	int64_t dropped = pushed - ( hist - cm->hist_len );

	// Lines dropped from the full history shift every index down.
	if ( dropped > 0 && hist >= cm->hist_len )
	{
		cm->top -= (int)dropped;
		cm->sel_y -= (int)dropped;
		// An anchor that fell out of the history sticks to the oldest line.
		if ( cm->sel_y < 0 )
		{
			cm->sel_y = 0;
			cm->sel_x = 0;
		}
	}
	cm->pushed = p->term->hist_pushed;
	cm->hist_len = hist;
	copy_clamp( p );
}

void copy_scroll( wt_pane *p, int lines )
{
	copy_mode *cm = p->copy;

	cm->top -= lines;
	copy_clamp( p );
	if ( lines < 0 && cm->exit_bottom && cm->oy == 0 && !cm->sel_active )
	{
		copy_exit( p );
	}
}

void copy_mouse_start( wt_pane *p, int x, int y, int mode )
{
	copy_mode *cm = p->copy;
	int ay, x0, x1;

	cm->cx = x;
	cm->cy = y;
	copy_clamp( p );
	ay = copy_abs_y( cm );
	cm->sel_active = 1;
	cm->rect = 0;
	cm->sel_mode = mode;
	if ( mode == COPY_SEL_WORD )
	{
		copy_word_bounds( p, cm->cx, ay, &x0, &x1 );
		cm->sel_x = x0;
		cm->sel_y = ay;
		cm->cx = x1;
		cm->sel_mode = COPY_SEL_CHAR;
	}
	else if ( mode == COPY_SEL_LINE )
	{
		cm->sel_x = 0;
		cm->sel_y = ay;
	}
	else
	{
		cm->sel_x = cm->cx;
		cm->sel_y = ay;
	}
	cm->want_x = cm->cx;
}

void copy_mouse_extend( wt_pane *p, int x, int y )
{
	copy_mode *cm = p->copy;

	if ( y < 0 )
	{
		cm->top--;
		y = 0;
	}
	else if ( y >= p->term->rows )
	{
		cm->top++;
		y = p->term->rows - 1;
	}
	cm->cx = x;
	cm->cy = y;
	copy_clamp( p );
	cm->want_x = cm->cx;
}

char *copy_selection_text( const wt_pane *p )
{
	const copy_mode *cm = p->copy;
	const vt_line *l;
	util_buf b;
	int x1, y1, x2, y2, y, xa, xb, lo, hi;

	if ( cm == NULL || !cm->sel_active )
	{
		return NULL;
	}
	copy_order( cm, &x1, &y1, &x2, &y2 );
	lo = UTIL_MIN( cm->sel_x, cm->cx );
	hi = UTIL_MAX( cm->sel_x, cm->cx );
	util_buf_init( &b );
	for ( y = y1; y <= y2; y++ )
	{
		if ( cm->sel_mode == COPY_SEL_LINE )
		{
			xa = 0;
			xb = p->term->cols;
		}
		else if ( cm->rect )
		{
			xa = lo;
			xb = hi;
		}
		else
		{
			xa = y == y1 ? x1 : 0;
			xb = y == y2 ? x2 : p->term->cols;
		}
		copy_text_range( p, y, xa, xb, &b );
		l = vt_get_line( p->term, y );
		// A soft-wrapped line continues on the next one: no newline there.
		if ( y < y2 && !( l != NULL && l->wrapped && !cm->rect && cm->sel_mode != COPY_SEL_LINE ) )
		{
			util_buf_addc( &b, '\n' );
		}
	}
	return util_buf_detach( &b );
}

int copy_copy_selection( wt_pane *p, int append )
{
	char *text = copy_selection_text( p ), *joined;

	if ( text == NULL || text[0] == '\0' )
	{
		free( text );
		return -1;
	}
	if ( append && srv_state.nbuffers > 0 )
	{
		joined = util_printf( "%s%s", srv_state.buffers[0], text );
		free( srv_state.buffers[0] );
		memmove( &srv_state.buffers[0], &srv_state.buffers[1],
		         (size_t)( srv_state.nbuffers - 1 ) * sizeof *srv_state.buffers );
		srv_state.nbuffers--;
		srv_buffer_push( joined, 1 );
		free( joined );
	}
	else
	{
		srv_buffer_push( text, 1 );
	}
	free( text );
	return 0;
}

int copy_is_selected( const wt_pane *p, int x, int absy )
{
	const copy_mode *cm = p->copy;
	int x1, y1, x2, y2;

	if ( cm == NULL || !cm->sel_active )
	{
		return 0;
	}
	copy_order( cm, &x1, &y1, &x2, &y2 );
	if ( absy < y1 || absy > y2 )
	{
		return 0;
	}
	if ( cm->sel_mode == COPY_SEL_LINE )
	{
		return 1;
	}
	if ( cm->rect )
	{
		return x >= UTIL_MIN( cm->sel_x, cm->cx ) && x <= UTIL_MAX( cm->sel_x, cm->cx );
	}
	if ( y1 == y2 )
	{
		return x >= x1 && x <= x2;
	}
	if ( absy == y1 )
	{
		return x >= x1;
	}
	if ( absy == y2 )
	{
		return x <= x2;
	}
	return 1;
}

void copy_position( const wt_pane *p, char *out, size_t size )
{
	snprintf( out, size, "[%d/%d]", p->copy->oy, vt_history_size( p->term ) );
}

int copy_command( wt_pane *p, wt_client *c, const char *name, const char *arg, char **err )
{
	copy_mode *cm = p->copy;
	int rows = p->term->rows, ay = copy_abs_y( cm ), len, x0, x1, x, cancel = 0;
	uint32_t ch;
	util_buf b;

	(void)c;
	if ( strcmp( name, "cursor-left" ) == 0 )
	{
		if ( cm->cx > 0 )
		{
			cm->cx--;
		}
		cm->want_x = cm->cx;
	}
	else if ( strcmp( name, "cursor-right" ) == 0 )
	{
		if ( cm->cx < p->term->cols - 1 )
		{
			cm->cx++;
		}
		cm->want_x = cm->cx;
	}
	else if ( strcmp( name, "cursor-up" ) == 0 )
	{
		copy_goto( p, cm->want_x, ay - 1 );
	}
	else if ( strcmp( name, "cursor-down" ) == 0 || strcmp( name, "cursor-down-and-cancel" ) == 0 )
	{
		if ( name[11] == '-' && ay + 1 >= vt_total_lines( p->term ) )
		{
			cancel = 1;
		}
		copy_goto( p, cm->want_x, ay + 1 );
	}
	else if ( strcmp( name, "start-of-line" ) == 0 )
	{
		cm->cx = 0;
		cm->want_x = 0;
	}
	else if ( strcmp( name, "back-to-indentation" ) == 0 )
	{
		len = copy_line_len( p, ay );
		for ( x = 0; x < len && copy_char( p, x, ay ) == ' '; x++ )
		{
		}
		cm->cx = x < len ? x : 0;
		cm->want_x = cm->cx;
	}
	else if ( strcmp( name, "end-of-line" ) == 0 )
	{
		len = copy_line_len( p, ay );
		cm->cx = len > 0 ? len - 1 : 0;
		cm->want_x = cm->cx;
	}
	else if ( strcmp( name, "top-line" ) == 0 )
	{
		cm->cy = 0;
	}
	else if ( strcmp( name, "middle-line" ) == 0 )
	{
		cm->cy = rows / 2;
	}
	else if ( strcmp( name, "bottom-line" ) == 0 )
	{
		cm->cy = rows - 1;
	}
	else if ( strcmp( name, "history-top" ) == 0 )
	{
		copy_goto( p, 0, 0 );
	}
	else if ( strcmp( name, "history-bottom" ) == 0 )
	{
		cm->top = vt_history_size( p->term );
		copy_goto( p, 0, vt_total_lines( p->term ) - 1 );
		copy_goto( p, copy_line_len( p, copy_abs_y( cm ) ), copy_abs_y( cm ) );
	}
	else if ( strcmp( name, "page-up" ) == 0 || strcmp( name, "halfpage-up" ) == 0 || strcmp( name, "scroll-up" ) == 0 )
	{
		cm->top -= name[0] == 'p' ? rows : ( name[0] == 'h' ? rows / 2 : 1 );
	}
	else if ( strcmp( name, "page-down" ) == 0 || strcmp( name, "halfpage-down" ) == 0
	       || strcmp( name, "scroll-down" ) == 0 || strcmp( name, "page-down-and-cancel" ) == 0
	       || strcmp( name, "halfpage-down-and-cancel" ) == 0 || strcmp( name, "scroll-down-and-cancel" ) == 0 )
	{
		cm->top += name[0] == 'p' ? rows : ( name[0] == 'h' ? rows / 2 : 1 );
		copy_clamp( p );
		if ( cm->oy == 0 && ( strstr( name, "cancel" ) != NULL || cm->exit_bottom ) && !cm->sel_active )
		{
			cancel = 1;
		}
	}
	else if ( strcmp( name, "next-word" ) == 0 )
	{
		copy_next_word( p, 0 );
	}
	else if ( strcmp( name, "next-space" ) == 0 )
	{
		copy_next_word( p, 1 );
	}
	else if ( strcmp( name, "next-word-end" ) == 0 )
	{
		copy_next_word_end( p, 0 );
	}
	else if ( strcmp( name, "next-space-end" ) == 0 )
	{
		copy_next_word_end( p, 1 );
	}
	else if ( strcmp( name, "previous-word" ) == 0 )
	{
		copy_previous_word( p, 0 );
	}
	else if ( strcmp( name, "previous-space" ) == 0 )
	{
		copy_previous_word( p, 1 );
	}
	else if ( strcmp( name, "next-paragraph" ) == 0 )
	{
		copy_paragraph( p, 1 );
	}
	else if ( strcmp( name, "previous-paragraph" ) == 0 )
	{
		copy_paragraph( p, -1 );
	}
	else if ( strcmp( name, "begin-selection" ) == 0 )
	{
		cm->sel_active = 1;
		cm->sel_mode = COPY_SEL_CHAR;
		cm->sel_x = cm->cx;
		cm->sel_y = ay;
	}
	else if ( strcmp( name, "select-line" ) == 0 )
	{
		cm->sel_active = 1;
		cm->sel_mode = COPY_SEL_LINE;
		cm->sel_x = 0;
		cm->sel_y = ay;
	}
	else if ( strcmp( name, "select-word" ) == 0 )
	{
		copy_word_bounds( p, cm->cx, ay, &x0, &x1 );
		cm->sel_active = 1;
		cm->sel_mode = COPY_SEL_CHAR;
		cm->sel_x = x0;
		cm->sel_y = ay;
		cm->cx = x1;
	}
	else if ( strcmp( name, "clear-selection" ) == 0 )
	{
		cm->sel_active = 0;
	}
	else if ( strcmp( name, "rectangle-toggle" ) == 0 || strcmp( name, "rectangle-on" ) == 0
	       || strcmp( name, "rectangle-off" ) == 0 )
	{
		if ( strcmp( name, "rectangle-toggle" ) == 0 )
		{
			cm->rect = !cm->rect;
		}
		else
		{
			cm->rect = strcmp( name, "rectangle-on" ) == 0;
		}
	}
	else if ( strcmp( name, "other-end" ) == 0 )
	{
		if ( cm->sel_active )
		{
			x = cm->sel_x;
			len = cm->sel_y;
			cm->sel_x = cm->cx;
			cm->sel_y = ay;
			copy_goto( p, x, len );
		}
	}
	else if ( strcmp( name, "copy-selection" ) == 0 || strcmp( name, "copy-pipe" ) == 0 )
	{
		copy_copy_selection( p, 0 );
		cm->sel_active = 0;
	}
	else if ( strcmp( name, "copy-selection-no-clear" ) == 0 || strcmp( name, "copy-pipe-no-clear" ) == 0 )
	{
		copy_copy_selection( p, 0 );
	}
	else if ( strcmp( name, "copy-selection-and-cancel" ) == 0 || strcmp( name, "copy-pipe-and-cancel" ) == 0 )
	{
		copy_copy_selection( p, 0 );
		cancel = 1;
	}
	else if ( strcmp( name, "append-selection" ) == 0 || strcmp( name, "append-selection-and-cancel" ) == 0 )
	{
		copy_copy_selection( p, 1 );
		cancel = strstr( name, "cancel" ) != NULL;
	}
	else if ( strcmp( name, "copy-end-of-line" ) == 0 || strcmp( name, "copy-line" ) == 0
	       || strcmp( name, "copy-end-of-line-and-cancel" ) == 0 || strcmp( name, "copy-line-and-cancel" ) == 0 )
	{
		util_buf_init( &b );
		copy_text_range( p, ay, strncmp( name, "copy-line", 9 ) == 0 ? 0 : cm->cx, p->term->cols, &b );
		if ( b.len > 0 )
		{
			srv_buffer_push( b.data, 1 );
		}
		util_buf_free( &b );
		cancel = 1;
	}
	else if ( strcmp( name, "cancel" ) == 0 )
	{
		cancel = 1;
	}
	else if ( strcmp( name, "search-forward" ) == 0 || strcmp( name, "search-backward" ) == 0
	       || strcmp( name, "search-forward-incremental" ) == 0 || strcmp( name, "search-backward-incremental" ) == 0
	       || strcmp( name, "search-forward-text" ) == 0 || strcmp( name, "search-backward-text" ) == 0 )
	{
		if ( arg != NULL && arg[0] != '\0' )
		{
			util_strlcpy( cm->search, arg, sizeof cm->search );
		}
		cm->search_back = strstr( name, "backward" ) != NULL;
		if ( cm->search[0] != '\0' && copy_search( p, cm->search, cm->search_back ) != 0 && c != NULL )
		{
			srv_client_message( c, "No match: %s", cm->search );
		}
	}
	else if ( strcmp( name, "search-again" ) == 0 || strcmp( name, "search-reverse" ) == 0 )
	{
		if ( cm->search[0] != '\0'
		  && copy_search( p, cm->search, name[7] == 'r' ? !cm->search_back : cm->search_back ) != 0 && c != NULL )
		{
			srv_client_message( c, "No match: %s", cm->search );
		}
	}
	else if ( strcmp( name, "jump-forward" ) == 0 || strcmp( name, "jump-backward" ) == 0
	       || strcmp( name, "jump-to-forward" ) == 0 || strcmp( name, "jump-to-backward" ) == 0 )
	{
		int n = arg != NULL ? util_utf8_decode( arg, strlen( arg ), &ch ) : 0;
		key_code k;

		// command-prompt -1 hands over the key's name ("Space"), which is
		// more than one character: take the key it names, not its 'S'.
		if ( n > 0 && (size_t)n < strlen( arg ) )
		{
			k = key_parse( arg );
			n = k != KEY_NONE && ( k & KEY_MOD_MASK ) == 0 && k < KEY_SPECIAL ? 1 : 0;
			ch = (uint32_t)k;
		}
		if ( n > 0 )
		{
			cm->jump_type = name[5] == 't' ? ( strstr( name, "forward" ) ? 't' : 'T' )
			                               : ( strstr( name, "forward" ) ? 'f' : 'F' );
			cm->jump_char = ch;
			copy_jump( p, cm->jump_type, ch );
		}
	}
	else if ( strcmp( name, "jump-again" ) == 0 || strcmp( name, "jump-reverse" ) == 0 )
	{
		if ( cm->jump_type != 0 )
		{
			char t = cm->jump_type;

			if ( name[5] == 'r' )
			{
				t = t == 'f' ? 'F' : t == 'F' ? 'f' : t == 't' ? 'T' : 't';
			}
			copy_jump( p, t, cm->jump_char );
		}
	}
	else if ( strcmp( name, "goto-line" ) == 0 )
	{
		if ( arg != NULL )
		{
			cm->top = vt_history_size( p->term ) - atoi( arg );
		}
	}
	else if ( strcmp( name, "refresh-from-pane" ) == 0 || strcmp( name, "stop-selection" ) == 0
	       || strcmp( name, "set-mark" ) == 0 || strcmp( name, "jump-to-mark" ) == 0
	       || strcmp( name, "next-matching-bracket" ) == 0 || strcmp( name, "previous-matching-bracket" ) == 0
	       || strcmp( name, "toggle-position" ) == 0 )
	{
		// Accepted for compatibility; nothing to do.
	}
	else
	{
		*err = util_printf( "unknown copy-mode command: %s", name );
		return -1;
	}
	if ( cancel )
	{
		copy_exit( p );
		return 0;
	}
	copy_clamp( p );
	srv_redraw_window( p->win );
	return 0;
}
