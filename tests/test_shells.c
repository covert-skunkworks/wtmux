//  Description:
//
//		test_shells.c -- unit tests for retyping a saved command into a
//		shell (sh_retype_command in shells.c).
//
//		On restore wtmux types a program's saved command line into a fresh
//		shell.  The arguments can come from outside (a tool that starts ssh
//		with a host taken from a cloned repository), so the tests check both
//		that ordinary arguments come back intact and that anything a shell
//		could read as another command is refused rather than typed.
//
//		shells.c reads two options; the stubs below stand in for options.c.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "options.h"
#include "shells.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define CHECK( cond ) test_check( ( cond ) != 0, #cond, __FILE__, __LINE__ )

// A retyped command must be exactly this, or NULL when expect is NULL.
#define RETYPE( shell, cmdline, expect ) \
	test_check( test_retype( shell, cmdline, expect ), shell ": " cmdline, __FILE__, __LINE__ )

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static int test_checks;
static int test_failures;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void test_check( int ok, const char *what, const char *file, int line );
static int test_retype( const char *shell, const char *cmdline, const char *expect );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Record one check.
  * @param  ok Non-zero if the check passed.
  * @param  what Description of the check.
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
  * @brief  Retype an ssh command line for a shell and compare.
  * @param  shell Shell image name, e.g. "bash.exe".
  * @param  cmdline The program's Windows command line.
  * @param  expect Expected text, or NULL if it must be refused.
  * @retval 1 if the result matches.
  */
static int test_retype( const char *shell, const char *cmdline, const char *expect )
{
	char *got = sh_retype_command( shell, "ssh", cmdline );
	int ok;

	ok = expect == NULL ? got == NULL : got != NULL && strcmp( got, expect ) == 0;
	if ( !ok )
	{
		printf( "  %s: [%s] -> [%s], want [%s]\n", shell, cmdline, got != NULL ? got : "(refused)",
		        expect != NULL ? expect : "(refused)" );
	}
	free( got );
	return ok;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

// Stubs for options.c: the code under test only asks for these two.
const char *opt_str( const char *name )
{
	(void)name;
	return "";
}

int opt_flag( const char *name )
{
	(void)name;
	return 0;
}

int main( void )
{
	// bash and other sh-like shells: single quotes, ' as '\''.
	RETYPE( "bash.exe", "ssh.exe -p 22 user@host", "ssh -p 22 user@host" );
	RETYPE( "bash.exe", "ssh \"a b's\"", "ssh 'a b'\\''s'" );
	RETYPE( "bash.exe", "ssh $HOME ~x `id`", "ssh '$HOME' '~x' '`id`'" );
	RETYPE( "bash.exe", "ssh =ls", "ssh '=ls'" );                 // zsh would expand =ls
	RETYPE( "bash.exe", "ssh \"\"", "ssh ''" );
	RETYPE( "zsh.exe", "ssh host;id", "ssh 'host;id'" );
	RETYPE( "bash.exe", "ssh \"a\rb\"", NULL );                    // CR would end the line
	RETYPE( "bash.exe", "ssh \"a\tb\"", NULL );                    // TAB completes
	RETYPE( "bash.exe", "ssh \"a\x1b[Ab\"", NULL );                // ESC drives the line editor
	RETYPE( "fish.exe", "ssh host", NULL );                       // unknown quoting rules
	RETYPE( "wsl.exe", "ssh host", NULL );

	// cmd: double quotes; " % ! cannot be quoted at all.
	RETYPE( "cmd.exe", "ssh user@host", "ssh user@host" );
	RETYPE( "cmd.exe", "ssh \"a b\" \"x&y|z\"", "ssh \"a b\" \"x&y|z\"" );
	RETYPE( "cmd.exe", "ssh \"C:\\my dir\\\\\"", "ssh \"C:\\my dir\\\\\"" );  // trailing \ doubled
	RETYPE( "CMD.EXE", "ssh \"a\\\"&calc&\\\"b\"", NULL );         // a"&calc&"b
	RETYPE( "cmd.exe", "ssh %USERPROFILE%", NULL );
	RETYPE( "cmd.exe", "ssh !x!", NULL );
	RETYPE( "cmd.exe", "ssh \"a\nb\"", NULL );

	// PowerShell: single quotes; every kind of single quote doubled.
	RETYPE( "powershell.exe", "ssh user@host", "ssh user@host" );
	RETYPE( "pwsh.exe", "ssh $HOME \"a b\"", "ssh '$HOME' 'a b'" );
	RETYPE( "pwsh.exe", "ssh it's", "ssh 'it''s'" );
	RETYPE( "pwsh.exe", "ssh x\xE2\x80\x99;calc;\xE2\x80\x99", "ssh 'x\xE2\x80\x99\xE2\x80\x99;calc;\xE2\x80\x99\xE2\x80\x99'" );
	RETYPE( "pwsh.exe", "ssh caf\xC3\xA9", "ssh 'caf\xC3\xA9'" );    // non-ASCII is always quoted
	RETYPE( "pwsh.exe", "ssh --% x", "ssh '--%' x" );             // stop-parsing token
	RETYPE( "pwsh.exe", "ssh -o:x -Dfoo.bar=1 -v", "ssh '-o:x' '-Dfoo.bar=1' -v" );
	RETYPE( "pwsh.exe", "ssh @args", "ssh '@args'" );             // splatting
	RETYPE( "pwsh.exe", "ssh \"\"", NULL );                        // 5.1 drops empty arguments
	RETYPE( "pwsh.exe", "ssh \"a\\\"b\"", NULL );                  // 5.1 mangles embedded quotes

	CHECK( sh_retype_command( "cmd.exe", "ssh", "ssh" ) != NULL );  // no arguments at all
	printf( "test_shells: %d checks, %d failures\n", test_checks, test_failures );
	return test_failures == 0 ? 0 : 1;
}
