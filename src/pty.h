//  Description:
//
//		pty.h -- run a child process behind a Windows pseudo console (ConPTY).
//
//		The child sees a normal console; everything it draws arrives here as
//		a VT byte stream, and VT input we write is turned back into console
//		key events for it.  This is what lets cmd.exe and PowerShell, which
//		only speak the console API, live inside a pane next to MSYS2 bash.
//
//		Output is read by a private thread into a locked buffer and the
//		owner's wake event is signalled; the owner collects it with
//		pty_read() from its own thread.  Process exit also signals the wake
//		event.
//

#ifndef PTY_H
#define PTY_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "util.h"

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

typedef struct pty_proc pty_proc;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Check whether this Windows has the pseudo console API.
  * @retval 1 if available (Windows 10 1809 or later), 0 otherwise.
  */
int pty_available( void );

/**
  * @brief  Start a process inside a new pseudo console.
  * @param  cmdline Full command line (program and arguments).
  * @param  cwd Starting directory, or NULL to inherit.
  * @param  env Environment block (CREATE_UNICODE_ENVIRONMENT layout), or
  *         NULL to inherit.
  * @param  cols Console width.
  * @param  rows Console height.
  * @param  wake Event to signal when output arrives or the process exits.
  * @param  out Receives the new handle.
  * @retval 0 on success, -1 no ConPTY support, -2 pipe creation failed,
  *         -3 pseudo console creation failed, -4 the process could not be
  *         started (GetLastError() tells why).
  */
int pty_spawn( const wchar_t *cmdline, const wchar_t *cwd, const wchar_t *env,
               int cols, int rows, HANDLE wake, pty_proc **out );

/**
  * @brief  Move all output received so far into a buffer.
  * @param  p Pseudo console.
  * @param  out Buffer to append to.
  * @retval Number of bytes appended.
  */
size_t pty_read( pty_proc *p, util_buf *out );

/**
  * @brief  Send input (VT sequences / UTF-8 text) to the child.
  * @param  p Pseudo console.
  * @param  data Bytes.
  * @param  len Number of bytes.
  * @retval 0 on success, -1 if the write failed.
  */
int pty_write( pty_proc *p, const void *data, size_t len );

/**
  * @brief  Resize the pseudo console.
  * @param  p Pseudo console.
  * @param  cols New width.
  * @param  rows New height.
  * @retval 0 on success, -1 on failure.
  */
int pty_resize( pty_proc *p, int cols, int rows );

/**
  * @brief  Check whether the child process has exited.
  * @param  p Pseudo console.
  * @param  code Receives the exit code if it has, may be NULL.
  * @retval 1 if exited, 0 if still running.
  */
int pty_exited( pty_proc *p, DWORD *code );

/**
  * @brief  Process id of the child.
  * @param  p Pseudo console.
  * @retval Process id.
  */
DWORD pty_pid( const pty_proc *p );

/**
  * @brief  Process handle of the child (owned by the pty; do not close).
  * @param  p Pseudo console.
  * @retval Process handle.
  */
HANDLE pty_process( const pty_proc *p );

/**
  * @brief  Read the child's current working directory from its PEB.
  *
  * Works for any process we started (we hold a full-access handle).  cmd and
  * MSYS2 bash keep the Win32 directory in step with cd; PowerShell does not
  * on its own, which is why its profile wrapper updates it from the prompt.
  *
  * @param  p Pseudo console.
  * @param  out Receives the directory as UTF-8, without a trailing
  *         backslash unless it is a drive root.
  * @param  size Size of out.
  * @retval 0 on success, -1 if it could not be read.
  */
int pty_get_cwd( const pty_proc *p, char *out, size_t size );

/**
  * @brief  Read any process's command line from its PEB.
  *
  * Used for the programs running inside a pane's shell (ssh), which the
  * server did not start itself; they belong to the same user, so they can
  * be opened for reading.
  *
  * @param  pid Process id.
  * @param  created Its creation time as pty_console_host() reported it, or 0;
  *         a different process that has reused the pid is not read.
  * @retval Newly allocated UTF-8 command line, or NULL if it could not be
  *         read.
  */
char *pty_command_line( DWORD pid, uint64_t created );

/**
  * @brief  Which console host a process is attached to, and when it started.
  *
  * Every process in a pane shares the pane's pseudo console host, however
  * it was started.  That finds programs the parent links cannot: MSYS2's
  * exec leaves the new program's parent pointing at a process that has
  * already exited.
  *
  * @param  pid Process id.
  * @param  created Receives the creation time (FILETIME units), may be NULL.
  * @retval The console host's process id, or 0 if unknown.
  */
DWORD pty_console_host( DWORD pid, uint64_t *created );

/**
  * @brief  Ask an MSYS2 or Cygwin program to quit with SIGTERM.
  *
  * Such a program keeps its terminal settings in the runtime, not in the
  * console: ssh ended by TerminateProcess leaves echo off (it was at a
  * password prompt, or in raw mode), and bash in that pane then shows
  * nothing that is typed.  SIGTERM lets ssh put the terminal back itself.
  * The signal is sent by the kill.exe beside the program, which is not
  * waited for.
  *
  * @param  pid Process id.
  * @param  created Its creation time as pty_console_host() reported it.
  * @retval 0 the signal is on its way, -1 not an MSYS2 / Cygwin program
  *         (or no kill.exe beside it), -2 not running or a different process.
  */
int pty_signal_term( DWORD pid, uint64_t created );

/**
  * @brief  End a program running in a pane's shell (disconnect-programs).
  *
  * Only the very process that was seen: if it has exited and its pid been
  * reused, the creation time differs and nothing is ended.
  *
  * @param  pid Process id.
  * @param  created Its creation time as pty_console_host() reported it.
  * @retval 0 ended, -1 not running (or not ours to end), -2 a different
  *         process or the creation time is unknown, -3 TerminateProcess failed.
  */
int pty_terminate( DWORD pid, uint64_t created );

/**
  * @brief  Shut the pseudo console down and free the handle.
  *
  * Teardown runs on a background thread because ClosePseudoConsole can
  * block until the console host has flushed its last output; the caller
  * must not use p afterwards.
  *
  * @param  p Pseudo console, may be NULL.
  * @param  kill Non-zero to terminate the child process first.
  * @retval None.
  */
void pty_close( pty_proc *p, int kill );

/**
  * @brief  Wait for background teardowns started by pty_close() to finish.
  *
  * Called before the server exits so every console host gets closed
  * properly and takes its child processes with it.
  *
  * @param  ms Maximum time to wait in milliseconds.
  * @retval None.
  */
void pty_wait_teardowns( int ms );

#endif  // PTY_H
