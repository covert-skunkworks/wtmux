//  Description:
//
//		wtmux.h -- the server's data model and the operations on it.
//
//		Structure (as in tmux):
//
//		  server
//		    sessions[]          a named set of windows, attached to 0+ clients
//		      windows[]         one screen-sized area, sorted by index
//		        panes[]         one child process each, laid out by a lay_cell tree
//		    clients[]           connections from wtmux.exe processes; an
//		                        attached client draws one session
//
//		Everything here is owned by the server's main thread.  Other threads
//		(pipe I/O, pseudo console readers) only ever hand data over through
//		locked queues and the wake event, so none of these structures need
//		locking.
//
//		The functions declared here live in server.c (srv_), input.c (inp_)
//		and save.c (save_).
//

#ifndef WTMUX_H
#define WTMUX_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdint.h>
#include <time.h>

#include "keys.h"
#include "layout.h"
#include "proto.h"
#include "pty.h"
#include "util.h"
#include "version.h"
#include "vt.h"

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define WT_PATH_MAX       1024
#define WT_NAME_MAX       128
#define WT_MAX_COLS       2000   // largest client / session size accepted
#define WT_MAX_ROWS       1000

// wt_window.flags
#define WT_WINF_BELL      0x01
#define WT_WINF_ACTIVITY  0x02

// wt_client.flags
#define WT_CF_ATTACHED    0x01  // interactive: draws a session
#define WT_CF_TTY         0x02  // the client process has a console
#define WT_CF_GONE        0x04  // connection lost or closing
#define WT_CF_CLOSING     0x08  // its console window's close button was clicked

// wt_client.drag
#define WT_DRAG_NONE      0
#define WT_DRAG_BORDER    1  // resizing panes by dragging a border
#define WT_DRAG_SELECT    2  // selecting text in copy mode
#define WT_DRAG_PASS      3  // the pane's program owns the mouse
#define WT_DRAG_CLICK     4  // pressed on a pane; becomes SELECT on motion

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

typedef struct wt_pane    wt_pane;
typedef struct wt_window  wt_window;
typedef struct wt_session wt_session;
typedef struct wt_client  wt_client;

struct copy_mode;
struct menu_overlay;
struct srv_conn;

/** One pane: a child process, its terminal emulator and its place on screen. */
struct wt_pane
{
	int                id;          // %id, unique for the server's lifetime
	wt_window         *win;
	int                xoff, yoff;  // position within the window
	int                sx, sy;      // size
	vt_term           *term;
	pty_proc          *pty;         // NULL before start and once dead
	int                pty_sx, pty_sy; // size the pseudo console was last given
	uint64_t           pty_sized_at;   // ... and when
	uint64_t           pty_size_due;   // a newer size waits until then (0 = none)
	char               profile[32]; // shell profile name
	char              *command;     // explicit command (NULL = interactive shell)
	char               start_dir[WT_PATH_MAX];
	char               proc_name[64];  // foreground program, for automatic-rename
	char              *resume;      // restore-programs command running in the shell, saved with the pane
	DWORD              resume_pid;  // process resume was read from
	uint64_t           resume_created; // its creation time: a reused pid is never ended
	uint64_t           resume_end_at;  // being ended (disconnect-programs): forced after this
	char              *resume_type; // restored pane: type this once the shell's prompt is up
	uint64_t           resume_keep; // keep resume until then even if the program is not seen
	uint64_t           started_at;  // when the process was started
	uint64_t           output_at;   // last output from the process
	struct copy_mode  *copy;        // non-NULL while in copy mode
	int                dead;        // child exited (remain-on-exit)
	DWORD              exit_code;
	uint64_t           exit_at;     // when to handle a seen exit (after the last output drains)
	uint64_t           active_seq;  // when it was last the active pane
	util_buf           scratch;     // output collected from the pty
};

/** One window: a set of panes sharing the screen. */
struct wt_window
{
	int           id;            // @id
	int           idx;           // index in the session
	char          name[WT_NAME_MAX];
	int           auto_rename;   // follow the active pane's program name
	wt_session   *sess;
	wt_pane     **panes;         // in pane-index order
	int           npanes;
	wt_pane      *active;
	wt_pane      *last;          // previously active pane
	lay_cell     *root;
	int           sx, sy;
	wt_pane      *zoomed;        // non-NULL while a pane is zoomed
	int           layout_idx;    // last preset applied, for next-layout
	int           flags;         // WT_WINF_*
	uint64_t      active_seq;
};

/** One session: an ordered set of windows. */
struct wt_session
{
	int           id;            // $id
	char          name[64];
	wt_window   **wins;          // sorted by idx
	int           nwins;
	wt_window    *cur;
	wt_window    *last;
	int           sx, sy;        // size of the window area
	time_t        created;
	uint64_t      active_seq;
	char          start_dir[WT_PATH_MAX];
	int           reopen;        // its window opens at the next start: it had one when they closed
	int           was_shown;     // a window showed it at the last srv_track_windows()
	int           switched;      // a window went from it to another session
	uint64_t      opening_until; // a window for it is being opened (srv_open_windows())
};

/** Column range of one window in a client's status line, for mouse clicks. */
typedef struct
{
	int  x0, x1;  // [x0, x1)
	int  wid;     // window id (an id, not a pointer: the window may go before the next render)
} wt_status_range;

/** A connection from a wtmux.exe process. */
struct wt_client
{
	int                   id;
	struct srv_conn      *conn;
	int                   flags;         // WT_CF_*
	char                  name[32];
	time_t                created;
	wt_session           *sess;
	wt_session           *last_sess;
	int                   sx, sy;        // terminal size
	char                  cwd[WT_PATH_MAX];
	int                   env_pane;      // %id from WTMUX_PANE, -1 if none
	uint64_t              active_seq;

	char                  key_table[32]; // "" means root
	uint64_t              repeat_until;  // bind -r keys accepted until then
	uint32_t              surrogate;     // pending UTF-16 high surrogate

	char                 *message;       // status line message
	uint64_t              message_until;
	struct menu_overlay  *overlay;       // menu / prompt / chooser, if any

	vt_cell              *frame;         // what the terminal shows now
	int                   frame_sx, frame_sy;
	int                   redraw;        // repaint everything next time
	int                   dirty;         // something changed
	uint64_t              last_render;
	int                   cursor_style;  // DECSCUSR sent to the terminal
	char                  title[256];    // set-titles: last title sent
	wt_status_range       ranges[64];
	int                   nranges;

	uint32_t              mouse_buttons; // previous dwButtonState
	int                   drag;          // WT_DRAG_*
	int                   drag_win;      // window id of a border drag (the border is re-found each motion)
	int                   drag_button;   // button held for WT_DRAG_PASS
	wt_pane              *drag_pane;
	int                   drag_x, drag_y;
	uint64_t              click_time;
	int                   click_x, click_y, click_count;
};

/** Global server state. */
typedef struct
{
	wt_session  **sessions;
	int           nsessions;
	wt_client   **clients;
	int           nclients;
	int           next_session_id, next_window_id, next_pane_id, next_client_id;
	char        **buffers;       // paste buffers, [0] is the newest
	int           nbuffers;
	char        **messages;      // show-messages log, oldest first
	int           nmessages;
	char        **cfg_errors;    // config errors, shown to the first client
	int           ncfg_errors;
	HANDLE        wake;          // signalled by every I/O thread
	int           exiting;
	int           had_session;
	uint64_t      started;
	uint64_t      seq;           // activity counter for "most recent" choices
	char          socket[64];
	wchar_t       pipe_name[160];
	char          home[WT_PATH_MAX];    // %WTMUX_HOME% or %USERPROFILE%\.wtmux
	char          config[WT_PATH_MAX];
	uint64_t      save_at;       // pending auto-save time, 0 = none
	uint64_t      next_save;     // next periodic save
	char         *last_saved;    // text of the last save, to skip identical writes
	int           ending;        // Windows is logging off / shutting down: stop saving
	int           debug;         // WTMUX_DEBUG_LOG is set
} wt_server;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

extern wt_server srv_state;

/**
  * @brief  Run the server until it exits.
  * @param  socket Socket name (-L).
  * @param  config Config file to load, or NULL for the default.
  * @retval Process exit code.
  */
int srv_run( const char *socket, const char *config );

/**
  * @brief  Stop accepting connections, ahead of the server exiting.
  *
  * Returns once no pipe instance is listening, so a client started after
  * this cannot reach the exiting server and starts a new one instead.
  * Safe to call more than once.
  *
  * @retval None.
  */
void srv_stop_listening( void );

/**
  * @brief  Build the pipe name for a socket name.
  * @param  socket Socket name (-L), "default" normally.
  * @param  out Receives the pipe name.
  * @param  n Size of out in characters.
  * @retval None.
  */
void srv_pipe_name( const char *socket, wchar_t *out, size_t n );

/**
  * @brief  Whether a connected server pipe belongs to the current user.
  *
  * Anyone can create a pipe with any free name, so another user on the
  * machine could create wtmux's pipe before the real server does and
  * collect everything typed into it.  The real server makes the user the
  * pipe's owner; a client checks that before sending anything.
  *
  * @param  pipe Client end of the pipe.
  * @retval 1 if the owner is this user, 0 otherwise.
  */
int srv_pipe_owner_ok( HANDLE pipe );

/**
  * @brief  Find wtmux's home directory (%WTMUX_HOME% or %USERPROFILE%\.wtmux).
  * @param  out Receives the path.
  * @param  size Size of out.
  * @retval None.
  */
void srv_home_dir( char *out, size_t size );

// --- sessions ---------------------------------------------------------------

/**
  * @brief  Create an empty session (no windows yet).
  * @param  name Name, or NULL / "" to number it automatically.
  * @param  cwd Start directory, may be NULL.
  * @param  sx Width of the window area.
  * @param  sy Height of the window area.
  * @retval New session.
  */
wt_session *srv_session_create( const char *name, const char *cwd, int sx, int sy );

/**
  * @brief  Destroy a session, its windows and panes; attached clients are
  *         moved to another session or detached.
  * @param  s Session.
  * @retval None.
  */
void srv_session_destroy( wt_session *s );

/**
  * @brief  Find a session by exact name.
  * @param  name Name.
  * @retval Session, or NULL.
  */
wt_session *srv_session_find( const char *name );

/**
  * @brief  Whether the program of a pane's resume command is in a list option.
  * @param  resume The command as typed into the shell ("ssh -p 22 host"),
  *         may be NULL.
  * @param  option "restore-programs" or "disconnect-programs".
  * @retval 1 if it is.
  */
int srv_resume_in( const char *resume, const char *option );

/**
  * @brief  The most recently used session.
  * @retval Session, or NULL if there are none.
  */
wt_session *srv_session_best( void );

/**
  * @brief  Recompute a session's size from its attached clients and resize
  *         its windows.
  * @param  s Session.
  * @retval None.
  */
void srv_session_resize( wt_session *s );

/**
  * @brief  Make a window the session's current window.
  * @param  s Session.
  * @param  w Window in s.
  * @retval None.
  */
void srv_session_select( wt_session *s, wt_window *w );

// --- windows ----------------------------------------------------------------

/**
  * @brief  Create a window with one interactive pane.
  * @param  s Session.
  * @param  idx Index, or -1 for the first free index from base-index.
  * @param  name Name, or NULL to name it after the program.
  * @param  profile Shell profile, or NULL for the default.
  * @param  command Command to run instead of the shell, or NULL.
  * @param  cwd Start directory, or NULL.
  * @param  err Receives a newly allocated message on failure.
  * @retval New window, or NULL on failure.
  */
wt_window *srv_window_new( wt_session *s, int idx, const char *name, const char *profile,
                           const char *command, const char *cwd, char **err );

/**
  * @brief  Create an empty window (no panes) at an index.
  * @param  s Session.
  * @param  idx Index, or -1 for the first free one.
  * @retval New window, or NULL if idx is taken.
  */
wt_window *srv_window_create( wt_session *s, int idx );

/**
  * @brief  Destroy a window and its panes; the session goes too if empty.
  * @param  w Window.
  * @retval None.
  */
void srv_window_destroy( wt_window *w );

/**
  * @brief  Free a window and its panes and unlink it from its session, but
  *         leave the session alone even if it is now empty (callers that
  *         put another window in its place: move-window -k, new-window -k).
  * @param  w Window.
  * @retval None.
  */
void srv_window_free( wt_window *w );

/**
  * @brief  Move a window to another index in its session.
  * @param  w Window.
  * @param  idx New index (must be free).
  * @retval None.
  */
void srv_window_set_index( wt_window *w, int idx );

/**
  * @brief  Renumber windows from base-index (renumber-windows / move-window -r).
  * @param  s Session.
  * @retval None.
  */
void srv_session_renumber( wt_session *s );

/**
  * @brief  Recompute pane geometry from the layout (or zoom) and resize the
  *         panes' terminals and pseudo consoles.
  * @param  w Window.
  * @retval None.
  */
void srv_window_layout_changed( wt_window *w );

/**
  * @brief  Resize a window and its layout.
  * @param  w Window.
  * @param  sx Width.
  * @param  sy Height.
  * @retval None.
  */
void srv_window_resize( wt_window *w, int sx, int sy );

/**
  * @brief  Zoom or unzoom the active pane.
  * @param  w Window.
  * @param  on 1 zoom, 0 unzoom, -1 toggle.
  * @retval None.
  */
void srv_window_zoom( wt_window *w, int on );

/**
  * @brief  Make a pane the window's active pane.
  * @param  w Window.
  * @param  p Pane in w.
  * @retval None.
  */
void srv_window_select( wt_window *w, wt_pane *p );

/**
  * @brief  Rebuild the pane list from the layout tree order.
  * @param  w Window.
  * @retval None.
  */
void srv_window_sync_order( wt_window *w );

// --- panes ------------------------------------------------------------------

/**
  * @brief  Create a pane object (not started, not in a layout).
  * @param  w Window it will belong to.
  * @param  profile Shell profile name, or NULL for the default.
  * @param  command Command instead of the shell, or NULL.
  * @param  cwd Start directory, or NULL.
  * @retval New pane.
  */
wt_pane *srv_pane_alloc( wt_window *w, const char *profile, const char *command, const char *cwd );

/**
  * @brief  Start the pane's process at its current size.
  * @param  p Pane.
  * @param  err Receives a newly allocated message on failure.
  * @retval 0 on success, -1 on failure.
  */
int srv_pane_start( wt_pane *p, char **err );

/**
  * @brief  Split a pane, starting a new process in the new pane.
  * @param  target Pane to split.
  * @param  type LAY_LEFTRIGHT (side by side) or LAY_TOPBOTTOM.
  * @param  size Cells for the new pane, -1 for half.
  * @param  before Place the new pane left / above.
  * @param  full Split the whole window instead of the pane (-f).
  * @param  profile Shell profile, or NULL.
  * @param  command Command, or NULL.
  * @param  cwd Start directory, or NULL.
  * @param  err Receives a newly allocated message on failure.
  * @retval New pane, or NULL.
  */
wt_pane *srv_pane_split( wt_pane *target, lay_type type, int size, int before, int full,
                         const char *profile, const char *command, const char *cwd, char **err );

/**
  * @brief  Remove a pane from its window and free it (killing the process).
  *         The window (and session) go too if it was the last pane.
  * @param  p Pane.
  * @retval None.
  */
void srv_pane_destroy( wt_pane *p );

/**
  * @brief  Restart a pane's process (respawn-pane).
  * @param  p Pane.
  * @param  kill Kill a still running process first.
  * @param  err Receives a newly allocated message on failure.
  * @retval 0 on success, -1 on failure.
  */
int srv_pane_respawn( wt_pane *p, int kill, char **err );

/**
  * @brief  Find a pane by id.
  * @param  id Pane id.
  * @retval Pane, or NULL.
  */
wt_pane *srv_pane_by_id( int id );

/**
  * @brief  Find a window by id.
  * @param  id Window id.
  * @retval Window, or NULL.
  */
wt_window *srv_window_by_id( int id );

/**
  * @brief  Find a session by id.
  * @param  id Session id.
  * @retval Session, or NULL.
  */
wt_session *srv_session_by_id( int id );

/**
  * @brief  Pane index as shown to the user (position + pane-base-index).
  * @param  p Pane.
  * @retval Index.
  */
int srv_pane_index( const wt_pane *p );

/**
  * @brief  The pane's current working directory (live from the process when
  *         possible).
  * @param  p Pane.
  * @param  out Receives the path.
  * @param  size Size of out.
  * @retval None.
  */
void srv_pane_cwd( wt_pane *p, char *out, size_t size );

/**
  * @brief  Send raw input bytes to a pane's process.
  * @param  p Pane.
  * @param  data Bytes.
  * @param  len Length.
  * @retval None.
  */
void srv_pane_write( wt_pane *p, const void *data, size_t len );

/**
  * @brief  Send a key to a pane's process, encoded for its modes.
  * @param  p Pane.
  * @param  key Key.
  * @retval None.
  */
void srv_pane_key( wt_pane *p, key_code key );

/**
  * @brief  Paste text into a pane.
  *
  * Control characters other than tab and line ends (ESC above all, which
  * could end a bracketed paste early) are dropped: pasted text is data.
  *
  * @param  p Pane.
  * @param  text UTF-8 text with '\n' line ends.
  * @param  bracket Use bracketed paste if the program asked for it.
  * @param  raw Keep '\n' instead of converting it to '\r'.
  * @retval None.
  */
void srv_pane_paste( wt_pane *p, const char *text, int bracket, int raw );

/**
  * @brief  Paste text a person asked for, asking first if it has line ends.
  *
  * Without bracketed paste each line end in the text acts as Enter, so a
  * multi-line paste from the clipboard runs commands straight away.  When
  * paste-confirm is on and the paste comes from an attached client, the
  * client is asked y/n first.
  *
  * @param  c Client the paste came from, or NULL (scripts: never ask).
  * @param  p Pane.
  * @param  text UTF-8 text with '\n' line ends.
  * @param  bracket Use bracketed paste if the program asked for it.
  * @param  raw Keep '\n' instead of converting it to '\r'.
  * @retval None.
  */
void srv_pane_paste_ask( wt_client *c, wt_pane *p, const char *text, int bracket, int raw );

// --- clients ----------------------------------------------------------------

/**
  * @brief  Queue a protocol message to a client.
  * @param  c Client.
  * @param  type PROTO_* message type.
  * @param  data Payload.
  * @param  len Payload length.
  * @retval None.
  */
void srv_client_send( wt_client *c, uint32_t type, const void *data, size_t len );

/**
  * @brief  Tell a client to exit and close the connection once flushed.
  * @param  c Client.
  * @param  code Exit code for the client process.
  * @param  msg Message the client prints, may be NULL.
  * @retval None.
  */
void srv_client_exit( wt_client *c, int code, const char *msg );

/**
  * @brief  Attach a client to a session (it starts drawing it).
  * @param  c Client.
  * @param  s Session.
  * @retval None.
  */
void srv_client_attach( wt_client *c, wt_session *s );

/**
  * @brief  Detach an attached client.
  * @param  c Client.
  * @retval None.
  */
void srv_client_detach( wt_client *c );

/**
  * @brief  Show a message in a client's status line for display-time.
  * @param  c Client.
  * @param  fmt printf format.
  * @retval None.
  */
void srv_client_message( wt_client *c, const char *fmt, ... );

/**
  * @brief  Mark a client for a full repaint.
  * @param  c Client.
  * @retval None.
  */
void srv_redraw_client( wt_client *c );

/**
  * @brief  Mark every client attached to a session as needing a redraw.
  * @param  s Session.
  * @retval None.
  */
void srv_redraw_session( wt_session *s );

/**
  * @brief  Mark every client showing a window as needing a redraw.
  * @param  w Window.
  * @retval None.
  */
void srv_redraw_window( wt_window *w );

/**
  * @brief  Mark every attached client as needing a redraw.
  * @retval None.
  */
void srv_redraw_all( void );

/**
  * @brief  Current pane of an attached client.
  * @param  c Client.
  * @retval Pane, or NULL.
  */
wt_pane *srv_client_pane( const wt_client *c );

// --- buffers, messages, saving ---------------------------------------------

/**
  * @brief  Add a paste buffer and, if set-clipboard allows, copy it to the
  *         Windows clipboard.
  * @param  text UTF-8 text.
  * @param  to_clipboard Non-zero to also set the Windows clipboard.
  * @retval None.
  */
void srv_buffer_push( const char *text, int to_clipboard );

/**
  * @brief  Log a message for show-messages.
  * @param  fmt printf format.
  * @retval None.
  */
void srv_log( const char *fmt, ... );

/**
  * @brief  Note that sessions / windows / panes changed, so an auto-save is due.
  * @retval None.
  */
void srv_changed( void );

/**
  * @brief  Load a config file, collecting errors in srv_state.cfg_errors.
  * @param  path File to load.
  * @param  quiet Do not report a missing file.
  * @retval 0 on success, -1 if the file could not be read.
  */
int srv_load_config( const char *path, int quiet );

// --- input (input.c) --------------------------------------------------------

/**
  * @brief  Handle input events from an attached client.
  * @param  c Client.
  * @param  ev Events.
  * @param  n Number of events.
  * @retval None.
  */
void inp_events( wt_client *c, const proto_event *ev, int n );

/**
  * @brief  Handle one key from an attached client (tables, prefix, panes).
  * @param  c Client.
  * @param  key Key.
  * @retval None.
  */
void inp_key( wt_client *c, key_code key );

/**
  * @brief  Write pane keys queued by inp_key() (send-keys -K calls inp_key
  *         outside an input batch).
  * @retval None.
  */
void inp_flush_keys( void );

// --- save and restore (save.c) ---------------------------------------------

/**
  * @brief  The save file path (save-file option or <home>\sessions.wtmux).
  * @param  out Receives the path.
  * @param  size Size of out.
  * @retval None.
  */
void save_path( char *out, size_t size );

/**
  * @brief  Write all sessions to a file.
  * @param  path File, or NULL for save_path().
  * @param  force Write even if nothing changed since the last save.
  * @param  err Receives a newly allocated message on failure.
  * @retval 0 on success (or nothing to do), -1 on failure.
  */
int save_sessions( const char *path, int force, char **err );

/**
  * @brief  Recreate sessions from a file; sessions whose name already
  *         exists are skipped.
  * @param  path File, or NULL for save_path().
  * @param  first Receives the session to show: the one in use when the file
  *         was saved, else the first restored; may be NULL.
  * @param  err Receives a newly allocated message on failure.
  * @retval Number of sessions restored, or -1 if the file could not be read.
  */
int save_restore( const char *path, wt_session **first, char **err );

#endif  // WTMUX_H
