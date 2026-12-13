//  Description:
//
//		test_layout.c -- unit tests for layout.c.
//
//		Panes are plain ints: pane i is &test_ids[i], so the tree order and
//		the ids in a layout string can be checked by value.  Every tree an
//		operation produces is walked by test_valid(), which re-derives the
//		invariants stated in layout.h without using layout.c, so a bug in
//		the module cannot hide itself by also breaking the checker.
//
//		Most geometry is checked against an 80x24 window.  The three-column
//		tree from test_three() is the workhorse:
//
//		  0: 40 wide at x 0 | 1: 19 wide at x 41 | 2: 19 wide at x 61
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <string.h>

#include "layout.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define TEST_NPANES  16
#define TEST_BUF     2048

#define TEST_CHECK( cond )  test_check( ( cond ) != 0, #cond, __FILE__, __LINE__ )
#define TEST_VALID( root )  TEST_CHECK( test_valid( root ) )
#define TEST_GEOM( c, sx, sy, x, y ) \
	test_geom( ( c ), ( sx ), ( sy ), ( x ), ( y ), __FILE__, __LINE__ )
#define TEST_DUMP( root, body )  test_dump( ( root ), ( body ), __FILE__, __LINE__ )
#define TEST_ROUND( root )  test_round( ( root ), __FILE__, __LINE__ )

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static int   test_checks;
static int   test_failures;
static int   test_ids[TEST_NPANES];
static void *test_panes[TEST_NPANES];

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void test_check( int ok, const char *what, const char *file, int line );
static int test_valid_cell( const lay_cell *c );
static int test_valid( const lay_cell *root );
static void test_geom( const lay_cell *c, int sx, int sy, int x, int y,
                       const char *file, int line );
static unsigned test_csum( const char *s );
static void test_sign( const char *body, char *out, size_t size );
static int test_pane_id( const void *pane );
static void test_dump( const lay_cell *root, const char *body,
                       const char *file, int line );
static void test_round( lay_cell *root, const char *file, int line );
static lay_cell *test_leaf( lay_cell *root, int i );
static int test_order( lay_cell *root, const int *ids, int n );
static lay_cell *test_three( void );
static lay_cell *test_lrtb( void );
static lay_cell *test_tblr( void );
static lay_cell *test_parsed( const char *body, int first, int n );
static void test_new_root( void );
static void test_split( void );
static void test_split_nested( void );
static void test_remove( void );
static void test_resize_root( void );
static void test_resize_pane( void );
static void test_move_edge( void );
static void test_hit( void );
static void test_presets( void );
static void test_preset_sizes( void );
static void test_spread( void );
static void test_round_trips( void );
static void test_parse_errors( void );
static void test_misc( void );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Record one check, reporting it if it failed.
  * @param  ok Non-zero if the check passed.
  * @param  what Text of the check.
  * @param  file Source file.
  * @param  line Source line.
  * @retval None.
  */
static void test_check( int ok, const char *what, const char *file, int line )
{
	test_checks++;
	if ( !ok )
	{
		test_failures++;
		printf( "%s:%d: check failed: %s\n", file, line, what );
	}
}

/**
  * @brief  Verify the invariants of one cell and its subtree.
  * @param  c Cell.
  * @retval 1 if they hold, 0 (after printing the first violation) if not.
  */
static int test_valid_cell( const lay_cell *c )
{
	const lay_cell *k;
	int i, pos, end;

	if ( c->sx < 1 || c->sy < 1 )
	{
		printf( "  cell %dx%d,%d,%d is below 1x1\n", c->sx, c->sy, c->xoff,
		        c->yoff );
		return 0;
	}
	if ( c->type == LAY_PANE )
	{
		if ( c->nkids != 0 || c->pane == NULL )
		{
			printf( "  leaf %dx%d,%d,%d has kids or no pane\n", c->sx, c->sy,
			        c->xoff, c->yoff );
			return 0;
		}
		return 1;
	}
	if ( ( c->type != LAY_LEFTRIGHT && c->type != LAY_TOPBOTTOM )
	     || c->nkids < 2 || c->pane != NULL )
	{
		printf( "  inner cell %dx%d,%d,%d: bad type, kid count or pane\n",
		        c->sx, c->sy, c->xoff, c->yoff );
		return 0;
	}
	pos = c->type == LAY_LEFTRIGHT ? c->xoff : c->yoff;
	end = c->type == LAY_LEFTRIGHT ? c->xoff + c->sx : c->yoff + c->sy;
	for ( i = 0; i < c->nkids; i++ )
	{
		k = c->kids[i];
		if ( k->parent != c )
		{
			printf( "  kid %d of %dx%d,%d,%d has a wrong parent\n", i, c->sx,
			        c->sy, c->xoff, c->yoff );
			return 0;
		}
		if ( c->type == LAY_LEFTRIGHT
		     ? ( k->sy != c->sy || k->yoff != c->yoff || k->xoff != pos )
		     : ( k->sx != c->sx || k->xoff != c->xoff || k->yoff != pos ) )
		{
			printf( "  kid %d (%dx%d,%d,%d) of %dx%d,%d,%d is misplaced\n", i,
			        k->sx, k->sy, k->xoff, k->yoff, c->sx, c->sy, c->xoff,
			        c->yoff );
			return 0;
		}
		pos += ( c->type == LAY_LEFTRIGHT ? k->sx : k->sy ) + 1;
		if ( !test_valid_cell( k ) )
		{
			return 0;
		}
	}
	if ( pos - 1 != end )
	{
		printf( "  kids of %dx%d,%d,%d do not fill it\n", c->sx, c->sy,
		        c->xoff, c->yoff );
		return 0;
	}
	return 1;
}

/**
  * @brief  Verify a whole tree.
  * @param  root Tree root.
  * @retval 1 if it is a valid tree, 0 otherwise.
  */
static int test_valid( const lay_cell *root )
{
	if ( root == NULL || root->parent != NULL )
	{
		printf( "  root is NULL or has a parent\n" );
		return 0;
	}
	return test_valid_cell( root );
}

/**
  * @brief  Check a cell's size and position.
  * @param  c Cell, may be NULL (which fails).
  * @param  sx Expected width.
  * @param  sy Expected height.
  * @param  x Expected column.
  * @param  y Expected row.
  * @param  file Source file.
  * @param  line Source line.
  * @retval None.
  */
static void test_geom( const lay_cell *c, int sx, int sy, int x, int y,
                       const char *file, int line )
{
	char what[128];

	if ( c == NULL )
	{
		test_check( 0, "cell exists", file, line );
		return;
	}
	snprintf( what, sizeof what, "geometry %dx%d,%d,%d, want %dx%d,%d,%d",
	          c->sx, c->sy, c->xoff, c->yoff, sx, sy, x, y );
	test_check( c->sx == sx && c->sy == sy && c->xoff == x && c->yoff == y,
	            what, file, line );
}

/**
  * @brief  Independent implementation of tmux's layout checksum.
  * @param  s Layout body (the part after "csum,").
  * @retval 16-bit checksum.
  */
static unsigned test_csum( const char *s )
{
	unsigned csum = 0;

	for ( ; *s != '\0'; s++ )
	{
		csum = ( ( csum >> 1 ) | ( ( csum & 1 ) << 15 ) ) & 0xFFFF;
		csum = ( csum + (unsigned char)*s ) & 0xFFFF;
	}
	return csum;
}

/**
  * @brief  Prefix a layout body with its correct checksum.
  * @param  body Layout body.
  * @param  out Receives "csum,body".
  * @param  size Size of out.
  * @retval None.
  */
static void test_sign( const char *body, char *out, size_t size )
{
	snprintf( out, size, "%04x,%s", test_csum( body ), body );
}

/**
  * @brief  Pane id callback for lay_dump(): the int the pane points at.
  * @param  pane Pane.
  * @retval Its id.
  */
static int test_pane_id( const void *pane )
{
	return *(const int *)pane;
}

/**
  * @brief  Check that a tree dumps to the given body with a right checksum.
  * @param  root Tree root.
  * @param  body Expected text after "csum,".
  * @param  file Source file.
  * @param  line Source line.
  * @retval None.
  */
static void test_dump( const lay_cell *root, const char *body,
                       const char *file, int line )
{
	char want[TEST_BUF], got[TEST_BUF];
	int rc;

	test_sign( body, want, sizeof want );
	rc = lay_dump( root, test_pane_id, got, sizeof got );
	test_check( rc == 0 && strcmp( got, want ) == 0, "dump matches", file,
	            line );
	if ( rc != 0 || strcmp( got, want ) != 0 )
	{
		printf( "  got  %s (rc %d)\n  want %s\n", got, rc, want );
	}
}

/**
  * @brief  Dump a tree, parse it back and check the copy dumps identically.
  * @param  root Tree root.
  * @param  file Source file.
  * @param  line Source line.
  * @retval None.
  */
static void test_round( lay_cell *root, const char *file, int line )
{
	char s1[TEST_BUF], s2[TEST_BUF];
	lay_cell *leaves[TEST_NPANES];
	void *panes[TEST_NPANES];
	lay_cell *copy = NULL;
	int i, n, rc;

	n = lay_leaves( root, leaves, TEST_NPANES );
	for ( i = 0; i < n; i++ )
	{
		panes[i] = leaves[i]->pane;
	}
	test_check( lay_dump( root, test_pane_id, s1, sizeof s1 ) == 0,
	            "round trip: dump", file, line );
	rc = lay_parse( s1, panes, n, &copy );
	test_check( rc == 0 && copy != NULL, "round trip: parse", file, line );
	if ( rc != 0 || copy == NULL )
	{
		printf( "  parse of %s returned %d\n", s1, rc );
		return;
	}
	test_check( test_valid( copy ), "round trip: copy valid", file, line );
	test_check( lay_dump( copy, test_pane_id, s2, sizeof s2 ) == 0
	            && strcmp( s1, s2 ) == 0, "round trip: same dump", file, line );
	lay_free( copy );
}

/**
  * @brief  Leaf holding pane i.
  * @param  root Tree root.
  * @param  i Pane number.
  * @retval The leaf, or NULL.
  */
static lay_cell *test_leaf( lay_cell *root, int i )
{
	return lay_find_pane( root, test_panes[i] );
}

/**
  * @brief  Check the tree order of the leaves.
  * @param  root Tree root.
  * @param  ids Expected pane numbers in tree order.
  * @param  n Expected number of leaves.
  * @retval 1 if the order matches, 0 otherwise.
  */
static int test_order( lay_cell *root, const int *ids, int n )
{
	lay_cell *leaves[TEST_NPANES];
	int i;

	if ( lay_leaves( root, leaves, TEST_NPANES ) != n )
	{
		return 0;
	}
	for ( i = 0; i < n; i++ )
	{
		if ( leaves[i]->pane != test_panes[ids[i]] )
		{
			return 0;
		}
	}
	return 1;
}

/**
  * @brief  Build three side-by-side panes 0, 1, 2 in 80x24 by splitting.
  * @retval Root: widths 40, 19, 19 at x 0, 41, 61.
  */
static lay_cell *test_three( void )
{
	lay_cell *root = lay_new_root( test_panes[0], 80, 24 );

	lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1], NULL );
	lay_split( &root, test_leaf( root, 1 ), LAY_LEFTRIGHT, -1, 0,
	           test_panes[2], NULL );
	return root;
}

/**
  * @brief  Build LR{ 0, TB[ 1, 2 ] } in 80x24 by splitting.
  * @retval Root: 0 is 40x24 at 0,0; 1 is 39x12 at 41,0; 2 is 39x11 at 41,13.
  */
static lay_cell *test_lrtb( void )
{
	lay_cell *root = lay_new_root( test_panes[0], 80, 24 );

	lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1], NULL );
	lay_split( &root, test_leaf( root, 1 ), LAY_TOPBOTTOM, -1, 0,
	           test_panes[2], NULL );
	return root;
}

/**
  * @brief  Build TB[ LR{ 0, 1 }, 2 ] in 80x24 by splitting.
  * @retval Root: 0 is 40x12 at 0,0; 1 is 39x12 at 41,0; 2 is 80x11 at 0,13.
  */
static lay_cell *test_tblr( void )
{
	lay_cell *root = lay_new_root( test_panes[0], 80, 24 );

	lay_split( &root, root, LAY_TOPBOTTOM, -1, 0, test_panes[2], NULL );
	lay_split( &root, test_leaf( root, 0 ), LAY_LEFTRIGHT, -1, 0,
	           test_panes[1], NULL );
	return root;
}

/**
  * @brief  Parse a layout body (checksum added) with consecutive panes.
  * @param  body Layout body.
  * @param  first Number of the first pane.
  * @param  n Number of panes.
  * @retval New tree, or NULL if the parse failed (which is also a failed
  *         check).
  */
static lay_cell *test_parsed( const char *body, int first, int n )
{
	char s[TEST_BUF];
	lay_cell *root = NULL;
	int rc;

	test_sign( body, s, sizeof s );
	rc = lay_parse( s, test_panes + first, n, &root );
	TEST_CHECK( rc == 0 && root != NULL );
	if ( rc != 0 )
	{
		printf( "  parse of %s returned %d\n", s, rc );
	}
	return root;
}

/**
  * @brief  A new root is one leaf covering the window.
  * @retval None.
  */
static void test_new_root( void )
{
	lay_cell *root = lay_new_root( test_panes[0], 80, 24 );

	TEST_VALID( root );
	TEST_GEOM( root, 80, 24, 0, 0 );
	TEST_CHECK( root->type == LAY_PANE && root->pane == test_panes[0] );
	TEST_CHECK( lay_count( root ) == 1 );
	TEST_DUMP( root, "80x24,0,0,0" );
	lay_free( root );
}

/**
  * @brief  Splitting a single leaf: both directions, before, sizes, limits.
  * @retval None.
  */
static void test_split( void )
{
	static const int order_10[] = { 1, 0 };
	lay_cell *root, *nc;

	// Right of the leaf; the new pane gets the smaller half.
	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1],
	                       &nc ) == 0 );
	TEST_VALID( root );
	TEST_CHECK( root->type == LAY_LEFTRIGHT && root->nkids == 2 );
	TEST_CHECK( nc != NULL && nc == test_leaf( root, 1 ) );
	TEST_GEOM( test_leaf( root, 0 ), 40, 24, 0, 0 );
	TEST_GEOM( nc, 39, 24, 41, 0 );
	TEST_DUMP( root, "80x24,0,0{40x24,0,0,0,39x24,41,0,1}" );
	lay_free( root );

	root = lay_new_root( test_panes[0], 81, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 40, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 40, 24, 41, 0 );
	lay_free( root );

	// Left of the leaf.
	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, -1, 1, test_panes[1],
	                       &nc ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( nc, 39, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 40, 24, 40, 0 );
	TEST_CHECK( test_order( root, order_10, 2 ) );
	lay_free( root );

	// Below and above.
	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_TOPBOTTOM, -1, 0, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_CHECK( root->type == LAY_TOPBOTTOM );
	TEST_GEOM( test_leaf( root, 0 ), 80, 12, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 80, 11, 0, 13 );
	TEST_DUMP( root, "80x24,0,0[80x12,0,0,0,80x11,0,13,1]" );
	lay_free( root );

	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_TOPBOTTOM, -1, 1, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 80, 11, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 80, 12, 0, 12 );
	lay_free( root );

	// Explicit sizes, clamped so both panes keep a cell.
	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, 10, 0, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 69, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 10, 24, 70, 0 );
	lay_free( root );

	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, 10, 1, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 10, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 69, 24, 11, 0 );
	lay_free( root );

	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, 100, 0, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 1, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 78, 24, 2, 0 );
	lay_free( root );

	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_split( &root, root, LAY_TOPBOTTOM, 0, 0, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 80, 22, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 80, 1, 0, 23 );
	lay_free( root );

	// Too small: a split needs three cells (pane, border, pane).
	root = lay_new_root( test_panes[0], 2, 24 );
	nc = root;
	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1],
	                       &nc ) == -1 );
	TEST_CHECK( nc == NULL && root->type == LAY_PANE );
	TEST_VALID( root );
	TEST_GEOM( root, 2, 24, 0, 0 );
	lay_free( root );

	root = lay_new_root( test_panes[0], 80, 2 );
	TEST_CHECK( lay_split( &root, root, LAY_TOPBOTTOM, -1, 0, test_panes[1],
	                       NULL ) == -1 );
	TEST_CHECK( root->type == LAY_PANE );
	lay_free( root );

	root = lay_new_root( test_panes[0], 3, 3 );
	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 1, 3, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 1, 3, 2, 0 );
	TEST_CHECK( lay_split( &root, test_leaf( root, 0 ), LAY_LEFTRIGHT, -1, 0,
	                       test_panes[2], NULL ) == -1 );
	TEST_CHECK( lay_count( root ) == 2 );

	// Only leaves can be split.
	TEST_CHECK( lay_split( &root, root, LAY_TOPBOTTOM, -1, 0, test_panes[2],
	                       NULL ) == -1 );
	TEST_VALID( root );
	lay_free( root );
}

/**
  * @brief  Splits inside an existing tree: same-type siblings and new cells.
  * @retval None.
  */
static void test_split_nested( void )
{
	static const int order[] = { 0, 3, 1, 4, 2 };
	lay_cell *root = lay_new_root( test_panes[0], 80, 24 );
	lay_cell *tb;

	TEST_CHECK( lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1],
	                       NULL ) == 0 );
	TEST_VALID( root );
	TEST_CHECK( lay_split( &root, test_leaf( root, 1 ), LAY_TOPBOTTOM, -1, 0,
	                       test_panes[2], NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 39, 12, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 39, 11, 41, 13 );
	tb = test_leaf( root, 1 )->parent;
	TEST_CHECK( tb != NULL && tb->type == LAY_TOPBOTTOM && tb->parent == root );

	// Same type as the parent: a third sibling, not a new cell.
	TEST_CHECK( lay_split( &root, test_leaf( root, 0 ), LAY_LEFTRIGHT, -1, 0,
	                       test_panes[3], NULL ) == 0 );
	TEST_VALID( root );
	TEST_CHECK( root->nkids == 3 && root->kids[1] == test_leaf( root, 3 ) );
	TEST_GEOM( test_leaf( root, 0 ), 20, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 3 ), 19, 24, 21, 0 );
	TEST_GEOM( tb, 39, 24, 41, 0 );

	// Different type: a new LEFTRIGHT cell in the TOPBOTTOM one.
	TEST_CHECK( lay_split( &root, test_leaf( root, 2 ), LAY_LEFTRIGHT, -1, 1,
	                       test_panes[4], NULL ) == 0 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 4 ), 19, 11, 41, 13 );
	TEST_GEOM( test_leaf( root, 2 ), 19, 11, 61, 13 );
	TEST_CHECK( tb->nkids == 2 && tb->kids[1]->type == LAY_LEFTRIGHT );
	TEST_CHECK( test_order( root, order, 5 ) );
	TEST_DUMP( root, "80x24,0,0{20x24,0,0,0,19x24,21,0,3,39x24,41,0"
	                 "[39x12,41,0,1,39x11,41,13"
	                 "{19x11,41,13,4,19x11,61,13,2}]}" );
	lay_free( root );
}

/**
  * @brief  Removing leaves: where the space goes and how cells collapse.
  * @retval None.
  */
static void test_remove( void )
{
	lay_cell *root;

	// Middle: the previous sibling grows.
	root = test_three();
	lay_remove( &root, test_leaf( root, 1 ) );
	TEST_VALID( root );
	TEST_CHECK( lay_count( root ) == 2 && test_leaf( root, 1 ) == NULL );
	TEST_GEOM( test_leaf( root, 0 ), 60, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 19, 24, 61, 0 );
	lay_free( root );

	// First: the next sibling grows to the left.
	root = test_three();
	lay_remove( &root, test_leaf( root, 0 ) );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 60, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 19, 24, 61, 0 );
	lay_free( root );

	// Last.
	root = test_three();
	lay_remove( &root, test_leaf( root, 2 ) );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 40, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 39, 24, 41, 0 );
	lay_free( root );

	// The root cell collapses to its last leaf.
	root = lay_new_root( test_panes[0], 80, 24 );
	lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1], NULL );
	lay_remove( &root, test_leaf( root, 1 ) );
	TEST_VALID( root );
	TEST_CHECK( root->type == LAY_PANE && root->pane == test_panes[0] );
	TEST_GEOM( root, 80, 24, 0, 0 );
	lay_free( root );

	// An inner cell collapses into its parent.
	root = test_lrtb();
	lay_remove( &root, test_leaf( root, 2 ) );
	TEST_VALID( root );
	TEST_CHECK( root->nkids == 2 && root->kids[1] == test_leaf( root, 1 ) );
	TEST_GEOM( test_leaf( root, 1 ), 39, 24, 41, 0 );
	lay_free( root );

	root = test_lrtb();
	lay_remove( &root, test_leaf( root, 1 ) );
	TEST_VALID( root );
	TEST_CHECK( root->nkids == 2 && root->kids[1] == test_leaf( root, 2 ) );
	TEST_GEOM( test_leaf( root, 2 ), 39, 24, 41, 0 );
	lay_free( root );

	// A subtree becomes the root, growing to the full height.
	root = test_tblr();
	lay_remove( &root, test_leaf( root, 2 ) );
	TEST_VALID( root );
	TEST_CHECK( root->type == LAY_LEFTRIGHT && root->nkids == 2 );
	TEST_GEOM( root, 80, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 40, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 39, 24, 41, 0 );
	lay_free( root );

	// A same-direction subtree that grows at its leading edge gives the
	// space to its first child; at its trailing edge, to its last.
	root = test_parsed( "80x24,0,0{20x24,0,0,0,59x24,21,0"
	                    "{29x24,21,0,1,29x24,51,0,2}}", 0, 3 );
	if ( root != NULL )
	{
		lay_remove( &root, test_leaf( root, 0 ) );
		TEST_VALID( root );
		TEST_CHECK( root->type == LAY_LEFTRIGHT && root->nkids == 2 );
		TEST_GEOM( test_leaf( root, 1 ), 50, 24, 0, 0 );
		TEST_GEOM( test_leaf( root, 2 ), 29, 24, 51, 0 );
		lay_free( root );
	}
	root = test_parsed( "80x24,0,0{59x24,0,0{29x24,0,0,1,29x24,30,0,2},"
	                    "20x24,60,0,3}", 1, 3 );
	if ( root != NULL )
	{
		lay_remove( &root, test_leaf( root, 3 ) );
		TEST_VALID( root );
		TEST_GEOM( test_leaf( root, 1 ), 29, 24, 0, 0 );
		TEST_GEOM( test_leaf( root, 2 ), 50, 24, 30, 0 );
		lay_free( root );
	}

	// Removing the last leaf empties the tree.
	root = lay_new_root( test_panes[0], 80, 24 );
	lay_remove( &root, root );
	TEST_CHECK( root == NULL );

	// Remove everything one by one from a bigger tree.
	root = lay_preset( LAY_TILED, test_panes, 7, 80, 24, 0, 0 );
	while ( root != NULL && root->type != LAY_PANE )
	{
		lay_remove( &root, test_leaf( root, 7 - lay_count( root ) ) );
		TEST_VALID( root );
		TEST_GEOM( root, 80, 24, 0, 0 );
	}
	TEST_CHECK( root != NULL && root->pane == test_panes[6] );
	lay_remove( &root, root );
	TEST_CHECK( root == NULL );
}

/**
  * @brief  Window resizes: proportional, exact sums, minimum when too small.
  * @retval None.
  */
static void test_resize_root( void )
{
	lay_cell *root;

	root = lay_new_root( test_panes[0], 80, 24 );
	lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1], NULL );

	lay_resize_root( root, 160, 50 );
	TEST_VALID( root );
	TEST_GEOM( root, 160, 50, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 81, 50, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 78, 50, 82, 0 );

	lay_resize_root( root, 40, 10 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 20, 10, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 19, 10, 21, 0 );

	// Unchanged size: nothing moves.
	lay_resize_root( root, 40, 10 );
	TEST_GEOM( test_leaf( root, 0 ), 20, 10, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 19, 10, 21, 0 );

	// Too small: the tree keeps its minimum and overflows.
	lay_resize_root( root, 1, 0 );
	TEST_VALID( root );
	TEST_GEOM( root, 3, 1, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 1, 1, 2, 0 );

	lay_resize_root( root, 80, 24 );
	TEST_VALID( root );
	TEST_GEOM( root, 80, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 39, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 40, 24, 40, 0 );
	lay_free( root );

	// Exact doubling keeps exact proportions.
	root = test_three();
	lay_resize_root( root, 158, 48 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 80, 48, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 38, 48, 81, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 38, 48, 120, 0 );
	lay_free( root );

	// Nested minimum: three columns of minimum one, three rows on the right.
	root = test_lrtb();
	lay_resize_root( root, 1, 1 );
	TEST_VALID( root );
	TEST_GEOM( root, 3, 3, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 1, 3, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 1, 1, 2, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 1, 1, 2, 2 );
	lay_resize_root( root, 120, 40 );
	TEST_VALID( root );
	TEST_GEOM( root, 120, 40, 0, 0 );
	lay_free( root );

	// A shrink that would round a small pane to zero keeps it at one.
	root = test_three();
	lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_RIGHT, 100 );
	TEST_GEOM( test_leaf( root, 1 ), 1, 24, 77, 0 );
	lay_resize_root( root, 20, 5 );
	TEST_VALID( root );
	TEST_GEOM( root, 20, 5, 0, 0 );
	TEST_CHECK( test_leaf( root, 1 )->sx == 1 && test_leaf( root, 2 )->sx == 1 );
	lay_free( root );

	// A sequence of random-ish sizes always leaves a valid tree.
	root = lay_preset( LAY_TILED, test_panes, 7, 80, 24, 0, 0 );
	lay_resize_root( root, 13, 7 );
	TEST_VALID( root );
	lay_resize_root( root, 211, 3 );
	TEST_VALID( root );
	lay_resize_root( root, 5, 60 );
	TEST_VALID( root );
	lay_resize_root( root, 80, 24 );
	TEST_VALID( root );
	TEST_GEOM( root, 80, 24, 0, 0 );
	lay_free( root );
}

/**
  * @brief  resize-pane in all four directions, edge panes and limits.
  * @retval None.
  */
static void test_resize_pane( void )
{
	lay_cell *root;

	// Right neighbour: the right border moves right.
	root = test_three();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 1 ), LAY_DIR_RIGHT, 5 ) == 5 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 24, 24, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 14, 24, 66, 0 );
	lay_free( root );

	// Rightmost: the left border moves right instead.
	root = test_three();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 2 ), LAY_DIR_RIGHT, 5 ) == 5 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 24, 24, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 14, 24, 66, 0 );
	lay_free( root );

	// Leftmost: the right border moves left.
	root = test_three();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_LEFT, 5 ) == 5 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 35, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 24, 24, 36, 0 );
	lay_free( root );

	// Left neighbour: the left border moves left.
	root = test_three();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 1 ), LAY_DIR_LEFT, 5 ) == 5 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 35, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 24, 24, 36, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 19, 24, 61, 0 );
	lay_free( root );

	root = test_three();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 2 ), LAY_DIR_LEFT, 5 ) == 5 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 14, 24, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 24, 24, 56, 0 );
	lay_free( root );

	// Limits: nothing shrinks below one column.
	root = test_three();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 2 ), LAY_DIR_RIGHT, 100 )
	            == 18 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 37, 24, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 1, 24, 79, 0 );
	TEST_CHECK( lay_resize_pane( test_leaf( root, 2 ), LAY_DIR_RIGHT, 1 ) == 0 );
	lay_free( root );

	root = test_three();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_RIGHT, 100 )
	            == 36 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 76, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 1, 24, 77, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 1, 24, 79, 0 );
	lay_free( root );

	root = test_three();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_LEFT, 100 )
	            == 39 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 1, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 58, 24, 2, 0 );
	TEST_CHECK( lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_LEFT, 1 ) == 0 );
	TEST_CHECK( lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_UP, 3 ) == 0 );
	TEST_CHECK( lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_DOWN, 3 ) == 0 );
	TEST_CHECK( lay_resize_pane( test_leaf( root, 1 ), LAY_DIR_RIGHT, 0 ) == 0 );
	TEST_CHECK( lay_resize_pane( test_leaf( root, 1 ), 99, 3 ) == 0 );
	lay_free( root );

	// Up and down move the border of the nearest TOPBOTTOM ancestor.
	root = test_tblr();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_DOWN, 3 ) == 3 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 40, 15, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 39, 15, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 80, 8, 0, 16 );
	lay_free( root );

	root = test_tblr();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 2 ), LAY_DIR_DOWN, 3 ) == 3 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 39, 15, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 80, 8, 0, 16 );
	lay_free( root );

	root = test_tblr();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 2 ), LAY_DIR_UP, 3 ) == 3 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 40, 9, 0, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 80, 14, 0, 10 );
	lay_free( root );

	root = test_tblr();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 1 ), LAY_DIR_UP, 3 ) == 3 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 39, 9, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 80, 14, 0, 10 );
	TEST_CHECK( lay_resize_pane( test_leaf( root, 1 ), LAY_DIR_UP, 50 ) == 8 );
	TEST_GEOM( test_leaf( root, 2 ), 80, 22, 0, 2 );
	lay_free( root );

	// The rightmost pane of an inner row: its left border moves.
	root = test_tblr();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 1 ), LAY_DIR_RIGHT, 3 ) == 3 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 43, 12, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 36, 12, 44, 0 );
	lay_free( root );

	// A moved border resizes the whole column on its far side.
	root = test_lrtb();
	TEST_CHECK( lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_RIGHT, 10 )
	            == 10 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 29, 12, 51, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 29, 11, 51, 13 );
	lay_free( root );

	// A single pane has no border to move.
	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_resize_pane( root, LAY_DIR_RIGHT, 5 ) == 0 );
	TEST_CHECK( lay_resize_pane( root, LAY_DIR_UP, 5 ) == 0 );
	TEST_GEOM( root, 80, 24, 0, 0 );
	lay_free( root );
}

/**
  * @brief  Border drags: nearest cells first, signed result, limits.
  * @retval None.
  */
static void test_move_edge( void )
{
	lay_cell *root;

	root = test_three();
	TEST_CHECK( lay_move_edge( test_leaf( root, 0 ), 30 ) == 30 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 70, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 1, 24, 71, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 7, 24, 73, 0 );
	lay_free( root );

	root = test_three();
	TEST_CHECK( lay_move_edge( test_leaf( root, 1 ), -30 ) == -30 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 28, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 1, 24, 29, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 49, 24, 31, 0 );
	TEST_CHECK( lay_move_edge( test_leaf( root, 2 ), 5 ) == 0 );
	TEST_CHECK( lay_move_edge( root, 5 ) == 0 );
	TEST_CHECK( lay_move_edge( test_leaf( root, 0 ), 0 ) == 0 );
	TEST_CHECK( lay_move_edge( test_leaf( root, 0 ), -1000 ) == -27 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 1, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 28, 24, 2, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 49, 24, 31, 0 );
	lay_free( root );

	// Inside a same-direction subtree the cell next to the edge goes first.
	root = test_parsed( "80x24,0,0{20x24,0,0,0,59x24,21,0"
	                    "{29x24,21,0,1,29x24,51,0,2}}", 0, 3 );
	if ( root != NULL )
	{
		TEST_CHECK( lay_move_edge( test_leaf( root, 0 ), 5 ) == 5 );
		TEST_VALID( root );
		TEST_GEOM( test_leaf( root, 0 ), 25, 24, 0, 0 );
		TEST_GEOM( test_leaf( root, 1 ), 24, 24, 26, 0 );
		TEST_GEOM( test_leaf( root, 2 ), 29, 24, 51, 0 );

		TEST_CHECK( lay_move_edge( test_leaf( root, 0 ), 30 ) == 30 );
		TEST_VALID( root );
		TEST_GEOM( test_leaf( root, 0 ), 55, 24, 0, 0 );
		TEST_GEOM( test_leaf( root, 1 ), 1, 24, 56, 0 );
		TEST_GEOM( test_leaf( root, 2 ), 22, 24, 58, 0 );

		TEST_CHECK( lay_move_edge( test_leaf( root, 0 ), -60 ) == -54 );
		TEST_VALID( root );
		TEST_GEOM( test_leaf( root, 0 ), 1, 24, 0, 0 );
		TEST_GEOM( test_leaf( root, 1 ), 55, 24, 2, 0 );
		TEST_GEOM( test_leaf( root, 2 ), 22, 24, 58, 0 );
		lay_free( root );
	}

	// A TOPBOTTOM edge moves every pane in the row above it.
	root = test_tblr();
	TEST_CHECK( lay_move_edge( root->kids[0], 3 ) == 3 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 40, 15, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 39, 15, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 80, 8, 0, 16 );
	lay_free( root );
}

/**
  * @brief  lay_edge_at() and lay_leaf_at().
  * @retval None.
  */
static void test_hit( void )
{
	lay_cell *root;

	root = test_three();
	TEST_CHECK( lay_edge_at( root, 40, 5 ) == test_leaf( root, 0 ) );
	TEST_CHECK( lay_edge_at( root, 60, 0 ) == test_leaf( root, 1 ) );
	TEST_CHECK( lay_edge_at( root, 60, 23 ) == test_leaf( root, 1 ) );
	TEST_CHECK( lay_edge_at( root, 10, 5 ) == NULL );
	TEST_CHECK( lay_edge_at( root, 79, 5 ) == NULL );
	TEST_CHECK( lay_edge_at( root, 80, 5 ) == NULL );
	TEST_CHECK( lay_edge_at( root, 40, 24 ) == NULL );
	TEST_CHECK( lay_edge_at( root, -1, 0 ) == NULL );

	TEST_CHECK( lay_leaf_at( root, 0, 0 ) == test_leaf( root, 0 ) );
	TEST_CHECK( lay_leaf_at( root, 39, 23 ) == test_leaf( root, 0 ) );
	TEST_CHECK( lay_leaf_at( root, 40, 5 ) == NULL );
	TEST_CHECK( lay_leaf_at( root, 41, 0 ) == test_leaf( root, 1 ) );
	TEST_CHECK( lay_leaf_at( root, 79, 23 ) == test_leaf( root, 2 ) );
	TEST_CHECK( lay_leaf_at( root, 80, 0 ) == NULL );
	TEST_CHECK( lay_leaf_at( root, -1, 0 ) == NULL );
	TEST_CHECK( lay_leaf_at( root, 0, 24 ) == NULL );
	lay_free( root );

	root = test_lrtb();
	TEST_CHECK( lay_edge_at( root, 41, 12 ) == test_leaf( root, 1 ) );
	TEST_CHECK( lay_edge_at( root, 79, 12 ) == test_leaf( root, 1 ) );
	TEST_CHECK( lay_edge_at( root, 40, 12 ) == test_leaf( root, 0 ) );
	TEST_CHECK( lay_edge_at( root, 20, 12 ) == NULL );
	TEST_CHECK( lay_leaf_at( root, 50, 12 ) == NULL );
	TEST_CHECK( lay_leaf_at( root, 50, 13 ) == test_leaf( root, 2 ) );
	TEST_CHECK( lay_leaf_at( root, 50, 11 ) == test_leaf( root, 1 ) );

	// Dragging the edge that was hit.
	TEST_CHECK( lay_move_edge( lay_edge_at( root, 50, 12 ), 2 ) == 2 );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 1 ), 39, 14, 41, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 39, 9, 41, 15 );
	TEST_CHECK( lay_edge_at( root, 50, 14 ) == test_leaf( root, 1 ) );
	lay_free( root );

	root = lay_new_root( test_panes[0], 80, 24 );
	TEST_CHECK( lay_edge_at( root, 5, 5 ) == NULL );
	TEST_CHECK( lay_leaf_at( root, 5, 5 ) == root );
	lay_free( root );
}

/**
  * @brief  Every preset with 1..7 panes gives a valid tree in pane order.
  * @retval None.
  */
static void test_presets( void )
{
	static const int seq[] = { 0, 1, 2, 3, 4, 5, 6 };
	char what[64];
	lay_cell *root;
	int p, n, ok;

	for ( p = 0; p < LAY_NPRESETS; p++ )
	{
		for ( n = 1; n <= 7; n++ )
		{
			root = lay_preset( p, test_panes, n, 80, 24, 30, 10 );
			ok = root != NULL && test_valid( root ) && lay_count( root ) == n
			     && test_order( root, seq, n ) && root->sx == 80
			     && root->sy == 24 && root->xoff == 0 && root->yoff == 0
			     && ( n > 1 || root->type == LAY_PANE );
			snprintf( what, sizeof what, "preset %d with %d panes", p, n );
			test_check( ok, what, __FILE__, __LINE__ );
			if ( root != NULL && n > 1 )
			{
				TEST_ROUND( root );
			}
			lay_free( root );

			// A window far too small still gives a valid, overflowing tree.
			root = lay_preset( p, test_panes, n, 1, 1, 30, 10 );
			ok = root != NULL && test_valid( root ) && lay_count( root ) == n;
			snprintf( what, sizeof what, "preset %d with %d panes in 1x1", p,
			          n );
			test_check( ok, what, __FILE__, __LINE__ );
			lay_free( root );
		}
	}
	TEST_CHECK( lay_preset( LAY_NPRESETS, test_panes, 2, 80, 24, 0, 0 )
	            == NULL );
	TEST_CHECK( lay_preset( LAY_TILED, test_panes, 0, 80, 24, 0, 0 ) == NULL );
}

/**
  * @brief  Exact geometry of the presets.
  * @retval None.
  */
static void test_preset_sizes( void )
{
	lay_cell *root;

	root = lay_preset( LAY_EVEN_HORIZONTAL, test_panes, 3, 80, 24, 0, 0 );
	TEST_CHECK( root->type == LAY_LEFTRIGHT && root->nkids == 3 );
	TEST_GEOM( test_leaf( root, 0 ), 26, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 26, 24, 27, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 26, 24, 54, 0 );
	lay_free( root );

	root = lay_preset( LAY_EVEN_HORIZONTAL, test_panes, 3, 81, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 26, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 26, 24, 27, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 27, 24, 54, 0 );
	lay_free( root );

	root = lay_preset( LAY_EVEN_HORIZONTAL, test_panes, 7, 5, 1, 0, 0 );
	TEST_VALID( root );
	TEST_GEOM( root, 13, 1, 0, 0 );
	lay_free( root );

	root = lay_preset( LAY_EVEN_VERTICAL, test_panes, 4, 80, 24, 0, 0 );
	TEST_CHECK( root->type == LAY_TOPBOTTOM && root->nkids == 4 );
	TEST_GEOM( test_leaf( root, 0 ), 80, 5, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 80, 5, 0, 6 );
	TEST_GEOM( test_leaf( root, 2 ), 80, 5, 0, 12 );
	TEST_GEOM( test_leaf( root, 3 ), 80, 6, 0, 18 );
	lay_free( root );

	root = lay_preset( LAY_MAIN_HORIZONTAL, test_panes, 4, 80, 24, 30, 10 );
	TEST_CHECK( root->type == LAY_TOPBOTTOM && root->nkids == 2 );
	TEST_GEOM( test_leaf( root, 0 ), 80, 10, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 26, 13, 0, 11 );
	TEST_GEOM( test_leaf( root, 2 ), 26, 13, 27, 11 );
	TEST_GEOM( test_leaf( root, 3 ), 26, 13, 54, 11 );
	lay_free( root );

	root = lay_preset( LAY_MAIN_HORIZONTAL, test_panes, 2, 80, 24, 30, 10 );
	TEST_CHECK( root->nkids == 2 && root->kids[1]->type == LAY_PANE );
	TEST_GEOM( test_leaf( root, 1 ), 80, 13, 0, 11 );
	lay_free( root );

	root = lay_preset( LAY_MAIN_HORIZONTAL, test_panes, 3, 80, 24, 30, 100 );
	TEST_GEOM( test_leaf( root, 0 ), 80, 22, 0, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 40, 1, 40, 23 );
	lay_free( root );

	root = lay_preset( LAY_MAIN_HORIZONTAL, test_panes, 4, 1, 1, 30, 10 );
	TEST_VALID( root );
	TEST_GEOM( root, 5, 3, 0, 0 );
	lay_free( root );

	root = lay_preset( LAY_MAIN_VERTICAL, test_panes, 3, 80, 24, 30, 10 );
	TEST_CHECK( root->type == LAY_LEFTRIGHT && root->nkids == 2 );
	TEST_GEOM( test_leaf( root, 0 ), 30, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 49, 11, 31, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 49, 12, 31, 12 );
	lay_free( root );

	root = lay_preset( LAY_MAIN_VERTICAL, test_panes, 3, 80, 24, 100, 10 );
	TEST_GEOM( test_leaf( root, 0 ), 78, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 1, 11, 79, 0 );
	lay_free( root );

	root = lay_preset( LAY_MAIN_VERTICAL, test_panes, 3, 80, 24, 0, 10 );
	TEST_GEOM( test_leaf( root, 0 ), 1, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 78, 11, 2, 0 );
	lay_free( root );

	root = lay_preset( LAY_MAIN_VERTICAL, test_panes, 4, 1, 1, 30, 10 );
	TEST_VALID( root );
	TEST_GEOM( root, 3, 5, 0, 0 );
	lay_free( root );

	root = lay_preset( LAY_TILED, test_panes, 2, 80, 24, 0, 0 );
	TEST_CHECK( root->type == LAY_TOPBOTTOM && root->nkids == 2 );
	TEST_GEOM( test_leaf( root, 0 ), 80, 11, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 80, 12, 0, 12 );
	lay_free( root );

	root = lay_preset( LAY_TILED, test_panes, 3, 80, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 39, 11, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 40, 11, 40, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 80, 12, 0, 12 );
	lay_free( root );

	root = lay_preset( LAY_TILED, test_panes, 4, 80, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 0 ), 39, 11, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 40, 11, 40, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 39, 12, 0, 12 );
	TEST_GEOM( test_leaf( root, 3 ), 40, 12, 40, 12 );
	lay_free( root );

	root = lay_preset( LAY_TILED, test_panes, 5, 80, 24, 0, 0 );
	TEST_CHECK( root->nkids == 3 && root->kids[2]->type == LAY_PANE );
	TEST_GEOM( test_leaf( root, 0 ), 39, 7, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 40, 7, 40, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 39, 7, 0, 8 );
	TEST_GEOM( test_leaf( root, 3 ), 40, 7, 40, 8 );
	TEST_GEOM( test_leaf( root, 4 ), 80, 8, 0, 16 );
	lay_free( root );

	root = lay_preset( LAY_TILED, test_panes, 7, 80, 24, 0, 0 );
	TEST_CHECK( root->nkids == 3 && root->kids[0]->nkids == 3 );
	TEST_GEOM( test_leaf( root, 0 ), 26, 7, 0, 0 );
	TEST_GEOM( test_leaf( root, 4 ), 26, 7, 27, 8 );
	TEST_GEOM( test_leaf( root, 5 ), 26, 7, 54, 8 );
	TEST_GEOM( test_leaf( root, 6 ), 80, 8, 0, 16 );
	lay_free( root );

	root = lay_preset( LAY_TILED, test_panes, 7, 1, 1, 0, 0 );
	TEST_VALID( root );
	TEST_GEOM( root, 5, 5, 0, 0 );
	lay_free( root );

	root = lay_preset( LAY_EVEN_VERTICAL, test_panes, 1, 80, 24, 0, 0 );
	TEST_CHECK( root->type == LAY_PANE && root->pane == test_panes[0] );
	TEST_GEOM( root, 80, 24, 0, 0 );
	lay_free( root );
}

/**
  * @brief  lay_spread(): even sizes, leftovers last, minimums respected.
  * @retval None.
  */
static void test_spread( void )
{
	lay_cell *root;

	root = test_three();
	lay_spread( test_leaf( root, 1 ) );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 26, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 26, 24, 27, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 26, 24, 54, 0 );
	lay_free( root );

	root = lay_new_root( test_panes[0], 80, 24 );
	lay_spread( root );
	TEST_VALID( root );
	TEST_GEOM( root, 80, 24, 0, 0 );
	lay_free( root );

	// Only the leaf's own parent is evened out.
	root = test_lrtb();
	lay_resize_pane( test_leaf( root, 0 ), LAY_DIR_RIGHT, 10 );
	lay_resize_pane( test_leaf( root, 1 ), LAY_DIR_DOWN, 5 );
	lay_spread( test_leaf( root, 2 ) );
	TEST_VALID( root );
	TEST_GEOM( test_leaf( root, 0 ), 50, 24, 0, 0 );
	TEST_GEOM( test_leaf( root, 1 ), 29, 11, 51, 0 );
	TEST_GEOM( test_leaf( root, 2 ), 29, 12, 51, 12 );
	lay_free( root );

	// The column on the right needs nine columns: it keeps them and the
	// pane on the left gets the rest.
	root = test_parsed( "15x5,0,0{3x5,0,0,0,11x5,4,0[11x2,4,0"
	                    "{1x2,4,0,1,1x2,6,0,2,1x2,8,0,3,1x2,10,0,4,3x2,12,0,5},"
	                    "11x2,4,3,6]}", 0, 7 );
	if ( root != NULL )
	{
		lay_spread( test_leaf( root, 0 ) );
		TEST_VALID( root );
		TEST_GEOM( test_leaf( root, 0 ), 5, 5, 0, 0 );
		TEST_GEOM( test_leaf( root, 1 ), 1, 2, 6, 0 );
		TEST_GEOM( test_leaf( root, 5 ), 1, 2, 14, 0 );
		TEST_GEOM( test_leaf( root, 6 ), 9, 2, 6, 3 );
		lay_free( root );
	}
}

/**
  * @brief  Dump / parse round trips, tmux strings and the dump buffer size.
  * @retval None.
  */
static void test_round_trips( void )
{
	char s[TEST_BUF], body[TEST_BUF];
	lay_cell *root, *copy;
	size_t len;
	int p;

	// The tree from test_split_nested().
	root = lay_new_root( test_panes[0], 80, 24 );
	lay_split( &root, root, LAY_LEFTRIGHT, -1, 0, test_panes[1], NULL );
	lay_split( &root, test_leaf( root, 1 ), LAY_TOPBOTTOM, -1, 0,
	           test_panes[2], NULL );
	lay_split( &root, test_leaf( root, 0 ), LAY_LEFTRIGHT, -1, 0,
	           test_panes[3], NULL );
	lay_split( &root, test_leaf( root, 2 ), LAY_LEFTRIGHT, -1, 1,
	           test_panes[4], NULL );
	lay_resize_pane( test_leaf( root, 4 ), LAY_DIR_UP, 4 );
	lay_resize_root( root, 133, 41 );
	TEST_VALID( root );
	TEST_ROUND( root );
	lay_free( root );

	for ( p = 0; p < LAY_NPRESETS; p++ )
	{
		root = lay_preset( p, test_panes, 6, 211, 57, 70, 20 );
		TEST_ROUND( root );
		lay_free( root );
	}

	// From the tmux manual: a tmux 1.x string without pane ids.
	copy = NULL;
	TEST_CHECK( lay_parse( "bb62,159x48,0,0{79x48,0,0,79x48,80,0}", test_panes,
	                       2, &copy ) == 0 );
	TEST_VALID( copy );
	TEST_GEOM( test_leaf( copy, 0 ), 79, 48, 0, 0 );
	TEST_GEOM( test_leaf( copy, 1 ), 79, 48, 80, 0 );
	TEST_DUMP( copy, "159x48,0,0{79x48,0,0,0,79x48,80,0,1}" );
	lay_free( copy );

	// Pane ids in the string are ignored: leaves get the panes in order.
	copy = test_parsed( "80x24,0,0{40x24,0,0,7,39x24,41,0,3}", 5, 2 );
	TEST_CHECK( copy != NULL && test_leaf( copy, 5 ) == copy->kids[0] );
	TEST_DUMP( copy, "80x24,0,0{40x24,0,0,5,39x24,41,0,6}" );
	lay_free( copy );

	// Without an id callback the ids are left out, and it parses back.
	root = test_three();
	TEST_CHECK( lay_dump( root, NULL, s, sizeof s ) == 0 );
	test_sign( "80x24,0,0{40x24,0,0,19x24,41,0,19x24,61,0}", body,
	           sizeof body );
	TEST_CHECK( strcmp( s, body ) == 0 );
	copy = NULL;
	TEST_CHECK( lay_parse( s, test_panes, 3, &copy ) == 0 );
	TEST_VALID( copy );
	lay_free( copy );

	// The output buffer must hold the string and its terminator.
	TEST_CHECK( lay_dump( root, test_pane_id, s, sizeof s ) == 0 );
	len = strlen( s );
	TEST_CHECK( lay_dump( root, test_pane_id, body, len + 1 ) == 0
	            && strcmp( s, body ) == 0 );
	TEST_CHECK( lay_dump( root, test_pane_id, body, len ) == -1
	            && body[0] == '\0' );
	TEST_CHECK( lay_dump( root, test_pane_id, body, 3 ) == -1 );
	TEST_CHECK( lay_dump( NULL, test_pane_id, body, sizeof body ) == -1 );
	lay_free( root );

	// Offsets in the string are recomputed rather than trusted.
	copy = test_parsed( "80x24,0,0{40x24,9,9,0,39x24,1,1,1}", 0, 2 );
	TEST_VALID( copy );
	TEST_GEOM( test_leaf( copy, 1 ), 39, 24, 41, 0 );
	lay_free( copy );

	// Single-child cells (never written by tmux) collapse into the child.
	copy = test_parsed( "80x24,0,0{80x24,0,0,5}", 0, 1 );
	TEST_VALID( copy );
	TEST_CHECK( copy != NULL && copy->type == LAY_PANE );
	lay_free( copy );

	copy = test_parsed( "80x24,0,0{40x24,0,0[40x24,0,0,1],39x24,41,0,2}", 0,
	                    2 );
	TEST_VALID( copy );
	TEST_CHECK( copy != NULL && copy->type == LAY_LEFTRIGHT
	            && copy->kids[0]->type == LAY_PANE );
	lay_free( copy );
}

/**
  * @brief  lay_parse() errors: syntax, checksum, pane count, sizes.
  * @retval None.
  */
static void test_parse_errors( void )
{
	static const char *const syntax[] =
	{
		"80x24,0,0{",
		"80x24,0,0,0junk",
		"80x24,0,0{40x24,0,0,0;39x24,41,0,1}",
		"80x24,0",
		"80x24,0,0{}",
		"80x24,0,0{40x24,0,0,0,39x24,41,0,1",
		"80x24,0,0{40x24,0,0,0,39x24,41,0,1]",
		"80x24,0,0,0,",
		"x24,0,0,0",
		"999999x24,0,0,0",
		"",
	};
	static const char *const sizes[] =
	{
		"80x24,0,0{40x24,0,0,0,40x24,41,0,1}",
		"80x24,0,0{40x24,0,0,0,39x23,41,0,1}",
		"80x24,0,0[80x12,0,0,0,80x12,0,13,1]",
		"80x24,0,0{0x24,0,0,0,79x24,1,0,1}",
	};
	char s[TEST_BUF], body[TEST_BUF];
	char what[TEST_BUF + 64];
	lay_cell *root = NULL, *two;
	size_t i;
	int rc;

	TEST_CHECK( lay_parse( "", test_panes, 1, &root ) == -1 && root == NULL );
	TEST_CHECK( lay_parse( "hello", test_panes, 1, &root ) == -1 );
	TEST_CHECK( lay_parse( "zzzz,80x24,0,0,0", test_panes, 1, &root ) == -1 );
	TEST_CHECK( lay_parse( "12345,80x24,0,0,0", test_panes, 1, &root ) == -1 );
	TEST_CHECK( lay_parse( NULL, test_panes, 1, &root ) == -1 );

	for ( i = 0; i < sizeof syntax / sizeof syntax[0]; i++ )
	{
		test_sign( syntax[i], s, sizeof s );
		root = NULL;
		rc = lay_parse( s, test_panes, 2, &root );
		snprintf( what, sizeof what, "syntax error in \"%s\" (got %d)", s, rc );
		test_check( rc == -1 && root == NULL, what, __FILE__, __LINE__ );
	}
	for ( i = 0; i < sizeof sizes / sizeof sizes[0]; i++ )
	{
		test_sign( sizes[i], s, sizeof s );
		root = NULL;
		rc = lay_parse( s, test_panes, 2, &root );
		snprintf( what, sizeof what, "bad sizes in \"%s\" (got %d)", s, rc );
		test_check( rc == -4 && root == NULL, what, __FILE__, __LINE__ );
	}

	// Checksum: a wrong digit, or a body changed after signing.
	two = test_three();
	lay_dump( two, test_pane_id, s, sizeof s );
	lay_free( two );
	TEST_CHECK( lay_parse( s, test_panes, 3, &root ) == 0 );
	lay_free( root );
	strcpy( body, s );
	body[0] = body[0] == '0' ? '1' : '0';
	root = NULL;
	TEST_CHECK( lay_parse( body, test_panes, 3, &root ) == -2 && root == NULL );
	strcpy( body, s );
	body[strlen( body ) - 3] = body[strlen( body ) - 3] == '0' ? '1' : '0';
	TEST_CHECK( lay_parse( body, test_panes, 3, &root ) == -2 );

	// Pane count.
	TEST_CHECK( lay_parse( s, test_panes, 2, &root ) == -3 && root == NULL );
	TEST_CHECK( lay_parse( s, test_panes, 4, &root ) == -3 );
	TEST_CHECK( lay_parse( s, NULL, 3, &root ) == -3 );

	// A single-child cell must still match its child.
	test_sign( "80x24,0,0{40x24,0,0,0}", s, sizeof s );
	TEST_CHECK( lay_parse( s, test_panes, 1, &root ) == -4 );

	// Nesting deeper than any real layout is refused.
	body[0] = '\0';
	for ( i = 0; i < 70; i++ )
	{
		strcat( body, "1x1,0,0[" );
	}
	strcat( body, "1x1,0,0,0" );
	for ( i = 0; i < 70; i++ )
	{
		strcat( body, "]" );
	}
	test_sign( body, s, sizeof s );
	TEST_CHECK( lay_parse( s, test_panes, 1, &root ) == -1 && root == NULL );
}

/**
  * @brief  Counting, listing and finding.
  * @retval None.
  */
static void test_misc( void )
{
	lay_cell *leaves[TEST_NPANES];
	lay_cell *root;
	int other = 99;

	TEST_CHECK( lay_count( NULL ) == 0 );
	lay_free( NULL );

	root = test_lrtb();
	lay_split( &root, test_leaf( root, 0 ), LAY_TOPBOTTOM, -1, 0,
	           test_panes[3], NULL );
	TEST_VALID( root );
	TEST_CHECK( lay_count( root ) == 4 );
	TEST_CHECK( lay_leaves( root, leaves, TEST_NPANES ) == 4 );
	TEST_CHECK( leaves[0] == test_leaf( root, 0 )
	            && leaves[1] == test_leaf( root, 3 )
	            && leaves[2] == test_leaf( root, 1 )
	            && leaves[3] == test_leaf( root, 2 ) );
	TEST_CHECK( lay_leaves( root, leaves, 2 ) == 2
	            && leaves[1] == test_leaf( root, 3 ) );
	TEST_CHECK( lay_leaves( root, leaves, 0 ) == 0 );
	TEST_CHECK( lay_find_pane( root, &other ) == NULL );
	TEST_CHECK( lay_find_pane( NULL, test_panes[0] ) == NULL );
	TEST_CHECK( test_leaf( root, 3 )->type == LAY_PANE );
	lay_free( root );
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Run every test and report.
  * @retval 0 if all checks passed, 1 otherwise.
  */
int main( void )
{
	int i;

	for ( i = 0; i < TEST_NPANES; i++ )
	{
		test_ids[i] = i;
		test_panes[i] = &test_ids[i];
	}
	test_new_root();
	test_split();
	test_split_nested();
	test_remove();
	test_resize_root();
	test_resize_pane();
	test_move_edge();
	test_hit();
	test_presets();
	test_preset_sizes();
	test_spread();
	test_round_trips();
	test_parse_errors();
	test_misc();
	printf( "test_layout: %d checks, %d failures\n", test_checks,
	        test_failures );
	return test_failures == 0 ? 0 : 1;
}
