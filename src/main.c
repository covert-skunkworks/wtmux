//  Description:
//
//		main.c -- wtmux entry point: option parsing and the choice between
//		running as a client or as the server.
//
//		  wtmux [-V] [-L socket-name] [-f config-file] [command [flags]]
//
//		With no command, wtmux goes back to the session used last that no
//		window shows (after a restart, the one in use when the sessions were
//		saved), or starts a new one if there is none.  The server is the
//		same executable started with --server; clients start it on demand.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "client.h"
#include "util.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void main_usage( void );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Print the usage summary.
  * @retval None.
  */
static void main_usage( void )
{
	fprintf( stderr,
	         "usage: wtmux [-V] [-L socket-name] [-f config-file] [command [flags]]\n"
	         "\n"
	         "  wtmux                     back to your last session (new one if none is free)\n"
	         "  wtmux new [-s name]       always a new session\n"
	         "  wtmux attach [-t name]    attach to a running session\n"
	         "  wtmux ls                  list sessions\n"
	         "  wtmux kill-server         save and stop everything\n"
	         "  wtmux list-commands       all commands\n"
	         "  wtmux list-keys -N        key bindings (prefix is Ctrl+B)\n" );
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Program entry point (UTF-16 command line).
  * @param  wargc Argument count.
  * @param  wargv Arguments.
  * @retval Process exit code.
  */
int wmain( int wargc, wchar_t **wargv )
{
	const char *socket = NULL, *config = NULL;
	char **argv;
	int argc = 0, i, server = 0, rc;

	argv = util_calloc( (size_t)wargc + 1, sizeof *argv );
	for ( i = 0; i < wargc; i++ )
	{
		argv[i] = util_from_wide( wargv[i] );
	}
	for ( i = 1; i < wargc; i++ )
	{
		if ( strcmp( argv[i], "--server" ) == 0 )
		{
			server = 1;
		}
		else if ( strcmp( argv[i], "-L" ) == 0 && i + 1 < wargc )
		{
			socket = argv[++i];
		}
		else if ( strcmp( argv[i], "-f" ) == 0 && i + 1 < wargc )
		{
			config = argv[++i];
		}
		else if ( strcmp( argv[i], "-V" ) == 0 )
		{
			printf( "wtmux %s\n", WT_VERSION );
			return 0;
		}
		else if ( strcmp( argv[i], "-h" ) == 0 || strcmp( argv[i], "--help" ) == 0 )
		{
			main_usage();
			return 0;
		}
		else if ( strcmp( argv[i], "-2" ) == 0 || strcmp( argv[i], "-u" ) == 0 || strcmp( argv[i], "-v" ) == 0 )
		{
			// tmux terminal flags; meaningless here, accepted for scripts.
		}
		else if ( argv[i][0] == '-' && argv[i][1] != '\0' )
		{
			fprintf( stderr, "wtmux: unknown option %s\n", argv[i] );
			main_usage();
			return 1;
		}
		else
		{
			break;
		}
	}
	argc = wargc - i;
	if ( server )
	{
		return srv_run( socket, config );
	}
	if ( config != NULL )
	{
		// The server runs in another directory, so give it an absolute path.
		wchar_t *wc = util_to_wide( config ), *full;
		DWORD n = GetFullPathNameW( wc, 0, NULL, NULL ), r;

		// Ask for the size first: a path longer than MAX_PATH would leave a
		// fixed buffer unwritten while the call still reports success.
		if ( n > 0 )
		{
			full = util_malloc( ( (size_t)n + 1 ) * sizeof *full );
			r = GetFullPathNameW( wc, n + 1, full, NULL );
			if ( r > 0 && r <= n )
			{
				config = util_from_wide( full );
			}
			free( full );
		}
		free( wc );
	}
	rc = cli_main( socket, config, argc, argv + i );
	return rc;
}
