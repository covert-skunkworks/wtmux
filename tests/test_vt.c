//  Description:
//
//		test_vt.c -- unit tests for the terminal emulator (src/vt.c).
//
//		Each test feeds a byte stream to a fresh terminal and checks the
//		resulting screen, history, cursor and modes.  The harness is tiny on
//		purpose: CHECK() records a failure with its file and line and carries
//		on, so one run reports every broken expectation, and main() returns
//		non-zero if any failed.
//
//		Escape sequences are written with octal "\033" rather than "\x1b",
//		because a hex escape swallows any hex digit that follows it ("\x1bE"
//		is one character, not ESC E).  For the same reason UTF-8 literals
//		end their string and the text continues in the next one.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <string.h>

#include "util.h"
#include "vt.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define CHECK( c )         test_check( ( c ) != 0, #c, __FILE__, __LINE__ )
#define CHECK_INT( a, b )  test_check_int( (long)( a ), (long)( b ), #a, \
                                           __FILE__, __LINE__ )
#define CHECK_STR( a, b )  test_check_str( ( a ), ( b ), #a, __FILE__, __LINE__ )

// A few characters used throughout, as UTF-8.
#define TEST_ZHONG            "\xE4\xB8\xAD"        // U+4E2D, double width
#define TEST_EACUTE           "\xC3\xA9"            // U+00E9
#define TEST_GRIN             "\xF0\x9F\x98\x80"    // U+1F600, double width

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static int test_checks;
static int test_failures;

static uint32_t test_seed = 12345;  // fixed, so a fuzz failure is reproducible

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void test_check( int ok, const char *what, const char *file, int line );
static void test_check_int( long got, long want, const char *what,
                            const char *file, int line );
static void test_check_str( const char *got, const char *want, const char *what,
                            const char *file, int line );
static void test_feed( vt_term *t, const char *s );
static const char *test_text( const vt_line *l );
static const char *test_row( const vt_term *t, int y );
static const vt_cell *test_cell( const vt_term *t, int x, int y );
static const char *test_reply( const vt_term *t );
static void test_fill_rows( vt_term *t );
static int test_same( const vt_term *a, const vt_term *b );
static int test_line_ok( const vt_line *l );
static int test_invariants( const vt_term *t );
static int test_rand( int n );
static void test_fuzz_fragment( util_buf *b );
static void test_plain_text( void );
static void test_autowrap( void );
static void test_history( void );
static void test_history_ring( void );
static void test_scroll_region( void );
static void test_erase( void );
static void test_ich_dch_ech( void );
static void test_sgr( void );
static void test_alt_screen( void );
static void test_save_restore( void );
static void test_cursor_moves( void );
static void test_origin_mode( void );
static void test_tabs( void );
static void test_wide( void );
static void test_utf8( void );
static void test_split_sequences( void );
static void test_dec_graphics( void );
static void test_osc_title( void );
static void test_osc_cwd( void );
static void test_osc_clipboard( void );
static void test_replies( void );
static void test_resize( void );
static void test_rep_and_cursor_style( void );
static void test_modes( void );
static void test_resets( void );
static void test_ignored_and_malformed( void );
static void test_bulk( void );
static void test_fuzz( void );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Record one check.
  * @param  ok Non-zero if the check passed.
  * @param  what Source text of the condition.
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
		printf( "%s:%d: FAILED: %s\n", file, line, what );
	}
}

/**
  * @brief  Record a check that two integers are equal, printing both if not.
  * @param  got Actual value.
  * @param  want Expected value.
  * @param  what Source text of the actual value.
  * @param  file Source file.
  * @param  line Source line.
  * @retval None.
  */
static void test_check_int( long got, long want, const char *what,
                            const char *file, int line )
{
	test_checks++;
	if ( got != want )
	{
		test_failures++;
		printf( "%s:%d: FAILED: %s is %ld (0x%lx), expected %ld (0x%lx)\n",
		        file, line, what, got, (unsigned long)got, want,
		        (unsigned long)want );
	}
}

/**
  * @brief  Record a check that two strings are equal, printing both if not.
  * @param  got Actual string (NULL is treated as "").
  * @param  want Expected string.
  * @param  what Source text of the actual value.
  * @param  file Source file.
  * @param  line Source line.
  * @retval None.
  */
static void test_check_str( const char *got, const char *want, const char *what,
                            const char *file, int line )
{
	test_checks++;
	if ( got == NULL )
	{
		got = "";
	}
	if ( strcmp( got, want ) != 0 )
	{
		test_failures++;
		printf( "%s:%d: FAILED: %s is \"%s\", expected \"%s\"\n",
		        file, line, what, got, want );
	}
}

/**
  * @brief  Feed a NUL-terminated string to a terminal.
  * @param  t Terminal.
  * @param  s Bytes to feed.
  * @retval None.
  */
static void test_feed( vt_term *t, const char *s )
{
	vt_write( t, s, strlen( s ) );
}

/**
  * @brief  The text of a line as UTF-8, trailing blanks removed.
  * @param  l Line, may be NULL.
  * @retval Text in a static buffer (overwritten by the next call).
  */
static const char *test_text( const vt_line *l )
{
	static char buf[4096];
	char enc[4];
	size_t n = 0, end = 0;
	int x, k, i;

	if ( l == NULL )
	{
		return "(null)";
	}
	for ( x = 0; x < l->ncells; x++ )
	{
		if ( l->cells[x].attr & VT_ATTR_TAIL )
		{
			continue;
		}
		k = util_utf8_encode( l->cells[x].ch, enc );
		if ( n + (size_t)k + 1 >= sizeof buf )
		{
			break;
		}
		for ( i = 0; i < k; i++ )
		{
			buf[n++] = enc[i];
		}
		if ( l->cells[x].ch != ' ' )
		{
			end = n;
		}
	}
	buf[end] = '\0';
	return buf;
}

/**
  * @brief  The text of a visible screen row.
  * @param  t Terminal.
  * @param  y Screen row, 0 = top.
  * @retval Text in a static buffer (overwritten by the next call).
  */
static const char *test_row( const vt_term *t, int y )
{
	return test_text( vt_get_line( t, vt_history_size( t ) + y ) );
}

/**
  * @brief  A cell of the visible screen.
  * @param  t Terminal.
  * @param  x Column.
  * @param  y Screen row.
  * @retval The cell.
  */
static const vt_cell *test_cell( const vt_term *t, int x, int y )
{
	return &vt_get_line( t, vt_history_size( t ) + y )->cells[x];
}

/**
  * @brief  The pending reply bytes as a string.
  * @param  t Terminal.
  * @retval The reply, "" if there is none.
  */
static const char *test_reply( const vt_term *t )
{
	return t->reply.data != NULL ? t->reply.data : "";
}

/**
  * @brief  Fill a 10 x 4 screen with "0123456789" on every row.
  * @param  t Terminal.
  * @retval None.
  */
static void test_fill_rows( vt_term *t )
{
	test_feed( t, "\033[1;1H0123456789\033[2;1H0123456789"
	              "\033[3;1H0123456789\033[4;1H0123456789" );
}

/**
  * @brief  Compare two terminals: every line, the cursor, pen and state.
  * @param  a First terminal.
  * @param  b Second terminal.
  * @retval 1 if they are the same, 0 otherwise.
  */
static int test_same( const vt_term *a, const vt_term *b )
{
	const vt_line *la, *lb;
	const vt_cell *ca, *cb;
	int y, x, n;

	n = vt_total_lines( a );
	if ( n != vt_total_lines( b ) )
	{
		return 0;
	}
	for ( y = 0; y < n; y++ )
	{
		la = vt_get_line( a, y );
		lb = vt_get_line( b, y );
		if ( la->ncells != lb->ncells || la->wrapped != lb->wrapped )
		{
			return 0;
		}
		for ( x = 0; x < la->ncells; x++ )
		{
			ca = &la->cells[x];
			cb = &lb->cells[x];
			if ( ca->ch != cb->ch || ca->fg != cb->fg || ca->bg != cb->bg
			     || ca->attr != cb->attr )
			{
				return 0;
			}
		}
	}
	if ( a->reply.len != b->reply.len
	     || ( a->reply.len > 0
	          && memcmp( a->reply.data, b->reply.data, a->reply.len ) != 0 ) )
	{
		return 0;
	}
	return a->cx == b->cx && a->cy == b->cy
	       && a->pending_wrap == b->pending_wrap
	       && a->pen.fg == b->pen.fg && a->pen.bg == b->pen.bg
	       && a->pen.attr == b->pen.attr
	       && a->top == b->top && a->bottom == b->bottom
	       && a->alt_active == b->alt_active
	       && a->mode_cursor_visible == b->mode_cursor_visible
	       && a->mode_bracketed_paste == b->mode_bracketed_paste
	       && a->cursor_style == b->cursor_style
	       && a->hist_pushed == b->hist_pushed
	       && strcmp( a->title, b->title ) == 0
	       && strcmp( a->cwd, b->cwd ) == 0;
}

/**
  * @brief  Check that double-width characters on a line are whole.
  * @param  l Line.
  * @retval 1 if every WIDE cell is followed by a TAIL and vice versa.
  */
static int test_line_ok( const vt_line *l )
{
	const vt_cell *c = l->cells;
	int x;

	for ( x = 0; x < l->ncells; x++ )
	{
		if ( ( c[x].attr & VT_ATTR_TAIL )
		     && ( x == 0 || !( c[x - 1].attr & VT_ATTR_WIDE ) || c[x].ch != 0 ) )
		{
			return 0;
		}
		if ( ( c[x].attr & VT_ATTR_WIDE )
		     && ( x + 1 >= l->ncells || !( c[x + 1].attr & VT_ATTR_TAIL ) ) )
		{
			return 0;
		}
	}
	return 1;
}

/**
  * @brief  Check the structural invariants every operation has to keep.
  * @param  t Terminal.
  * @retval 1 if they all hold, 0 otherwise.
  */
static int test_invariants( const vt_term *t )
{
	int y, i;

	if ( t->cx < 0 || t->cx >= t->cols || t->cy < 0 || t->cy >= t->rows
	     || t->top < 0 || t->top > t->bottom || t->bottom >= t->rows )
	{
		return 0;
	}
	if ( ( t->pending_wrap && t->cx != t->cols - 1 )
	     || ( t->pen.attr & ( VT_ATTR_WIDE | VT_ATTR_TAIL ) )
	     || t->hist_len < 0 || t->hist_len > t->hist_cap
	     || t->screen != ( t->alt_active ? t->alt_screen : t->main_screen ) )
	{
		return 0;
	}
	for ( y = 0; y < t->rows; y++ )
	{
		if ( t->main_screen[y].ncells != t->cols
		     || t->alt_screen[y].ncells != t->cols
		     || !test_line_ok( &t->main_screen[y] )
		     || !test_line_ok( &t->alt_screen[y] ) )
		{
			return 0;
		}
	}
	for ( i = 0; i < t->hist_len; i++ )
	{
		if ( !test_line_ok( &t->hist[( t->hist_start + i ) % t->hist_cap] ) )
		{
			return 0;
		}
	}
	return 1;
}

/**
  * @brief  Deterministic pseudo-random number (a plain LCG).
  * @param  n Upper bound, > 0.
  * @retval 0 .. n-1.
  */
static int test_rand( int n )
{
	test_seed = test_seed * 1103515245u + 12345u;
	return (int)( ( test_seed >> 16 ) & 0x7FFF ) % n;
}

/**
  * @brief  Append one random fragment of terminal output: text, a control,
  *         an escape sequence or junk.
  * @param  b Buffer to append to.
  * @retval None.
  */
static void test_fuzz_fragment( util_buf *b )
{
	static const char *const pieces[] =
	{
		"\r", "\n", "\t", "\b", "\007", "\016", "\017", "\030", "\177",
		TEST_ZHONG, TEST_GRIN, TEST_EACUTE, "e\xCC\x81", "\xFF", "\xE4", "\x80",
		"\033(0", "\033(B", "\033)0", "\0337", "\0338", "\033D", "\033E", "\033M",
		"\033H", "\033#8", "\033c", "\033]0;title\007", "\033]52;c;aGk=\033\\",
		"\033]7;file://h/c/x\007", "\033P1$r\033\\", "\033_x\033\\", "\033[3J",
	};
	static const char finals[] = "@ABCDEFGHIJKLMPSTXZ`abcdefghlmnrsu";
	static const int modes[] =
	{
		1, 4, 6, 7, 20, 25, 47, 1000, 1047, 1048, 1049, 2004
	};
	int k, i, n;

	switch ( test_rand( 10 ) )
	{
		case 0:
		case 1:
		case 2:
			for ( n = 1 + test_rand( 60 ), i = 0; i < n; i++ )
			{
				util_buf_addc( b, (char)( 0x20 + test_rand( 0x5F ) ) );
			}
			break;
		case 3:
			util_buf_adds( b, pieces[test_rand( (int)UTIL_ARRAY_LEN( pieces ) )] );
			break;
		case 4:
		case 5:
		case 6:
			util_buf_adds( b, "\033[" );
			k = test_rand( 16 );
			if ( k == 0 )
			{
				util_buf_addc( b, '?' );
			}
			else if ( k == 1 )
			{
				util_buf_addc( b, '>' );
			}
			for ( n = test_rand( 5 ), i = 0; i < n; i++ )
			{
				if ( i > 0 )
				{
					util_buf_addc( b, (char)( test_rand( 8 ) == 0 ? ':' : ';' ) );
				}
				util_buf_addf( b, "%d", test_rand( 8 ) == 0 ? test_rand( 300 )
				                                            : test_rand( 12 ) );
			}
			if ( test_rand( 16 ) == 0 )
			{
				util_buf_addc( b, (char)( test_rand( 2 ) ? ' ' : '!' ) );
			}
			util_buf_addc( b, finals[test_rand( (int)sizeof finals - 1 )] );
			break;
		case 7:
			k = modes[test_rand( (int)UTIL_ARRAY_LEN( modes ) )];
			util_buf_addf( b, ( k == 4 || k == 20 ) ? "\033[%d%c" : "\033[?%d%c",
			               k, test_rand( 2 ) ? 'h' : 'l' );
			break;
		case 8:
			util_buf_addf( b, test_rand( 2 ) ? "\033[38;5;%dm" : "\033[%dm",
			               test_rand( 110 ) );
			break;
		default:
			util_buf_addc( b, (char)test_rand( 256 ) );
			break;
	}
}

/**
  * @brief  Plain text, CR, LF, BS, BEL and DEL.
  * @retval None.
  */
static void test_plain_text( void )
{
	vt_term *t = vt_create( 20, 5, 100 );

	test_feed( t, "hello\r\nworld" );
	CHECK_STR( test_row( t, 0 ), "hello" );
	CHECK_STR( test_row( t, 1 ), "world" );
	CHECK_INT( t->cx, 5 );
	CHECK_INT( t->cy, 1 );
	CHECK_INT( test_cell( t, 0, 0 )->fg, VT_COLOR_DEFAULT );
	CHECK_INT( test_cell( t, 0, 0 )->attr, 0 );

	test_feed( t, "\rab\bX" );
	CHECK_STR( test_row( t, 1 ), "aXrld" );
	CHECK_INT( t->cx, 2 );

	test_feed( t, "\007\007" );
	CHECK_INT( t->bells, 2 );

	test_feed( t, "\nZ\177" );  // LF keeps the column; DEL is ignored
	CHECK_STR( test_row( t, 2 ), "  Z" );
	CHECK_INT( t->cx, 3 );

	t->dirty = 0;
	test_feed( t, "q" );
	CHECK_INT( t->dirty, 1 );
	vt_destroy( t );
	vt_destroy( NULL );
}

/**
  * @brief  DECAWM: deferred wrap, the wrapped flag, and autowrap off.
  * @retval None.
  */
static void test_autowrap( void )
{
	vt_term *t = vt_create( 10, 3, 100 );

	test_feed( t, "0123456789" );
	CHECK_STR( test_row( t, 0 ), "0123456789" );
	CHECK_INT( t->cx, 9 );
	CHECK_INT( t->cy, 0 );
	CHECK_INT( t->pending_wrap, 1 );
	CHECK_INT( vt_get_line( t, 0 )->wrapped, 0 );

	test_feed( t, "A" );
	CHECK_STR( test_row( t, 1 ), "A" );
	CHECK_INT( vt_get_line( t, 0 )->wrapped, 1 );
	CHECK_INT( t->cx, 1 );
	CHECK_INT( t->cy, 1 );
	CHECK_INT( t->pending_wrap, 0 );

	test_feed( t, "\r\n" );
	CHECK_INT( vt_get_line( t, 1 )->wrapped, 0 );

	// CR cancels the pending wrap
	test_feed( t, "abcdefghij\rX" );
	CHECK_STR( test_row( t, 2 ), "Xbcdefghij" );
	CHECK_INT( t->cy, 2 );
	CHECK_INT( vt_get_line( t, 2 )->wrapped, 0 );
	vt_destroy( t );

	// so does any cursor movement
	t = vt_create( 10, 3, 0 );
	test_feed( t, "0123456789\033[DZ" );
	CHECK_STR( test_row( t, 0 ), "01234567Z9" );
	CHECK_INT( t->cx, 9 );
	CHECK_INT( t->pending_wrap, 0 );

	// without autowrap the last column is overwritten
	test_feed( t, "\033[?7l\r\nabcdefghijkl" );
	CHECK_INT( t->mode_autowrap, 0 );
	CHECK_STR( test_row( t, 1 ), "abcdefghil" );
	CHECK_INT( t->cx, 9 );
	CHECK_INT( t->cy, 1 );
	CHECK_INT( t->pending_wrap, 0 );
	test_feed( t, "m" );
	CHECK_STR( test_row( t, 1 ), "abcdefghim" );
	CHECK_STR( test_row( t, 2 ), "" );
	vt_destroy( t );
}

/**
  * @brief  Lines scrolled off the top go to history; vt_get_line ordering.
  * @retval None.
  */
static void test_history( void )
{
	vt_term *t = vt_create( 10, 3, 100 );
	vt_cell c;

	test_feed( t, "l1\r\nl2\r\nl3\r\nl4\r\nl5" );
	CHECK_INT( vt_history_size( t ), 2 );
	CHECK_INT( vt_total_lines( t ), 5 );
	CHECK_INT( t->hist_pushed, 2 );
	CHECK_STR( test_text( vt_get_line( t, 0 ) ), "l1" );
	CHECK_STR( test_text( vt_get_line( t, 1 ) ), "l2" );
	CHECK_STR( test_text( vt_get_line( t, 2 ) ), "l3" );
	CHECK_STR( test_text( vt_get_line( t, 3 ) ), "l4" );
	CHECK_STR( test_text( vt_get_line( t, 4 ) ), "l5" );
	CHECK( vt_get_line( t, 5 ) == NULL );
	CHECK( vt_get_line( t, -1 ) == NULL );

	vt_get_cell( t, 1, 0, &c );
	CHECK_INT( c.ch, '1' );
	vt_get_cell( t, 50, 0, &c );
	CHECK_INT( c.ch, ' ' );
	vt_get_cell( t, 0, 99, &c );
	CHECK_INT( c.ch, ' ' );
	CHECK_INT( c.attr, 0 );

	// a soft-wrapped line keeps its flag in the history
	test_feed( t, "\r\n0123456789AB\r\n\r\n" );
	CHECK_INT( vt_history_size( t ), 6 );
	CHECK_STR( test_text( vt_get_line( t, 5 ) ), "0123456789" );
	CHECK_INT( vt_get_line( t, 5 )->wrapped, 1 );
	CHECK_STR( test_row( t, 0 ), "AB" );

	// history lines keep the width they were written at
	vt_resize( t, 20, 3 );
	CHECK_INT( vt_get_line( t, 0 )->ncells, 10 );
	CHECK_INT( vt_get_line( t, vt_history_size( t ) )->ncells, 20 );
	vt_destroy( t );
}

/**
  * @brief  History ring overflow and changing the history limit.
  * @retval None.
  */
static void test_history_ring( void )
{
	vt_term *t = vt_create( 5, 3, 3 );
	char buf[16];
	int i;

	for ( i = 0; i < 10; i++ )
	{
		snprintf( buf, sizeof buf, i == 0 ? "L%d" : "\r\nL%d", i );
		test_feed( t, buf );
	}
	CHECK_STR( test_row( t, 0 ), "L7" );
	CHECK_STR( test_row( t, 2 ), "L9" );
	CHECK_INT( vt_history_size( t ), 3 );
	CHECK_INT( t->hist_pushed, 7 );
	CHECK_STR( test_text( vt_get_line( t, 0 ) ), "L4" );
	CHECK_STR( test_text( vt_get_line( t, 1 ) ), "L5" );
	CHECK_STR( test_text( vt_get_line( t, 2 ) ), "L6" );
	CHECK_STR( test_text( vt_get_line( t, 3 ) ), "L7" );

	vt_set_history_limit( t, 2 );
	CHECK_INT( vt_history_size( t ), 2 );
	CHECK_STR( test_text( vt_get_line( t, 0 ) ), "L5" );
	CHECK_STR( test_text( vt_get_line( t, 1 ) ), "L6" );

	vt_set_history_limit( t, 5 );
	test_feed( t, "\r\nM1" );
	CHECK_INT( vt_history_size( t ), 3 );
	CHECK_STR( test_text( vt_get_line( t, 2 ) ), "L7" );
	CHECK_INT( t->hist_pushed, 8 );

	vt_set_history_limit( t, 0 );
	CHECK_INT( vt_history_size( t ), 0 );
	test_feed( t, "\r\nM2" );
	CHECK_INT( vt_history_size( t ), 0 );
	CHECK_INT( t->hist_pushed, 8 );
	CHECK_STR( test_row( t, 0 ), "L9" );
	CHECK_STR( test_row( t, 2 ), "M2" );

	vt_set_history_limit( t, 4 );
	test_feed( t, "\r\nM3" );
	CHECK_INT( vt_history_size( t ), 1 );
	CHECK_STR( test_text( vt_get_line( t, 0 ) ), "L9" );

	vt_clear_history( t );
	CHECK_INT( vt_history_size( t ), 0 );
	CHECK_INT( t->hist_pushed, 9 );
	CHECK_STR( test_row( t, 0 ), "M1" );
	vt_destroy( t );
}

/**
  * @brief  DECSTBM with LF, RI, IL, DL, SU and SD.
  * @retval None.
  */
static void test_scroll_region( void )
{
	vt_term *t = vt_create( 10, 6, 100 );

	test_feed( t, "0\r\n1\r\n2\r\n3\r\n4\r\n5" );
	test_feed( t, "\033[2;4r" );
	CHECK_INT( t->top, 1 );
	CHECK_INT( t->bottom, 3 );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 0 );

	// LF at the bottom margin scrolls only the region, and not into history
	test_feed( t, "\033[4;1H\n" );
	CHECK_INT( t->cy, 3 );
	CHECK_STR( test_row( t, 0 ), "0" );
	CHECK_STR( test_row( t, 1 ), "2" );
	CHECK_STR( test_row( t, 2 ), "3" );
	CHECK_STR( test_row( t, 3 ), "" );
	CHECK_STR( test_row( t, 4 ), "4" );
	CHECK_STR( test_row( t, 5 ), "5" );
	CHECK_INT( vt_history_size( t ), 0 );

	// RI at the top margin scrolls the region down
	test_feed( t, "\033[2;1H\033M" );
	CHECK_INT( t->cy, 1 );
	CHECK_STR( test_row( t, 1 ), "" );
	CHECK_STR( test_row( t, 2 ), "2" );
	CHECK_STR( test_row( t, 3 ), "3" );
	CHECK_STR( test_row( t, 4 ), "4" );

	// IL and DL work from the cursor row to the bottom margin
	test_feed( t, "\033[3;5H\033[L" );
	CHECK_INT( t->cx, 0 );
	CHECK_STR( test_row( t, 1 ), "" );
	CHECK_STR( test_row( t, 2 ), "" );
	CHECK_STR( test_row( t, 3 ), "2" );
	CHECK_STR( test_row( t, 4 ), "4" );
	test_feed( t, "\033[2;1H\033[2M" );
	CHECK_STR( test_row( t, 1 ), "2" );
	CHECK_STR( test_row( t, 2 ), "" );
	CHECK_STR( test_row( t, 3 ), "" );
	CHECK_STR( test_row( t, 4 ), "4" );

	// and do nothing with the cursor outside the region
	test_feed( t, "\033[6;1H\033[L\033[1;1H\033[M" );
	CHECK_STR( test_row( t, 0 ), "0" );
	CHECK_STR( test_row( t, 1 ), "2" );
	CHECK_STR( test_row( t, 5 ), "5" );

	// SU and SD scroll the region wherever the cursor is
	test_feed( t, "\033[3;1Ha\033[4;1Hb\033[S" );
	CHECK_STR( test_row( t, 1 ), "a" );
	CHECK_STR( test_row( t, 2 ), "b" );
	CHECK_STR( test_row( t, 3 ), "" );
	CHECK_INT( vt_history_size( t ), 0 );
	test_feed( t, "\033[2T" );
	CHECK_STR( test_row( t, 1 ), "" );
	CHECK_STR( test_row( t, 2 ), "" );
	CHECK_STR( test_row( t, 3 ), "a" );
	test_feed( t, "\033[1;2;3;4;5T" );  // mouse highlight tracking, ignored
	CHECK_STR( test_row( t, 3 ), "a" );

	// a region starting at the top feeds the history
	test_feed( t, "\033[1;3r\033[3;1H\n" );
	CHECK_INT( vt_history_size( t ), 1 );
	CHECK_STR( test_text( vt_get_line( t, 0 ) ), "0" );
	CHECK_STR( test_row( t, 0 ), "" );
	CHECK_STR( test_row( t, 3 ), "a" );
	CHECK_STR( test_row( t, 4 ), "4" );
	test_feed( t, "\033[S" );
	CHECK_INT( vt_history_size( t ), 2 );

	// invalid regions are ignored; an empty one resets to the full screen
	test_feed( t, "\033[5;2r" );
	CHECK_INT( t->top, 0 );
	CHECK_INT( t->bottom, 2 );
	test_feed( t, "\033[r" );
	CHECK_INT( t->top, 0 );
	CHECK_INT( t->bottom, 5 );
	vt_destroy( t );
}

/**
  * @brief  ED and EL in all modes, BCE, and ED 3.
  * @retval None.
  */
static void test_erase( void )
{
	vt_term *t = vt_create( 10, 4, 100 );
	const vt_cell *c;

	test_fill_rows( t );
	test_feed( t, "\033[1;4H\033[K" );
	CHECK_STR( test_row( t, 0 ), "012" );
	test_feed( t, "\033[2;4H\033[1K" );
	CHECK_STR( test_row( t, 1 ), "    456789" );
	test_feed( t, "\033[3;4H\033[2K" );
	CHECK_STR( test_row( t, 2 ), "" );
	CHECK_STR( test_row( t, 3 ), "0123456789" );

	test_fill_rows( t );
	test_feed( t, "\033[2;4H\033[J" );
	CHECK_STR( test_row( t, 0 ), "0123456789" );
	CHECK_STR( test_row( t, 1 ), "012" );
	CHECK_STR( test_row( t, 2 ), "" );
	CHECK_STR( test_row( t, 3 ), "" );

	test_fill_rows( t );
	test_feed( t, "\033[3;4H\033[1J" );
	CHECK_STR( test_row( t, 0 ), "" );
	CHECK_STR( test_row( t, 1 ), "" );
	CHECK_STR( test_row( t, 2 ), "    456789" );
	CHECK_STR( test_row( t, 3 ), "0123456789" );

	test_fill_rows( t );
	test_feed( t, "\033[3;4H\033[2J" );
	CHECK_STR( test_row( t, 0 ), "" );
	CHECK_STR( test_row( t, 3 ), "" );
	CHECK_INT( t->cx, 3 );
	CHECK_INT( t->cy, 2 );

	// erased cells take the current background colour
	test_feed( t, "\033[1;31;44m\033[1;1H\033[K\033[0m" );
	c = test_cell( t, 5, 0 );
	CHECK_INT( c->ch, ' ' );
	CHECK_INT( c->bg, VT_COLOR_IDX( 4 ) );
	CHECK_INT( c->fg, VT_COLOR_DEFAULT );
	CHECK_INT( c->attr, 0 );

	// ED 3 clears the history but not the screen
	test_feed( t, "\033[4;1H\n\n\033[1;1Hkeep" );
	CHECK_INT( vt_history_size( t ), 2 );
	test_feed( t, "\033[3J" );
	CHECK_INT( vt_history_size( t ), 0 );
	CHECK_STR( test_row( t, 0 ), "keep" );
	vt_destroy( t );
}

/**
  * @brief  ICH, DCH and ECH, including clamping and wide characters.
  * @retval None.
  */
static void test_ich_dch_ech( void )
{
	vt_term *t = vt_create( 10, 2, 0 );

	test_feed( t, "abcdef\033[1;3H\033[2@" );
	CHECK_STR( test_row( t, 0 ), "ab  cdef" );
	CHECK_INT( t->cx, 2 );
	test_feed( t, "\033[2P" );
	CHECK_STR( test_row( t, 0 ), "abcdef" );
	test_feed( t, "\033[2X" );
	CHECK_STR( test_row( t, 0 ), "ab  ef" );
	CHECK_INT( t->cx, 2 );

	test_feed( t, "\033[1;1H0123456789\033[1;9H\033[5@" );
	CHECK_STR( test_row( t, 0 ), "01234567" );
	test_feed( t, "\033[1;1H\033[100P" );
	CHECK_STR( test_row( t, 0 ), "" );
	test_feed( t, "\033[1;1Habc\033[1;2H\033[100X" );
	CHECK_STR( test_row( t, 0 ), "a" );

	// inserting in the middle of a wide character blanks it
	test_feed( t, "\033[2;1H" TEST_ZHONG "x\033[2;2H\033[@" );
	CHECK_STR( test_row( t, 1 ), "   x" );
	CHECK_INT( test_cell( t, 0, 1 )->attr, 0 );
	CHECK_INT( test_cell( t, 1, 1 )->attr, 0 );

	// deleting its left half blanks the right half
	test_feed( t, "\033[2;1H\033[2K" TEST_ZHONG "x\033[2;1H\033[P" );
	CHECK_STR( test_row( t, 1 ), " x" );
	CHECK_INT( test_cell( t, 0, 1 )->attr, 0 );
	vt_destroy( t );
}

/**
  * @brief  SGR colours (16 / 256 / RGB, colon forms) and attributes.
  * @retval None.
  */
static void test_sgr( void )
{
	vt_term *t = vt_create( 40, 2, 0 );

	test_feed( t, "\033[1;31;42mA" );
	CHECK_INT( test_cell( t, 0, 0 )->attr, VT_ATTR_BOLD );
	CHECK_INT( test_cell( t, 0, 0 )->fg, VT_COLOR_IDX( 1 ) );
	CHECK_INT( test_cell( t, 0, 0 )->bg, VT_COLOR_IDX( 2 ) );

	test_feed( t, "\033[0;38;5;200;48;2;1;2;3mB" );
	CHECK_INT( test_cell( t, 1, 0 )->attr, 0 );
	CHECK_INT( test_cell( t, 1, 0 )->fg, VT_COLOR_IDX( 200 ) );
	CHECK_INT( test_cell( t, 1, 0 )->bg, VT_COLOR_RGB( 1, 2, 3 ) );

	test_feed( t, "\033[38:2::10:20:30mC" );
	CHECK_INT( test_cell( t, 2, 0 )->fg, VT_COLOR_RGB( 10, 20, 30 ) );
	CHECK_INT( test_cell( t, 2, 0 )->bg, VT_COLOR_RGB( 1, 2, 3 ) );

	test_feed( t, "\033[38:2:11:22:33;48:5:100mD" );
	CHECK_INT( test_cell( t, 3, 0 )->fg, VT_COLOR_RGB( 11, 22, 33 ) );
	CHECK_INT( test_cell( t, 3, 0 )->bg, VT_COLOR_IDX( 100 ) );

	test_feed( t, "\033[0;3;4;5;7;8;9mE" );
	CHECK_INT( test_cell( t, 4, 0 )->attr,
	           VT_ATTR_ITALIC | VT_ATTR_UNDERLINE | VT_ATTR_BLINK
	           | VT_ATTR_REVERSE | VT_ATTR_HIDDEN | VT_ATTR_STRIKE );
	CHECK_INT( test_cell( t, 4, 0 )->fg, VT_COLOR_DEFAULT );
	CHECK_INT( test_cell( t, 4, 0 )->bg, VT_COLOR_DEFAULT );

	test_feed( t, "\033[23;24;25;27;28;29mF" );
	CHECK_INT( test_cell( t, 5, 0 )->attr, 0 );

	test_feed( t, "\033[1;2mG\033[22mH" );
	CHECK_INT( test_cell( t, 6, 0 )->attr, VT_ATTR_BOLD | VT_ATTR_DIM );
	CHECK_INT( test_cell( t, 7, 0 )->attr, 0 );

	test_feed( t, "\033[4:3mI\033[4:0mJ\033[21mK\033[24m" );
	CHECK_INT( test_cell( t, 8, 0 )->attr, VT_ATTR_UNDERLINE );
	CHECK_INT( test_cell( t, 9, 0 )->attr, 0 );
	CHECK_INT( test_cell( t, 10, 0 )->attr, VT_ATTR_UNDERLINE );
	CHECK_INT( t->pen.attr, 0 );

	test_feed( t, "\033[95;105mL" );
	CHECK_INT( test_cell( t, 11, 0 )->fg, VT_COLOR_IDX( 13 ) );
	CHECK_INT( test_cell( t, 11, 0 )->bg, VT_COLOR_IDX( 13 ) );

	test_feed( t, "\033[39;49mM" );
	CHECK_INT( test_cell( t, 12, 0 )->fg, VT_COLOR_DEFAULT );
	CHECK_INT( test_cell( t, 12, 0 )->bg, VT_COLOR_DEFAULT );

	// underline colour and other unknown codes are skipped cleanly
	test_feed( t, "\033[1;58;2;1;2;3;53;55;59;31mN" );
	CHECK_INT( test_cell( t, 13, 0 )->attr, VT_ATTR_BOLD );
	CHECK_INT( test_cell( t, 13, 0 )->fg, VT_COLOR_IDX( 1 ) );
	test_feed( t, "\033[58:2::1:2:3;32mO" );
	CHECK_INT( test_cell( t, 14, 0 )->fg, VT_COLOR_IDX( 2 ) );
	CHECK_INT( test_cell( t, 14, 0 )->attr, VT_ATTR_BOLD );

	test_feed( t, "\033[mP" );
	CHECK_INT( test_cell( t, 15, 0 )->attr, 0 );
	CHECK_INT( test_cell( t, 15, 0 )->fg, VT_COLOR_DEFAULT );

	// xterm's modifyOtherKeys (CSI > 4;1 m) is not SGR
	test_feed( t, "\033[>4;1mQ" );
	CHECK_INT( test_cell( t, 16, 0 )->attr, 0 );

	// a truncated extended colour changes nothing
	test_feed( t, "\033[38;5mR" );
	CHECK_INT( test_cell( t, 17, 0 )->fg, VT_COLOR_DEFAULT );

	// an empty parameter is 0
	test_feed( t, "\033[1;mS" );
	CHECK_INT( test_cell( t, 18, 0 )->attr, 0 );

	// out-of-range values are clamped
	test_feed( t, "\033[38;5;999;48;2;300;0;0mT" );
	CHECK_INT( test_cell( t, 19, 0 )->fg, VT_COLOR_IDX( 255 ) );
	CHECK_INT( test_cell( t, 19, 0 )->bg, VT_COLOR_RGB( 255, 0, 0 ) );
	vt_destroy( t );
}

/**
  * @brief  The alternate screen (1049, 47, 1048).
  * @retval None.
  */
static void test_alt_screen( void )
{
	vt_term *t = vt_create( 10, 3, 100 );

	test_feed( t, "x1\r\nx2\r\nx3\r\nmain" );
	CHECK_INT( vt_history_size( t ), 1 );
	test_feed( t, "\033[2;3H\033[1m" );

	test_feed( t, "\033[?1049h" );
	CHECK_INT( t->alt_active, 1 );
	CHECK( t->screen == t->alt_screen );
	CHECK_INT( vt_history_size( t ), 0 );
	CHECK_INT( vt_total_lines( t ), 3 );
	CHECK_STR( test_row( t, 0 ), "" );
	CHECK_STR( test_row( t, 2 ), "" );
	CHECK_INT( t->cx, 2 );
	CHECK_INT( t->cy, 1 );

	// the alternate screen never adds to the history
	test_feed( t, "alt\r\n\n\n\n" );
	CHECK_INT( t->hist_pushed, 1 );
	CHECK_INT( t->hist_len, 1 );
	test_feed( t, "\033[0m\033[1;1Hstay" );

	test_feed( t, "\033[?1049l" );
	CHECK_INT( t->alt_active, 0 );
	CHECK_STR( test_row( t, 1 ), "x3" );
	CHECK_STR( test_row( t, 2 ), "main" );
	CHECK_INT( vt_history_size( t ), 1 );
	CHECK_STR( test_text( vt_get_line( t, 0 ) ), "x1" );
	CHECK_INT( t->cx, 2 );
	CHECK_INT( t->cy, 1 );
	CHECK_INT( t->pen.attr, VT_ATTR_BOLD );

	// 47 switches (clearing the alternate screen) but does not save the cursor
	test_feed( t, "\033[?47h" );
	CHECK_INT( t->alt_active, 1 );
	CHECK_STR( test_row( t, 0 ), "" );
	test_feed( t, "\033[3;3H\033[?47l" );
	CHECK_INT( t->alt_active, 0 );
	CHECK_STR( test_row( t, 2 ), "main" );
	CHECK_INT( t->cy, 2 );

	test_feed( t, "\033[?1047h\033[?1047l" );
	CHECK_INT( t->alt_active, 0 );

	test_feed( t, "\033[1;5H\033[?1048h\033[3;1H\033[?1048l" );
	CHECK_INT( t->cx, 4 );
	CHECK_INT( t->cy, 0 );
	vt_destroy( t );
}

/**
  * @brief  DECSC / DECRC and CSI s / CSI u.
  * @retval None.
  */
static void test_save_restore( void )
{
	vt_term *t = vt_create( 20, 5, 0 );

	test_feed( t, "\033[2;3H\033[1;32m\033(0\0337" );
	test_feed( t, "\033[5;5H\033[0m\033(B" );
	CHECK_INT( t->charset[0], 0 );
	test_feed( t, "\0338" );
	CHECK_INT( t->cx, 2 );
	CHECK_INT( t->cy, 1 );
	CHECK_INT( t->pen.attr, VT_ATTR_BOLD );
	CHECK_INT( t->pen.fg, VT_COLOR_IDX( 2 ) );
	CHECK_INT( t->charset[0], 1 );
	test_feed( t, "q" );
	CHECK_INT( test_cell( t, 2, 1 )->ch, 0x2500 );

	test_feed( t, "\033(B\033[3;3H\033[s\033[1;1H\033[u" );
	CHECK_INT( t->cx, 2 );
	CHECK_INT( t->cy, 2 );
	vt_destroy( t );

	// restoring without a save goes home with the default pen
	t = vt_create( 20, 5, 0 );
	test_feed( t, "\033[3;3H\033[1m\0338" );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 0 );
	CHECK_INT( t->pen.attr, 0 );
	vt_destroy( t );

	// the pending wrap is part of the saved state
	t = vt_create( 10, 2, 0 );
	test_feed( t, "0123456789\0337\r\0338X" );
	CHECK_STR( test_row( t, 1 ), "X" );
	CHECK_INT( vt_get_line( t, 0 )->wrapped, 1 );
	vt_destroy( t );
}

/**
  * @brief  CUP, HVP, CHA, VPA, relative moves and their clamping.
  * @retval None.
  */
static void test_cursor_moves( void )
{
	vt_term *t = vt_create( 10, 5, 0 );

	test_feed( t, "\033[100;100H" );
	CHECK_INT( t->cx, 9 );
	CHECK_INT( t->cy, 4 );
	test_feed( t, "\033[0;0H" );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 0 );
	test_feed( t, "\033[3;4f" );
	CHECK_INT( t->cx, 3 );
	CHECK_INT( t->cy, 2 );
	test_feed( t, "\033[;7H" );
	CHECK_INT( t->cx, 6 );
	CHECK_INT( t->cy, 0 );
	test_feed( t, "\033[50G" );
	CHECK_INT( t->cx, 9 );
	test_feed( t, "\033[2G" );
	CHECK_INT( t->cx, 1 );
	test_feed( t, "\033[50d" );
	CHECK_INT( t->cy, 4 );
	test_feed( t, "\033[2d" );
	CHECK_INT( t->cy, 1 );
	test_feed( t, "\033[100A" );
	CHECK_INT( t->cy, 0 );
	test_feed( t, "\033[100B" );
	CHECK_INT( t->cy, 4 );
	test_feed( t, "\033[100D" );
	CHECK_INT( t->cx, 0 );
	test_feed( t, "\033[5C" );
	CHECK_INT( t->cx, 5 );
	test_feed( t, "\033[3`" );
	CHECK_INT( t->cx, 2 );
	test_feed( t, "\033[2a" );
	CHECK_INT( t->cx, 4 );
	test_feed( t, "\033[2F" );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 2 );
	test_feed( t, "\033[3C\033[E" );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 3 );
	test_feed( t, "\033[e" );
	CHECK_INT( t->cy, 4 );
	test_feed( t, "\033[H" );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 0 );

	// CUU / CUD stop at the margins when they start inside them
	test_feed( t, "\033[2;4r\033[3;1H\033[10A" );
	CHECK_INT( t->cy, 1 );
	test_feed( t, "\033[10B" );
	CHECK_INT( t->cy, 3 );
	test_feed( t, "\033[5;1H\033[10A" );
	CHECK_INT( t->cy, 1 );
	test_feed( t, "\033[1;1H\033[10B" );
	CHECK_INT( t->cy, 3 );
	test_feed( t, "\033[5;1H\033[10B" );
	CHECK_INT( t->cy, 4 );

	// IND, NEL and RI
	test_feed( t, "\033[r\033[1;5H\033D" );
	CHECK_INT( t->cx, 4 );
	CHECK_INT( t->cy, 1 );
	test_feed( t, "\033E" );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 2 );
	test_feed( t, "\033M\033M" );
	CHECK_INT( t->cy, 0 );
	vt_destroy( t );
}

/**
  * @brief  DECOM: addressing relative to the scroll region.
  * @retval None.
  */
static void test_origin_mode( void )
{
	vt_term *t = vt_create( 10, 6, 0 );

	test_feed( t, "\033[2;5r\033[?6h" );
	CHECK_INT( t->mode_origin, 1 );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 1 );
	test_feed( t, "\033[1;1H" );
	CHECK_INT( t->cy, 1 );
	test_feed( t, "\033[10;3H" );
	CHECK_INT( t->cx, 2 );
	CHECK_INT( t->cy, 4 );
	test_feed( t, "\033[6n" );
	CHECK_STR( test_reply( t ), "\033[4;3R" );
	util_buf_reset( &t->reply );
	test_feed( t, "\033[2;2HX" );
	CHECK_STR( test_row( t, 2 ), " X" );
	test_feed( t, "\033[1d" );
	CHECK_INT( t->cy, 1 );

	test_feed( t, "\033[?6l" );
	CHECK_INT( t->mode_origin, 0 );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 0 );
	test_feed( t, "\033[6n" );
	CHECK_STR( test_reply( t ), "\033[1;1R" );
	vt_destroy( t );
}

/**
  * @brief  HT, CHT, CBT, HTS and TBC.
  * @retval None.
  */
static void test_tabs( void )
{
	vt_term *t = vt_create( 20, 2, 0 );

	test_feed( t, "\tA\tB\tC" );
	CHECK_INT( test_cell( t, 8, 0 )->ch, 'A' );
	CHECK_INT( test_cell( t, 16, 0 )->ch, 'B' );
	CHECK_INT( test_cell( t, 19, 0 )->ch, 'C' );
	test_feed( t, "\r\033[3I" );
	CHECK_INT( t->cx, 19 );
	test_feed( t, "\033[1;15H\033[Z" );
	CHECK_INT( t->cx, 8 );
	test_feed( t, "\033[1;15H\033[2Z" );
	CHECK_INT( t->cx, 0 );
	test_feed( t, "\033[Z" );
	CHECK_INT( t->cx, 0 );

	test_feed( t, "\033[1;9H\033[g\r\t" );
	CHECK_INT( t->cx, 16 );
	test_feed( t, "\033[1;5H\033H\r\t" );
	CHECK_INT( t->cx, 4 );
	test_feed( t, "\033[3g\r\t" );
	CHECK_INT( t->cx, 19 );

	// a resize puts the default stops back
	vt_resize( t, 30, 2 );
	test_feed( t, "\r\t" );
	CHECK_INT( t->cx, 8 );
	vt_destroy( t );
}

/**
  * @brief  Double-width characters: placement, wrapping, overwriting halves.
  * @retval None.
  */
static void test_wide( void )
{
	vt_term *t = vt_create( 10, 3, 0 );

	test_feed( t, TEST_ZHONG "a" );
	CHECK_INT( test_cell( t, 0, 0 )->ch, 0x4E2D );
	CHECK_INT( test_cell( t, 0, 0 )->attr, VT_ATTR_WIDE );
	CHECK_INT( test_cell( t, 1, 0 )->ch, 0 );
	CHECK_INT( test_cell( t, 1, 0 )->attr, VT_ATTR_TAIL );
	CHECK_INT( test_cell( t, 2, 0 )->ch, 'a' );
	CHECK_INT( t->cx, 3 );
	CHECK_STR( test_row( t, 0 ), TEST_ZHONG "a" );

	// overwriting the right half blanks the left half
	test_feed( t, "\033[1;2Hx" );
	CHECK_INT( test_cell( t, 0, 0 )->ch, ' ' );
	CHECK_INT( test_cell( t, 0, 0 )->attr, 0 );
	CHECK_INT( test_cell( t, 1, 0 )->ch, 'x' );
	CHECK_INT( test_cell( t, 1, 0 )->attr, 0 );

	// overwriting the left half blanks the right half
	test_feed( t, "\033[2;1H" TEST_ZHONG "\rb" );
	CHECK_INT( test_cell( t, 0, 1 )->ch, 'b' );
	CHECK_INT( test_cell( t, 1, 1 )->ch, ' ' );
	CHECK_INT( test_cell( t, 1, 1 )->attr, 0 );

	// a wide character in the last column wraps first
	test_feed( t, "\033[2J\033[1;10H" TEST_ZHONG );
	CHECK_INT( test_cell( t, 9, 0 )->ch, ' ' );
	CHECK_INT( vt_get_line( t, 0 )->wrapped, 1 );
	CHECK_INT( test_cell( t, 0, 1 )->attr, VT_ATTR_WIDE );
	CHECK_INT( t->cx, 2 );
	CHECK_INT( t->cy, 1 );

	// one ending exactly at the edge leaves the wrap pending
	test_feed( t, "\033[2J\033[1;9H" TEST_ZHONG );
	CHECK_INT( test_cell( t, 8, 0 )->attr, VT_ATTR_WIDE );
	CHECK_INT( test_cell( t, 9, 0 )->attr, VT_ATTR_TAIL );
	CHECK_INT( t->cx, 9 );
	CHECK_INT( t->pending_wrap, 1 );
	CHECK_INT( vt_get_line( t, 0 )->wrapped, 0 );

	// without autowrap it is placed at cols-2
	test_feed( t, "\033[2J\033[?7l\033[1;10H" TEST_ZHONG );
	CHECK_INT( test_cell( t, 8, 0 )->ch, 0x4E2D );
	CHECK_INT( test_cell( t, 9, 0 )->attr, VT_ATTR_TAIL );
	CHECK_INT( t->cy, 0 );
	CHECK_INT( t->pending_wrap, 0 );
	test_feed( t, "\033[?7h" );

	// zero-width characters are dropped
	test_feed( t, "\033[2J\033[1;1He\xCC\x81" "x" );
	CHECK_STR( test_row( t, 0 ), "ex" );
	CHECK_INT( t->cx, 2 );

	// erasing from the right half takes the left half too
	test_feed( t, "\033[2J\033[1;1H" TEST_ZHONG "\033[1;2H\033[K" );
	CHECK_STR( test_row( t, 0 ), "" );
	CHECK_INT( test_cell( t, 0, 0 )->attr, 0 );

	// overwriting a wide character with a wide character offset by one
	test_feed( t, "\033[2J\033[1;1H" TEST_ZHONG TEST_ZHONG
	              "\033[1;2H" TEST_GRIN );
	CHECK_INT( test_cell( t, 0, 0 )->ch, ' ' );
	CHECK_INT( test_cell( t, 1, 0 )->ch, 0x1F600 );
	CHECK_INT( test_cell( t, 1, 0 )->attr, VT_ATTR_WIDE );
	CHECK_INT( test_cell( t, 2, 0 )->attr, VT_ATTR_TAIL );
	CHECK_INT( test_cell( t, 3, 0 )->ch, ' ' );
	CHECK_INT( test_cell( t, 3, 0 )->attr, 0 );
	vt_destroy( t );
}

/**
  * @brief  UTF-8 decoding across writes and of malformed input.
  * @retval None.
  */
static void test_utf8( void )
{
	vt_term *t = vt_create( 10, 2, 0 );

	test_feed( t, "\xE4" );
	test_feed( t, "\xB8" );
	CHECK_INT( t->cx, 0 );
	test_feed( t, "\xAD" );
	CHECK_INT( test_cell( t, 0, 0 )->ch, 0x4E2D );
	CHECK_INT( t->cx, 2 );

	test_feed( t, "\xC3" );
	test_feed( t, "\xA9" );
	CHECK_INT( test_cell( t, 2, 0 )->ch, 0xE9 );

	test_feed( t, "\xFF" );
	CHECK_INT( test_cell( t, 3, 0 )->ch, 0xFFFD );
	test_feed( t, "\xE4" "A" );
	CHECK_INT( test_cell( t, 4, 0 )->ch, 0xFFFD );
	CHECK_INT( test_cell( t, 5, 0 )->ch, 'A' );
	test_feed( t, "\x80" );
	CHECK_INT( test_cell( t, 6, 0 )->ch, 0xFFFD );

	// an escape sequence interrupting a character
	test_feed( t, "\xE4\xB8\033[2;1HZ" );
	CHECK_INT( test_cell( t, 7, 0 )->ch, 0xFFFD );
	CHECK_INT( test_cell( t, 0, 1 )->ch, 'Z' );

	// overlong forms and surrogates are rejected as one U+FFFD each
	test_feed( t, "\xC0\xAF" );
	CHECK_INT( test_cell( t, 1, 1 )->ch, 0xFFFD );
	test_feed( t, "\xED\xA0\x80" );
	CHECK_INT( test_cell( t, 2, 1 )->ch, 0xFFFD );
	CHECK_INT( t->cx, 3 );

	// four-byte sequence split in the middle
	test_feed( t, "\xF0\x9F" );
	test_feed( t, "\x98\x80" );
	CHECK_INT( test_cell( t, 3, 1 )->ch, 0x1F600 );
	CHECK_INT( test_cell( t, 3, 1 )->attr, VT_ATTR_WIDE );

	// C1 controls encoded as UTF-8 are not printed
	test_feed( t, "\xC2\x9B" );
	CHECK_INT( t->cx, 5 );
	vt_destroy( t );
}

/**
  * @brief  A long stream fed byte by byte must give the same result as at once.
  * @retval None.
  */
static void test_split_sequences( void )
{
	static const char stream[] =
		"\033[1;31mHello\033[0m \033[38;2;1;2;3mW" TEST_EACUTE "rld\033[0m\r\n"
		"\033]0;T\xC3\xADtle\033\\"
		"\033]7;file://h/c/Users/x\007"
		"\033[5;10H\033[44mbg\033[K\033[0m"
		"\033(0lqqk\033(B\r\n"
		TEST_ZHONG "\xE6\x96\x87" " wide\r\n"
		"\033[?1049h\033[2J\033[3;3Halt\033[?1049l"
		"\033[2;4r\033[3;1H\033[L\033[r"
		"\033P1$r0m\033\\" "\033_apc\033\\"
		"\033[?25l\033[?2004h\033[5 q"
		"\033[38:2::9:8:7mcolon\033[m"
		"\033[6n\033[>c"
		"0123456789012345678901234567890123456789\r\n"
		"line\r\nline\r\nline\r\nline\r\nline\r\nline\r\nline\r\n"
		"\033[3;5H\033[2@\033[P\033[3X\033[1;20r\033[20;1H\n\n\033[r";
	vt_term *a = vt_create( 30, 8, 50 );
	vt_term *b = vt_create( 30, 8, 50 );
	vt_term *c = vt_create( 30, 8, 50 );
	size_t i, len = sizeof stream - 1;

	vt_write( a, stream, len );
	for ( i = 0; i < len; i++ )
	{
		vt_write( b, stream + i, 1 );
	}
	for ( i = 0; i < len; i += 7 )
	{
		vt_write( c, stream + i, UTIL_MIN( (size_t)7, len - i ) );
	}
	CHECK( test_same( a, b ) );
	CHECK( test_same( a, c ) );
	CHECK_STR( a->title, "T\xC3\xADtle" );
	CHECK_STR( a->cwd, "C:\\Users\\x" );
	CHECK_INT( a->mode_cursor_visible, 0 );
	CHECK_INT( a->cursor_style, 5 );
	CHECK( a->reply.len > 0 );
	CHECK( vt_history_size( a ) > 0 );
	vt_destroy( a );
	vt_destroy( b );
	vt_destroy( c );
}

/**
  * @brief  DEC special graphics through G0 and through G1 with SO / SI.
  * @retval None.
  */
static void test_dec_graphics( void )
{
	vt_term *t = vt_create( 20, 3, 0 );

	test_feed( t, "\033(0lqkx\033(Bq" );
	CHECK_INT( test_cell( t, 0, 0 )->ch, 0x250C );
	CHECK_INT( test_cell( t, 1, 0 )->ch, 0x2500 );
	CHECK_INT( test_cell( t, 2, 0 )->ch, 0x2510 );
	CHECK_INT( test_cell( t, 3, 0 )->ch, 0x2502 );
	CHECK_INT( test_cell( t, 4, 0 )->ch, 'q' );
	CHECK_STR( test_row( t, 0 ),
	           "\xE2\x94\x8C" "\xE2\x94\x80" "\xE2\x94\x90" "\xE2\x94\x82" "q" );

	test_feed( t, "\r\n\033)0\016q\017q" );
	CHECK_INT( test_cell( t, 0, 1 )->ch, 0x2500 );
	CHECK_INT( test_cell( t, 1, 1 )->ch, 'q' );

	test_feed( t, "\r\n\033(0a`~jmnA_\033(B" );
	CHECK_INT( test_cell( t, 0, 2 )->ch, 0x2592 );
	CHECK_INT( test_cell( t, 1, 2 )->ch, 0x25C6 );
	CHECK_INT( test_cell( t, 2, 2 )->ch, 0x00B7 );
	CHECK_INT( test_cell( t, 3, 2 )->ch, 0x2518 );
	CHECK_INT( test_cell( t, 4, 2 )->ch, 0x2514 );
	CHECK_INT( test_cell( t, 5, 2 )->ch, 0x253C );
	CHECK_INT( test_cell( t, 6, 2 )->ch, 'A' );
	CHECK_INT( test_cell( t, 7, 2 )->ch, '_' );
	vt_destroy( t );
}

/**
  * @brief  OSC 0 / 1 / 2 window title, with BEL and ST terminators.
  * @retval None.
  */
static void test_osc_title( void )
{
	vt_term *t = vt_create( 20, 2, 0 );
	char buf[400];

	test_feed( t, "\033]0;hello\007" );
	CHECK_STR( t->title, "hello" );
	CHECK_INT( t->title_changed, 1 );
	t->title_changed = 0;
	test_feed( t, "\033]2;hello\007" );
	CHECK_INT( t->title_changed, 0 );
	test_feed( t, "\033]2;world\033\\" );
	CHECK_STR( t->title, "world" );
	CHECK_INT( t->title_changed, 1 );
	CHECK_INT( t->cx, 0 );
	CHECK_STR( test_row( t, 0 ), "" );
	test_feed( t, "\033]1;icon\007" );
	CHECK_STR( t->title, "world" );

	// split across writes, and aborted by CAN
	test_feed( t, "\033]0;sp" );
	test_feed( t, "lit\007" );
	CHECK_STR( t->title, "split" );
	test_feed( t, "\033]0;nope\030" );
	CHECK_STR( t->title, "split" );
	test_feed( t, "\033]0;x\007ok" );
	CHECK_STR( test_row( t, 0 ), "ok" );

	// too long: truncated, and never in the middle of a character
	strcpy( buf, "\033]0;" );
	memset( buf + 4, 'a', 300 );
	strcpy( buf + 304, "\007" );
	test_feed( t, buf );
	CHECK_INT( strlen( t->title ), 255 );
	memset( buf + 4, 'a', 254 );
	strcpy( buf + 258, TEST_EACUTE "b\007" );
	test_feed( t, buf );
	CHECK_INT( strlen( t->title ), 254 );

	// C1 controls (U+009B is an 8-bit CSI) are dropped and invalid UTF-8
	// becomes U+FFFD: the title goes to the status line and the outer
	// terminal.
	test_feed( t, "\033]0;a\xC2\x9B" "31mb\xFFz" TEST_EACUTE "\007" );
	CHECK_STR( t->title, "a31mb\xEF\xBF\xBDz" TEST_EACUTE );
	vt_destroy( t );
}

/**
  * @brief  OSC 7 and OSC 9;9 working directory conversion.
  * @retval None.
  */
static void test_osc_cwd( void )
{
	vt_term *t = vt_create( 20, 2, 0 );

	CHECK_STR( t->cwd, "" );
	test_feed( t, "\033]7;file://host/C:/Users/me\007" );
	CHECK_STR( t->cwd, "C:\\Users\\me" );
	test_feed( t, "\033]7;file://host/c/msys64/x%20y\007" );
	CHECK_STR( t->cwd, "C:\\msys64\\x y" );
	// Only local drive paths: a remote shell's path, a UNC share (opening
	// it would send the user's credentials to that host), device paths and
	// control characters all leave the directory as it was.
	test_feed( t, "\033]7;file:///home/user\007" );
	CHECK_STR( t->cwd, "C:\\msys64\\x y" );
	test_feed( t, "\033]7;file://h//evil.example/share\007" );
	CHECK_STR( t->cwd, "C:\\msys64\\x y" );
	test_feed( t, "\033]9;9;\\\\evil.example\\share\007" );
	CHECK_STR( t->cwd, "C:\\msys64\\x y" );
	test_feed( t, "\033]9;9;\\\\?\\C:\\x\007" );
	CHECK_STR( t->cwd, "C:\\msys64\\x y" );
	test_feed( t, "\033]7;file://h/c/x%07%1B]2;y\007" );
	CHECK_STR( t->cwd, "C:\\msys64\\x y" );
	test_feed( t, "\033]7;file://host/d\007" );
	CHECK_STR( t->cwd, "D:\\" );
	test_feed( t, "\033]7;file://host/e:/\033\\" );
	CHECK_STR( t->cwd, "E:\\" );
	test_feed( t, "\033]9;9;\"D:\\work dir\"\007" );
	CHECK_STR( t->cwd, "D:\\work dir" );
	test_feed( t, "\033]9;9;E:\\x\033\\" );
	CHECK_STR( t->cwd, "E:\\x" );

	// other OSC 9 forms and other URL schemes leave it alone
	test_feed( t, "\033]9;4;1;50\007\033]7;http://x/y\007" );
	CHECK_STR( t->cwd, "E:\\x" );
	CHECK_STR( test_row( t, 0 ), "" );
	vt_destroy( t );
}

/**
  * @brief  OSC 52 clipboard.
  * @retval None.
  */
static void test_osc_clipboard( void )
{
	vt_term *t = vt_create( 20, 2, 0 );

	test_feed( t, "\033]52;c;aGVsbG8=\007" );
	CHECK_INT( t->clip_pending, 1 );
	CHECK_INT( t->clip.len, 5 );
	CHECK_STR( t->clip.data, "hello" );

	t->clip_pending = 0;
	test_feed( t, "\033]52;c;?\007" );
	CHECK_INT( t->clip_pending, 0 );

	test_feed( t, "\033]52;;4pyT\nIG9r\033\\" );
	CHECK_INT( t->clip_pending, 1 );
	CHECK_STR( t->clip.data, "\xE2\x9C\x93 ok" );

	test_feed( t, "\033]52;c;\007" );
	CHECK_INT( t->clip.len, 0 );
	CHECK( t->clip.data != NULL );

	// control characters never reach the clipboard: "a\e[201~b\r\n\ax"
	test_feed( t, "\033]52;c;YRtbMjAxfmINCgd4\007" );
	CHECK_STR( t->clip.data, "a[201~b\r\nx" );
	vt_destroy( t );
}

/**
  * @brief  DSR and DA replies.
  * @retval None.
  */
static void test_replies( void )
{
	vt_term *t = vt_create( 20, 5, 0 );
	int i;

	test_feed( t, "\033[3;7H\033[6n" );
	CHECK_STR( test_reply( t ), "\033[3;7R" );
	util_buf_reset( &t->reply );
	test_feed( t, "\033[5n" );
	CHECK_STR( test_reply( t ), "\033[0n" );
	util_buf_reset( &t->reply );
	test_feed( t, "\033[c" );
	CHECK_STR( test_reply( t ), "\033[?1;2c" );
	util_buf_reset( &t->reply );
	test_feed( t, "\033[0c" );
	CHECK_STR( test_reply( t ), "\033[?1;2c" );
	util_buf_reset( &t->reply );
	test_feed( t, "\033[>c" );
	CHECK_STR( test_reply( t ), "\033[>84;0;0c" );
	util_buf_reset( &t->reply );
	test_feed( t, "\033[>0c" );
	CHECK_STR( test_reply( t ), "\033[>84;0;0c" );
	util_buf_reset( &t->reply );
	test_feed( t, "\033[=c\033[1c\033[?6n\033[7n" );
	CHECK_STR( test_reply( t ), "" );

	// A flood of queries collects a bounded amount of replies.
	for ( i = 0; i < 2000; i++ )
	{
		test_feed( t, "\033[c\033[6n" );
	}
	CHECK( t->reply.len > 1000 && t->reply.len < 4200 );
	util_buf_reset( &t->reply );

	// REP repeats at most to the end of the line: eight bytes must not
	// cost tens of thousands of prints.
	test_feed( t, "\033[2J\033[HA\033[65535b" );
	CHECK_STR( test_row( t, 0 ), "AAAAAAAAAAAAAAAAAAAA" );
	CHECK_STR( test_row( t, 1 ), "" );
	vt_destroy( t );
}

/**
  * @brief  Resizing: history push to keep the cursor, growth, width changes.
  * @retval None.
  */
static void test_resize( void )
{
	vt_term *t = vt_create( 10, 5, 100 );

	test_feed( t, "a\r\nb\r\nc\r\nd" );
	CHECK_INT( t->cy, 3 );

	vt_resize( t, 10, 3 );
	CHECK_INT( t->rows, 3 );
	CHECK_INT( vt_history_size( t ), 1 );
	CHECK_STR( test_text( vt_get_line( t, 0 ) ), "a" );
	CHECK_STR( test_row( t, 0 ), "b" );
	CHECK_STR( test_row( t, 2 ), "d" );
	CHECK_INT( t->cx, 1 );
	CHECK_INT( t->cy, 2 );

	vt_resize( t, 10, 5 );
	CHECK_INT( vt_history_size( t ), 1 );
	CHECK_STR( test_row( t, 2 ), "d" );
	CHECK_STR( test_row( t, 4 ), "" );
	CHECK_INT( t->cy, 2 );
	CHECK_INT( t->bottom, 4 );

	// cursor at the top: lines are dropped from the bottom instead
	test_feed( t, "\033[1;1H" );
	vt_resize( t, 10, 2 );
	CHECK_INT( vt_history_size( t ), 1 );
	CHECK_STR( test_row( t, 0 ), "b" );
	CHECK_STR( test_row( t, 1 ), "c" );
	CHECK_INT( t->cy, 0 );

	// width: truncate (clamping the cursor) and extend
	test_feed( t, "\033[1;1H0123456789" );
	vt_resize( t, 4, 2 );
	CHECK_STR( test_row( t, 0 ), "0123" );
	CHECK_INT( vt_get_line( t, 1 )->ncells, 4 );
	CHECK_INT( vt_get_line( t, 0 )->ncells, 10 );
	CHECK_INT( t->cx, 3 );
	CHECK_INT( t->pending_wrap, 0 );
	vt_resize( t, 8, 2 );
	CHECK_STR( test_row( t, 0 ), "0123" );
	CHECK_INT( vt_get_line( t, 1 )->ncells, 8 );

	// a wide character cut in half by the new width is blanked
	test_feed( t, "\033[2;3H" TEST_ZHONG );
	vt_resize( t, 3, 2 );
	CHECK_INT( test_cell( t, 2, 1 )->ch, ' ' );
	CHECK_INT( test_cell( t, 2, 1 )->attr, 0 );
	CHECK_STR( test_row( t, 1 ), "c" );
	vt_resize( t, 3, 4 );
	CHECK_INT( t->top, 0 );
	CHECK_INT( t->bottom, 3 );
	vt_destroy( t );

	// with the alternate screen up: it is truncated, the main screen keeps
	// the line the 1049 save points at
	t = vt_create( 10, 4, 100 );
	test_feed( t, "m1\r\nm2\r\nm3\r\nm4\033[?1049h\033[4;1Halt" );
	vt_resize( t, 10, 2 );
	CHECK_INT( t->alt_active, 1 );
	CHECK_INT( vt_history_size( t ), 0 );
	CHECK_INT( t->cy, 1 );
	CHECK_STR( test_row( t, 0 ), "" );
	CHECK_STR( test_row( t, 1 ), "" );
	test_feed( t, "\033[?1049l" );
	CHECK_STR( test_row( t, 0 ), "m3" );
	CHECK_STR( test_row( t, 1 ), "m4" );
	CHECK_INT( vt_history_size( t ), 2 );
	CHECK_STR( test_text( vt_get_line( t, 0 ) ), "m1" );
	CHECK_INT( t->cx, 2 );
	CHECK_INT( t->cy, 1 );

	// sizes below 1 are clamped
	vt_resize( t, 0, -5 );
	CHECK_INT( t->cols, 1 );
	CHECK_INT( t->rows, 1 );
	test_feed( t, "xy" TEST_ZHONG );
	CHECK_STR( test_row( t, 0 ), "y" );
	vt_destroy( t );
}

/**
  * @brief  REP and DECSCUSR.
  * @retval None.
  */
static void test_rep_and_cursor_style( void )
{
	vt_term *t = vt_create( 10, 2, 0 );

	test_feed( t, "\033[3b" );  // nothing printed yet: nothing to repeat
	CHECK_STR( test_row( t, 0 ), "" );
	test_feed( t, "a\033[3b" );
	CHECK_STR( test_row( t, 0 ), "aaaa" );
	test_feed( t, "\r\n\033(0q\033[2b\033(B" );
	CHECK_INT( test_cell( t, 0, 1 )->ch, 0x2500 );
	CHECK_INT( test_cell( t, 2, 1 )->ch, 0x2500 );
	CHECK_INT( t->cx, 3 );

	test_feed( t, "\033[5 q" );
	CHECK_INT( t->cursor_style, 5 );
	test_feed( t, "\033[ q" );
	CHECK_INT( t->cursor_style, 0 );
	test_feed( t, "\033[2 q\033[9 q" );
	CHECK_INT( t->cursor_style, 2 );
	vt_destroy( t );
}

/**
  * @brief  DECSET / DECRST flags, keypad, IRM and LNM.
  * @retval None.
  */
static void test_modes( void )
{
	vt_term *t = vt_create( 10, 3, 0 );

	CHECK_INT( t->mode_autowrap, 1 );
	CHECK_INT( t->mode_cursor_visible, 1 );
	CHECK_INT( t->mouse_mode, VT_MOUSE_NONE );

	test_feed( t, "\033[?1000h" );
	CHECK_INT( t->mouse_mode, VT_MOUSE_NORMAL );
	test_feed( t, "\033[?1002h" );
	CHECK_INT( t->mouse_mode, VT_MOUSE_BUTTON );
	test_feed( t, "\033[?1003h" );
	CHECK_INT( t->mouse_mode, VT_MOUSE_ANY );
	test_feed( t, "\033[?1003l" );
	CHECK_INT( t->mouse_mode, VT_MOUSE_NONE );
	test_feed( t, "\033[?9h" );
	CHECK_INT( t->mouse_mode, VT_MOUSE_X10 );
	test_feed( t, "\033[?1000l" );
	CHECK_INT( t->mouse_mode, VT_MOUSE_NONE );

	test_feed( t, "\033[?1006;2004;1004h" );
	CHECK_INT( t->mouse_sgr, 1 );
	CHECK_INT( t->mode_bracketed_paste, 1 );
	CHECK_INT( t->mode_focus, 1 );
	test_feed( t, "\033[?1006;2004l" );
	CHECK_INT( t->mouse_sgr, 0 );
	CHECK_INT( t->mode_bracketed_paste, 0 );
	CHECK_INT( t->mode_focus, 1 );

	test_feed( t, "\033[?25l\033[?1h\033[?5h\033=" );
	CHECK_INT( t->mode_cursor_visible, 0 );
	CHECK_INT( t->mode_cursor_keys, 1 );
	CHECK_INT( t->mode_reverse, 1 );
	CHECK_INT( t->mode_keypad, 1 );
	test_feed( t, "\033>\033[?25h\033[?1l" );
	CHECK_INT( t->mode_keypad, 0 );
	CHECK_INT( t->mode_cursor_visible, 1 );
	CHECK_INT( t->mode_cursor_keys, 0 );

	// unknown modes are ignored
	test_feed( t, "\033[?12h\033[?9001h\033[?2026h\033[?12l\033[3h" );
	CHECK_INT( t->mode_insert, 0 );
	CHECK_STR( test_row( t, 0 ), "" );

	// IRM shifts the line right
	test_feed( t, "abc\r\033[4hX\033[4l" );
	CHECK_STR( test_row( t, 0 ), "Xabc" );
	CHECK_INT( t->mode_insert, 0 );

	// LNM makes LF a CR LF
	test_feed( t, "\033[2;1H\033[20h1\n2\033[20l" );
	CHECK_STR( test_row( t, 1 ), "1" );
	CHECK_STR( test_row( t, 2 ), "2" );
	CHECK_INT( t->mode_newline, 0 );
	vt_destroy( t );
}

/**
  * @brief  DECSTR, RIS and DECALN.
  * @retval None.
  */
static void test_resets( void )
{
	vt_term *t = vt_create( 10, 4, 10 );

	test_feed( t, "keep\033[4h\033[?6h\033[?7l\033[?25l" );
	test_feed( t, "\033[1m\033[2;3r\033(0" );
	test_feed( t, "\033[!p" );
	CHECK_INT( t->mode_insert, 0 );
	CHECK_INT( t->mode_origin, 0 );
	CHECK_INT( t->mode_autowrap, 1 );
	CHECK_INT( t->mode_cursor_visible, 1 );
	CHECK_INT( t->pen.attr, 0 );
	CHECK_INT( t->charset[0], 0 );
	CHECK_INT( t->top, 0 );
	CHECK_INT( t->bottom, 3 );
	CHECK_STR( test_row( t, 0 ), "keep" );
	vt_destroy( t );

	t = vt_create( 10, 2, 10 );
	test_feed( t, "a\r\nb\r\nc\033]0;ttl\007\033[?1h\033[1m\033[?1000h\033c" );
	CHECK_STR( test_row( t, 0 ), "" );
	CHECK_STR( test_row( t, 1 ), "" );
	CHECK_INT( vt_history_size( t ), 1 );
	CHECK_STR( t->title, "ttl" );
	CHECK_INT( t->mode_cursor_keys, 0 );
	CHECK_INT( t->mouse_mode, VT_MOUSE_NONE );
	CHECK_INT( t->pen.attr, 0 );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 0 );
	vt_reset( t );
	CHECK_INT( vt_history_size( t ), 1 );
	vt_destroy( t );

	t = vt_create( 4, 2, 0 );
	test_feed( t, "\033[2;2H\033#8" );
	CHECK_STR( test_row( t, 0 ), "EEEE" );
	CHECK_STR( test_row( t, 1 ), "EEEE" );
	CHECK_INT( t->cx, 0 );
	CHECK_INT( t->cy, 0 );
	vt_destroy( t );
}

/**
  * @brief  DCS / APC / PM / SOS strings, CAN, C0 inside CSI, junk input.
  * @retval None.
  */
static void test_ignored_and_malformed( void )
{
	vt_term *t = vt_create( 20, 2, 0 );
	char buf[200];
	int i;

	test_feed( t, "\033P1$r0m\033\\A" );
	test_feed( t, "\033_Gf=100;AAAA\033\\B" );
	test_feed( t, "\033^pm\033\\C\033Xsos\033\\D" );
	CHECK_STR( test_row( t, 0 ), "ABCD" );
	test_feed( t, "\033[3\030E" );
	CHECK_STR( test_row( t, 0 ), "ABCDE" );
	CHECK_INT( t->pen.attr, 0 );

	// a C0 control inside a CSI is executed and the CSI carries on
	test_feed( t, "\033[\r3GX" );
	CHECK_STR( test_row( t, 0 ), "ABXDE" );
	CHECK_INT( t->cx, 3 );

	test_feed( t, "\033[5y\033[1\"p\033N\033[1?h\033[1;2;3$" "p" );
	CHECK_INT( t->cx, 3 );
	CHECK_INT( t->mode_cursor_keys, 0 );
	CHECK_STR( test_row( t, 0 ), "ABXDE" );

	// more than VT_MAX_PARAMS parameters: the excess is dropped
	strcpy( buf, "\033[" );
	for ( i = 0; i < 40; i++ )
	{
		strcat( buf, "1;" );
	}
	strcat( buf, "4m" );
	test_feed( t, buf );
	CHECK_INT( t->pen.attr, VT_ATTR_BOLD );
	test_feed( t, "\033[99999999999m" );
	CHECK_INT( t->pen.attr, VT_ATTR_BOLD );
	test_feed( t, "\033[m" );
	vt_destroy( t );

	// 8-bit C1 CSI is not a control: it is a stray UTF-8 byte
	t = vt_create( 10, 1, 0 );
	test_feed( t, "\x9b" "1m" );
	CHECK_INT( test_cell( t, 0, 0 )->ch, 0xFFFD );
	CHECK_INT( test_cell( t, 1, 0 )->ch, '1' );
	CHECK_INT( t->pen.attr, 0 );
	vt_destroy( t );
}

/**
  * @brief  A large amount of output through a small history ring.
  * @retval None.
  */
static void test_bulk( void )
{
	vt_term *t = vt_create( 80, 24, 1000 );
	util_buf b;
	size_t i;
	int n;

	util_buf_init( &b );
	for ( n = 0; n < 5000; n++ )
	{
		util_buf_addf( &b, "line %05d \033[32mgreen\033[m"
		                   " padding padding padding padding padding\r\n", n );
	}
	for ( i = 0; i < b.len; i += 4093 )
	{
		vt_write( t, b.data + i, UTIL_MIN( (size_t)4093, b.len - i ) );
	}
	CHECK_INT( vt_history_size( t ), 1000 );
	CHECK_INT( t->hist_pushed, 5000 - 23 );
	CHECK( strncmp( test_text( vt_get_line( t, 0 ) ), "line 03977 green",
	                16 ) == 0 );
	CHECK( strncmp( test_row( t, 22 ), "line 04999 green", 16 ) == 0 );
	CHECK_INT( test_cell( t, 11, 22 )->fg, VT_COLOR_IDX( 2 ) );
	CHECK_STR( test_row( t, 23 ), "" );
	CHECK_INT( t->cy, 23 );
	util_buf_free( &b );
	vt_destroy( t );
}

/**
  * @brief  Random input: invariants hold, and splitting changes nothing.
  *
  * Two terminals get the same random stream, one fragment per write and
  * one byte per write, with the same resizes and history-limit changes
  * at the same points.  They must end up identical after every fragment.
  *
  * @retval None.
  */
static void test_fuzz( void )
{
	vt_term *a = vt_create( 20, 8, 30 );
	vt_term *b = vt_create( 20, 8, 30 );
	util_buf frag;
	int i, cols, rows, lim, bad_inv = -1, bad_same = -1;
	size_t j;

	util_buf_init( &frag );
	for ( i = 0; i < 30000 && bad_inv < 0 && bad_same < 0; i++ )
	{
		util_buf_reset( &frag );
		test_fuzz_fragment( &frag );
		vt_write( a, frag.data, frag.len );
		for ( j = 0; j < frag.len; j++ )
		{
			vt_write( b, frag.data + j, 1 );
		}
		if ( test_rand( 150 ) == 0 )
		{
			cols = 1 + test_rand( 40 );
			rows = 1 + test_rand( 12 );
			vt_resize( a, cols, rows );
			vt_resize( b, cols, rows );
		}
		if ( test_rand( 400 ) == 0 )
		{
			lim = test_rand( 50 );
			vt_set_history_limit( a, lim );
			vt_set_history_limit( b, lim );
		}
		if ( !test_invariants( a ) || !test_invariants( b ) )
		{
			bad_inv = i;
		}
		if ( !test_same( a, b ) )
		{
			bad_same = i;
		}
		util_buf_reset( &a->reply );
		util_buf_reset( &b->reply );
	}
	if ( bad_inv >= 0 || bad_same >= 0 )
	{
		printf( "fuzz: fragment %d (invariants %d, same %d) was \"", i - 1,
		        bad_inv, bad_same );
		for ( j = 0; j < frag.len; j++ )
		{
			printf( (unsigned char)frag.data[j] < 0x20 ? "\\x%02X" : "%c",
			        (unsigned char)frag.data[j] );
		}
		printf( "\"\n" );
	}
	CHECK_INT( bad_inv, -1 );
	CHECK_INT( bad_same, -1 );
	util_buf_free( &frag );
	vt_destroy( a );
	vt_destroy( b );
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Run every test.
  * @retval 0 if all checks passed, 1 otherwise.
  */
int main( void )
{
	test_plain_text();
	test_autowrap();
	test_history();
	test_history_ring();
	test_scroll_region();
	test_erase();
	test_ich_dch_ech();
	test_sgr();
	test_alt_screen();
	test_save_restore();
	test_cursor_moves();
	test_origin_mode();
	test_tabs();
	test_wide();
	test_utf8();
	test_split_sequences();
	test_dec_graphics();
	test_osc_title();
	test_osc_cwd();
	test_osc_clipboard();
	test_replies();
	test_resize();
	test_rep_and_cursor_style();
	test_modes();
	test_resets();
	test_ignored_and_malformed();
	test_bulk();
	test_fuzz();
	printf( "test_vt: %d checks, %d failures\n", test_checks, test_failures );
	return test_failures == 0 ? 0 : 1;
}
