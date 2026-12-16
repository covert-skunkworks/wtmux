//  Description:
//
//		server.c -- the wtmux server: sessions, windows, panes, clients and
//		the main loop.
//
//		Threads:
//
//		  main       owns every session / window / pane / client; runs
//		             commands, feeds pane output to the terminal emulators,
//		             renders, saves
//		  listener   accepts pipe connections and queues them
//		  per client a reader (queues incoming messages) and a writer
//		             (drains the client's output queue)
//		  per pane   a pseudo console reader (see pty.c)
//
//		Everything a background thread produces goes through a locked queue
//		followed by SetEvent( srv_state.wake ); the main thread sleeps in
//		MsgWaitForMultipleObjects on that event (pumping window messages for
//		the clipboard and session-end windows).
//
//		Connections are reference counted (main + reader + writer) because
//		either side may notice a dead pipe first.
//
//		The server writes the save file whenever the session structure
//		changes (debounced) and periodically for directory changes, so an
//		abrupt end (reboot, crash) still leaves a recent save.  When Windows
//		announces logoff or shutdown, saving stops: the panes dying one by
//		one afterwards must not overwrite the last good save with an empty
//		one.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <tlhelp32.h>

#include "clip.h"
#include "cmd.h"
#include "copy.h"
#include "format.h"
#include "menu.h"
#include "options.h"
#include "render.h"
#include "shells.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define SRV_MSG_NEWCONN    1000     // queue entry: a new connection
#define SRV_MSG_REOPEN     1001     // queue entry: int32 session id, int32 reopen answer (srv_ask_reopen())
#define SRV_PIPE_BUF       65536
#define SRV_RENDER_MS      15       // minimum interval between frames
#define SRV_NAMES_MS       1000     // automatic-rename polling
#define SRV_SAVE_DELAY_MS  2000     // debounce after a structural change
#define SRV_START_GRACE_MS 15000    // a server that never had a session waits this long
#define SRV_EXIT_DRAIN_MS  150      // wait after a pane's process exits for its last output
#define SRV_CHAIN_MAX      16       // descendants followed below a pane's shell
#define SRV_PROMPT_QUIET   300      // restored pane: quiet this long after the prompt before typing
#define SRV_PROMPT_WAIT    10000    // ... but type anyway this long after the shell started
#define SRV_RESUME_KEEP    5000     // after typing, keep the saved command while the program starts
#define SRV_TYPE_SETTLE    1000     // restored pane: its size unchanged this long before typing
#define SRV_END_GRACE      3000     // disconnect-programs: time to quit on SIGTERM before being forced
#define SRV_OPENING_MS     15000    // a window being opened for a session keeps it from plain wtmux
#define SRV_RESIZE_MS      250      // a pane's program is given a new size at most this often (as tmux)
#define SRV_OUTQ_SOFT      ( 1u << 20 )   // client backlog above which frames are skipped
#define SRV_OUTQ_MAX       ( 256u << 20 ) // ... and above which the client is dropped

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

/** A pipe connection, shared by the main thread and the I/O threads. */
typedef struct srv_conn
{
	HANDLE            pipe;
	HANDLE            reader;
	HANDLE            writer;
	HANDLE            out_event;
	CRITICAL_SECTION  lock;
	util_buf          outq;
	volatile LONG     refs;
	volatile LONG     closing;
	volatile LONG     dead;
	int               client_id;
} srv_conn;

/** An entry of the inbound queue. */
typedef struct
{
	int        client_id;
	uint32_t   type;
	char      *data;
	uint32_t   len;
	srv_conn  *conn;   // SRV_MSG_NEWCONN only
} srv_msg;

/** A paste waiting for its y/n answer (see srv_pane_paste_ask). */
typedef struct
{
	int   pane_id;
	int   bracket;
	int   raw;
	char  text[];
} srv_paste_req;

/** A question for srv_ask_reopen(). */
typedef struct
{
	int      sess_id;
	wchar_t  text[256];
} srv_ask;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

wt_server srv_state;

static CRITICAL_SECTION srv_qlock;
static srv_msg         *srv_queue;
static int              srv_nqueue;
static int              srv_capqueue;
static FILE            *srv_debug_file;
static uint64_t         srv_next_status;
static uint64_t         srv_next_names;
static uint64_t         srv_next_exit;   // earliest pending pane exit, 0 = none
static HANDLE           srv_listener;    // listener thread, NULL once stopped
static HANDLE           srv_listen_stop; // manual-reset event: stop listening
static SECURITY_ATTRIBUTES srv_pipe_sa;  // owner-only access, see srv_pipe_security

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void srv_queue_push( int client_id, uint32_t type, char *data, uint32_t len, srv_conn *conn );
static int srv_pipe_io( HANDLE h, HANDLE ev, void *buf, size_t len, int write );
static int srv_read_full( HANDLE h, HANDLE ev, void *buf, size_t len );
static int srv_write_full( HANDLE h, HANDLE ev, const void *buf, size_t len );
static void srv_conn_release( srv_conn *cn );
static DWORD WINAPI srv_conn_reader( LPVOID arg );
static DWORD WINAPI srv_conn_writer( LPVOID arg );
static void *srv_token_info( TOKEN_INFORMATION_CLASS cls );
static wchar_t *srv_token_sid_string( TOKEN_INFORMATION_CLASS cls );
static void srv_pipe_security( void );
static HANDLE srv_create_pipe( int first );
static DWORD WINAPI srv_listener_main( LPVOID arg );
static LRESULT CALLBACK srv_wndproc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp );
static void srv_create_window( void );
static wt_client *srv_client_by_id( int id );
static void srv_client_new( srv_conn *cn );
static void srv_client_free( wt_client *c );
static void srv_reap_clients( void );
static void srv_paste_confirmed( wt_client *c, void *data );
static size_t srv_backlog( const wt_client *c );
static void srv_handle_msg( srv_msg *m );
static wt_session *srv_session_unshown( void );
static void srv_handle_command( wt_client *c, const char *data, uint32_t len );
static void srv_process_panes( void );
static void srv_pane_output( wt_pane *p );
static void srv_pane_exited( wt_pane *p, DWORD code );
static void srv_pane_free( wt_pane *p );
static void srv_window_unlink_pane( wt_window *w, wt_pane *p );
static char *srv_exe_base( const wchar_t *exe );
static int srv_in_list( const char *list, const char *word );
static void srv_update_resume( wt_pane *p, const wchar_t *shell, const wchar_t *exe, DWORD pid,
                               uint64_t created );
static void srv_update_names( void );
static uint64_t srv_type_resumes( uint64_t now );
static int srv_session_shown( const wt_session *s );
static int srv_window_open( void );
static uint64_t srv_disconnect_unwatched( uint64_t now );
static void srv_track_windows( void );
static DWORD WINAPI srv_ask_reopen( LPVOID arg );
static void srv_open_windows( const wt_session *here );
static uint64_t srv_pane_size_pty( wt_pane *p, uint64_t now );
static uint64_t srv_pty_sizes_due( uint64_t now );
static uint64_t srv_timers( uint64_t now );
static uint64_t srv_render( uint64_t now );
static int srv_dir_exists( const char *path );
static void srv_auto_restore( void );
static void srv_debug( const char *fmt, ... );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Write a line to the debug log (WTMUX_DEBUG_LOG), if enabled.
  * @param  fmt printf format.
  * @retval None.
  */
static void srv_debug( const char *fmt, ... )
{
	va_list ap;

	if ( srv_debug_file == NULL )
	{
		return;
	}
	va_start( ap, fmt );
	vfprintf( srv_debug_file, fmt, ap );
	va_end( ap );
	fputc( '\n', srv_debug_file );
	fflush( srv_debug_file );
}

/**
  * @brief  Append an entry to the inbound queue and wake the main thread.
  * @param  client_id Client the entry belongs to.
  * @param  type PROTO_* or SRV_MSG_NEWCONN.
  * @param  data Payload (ownership passes to the queue), may be NULL.
  * @param  len Payload length.
  * @param  conn New connection for SRV_MSG_NEWCONN.
  * @retval None.
  */
static void srv_queue_push( int client_id, uint32_t type, char *data, uint32_t len, srv_conn *conn )
{
	EnterCriticalSection( &srv_qlock );
	if ( srv_nqueue == srv_capqueue )
	{
		srv_capqueue = srv_capqueue ? srv_capqueue * 2 : 64;
		srv_queue = util_realloc( srv_queue, (size_t)srv_capqueue * sizeof *srv_queue );
	}
	srv_queue[srv_nqueue].client_id = client_id;
	srv_queue[srv_nqueue].type = type;
	srv_queue[srv_nqueue].data = data;
	srv_queue[srv_nqueue].len = len;
	srv_queue[srv_nqueue].conn = conn;
	srv_nqueue++;
	LeaveCriticalSection( &srv_qlock );
	SetEvent( srv_state.wake );
}

/**
  * @brief  Read or write exactly len bytes on an overlapped pipe handle.
  *
  * The pipe is opened for overlapped I/O because Windows serialises
  * synchronous I/O on one handle: a ReadFile pending in the reader thread
  * would block every WriteFile from the writer thread.
  *
  * @param  h Pipe (opened with FILE_FLAG_OVERLAPPED).
  * @param  ev Event owned by the calling thread.
  * @param  buf Data.
  * @param  len Bytes to transfer.
  * @param  write Non-zero to write, zero to read.
  * @retval 0 on success, -1 on error or end of file.
  */
static int srv_pipe_io( HANDLE h, HANDLE ev, void *buf, size_t len, int write )
{
	OVERLAPPED ov;
	char *p = buf;
	DWORD n, chunk;
	BOOL ok;

	while ( len > 0 )
	{
		memset( &ov, 0, sizeof ov );
		ov.hEvent = ev;
		chunk = (DWORD)( len > SRV_PIPE_BUF ? SRV_PIPE_BUF : len );
		ok = write ? WriteFile( h, p, chunk, NULL, &ov ) : ReadFile( h, p, chunk, NULL, &ov );
		if ( !ok && GetLastError() != ERROR_IO_PENDING )
		{
			return -1;
		}
		if ( !GetOverlappedResult( h, &ov, &n, TRUE ) || n == 0 )
		{
			return -1;
		}
		p += n;
		len -= n;
	}
	return 0;
}

/**
  * @brief  Read exactly len bytes from a pipe.
  * @param  h Pipe.
  * @param  ev Event owned by the calling thread.
  * @param  buf Destination.
  * @param  len Bytes to read.
  * @retval 0 on success, -1 on error or end of file.
  */
static int srv_read_full( HANDLE h, HANDLE ev, void *buf, size_t len )
{
	return srv_pipe_io( h, ev, buf, len, 0 );
}

/**
  * @brief  Write exactly len bytes to a pipe.
  * @param  h Pipe.
  * @param  ev Event owned by the calling thread.
  * @param  buf Data.
  * @param  len Bytes to write.
  * @retval 0 on success, -1 on error.
  */
static int srv_write_full( HANDLE h, HANDLE ev, const void *buf, size_t len )
{
	return srv_pipe_io( h, ev, (void *)buf, len, 1 );
}

/**
  * @brief  Drop one reference to a connection, freeing it with the last.
  * @param  cn Connection.
  * @retval None.
  */
static void srv_conn_release( srv_conn *cn )
{
	if ( InterlockedDecrement( &cn->refs ) != 0 )
	{
		return;
	}
	CloseHandle( cn->pipe );
	if ( cn->reader != NULL )
	{
		CloseHandle( cn->reader );
	}
	if ( cn->writer != NULL )
	{
		CloseHandle( cn->writer );
	}
	CloseHandle( cn->out_event );
	DeleteCriticalSection( &cn->lock );
	util_buf_free( &cn->outq );
	free( cn );
}

/**
  * @brief  Reader thread: queue every message from the client.
  * @param  arg Connection.
  * @retval 0.
  */
static DWORD WINAPI srv_conn_reader( LPVOID arg )
{
	srv_conn *cn = arg;
	HANDLE ev = CreateEventW( NULL, TRUE, FALSE, NULL );
	proto_header h;
	char *data;

	for ( ;; )
	{
		// Only the messages a client sends: other numbers are the server's
		// own queue entries (PROTO_GONE, SRV_MSG_NEWCONN) and would be taken
		// for them.
		if ( srv_read_full( cn->pipe, ev, &h, sizeof h ) != 0 || h.len > PROTO_MAX_PAYLOAD
		  || h.type < PROTO_IDENTIFY || h.type > PROTO_CLOSING )
		{
			break;
		}
		data = util_malloc( (size_t)h.len + 1 );
		if ( h.len > 0 && srv_read_full( cn->pipe, ev, data, h.len ) != 0 )
		{
			free( data );
			break;
		}
		data[h.len] = '\0';
		srv_queue_push( cn->client_id, h.type, data, h.len, NULL );
	}
	CloseHandle( ev );
	InterlockedExchange( &cn->dead, 1 );
	srv_queue_push( cn->client_id, PROTO_GONE, NULL, 0, NULL );
	SetEvent( cn->out_event );
	srv_conn_release( cn );
	return 0;
}

/**
  * @brief  Writer thread: send queued output until the connection closes.
  * @param  arg Connection.
  * @retval 0.
  */
static DWORD WINAPI srv_conn_writer( LPVOID arg )
{
	srv_conn *cn = arg;
	HANDLE ev = CreateEventW( NULL, TRUE, FALSE, NULL );
	util_buf take;
	int closing;

	for ( ;; )
	{
		WaitForSingleObject( cn->out_event, INFINITE );
		EnterCriticalSection( &cn->lock );
		take = cn->outq;
		util_buf_init( &cn->outq );
		closing = cn->closing;
		LeaveCriticalSection( &cn->lock );
		if ( take.len > 0 && !cn->dead && srv_write_full( cn->pipe, ev, take.data, take.len ) != 0 )
		{
			InterlockedExchange( &cn->dead, 1 );
		}
		util_buf_free( &take );
		if ( closing || cn->dead )
		{
			break;
		}
	}
	CloseHandle( ev );
	if ( !cn->dead )
	{
		FlushFileBuffers( cn->pipe );
	}
	// The client closes its end after EXIT; give it a moment, then cut it off.
	if ( WaitForSingleObject( cn->reader, 3000 ) == WAIT_TIMEOUT )
	{
		CancelIoEx( cn->pipe, NULL );
	}
	srv_conn_release( cn );
	return 0;
}

/**
  * @brief  Information about this process's token.
  * @param  cls TokenUser, TokenIntegrityLevel, ...
  * @retval Newly allocated buffer (free() it), or NULL.
  */
static void *srv_token_info( TOKEN_INFORMATION_CLASS cls )
{
	HANDLE tok;
	DWORD n = 0;
	void *buf = NULL;

	if ( !OpenProcessToken( GetCurrentProcess(), TOKEN_QUERY, &tok ) )
	{
		return NULL;
	}
	GetTokenInformation( tok, cls, NULL, 0, &n );
	if ( n > 0 )
	{
		buf = util_malloc( n );
		if ( !GetTokenInformation( tok, cls, buf, n, &n ) )
		{
			free( buf );
			buf = NULL;
		}
	}
	CloseHandle( tok );
	return buf;
}

/**
  * @brief  This process's user or integrity-level SID as a string.
  * @param  cls TokenUser or TokenIntegrityLevel.
  * @retval Newly allocated string (free() it), or NULL.
  */
static wchar_t *srv_token_sid_string( TOKEN_INFORMATION_CLASS cls )
{
	void *info = srv_token_info( cls );
	wchar_t *s = NULL, *copy = NULL;
	PSID sid;

	if ( info == NULL )
	{
		return NULL;
	}
	// TOKEN_USER and TOKEN_MANDATORY_LABEL both start with a SID_AND_ATTRIBUTES.
	sid = ( (SID_AND_ATTRIBUTES *)info )->Sid;
	if ( ConvertSidToStringSidW( sid, &s ) )
	{
		copy = util_malloc( ( wcslen( s ) + 1 ) * sizeof *copy );
		wcscpy( copy, s );
		LocalFree( s );
	}
	free( info );
	return copy;
}

/**
  * @brief  Build the pipe's security descriptor in srv_pipe_sa.
  *
  * Without one, Windows gives the pipe a default DACL that lets every user
  * on the machine open it for reading.  This one allows only the user who
  * runs the server (and SYSTEM), and labels the pipe with the server's
  * integrity level so a less trusted process of the same user (a sandboxed
  * one, or a normal console when the server runs elevated) cannot drive
  * it.  The owner is the user, which is what clients check before they
  * send anything (srv_pipe_owner_ok).
  *
  * If the descriptor cannot be built the pipe gets the default one; the
  * clients' owner check still protects them.
  *
  * @retval None.
  */
static void srv_pipe_security( void )
{
	wchar_t *user = srv_token_sid_string( TokenUser );
	wchar_t *level = srv_token_sid_string( TokenIntegrityLevel );
	wchar_t sddl[512];
	PSECURITY_DESCRIPTOR sd = NULL;

	memset( &srv_pipe_sa, 0, sizeof srv_pipe_sa );
	if ( user != NULL && level != NULL )
	{
		_snwprintf( sddl, UTIL_ARRAY_LEN( sddl ), L"O:%lsD:P(A;;GA;;;%ls)(A;;GA;;;SY)S:(ML;;NWNR;;;%ls)",
		            user, user, level );
		sddl[UTIL_ARRAY_LEN( sddl ) - 1] = 0;
		if ( ConvertStringSecurityDescriptorToSecurityDescriptorW( sddl, SDDL_REVISION_1, &sd, NULL ) )
		{
			srv_pipe_sa.nLength = sizeof srv_pipe_sa;
			srv_pipe_sa.lpSecurityDescriptor = sd;  // kept for the server's lifetime
			srv_pipe_sa.bInheritHandle = FALSE;
		}
	}
	if ( srv_pipe_sa.lpSecurityDescriptor == NULL )
	{
		srv_debug( "cannot build the pipe security descriptor (error %lu)", (unsigned long)GetLastError() );
	}
	free( user );
	free( level );
}

/**
  * @brief  Create one instance of the server pipe.
  * @param  first Non-zero for the first instance (fails if a server runs).
  * @retval Pipe handle, or INVALID_HANDLE_VALUE.
  */
static HANDLE srv_create_pipe( int first )
{
	return CreateNamedPipeW( srv_state.pipe_name,
	                         PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED
	                         | ( first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0 ),
	                         PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
	                         PIPE_UNLIMITED_INSTANCES, SRV_PIPE_BUF, SRV_PIPE_BUF, 0,
	                         srv_pipe_sa.lpSecurityDescriptor != NULL ? &srv_pipe_sa : NULL );
}

/**
  * @brief  Listener thread: accept connections and queue them.
  *
  * Runs until srv_listen_stop is set.  A client that connects just as the
  * server begins to exit is turned away with a closed pipe rather than
  * queued, because the exiting server would never answer it; the client
  * then retries and reaches (or starts) the next server.
  *
  * @param  arg The first pipe instance.
  * @retval 0.
  */
static DWORD WINAPI srv_listener_main( LPVOID arg )
{
	HANDLE pipe = (HANDLE)arg, ev = CreateEventW( NULL, TRUE, FALSE, NULL ), waits[2];
	OVERLAPPED ov;
	srv_conn *cn;
	DWORD n;
	BOOL ok;

	waits[0] = ev;
	waits[1] = srv_listen_stop;
	while ( pipe != INVALID_HANDLE_VALUE )
	{
		memset( &ov, 0, sizeof ov );
		ov.hEvent = ev;
		ok = ConnectNamedPipe( pipe, &ov );
		if ( !ok )
		{
			if ( GetLastError() == ERROR_PIPE_CONNECTED )
			{
				ok = TRUE;
			}
			else if ( GetLastError() == ERROR_IO_PENDING )
			{
				if ( WaitForMultipleObjects( 2, waits, FALSE, INFINITE ) != WAIT_OBJECT_0 )
				{
					CancelIoEx( pipe, &ov );
				}
				ok = GetOverlappedResult( pipe, &ov, &n, TRUE );
			}
		}
		if ( ok && WaitForSingleObject( srv_listen_stop, 0 ) == WAIT_OBJECT_0 )
		{
			ok = FALSE;
		}
		if ( ok )
		{
			cn = util_calloc( 1, sizeof *cn );
			cn->pipe = pipe;
			cn->out_event = CreateEventW( NULL, FALSE, FALSE, NULL );
			InitializeCriticalSection( &cn->lock );
			util_buf_init( &cn->outq );
			cn->refs = 3;
			srv_queue_push( 0, SRV_MSG_NEWCONN, NULL, 0, cn );
		}
		else
		{
			CloseHandle( pipe );
		}
		pipe = INVALID_HANDLE_VALUE;
		while ( WaitForSingleObject( srv_listen_stop, 0 ) != WAIT_OBJECT_0 )
		{
			pipe = srv_create_pipe( 0 );
			if ( pipe != INVALID_HANDLE_VALUE )
			{
				break;
			}
			WaitForSingleObject( srv_listen_stop, 200 );
		}
	}
	CloseHandle( ev );
	return 0;
}

/**
  * @brief  Window procedure of the hidden server window.
  *
  * Its only job is noticing logoff / shutdown so saving stops before the
  * panes are killed.
  *
  * @param  hwnd Window.
  * @param  msg Message.
  * @param  wp WPARAM.
  * @param  lp LPARAM.
  * @retval Message result.
  */
static LRESULT CALLBACK srv_wndproc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
	if ( msg == WM_QUERYENDSESSION )
	{
		srv_state.ending = 1;
		return TRUE;
	}
	if ( msg == WM_ENDSESSION && wp )
	{
		srv_state.ending = 1;
		return 0;
	}
	return DefWindowProcW( hwnd, msg, wp, lp );
}

/**
  * @brief  Create the hidden top-level window that receives session-end messages.
  * @retval None.
  */
static void srv_create_window( void )
{
	WNDCLASSW wc;

	memset( &wc, 0, sizeof wc );
	wc.lpfnWndProc = srv_wndproc;
	wc.hInstance = GetModuleHandleW( NULL );
	wc.lpszClassName = L"wtmux-server";
	RegisterClassW( &wc );
	CreateWindowExW( 0, L"wtmux-server", L"wtmux server", 0, 0, 0, 0, 0,
	                 NULL, NULL, wc.hInstance, NULL );
}

/**
  * @brief  Find a client by id.
  * @param  id Client id.
  * @retval Client, or NULL.
  */
static wt_client *srv_client_by_id( int id )
{
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		if ( srv_state.clients[i]->id == id )
		{
			return srv_state.clients[i];
		}
	}
	return NULL;
}

/**
  * @brief  Create a client for a new connection and start its I/O threads.
  * @param  cn Connection.
  * @retval None.
  */
static void srv_client_new( srv_conn *cn )
{
	wt_client *c = util_calloc( 1, sizeof *c );

	c->id = ++srv_state.next_client_id;
	snprintf( c->name, sizeof c->name, "client-%d", c->id );
	c->conn = cn;
	c->created = time( NULL );
	c->env_pane = -1;
	c->sx = 80;
	c->sy = 24;
	cn->client_id = c->id;
	srv_state.clients = util_realloc( srv_state.clients,
	                                  (size_t)( srv_state.nclients + 1 ) * sizeof *srv_state.clients );
	srv_state.clients[srv_state.nclients++] = c;
	cn->reader = CreateThread( NULL, 0, srv_conn_reader, cn, 0, NULL );
	cn->writer = CreateThread( NULL, 0, srv_conn_writer, cn, 0, NULL );
	srv_debug( "client %d connected", c->id );
}

/**
  * @brief  Close a client's connection and free it (already unlinked).
  * @param  c Client.
  * @retval None.
  */
static void srv_client_free( wt_client *c )
{
	srv_conn *cn = c->conn;

	EnterCriticalSection( &cn->lock );
	cn->closing = 1;
	LeaveCriticalSection( &cn->lock );
	SetEvent( cn->out_event );
	srv_conn_release( cn );
	menu_free( c->overlay );
	free( c->message );
	free( c->frame );
	free( c );
}

/**
  * @brief  Remove clients marked gone.
  * @retval None.
  */
static void srv_reap_clients( void )
{
	wt_session *s;
	wt_client *c;
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( !( c->flags & WT_CF_GONE ) )
		{
			continue;
		}
		s = ( c->flags & WT_CF_ATTACHED ) ? c->sess : NULL;
		if ( s != NULL && ( c->flags & WT_CF_CLOSING ) && s->reopen && !srv_state.ending
		  && !GetSystemMetrics( SM_SHUTTINGDOWN ) )
		{
			srv_ask *q = util_calloc( 1, sizeof *q );
			wchar_t *wname = util_to_wide( s->name );

			srv_debug( "session %s: window closed with its close button, asking", s->name );
			q->sess_id = s->id;
			_snwprintf( q->text, UTIL_ARRAY_LEN( q->text ) - 1,
			            L"Open this window again the next time wtmux starts?\n\nSession: %ls", wname );
			free( wname );
			CloseHandle( CreateThread( NULL, 0, srv_ask_reopen, q, 0, NULL ) );
		}
		memmove( &srv_state.clients[i], &srv_state.clients[i + 1],
		         (size_t)( srv_state.nclients - i - 1 ) * sizeof *srv_state.clients );
		srv_state.nclients--;
		i--;
		srv_debug( "client %d removed", c->id );
		srv_client_free( c );
		if ( s != NULL )
		{
			srv_session_resize( s );
			if ( opt_flag( "destroy-unattached" ) )
			{
				int j, attached = 0;

				for ( j = 0; j < srv_state.nclients; j++ )
				{
					if ( srv_state.clients[j]->sess == s && ( srv_state.clients[j]->flags & WT_CF_ATTACHED ) )
					{
						attached = 1;
					}
				}
				if ( !attached )
				{
					srv_session_destroy( s );
				}
			}
		}
	}
}

/**
  * @brief  Whether a window (an attached client) shows a session.
  * @param  s The session.
  * @retval 1 if one does.
  */
static int srv_session_shown( const wt_session *s )
{
	wt_client *c;
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( c->sess == s && ( c->flags & WT_CF_ATTACHED ) && !( c->flags & WT_CF_GONE ) )
		{
			return 1;
		}
	}
	return 0;
}

/**
  * @brief  Whether any wtmux window is open (any client attached).
  * @retval 1 if one is.
  */
static int srv_window_open( void )
{
	wt_client *c;
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( ( c->flags & WT_CF_ATTACHED ) && !( c->flags & WT_CF_GONE ) )
		{
			return 1;
		}
	}
	return 0;
}

/**
  * @brief  End the disconnect-programs (ssh) running in shells while no
  *         wtmux window is open.
  *
  * Closing the console window only detaches, so without this an ssh login
  * would stay open, unattended, for as long as the server runs.  The pane
  * keeps its shell.  A program that is also in restore-programs is kept as
  * if restored, so it is typed in again once a window shows its session
  * (srv_type_resumes()) and reconnects with the user there.
  *
  * An MSYS2 / Cygwin program (the ssh of MSYS2 and Git Bash) is asked to
  * quit with SIGTERM, so it puts the terminal back the way it found it;
  * ended any other way it leaves echo off, and the shell then shows nothing
  * that is typed.  It is forced after SRV_END_GRACE if it is still running.
  * A native program (Windows' own ssh) is forced at once: cmd and
  * PowerShell reset the console for their prompt themselves.
  *
  * @param  now util_now_ms().
  * @retval Time of the next forced end due, or 0 if none.
  */
static uint64_t srv_disconnect_unwatched( uint64_t now )
{
	uint64_t next = 0;
	wt_window *w;
	wt_pane *p;
	int i, j, k, rc, open = srv_window_open();

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		for ( j = 0; j < srv_state.sessions[i]->nwins; j++ )
		{
			w = srv_state.sessions[i]->wins[j];
			for ( k = 0; k < w->npanes; k++ )
			{
				p = w->panes[k];
				if ( p->resume_end_at != 0 )
				{
					if ( now < p->resume_end_at )
					{
						next = next == 0 || p->resume_end_at < next ? p->resume_end_at : next;
						continue;
					}
					// Still there after the grace (or never signalled): force it,
					// if it is still that process.
					rc = pty_terminate( p->resume_pid, p->resume_created );
					srv_debug( "pane %%%d: forcing pid %lu: %d", p->id, (unsigned long)p->resume_pid, rc );
					p->resume_end_at = 0;
					p->resume_pid = 0;
					p->resume_created = 0;
					continue;
				}
				if ( open || srv_state.ending || p->resume == NULL || p->resume_type != NULL || p->resume_pid == 0
				  || !srv_resume_in( p->resume, "disconnect-programs" ) )
				{
					continue;
				}
				rc = pty_signal_term( p->resume_pid, p->resume_created );
				srv_debug( "pane %%%d: no window open, ending pid %lu (%s): %s", p->id,
				           (unsigned long)p->resume_pid, p->resume,
				           rc == 0 ? "SIGTERM" : rc == -1 ? "native, forcing" : "gone" );
				if ( rc == -2 )
				{
					p->resume_pid = 0;  // already gone; the next scan notices
					p->resume_created = 0;
					continue;
				}
				p->resume_end_at = rc == 0 ? now + SRV_END_GRACE : now;
				next = next == 0 || p->resume_end_at < next ? p->resume_end_at : next;
				// From here it counts as ended: keep the command to type in
				// again, so the scan does not forget it while it exits.
				if ( srv_resume_in( p->resume, "restore-programs" ) )
				{
					p->resume_type = util_strdup( p->resume );
				}
				else
				{
					free( p->resume );
					p->resume = NULL;
					srv_changed();
				}
			}
		}
	}
	return next;
}

/**
  * @brief  Give a pane's pseudo console the pane's size, at most once per
  *         SRV_RESIZE_MS.
  *
  * Each new size is a resize signal (SIGWINCH) for the program, and dragging
  * a border with the mouse makes a new size for every column it crosses.
  * Under MSYS2, ssh has been seen to quit with "poll: No error" while panes
  * were dragged: the runtime failed a wait the signal interrupted.  Fewer
  * signals give that fewer chances, and the program fewer redraws.  As in
  * tmux, the first size after a quiet spell is given at once and the last
  * one always arrives; the terminal emulator follows the pane at once.
  *
  * @param  p The pane.
  * @param  now util_now_ms().
  * @retval When the waiting size is due, or 0 if none waits.
  */
static uint64_t srv_pane_size_pty( wt_pane *p, uint64_t now )
{
	if ( p->pty == NULL || ( p->sx == p->pty_sx && p->sy == p->pty_sy ) )
	{
		p->pty_size_due = 0;
		return 0;
	}
	if ( now < p->pty_sized_at + SRV_RESIZE_MS )
	{
		p->pty_size_due = p->pty_sized_at + SRV_RESIZE_MS;
		return p->pty_size_due;
	}
	pty_resize( p->pty, p->sx, p->sy );
	p->pty_sx = p->sx;
	p->pty_sy = p->sy;
	p->pty_sized_at = now;
	p->pty_size_due = 0;
	return 0;
}

/**
  * @brief  Give the pseudo consoles the sizes that were held back.
  * @param  now util_now_ms().
  * @retval When the next held-back size is due, or 0 if none waits.
  */
static uint64_t srv_pty_sizes_due( uint64_t now )
{
	uint64_t next = 0, t;
	wt_window *w;
	wt_pane *p;
	int i, j, k;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		for ( j = 0; j < srv_state.sessions[i]->nwins; j++ )
		{
			w = srv_state.sessions[i]->wins[j];
			for ( k = 0; k < w->npanes; k++ )
			{
				p = w->panes[k];
				if ( p->pty_size_due == 0 )
				{
					continue;
				}
				t = now >= p->pty_size_due ? srv_pane_size_pty( p, now ) : p->pty_size_due;
				next = t != 0 && ( next == 0 || t < next ) ? t : next;
			}
		}
	}
	return next;
}

/**
  * @brief  Keep track of the sessions whose windows open at the next start.
  *
  * A session a window shows is marked to reopen, and stays marked when the
  * window closes: closing wtmux windows (or Windows shutting down) keeps
  * them for next time.  It is unmarked when its window moves on to another
  * session (switch-client, prefix s), when the window is closed with
  * prefix Q (detach-client -F), or when the user answers No after closing
  * it with the close button (srv_ask_reopen()).
  *
  * @retval None.
  */
static void srv_track_windows( void )
{
	wt_session *s;
	int i;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		if ( srv_session_shown( s ) )
		{
			if ( !s->was_shown && !s->reopen )
			{
				s->reopen = 1;
				srv_changed();
			}
			s->was_shown = 1;
			s->switched = 0;
			s->opening_until = 0;
			continue;
		}
		if ( s->was_shown )
		{
			s->was_shown = 0;
			if ( s->switched && s->reopen && !srv_state.ending )
			{
				srv_debug( "session %s: its window moved to another session, not reopened", s->name );
				s->reopen = 0;
				srv_changed();
			}
		}
		s->switched = 0;
	}
}

/**
  * @brief  Ask, in a message box, whether a window closed with its close
  *         button should open again at the next start.
  *
  * Windows gives a console program no time to ask in the window itself,
  * so the server asks once the window has gone, from a thread of its own;
  * the answer comes back through the queue (SRV_MSG_REOPEN).
  *
  * @param  arg A srv_ask, freed here.
  * @retval 0.
  */
static DWORD WINAPI srv_ask_reopen( LPVOID arg )
{
	srv_ask *q = arg;
	int32_t *v = util_malloc( 2 * sizeof *v );
	int r;

	r = MessageBoxW( NULL, q->text, L"wtmux", MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND | MB_TOPMOST );
	v[0] = q->sess_id;
	v[1] = r == IDNO ? 0 : 1;
	srv_queue_push( 0, SRV_MSG_REOPEN, (char *)v, (uint32_t)( 2 * sizeof *v ), NULL );
	free( q );
	return 0;
}

/**
  * @brief  Open a console window for each session to reopen that none
  *         shows, when the first wtmux window opens.
  *
  * Each runs this program's "attach -t $id" in a new console, so the
  * windows open at the last start all come back from one "wtmux".
  *
  * @param  here The session the first window shows.
  * @retval None.
  */
static void srv_open_windows( const wt_session *here )
{
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	wchar_t exe[MAX_PATH], *wline;
	wt_session *s;
	char *uexe, *line;
	uint64_t now = util_now_ms();
	int i;

	if ( !opt_flag( "reopen-windows" ) || strchr( srv_state.socket, '"' ) != NULL
	  || GetModuleFileNameW( NULL, exe, MAX_PATH ) == 0 )
	{
		return;
	}
	uexe = util_from_wide( exe );
	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		if ( s == here || !s->reopen || srv_session_shown( s ) || s->opening_until > now )
		{
			continue;
		}
		line = util_printf( "\"%s\" -L \"%s\" attach -t $%d", uexe, srv_state.socket, s->id );
		wline = util_to_wide( line );
		memset( &si, 0, sizeof si );
		si.cb = sizeof si;
		if ( CreateProcessW( NULL, wline, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &pi ) )
		{
			CloseHandle( pi.hThread );
			CloseHandle( pi.hProcess );
			s->opening_until = now + SRV_OPENING_MS;  // not for a plain "wtmux" meanwhile
			srv_debug( "session %s: opening its window", s->name );
		}
		free( wline );
		free( line );
	}
	free( uexe );
}

/**
  * @brief  The session a plain "wtmux" opens.
  *
  * The most recently used session to reopen that no client is showing:
  * those that had a window when the windows were last closed
  * (srv_track_windows()), and sessions no window has shown yet.  After a
  * restore the session in use when the sessions were saved comes first
  * (save_restore() makes it the most recent).
  *
  * With none of those and no wtmux window open, the most recently used
  * session of all: starting wtmux must never hide the running sessions
  * behind a new, empty one (a save from an older version marks none).
  *
  * @retval The session, or NULL to start a new one.
  */
static wt_session *srv_session_unshown( void )
{
	wt_session *best = NULL, *s;
	uint64_t now = util_now_ms();
	int i;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		if ( s->reopen && !srv_session_shown( s ) && s->opening_until <= now
		  && ( best == NULL || s->active_seq > best->active_seq ) )
		{
			best = s;
		}
	}
	if ( best == NULL && !srv_window_open() )
	{
		best = srv_session_best();
	}
	return best;
}

/**
  * @brief  Run the commands a client sent.
  *
  * A plain "wtmux" (no command) opens again a session that had a window
  * when the windows were closed (srv_session_unshown()), rather than
  * starting a new one as tmux does: closing the console window only
  * detaches, so starting wtmux again should show the same panes.  It starts
  * a new session when there is none left to reopen; "wtmux new" always
  * starts one.
  *
  * @param  c Client.
  * @param  data argv as consecutive NUL-terminated strings.
  * @param  len Payload length.
  * @retval None.
  */
static void srv_handle_command( wt_client *c, const char *data, uint32_t len )
{
	char **argv = NULL, target[16], *attach[3];
	wt_session *s;
	cmd_list list;
	cmd_ctx ctx;
	uint32_t i = 0;
	int argc = 0, first;

	while ( i < len )
	{
		argv = util_realloc( argv, (size_t)( argc + 1 ) * sizeof *argv );
		argv[argc++] = (char *)data + i;
		i += (uint32_t)strlen( data + i ) + 1;
	}
	cmd_ctx_init( &ctx, c, CMD_CTX_CLI );
	s = argc == 0 && ( c->flags & WT_CF_TTY ) ? srv_session_unshown() : NULL;
	if ( s != NULL )
	{
		first = !srv_window_open();
		// By id: names are free text, ids cannot be mistaken for anything.
		snprintf( target, sizeof target, "$%d", s->id );
		attach[0] = "attach-session";
		attach[1] = "-t";
		attach[2] = target;
		cmd_from_argv( 3, attach, &list );
		cmd_run_list( &ctx, &list );
		cmd_list_free( &list );
		if ( first && srv_session_shown( s ) )
		{
			srv_open_windows( s );  // and the other windows open last time
		}
	}
	else if ( argc == 0 )
	{
		cmd_run_string( &ctx, "new-session" );
	}
	else
	{
		cmd_from_argv( argc, argv, &list );
		cmd_run_list( &ctx, &list );
		cmd_list_free( &list );
	}
	free( argv );
	cmd_ctx_finish( &ctx );
	if ( !( c->flags & ( WT_CF_ATTACHED | WT_CF_GONE ) ) )
	{
		srv_client_exit( c, ctx.errors > 0 ? 1 : 0, NULL );
	}
	cmd_ctx_free( &ctx );
}

/**
  * @brief  Handle one inbound queue entry.
  * @param  m Entry (its data is freed by the caller).
  * @retval None.
  */
static void srv_handle_msg( srv_msg *m )
{
	const proto_identify *id;
	wt_session *s;
	wt_client *c;
	int32_t sz[2];

	if ( m->type == SRV_MSG_NEWCONN )
	{
		srv_client_new( m->conn );
		return;
	}
	if ( m->type == SRV_MSG_REOPEN )
	{
		if ( m->len < sizeof sz )
		{
			return;
		}
		memcpy( sz, m->data, sizeof sz );
		s = srv_session_by_id( sz[0] );
		// Opened again meanwhile: that window decides now.
		if ( s != NULL && sz[1] == 0 && s->reopen && !srv_session_shown( s ) )
		{
			srv_debug( "session %s: not reopened, as answered", s->name );
			s->reopen = 0;
			srv_changed();
		}
		return;
	}
	c = srv_client_by_id( m->client_id );
	if ( c == NULL )
	{
		return;
	}
	switch ( m->type )
	{
		case PROTO_IDENTIFY:
			if ( m->len >= sizeof *id )
			{
				id = (const proto_identify *)(const void *)m->data;
				c->sx = id->cols > 0 ? UTIL_MIN( id->cols, WT_MAX_COLS ) : 80;
				c->sy = id->rows > 0 ? UTIL_MIN( id->rows, WT_MAX_ROWS ) : 24;
				if ( id->flags & PROTO_IDF_TTY )
				{
					c->flags |= WT_CF_TTY;
				}
				c->env_pane = id->pane_id;
				util_strlcpy( c->cwd, m->data + sizeof *id, sizeof c->cwd );
			}
			break;

		case PROTO_COMMAND:
			if ( !( c->flags & WT_CF_GONE ) )
			{
				srv_handle_command( c, m->data, m->len );
			}
			break;

		case PROTO_INPUT:
			if ( ( c->flags & WT_CF_ATTACHED ) && !( c->flags & WT_CF_GONE ) )
			{
				inp_events( c, (const proto_event *)(const void *)m->data, (int)( m->len / sizeof( proto_event ) ) );
			}
			break;

		case PROTO_CLOSING:
			srv_debug( "client %d: close button", c->id );
			c->flags |= WT_CF_CLOSING;
			break;

		case PROTO_RESIZE:
			if ( m->len >= sizeof sz )
			{
				memcpy( sz, m->data, sizeof sz );
				sz[0] = UTIL_MIN( sz[0], WT_MAX_COLS );
				sz[1] = UTIL_MIN( sz[1], WT_MAX_ROWS );
				if ( sz[0] > 0 && sz[1] > 0 && ( sz[0] != c->sx || sz[1] != c->sy ) )
				{
					c->sx = sz[0];
					c->sy = sz[1];
					if ( c->flags & WT_CF_ATTACHED )
					{
						srv_session_resize( c->sess );
						srv_redraw_client( c );
					}
				}
			}
			break;

		case PROTO_GONE:
			c->flags |= WT_CF_GONE;
			break;

		default:
			break;
	}
}

/**
  * @brief  Check whether a directory exists.
  * @param  path UTF-8 path.
  * @retval 1 if it exists.
  */
static int srv_dir_exists( const char *path )
{
	wchar_t *w;
	DWORD a;

	if ( path == NULL || *path == '\0' )
	{
		return 0;
	}
	w = util_to_wide( path );
	a = GetFileAttributesW( w );
	free( w );
	return a != INVALID_FILE_ATTRIBUTES && ( a & FILE_ATTRIBUTE_DIRECTORY ) != 0;
}

/**
  * @brief  Bring back the saved sessions when the server starts.
  *
  * No save file is the normal fresh start.  A save that is there but cannot
  * be read is reported like a config error, on the first attach, so it does
  * not just look like the sessions were forgotten.
  *
  * @retval None.
  */
static void srv_auto_restore( void )
{
	char path[WT_PATH_MAX], *err = NULL, *line;
	wchar_t *w;
	DWORD a;
	int n;

	save_path( path, sizeof path );
	n = save_restore( path, NULL, &err );
	if ( n > 0 )
	{
		srv_state.had_session = 1;
		srv_log( "restored sessions from %s", path );
	}
	else if ( n < 0 )
	{
		w = util_to_wide( path );
		a = GetFileAttributesW( w );
		free( w );
		if ( a != INVALID_FILE_ATTRIBUTES )
		{
			line = util_printf( "cannot restore the saved sessions: %s", err != NULL ? err : path );
			srv_state.cfg_errors = util_realloc( srv_state.cfg_errors,
			                                     (size_t)( srv_state.ncfg_errors + 1 ) * sizeof( char * ) );
			srv_state.cfg_errors[srv_state.ncfg_errors++] = line;
			srv_log( "%s", line );
		}
	}
	free( err );
}

/**
  * @brief  React to new output in a pane: replies, clipboard, bells, redraw.
  * @param  p Pane whose terminal just received output.
  * @retval None.
  */
static void srv_pane_output( wt_pane *p )
{
	vt_term *t = p->term;
	wt_window *w = p->win;
	wt_session *s = w->sess;
	int i;

	if ( t->reply.len > 0 )
	{
		srv_pane_write( p, t->reply.data, t->reply.len );
		util_buf_reset( &t->reply );
	}
	if ( t->clip_pending )
	{
		if ( strcmp( opt_str( "set-clipboard" ), "on" ) == 0 && t->clip.data != NULL )
		{
			srv_buffer_push( t->clip.data, 1 );
		}
		util_buf_reset( &t->clip );
		t->clip_pending = 0;
	}
	if ( t->title_changed )
	{
		t->title_changed = 0;
		srv_redraw_session( s );
	}
	if ( t->bells > 0 )
	{
		t->bells = 0;
		if ( s->cur != w && opt_flag( "monitor-bell" ) )
		{
			w->flags |= WT_WINF_BELL;
			srv_redraw_session( s );
		}
		else if ( s->cur == w && strcmp( opt_str( "bell-action" ), "none" ) != 0 )
		{
			for ( i = 0; i < srv_state.nclients; i++ )
			{
				if ( srv_state.clients[i]->sess == s && ( srv_state.clients[i]->flags & WT_CF_ATTACHED ) )
				{
					srv_client_send( srv_state.clients[i], PROTO_OUTPUT, "\a", 1 );
				}
			}
		}
	}
	if ( s->cur != w && opt_flag( "monitor-activity" ) && !( w->flags & WT_WINF_ACTIVITY ) )
	{
		w->flags |= WT_WINF_ACTIVITY;
		srv_redraw_session( s );
	}
	if ( p->copy != NULL )
	{
		copy_sync( p );
	}
	srv_redraw_window( w );
}

/**
  * @brief  Handle a pane whose process exited.
  * @param  p Pane.
  * @param  code Exit code.
  * @retval None.
  */
static void srv_pane_exited( wt_pane *p, DWORD code )
{
	char msg[96];

	srv_debug( "pane %%%d exited with %lu", p->id, (unsigned long)code );
	pty_close( p->pty, 0 );
	p->pty = NULL;
	p->exit_code = code;
	if ( opt_flag( "remain-on-exit" ) )
	{
		p->dead = 1;
		snprintf( msg, sizeof msg, "\r\n\x1b[1mPane is dead (status %lu)\x1b[m", (unsigned long)code );
		vt_write( p->term, msg, strlen( msg ) );
		srv_redraw_window( p->win );
		return;
	}
	srv_pane_destroy( p );
}

/**
  * @brief  Read pane output, feed the emulators and handle exits.
  * @retval None.
  */
static void srv_process_panes( void )
{
	int *ids = NULL, n = 0, i, j, k;
	uint64_t now = util_now_ms();
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	DWORD code;

	srv_next_exit = 0;
	// Collect ids first: handling an exit can destroy panes, windows and sessions.
	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		for ( j = 0; j < s->nwins; j++ )
		{
			w = s->wins[j];
			for ( k = 0; k < w->npanes; k++ )
			{
				ids = util_realloc( ids, (size_t)( n + 1 ) * sizeof *ids );
				ids[n++] = w->panes[k]->id;
			}
		}
	}
	for ( i = 0; i < n; i++ )
	{
		p = srv_pane_by_id( ids[i] );
		if ( p == NULL || p->pty == NULL )
		{
			continue;
		}
		util_buf_reset( &p->scratch );
		if ( pty_read( p->pty, &p->scratch ) > 0 )
		{
			p->output_at = now;
			vt_write( p->term, p->scratch.data, p->scratch.len );
			srv_pane_output( p );
		}
		if ( pty_exited( p->pty, &code ) )
		{
			// The exit callback can beat the reader thread to the last output,
			// so give the output a moment to drain before closing the pane.
			if ( p->exit_at == 0 )
			{
				p->exit_at = now + SRV_EXIT_DRAIN_MS;
			}
			if ( now >= p->exit_at )
			{
				srv_pane_exited( p, code );
				continue;
			}
			if ( srv_next_exit == 0 || p->exit_at < srv_next_exit )
			{
				srv_next_exit = p->exit_at;
			}
		}
	}
	free( ids );
}

/**
  * @brief  Free a pane object and stop its process (no layout changes).
  * @param  p Pane.
  * @retval None.
  */
static void srv_pane_free( wt_pane *p )
{
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		if ( srv_state.clients[i]->drag_pane == p )
		{
			srv_state.clients[i]->drag_pane = NULL;
			srv_state.clients[i]->drag = WT_DRAG_NONE;
		}
	}
	if ( p->copy != NULL )
	{
		free( p->copy );
		p->copy = NULL;
	}
	if ( p->pty != NULL )
	{
		pty_close( p->pty, 1 );
	}
	vt_destroy( p->term );
	util_buf_free( &p->scratch );
	free( p->command );
	free( p->resume );
	free( p->resume_type );
	free( p );
}

/**
  * @brief  Remove a pane from its window's pane list and fix active / last.
  * @param  w Window.
  * @param  p Pane in w.
  * @retval None.
  */
static void srv_window_unlink_pane( wt_window *w, wt_pane *p )
{
	int i;

	for ( i = 0; i < w->npanes; i++ )
	{
		if ( w->panes[i] == p )
		{
			memmove( &w->panes[i], &w->panes[i + 1], (size_t)( w->npanes - i - 1 ) * sizeof *w->panes );
			w->npanes--;
			break;
		}
	}
	if ( w->zoomed == p )
	{
		w->zoomed = NULL;
	}
	if ( w->last == p )
	{
		w->last = NULL;
	}
	if ( w->active == p )
	{
		w->active = w->last != NULL ? w->last : ( w->npanes > 0 ? w->panes[i > 0 ? i - 1 : 0] : NULL );
		w->last = NULL;
	}
}

/**
  * @brief  A program's name as typed: the image name, lower case, no .exe.
  * @param  exe Image name, e.g. L"SSH.EXE".
  * @retval Newly allocated name, e.g. "ssh".
  */
static char *srv_exe_base( const wchar_t *exe )
{
	char *name = util_from_wide( exe ), *dot, *s;

	dot = strrchr( name, '.' );
	if ( dot != NULL && util_strcasecmp( dot, ".exe" ) == 0 )
	{
		*dot = '\0';
	}
	for ( s = name; *s != '\0'; s++ )
	{
		if ( *s >= 'A' && *s <= 'Z' )
		{
			*s = (char)( *s - 'A' + 'a' );
		}
	}
	return name;
}

/**
  * @brief  Whether a word is in a list separated by spaces or commas.
  * @param  list The list, e.g. "ssh mosh".
  * @param  word Word to look for (ASCII case is ignored).
  * @retval 1 if found.
  */
static int srv_in_list( const char *list, const char *word )
{
	size_t len = strlen( word ), n;

	while ( *list != '\0' )
	{
		list += strspn( list, " ,\t" );
		n = strcspn( list, " ,\t" );
		if ( n == len && n > 0 && _strnicmp( list, word, n ) == 0 )
		{
			return 1;
		}
		list += n;
	}
	return 0;
}

/**
  * @brief  Track the restore-programs or disconnect-programs command running
  *         in a pane's shell: saved with the pane and typed in again on
  *         restore, or ended while no window is open.
  *
  * The command line is read once per process.  A change asks for an early
  * save, so a reboot soon after starting ssh still finds it.
  *
  * @param  p Pane.
  * @param  shell Image name of the pane's own process.
  * @param  exe Image name of the matching program, NULL if none runs.
  * @param  pid Its process id.
  * @param  created Its creation time (guards against a reused pid), or 0.
  * @retval None.
  */
static void srv_update_resume( wt_pane *p, const wchar_t *shell, const wchar_t *exe, DWORD pid,
                               uint64_t created )
{
	char *name, *cmdline, *sh, *text;

	if ( p->resume_type != NULL )
	{
		return;  // restored and not typed in yet: keep the saved command
	}
	if ( exe == NULL )
	{
		if ( p->resume != NULL && util_now_ms() >= p->resume_keep )
		{
			srv_debug( "pane %%%d: %s no longer runs", p->id, p->resume );
			free( p->resume );
			p->resume = NULL;
			p->resume_pid = 0;
			p->resume_created = 0;
			srv_changed();
		}
		return;
	}
	if ( pid == p->resume_pid )
	{
		return;
	}
	p->resume_pid = pid;
	p->resume_created = created;
	cmdline = pty_command_line( pid, created );
	if ( cmdline == NULL )
	{
		srv_debug( "pane %%%d: cannot read the command line of pid %lu (error %lu)", p->id, (unsigned long)pid,
		           (unsigned long)GetLastError() );
		return;
	}
	name = srv_exe_base( exe );
	sh = util_from_wide( shell );
	text = sh_retype_command( sh, name, cmdline );
	srv_debug( "pane %%%d: pid %lu runs %s -> %s", p->id, (unsigned long)pid, cmdline,
	           text != NULL ? text : "(cannot be retyped safely)" );
	if ( text == NULL )
	{
		if ( p->resume != NULL )
		{
			free( p->resume );
			p->resume = NULL;
			srv_changed();
		}
	}
	else if ( p->resume == NULL || strcmp( p->resume, text ) != 0 )
	{
		free( p->resume );
		p->resume = text;
		text = NULL;
		srv_changed();
	}
	free( text );
	free( sh );
	free( name );
	free( cmdline );
}

/**
  * @brief  Update each pane's foreground program name (automatic-rename)
  *         and the restore-programs command running in it.
  *
  * The deepest descendant of the shell is taken as the program in front:
  * the shell itself while it waits at a prompt, vim while vim runs.
  *
  * restore-programs are matched by console instead: a program belongs to
  * the pane whose pseudo console it is attached to.  Parent links would
  * miss them in MSYS2 panes, where exec leaves the parent pointing at an
  * exited process.  Of several matches the oldest wins, so the ssh a user
  * typed beats the second ssh a ProxyJump starts.
  *
  * @retval None.
  */
static void srv_update_names( void )
{
	PROCESSENTRY32W pe;
	HANDLE snap;
	DWORD *pids = NULL, *ppids = NULL, *hosts = NULL, pid, host;
	uint64_t *starts = NULL;
	wchar_t **names = NULL;
	const char *list = opt_str( "restore-programs" ), *dlist = opt_str( "disconnect-programs" );
	int n = 0, i, j, k, m, depth, best, root, found, ncand = 0;
	wt_window *w;
	wt_pane *p;
	char *name, *dot;

	snap = CreateToolhelp32Snapshot( TH32CS_SNAPPROCESS, 0 );
	if ( snap == INVALID_HANDLE_VALUE )
	{
		return;
	}
	pe.dwSize = sizeof pe;
	if ( Process32FirstW( snap, &pe ) )
	{
		do
		{
			pids = util_realloc( pids, (size_t)( n + 1 ) * sizeof *pids );
			ppids = util_realloc( ppids, (size_t)( n + 1 ) * sizeof *ppids );
			names = util_realloc( names, (size_t)( n + 1 ) * sizeof *names );
			hosts = util_realloc( hosts, (size_t)( n + 1 ) * sizeof *hosts );
			starts = util_realloc( starts, (size_t)( n + 1 ) * sizeof *starts );
			pids[n] = pe.th32ProcessID;
			ppids[n] = pe.th32ParentProcessID;
			names[n] = _wcsdup( pe.szExeFile );
			hosts[n] = 0;
			starts[n] = 0;
			if ( list[0] != '\0' || dlist[0] != '\0' )
			{
				name = srv_exe_base( pe.szExeFile );
				if ( srv_in_list( list, name ) || srv_in_list( dlist, name ) )
				{
					hosts[n] = pty_console_host( pe.th32ProcessID, &starts[n] );
					ncand += hosts[n] != 0;
				}
				free( name );
			}
			n++;
		}
		while ( Process32NextW( snap, &pe ) );
	}
	CloseHandle( snap );

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		for ( j = 0; j < srv_state.sessions[i]->nwins; j++ )
		{
			w = srv_state.sessions[i]->wins[j];
			for ( k = 0; k < w->npanes; k++ )
			{
				p = w->panes[k];
				if ( p->pty == NULL )
				{
					continue;
				}
				pid = pty_pid( p->pty );
				best = -1;
				for ( depth = 0; depth < SRV_CHAIN_MAX; depth++ )
				{
					int child = -1, m;

					for ( m = 0; m < n; m++ )
					{
						if ( m == best || pids[m] == pid || ppids[m] != pid )
						{
							continue;
						}
						if ( _wcsicmp( names[m], L"conhost.exe" ) == 0
						  || _wcsicmp( names[m], L"OpenConsole.exe" ) == 0 )
						{
							continue;
						}
						child = m;
					}
					if ( child < 0 )
					{
						break;
					}
					best = child;
					pid = pids[child];
				}
				for ( root = 0; root < n && pids[root] != pty_pid( p->pty ); root++ )
				{
				}
				if ( root == n )
				{
					continue;
				}
				found = -1;
				if ( ncand > 0 )
				{
					// Not cached: just after the start Windows reports the
					// process that created the shell (this server) as its
					// console host, until the pseudo console has taken over.
					host = pty_console_host( pids[root], NULL );
					for ( m = 0; m < n; m++ )
					{
						if ( host != 0 && hosts[m] == host && m != root
						  && ( found < 0 || starts[m] < starts[found] ) )
						{
							found = m;
						}
					}
				}
				srv_update_resume( p, names[root], found >= 0 ? names[found] : NULL, found >= 0 ? pids[found] : 0,
				                   found >= 0 ? starts[found] : 0 );
				if ( best < 0 )
				{
					best = root;
				}
				name = util_from_wide( names[best] );
				dot = strrchr( name, '.' );
				if ( dot != NULL && util_strcasecmp( dot, ".exe" ) == 0 )
				{
					*dot = '\0';
				}
				if ( strcmp( name, p->proc_name ) != 0 )
				{
					util_strlcpy( p->proc_name, name, sizeof p->proc_name );
					if ( w->auto_rename && w->active == p && opt_flag( "automatic-rename" ) )
					{
						util_strlcpy( w->name, name, sizeof w->name );
						srv_redraw_session( w->sess );
					}
				}
				free( name );
			}
		}
	}
	for ( i = 0; i < n; i++ )
	{
		free( names[i] );
	}
	free( names );
	free( pids );
	free( ppids );
	free( hosts );
	free( starts );
}

/**
  * @brief  Type each restored pane's saved command into its shell once the
  *         shell is ready.
  *
  * Ready means the prompt is up: output has stopped for a moment with the
  * cursor past column 0 (the pseudo console's start-up query alone leaves
  * it at 0).  A shell that never looks ready gets the command after
  * SRV_PROMPT_WAIT anyway; console input typed early is kept for it.
  *
  * Either way the pane's size must have settled (SRV_TYPE_SETTLE): a
  * window opening and then being maximized resizes the pane twice, and
  * MSYS2's bash loses the keys that arrive while it handles a resize, so
  * "ssh host" came out as "sh host".
  *
  * @param  now util_now_ms().
  * @retval Time of the next check, or 0 if nothing is waiting.
  */
static uint64_t srv_type_resumes( uint64_t now )
{
	uint64_t next = 0, t;
	wt_window *w;
	wt_pane *p;
	char *text;
	int i, j, k, ready, settled;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		for ( j = 0; j < srv_state.sessions[i]->nwins; j++ )
		{
			w = srv_state.sessions[i]->wins[j];
			for ( k = 0; k < w->npanes; k++ )
			{
				p = w->panes[k];
				if ( p->resume_type == NULL )
				{
					continue;
				}
				if ( p->pty == NULL || strpbrk( p->resume_type, "\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0A\x0B\x0C"
				                                "\x0D\x0E\x0F\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1A"
				                                "\x1B\x1C\x1D\x1E\x1F\x7F" ) != NULL )
				{
					// The shell did not start, or the saved command (from an
					// older wtmux or an edited save file) holds control
					// characters that would act as keys: type nothing.
					free( p->resume_type );
					p->resume_type = NULL;
					continue;
				}
				if ( p->resume_end_at != 0
				  || ( srv_resume_in( p->resume_type, "disconnect-programs" ) && !srv_session_shown( w->sess ) ) )
				{
					// Still being ended (typing now would go to it), or a
					// login (ssh) with no window on it; the end or the attach
					// that shows the session runs this loop again.
					continue;
				}
				ready = ( p->output_at != 0 && p->term->cx > 0 && now >= p->output_at + SRV_PROMPT_QUIET )
				     || now >= p->started_at + SRV_PROMPT_WAIT;
				settled = p->pty_size_due == 0 && now >= p->pty_sized_at + SRV_TYPE_SETTLE;
				if ( ready && !settled )
				{
					t = p->pty_size_due != 0 ? p->pty_size_due : p->pty_sized_at + SRV_TYPE_SETTLE;
					next = next == 0 || t < next ? t : next;
					continue;
				}
				if ( ready )
				{
					text = util_printf( "%s\r", p->resume_type );
					srv_pane_write( p, text, strlen( text ) );
					srv_debug( "pane %%%d: typed %s", p->id, p->resume_type );
					free( text );
					free( p->resume_type );
					p->resume_type = NULL;
					p->resume_keep = now + SRV_RESUME_KEEP;
					continue;
				}
				t = p->started_at + SRV_PROMPT_WAIT;
				if ( p->output_at != 0 && p->output_at + SRV_PROMPT_QUIET > now && p->output_at + SRV_PROMPT_QUIET < t )
				{
					t = p->output_at + SRV_PROMPT_QUIET;
				}
				if ( next == 0 || t < next )
				{
					next = t;
				}
			}
		}
	}
	return next;
}

/**
  * @brief  Run timed work: status refresh, message expiry, repeat keys,
  *         automatic-rename, auto-save.
  * @param  now util_now_ms().
  * @retval Time of the next deadline (0 if none).
  */
static uint64_t srv_timers( uint64_t now )
{
	uint64_t next = 0, t;
	wt_client *c;
	char *err = NULL;
	int i, interval;

#define SRV_NEXT( v ) do { if ( ( v ) != 0 && ( next == 0 || ( v ) < next ) ) { next = ( v ); } } while ( 0 )

	interval = opt_num( "status-interval" );
	if ( interval > 0 )
	{
		if ( now >= srv_next_status )
		{
			srv_redraw_all();
			srv_next_status = now + (uint64_t)interval * 1000;
		}
		SRV_NEXT( srv_next_status );
	}
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( !( c->flags & WT_CF_ATTACHED ) )
		{
			continue;
		}
		if ( c->message != NULL )
		{
			if ( now >= c->message_until )
			{
				free( c->message );
				c->message = NULL;
				c->dirty = 1;
			}
			else
			{
				SRV_NEXT( c->message_until );
			}
		}
		if ( c->repeat_until != 0 )
		{
			if ( now >= c->repeat_until )
			{
				c->repeat_until = 0;
				c->key_table[0] = '\0';
				c->dirty = 1;
			}
			else
			{
				SRV_NEXT( c->repeat_until );
			}
		}
		if ( c->overlay != NULL )
		{
			t = menu_tick( c, now );
			SRV_NEXT( t );
		}
	}
	if ( now >= srv_next_names )
	{
		srv_update_names();
		srv_next_names = now + SRV_NAMES_MS;
	}
	SRV_NEXT( srv_next_names );
	SRV_NEXT( srv_next_exit );
	srv_track_windows();
	t = srv_disconnect_unwatched( now );
	SRV_NEXT( t );
	t = srv_pty_sizes_due( now );
	SRV_NEXT( t );
	t = srv_type_resumes( now );
	SRV_NEXT( t );

	if ( !srv_state.ending )
	{
		interval = opt_num( "auto-save-interval" );
		if ( srv_state.save_at != 0 && now >= srv_state.save_at )
		{
			srv_state.save_at = 0;
			if ( interval > 0 && save_sessions( NULL, 0, &err ) != 0 )
			{
				srv_log( "auto-save failed: %s", err );
				free( err );
				err = NULL;
			}
		}
		if ( interval > 0 && srv_state.nsessions > 0 )
		{
			if ( srv_state.next_save == 0 )
			{
				srv_state.next_save = now + (uint64_t)interval * 1000;
			}
			if ( now >= srv_state.next_save )
			{
				if ( save_sessions( NULL, 0, &err ) != 0 )
				{
					srv_log( "auto-save failed: %s", err );
					free( err );
				}
				srv_state.next_save = now + (uint64_t)interval * 1000;
			}
			SRV_NEXT( srv_state.next_save );
		}
		SRV_NEXT( srv_state.save_at );
	}
#undef SRV_NEXT
	return next;
}

/**
  * @brief  Bytes queued for a client that its writer has not taken yet.
  * @param  c Client.
  * @retval Byte count.
  */
static size_t srv_backlog( const wt_client *c )
{
	srv_conn *cn = c->conn;
	size_t n;

	if ( cn == NULL )
	{
		return 0;
	}
	EnterCriticalSection( &cn->lock );
	n = cn->outq.len;
	LeaveCriticalSection( &cn->lock );
	return n;
}

/**
  * @brief  Render dirty clients, at most one frame per SRV_RENDER_MS each.
  * @param  now util_now_ms().
  * @retval Time when a throttled client should render, or 0.
  */
static uint64_t srv_render( uint64_t now )
{
	uint64_t next = 0, t;
	wt_client *c;
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( !( c->flags & WT_CF_ATTACHED ) || ( c->flags & WT_CF_GONE ) || !( c->dirty || c->redraw ) )
		{
			continue;
		}
		// A client that has stopped reading (a stalled ssh link, a console
		// in Mark mode) skips frames instead of piling them up in memory;
		// the next frame it gets is a diff against the last one it was sent.
		if ( now - c->last_render < SRV_RENDER_MS || srv_backlog( c ) > SRV_OUTQ_SOFT )
		{
			t = UTIL_MAX( c->last_render, now - SRV_RENDER_MS ) + SRV_RENDER_MS;
			if ( next == 0 || t < next )
			{
				next = t;
			}
			continue;
		}
		ren_client( c );
		c->last_render = now;
	}
	return next;
}

/**
  * @brief  A multi-line paste was confirmed: paste it if the pane still exists.
  * @param  c Client that answered.
  * @param  data The srv_paste_req.
  * @retval None.
  */
static void srv_paste_confirmed( wt_client *c, void *data )
{
	const srv_paste_req *r = data;
	wt_pane *p = srv_pane_by_id( r->pane_id );

	(void)c;
	if ( p != NULL && !p->dead )
	{
		srv_pane_paste( p, r->text, r->bracket, r->raw );
	}
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void srv_pipe_name( const char *socket, wchar_t *out, size_t n )
{
	wchar_t user[128];
	wchar_t *ws;
	DWORD un = UTIL_ARRAY_LEN( user );

	if ( !GetUserNameW( user, &un ) )
	{
		wcscpy( user, L"user" );
	}
	ws = util_to_wide( socket != NULL && *socket != '\0' ? socket : "default" );
	_snwprintf( out, n, L"\\\\.\\pipe\\wtmux-%ls-%ls", user, ws );
	out[n - 1] = 0;
	free( ws );
}

int srv_pipe_owner_ok( HANDLE pipe )
{
	PSECURITY_DESCRIPTOR sd = NULL;
	TOKEN_USER *me = srv_token_info( TokenUser );
	SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
	PSID owner = NULL, admins = NULL;
	BOOL elevated = FALSE;
	int ok = 0;

	if ( me == NULL )
	{
		return 0;
	}
	if ( GetSecurityInfo( pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &sd )
	     == ERROR_SUCCESS && owner != NULL )
	{
		ok = EqualSid( owner, me->User.Sid ) ? 1 : 0;
		// A server started elevated by wtmux 1.0 is owned by Administrators;
		// only an elevated member of that group could have created it.
		if ( !ok && AllocateAndInitializeSid( &nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
		                                      0, 0, 0, 0, 0, 0, &admins ) )
		{
			ok = ( EqualSid( owner, admins ) && CheckTokenMembership( NULL, admins, &elevated ) && elevated ) ? 1 : 0;
			FreeSid( admins );
		}
	}
	if ( sd != NULL )
	{
		LocalFree( sd );
	}
	free( me );
	return ok;
}

void srv_home_dir( char *out, size_t size )
{
	const char *h = getenv( "WTMUX_HOME" );
	char *s;

	if ( h != NULL && *h != '\0' )
	{
		util_strlcpy( out, h, size );
		return;
	}
	h = getenv( "USERPROFILE" );
	s = util_printf( "%s\\.wtmux", h != NULL ? h : "C:" );
	util_strlcpy( out, s, size );
	free( s );
}

void srv_stop_listening( void )
{
	if ( srv_listener == NULL )
	{
		return;
	}
	SetEvent( srv_listen_stop );
	WaitForSingleObject( srv_listener, 2000 );
	CloseHandle( srv_listener );
	srv_listener = NULL;
}

int srv_run( const char *socket, const char *config )
{
	HANDLE first;
	const char *dbg;
	uint64_t now, next, t;
	srv_msg *batch;
	MSG msg;
	DWORD timeout;
	int nbatch, i;

	memset( &srv_state, 0, sizeof srv_state );
	InitializeCriticalSection( &srv_qlock );
	srv_state.wake = CreateEventW( NULL, FALSE, FALSE, NULL );
	srv_state.started = util_now_ms();
	util_strlcpy( srv_state.socket, socket != NULL ? socket : "default", sizeof srv_state.socket );
	srv_pipe_name( srv_state.socket, srv_state.pipe_name, UTIL_ARRAY_LEN( srv_state.pipe_name ) );
	srv_home_dir( srv_state.home, sizeof srv_state.home );
	dbg = getenv( "WTMUX_DEBUG_LOG" );
	if ( dbg != NULL && *dbg != '\0' )
	{
		// "N": not inherited, or run-shell children would hold the log open.
		srv_debug_file = fopen( dbg, "aN" );
		srv_state.debug = srv_debug_file != NULL;
	}

	if ( !pty_available() )
	{
		srv_debug( "no pseudo console support" );
		return 1;
	}
	srv_pipe_security();
	first = srv_create_pipe( 1 );
	if ( first == INVALID_HANDLE_VALUE )
	{
		srv_debug( "pipe busy: another server is running (error %lu)", (unsigned long)GetLastError() );
		return 1;
	}
	srv_listen_stop = CreateEventW( NULL, TRUE, FALSE, NULL );
	srv_listener = CreateThread( NULL, 0, srv_listener_main, first, 0, NULL );

	opt_init();
	key_default_bindings();
	sh_init();
	clip_init();
	srv_create_window();

	if ( config != NULL && *config != '\0' )
	{
		util_strlcpy( srv_state.config, config, sizeof srv_state.config );
		srv_load_config( srv_state.config, 0 );
	}
	else
	{
		char *def = util_printf( "%s\\wtmux.conf", srv_state.home );

		util_strlcpy( srv_state.config, def, sizeof srv_state.config );
		free( def );
		srv_load_config( srv_state.config, 1 );
	}
	srv_debug( "server started, pipe %ls", srv_state.pipe_name );

	if ( opt_flag( "auto-restore" ) )
	{
		srv_auto_restore();
	}

	for ( ;; )
	{
		now = util_now_ms();
		next = srv_timers( now );
		t = srv_render( now );
		if ( t != 0 && ( next == 0 || t < next ) )
		{
			next = t;
		}
		if ( srv_state.exiting )
		{
			break;
		}
		if ( srv_state.nsessions == 0 && srv_state.nclients == 0 && opt_flag( "exit-empty" )
		  && ( srv_state.had_session || now - srv_state.started > SRV_START_GRACE_MS ) )
		{
			break;
		}
		timeout = next == 0 ? 1000 : ( next <= now ? 0 : (DWORD)UTIL_MIN( next - now, 1000 ) );
		MsgWaitForMultipleObjects( 1, &srv_state.wake, FALSE, timeout, QS_ALLINPUT );
		while ( PeekMessageW( &msg, NULL, 0, 0, PM_REMOVE ) )
		{
			DispatchMessageW( &msg );
		}

		EnterCriticalSection( &srv_qlock );
		batch = srv_queue;
		nbatch = srv_nqueue;
		srv_queue = NULL;
		srv_nqueue = 0;
		srv_capqueue = 0;
		LeaveCriticalSection( &srv_qlock );
		for ( i = 0; i < nbatch; i++ )
		{
			srv_handle_msg( &batch[i] );
			free( batch[i].data );
		}
		free( batch );

		srv_process_panes();
		srv_reap_clients();
	}

	srv_debug( "server exiting" );
	srv_stop_listening();

	// Connections accepted but never handled: close them now, so their
	// clients retry at once instead of waiting for this process to end.
	EnterCriticalSection( &srv_qlock );
	batch = srv_queue;
	nbatch = srv_nqueue;
	srv_queue = NULL;
	srv_nqueue = 0;
	srv_capqueue = 0;
	LeaveCriticalSection( &srv_qlock );
	for ( i = 0; i < nbatch; i++ )
	{
		if ( batch[i].type == SRV_MSG_NEWCONN )
		{
			batch[i].conn->refs = 1;  // no I/O threads were started for it
			srv_conn_release( batch[i].conn );
		}
		free( batch[i].data );
	}
	free( batch );

	while ( srv_state.nsessions > 0 )
	{
		srv_session_destroy( srv_state.sessions[0] );
	}
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		srv_client_exit( srv_state.clients[i], 0, "[server exited]" );
	}
	srv_reap_clients();
	pty_wait_teardowns( 5000 );
	Sleep( 100 );  // let the writer threads flush the exit messages
	return 0;
}

wt_session *srv_session_create( const char *name, const char *cwd, int sx, int sy )
{
	wt_session *s = util_calloc( 1, sizeof *s );
	char tmp[32];
	const char *home;
	int n;

	// Sizes come from commands, options and the save file: every pane of the
	// session gets a screen this big, so an absurd one would exhaust memory.
	sx = UTIL_MAX( 1, UTIL_MIN( sx, WT_MAX_COLS ) );
	sy = UTIL_MAX( 1, UTIL_MIN( sy, WT_MAX_ROWS ) );
	s->id = srv_state.next_session_id++;
	if ( name != NULL && *name != '\0' )
	{
		util_strlcpy( s->name, name, sizeof s->name );
	}
	else
	{
		for ( n = 0; ; n++ )
		{
			snprintf( tmp, sizeof tmp, "%d", n );
			if ( srv_session_find( tmp ) == NULL )
			{
				break;
			}
		}
		util_strlcpy( s->name, tmp, sizeof s->name );
	}
	if ( srv_dir_exists( cwd ) )
	{
		util_strlcpy( s->start_dir, cwd, sizeof s->start_dir );
	}
	else
	{
		home = getenv( "USERPROFILE" );
		util_strlcpy( s->start_dir, home != NULL ? home : "C:\\", sizeof s->start_dir );
	}
	s->sx = sx > 0 ? sx : 80;
	s->sy = sy > 0 ? sy : 24;
	s->created = time( NULL );
	s->active_seq = ++srv_state.seq;
	s->reopen = 1;  // nobody has closed it yet
	srv_state.sessions = util_realloc( srv_state.sessions,
	                                   (size_t)( srv_state.nsessions + 1 ) * sizeof *srv_state.sessions );
	srv_state.sessions[srv_state.nsessions++] = s;
	srv_state.had_session = 1;
	return s;
}

void srv_session_destroy( wt_session *s )
{
	wt_session *other = NULL;
	wt_client *c;
	int i;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		if ( srv_state.sessions[i] == s )
		{
			memmove( &srv_state.sessions[i], &srv_state.sessions[i + 1],
			         (size_t)( srv_state.nsessions - i - 1 ) * sizeof *srv_state.sessions );
			srv_state.nsessions--;
			break;
		}
	}
	other = srv_session_best();
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( c->last_sess == s )
		{
			c->last_sess = NULL;
		}
		if ( c->sess != s )
		{
			continue;
		}
		if ( ( c->flags & WT_CF_ATTACHED ) && other != NULL && !opt_flag( "detach-on-destroy" ) )
		{
			c->sess = NULL;
			srv_client_attach( c, other );
		}
		else if ( c->flags & WT_CF_ATTACHED )
		{
			c->sess = NULL;
			srv_client_exit( c, 0, "[exited]" );
		}
		else
		{
			c->sess = NULL;
		}
	}
	while ( s->nwins > 0 )
	{
		srv_window_free( s->wins[0] );
	}
	free( s->wins );
	free( s );
	srv_changed();
}

wt_session *srv_session_find( const char *name )
{
	int i;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		if ( strcmp( srv_state.sessions[i]->name, name ) == 0 )
		{
			return srv_state.sessions[i];
		}
	}
	return NULL;
}

int srv_resume_in( const char *resume, const char *option )
{
	char name[64];
	size_t n;

	if ( resume == NULL )
	{
		return 0;
	}
	// The program is the first word: sh_retype_command() writes its bare
	// name there, unquoted, for every shell.
	n = strcspn( resume, " " );
	if ( n == 0 || n >= sizeof name )
	{
		return 0;
	}
	memcpy( name, resume, n );
	name[n] = '\0';
	return srv_in_list( opt_str( option ), name );
}

wt_session *srv_session_best( void )
{
	wt_session *best = NULL;
	int i;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		if ( best == NULL || srv_state.sessions[i]->active_seq > best->active_seq )
		{
			best = srv_state.sessions[i];
		}
	}
	return best;
}

void srv_session_resize( wt_session *s )
{
	wt_client *c;
	int i, sx = 0, sy = 0, status;

	if ( s == NULL )
	{
		return;
	}
	status = opt_flag( "status" ) ? 1 : 0;
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( c->sess != s || !( c->flags & WT_CF_ATTACHED ) || ( c->flags & WT_CF_GONE ) )
		{
			continue;
		}
		if ( sx == 0 || c->sx < sx )
		{
			sx = c->sx;
		}
		if ( sy == 0 || c->sy - status < sy )
		{
			sy = c->sy - status;
		}
	}
	if ( sx <= 0 || sy <= 0 )
	{
		return;  // nobody attached: keep the last size
	}
	if ( sy < 1 )
	{
		sy = 1;
	}
	if ( sx == s->sx && sy == s->sy )
	{
		return;
	}
	s->sx = sx;
	s->sy = sy;
	for ( i = 0; i < s->nwins; i++ )
	{
		srv_window_resize( s->wins[i], sx, sy );
	}
	srv_redraw_session( s );
}

void srv_session_select( wt_session *s, wt_window *w )
{
	if ( w == NULL )
	{
		return;
	}
	if ( s->cur != w )
	{
		s->last = s->cur;
		s->cur = w;
		srv_changed();
	}
	w->flags &= ~( WT_WINF_BELL | WT_WINF_ACTIVITY );
	w->active_seq = ++srv_state.seq;
	s->active_seq = srv_state.seq;
	srv_redraw_session( s );
}

wt_window *srv_window_create( wt_session *s, int idx )
{
	wt_window *w;
	int i;

	if ( idx < 0 )
	{
		for ( idx = opt_num( "base-index" ); ; idx++ )
		{
			for ( i = 0; i < s->nwins && s->wins[i]->idx != idx; i++ )
			{
			}
			if ( i == s->nwins )
			{
				break;
			}
		}
	}
	for ( i = 0; i < s->nwins; i++ )
	{
		if ( s->wins[i]->idx == idx )
		{
			return NULL;
		}
	}
	w = util_calloc( 1, sizeof *w );
	w->id = srv_state.next_window_id++;
	w->idx = idx;
	w->sess = s;
	w->sx = s->sx;
	w->sy = s->sy;
	w->auto_rename = 1;
	w->layout_idx = -1;
	for ( i = 0; i < s->nwins && s->wins[i]->idx < idx; i++ )
	{
	}
	s->wins = util_realloc( s->wins, (size_t)( s->nwins + 1 ) * sizeof *s->wins );
	memmove( &s->wins[i + 1], &s->wins[i], (size_t)( s->nwins - i ) * sizeof *s->wins );
	s->wins[i] = w;
	s->nwins++;
	return w;
}

wt_window *srv_window_new( wt_session *s, int idx, const char *name, const char *profile,
                           const char *command, const char *cwd, char **err )
{
	wt_window *w;
	wt_pane *p;

	w = srv_window_create( s, idx );
	if ( w == NULL )
	{
		*err = util_printf( "index %d in use", idx );
		return NULL;
	}
	p = srv_pane_alloc( w, profile, command, cwd );
	w->root = lay_new_root( p, w->sx, w->sy );
	w->panes = util_malloc( sizeof *w->panes );
	w->panes[0] = p;
	w->npanes = 1;
	w->active = p;
	p->sx = w->sx;
	p->sy = w->sy;
	if ( name != NULL && *name != '\0' )
	{
		util_strlcpy( w->name, name, sizeof w->name );
		w->auto_rename = 0;
	}
	else
	{
		util_strlcpy( w->name, p->profile, sizeof w->name );
	}
	if ( srv_pane_start( p, err ) != 0 )
	{
		srv_window_free( w );
		return NULL;
	}
	srv_changed();
	srv_redraw_session( s );
	return w;
}

void srv_window_free( wt_window *w )
{
	wt_session *s = w->sess;
	int i;

	for ( i = 0; i < w->npanes; i++ )
	{
		srv_pane_free( w->panes[i] );
	}
	free( w->panes );
	lay_free( w->root );
	for ( i = 0; i < s->nwins; i++ )
	{
		if ( s->wins[i] == w )
		{
			memmove( &s->wins[i], &s->wins[i + 1], (size_t)( s->nwins - i - 1 ) * sizeof *s->wins );
			s->nwins--;
			break;
		}
	}
	if ( s->last == w )
	{
		s->last = NULL;
	}
	if ( s->cur == w )
	{
		s->cur = s->last;
		s->last = NULL;
		if ( s->cur == NULL && s->nwins > 0 )
		{
			s->cur = s->wins[i < s->nwins ? i : s->nwins - 1];
		}
	}
	free( w );
}

void srv_window_destroy( wt_window *w )
{
	wt_session *s = w->sess;

	srv_window_free( w );
	if ( opt_flag( "renumber-windows" ) )
	{
		srv_session_renumber( s );
	}
	if ( s->nwins == 0 )
	{
		srv_session_destroy( s );
		return;
	}
	if ( s->cur != NULL )
	{
		srv_session_select( s, s->cur );
	}
	srv_changed();
	srv_redraw_session( s );
}

void srv_window_set_index( wt_window *w, int idx )
{
	wt_session *s = w->sess;
	int i;

	for ( i = 0; i < s->nwins; i++ )
	{
		if ( s->wins[i] == w )
		{
			memmove( &s->wins[i], &s->wins[i + 1], (size_t)( s->nwins - i - 1 ) * sizeof *s->wins );
			break;
		}
	}
	w->idx = idx;
	for ( i = 0; i < s->nwins - 1 && s->wins[i]->idx < idx; i++ )
	{
	}
	memmove( &s->wins[i + 1], &s->wins[i], (size_t)( s->nwins - 1 - i ) * sizeof *s->wins );
	s->wins[i] = w;
	srv_changed();
	srv_redraw_session( s );
}

void srv_session_renumber( wt_session *s )
{
	int i, base = opt_num( "base-index" );

	for ( i = 0; i < s->nwins; i++ )
	{
		s->wins[i]->idx = base + i;
	}
	srv_changed();
	srv_redraw_session( s );
}

void srv_window_layout_changed( wt_window *w )
{
	lay_cell *leaves[256];
	uint64_t now = util_now_ms();
	wt_pane *p;
	int n, i, sx, sy;

	if ( w->root == NULL )
	{
		return;
	}
	n = lay_leaves( w->root, leaves, (int)UTIL_ARRAY_LEN( leaves ) );
	for ( i = 0; i < n; i++ )
	{
		p = leaves[i]->pane;
		if ( w->zoomed == p )
		{
			p->xoff = 0;
			p->yoff = 0;
			sx = w->sx;
			sy = w->sy;
		}
		else
		{
			p->xoff = leaves[i]->xoff;
			p->yoff = leaves[i]->yoff;
			sx = leaves[i]->sx;
			sy = leaves[i]->sy;
		}
		if ( sx != p->term->cols || sy != p->term->rows || sx != p->sx || sy != p->sy )
		{
			p->sx = sx;
			p->sy = sy;
			vt_resize( p->term, sx, sy );
			srv_pane_size_pty( p, now );
			if ( p->copy != NULL )
			{
				copy_sync( p );
			}
		}
	}
	srv_redraw_window( w );
}

void srv_window_resize( wt_window *w, int sx, int sy )
{
	w->sx = sx;
	w->sy = sy;
	if ( w->root != NULL )
	{
		lay_resize_root( w->root, sx, sy );
	}
	srv_window_layout_changed( w );
}

void srv_window_zoom( wt_window *w, int on )
{
	if ( on < 0 )
	{
		on = w->zoomed == NULL;
	}
	if ( on && w->npanes < 2 )
	{
		return;
	}
	w->zoomed = on ? w->active : NULL;
	srv_window_layout_changed( w );
	srv_redraw_session( w->sess );
}

void srv_window_select( wt_window *w, wt_pane *p )
{
	if ( p == NULL )
	{
		return;
	}
	if ( w->zoomed != NULL && w->zoomed != p )
	{
		w->zoomed = NULL;
		srv_window_layout_changed( w );
	}
	if ( w->active != p )
	{
		w->last = w->active;
		w->active = p;
		if ( w->auto_rename && p->proc_name[0] != '\0' && opt_flag( "automatic-rename" ) )
		{
			util_strlcpy( w->name, p->proc_name, sizeof w->name );
		}
		srv_changed();
	}
	p->active_seq = ++srv_state.seq;
	srv_redraw_session( w->sess );
}

void srv_window_sync_order( wt_window *w )
{
	lay_cell *leaves[256];
	int n, i;

	n = lay_leaves( w->root, leaves, (int)UTIL_ARRAY_LEN( leaves ) );
	if ( n != w->npanes )
	{
		return;
	}
	for ( i = 0; i < n; i++ )
	{
		w->panes[i] = leaves[i]->pane;
	}
}

wt_pane *srv_pane_alloc( wt_window *w, const char *profile, const char *command, const char *cwd )
{
	const sh_profile *prof;
	wt_pane *p = util_calloc( 1, sizeof *p );
	const char *home;

	p->id = srv_state.next_pane_id++;
	p->win = w;
	prof = sh_find( profile );
	if ( prof == NULL )
	{
		prof = sh_default();
	}
	util_strlcpy( p->profile, prof != NULL ? prof->name : "cmd", sizeof p->profile );
	p->command = command != NULL && *command != '\0' ? util_strdup( command ) : NULL;
	if ( srv_dir_exists( cwd ) )
	{
		util_strlcpy( p->start_dir, cwd, sizeof p->start_dir );
	}
	else if ( w->sess != NULL && srv_dir_exists( w->sess->start_dir ) )
	{
		util_strlcpy( p->start_dir, w->sess->start_dir, sizeof p->start_dir );
	}
	else
	{
		home = getenv( "USERPROFILE" );
		util_strlcpy( p->start_dir, home != NULL ? home : "C:\\", sizeof p->start_dir );
	}
	p->sx = w->sx > 0 ? w->sx : 80;
	p->sy = w->sy > 0 ? w->sy : 24;
	p->term = vt_create( p->sx, p->sy, opt_num( "history-limit" ) );
	util_buf_init( &p->scratch );
	p->active_seq = ++srv_state.seq;
	return p;
}

int srv_pane_start( wt_pane *p, char **err )
{
	const sh_profile *prof = sh_find( p->profile );
	const char *extra[5];
	const char *command = p->command;
	char *cmdline, *e0, *e1, *e2, *pipe;
	wchar_t *wcmd, *wcwd, *env;
	char msg[256];
	int rc;

	if ( prof == NULL )
	{
		prof = sh_default();
	}
	if ( prof == NULL )
	{
		*err = util_strdup( "no shell profiles are defined" );
		return -1;
	}
	if ( command == NULL && opt_str( "default-command" )[0] != '\0' )
	{
		command = opt_str( "default-command" );
	}
	cmdline = sh_command_line( prof, command );
	pipe = util_from_wide( srv_state.pipe_name );
	e0 = util_printf( "WTMUX=%s,%lu,%d", pipe, (unsigned long)GetCurrentProcessId(),
	                  p->win->sess != NULL ? p->win->sess->id : 0 );
	e1 = util_printf( "WTMUX_PANE=%%%d", p->id );
	e2 = util_printf( "TERM=%s", opt_str( "default-terminal" ) );
	free( pipe );
	extra[0] = e0;
	extra[1] = e1;
	extra[2] = e2;
	extra[3] = "TERM_PROGRAM=wtmux";
	extra[4] = "TERM_PROGRAM_VERSION=" WT_VERSION;
	env = sh_env_block( prof, extra, 5 );
	free( e0 );
	free( e1 );
	free( e2 );
	wcmd = util_to_wide( cmdline );
	wcwd = util_to_wide( p->start_dir );
	vt_resize( p->term, p->sx, p->sy );
	rc = pty_spawn( wcmd, wcwd, env, p->sx, p->sy, srv_state.wake, &p->pty );
	p->pty_sx = p->sx;
	p->pty_sy = p->sy;
	p->pty_sized_at = 0;  // so the next size is given at once
	p->pty_size_due = 0;
	if ( rc != 0 )
	{
		DWORD code = GetLastError();

		msg[0] = '\0';
		FormatMessageA( FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0,
		                msg, sizeof msg, NULL );
		msg[strcspn( msg, "\r\n" )] = '\0';
		*err = rc == -1 ? util_strdup( "this Windows has no pseudo console support (needs Windows 10 1809 or later)" )
		                : util_printf( "cannot start %s: %s", cmdline, msg );
		p->pty = NULL;
	}
	srv_debug( "pane %%%d: %s in %s -> %d", p->id, cmdline, p->start_dir, rc );
	free( wcmd );
	free( wcwd );
	free( env );
	free( cmdline );
	// A pane whose process did not start is dead (respawn-pane can retry).
	p->dead = rc != 0;
	p->exit_at = 0;
	p->started_at = util_now_ms();
	p->output_at = 0;
	return rc == 0 ? 0 : -1;
}

wt_pane *srv_pane_split( wt_pane *target, lay_type type, int size, int before, int full,
                         const char *profile, const char *command, const char *cwd, char **err )
{
	wt_window *w = target->win;
	lay_cell *leaf, *c, *nl, *old;
	wt_pane *p;
	int total, ns, os, i, pos;

	if ( w->zoomed != NULL )
	{
		w->zoomed = NULL;
		srv_window_layout_changed( w );
	}
	p = srv_pane_alloc( w, profile, command, cwd );
	if ( full )
	{
		total = type == LAY_LEFTRIGHT ? w->sx : w->sy;
		if ( total < 3 )
		{
			srv_pane_free( p );
			*err = util_strdup( "no space for new pane" );
			return NULL;
		}
		ns = size < 0 ? total / 2 : UTIL_MAX( 1, UTIL_MIN( size, total - 2 ) );
		os = total - ns - 1;
		old = w->root;
		nl = lay_new_root( p, type == LAY_LEFTRIGHT ? ns : w->sx, type == LAY_LEFTRIGHT ? w->sy : ns );
		lay_resize_root( old, type == LAY_LEFTRIGHT ? os : w->sx, type == LAY_LEFTRIGHT ? w->sy : os );
		c = util_calloc( 1, sizeof *c );
		c->type = type;
		c->nkids = 2;
		c->kids = util_malloc( 2 * sizeof *c->kids );
		c->kids[0] = before ? nl : old;
		c->kids[1] = before ? old : nl;
		c->sx = w->sx;
		c->sy = w->sy;
		old->parent = c;
		nl->parent = c;
		w->root = c;
		lay_fix_offsets( c );
	}
	else
	{
		leaf = lay_find_pane( w->root, target );
		if ( leaf == NULL || lay_split( &w->root, leaf, type, size, before, p, NULL ) != 0 )
		{
			srv_pane_free( p );
			*err = util_strdup( "no space for new pane" );
			return NULL;
		}
	}
	for ( pos = 0; pos < w->npanes && w->panes[pos] != target; pos++ )
	{
	}
	if ( full )
	{
		pos = before ? 0 : w->npanes;
	}
	else if ( !before )
	{
		pos++;
	}
	w->panes = util_realloc( w->panes, (size_t)( w->npanes + 1 ) * sizeof *w->panes );
	memmove( &w->panes[pos + 1], &w->panes[pos], (size_t)( w->npanes - pos ) * sizeof *w->panes );
	w->panes[pos] = p;
	w->npanes++;
	srv_window_layout_changed( w );
	if ( srv_pane_start( p, err ) != 0 )
	{
		leaf = lay_find_pane( w->root, p );
		lay_remove( &w->root, leaf );
		for ( i = 0; i < w->npanes; i++ )
		{
			if ( w->panes[i] == p )
			{
				memmove( &w->panes[i], &w->panes[i + 1], (size_t)( w->npanes - i - 1 ) * sizeof *w->panes );
				w->npanes--;
				break;
			}
		}
		srv_pane_free( p );
		lay_resize_root( w->root, w->sx, w->sy );
		srv_window_layout_changed( w );
		return NULL;
	}
	srv_changed();
	return p;
}

void srv_pane_destroy( wt_pane *p )
{
	wt_window *w = p->win;
	lay_cell *leaf;

	if ( w->npanes <= 1 )
	{
		srv_window_destroy( w );
		return;
	}
	leaf = lay_find_pane( w->root, p );
	if ( leaf != NULL )
	{
		lay_remove( &w->root, leaf );
	}
	srv_window_unlink_pane( w, p );
	srv_pane_free( p );
	if ( w->root != NULL )
	{
		lay_resize_root( w->root, w->sx, w->sy );
	}
	srv_window_layout_changed( w );
	srv_changed();
	srv_redraw_session( w->sess );
}

int srv_pane_respawn( wt_pane *p, int kill, char **err )
{
	if ( p->pty != NULL )
	{
		if ( !kill )
		{
			*err = util_printf( "pane %%%d still active", p->id );
			return -1;
		}
		pty_close( p->pty, 1 );
		p->pty = NULL;
	}
	if ( p->copy != NULL )
	{
		copy_exit( p );
	}
	vt_reset( p->term );
	vt_clear_history( p->term );
	if ( srv_pane_start( p, err ) != 0 )
	{
		vt_write( p->term, "\x1b[1m", 4 );
		vt_write( p->term, *err, strlen( *err ) );
		vt_write( p->term, "\x1b[m\r\n", 5 );
		srv_redraw_window( p->win );
		return -1;
	}
	srv_redraw_window( p->win );
	return 0;
}

wt_pane *srv_pane_by_id( int id )
{
	wt_session *s;
	wt_window *w;
	int i, j, k;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		for ( j = 0; j < s->nwins; j++ )
		{
			w = s->wins[j];
			for ( k = 0; k < w->npanes; k++ )
			{
				if ( w->panes[k]->id == id )
				{
					return w->panes[k];
				}
			}
		}
	}
	return NULL;
}

wt_window *srv_window_by_id( int id )
{
	wt_session *s;
	int i, j;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		for ( j = 0; j < s->nwins; j++ )
		{
			if ( s->wins[j]->id == id )
			{
				return s->wins[j];
			}
		}
	}
	return NULL;
}

wt_session *srv_session_by_id( int id )
{
	int i;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		if ( srv_state.sessions[i]->id == id )
		{
			return srv_state.sessions[i];
		}
	}
	return NULL;
}

int srv_pane_index( const wt_pane *p )
{
	int i;

	for ( i = 0; i < p->win->npanes; i++ )
	{
		if ( p->win->panes[i] == p )
		{
			return i + opt_num( "pane-base-index" );
		}
	}
	return -1;
}

void srv_pane_cwd( wt_pane *p, char *out, size_t size )
{
	if ( p->term->cwd[0] != '\0' )
	{
		util_strlcpy( out, p->term->cwd, size );
		return;
	}
	if ( p->pty != NULL && pty_get_cwd( p->pty, out, size ) == 0 && out[0] != '\0' )
	{
		return;
	}
	util_strlcpy( out, p->start_dir, size );
}

void srv_pane_write( wt_pane *p, const void *data, size_t len )
{
	if ( p->pty != NULL && len > 0 )
	{
		pty_write( p->pty, data, len );
	}
}

void srv_pane_key( wt_pane *p, key_code key )
{
	util_buf b;

	util_buf_init( &b );
	if ( key_encode( key, p->term->mode_cursor_keys, &b ) == 0 )
	{
		srv_pane_write( p, b.data, b.len );
	}
	util_buf_free( &b );
}

void srv_pane_paste( wt_pane *p, const char *text, int bracket, int raw )
{
	util_buf b;
	const char *s;

	util_buf_init( &b );
	bracket = bracket && p->term->mode_bracketed_paste;
	if ( bracket )
	{
		util_buf_adds( &b, "\x1b[200~" );
	}
	for ( s = text; *s != '\0'; s++ )
	{
		// Pasted text is data, never keystrokes: an ESC would end a
		// bracketed paste early ("\e[201~") or drive the line editor, and
		// other control characters (and C1 controls, U+0080-U+009F) act as
		// editing keys.  Only tab and line ends survive.
		if ( ( (unsigned char)*s < 0x20 && *s != '\t' && *s != '\n' && *s != '\r' ) || *s == 0x7F )
		{
			continue;
		}
		if ( (unsigned char)s[0] == 0xC2 && (unsigned char)s[1] >= 0x80 && (unsigned char)s[1] <= 0x9F )
		{
			s++;
			continue;
		}
		if ( *s == '\n' && !raw )
		{
			util_buf_addc( &b, '\r' );
		}
		else if ( *s == '\r' && s[1] == '\n' && !raw )
		{
			continue;  // "\r\n" is sent as a single Enter
		}
		else
		{
			util_buf_addc( &b, *s );
		}
	}
	if ( bracket )
	{
		util_buf_adds( &b, "\x1b[201~" );
	}
	srv_pane_write( p, b.data, b.len );
	util_buf_free( &b );
}

void srv_pane_paste_ask( wt_client *c, wt_pane *p, const char *text, int bracket, int raw )
{
	srv_paste_req *r;
	const char *s;
	char prompt[64];
	size_t len = strlen( text );
	int lines = 0;

	for ( s = text; *s != '\0'; s++ )
	{
		if ( *s == '\n' || ( *s == '\r' && s[1] != '\n' ) )
		{
			lines++;
		}
	}
	// Without bracketed paste every line end is an Enter, so a copied
	// "harmless" command with a hidden line break runs as soon as it lands.
	// Windows 10's pseudo console never passes the bracketed-paste request
	// through, so this is the normal case there.
	if ( c == NULL || !( c->flags & WT_CF_ATTACHED ) || lines == 0 || !opt_flag( "paste-confirm" )
	     || ( bracket && p->term->mode_bracketed_paste ) )
	{
		srv_pane_paste( p, text, bracket, raw );
		return;
	}
	if ( len > 0 && text[len - 1] != '\n' && text[len - 1] != '\r' )
	{
		lines++;  // the last line has no line end
	}
	r = util_malloc( sizeof *r + len + 1 );
	r->pane_id = p->id;
	r->bracket = bracket;
	r->raw = raw;
	memcpy( r->text, text, len + 1 );
	snprintf( prompt, sizeof prompt, "Paste %d lines? Each line end acts as Enter (y/n)", lines );
	menu_open_confirm_fn( c, prompt, srv_paste_confirmed, r );
}

void srv_client_send( wt_client *c, uint32_t type, const void *data, size_t len )
{
	srv_conn *cn = c->conn;
	proto_header h;

	if ( cn == NULL || cn->dead || cn->closing )
	{
		return;
	}
	h.type = type;
	h.len = (uint32_t)len;
	EnterCriticalSection( &cn->lock );
	if ( cn->outq.len + len > SRV_OUTQ_MAX )
	{
		// The client has not read anything for a long time (frames are
		// already skipped above SRV_OUTQ_SOFT): drop it rather than let
		// its queue take the server, and every session, down.
		util_buf_free( &cn->outq );
		util_buf_init( &cn->outq );
		InterlockedExchange( &cn->dead, 1 );
		LeaveCriticalSection( &cn->lock );
		CancelIoEx( cn->pipe, NULL );  // wakes the reader and the stuck writer
		SetEvent( cn->out_event );
		srv_log( "client %s stopped reading; disconnected", c->name );
		return;
	}
	util_buf_add( &cn->outq, &h, sizeof h );
	if ( len > 0 )
	{
		util_buf_add( &cn->outq, data, len );
	}
	LeaveCriticalSection( &cn->lock );
	SetEvent( cn->out_event );
}

void srv_client_exit( wt_client *c, int code, const char *msg )
{
	util_buf b;
	int32_t v = code;
	wt_session *s = ( c->flags & WT_CF_ATTACHED ) ? c->sess : NULL;

	if ( c->flags & WT_CF_GONE )
	{
		return;
	}
	util_buf_init( &b );
	util_buf_add( &b, &v, sizeof v );
	if ( msg != NULL )
	{
		util_buf_adds( &b, msg );
	}
	srv_client_send( c, PROTO_EXIT, b.data, b.len );
	util_buf_free( &b );
	c->flags |= WT_CF_GONE;
	c->flags &= ~WT_CF_ATTACHED;
	menu_close( c );
	if ( s != NULL )
	{
		srv_session_resize( s );
	}
}

void srv_client_attach( wt_client *c, wt_session *s )
{
	char *text;
	util_buf b;
	int i, first = !( c->flags & WT_CF_ATTACHED );

	if ( c->sess != NULL && c->sess != s && ( c->flags & WT_CF_ATTACHED ) )
	{
		c->last_sess = c->sess;
		c->sess->switched = 1;  // srv_track_windows(): this window shows another now
	}
	c->sess = s;
	c->flags |= WT_CF_ATTACHED;
	c->key_table[0] = '\0';
	c->repeat_until = 0;
	s->active_seq = ++srv_state.seq;
	c->active_seq = srv_state.seq;
	menu_close( c );
	if ( first )
	{
		srv_client_send( c, PROTO_ATTACH, NULL, 0 );
	}
	srv_session_resize( s );
	if ( c->last_sess != NULL )
	{
		srv_session_resize( c->last_sess );
	}
	if ( s->cur != NULL )
	{
		s->cur->flags &= ~( WT_WINF_BELL | WT_WINF_ACTIVITY );
	}
	srv_redraw_client( c );
	if ( srv_state.ncfg_errors > 0 )
	{
		util_buf_init( &b );
		for ( i = 0; i < srv_state.ncfg_errors; i++ )
		{
			util_buf_addf( &b, "%s\n", srv_state.cfg_errors[i] );
			free( srv_state.cfg_errors[i] );
		}
		free( srv_state.cfg_errors );
		srv_state.cfg_errors = NULL;
		srv_state.ncfg_errors = 0;
		text = util_buf_detach( &b );
		menu_open_view( c, text );
		free( text );
	}
}

void srv_client_detach( wt_client *c )
{
	char *msg;

	if ( !( c->flags & WT_CF_ATTACHED ) )
	{
		return;
	}
	msg = util_printf( "[detached (from session %s)]", c->sess != NULL ? c->sess->name : "?" );
	srv_client_exit( c, 0, msg );
	free( msg );
}

void srv_client_message( wt_client *c, const char *fmt, ... )
{
	va_list ap;
	int t;

	va_start( ap, fmt );
	free( c->message );
	c->message = util_vprintf( fmt, ap );
	va_end( ap );
	t = opt_num( "display-time" );
	c->message_until = util_now_ms() + (uint64_t)( t > 0 ? t : 3600000 );
	c->dirty = 1;
	srv_log( "%s", c->message );
}

void srv_redraw_client( wt_client *c )
{
	c->redraw = 1;
	c->dirty = 1;
}

void srv_redraw_session( wt_session *s )
{
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		if ( srv_state.clients[i]->sess == s )
		{
			srv_state.clients[i]->dirty = 1;
		}
	}
}

void srv_redraw_window( wt_window *w )
{
	wt_client *c;
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( c->sess != NULL && c->sess->cur == w )
		{
			c->dirty = 1;
		}
	}
}

void srv_redraw_all( void )
{
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		srv_state.clients[i]->dirty = 1;
	}
}

wt_pane *srv_client_pane( const wt_client *c )
{
	if ( c->sess == NULL || c->sess->cur == NULL )
	{
		return NULL;
	}
	return c->sess->cur->active;
}

void srv_buffer_push( const char *text, int to_clipboard )
{
	int limit = opt_num( "buffer-limit" );

	srv_state.buffers = util_realloc( srv_state.buffers,
	                                  (size_t)( srv_state.nbuffers + 1 ) * sizeof *srv_state.buffers );
	memmove( &srv_state.buffers[1], &srv_state.buffers[0],
	         (size_t)srv_state.nbuffers * sizeof *srv_state.buffers );
	srv_state.buffers[0] = util_strdup( text );
	srv_state.nbuffers++;
	while ( srv_state.nbuffers > limit && srv_state.nbuffers > 1 )
	{
		free( srv_state.buffers[--srv_state.nbuffers] );
	}
	if ( to_clipboard && strcmp( opt_str( "set-clipboard" ), "off" ) != 0 )
	{
		if ( clip_set( text ) != 0 )
		{
			srv_log( "could not set the Windows clipboard" );
		}
	}
}

void srv_log( const char *fmt, ... )
{
	va_list ap;
	char stamp[32];
	char *text;
	time_t now = time( NULL );
	int limit = opt_num( "message-limit" );

	va_start( ap, fmt );
	text = util_vprintf( fmt, ap );
	va_end( ap );
	strftime( stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", localtime( &now ) );
	srv_state.messages = util_realloc( srv_state.messages,
	                                   (size_t)( srv_state.nmessages + 1 ) * sizeof *srv_state.messages );
	srv_state.messages[srv_state.nmessages++] = util_printf( "%s %s", stamp, text );
	while ( srv_state.nmessages > limit && srv_state.nmessages > 0 )
	{
		free( srv_state.messages[0] );
		memmove( &srv_state.messages[0], &srv_state.messages[1],
		         (size_t)( srv_state.nmessages - 1 ) * sizeof *srv_state.messages );
		srv_state.nmessages--;
	}
	srv_debug( "%s", text );
	free( text );
}

void srv_changed( void )
{
	srv_state.save_at = util_now_ms() + SRV_SAVE_DELAY_MS;
}

int srv_load_config( const char *path, int quiet )
{
	cmd_ctx ctx;
	int rc;

	cmd_ctx_init( &ctx, NULL, CMD_CTX_CONFIG );
	rc = cmd_source( &ctx, path, quiet );
	cmd_ctx_finish( &ctx );
	cmd_ctx_free( &ctx );
	return rc;
}
