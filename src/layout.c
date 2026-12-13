//  Description:
//
//		layout.c -- the tree that divides a window into panes.
//
//		The tree model and the layout-string format are described in
//		layout.h.  What this file adds is how a size change travels down the
//		tree.  Whenever a cell is resized its children have to follow: across
//		the cell's own direction every child simply takes the new size, but
//		along it the change has to be shared out, and how depends on what
//		caused it:
//
//		  LAY_FIT_PROP   the window was resized: every child scales by the
//		                 same factor, rounded so the sizes still add up
//		  LAY_FIT_END    the cell's trailing edge moved (border drag,
//		                 resize-pane, a removed neighbour): the last child
//		                 absorbs a gain; a loss is taken from the last child
//		                 down to its minimum, then the one before, and so on
//		  LAY_FIT_START  the leading edge moved: the same from the front
//
//		Moving an edge rather than rescaling everything is what makes a
//		border drag feel local -- only the panes touching that border change.
//
//		Every cell has a minimum size (1x1 for a pane; for an inner cell the
//		children's minimums plus borders along its direction and the largest
//		child minimum across it) and no operation goes below it.  When the
//		window itself is smaller than the tree's minimum, the tree keeps its
//		minimum and overflows; the renderer clips it.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "layout.h"
#include "util.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

// Axes, used to pick a cell's width or height.
#define LAY_X  0
#define LAY_Y  1

// How a cell's children share a size change along the cell's own direction
// (see the description at the top).
#define LAY_FIT_PROP   0
#define LAY_FIT_END    1
#define LAY_FIT_START  2

// Nesting limit for lay_parse(), so a hostile string cannot exhaust the stack.
#define LAY_MAX_DEPTH  64

// Largest number lay_parse() accepts: far beyond any real window, small
// enough that sums of sizes cannot overflow.
#define LAY_MAX_NUM    100000

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

/** Bounded output buffer for lay_dump(). */
typedef struct
{
	char   *out;
	size_t  size;
	size_t  len;
	int     full;  // set once anything did not fit
} lay_writer;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static lay_cell *lay_alloc( lay_type type, int sx, int sy );
static int lay_axis( lay_type type );
static int lay_size( const lay_cell *c, int axis );
static void lay_set_size( lay_cell *c, int axis, int size );
static int lay_index( const lay_cell *c );
static void lay_insert_kid( lay_cell *parent, int idx, lay_cell *kid );
static void lay_remove_kid( lay_cell *parent, int idx );
static void lay_replace( lay_cell **root, lay_cell *old, lay_cell *with );
static int lay_min( const lay_cell *c, int axis );
static void lay_divide( int *t, int n, int avail );
static void lay_scale( int *t, int n, int from, int to );
static void lay_shift( int *t, const int *m, int n, int delta, int at_start );
static void lay_fit_mins( int *t, const int *m, int n );
static void lay_resize_cell( lay_cell *c, int axis, int size, int fit );
static lay_cell *lay_find_side( lay_cell *c, lay_type type, int next );
static int lay_collect( lay_cell *c, lay_cell **out, int max, int n );
static lay_cell *lay_row( lay_type type, void *const *panes, int n, int sx,
                          int sy );
static lay_cell *lay_main( lay_type type, void *const *panes, int n, int sx,
                           int sy, int msize );
static lay_cell *lay_tiled( void *const *panes, int n, int sx, int sy );
static uint16_t lay_checksum( const char *s );
static void lay_put( lay_writer *w, const char *s );
static void lay_dump_cell( lay_writer *w, const lay_cell *c,
                           lay_pane_id_fn id );
static int lay_hex( int ch );
static int lay_expect( const char **sp, int ch );
static int lay_parse_num( const char **sp, int *v );
static lay_cell *lay_parse_cell( const char **sp, int depth );
static int lay_consistent( const lay_cell *c );
static lay_cell *lay_collapse( lay_cell *c );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Allocate a cell with no parent, children or pane.
  * @param  type Cell type.
  * @param  sx Width.
  * @param  sy Height.
  * @retval New cell at offset 0,0.
  */
static lay_cell *lay_alloc( lay_type type, int sx, int sy )
{
	lay_cell *c = util_calloc( 1, sizeof *c );

	c->type = type;
	c->sx = sx;
	c->sy = sy;
	return c;
}

/**
  * @brief  Axis along which an inner cell lays out its children.
  * @param  type LAY_LEFTRIGHT or LAY_TOPBOTTOM.
  * @retval LAY_Y for LAY_TOPBOTTOM, LAY_X otherwise.
  */
static int lay_axis( lay_type type )
{
	return type == LAY_TOPBOTTOM ? LAY_Y : LAY_X;
}

/**
  * @brief  Size of a cell along an axis.
  * @param  c Cell.
  * @param  axis LAY_X or LAY_Y.
  * @retval Width for LAY_X, height for LAY_Y.
  */
static int lay_size( const lay_cell *c, int axis )
{
	return axis == LAY_X ? c->sx : c->sy;
}

/**
  * @brief  Set a cell's size along an axis, without touching its children.
  * @param  c Cell.
  * @param  axis LAY_X or LAY_Y.
  * @param  size New size.
  * @retval None.
  */
static void lay_set_size( lay_cell *c, int axis, int size )
{
	if ( axis == LAY_X )
	{
		c->sx = size;
	}
	else
	{
		c->sy = size;
	}
}

/**
  * @brief  Position of a cell among its parent's children.
  * @param  c Cell.
  * @retval Index, or -1 if the cell has no parent.
  */
static int lay_index( const lay_cell *c )
{
	int i;

	if ( c->parent == NULL )
	{
		return -1;
	}
	for ( i = 0; i < c->parent->nkids; i++ )
	{
		if ( c->parent->kids[i] == c )
		{
			return i;
		}
	}
	return -1;
}

/**
  * @brief  Insert a child into an inner cell's list.
  * @param  parent Cell receiving the child.
  * @param  idx Position, 0 .. parent->nkids.
  * @param  kid Child; its parent pointer is set.
  * @retval None.
  */
static void lay_insert_kid( lay_cell *parent, int idx, lay_cell *kid )
{
	parent->kids = util_realloc( parent->kids, (size_t)( parent->nkids + 1 )
	                                           * sizeof *parent->kids );
	memmove( parent->kids + idx + 1, parent->kids + idx,
	         (size_t)( parent->nkids - idx ) * sizeof *parent->kids );
	parent->kids[idx] = kid;
	parent->nkids++;
	kid->parent = parent;
}

/**
  * @brief  Take a child out of an inner cell's list (the child is not freed).
  * @param  parent Cell holding the child.
  * @param  idx Position of the child.
  * @retval None.
  */
static void lay_remove_kid( lay_cell *parent, int idx )
{
	memmove( parent->kids + idx, parent->kids + idx + 1,
	         (size_t)( parent->nkids - idx - 1 ) * sizeof *parent->kids );
	parent->nkids--;
}

/**
  * @brief  Put a cell in another cell's place in the tree.
  * @param  root Root pointer, updated if old was the root.
  * @param  old Cell being replaced; it is left without a parent.
  * @param  with Replacement.
  * @retval None.
  */
static void lay_replace( lay_cell **root, lay_cell *old, lay_cell *with )
{
	int idx = lay_index( old );

	with->parent = old->parent;
	if ( old->parent == NULL )
	{
		*root = with;
	}
	else
	{
		old->parent->kids[idx] = with;
	}
	old->parent = NULL;
}

/**
  * @brief  Smallest size a cell can have along an axis.
  * @param  c Cell.
  * @param  axis LAY_X or LAY_Y.
  * @retval 1 for a pane; for an inner cell the children's minimums plus
  *         borders along its own axis, the largest child minimum across it.
  */
static int lay_min( const lay_cell *c, int axis )
{
	int i, k, m = 0;
	int along;

	if ( c->type == LAY_PANE )
	{
		return 1;
	}
	along = ( lay_axis( c->type ) == axis );
	for ( i = 0; i < c->nkids; i++ )
	{
		k = lay_min( c->kids[i], axis );
		if ( along )
		{
			m += k;
		}
		else if ( k > m )
		{
			m = k;
		}
	}
	if ( along )
	{
		m += c->nkids - 1;
	}
	return m;
}

/**
  * @brief  Split avail cells evenly into n sizes.
  *
  * The remainder goes one cell each to the last sizes, so the sizes never
  * differ by more than one and the extra space sits at the right / bottom.
  *
  * @param  t Receives n sizes.
  * @param  n Number of sizes.
  * @param  avail Total to share out.
  * @retval None.
  */
static void lay_divide( int *t, int n, int avail )
{
	int i;

	for ( i = 0; i < n; i++ )
	{
		t[i] = avail / n + ( i >= n - avail % n ? 1 : 0 );
	}
}

/**
  * @brief  Scale sizes proportionally so they sum to a new total.
  *
  * Largest-remainder rounding keeps the sum exact; ties favour the later
  * sizes.  Minimums are not considered here (see lay_fit_mins()).
  *
  * @param  t Sizes, scaled in place.
  * @param  n Number of sizes.
  * @param  from Current sum of t, > 0.
  * @param  to Wanted sum.
  * @retval None.
  */
static void lay_scale( int *t, int n, int from, int to )
{
	int *r;
	int i, best, left = to;
	int64_t q;

	r = util_malloc( (size_t)n * sizeof *r );
	for ( i = 0; i < n; i++ )
	{
		q = (int64_t)t[i] * to;
		t[i] = (int)( q / from );
		r[i] = (int)( q % from );
		left -= t[i];
	}
	// Each floor loses less than one cell, so fewer than n are left over.
	while ( left > 0 )
	{
		best = 0;
		for ( i = 1; i < n; i++ )
		{
			if ( r[i] >= r[best] )
			{
				best = i;
			}
		}
		t[best]++;
		r[best] = -1;
		left--;
	}
	free( r );
}

/**
  * @brief  Apply a size change at one end of a row of sizes.
  *
  * A gain goes entirely to the end cell; a loss is taken from the end cell
  * down to its minimum, then from its neighbour, and so on.
  *
  * @param  t Sizes, changed in place.
  * @param  m Minimum for each size.
  * @param  n Number of sizes.
  * @param  delta Signed change of the total.
  * @param  at_start Non-zero to work from the first size, else the last.
  * @retval None.
  */
static void lay_shift( int *t, const int *m, int n, int delta, int at_start )
{
	int k, i, take, need;

	if ( delta >= 0 )
	{
		t[at_start ? 0 : n - 1] += delta;
		return;
	}
	need = -delta;
	for ( k = 0; k < n && need > 0; k++ )
	{
		i = at_start ? k : n - 1 - k;
		take = UTIL_MIN( t[i] - m[i], need );
		if ( take > 0 )
		{
			t[i] -= take;
			need -= take;
		}
	}
}

/**
  * @brief  Raise sizes below their minimum, paying from the others.
  *
  * The cells raised are paid for one cell at a time by whichever size has
  * the most room above its own minimum, so the sum is unchanged as long as
  * it covers the sum of the minimums.
  *
  * @param  t Sizes, changed in place.
  * @param  m Minimum for each size.
  * @param  n Number of sizes.
  * @retval None.
  */
static void lay_fit_mins( int *t, const int *m, int n )
{
	int i, best, excess = 0;

	for ( i = 0; i < n; i++ )
	{
		if ( t[i] < m[i] )
		{
			excess += m[i] - t[i];
			t[i] = m[i];
		}
	}
	while ( excess > 0 )
	{
		best = 0;
		for ( i = 1; i < n; i++ )
		{
			if ( t[i] - m[i] >= t[best] - m[best] )
			{
				best = i;
			}
		}
		if ( t[best] <= m[best] )
		{
			break;  // the total is below the minimum: caller's mistake
		}
		t[best]--;
		excess--;
	}
}

/**
  * @brief  Resize a cell along one axis and make its subtree follow.
  * @param  c Cell to resize.
  * @param  axis LAY_X or LAY_Y.
  * @param  size New size; must be at least lay_min( c, axis ).
  * @param  fit LAY_FIT_PROP, LAY_FIT_END or LAY_FIT_START (see the top).
  * @retval None.
  */
static void lay_resize_cell( lay_cell *c, int axis, int size, int fit )
{
	int *t, *m;
	int i, n, cur = 0;

	lay_set_size( c, axis, size );
	if ( c->type == LAY_PANE )
	{
		return;
	}
	n = c->nkids;
	if ( lay_axis( c->type ) != axis )
	{
		for ( i = 0; i < n; i++ )
		{
			lay_resize_cell( c->kids[i], axis, size, fit );
		}
		return;
	}
	t = util_malloc( (size_t)n * sizeof *t );
	m = util_malloc( (size_t)n * sizeof *m );
	for ( i = 0; i < n; i++ )
	{
		t[i] = lay_size( c->kids[i], axis );
		m[i] = lay_min( c->kids[i], axis );
		cur += t[i];
	}
	if ( fit == LAY_FIT_PROP )
	{
		lay_scale( t, n, cur, size - ( n - 1 ) );
	}
	else
	{
		lay_shift( t, m, n, size - ( n - 1 ) - cur, fit == LAY_FIT_START );
	}
	lay_fit_mins( t, m, n );
	for ( i = 0; i < n; i++ )
	{
		if ( t[i] != lay_size( c->kids[i], axis ) )
		{
			lay_resize_cell( c->kids[i], axis, t[i], fit );
		}
	}
	free( t );
	free( m );
}

/**
  * @brief  Find the nearest ancestor-or-self with a neighbour on one side.
  * @param  c Starting cell.
  * @param  type Only cells whose parent has this type count.
  * @param  next Non-zero to look for a next sibling, zero for a previous one.
  * @retval The cell, or NULL if there is none up to the root.
  */
static lay_cell *lay_find_side( lay_cell *c, lay_type type, int next )
{
	int idx;

	for ( ; c->parent != NULL; c = c->parent )
	{
		if ( c->parent->type != type )
		{
			continue;
		}
		idx = lay_index( c );
		if ( next ? idx < c->parent->nkids - 1 : idx > 0 )
		{
			return c;
		}
	}
	return NULL;
}

/**
  * @brief  Append a subtree's leaves to an array in tree order.
  * @param  c Subtree root.
  * @param  out Array of leaves.
  * @param  max Capacity of out.
  * @param  n Number already stored.
  * @retval New number stored (never above max).
  */
static int lay_collect( lay_cell *c, lay_cell **out, int max, int n )
{
	int i;

	if ( c->type == LAY_PANE )
	{
		if ( n < max )
		{
			out[n++] = c;
		}
		return n;
	}
	for ( i = 0; i < c->nkids; i++ )
	{
		n = lay_collect( c->kids[i], out, max, n );
	}
	return n;
}

/**
  * @brief  Build a row (or column) of evenly sized leaves.
  * @param  type LAY_LEFTRIGHT for a row, LAY_TOPBOTTOM for a column.
  * @param  panes Panes for the leaves, in order.
  * @param  n Number of panes; one gives a plain leaf.
  * @param  sx Width; for a row at least 2 * n - 1.
  * @param  sy Height; for a column at least 2 * n - 1.
  * @retval New subtree, offsets not yet fixed.
  */
static lay_cell *lay_row( lay_type type, void *const *panes, int n, int sx,
                          int sy )
{
	lay_cell *c, *kid;
	int *t;
	int i, axis;

	if ( n == 1 )
	{
		c = lay_alloc( LAY_PANE, sx, sy );
		c->pane = panes[0];
		return c;
	}
	c = lay_alloc( type, sx, sy );
	axis = lay_axis( type );
	t = util_malloc( (size_t)n * sizeof *t );
	lay_divide( t, n, lay_size( c, axis ) - ( n - 1 ) );
	for ( i = 0; i < n; i++ )
	{
		kid = lay_alloc( LAY_PANE, sx, sy );
		kid->pane = panes[i];
		lay_set_size( kid, axis, t[i] );
		lay_insert_kid( c, i, kid );
	}
	free( t );
	return c;
}

/**
  * @brief  Build main-horizontal or main-vertical for two or more panes.
  * @param  type LAY_TOPBOTTOM for main-horizontal (main pane on top),
  *         LAY_LEFTRIGHT for main-vertical (main pane on the left).
  * @param  panes Panes; panes[0] is the main pane.
  * @param  n Number of panes, >= 2.
  * @param  sx Window width.
  * @param  sy Window height.
  * @param  msize Main pane height (main-horizontal) or width (main-vertical).
  * @retval New tree, offsets not yet fixed.
  */
static lay_cell *lay_main( lay_type type, void *const *panes, int n, int sx,
                           int sy, int msize )
{
	lay_cell *root, *kid;
	int axis, along;

	// Along the root: main pane, border, other panes, at least a cell each.
	// Across: the other panes side by side with borders between them.
	axis = lay_axis( type );
	if ( axis == LAY_X )
	{
		sx = UTIL_MAX( sx, 3 );
		sy = UTIL_MAX( sy, 2 * ( n - 1 ) - 1 );
	}
	else
	{
		sy = UTIL_MAX( sy, 3 );
		sx = UTIL_MAX( sx, 2 * ( n - 1 ) - 1 );
	}
	root = lay_alloc( type, sx, sy );
	along = lay_size( root, axis );
	msize = UTIL_MAX( UTIL_MIN( msize, along - 2 ), 1 );

	kid = lay_alloc( LAY_PANE, sx, sy );
	kid->pane = panes[0];
	lay_set_size( kid, axis, msize );
	lay_insert_kid( root, 0, kid );

	if ( axis == LAY_X )
	{
		kid = lay_row( LAY_TOPBOTTOM, panes + 1, n - 1, along - msize - 1, sy );
	}
	else
	{
		kid = lay_row( LAY_LEFTRIGHT, panes + 1, n - 1, sx, along - msize - 1 );
	}
	lay_insert_kid( root, 1, kid );
	return root;
}

/**
  * @brief  Build the tiled layout for two or more panes.
  *
  * The grid rule is tmux's: grow rows and columns alternately until the
  * grid holds every pane.  The last row may hold fewer panes, which then
  * share the full width between them.
  *
  * @param  panes Panes in order, filling rows left to right.
  * @param  n Number of panes, >= 2.
  * @param  sx Window width.
  * @param  sy Window height.
  * @retval New tree, offsets not yet fixed.
  */
static lay_cell *lay_tiled( void *const *panes, int n, int sx, int sy )
{
	lay_cell *root;
	int *t;
	int rows = 1, cols = 1;
	int r, cnt;

	while ( rows * cols < n )
	{
		rows++;
		if ( rows * cols < n )
		{
			cols++;
		}
	}
	sx = UTIL_MAX( sx, 2 * cols - 1 );
	sy = UTIL_MAX( sy, 2 * rows - 1 );
	root = lay_alloc( LAY_TOPBOTTOM, sx, sy );
	t = util_malloc( (size_t)rows * sizeof *t );
	lay_divide( t, rows, sy - ( rows - 1 ) );
	for ( r = 0; r < rows; r++ )
	{
		cnt = r < rows - 1 ? cols : n - r * cols;
		lay_insert_kid( root, r,
		                lay_row( LAY_LEFTRIGHT, panes + r * cols, cnt, sx,
		                         t[r] ) );
	}
	free( t );
	return root;
}

/**
  * @brief  tmux's layout-string checksum.
  * @param  s Text after the "csum," prefix.
  * @retval 16-bit checksum.
  */
static uint16_t lay_checksum( const char *s )
{
	uint16_t csum = 0;

	for ( ; *s != '\0'; s++ )
	{
		csum = (uint16_t)( ( csum >> 1 ) + ( ( csum & 1 ) << 15 ) );
		csum = (uint16_t)( csum + (unsigned char)*s );
	}
	return csum;
}

/**
  * @brief  Append a string to a bounded writer.
  * @param  w Writer; marked full instead of overflowing.
  * @param  s String to append.
  * @retval None.
  */
static void lay_put( lay_writer *w, const char *s )
{
	size_t len = strlen( s );

	if ( w->full || w->len + len + 1 > w->size )
	{
		w->full = 1;
		return;
	}
	memcpy( w->out + w->len, s, len + 1 );
	w->len += len;
}

/**
  * @brief  Write one cell and its subtree in layout-string form.
  * @param  w Writer.
  * @param  c Cell.
  * @param  id Pane id callback, or NULL to leave the ids out.
  * @retval None.
  */
static void lay_dump_cell( lay_writer *w, const lay_cell *c,
                           lay_pane_id_fn id )
{
	char tmp[64];
	int i;

	snprintf( tmp, sizeof tmp, "%dx%d,%d,%d", c->sx, c->sy, c->xoff,
	          c->yoff );
	lay_put( w, tmp );
	if ( c->type == LAY_PANE )
	{
		if ( id != NULL )
		{
			snprintf( tmp, sizeof tmp, ",%d", id( c->pane ) );
			lay_put( w, tmp );
		}
		return;
	}
	lay_put( w, c->type == LAY_LEFTRIGHT ? "{" : "[" );
	for ( i = 0; i < c->nkids; i++ )
	{
		if ( i > 0 )
		{
			lay_put( w, "," );
		}
		lay_dump_cell( w, c->kids[i], id );
	}
	lay_put( w, c->type == LAY_LEFTRIGHT ? "}" : "]" );
}

/**
  * @brief  Value of a hex digit.
  * @param  ch Character.
  * @retval 0..15, or -1 if ch is not a hex digit.
  */
static int lay_hex( int ch )
{
	if ( ch >= '0' && ch <= '9' )
	{
		return ch - '0';
	}
	if ( ch >= 'a' && ch <= 'f' )
	{
		return ch - 'a' + 10;
	}
	if ( ch >= 'A' && ch <= 'F' )
	{
		return ch - 'A' + 10;
	}
	return -1;
}

/**
  * @brief  Consume one expected character.
  * @param  sp Parse position, advanced on a match.
  * @param  ch Character wanted.
  * @retval 1 if it was there, 0 if not.
  */
static int lay_expect( const char **sp, int ch )
{
	if ( **sp != ch )
	{
		return 0;
	}
	( *sp )++;
	return 1;
}

/**
  * @brief  Parse an unsigned decimal number.
  * @param  sp Parse position, advanced past the digits.
  * @param  v Receives the value.
  * @retval 0 on success, -1 if there is no digit or the value is too large.
  */
static int lay_parse_num( const char **sp, int *v )
{
	int n = 0;

	if ( !isdigit( (unsigned char)**sp ) )
	{
		return -1;
	}
	while ( isdigit( (unsigned char)**sp ) )
	{
		n = n * 10 + ( **sp - '0' );
		if ( n > LAY_MAX_NUM )
		{
			return -1;
		}
		( *sp )++;
	}
	*v = n;
	return 0;
}

/**
  * @brief  Parse one cell and its subtree.
  *
  * A ',' after "WxH,X,Y" is ambiguous: it starts either the pane id or the
  * next sibling.  As in tmux, it is an id unless the digits after it are
  * followed by 'x'.  The id is optional so tmux 1.x strings parse too.
  *
  * @param  sp Parse position, advanced past the cell.
  * @param  depth Current nesting depth.
  * @retval New subtree (offsets as written, sizes unchecked), or NULL on a
  *         syntax error.
  */
static lay_cell *lay_parse_cell( const char **sp, int depth )
{
	lay_cell *c, *kid;
	const char *save;
	int sx, sy, xoff, yoff;
	int close;

	if ( depth > LAY_MAX_DEPTH )
	{
		return NULL;
	}
	if ( lay_parse_num( sp, &sx ) != 0 || !lay_expect( sp, 'x' )
	     || lay_parse_num( sp, &sy ) != 0 || !lay_expect( sp, ',' )
	     || lay_parse_num( sp, &xoff ) != 0 || !lay_expect( sp, ',' )
	     || lay_parse_num( sp, &yoff ) != 0 )
	{
		return NULL;
	}
	c = lay_alloc( LAY_PANE, sx, sy );
	c->xoff = xoff;
	c->yoff = yoff;

	if ( **sp == ',' )
	{
		save = *sp;
		( *sp )++;
		while ( isdigit( (unsigned char)**sp ) )
		{
			( *sp )++;
		}
		if ( *sp == save + 1 || **sp == 'x' )
		{
			*sp = save;  // not an id: the parent's separator
		}
		return c;
	}

	if ( **sp == '{' )
	{
		c->type = LAY_LEFTRIGHT;
		close = '}';
	}
	else if ( **sp == '[' )
	{
		c->type = LAY_TOPBOTTOM;
		close = ']';
	}
	else
	{
		return c;
	}
	( *sp )++;
	for ( ;; )
	{
		kid = lay_parse_cell( sp, depth + 1 );
		if ( kid == NULL )
		{
			lay_free( c );
			return NULL;
		}
		lay_insert_kid( c, c->nkids, kid );
		if ( lay_expect( sp, close ) )
		{
			return c;
		}
		if ( !lay_expect( sp, ',' ) )
		{
			lay_free( c );
			return NULL;
		}
	}
}

/**
  * @brief  Check that a parsed subtree's sizes add up.
  * @param  c Subtree root.
  * @retval 1 if every size is positive and every inner cell's children fill
  *         it exactly, 0 otherwise.
  */
static int lay_consistent( const lay_cell *c )
{
	int64_t sum = 0;
	int i, axis, other;

	if ( c->sx < 1 || c->sy < 1 )
	{
		return 0;
	}
	if ( c->type == LAY_PANE )
	{
		return 1;
	}
	axis = lay_axis( c->type );
	other = axis == LAY_X ? LAY_Y : LAY_X;
	for ( i = 0; i < c->nkids; i++ )
	{
		if ( !lay_consistent( c->kids[i] )
		     || lay_size( c->kids[i], other ) != lay_size( c, other ) )
		{
			return 0;
		}
		sum += lay_size( c->kids[i], axis );
	}
	return sum + c->nkids - 1 == lay_size( c, axis );
}

/**
  * @brief  Replace inner cells that have a single child by that child.
  *
  * tmux never writes such a cell, but the syntax allows it and the tree
  * invariants do not.
  *
  * @param  c Subtree root (sizes already checked).
  * @retval The subtree's new root.
  */
static lay_cell *lay_collapse( lay_cell *c )
{
	lay_cell *only;
	int i;

	if ( c->type == LAY_PANE )
	{
		return c;
	}
	for ( i = 0; i < c->nkids; i++ )
	{
		c->kids[i] = lay_collapse( c->kids[i] );
		c->kids[i]->parent = c;
	}
	if ( c->nkids != 1 )
	{
		return c;
	}
	only = c->kids[0];
	only->parent = c->parent;
	c->nkids = 0;
	lay_free( c );
	return only;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

lay_cell *lay_new_root( void *pane, int sx, int sy )
{
	lay_cell *c = lay_alloc( LAY_PANE, UTIL_MAX( sx, 1 ), UTIL_MAX( sy, 1 ) );

	c->pane = pane;
	return c;
}

void lay_free( lay_cell *c )
{
	int i;

	if ( c == NULL )
	{
		return;
	}
	for ( i = 0; i < c->nkids; i++ )
	{
		lay_free( c->kids[i] );
	}
	free( c->kids );
	free( c );
}

int lay_split( lay_cell **root, lay_cell *leaf, lay_type type, int size,
               int before, void *new_pane, lay_cell **out )
{
	lay_cell *parent, *nc;
	int axis, cur, ns, idx;

	if ( out != NULL )
	{
		*out = NULL;
	}
	if ( root == NULL || leaf == NULL || leaf->type != LAY_PANE
	     || ( type != LAY_LEFTRIGHT && type != LAY_TOPBOTTOM ) )
	{
		return -1;
	}
	axis = lay_axis( type );
	cur = lay_size( leaf, axis );
	if ( cur < 3 )
	{
		return -1;
	}
	ns = size < 0 ? ( cur - 1 ) / 2 : size;
	ns = UTIL_MAX( UTIL_MIN( ns, cur - 2 ), 1 );

	// A parent of another type is replaced, in the leaf's place, by a new
	// inner cell of the requested type holding the leaf.
	parent = leaf->parent;
	if ( parent == NULL || parent->type != type )
	{
		parent = lay_alloc( type, leaf->sx, leaf->sy );
		parent->xoff = leaf->xoff;
		parent->yoff = leaf->yoff;
		lay_replace( root, leaf, parent );
		lay_insert_kid( parent, 0, leaf );
	}

	nc = lay_alloc( LAY_PANE, leaf->sx, leaf->sy );
	nc->pane = new_pane;
	lay_set_size( nc, axis, ns );
	lay_set_size( leaf, axis, cur - 1 - ns );
	idx = lay_index( leaf );
	lay_insert_kid( parent, before ? idx : idx + 1, nc );
	lay_fix_offsets( parent );

	if ( out != NULL )
	{
		*out = nc;
	}
	return 0;
}

void lay_remove( lay_cell **root, lay_cell *leaf )
{
	lay_cell *parent, *sib, *only;
	int idx, axis, fit;

	if ( root == NULL || leaf == NULL )
	{
		return;
	}
	parent = leaf->parent;
	if ( parent == NULL )
	{
		lay_free( leaf );
		*root = NULL;
		return;
	}

	idx = lay_index( leaf );
	axis = lay_axis( parent->type );
	if ( idx > 0 )
	{
		sib = parent->kids[idx - 1];
		fit = LAY_FIT_END;
	}
	else
	{
		sib = parent->kids[1];
		fit = LAY_FIT_START;
	}
	lay_resize_cell( sib, axis,
	                 lay_size( sib, axis ) + lay_size( leaf, axis ) + 1, fit );
	lay_remove_kid( parent, idx );
	lay_free( leaf );

	if ( parent->nkids > 1 )
	{
		lay_fix_offsets( parent );
		return;
	}
	// The survivor already has the parent's size; it takes its place too.
	only = parent->kids[0];
	only->xoff = parent->xoff;
	only->yoff = parent->yoff;
	lay_replace( root, parent, only );
	parent->nkids = 0;
	lay_free( parent );
	lay_fix_offsets( only );
}

void lay_resize_root( lay_cell *root, int sx, int sy )
{
	if ( root == NULL )
	{
		return;
	}
	lay_resize_cell( root, LAY_X, UTIL_MAX( sx, lay_min( root, LAY_X ) ),
	                 LAY_FIT_PROP );
	lay_resize_cell( root, LAY_Y, UTIL_MAX( sy, lay_min( root, LAY_Y ) ),
	                 LAY_FIT_PROP );
	root->xoff = 0;
	root->yoff = 0;
	lay_fix_offsets( root );
}

void lay_fix_offsets( lay_cell *c )
{
	int i, x, y;

	if ( c == NULL || c->type == LAY_PANE )
	{
		return;
	}
	x = c->xoff;
	y = c->yoff;
	for ( i = 0; i < c->nkids; i++ )
	{
		c->kids[i]->xoff = x;
		c->kids[i]->yoff = y;
		if ( c->type == LAY_LEFTRIGHT )
		{
			x += c->kids[i]->sx + 1;
		}
		else
		{
			y += c->kids[i]->sy + 1;
		}
		lay_fix_offsets( c->kids[i] );
	}
}

int lay_resize_pane( lay_cell *leaf, int dir, int amount )
{
	lay_cell *c;
	lay_type type;
	int moved;

	if ( leaf == NULL || amount <= 0 )
	{
		return 0;
	}
	if ( dir == LAY_DIR_LEFT || dir == LAY_DIR_RIGHT )
	{
		type = LAY_LEFTRIGHT;
	}
	else if ( dir == LAY_DIR_UP || dir == LAY_DIR_DOWN )
	{
		type = LAY_TOPBOTTOM;
	}
	else
	{
		return 0;
	}

	if ( dir == LAY_DIR_RIGHT || dir == LAY_DIR_DOWN )
	{
		// Our trailing border if there is one, else our leading border
		// (which is the previous cell's trailing one).
		c = lay_find_side( leaf, type, 1 );
		if ( c != NULL )
		{
			moved = lay_move_edge( c, amount );
		}
		else
		{
			c = lay_find_side( leaf, type, 0 );
			if ( c == NULL )
			{
				return 0;
			}
			moved = lay_move_edge( c->parent->kids[lay_index( c ) - 1],
			                       amount );
		}
	}
	else
	{
		// Our leading border if there is one, else our trailing border.
		c = lay_find_side( leaf, type, 0 );
		if ( c != NULL )
		{
			moved = lay_move_edge( c->parent->kids[lay_index( c ) - 1],
			                       -amount );
		}
		else
		{
			c = lay_find_side( leaf, type, 1 );
			if ( c == NULL )
			{
				return 0;
			}
			moved = lay_move_edge( c, -amount );
		}
	}
	return moved < 0 ? -moved : moved;
}

int lay_move_edge( lay_cell *cell, int delta )
{
	lay_cell *parent, *k;
	int idx, axis, j, take, want, moved = 0;

	if ( cell == NULL || cell->parent == NULL || delta == 0 )
	{
		return 0;
	}
	parent = cell->parent;
	idx = lay_index( cell );
	if ( idx >= parent->nkids - 1 )
	{
		return 0;
	}
	axis = lay_axis( parent->type );
	want = delta > 0 ? delta : -delta;

	if ( delta > 0 )
	{
		// Shrink the following cells, nearest first, at their leading edge.
		for ( j = idx + 1; j < parent->nkids && moved < want; j++ )
		{
			k = parent->kids[j];
			take = UTIL_MIN( lay_size( k, axis ) - lay_min( k, axis ),
			                 want - moved );
			if ( take > 0 )
			{
				lay_resize_cell( k, axis, lay_size( k, axis ) - take,
				                 LAY_FIT_START );
				moved += take;
			}
		}
		if ( moved > 0 )
		{
			lay_resize_cell( cell, axis, lay_size( cell, axis ) + moved,
			                 LAY_FIT_END );
		}
	}
	else
	{
		// Shrink this cell and then the ones before it, at their trailing
		// edge, and give the space to the next cell.
		for ( j = idx; j >= 0 && moved < want; j-- )
		{
			k = parent->kids[j];
			take = UTIL_MIN( lay_size( k, axis ) - lay_min( k, axis ),
			                 want - moved );
			if ( take > 0 )
			{
				lay_resize_cell( k, axis, lay_size( k, axis ) - take,
				                 LAY_FIT_END );
				moved += take;
			}
		}
		if ( moved > 0 )
		{
			k = parent->kids[idx + 1];
			lay_resize_cell( k, axis, lay_size( k, axis ) + moved,
			                 LAY_FIT_START );
		}
	}
	lay_fix_offsets( parent );
	return delta > 0 ? moved : -moved;
}

lay_cell *lay_edge_at( lay_cell *root, int x, int y )
{
	lay_cell *k, *e;
	int i;

	if ( root == NULL || root->type == LAY_PANE
	     || x < root->xoff || x >= root->xoff + root->sx
	     || y < root->yoff || y >= root->yoff + root->sy )
	{
		return NULL;
	}
	// Deepest first, so the innermost border wins.
	for ( i = 0; i < root->nkids; i++ )
	{
		e = lay_edge_at( root->kids[i], x, y );
		if ( e != NULL )
		{
			return e;
		}
	}
	for ( i = 0; i < root->nkids - 1; i++ )
	{
		k = root->kids[i];
		if ( root->type == LAY_LEFTRIGHT )
		{
			if ( x == k->xoff + k->sx && y >= k->yoff && y < k->yoff + k->sy )
			{
				return k;
			}
		}
		else if ( y == k->yoff + k->sy && x >= k->xoff
		          && x < k->xoff + k->sx )
		{
			return k;
		}
	}
	return NULL;
}

lay_cell *lay_find_pane( lay_cell *root, const void *pane )
{
	lay_cell *c;
	int i;

	if ( root == NULL )
	{
		return NULL;
	}
	if ( root->type == LAY_PANE )
	{
		return root->pane == pane ? root : NULL;
	}
	for ( i = 0; i < root->nkids; i++ )
	{
		c = lay_find_pane( root->kids[i], pane );
		if ( c != NULL )
		{
			return c;
		}
	}
	return NULL;
}

lay_cell *lay_leaf_at( lay_cell *root, int x, int y )
{
	lay_cell *c;
	int i;

	if ( root == NULL || x < root->xoff || x >= root->xoff + root->sx
	     || y < root->yoff || y >= root->yoff + root->sy )
	{
		return NULL;
	}
	if ( root->type == LAY_PANE )
	{
		return root;
	}
	for ( i = 0; i < root->nkids; i++ )
	{
		c = lay_leaf_at( root->kids[i], x, y );
		if ( c != NULL )
		{
			return c;
		}
	}
	return NULL;
}

int lay_count( const lay_cell *root )
{
	int i, n = 0;

	if ( root == NULL )
	{
		return 0;
	}
	if ( root->type == LAY_PANE )
	{
		return 1;
	}
	for ( i = 0; i < root->nkids; i++ )
	{
		n += lay_count( root->kids[i] );
	}
	return n;
}

int lay_leaves( lay_cell *root, lay_cell **out, int max )
{
	if ( root == NULL || out == NULL || max <= 0 )
	{
		return 0;
	}
	return lay_collect( root, out, max, 0 );
}

lay_cell *lay_preset( int preset, void **panes, int npanes, int sx, int sy,
                      int main_w, int main_h )
{
	lay_cell *root;

	if ( panes == NULL || npanes < 1 || preset < 0 || preset >= LAY_NPRESETS )
	{
		return NULL;
	}
	sx = UTIL_MAX( sx, 1 );
	sy = UTIL_MAX( sy, 1 );
	if ( npanes == 1 )
	{
		return lay_new_root( panes[0], sx, sy );
	}

	if ( preset == LAY_EVEN_HORIZONTAL )
	{
		root = lay_row( LAY_LEFTRIGHT, panes, npanes,
		                UTIL_MAX( sx, 2 * npanes - 1 ), sy );
	}
	else if ( preset == LAY_EVEN_VERTICAL )
	{
		root = lay_row( LAY_TOPBOTTOM, panes, npanes, sx,
		                UTIL_MAX( sy, 2 * npanes - 1 ) );
	}
	else if ( preset == LAY_MAIN_HORIZONTAL )
	{
		root = lay_main( LAY_TOPBOTTOM, panes, npanes, sx, sy, main_h );
	}
	else if ( preset == LAY_MAIN_VERTICAL )
	{
		root = lay_main( LAY_LEFTRIGHT, panes, npanes, sx, sy, main_w );
	}
	else
	{
		root = lay_tiled( panes, npanes, sx, sy );
	}
	lay_fix_offsets( root );
	return root;
}

void lay_spread( lay_cell *leaf )
{
	lay_cell *parent;
	int *t, *m;
	int i, n, axis;

	if ( leaf == NULL || leaf->parent == NULL )
	{
		return;
	}
	parent = leaf->parent;
	n = parent->nkids;
	axis = lay_axis( parent->type );
	t = util_malloc( (size_t)n * sizeof *t );
	m = util_malloc( (size_t)n * sizeof *m );
	lay_divide( t, n, lay_size( parent, axis ) - ( n - 1 ) );
	for ( i = 0; i < n; i++ )
	{
		m[i] = lay_min( parent->kids[i], axis );
	}
	lay_fit_mins( t, m, n );
	for ( i = 0; i < n; i++ )
	{
		if ( t[i] != lay_size( parent->kids[i], axis ) )
		{
			lay_resize_cell( parent->kids[i], axis, t[i], LAY_FIT_PROP );
		}
	}
	free( t );
	free( m );
	lay_fix_offsets( parent );
}

int lay_dump( const lay_cell *root, lay_pane_id_fn id, char *out, size_t size )
{
	lay_writer w;
	char head[8];

	if ( out == NULL || size == 0 )
	{
		return -1;
	}
	out[0] = '\0';
	if ( root == NULL || size < 6 )
	{
		return -1;
	}
	// The body goes after room for "csum," and the checksum is filled in
	// once the body is known.
	w.out = out + 5;
	w.size = size - 5;
	w.len = 0;
	w.full = 0;
	w.out[0] = '\0';
	lay_dump_cell( &w, root, id );
	if ( w.full )
	{
		out[0] = '\0';
		return -1;
	}
	snprintf( head, sizeof head, "%04x,", (unsigned)lay_checksum( w.out ) );
	memcpy( out, head, 5 );
	return 0;
}

int lay_parse( const char *s, void **panes, int npanes, lay_cell **out )
{
	lay_cell *root, **leaves;
	const char *p;
	int i, n, d;
	unsigned csum = 0;

	if ( out != NULL )
	{
		*out = NULL;
	}
	if ( s == NULL || out == NULL )
	{
		return -1;
	}
	for ( i = 0; i < 4; i++ )
	{
		d = lay_hex( (unsigned char)s[i] );
		if ( d < 0 )
		{
			return -1;
		}
		csum = csum * 16 + (unsigned)d;
	}
	if ( s[4] != ',' )
	{
		return -1;
	}
	if ( csum != lay_checksum( s + 5 ) )
	{
		return -2;
	}

	p = s + 5;
	root = lay_parse_cell( &p, 0 );
	if ( root == NULL )
	{
		return -1;
	}
	if ( *p != '\0' )
	{
		lay_free( root );
		return -1;
	}
	n = lay_count( root );
	if ( n != npanes || panes == NULL )
	{
		lay_free( root );
		return -3;
	}
	if ( !lay_consistent( root ) )
	{
		lay_free( root );
		return -4;
	}

	// Offsets in the string are ignored, as tmux does: they follow from the
	// sizes.
	root = lay_collapse( root );
	leaves = util_malloc( (size_t)n * sizeof *leaves );
	n = lay_leaves( root, leaves, n );
	for ( i = 0; i < n; i++ )
	{
		leaves[i]->pane = panes[i];
	}
	free( leaves );
	root->xoff = 0;
	root->yoff = 0;
	lay_fix_offsets( root );
	*out = root;
	return 0;
}
