//  Description:
//
//		client.c -- the wtmux command-line client.
//
//		While attached, the client is deliberately dumb: it forwards raw
//		console input records and size changes to the server and writes the
//		server's VT output to the console.  All terminal logic lives in the
//		server, so a detached session keeps running with nothing lost.
//
//		Console set-up for attaching:
//		  - input: window and mouse events, no line editing, no echo, no
//		    Ctrl+C processing (Ctrl+C must reach the pane), and Quick Edit
//		    off so mouse clicks arrive as events instead of starting the
//		    console's own selection;
//		  - output: VT processing on, autowrap off (so drawing the bottom
//		    right cell never scrolls), and a screen of its own: in a console
//		    window, a screen buffer kept exactly the size of the window (the
//		    console then shows no scroll bars, which would otherwise cover
//		    the status line); in a pseudo console (Windows Terminal, VS Code)
//		    the alternate screen.
//		All of it is restored on exit, with what the window showed before.
//
//		Without a console (started from mintty, a pipe, or a service) the
//		client allocates one, so double-clicking wtmux.exe or running it
//		from MSYS2's terminal both open a working window.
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
#include "proto.h"
#include "util.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define CLI_CONNECT_MS  10000   // how long to wait for a freshly started server
#define CLI_POLL_MS     500     // console size polling while attached
#define CLI_RETRY       -1000   // cli_session: dropped before the first reply

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static HANDLE            cli_pipe = INVALID_HANDLE_VALUE;
static HANDLE            cli_revent;   // overlapped reads (main thread)
static HANDLE            cli_wevent;   // overlapped writes (under cli_wlock)
static HANDLE            cli_in = INVALID_HANDLE_VALUE;
static HANDLE            cli_out = INVALID_HANDLE_VALUE;
static HANDLE            cli_screen = INVALID_HANDLE_VALUE;  // own screen buffer while attached (console window)
static HANDLE            cli_main_out = INVALID_HANDLE_VALUE;  // the console's buffer, shown again on exit
static CRITICAL_SECTION  cli_wlock;
static DWORD             cli_in_mode, cli_out_mode;
static UINT              cli_out_cp;
static int               cli_attached;
static int               cli_cols, cli_rows;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static int cli_send( uint32_t type, const void *data, size_t len );
static int cli_pipe_io( HANDLE ev, void *buf, size_t len, int write );
static int cli_read_full( void *buf, size_t len );
static int cli_connect( const wchar_t *name );
static int cli_start_server( const char *socket, const char *config );
static int cli_reach( const wchar_t *name, const char *socket, const char *config, int argc, char **argv );
static void cli_send_request( int tty, int argc, char **argv );
static int cli_session( int tty, int can_retry );
static int cli_can_start( int argc, char **argv );
static int cli_needs_tty( int argc, char **argv );
static int cli_open_console( int allocate );
static void cli_console_size( int *cols, int *rows );
static void cli_write_console( const char *data, size_t len );
static void cli_write_std( DWORD which, const char *data, size_t len );
static void cli_enter_raw( void );
static void cli_leave_raw( void );
static DWORD WINAPI cli_input_main( LPVOID arg );
static BOOL WINAPI cli_ctrl_handler( DWORD type );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Send one protocol message to the server.
  * @param  type PROTO_* type.
  * @param  data Payload.
  * @param  len Payload length.
  * @retval 0 on success, -1 on failure.
  */
static int cli_send( uint32_t type, const void *data, size_t len )
{
	proto_header h;
	int rc;

	h.type = type;
	h.len = (uint32_t)len;
	EnterCriticalSection( &cli_wlock );
	rc = cli_pipe_io( cli_wevent, &h, sizeof h, 1 );
	if ( rc == 0 && len > 0 )
	{
		rc = cli_pipe_io( cli_wevent, (void *)data, len, 1 );
	}
	LeaveCriticalSection( &cli_wlock );
	return rc;
}

/**
  * @brief  Transfer exactly len bytes on the overlapped pipe.
  *
  * Overlapped I/O lets the input thread write while the main thread is
  * blocked reading; with a synchronous handle Windows would serialise them.
  *
  * @param  ev Event owned by the calling thread.
  * @param  buf Data.
  * @param  len Byte count.
  * @param  write Non-zero to write, zero to read.
  * @retval 0 on success, -1 on error or end of file.
  */
static int cli_pipe_io( HANDLE ev, void *buf, size_t len, int write )
{
	OVERLAPPED ov;
	char *p = buf;
	DWORD n;
	BOOL ok;

	while ( len > 0 )
	{
		memset( &ov, 0, sizeof ov );
		ov.hEvent = ev;
		ok = write ? WriteFile( cli_pipe, p, (DWORD)len, NULL, &ov )
		           : ReadFile( cli_pipe, p, (DWORD)len, NULL, &ov );
		if ( !ok && GetLastError() != ERROR_IO_PENDING )
		{
			return -1;
		}
		if ( !GetOverlappedResult( cli_pipe, &ov, &n, TRUE ) || n == 0 )
		{
			return -1;
		}
		p += n;
		len -= n;
	}
	return 0;
}

/**
  * @brief  Read exactly len bytes from the server.
  * @param  buf Destination.
  * @param  len Byte count.
  * @retval 0 on success, -1 if the connection closed.
  */
static int cli_read_full( void *buf, size_t len )
{
	return cli_pipe_io( cli_revent, buf, len, 0 );
}

/**
  * @brief  Try to connect to the server pipe once (waiting if it is busy).
  *
  * The pipe is opened at identification level only, so whoever created it
  * cannot act as this user, and its owner is checked before anything is
  * sent: a pipe created by another user is not wtmux's.
  *
  * @param  name Pipe name.
  * @retval 0 if connected, -1 if no server, -2 on another error, -3 if the
  *         pipe belongs to another user (or to an elevated server).
  */
static int cli_connect( const wchar_t *name )
{
	DWORD err;
	int tries;

	for ( tries = 0; tries < 50; tries++ )
	{
		cli_pipe = CreateFileW( name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
		                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL );
		if ( cli_pipe != INVALID_HANDLE_VALUE )
		{
			if ( !srv_pipe_owner_ok( cli_pipe ) )
			{
				CloseHandle( cli_pipe );
				cli_pipe = INVALID_HANDLE_VALUE;
				return -3;
			}
			return 0;
		}
		err = GetLastError();
		if ( err == ERROR_FILE_NOT_FOUND )
		{
			return -1;
		}
		if ( err == ERROR_ACCESS_DENIED )
		{
			return -3;
		}
		if ( err != ERROR_PIPE_BUSY )
		{
			return -2;
		}
		WaitNamedPipeW( name, 200 );
	}
	return -2;
}

/**
  * @brief  Start a detached server process.
  * @param  socket Socket name.
  * @param  config Config file, may be NULL.
  * @retval 0 on success, -1 on failure.
  */
static int cli_start_server( const char *socket, const char *config )
{
	wchar_t exe[MAX_PATH], dir[MAX_PATH], *cmd, *slash;
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	char *line, *uexe;
	DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_BREAKAWAY_FROM_JOB;
	BOOL ok;

	GetModuleFileNameW( NULL, exe, MAX_PATH );
	// Run the server from the exe's folder so it does not keep the caller's
	// current directory busy for as long as it lives.
	wcscpy( dir, exe );
	slash = wcsrchr( dir, L'\\' );
	if ( slash != NULL )
	{
		*slash = 0;
	}
	uexe = util_from_wide( exe );
	if ( config != NULL )
	{
		char *q = util_printf( "\"%s\"", config );

		line = util_printf( "\"%s\" -L \"%s\" -f %s --server", uexe, socket, q );
		free( q );
	}
	else
	{
		line = util_printf( "\"%s\" -L \"%s\" --server", uexe, socket );
	}
	free( uexe );
	cmd = util_to_wide( line );
	free( line );
	memset( &si, 0, sizeof si );
	si.cb = sizeof si;
	memset( &pi, 0, sizeof pi );
	ok = CreateProcessW( NULL, cmd, NULL, NULL, FALSE, flags, NULL, dir, &si, &pi );
	if ( !ok )
	{
		// A job without breakaway rights (some terminals) refuses the flag.
		flags &= ~(DWORD)CREATE_BREAKAWAY_FROM_JOB;
		ok = CreateProcessW( NULL, cmd, NULL, NULL, FALSE, flags, NULL, dir, &si, &pi );
	}
	free( cmd );
	if ( !ok )
	{
		return -1;
	}
	CloseHandle( pi.hThread );
	CloseHandle( pi.hProcess );
	return 0;
}

/**
  * @brief  Whether a command may start a server (tmux's start-server commands).
  * @param  argc Word count.
  * @param  argv Words.
  * @retval 1 if it may.
  */
static int cli_can_start( int argc, char **argv )
{
	static const char *names[] =
	{
		"new-session", "new", "start-server", "start", "restore-session", "restore"
	};
	size_t i;

	if ( argc == 0 )
	{
		return 1;
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( names ); i++ )
	{
		if ( strcmp( argv[0], names[i] ) == 0 )
		{
			return 1;
		}
	}
	return 0;
}

/**
  * @brief  Whether a command will attach and so needs a console.
  * @param  argc Word count.
  * @param  argv Words.
  * @retval 1 if it does.
  */
static int cli_needs_tty( int argc, char **argv )
{
	int i, j;

	if ( argc == 0 )
	{
		return 1;
	}
	if ( strcmp( argv[0], "new-session" ) != 0 && strcmp( argv[0], "new" ) != 0
	  && strcmp( argv[0], "attach-session" ) != 0 && strcmp( argv[0], "attach" ) != 0
	  && strcmp( argv[0], "a" ) != 0 )
	{
		return 0;
	}
	for ( i = 1; i < argc && strcmp( argv[i], ";" ) != 0; i++ )
	{
		if ( argv[i][0] != '-' || argv[i][1] == '\0' || strcmp( argv[i], "--" ) == 0 )
		{
			break;
		}
		for ( j = 1; argv[i][j] != '\0'; j++ )
		{
			if ( argv[i][j] == 'd' )
			{
				return 0;
			}
			// A flag with a value ends the group; the value may be the next word.
			if ( strchr( "ceFfnsStxy", argv[i][j] ) != NULL )
			{
				if ( argv[i][j + 1] == '\0' )
				{
					i++;
				}
				break;
			}
		}
	}
	return 1;
}

/**
  * @brief  Open the console input and output, creating a console if asked.
  * @param  allocate Create a console if the process has none.
  * @retval 1 if a console is available, 0 if not.
  */
static int cli_open_console( int allocate )
{
	DWORD mode;

	cli_in = CreateFileW( L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
	                      NULL, OPEN_EXISTING, 0, NULL );
	if ( cli_in == INVALID_HANDLE_VALUE || !GetConsoleMode( cli_in, &mode ) )
	{
		if ( cli_in != INVALID_HANDLE_VALUE )
		{
			CloseHandle( cli_in );
			cli_in = INVALID_HANDLE_VALUE;
		}
		if ( !allocate )
		{
			return 0;
		}
		FreeConsole();
		if ( !AllocConsole() )
		{
			return 0;
		}
		cli_in = CreateFileW( L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
		                      NULL, OPEN_EXISTING, 0, NULL );
		if ( cli_in == INVALID_HANDLE_VALUE )
		{
			return 0;
		}
	}
	cli_out = CreateFileW( L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
	                       NULL, OPEN_EXISTING, 0, NULL );
	return cli_out != INVALID_HANDLE_VALUE;
}

/**
  * @brief  Visible size of the console window.
  *
  * While wtmux draws on its own screen buffer (cli_screen), this also keeps
  * that buffer exactly the visible size: when the window is resized the
  * console can leave the buffer bigger, and shows scroll bars for it.
  *
  * @param  cols Receives the width.
  * @param  rows Receives the height.
  * @retval None.
  */
static void cli_console_size( int *cols, int *rows )
{
	CONSOLE_SCREEN_BUFFER_INFO csbi;
	SMALL_RECT view;
	COORD size;

	if ( cli_out != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo( cli_out, &csbi ) )
	{
		*cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
		*rows = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
		if ( cli_out == cli_screen && ( csbi.dwSize.X != *cols || csbi.dwSize.Y != *rows
		                             || csbi.srWindow.Left != 0 || csbi.srWindow.Top != 0 ) )
		{
			// The view first: the buffer cannot shrink under it.
			view.Left = 0;
			view.Top = 0;
			view.Right = (SHORT)( *cols - 1 );
			view.Bottom = (SHORT)( *rows - 1 );
			SetConsoleWindowInfo( cli_out, TRUE, &view );
			size.X = (SHORT)*cols;
			size.Y = (SHORT)*rows;
			SetConsoleScreenBufferSize( cli_out, size );
		}
		return;
	}
	*cols = 80;
	*rows = 24;
}

/**
  * @brief  Write UTF-8 to the console.
  * @param  data Bytes.
  * @param  len Length.
  * @retval None.
  */
static void cli_write_console( const char *data, size_t len )
{
	wchar_t *w;
	DWORD n;
	int wn;

	if ( len == 0 )
	{
		return;
	}
	wn = MultiByteToWideChar( CP_UTF8, 0, data, (int)len, NULL, 0 );
	if ( wn <= 0 )
	{
		return;
	}
	w = util_malloc( (size_t)wn * sizeof *w );
	MultiByteToWideChar( CP_UTF8, 0, data, (int)len, w, wn );
	WriteConsoleW( cli_out, w, (DWORD)wn, &n, NULL );
	free( w );
}

/**
  * @brief  Write UTF-8 text to stdout or stderr (console or redirected).
  * @param  which STD_OUTPUT_HANDLE or STD_ERROR_HANDLE.
  * @param  data Bytes.
  * @param  len Length.
  * @retval None.
  */
static void cli_write_std( DWORD which, const char *data, size_t len )
{
	HANDLE h = GetStdHandle( which );
	wchar_t *w;
	DWORD mode, n;
	int wn;

	if ( h == NULL || h == INVALID_HANDLE_VALUE || len == 0 )
	{
		return;
	}
	if ( GetConsoleMode( h, &mode ) )
	{
		wn = MultiByteToWideChar( CP_UTF8, 0, data, (int)len, NULL, 0 );
		w = util_malloc( (size_t)( wn > 0 ? wn : 1 ) * sizeof *w );
		MultiByteToWideChar( CP_UTF8, 0, data, (int)len, w, wn );
		WriteConsoleW( h, w, (DWORD)wn, &n, NULL );
		free( w );
		return;
	}
	WriteFile( h, data, (DWORD)len, &n, NULL );
}

/**
  * @brief  Switch the console into the mode needed while attached.
  * @retval None.
  */
static void cli_enter_raw( void )
{
	static const char alt[] = "\x1b[?1049h";
	static const char init[] = "\x1b[?7l\x1b[H\x1b[2J";
	HWND win = GetConsoleWindow();
	int cols, rows;

	GetConsoleMode( cli_in, &cli_in_mode );
	GetConsoleMode( cli_out, &cli_out_mode );
	cli_out_cp = GetConsoleOutputCP();
	SetConsoleMode( cli_in, ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS );
	// In a console window (a pseudo console's window is hidden), draw on a
	// screen buffer of our own: the alternate screen keeps the scroll bars of
	// the console's scrollback, and one can cover the status line.
	if ( win != NULL && IsWindowVisible( win ) )
	{
		cli_screen = CreateConsoleScreenBuffer( GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
		                                        NULL, CONSOLE_TEXTMODE_BUFFER, NULL );
		if ( cli_screen != INVALID_HANDLE_VALUE && SetConsoleActiveScreenBuffer( cli_screen ) )
		{
			cli_main_out = cli_out;
			cli_out = cli_screen;
			cli_console_size( &cols, &rows );  // fits the buffer to the window
		}
		else if ( cli_screen != INVALID_HANDLE_VALUE )
		{
			CloseHandle( cli_screen );
			cli_screen = INVALID_HANDLE_VALUE;
		}
	}
	SetConsoleMode( cli_out, ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING
	                         | DISABLE_NEWLINE_AUTO_RETURN );
	SetConsoleOutputCP( CP_UTF8 );
	SetConsoleCtrlHandler( cli_ctrl_handler, TRUE );
	if ( cli_screen == INVALID_HANDLE_VALUE )
	{
		cli_write_console( alt, sizeof alt - 1 );
	}
	cli_write_console( init, sizeof init - 1 );
	cli_attached = 1;
}

/**
  * @brief  Restore the console as it was before attaching.
  * @retval None.
  */
static void cli_leave_raw( void )
{
	static const char fini[] = "\x1b[0m\x1b[?7h\x1b[?25h\x1b[0 q";
	static const char alt[] = "\x1b[?1049l";
	HANDLE own = cli_screen;

	if ( !cli_attached )
	{
		return;
	}
	cli_write_console( fini, sizeof fini - 1 );
	if ( own != INVALID_HANDLE_VALUE )
	{
		// Back to the console's own buffer, as it was.
		cli_out = cli_main_out;
		cli_screen = INVALID_HANDLE_VALUE;
		SetConsoleActiveScreenBuffer( cli_out );
		CloseHandle( own );
	}
	else
	{
		cli_write_console( alt, sizeof alt - 1 );
	}
	SetConsoleMode( cli_in, cli_in_mode );
	SetConsoleMode( cli_out, cli_out_mode );
	SetConsoleOutputCP( cli_out_cp );
	cli_attached = 0;
}

/**
  * @brief  Ignore Ctrl+C / Ctrl+Break (the keys go to the panes instead),
  *         and tell the server when the window's close button is clicked.
  *
  * Windows ends the program a few seconds after the close button whatever
  * it does, so it cannot ask anything in the window; the server asks once
  * the window has gone whether to open it again at the next start.  Not
  * while Windows shuts down: then the windows all come back.
  *
  * @param  type Control event.
  * @retval TRUE for events handled here.
  */
static BOOL WINAPI cli_ctrl_handler( DWORD type )
{
	if ( type == CTRL_CLOSE_EVENT && cli_attached && !GetSystemMetrics( SM_SHUTTINGDOWN ) )
	{
		AllowSetForegroundWindow( ASFW_ANY );  // so the question comes up in front
		cli_send( PROTO_CLOSING, NULL, 0 );
	}
	return type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT;
}

/**
  * @brief  Input thread: forward console events and size changes.
  * @param  arg Unused.
  * @retval 0.
  */
static DWORD WINAPI cli_input_main( LPVOID arg )
{
	INPUT_RECORD rec[256];
	proto_event ev[256];
	int32_t size[2];
	DWORD n, i, k;
	int cols, rows;

	(void)arg;
	for ( ;; )
	{
		if ( WaitForSingleObject( cli_in, CLI_POLL_MS ) == WAIT_OBJECT_0 )
		{
			if ( !ReadConsoleInputW( cli_in, rec, UTIL_ARRAY_LEN( rec ), &n ) )
			{
				break;
			}
			for ( i = 0, k = 0; i < n; i++ )
			{
				memset( &ev[k], 0, sizeof ev[k] );
				if ( rec[i].EventType == KEY_EVENT )
				{
					const KEY_EVENT_RECORD *ke = &rec[i].Event.KeyEvent;

					ev[k].type = PROTO_EV_KEY;
					ev[k].vk = ke->wVirtualKeyCode;
					ev[k].scan = ke->wVirtualScanCode;
					ev[k].ch = (uint16_t)ke->uChar.UnicodeChar;
					ev[k].state = ke->dwControlKeyState;
					ev[k].down = (uint16_t)( ke->bKeyDown ? 1 : 0 );
					ev[k].repeat = ke->wRepeatCount;
					k++;
				}
				else if ( rec[i].EventType == MOUSE_EVENT )
				{
					const MOUSE_EVENT_RECORD *me = &rec[i].Event.MouseEvent;
					CONSOLE_SCREEN_BUFFER_INFO csbi;
					int top = 0, left = 0;

					// Conhost reports buffer coordinates; make them window-relative.
					if ( GetConsoleScreenBufferInfo( cli_out, &csbi ) )
					{
						top = csbi.srWindow.Top;
						left = csbi.srWindow.Left;
					}
					ev[k].type = PROTO_EV_MOUSE;
					ev[k].x = (int16_t)( me->dwMousePosition.X - left );
					ev[k].y = (int16_t)( me->dwMousePosition.Y - top );
					ev[k].buttons = me->dwButtonState;
					ev[k].flags = me->dwEventFlags;
					ev[k].state = me->dwControlKeyState;
					k++;
				}
				else if ( rec[i].EventType == FOCUS_EVENT )
				{
					ev[k].type = PROTO_EV_FOCUS;
					ev[k].down = (uint16_t)( rec[i].Event.FocusEvent.bSetFocus ? 1 : 0 );
					k++;
				}
			}
			if ( k > 0 && cli_send( PROTO_INPUT, ev, k * sizeof ev[0] ) != 0 )
			{
				break;
			}
		}
		// Size changes arrive as WINDOW_BUFFER_SIZE events in some hosts
		// only, so the size is simply checked every time round.
		cli_console_size( &cols, &rows );
		if ( cols != cli_cols || rows != cli_rows )
		{
			cli_cols = cols;
			cli_rows = rows;
			size[0] = cols;
			size[1] = rows;
			if ( cli_send( PROTO_RESIZE, size, sizeof size ) != 0 )
			{
				break;
			}
		}
	}
	return 0;
}

/**
  * @brief  Connect to the server, starting one if the command allows it.
  * @param  name Pipe name.
  * @param  socket Socket name.
  * @param  config Config file for a new server, may be NULL.
  * @param  argc Argument count.
  * @param  argv Arguments.
  * @retval 0 if connected (cli_pipe is open), 1 after printing why not.
  */
static int cli_reach( const wchar_t *name, const char *socket, const char *config, int argc, char **argv )
{
	uint64_t deadline;
	DWORD err;
	char *n8;
	int rc;

	rc = cli_connect( name );
	if ( rc == -1 && cli_can_start( argc, argv ) )
	{
		if ( cli_start_server( socket, config ) != 0 )
		{
			fprintf( stderr, "wtmux: cannot start the server\n" );
			return 1;
		}
		deadline = util_now_ms() + CLI_CONNECT_MS;
		while ( ( rc = cli_connect( name ) ) == -1 && util_now_ms() < deadline )
		{
			Sleep( 50 );
		}
	}
	if ( rc == 0 )
	{
		return 0;
	}
	err = GetLastError();
	n8 = util_from_wide( name );
	if ( rc == -1 )
	{
		fprintf( stderr, "no server running on %s\n", n8 );
	}
	else if ( rc == -3 )
	{
		fprintf( stderr, "%s belongs to another user or to an elevated wtmux; not connecting\n", n8 );
	}
	else
	{
		fprintf( stderr, "error connecting to %s (error %lu)\n", n8, (unsigned long)err );
	}
	free( n8 );
	return 1;
}

/**
  * @brief  Send the IDENTIFY and COMMAND messages that start a request.
  * @param  tty Whether the client has a console to attach.
  * @param  argc Argument count.
  * @param  argv Arguments.
  * @retval None.
  */
static void cli_send_request( int tty, int argc, char **argv )
{
	wchar_t cwd[MAX_PATH];
	proto_identify id;
	const char *env;
	util_buf b;
	char *ucwd;
	int i;

	memset( &id, 0, sizeof id );
	id.version = PROTO_VERSION;
	id.cols = cli_cols;
	id.rows = cli_rows;
	id.flags = tty ? PROTO_IDF_TTY : 0;
	env = getenv( "WTMUX_PANE" );
	id.pane_id = env != NULL && env[0] == '%' ? atoi( env + 1 ) : -1;
	util_buf_init( &b );
	util_buf_add( &b, &id, sizeof id );
	if ( GetCurrentDirectoryW( MAX_PATH, cwd ) == 0 )
	{
		cwd[0] = 0;
	}
	ucwd = util_from_wide( cwd );
	util_buf_add( &b, ucwd, strlen( ucwd ) + 1 );
	free( ucwd );
	cli_send( PROTO_IDENTIFY, b.data, b.len );
	util_buf_reset( &b );
	for ( i = 0; i < argc; i++ )
	{
		util_buf_add( &b, argv[i], strlen( argv[i] ) + 1 );
	}
	cli_send( PROTO_COMMAND, b.data != NULL ? b.data : "", b.len );
	util_buf_free( &b );
}

/**
  * @brief  Handle the server's messages until it tells the client to exit.
  * @param  tty Whether the client has a console to attach.
  * @param  can_retry Non-zero to report a connection that drops before the
  *         first message as CLI_RETRY instead of as an error.
  * @retval The exit code the server sent, 1 if the connection was lost, or
  *         CLI_RETRY.
  */
static int cli_session( int tty, int can_retry )
{
	proto_header h;
	char *data;
	int code, got = 0;

	for ( ;; )
	{
		if ( cli_read_full( &h, sizeof h ) != 0 || h.len > PROTO_MAX_PAYLOAD )
		{
			if ( !got && can_retry )
			{
				return CLI_RETRY;
			}
			cli_leave_raw();
			fprintf( stderr, "[lost server]\n" );
			return 1;
		}
		got = 1;
		data = util_malloc( (size_t)h.len + 1 );
		if ( cli_read_full( data, h.len ) != 0 )
		{
			free( data );
			cli_leave_raw();
			fprintf( stderr, "[lost server]\n" );
			return 1;
		}
		data[h.len] = '\0';
		switch ( h.type )
		{
			case PROTO_OUTPUT:
				if ( cli_attached )
				{
					cli_write_console( data, h.len );
				}
				break;

			case PROTO_PRINT:
				cli_write_std( STD_OUTPUT_HANDLE, data, h.len );
				break;

			case PROTO_ERROR:
				cli_write_std( STD_ERROR_HANDLE, data, h.len );
				break;

			case PROTO_ATTACH:
				if ( tty && !cli_attached )
				{
					cli_enter_raw();
					CloseHandle( CreateThread( NULL, 0, cli_input_main, NULL, 0, NULL ) );
				}
				break;

			case PROTO_EXIT:
				code = 0;
				if ( h.len >= sizeof( int32_t ) )
				{
					int32_t v;

					memcpy( &v, data, sizeof v );
					code = v;
				}
				cli_leave_raw();
				if ( h.len > sizeof( int32_t ) )
				{
					cli_write_std( STD_OUTPUT_HANDLE, data + sizeof( int32_t ), h.len - sizeof( int32_t ) );
					cli_write_std( STD_OUTPUT_HANDLE, "\n", 1 );
				}
				free( data );
				CloseHandle( cli_pipe );
				cli_pipe = INVALID_HANDLE_VALUE;
				return code;

			default:
				break;
		}
		free( data );
	}
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

int cli_main( const char *socket, const char *config, int argc, char **argv )
{
	wchar_t name[160];
	const char *env;
	int rc, tty = 0, attempt;

	InitializeCriticalSection( &cli_wlock );
	cli_revent = CreateEventW( NULL, TRUE, FALSE, NULL );
	cli_wevent = CreateEventW( NULL, TRUE, FALSE, NULL );
	if ( socket == NULL )
	{
		socket = "default";
	}
	srv_pipe_name( socket, name, UTIL_ARRAY_LEN( name ) );

	if ( cli_needs_tty( argc, argv ) )
	{
		env = getenv( "WTMUX" );
		if ( env != NULL && *env != '\0' )
		{
			fprintf( stderr, "sessions should be nested with care, unset $WTMUX to force\n" );
			return 1;
		}
	}

	// A connection that drops before the server has said anything reached
	// a server that was already exiting (kill-server, or its last session
	// just closed), so the command did not run: connect once more, which
	// starts a new server if the command allows it.
	for ( attempt = 0; ; attempt++ )
	{
		if ( cli_reach( name, socket, config, argc, argv ) != 0 )
		{
			return 1;
		}
		if ( attempt == 0 )
		{
			tty = cli_open_console( cli_needs_tty( argc, argv ) );
			if ( tty )
			{
				cli_console_size( &cli_cols, &cli_rows );
			}
			else
			{
				cli_cols = 80;
				cli_rows = 24;
			}
		}
		cli_send_request( tty, argc, argv );
		rc = cli_session( tty, attempt == 0 );
		if ( rc != CLI_RETRY )
		{
			return rc;
		}
		CloseHandle( cli_pipe );
		cli_pipe = INVALID_HANDLE_VALUE;
	}
}
