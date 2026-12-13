//  Description:
//
//		pty.c -- run a child process behind a Windows pseudo console (ConPTY).
//
//		The ConPTY functions are looked up at run time rather than linked,
//		so the program still starts (and says why it cannot work) on a
//		Windows older than 10 1809, and so older MinGW headers that lack the
//		declarations do not matter.
//
//		Two details matter for correctness:
//
//		  - Our copies of the pipe ends handed to the pseudo console must be
//		    closed, otherwise the reader never sees end-of-file when the
//		    console host exits.
//		  - The standard handles in STARTUPINFO are set to invalid values.
//		    Without that, a child can inherit the server's own (redirected)
//		    standard handles instead of the pseudo console's.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdlib.h>
#include <string.h>

#include "pty.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define PTY_READ_SIZE        65536
#define PTY_ATTR_PSEUDOCON   0x00020016  // PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PTY_MAX_PENDING      ( 16u * 1024u * 1024u )  // drop output beyond this backlog

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

typedef void *pty_hpcon;

typedef HRESULT ( WINAPI *pty_create_fn )( COORD, HANDLE, HANDLE, DWORD, pty_hpcon * );
typedef HRESULT ( WINAPI *pty_resize_fn )( pty_hpcon, COORD );
typedef void ( WINAPI *pty_close_fn )( pty_hpcon );
typedef LONG ( WINAPI *pty_ntqip_fn )( HANDLE, ULONG, PVOID, ULONG, PULONG );

struct pty_proc
{
	pty_hpcon         hpc;
	HANDLE            in_write;   // our end of the child's input
	HANDLE            out_read;   // our end of the child's output
	HANDLE            process;
	HANDLE            reader;     // reader thread
	HANDLE            exit_wait;  // RegisterWaitForSingleObject handle
	HANDLE            wake;
	DWORD             pid;
	CRITICAL_SECTION  lock;
	util_buf          pending;
	volatile LONG     exited;
	int               kill;
};

typedef struct
{
	PVOID     reserved1;
	PVOID     peb;
	PVOID     reserved2[2];
	ULONG_PTR pid;
	PVOID     reserved3;
} pty_basic_info;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static pty_create_fn pty_create_pc;
static pty_resize_fn pty_resize_pc;
static pty_close_fn  pty_close_pc;
static pty_ntqip_fn  pty_ntqip;
static int           pty_loaded;
static volatile LONG pty_teardowns;  // background teardowns still running

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void pty_load( void );
static void pty_symbol( HMODULE mod, const char *name, void *out, size_t size );
static DWORD WINAPI pty_reader_main( LPVOID arg );
static VOID CALLBACK pty_exit_cb( PVOID arg, BOOLEAN timed_out );
static DWORD WINAPI pty_teardown_main( LPVOID arg );
static void pty_free( pty_proc *p );
static wchar_t *pty_peb_string( HANDLE process, size_t off64, size_t off32 );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Look up the pseudo console and NT functions once.
  * @retval None.
  */
static void pty_load( void )
{
	HMODULE k32, nt;

	if ( pty_loaded )
	{
		return;
	}
	pty_loaded = 1;
	k32 = GetModuleHandleW( L"kernel32.dll" );
	if ( k32 != NULL )
	{
		pty_symbol( k32, "CreatePseudoConsole", &pty_create_pc, sizeof pty_create_pc );
		pty_symbol( k32, "ResizePseudoConsole", &pty_resize_pc, sizeof pty_resize_pc );
		pty_symbol( k32, "ClosePseudoConsole", &pty_close_pc, sizeof pty_close_pc );
	}
	nt = GetModuleHandleW( L"ntdll.dll" );
	if ( nt != NULL )
	{
		pty_symbol( nt, "NtQueryInformationProcess", &pty_ntqip, sizeof pty_ntqip );
	}
}

/**
  * @brief  Look up a DLL export into a typed function pointer.
  *
  * Copying the bytes avoids the function / object pointer cast that ISO C
  * does not allow; both are the same size on Windows.
  *
  * @param  mod Module.
  * @param  name Export name.
  * @param  out Function pointer variable to fill (left NULL if missing).
  * @param  size Size of that variable.
  * @retval None.
  */
static void pty_symbol( HMODULE mod, const char *name, void *out, size_t size )
{
	FARPROC fp = GetProcAddress( mod, name );

	if ( fp != NULL && size == sizeof fp )
	{
		memcpy( out, &fp, sizeof fp );
	}
}

/**
  * @brief  Reader thread: copy child output into the pending buffer.
  * @param  arg The pty_proc.
  * @retval 0.
  */
static DWORD WINAPI pty_reader_main( LPVOID arg )
{
	pty_proc *p = arg;
	char *buf = util_malloc( PTY_READ_SIZE );
	DWORD n;

	for ( ;; )
	{
		if ( !ReadFile( p->out_read, buf, PTY_READ_SIZE, &n, NULL ) || n == 0 )
		{
			break;
		}
		EnterCriticalSection( &p->lock );
		// A pane nobody drains (server stalled) must not eat all memory.
		if ( p->pending.len < PTY_MAX_PENDING )
		{
			util_buf_add( &p->pending, buf, n );
		}
		LeaveCriticalSection( &p->lock );
		SetEvent( p->wake );
	}
	free( buf );
	return 0;
}

/**
  * @brief  Thread-pool callback run when the child process exits.
  * @param  arg The pty_proc.
  * @param  timed_out Unused (the wait is infinite).
  * @retval None.
  */
static VOID CALLBACK pty_exit_cb( PVOID arg, BOOLEAN timed_out )
{
	pty_proc *p = arg;

	(void)timed_out;
	InterlockedExchange( &p->exited, 1 );
	SetEvent( p->wake );
}

/**
  * @brief  Background teardown: close the console, drain, free.
  * @param  arg The pty_proc.
  * @retval 0.
  */
static DWORD WINAPI pty_teardown_main( LPVOID arg )
{
	pty_proc *p = arg;

	if ( p->kill && p->process != NULL )
	{
		TerminateProcess( p->process, 1 );
	}
	if ( p->hpc != NULL && pty_close_pc != NULL )
	{
		pty_close_pc( p->hpc );
		p->hpc = NULL;
	}
	if ( p->in_write != NULL )
	{
		CloseHandle( p->in_write );
		p->in_write = NULL;
	}
	if ( p->reader != NULL )
	{
		if ( WaitForSingleObject( p->reader, 5000 ) == WAIT_TIMEOUT )
		{
			CancelSynchronousIo( p->reader );
			if ( WaitForSingleObject( p->reader, 2000 ) == WAIT_TIMEOUT )
			{
				// The reader is still alive (a console program keeps the
				// pseudo console open): it would use the structure after
				// a free, so leave it allocated.  A rare, small leak.
				InterlockedDecrement( &pty_teardowns );
				return 0;
			}
		}
	}
	pty_free( p );
	InterlockedDecrement( &pty_teardowns );
	return 0;
}

/**
  * @brief  Release every handle and the structure itself.
  * @param  p Pseudo console; the reader thread must have finished.
  * @retval None.
  */
static void pty_free( pty_proc *p )
{
	if ( p->reader != NULL )
	{
		CloseHandle( p->reader );
	}
	if ( p->out_read != NULL )
	{
		CloseHandle( p->out_read );
	}
	if ( p->in_write != NULL )
	{
		CloseHandle( p->in_write );
	}
	if ( p->process != NULL )
	{
		CloseHandle( p->process );
	}
	DeleteCriticalSection( &p->lock );
	util_buf_free( &p->pending );
	free( p );
}

/**
  * @brief  Read a UNICODE_STRING from a process's RTL_USER_PROCESS_PARAMETERS.
  *
  * The PEB holds a pointer to the parameters block, which holds the
  * strings (current directory, command line); every offset differs
  * between the 32- and 64-bit layouts, so both are passed in.
  *
  * @param  process Handle with query and VM-read access.
  * @param  off64 Offset of the string in the 64-bit parameters block.
  * @param  off32 Offset of the string in the 32-bit parameters block.
  * @retval Newly allocated NUL-terminated copy, or NULL on failure.
  */
static wchar_t *pty_peb_string( HANDLE process, size_t off64, size_t off32 )
{
	pty_basic_info info;
	unsigned char ustr[16];
	SIZE_T got;
	ULONG len;
	PVOID params, buf;
	USHORT bytes;
	wchar_t *w;

	pty_load();
	if ( pty_ntqip == NULL )
	{
		return NULL;
	}
	if ( pty_ntqip( process, 0, &info, sizeof info, &len ) != 0 || info.peb == NULL )
	{
		return NULL;
	}
	if ( !ReadProcessMemory( process, (char *)info.peb + ( sizeof( void * ) == 8 ? 0x20 : 0x10 ),
	                         &params, sizeof params, &got ) || params == NULL )
	{
		return NULL;
	}
	if ( !ReadProcessMemory( process, (char *)params + ( sizeof( void * ) == 8 ? off64 : off32 ),
	                         ustr, sizeof( void * ) == 8 ? 16 : 8, &got ) )
	{
		return NULL;
	}
	memcpy( &bytes, ustr, sizeof bytes );
	memcpy( &buf, ustr + ( sizeof( void * ) == 8 ? 8 : 4 ), sizeof buf );
	if ( bytes == 0 || bytes > 32766 || buf == NULL )
	{
		return NULL;
	}
	w = util_calloc( (size_t)bytes / 2 + 1, sizeof *w );
	if ( !ReadProcessMemory( process, buf, w, bytes, &got ) )
	{
		free( w );
		return NULL;
	}
	return w;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

int pty_available( void )
{
	pty_load();
	return pty_create_pc != NULL && pty_resize_pc != NULL && pty_close_pc != NULL;
}

int pty_spawn( const wchar_t *cmdline, const wchar_t *cwd, const wchar_t *env,
               int cols, int rows, HANDLE wake, pty_proc **out )
{
	HANDLE in_read = NULL, out_write = NULL;
	STARTUPINFOEXW si;
	PROCESS_INFORMATION pi;
	SIZE_T attr_size = 0;
	wchar_t *cmd;
	pty_proc *p;
	COORD size;
	BOOL ok;

	*out = NULL;
	if ( !pty_available() )
	{
		return -1;
	}
	p = util_calloc( 1, sizeof *p );
	InitializeCriticalSection( &p->lock );
	util_buf_init( &p->pending );
	p->wake = wake;

	if ( !CreatePipe( &in_read, &p->in_write, NULL, 0 )
	  || !CreatePipe( &p->out_read, &out_write, NULL, 0 ) )
	{
		if ( in_read != NULL )
		{
			CloseHandle( in_read );
		}
		pty_free( p );
		return -2;
	}

	size.X = (SHORT)( cols < 1 ? 1 : cols );
	size.Y = (SHORT)( rows < 1 ? 1 : rows );
	if ( FAILED( pty_create_pc( size, in_read, out_write, 0, &p->hpc ) ) )
	{
		CloseHandle( in_read );
		CloseHandle( out_write );
		p->hpc = NULL;
		pty_free( p );
		return -3;
	}
	// The pseudo console holds its own duplicates now.
	CloseHandle( in_read );
	CloseHandle( out_write );

	memset( &si, 0, sizeof si );
	si.StartupInfo.cb = sizeof si;
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = INVALID_HANDLE_VALUE;
	si.StartupInfo.hStdOutput = INVALID_HANDLE_VALUE;
	si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
	InitializeProcThreadAttributeList( NULL, 1, 0, &attr_size );
	si.lpAttributeList = util_malloc( attr_size );
	if ( !InitializeProcThreadAttributeList( si.lpAttributeList, 1, 0, &attr_size )
	  || !UpdateProcThreadAttribute( si.lpAttributeList, 0, PTY_ATTR_PSEUDOCON,
	                                 p->hpc, sizeof p->hpc, NULL, NULL ) )
	{
		free( si.lpAttributeList );
		pty_close_pc( p->hpc );
		p->hpc = NULL;
		pty_free( p );
		return -3;
	}

	// CreateProcessW may write into the command line buffer.
	cmd = util_malloc( ( wcslen( cmdline ) + 1 ) * sizeof *cmd );
	wcscpy( cmd, cmdline );
	memset( &pi, 0, sizeof pi );
	ok = CreateProcessW( NULL, cmd, NULL, NULL, FALSE,
	                     EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
	                     (LPVOID)env, ( cwd != NULL && cwd[0] != 0 ) ? cwd : NULL,
	                     &si.StartupInfo, &pi );
	free( cmd );
	DeleteProcThreadAttributeList( si.lpAttributeList );
	free( si.lpAttributeList );
	if ( !ok )
	{
		DWORD err = GetLastError();

		pty_close_pc( p->hpc );
		p->hpc = NULL;
		pty_free( p );
		SetLastError( err );
		return -4;
	}
	CloseHandle( pi.hThread );
	p->process = pi.hProcess;
	p->pid = pi.dwProcessId;

	p->reader = CreateThread( NULL, 0, pty_reader_main, p, 0, NULL );
	RegisterWaitForSingleObject( &p->exit_wait, p->process, pty_exit_cb, p,
	                             INFINITE, WT_EXECUTEONLYONCE );
	*out = p;
	return 0;
}

size_t pty_read( pty_proc *p, util_buf *out )
{
	size_t n;

	EnterCriticalSection( &p->lock );
	n = p->pending.len;
	if ( n > 0 )
	{
		util_buf_add( out, p->pending.data, n );
		util_buf_reset( &p->pending );
	}
	LeaveCriticalSection( &p->lock );
	return n;
}

int pty_write( pty_proc *p, const void *data, size_t len )
{
	const char *s = data;
	DWORD n;

	while ( len > 0 )
	{
		if ( !WriteFile( p->in_write, s, (DWORD)( len > 65536 ? 65536 : len ), &n, NULL ) )
		{
			return -1;
		}
		s += n;
		len -= n;
	}
	return 0;
}

int pty_resize( pty_proc *p, int cols, int rows )
{
	COORD size;

	size.X = (SHORT)( cols < 1 ? 1 : cols );
	size.Y = (SHORT)( rows < 1 ? 1 : rows );
	if ( p->hpc == NULL || FAILED( pty_resize_pc( p->hpc, size ) ) )
	{
		return -1;
	}
	return 0;
}

int pty_exited( pty_proc *p, DWORD *code )
{
	if ( !p->exited )
	{
		return 0;
	}
	if ( code != NULL && !GetExitCodeProcess( p->process, code ) )
	{
		*code = 0;
	}
	return 1;
}

DWORD pty_pid( const pty_proc *p )
{
	return p->pid;
}

HANDLE pty_process( const pty_proc *p )
{
	return p->process;
}

int pty_get_cwd( const pty_proc *p, char *out, size_t size )
{
	wchar_t *w;
	char *s;
	size_t n;

	if ( p->exited )
	{
		return -1;
	}
	// RTL_USER_PROCESS_PARAMETERS.CurrentDirectory.DosPath
	w = pty_peb_string( p->process, 0x38, 0x24 );
	if ( w == NULL )
	{
		return -1;
	}
	s = util_from_wide( w );
	free( w );
	n = strlen( s );
	// Keep "C:\" but drop the trailing backslash of "C:\dir\".
	if ( n > 3 && s[n - 1] == '\\' )
	{
		s[n - 1] = '\0';
	}
	util_strlcpy( out, s, size );
	free( s );
	return 0;
}

char *pty_command_line( DWORD pid, uint64_t created )
{
	FILETIME t[4];
	HANDLE h;
	wchar_t *w;
	char *s;

	h = OpenProcess( PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid );
	if ( h == NULL )
	{
		return NULL;
	}
	// The pid was found in an earlier snapshot; if that process has gone and
	// the number was reused, this is somebody else's command line.
	if ( created != 0 && ( !GetProcessTimes( h, &t[0], &t[1], &t[2], &t[3] )
	                       || ( ( (uint64_t)t[0].dwHighDateTime << 32 ) | t[0].dwLowDateTime ) != created ) )
	{
		CloseHandle( h );
		return NULL;
	}
	// RTL_USER_PROCESS_PARAMETERS.CommandLine
	w = pty_peb_string( h, 0x70, 0x40 );
	CloseHandle( h );
	if ( w == NULL )
	{
		return NULL;
	}
	s = util_from_wide( w );
	free( w );
	return s;
}

DWORD pty_console_host( DWORD pid, uint64_t *created )
{
	FILETIME t[4];
	ULONG_PTR host = 0;
	ULONG len;
	HANDLE h;

	pty_load();
	if ( created != NULL )
	{
		*created = 0;
	}
	if ( pty_ntqip == NULL )
	{
		return 0;
	}
	h = OpenProcess( PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid );
	if ( h == NULL )
	{
		return 0;
	}
	// ProcessConsoleHostProcess; the low two bits are flags, not part of the id.
	if ( pty_ntqip( h, 49, &host, sizeof host, &len ) != 0 )
	{
		host = 0;
	}
	if ( created != NULL && GetProcessTimes( h, &t[0], &t[1], &t[2], &t[3] ) )
	{
		*created = ( (uint64_t)t[0].dwHighDateTime << 32 ) | t[0].dwLowDateTime;
	}
	CloseHandle( h );
	return (DWORD)( host & ~(ULONG_PTR)3 );
}

int pty_signal_term( DWORD pid, uint64_t created )
{
	static const wchar_t *runtimes[] = { L"msys-2.0.dll", L"cygwin1.dll" };
	wchar_t image[MAX_PATH], path[MAX_PATH + 32], line[MAX_PATH + 64], *slash;
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	FILETIME t[4];
	DWORD n = MAX_PATH;
	HANDLE h;
	size_t i;
	int found = 0;

	if ( created == 0 )
	{
		return -2;
	}
	h = OpenProcess( PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid );
	if ( h == NULL )
	{
		return -2;
	}
	if ( !GetProcessTimes( h, &t[0], &t[1], &t[2], &t[3] )
	  || ( ( (uint64_t)t[0].dwHighDateTime << 32 ) | t[0].dwLowDateTime ) != created
	  || !QueryFullProcessImageNameW( h, 0, image, &n ) )
	{
		CloseHandle( h );
		return -2;
	}
	CloseHandle( h );

	// An MSYS2 or Cygwin program has its runtime DLL beside it, and the
	// kill.exe that can signal it by Windows pid ships in the same folder.
	slash = wcsrchr( image, L'\\' );
	if ( slash == NULL )
	{
		return -1;
	}
	slash[1] = L'\0';
	for ( i = 0; i < sizeof runtimes / sizeof runtimes[0] && !found; i++ )
	{
		_snwprintf( path, sizeof path / sizeof path[0], L"%ls%ls", image, runtimes[i] );
		path[sizeof path / sizeof path[0] - 1] = L'\0';
		found = GetFileAttributesW( path ) != INVALID_FILE_ATTRIBUTES;
	}
	_snwprintf( path, sizeof path / sizeof path[0], L"%lskill.exe", image );
	path[sizeof path / sizeof path[0] - 1] = L'\0';
	if ( !found || GetFileAttributesW( path ) == INVALID_FILE_ATTRIBUTES )
	{
		return -1;
	}
	_snwprintf( line, sizeof line / sizeof line[0], L"\"%ls\" -W -s TERM %lu", path, (unsigned long)pid );
	line[sizeof line / sizeof line[0] - 1] = L'\0';
	memset( &si, 0, sizeof si );
	si.cb = sizeof si;
	if ( !CreateProcessW( path, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi ) )
	{
		return -1;
	}
	// Not waited for: the caller checks later whether the program has gone.
	CloseHandle( pi.hThread );
	CloseHandle( pi.hProcess );
	return 0;
}

int pty_terminate( DWORD pid, uint64_t created )
{
	FILETIME t[4];
	HANDLE h;
	int rc;

	if ( created == 0 )
	{
		return -2;  // never end a process that cannot be told from a successor
	}
	h = OpenProcess( PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid );
	if ( h == NULL )
	{
		return -1;
	}
	if ( !GetProcessTimes( h, &t[0], &t[1], &t[2], &t[3] )
	  || ( ( (uint64_t)t[0].dwHighDateTime << 32 ) | t[0].dwLowDateTime ) != created )
	{
		CloseHandle( h );
		return -2;
	}
	rc = TerminateProcess( h, 1 ) ? 0 : -3;
	CloseHandle( h );
	return rc;
}

void pty_close( pty_proc *p, int kill )
{
	HANDLE t;

	if ( p == NULL )
	{
		return;
	}
	if ( p->exit_wait != NULL )
	{
		// Blocks until a running callback has finished, so it cannot touch p later.
		UnregisterWaitEx( p->exit_wait, INVALID_HANDLE_VALUE );
		p->exit_wait = NULL;
	}
	p->kill = kill;
	InterlockedIncrement( &pty_teardowns );
	t = CreateThread( NULL, 0, pty_teardown_main, p, 0, NULL );
	if ( t == NULL )
	{
		pty_teardown_main( p );
		return;
	}
	CloseHandle( t );
}

void pty_wait_teardowns( int ms )
{
	uint64_t end = util_now_ms() + (uint64_t)ms;

	while ( pty_teardowns > 0 && util_now_ms() < end )
	{
		Sleep( 20 );
	}
}
