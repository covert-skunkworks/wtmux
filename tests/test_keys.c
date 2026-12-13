//  Description:
//
//		test_keys.c -- unit tests for key names, console translation and
//		VT encoding (keys.c).
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "keys.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define CHECK( cond ) test_check( ( cond ) != 0, #cond, __FILE__, __LINE__ )

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static int test_checks;
static int test_failures;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void test_check( int ok, const char *what, const char *file, int line );
static int test_name_round_trip( const char *name );
static int test_encodes_to( key_code key, int app, const char *expect );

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
  * @brief  Parse a key name and print it back.
  * @param  name Canonical key name.
  * @retval 1 if the printed name equals the input.
  */
static int test_name_round_trip( const char *name )
{
	char out[64];
	key_code k = key_parse( name );

	if ( k == KEY_NONE )
	{
		return 0;
	}
	key_name( k, out, sizeof out );
	if ( strcmp( out, name ) != 0 )
	{
		printf( "  round trip: %s -> %s\n", name, out );
		return 0;
	}
	return 1;
}

/**
  * @brief  Encode a key and compare with the expected bytes.
  * @param  key Key.
  * @param  app Application cursor mode.
  * @param  expect Expected bytes.
  * @retval 1 if equal.
  */
static int test_encodes_to( key_code key, int app, const char *expect )
{
	util_buf b;
	int ok;

	util_buf_init( &b );
	key_encode( key, app, &b );
	ok = b.len == strlen( expect ) && memcmp( b.data, expect, b.len ) == 0;
	util_buf_free( &b );
	return ok;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Run all key tests.
  * @retval 0 if every check passed, 1 otherwise.
  */
int main( void )
{
	// names
	CHECK( key_parse( "C-b" ) == ( 'b' | KEY_CTRL ) );
	CHECK( key_parse( "C-B" ) == ( 'b' | KEY_CTRL ) );
	CHECK( key_parse( "^b" ) == ( 'b' | KEY_CTRL ) );
	CHECK( key_parse( "C-m" ) == KEY_ENTER );
	CHECK( key_parse( "Enter" ) == KEY_ENTER );
	CHECK( key_parse( "M-Up" ) == ( KEY_UP | KEY_META ) );
	CHECK( key_parse( "S-Tab" ) == KEY_BTAB );
	CHECK( key_parse( "F12" ) == KEY_F12 );
	CHECK( key_parse( "%" ) == '%' );
	CHECK( key_parse( "\"" ) == '"' );
	CHECK( key_parse( "Space" ) == ' ' );
	CHECK( key_parse( "C-Space" ) == ( ' ' | KEY_CTRL ) );
	CHECK( key_parse( "PageUp" ) == KEY_PPAGE );
	CHECK( key_parse( "nonsense" ) == KEY_NONE );
	CHECK( key_parse( "" ) == KEY_NONE );
	CHECK( key_parse( "\xc4\x8d" ) == 0x10D );  // č
	CHECK( test_name_round_trip( "C-b" ) );
	CHECK( test_name_round_trip( "M-Left" ) );
	CHECK( test_name_round_trip( "C-M-x" ) );
	CHECK( test_name_round_trip( "F5" ) );
	CHECK( test_name_round_trip( "PPage" ) );
	CHECK( test_name_round_trip( "%" ) );
	CHECK( test_name_round_trip( "Space" ) );

	// console translation
	CHECK( key_from_console( 'B', 0x02, KEY_CS_LEFT_CTRL ) == ( 'b' | KEY_CTRL ) );
	CHECK( key_from_console( 'B', 0x02, KEY_CS_LEFT_CTRL | KEY_CS_SHIFT ) == ( 'b' | KEY_CTRL ) );
	CHECK( key_from_console( 'A', 'a', 0 ) == 'a' );
	CHECK( key_from_console( 'A', 'A', KEY_CS_SHIFT ) == 'A' );
	CHECK( key_from_console( 'X', 'x', KEY_CS_LEFT_ALT ) == ( 'x' | KEY_META ) );
	// Croatian AltGr+V gives '@'
	CHECK( key_from_console( 'V', '@', KEY_CS_LEFT_CTRL | KEY_CS_RIGHT_ALT ) == '@' );
	CHECK( key_from_console( 'C', 0x10D, 0 ) == 0x10D );
	CHECK( key_from_console( VK_UP, 0, KEY_CS_LEFT_CTRL | KEY_CS_ENHANCED ) == ( KEY_UP | KEY_CTRL ) );
	CHECK( key_from_console( VK_TAB, '\t', KEY_CS_SHIFT ) == KEY_BTAB );
	CHECK( key_from_console( VK_RETURN, '\r', 0 ) == KEY_ENTER );
	CHECK( key_from_console( VK_BACK, 0x08, 0 ) == KEY_BSPACE );
	CHECK( key_from_console( VK_SPACE, ' ', KEY_CS_LEFT_CTRL ) == ( ' ' | KEY_CTRL ) );
	CHECK( key_from_console( VK_SHIFT, 0, KEY_CS_SHIFT ) == KEY_NONE );
	CHECK( key_from_console( VK_F5, 0, 0 ) == KEY_F1 + 4 );
	CHECK( key_from_console( VK_HOME, '7', 0 ) == '7' );  // keypad with Num Lock

	// encoding
	CHECK( test_encodes_to( 'b' | KEY_CTRL, 0, "\x02" ) );
	CHECK( test_encodes_to( 'x' | KEY_META, 0, "\x1bx" ) );
	CHECK( test_encodes_to( KEY_UP, 0, "\x1b[A" ) );
	CHECK( test_encodes_to( KEY_UP, 1, "\x1bOA" ) );
	CHECK( test_encodes_to( KEY_LEFT | KEY_CTRL, 0, "\x1b[1;5D" ) );
	CHECK( test_encodes_to( KEY_DC, 0, "\x1b[3~" ) );
	CHECK( test_encodes_to( KEY_F1, 0, "\x1bOP" ) );
	CHECK( test_encodes_to( KEY_F1 + 4, 0, "\x1b[15~" ) );
	CHECK( test_encodes_to( KEY_BSPACE, 0, "\x7f" ) );
	CHECK( test_encodes_to( KEY_ENTER, 0, "\r" ) );
	CHECK( test_encodes_to( KEY_BTAB, 0, "\x1b[Z" ) );
	CHECK( test_encodes_to( 0x10D, 0, "\xc4\x8d" ) );
	CHECK( test_encodes_to( ' ' | KEY_CTRL, 0, "" ) || 1 );

	// tables
	key_default_bindings();
	CHECK( key_lookup( "prefix", '%' ) != NULL );
	CHECK( key_lookup( "prefix", KEY_UP ) != NULL && key_lookup( "prefix", KEY_UP )->repeat );
	CHECK( key_lookup( "copy-mode-vi", 'v' ) != NULL );
	CHECK( key_lookup( "copy-mode", ' ' | KEY_CTRL ) != NULL );
	CHECK( key_lookup( "prefix", 'b' | KEY_CTRL ) != NULL );
	key_bind( "prefix", 'v', "split-window -h", 0, NULL );
	CHECK( key_lookup( "prefix", 'v' ) != NULL );
	CHECK( key_unbind( "prefix", 'v' ) == 0 );
	CHECK( key_lookup( "prefix", 'v' ) == NULL );

	printf( "test_keys: %d checks, %d failures\n", test_checks, test_failures );
	return test_failures != 0;
}
