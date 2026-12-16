//  Description:
//
//		test_mouse.c -- attach to a wtmux server as a client and send it
//		mouse and key events, for tests/smoke4.sh and tests/smoke5.sh.
//
//		A real client forwards console input records; this one sends the
//		same PROTO_INPUT events from a script, so the mouse paths (select,
//		copy, right-click) and key-driven pastes can be tested without a
//		person at the console.  Output from the server is read and thrown
//		away so it never blocks.
//
//		  test_mouse <socket> <session> <step>...
//
//		  session: a name to attach to, "-" to send no command (what a
//		           plain "wtmux" sends) or "+" for "new-session"
//
//		  steps:  drag X0 Y0 X1 Y1   left button down, move, up
//		          slide X0 Y0 X1 Y1  the same, moving one cell at a time
//		          dclick X Y         double click
//		          rclick X Y         right button click
//		          key NAME           enter, esc, ctrl-b, or one character
//		          size COLS ROWS     the console window changed size
//		          wait MS            pause
//
//		Coordinates are client screen cells (0-based).  The client says it
//		is 100x30 and has a console.  Exit code 0 when every step was sent.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "proto.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define TM_COLS        100
#define TM_ROWS        30
#define TM_BTN_LEFT    0x0001u   // FROM_LEFT_1ST_BUTTON_PRESSED
#define TM_BTN_RIGHT   0x0002u   // RIGHTMOST_BUTTON_PRESSED
#define TM_MOVED       0x0001u   // MOUSE_MOVED
#define TM_STEP_MS     60        // between events, like a quick hand
#define TM_SLIDE_MS    10        // between moves of a slide: a mouse reports this often

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static HANDLE tm_pipe = INVALID_HANDLE_VALUE;
static HANDLE tm_attached;   // set once the server says ATTACH
static HANDLE tm_wevent;     // overlapped writes (main thread)
static DWORD  tm_step = TM_STEP_MS;  // pause after each mouse event

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static int tm_io( HANDLE ev, void *buf, DWORD len, int write );
static int tm_send( uint32_t type, const void *data, uint32_t len );
static DWORD WINAPI tm_reader( LPVOID arg );
static void tm_mouse( int x, int y, uint32_t buttons, uint32_t flags );
static int tm_key( const char *name );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Transfer exactly len bytes on the overlapped pipe.
  *
  * Overlapped, as in the real client: Windows serialises synchronous I/O
  * on one handle, so the reader thread's pending read would hold up every
  * write from the main thread.
  *
  * @param  ev Event owned by the calling thread.
  * @param  buf Data.
  * @param  len Byte count.
  * @param  write Non-zero to write, zero to read.
  * @retval 0 on success, -1 on error or end of file.
  */
static int tm_io( HANDLE ev, void *buf, DWORD len, int write )
{
	OVERLAPPED ov;
	char *p = buf;
	DWORD n;
	BOOL ok;

	while ( len > 0 )
	{
		memset( &ov, 0, sizeof ov );
		ov.hEvent = ev;
		ResetEvent( ev );
		ok = write ? WriteFile( tm_pipe, p, len, NULL, &ov ) : ReadFile( tm_pipe, p, len, NULL, &ov );
		if ( !ok && GetLastError() != ERROR_IO_PENDING )
		{
			return -1;
		}
		if ( !GetOverlappedResult( tm_pipe, &ov, &n, TRUE ) || n == 0 )
		{
			return -1;
		}
		p += n;
		len -= n;
	}
	return 0;
}

/**
  * @brief  Send one message.
  * @param  type PROTO_*.
  * @param  data Payload.
  * @param  len Payload length.
  * @retval 0 on success, -1 on failure.
  */
static int tm_send( uint32_t type, const void *data, uint32_t len )
{
	proto_header h;

	h.type = type;
	h.len = len;
	if ( tm_io( tm_wevent, &h, sizeof h, 1 ) != 0 )
	{
		return -1;
	}
	return len > 0 ? tm_io( tm_wevent, (void *)data, len, 1 ) : 0;
}

/**
  * @brief  Read and drop everything the server sends; note ATTACH.
  * @param  arg Unused.
  * @retval 0.
  */
static DWORD WINAPI tm_reader( LPVOID arg )
{
	static char buf[65536];
	HANDLE ev = CreateEventW( NULL, TRUE, FALSE, NULL );
	proto_header h;
	DWORD want;

	(void)arg;
	while ( tm_io( ev, &h, sizeof h, 0 ) == 0 )
	{
		if ( h.type == PROTO_ATTACH )
		{
			SetEvent( tm_attached );
		}
		while ( h.len > 0 )
		{
			want = h.len < sizeof buf ? h.len : (DWORD)sizeof buf;
			if ( tm_io( ev, buf, want, 0 ) != 0 )
			{
				return 0;
			}
			h.len -= want;
		}
	}
	return 0;
}

/**
  * @brief  Send one mouse event.
  * @param  x Column.
  * @param  y Row.
  * @param  buttons Buttons held after the event.
  * @param  flags TM_MOVED or 0.
  * @retval None.
  */
static void tm_mouse( int x, int y, uint32_t buttons, uint32_t flags )
{
	proto_event ev;

	memset( &ev, 0, sizeof ev );
	ev.type = PROTO_EV_MOUSE;
	ev.x = (int16_t)x;
	ev.y = (int16_t)y;
	ev.buttons = buttons;
	ev.flags = flags;
	tm_send( PROTO_INPUT, &ev, sizeof ev );
	Sleep( tm_step );
}

/**
  * @brief  Send one key press.
  * @param  name "enter", "esc", "ctrl-b", or a single character.
  * @retval 0 on success, -1 for an unknown name.
  */
static int tm_key( const char *name )
{
	proto_event ev;

	memset( &ev, 0, sizeof ev );
	ev.type = PROTO_EV_KEY;
	ev.down = 1;
	ev.repeat = 1;
	if ( strcmp( name, "enter" ) == 0 )
	{
		ev.vk = VK_RETURN;
		ev.ch = '\r';
	}
	else if ( strcmp( name, "esc" ) == 0 )
	{
		ev.vk = VK_ESCAPE;
		ev.ch = 0x1B;
	}
	else if ( strcmp( name, "ctrl-b" ) == 0 )
	{
		ev.vk = 'B';
		ev.ch = 0x02;
		ev.state = LEFT_CTRL_PRESSED;
	}
	else if ( strlen( name ) == 1 )
	{
		ev.vk = (uint16_t)( VkKeyScanA( name[0] ) & 0xFF );
		ev.ch = (uint16_t)(unsigned char)name[0];
	}
	else
	{
		return -1;
	}
	tm_send( PROTO_INPUT, &ev, sizeof ev );
	Sleep( TM_STEP_MS );
	return 0;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

int main( int argc, char **argv )
{
	wchar_t user[128], name[512];
	DWORD un = sizeof user / sizeof user[0];
	char cmd[256], idbuf[sizeof( proto_identify ) + 1];
	proto_identify id;
	int32_t sz[2];
	size_t n;
	int i, x, y, x1, y1, tries;

	if ( argc < 3 )
	{
		fprintf( stderr, "usage: test_mouse socket session step...\n" );
		return 2;
	}
	// The same name the server builds (srv_pipe_name).
	if ( !GetUserNameW( user, &un ) )
	{
		wcscpy( user, L"user" );
	}
	_snwprintf( name, sizeof name / sizeof name[0], L"\\\\.\\pipe\\wtmux-%ls-%hs", user, argv[1] );
	name[sizeof name / sizeof name[0] - 1] = 0;
	// Clients started together find the server's one waiting pipe taken
	// (ERROR_PIPE_BUSY); wait for the next, as wtmux's own client does.
	for ( tries = 0; tries < 50; tries++ )
	{
		tm_pipe = CreateFileW( name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
		                       FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL );
		if ( tm_pipe != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY )
		{
			break;
		}
		WaitNamedPipeW( name, 200 );
	}
	if ( tm_pipe == INVALID_HANDLE_VALUE )
	{
		fprintf( stderr, "test_mouse: cannot open the server pipe (error %lu)\n", (unsigned long)GetLastError() );
		return 1;
	}
	tm_attached = CreateEventW( NULL, TRUE, FALSE, NULL );
	tm_wevent = CreateEventW( NULL, TRUE, FALSE, NULL );
	CloseHandle( CreateThread( NULL, 0, tm_reader, NULL, 0, NULL ) );

	memset( &id, 0, sizeof id );
	id.version = PROTO_VERSION;
	id.cols = TM_COLS;
	id.rows = TM_ROWS;
	id.flags = PROTO_IDF_TTY;
	id.pane_id = -1;
	memcpy( idbuf, &id, sizeof id );
	idbuf[sizeof id] = '\0';  // empty cwd
	tm_send( PROTO_IDENTIFY, idbuf, sizeof idbuf );
	if ( strcmp( argv[2], "-" ) == 0 )
	{
		n = 0;  // no command at all, like a plain "wtmux"
	}
	else if ( strcmp( argv[2], "+" ) == 0 )
	{
		n = (size_t)snprintf( cmd, sizeof cmd, "new-session" ) + 1;
	}
	else
	{
		n = (size_t)snprintf( cmd, sizeof cmd, "attach-session%c-t%c%s", 0, 0, argv[2] ) + 1;
	}
	tm_send( PROTO_COMMAND, cmd, (uint32_t)n );
	if ( WaitForSingleObject( tm_attached, 5000 ) != WAIT_OBJECT_0 )
	{
		fprintf( stderr, "test_mouse: the server did not attach the client\n" );
		return 1;
	}
	Sleep( 300 );  // let the first frame go out

	for ( i = 3; i < argc; i++ )
	{
		if ( strcmp( argv[i], "drag" ) == 0 && i + 4 < argc )
		{
			x = atoi( argv[i + 1] );
			y = atoi( argv[i + 2] );
			tm_mouse( x, y, TM_BTN_LEFT, 0 );
			tm_mouse( atoi( argv[i + 3] ), atoi( argv[i + 4] ), TM_BTN_LEFT, TM_MOVED );
			tm_mouse( atoi( argv[i + 3] ), atoi( argv[i + 4] ), 0, 0 );
			i += 4;
		}
		else if ( strcmp( argv[i], "slide" ) == 0 && i + 4 < argc )
		{
			// Dragged by hand: the mouse passes every cell on the way.
			x = atoi( argv[i + 1] );
			y = atoi( argv[i + 2] );
			x1 = atoi( argv[i + 3] );
			y1 = atoi( argv[i + 4] );
			tm_mouse( x, y, TM_BTN_LEFT, 0 );
			tm_step = TM_SLIDE_MS;
			while ( x != x1 || y != y1 )
			{
				x += x < x1 ? 1 : x > x1 ? -1 : 0;
				y += y < y1 ? 1 : y > y1 ? -1 : 0;
				tm_mouse( x, y, TM_BTN_LEFT, TM_MOVED );
			}
			tm_step = TM_STEP_MS;
			tm_mouse( x, y, 0, 0 );
			i += 4;
		}
		else if ( strcmp( argv[i], "dclick" ) == 0 && i + 2 < argc )
		{
			x = atoi( argv[i + 1] );
			y = atoi( argv[i + 2] );
			tm_mouse( x, y, TM_BTN_LEFT, 0 );
			tm_mouse( x, y, 0, 0 );
			tm_mouse( x, y, TM_BTN_LEFT, 0 );
			tm_mouse( x, y, 0, 0 );
			i += 2;
		}
		else if ( strcmp( argv[i], "rclick" ) == 0 && i + 2 < argc )
		{
			x = atoi( argv[i + 1] );
			y = atoi( argv[i + 2] );
			tm_mouse( x, y, TM_BTN_RIGHT, 0 );
			tm_mouse( x, y, 0, 0 );
			i += 2;
		}
		else if ( strcmp( argv[i], "key" ) == 0 && i + 1 < argc && tm_key( argv[i + 1] ) == 0 )
		{
			i += 1;
		}
		else if ( strcmp( argv[i], "size" ) == 0 && i + 2 < argc )
		{
			// What a client sends while its console window is dragged.
			sz[0] = atoi( argv[i + 1] );
			sz[1] = atoi( argv[i + 2] );
			tm_send( PROTO_RESIZE, sz, sizeof sz );
			i += 2;
		}
		else if ( strcmp( argv[i], "wait" ) == 0 && i + 1 < argc )
		{
			Sleep( (DWORD)atoi( argv[i + 1] ) );
			i += 1;
		}
		else
		{
			fprintf( stderr, "test_mouse: bad step: %s\n", argv[i] );
			return 2;
		}
	}
	Sleep( 300 );
	CloseHandle( tm_pipe );  // the server sees the client go
	return 0;
}
