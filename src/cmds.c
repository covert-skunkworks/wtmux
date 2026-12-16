//  Description:
//
//		cmds.c -- the command table and every command's implementation.
//
//		Each command receives its flags and positional arguments already
//		parsed (see cmd_run_argv in cmd.c).  Commands keep tmux's names,
//		aliases and flags; flags that only make sense on Unix are accepted
//		and ignored so existing tmux.conf files load.
//
//		The shell chooser hooks in here: new-window and split-window run
//		from a key binding without -S or a command open a menu of shell
//		profiles instead, each entry re-running the same command with
//		-S <profile> added.
//
//		Commands that are not in tmux: save-session, restore-session,
//		shell-profile, list-shells and capture-screen (render the whole
//		client view as text, mostly for testing).
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

#define CMDS_FLAG( a, ch )   ( ( a )->count[(unsigned char)( ch )] > 0 )
#define CMDS_VALUE( a, ch )  ( ( a )->value[(unsigned char)( ch )] )
#define CMDS_RUN_TIMEOUT     10000  // run-shell / if-shell wait limit, ms

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static int cmds_attach( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_bind( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_break_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_capture_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_capture_screen( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_choose_buffer( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_choose_client( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_choose_tree( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_clear_history( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_clock_mode( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_command_prompt( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_confirm( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_copy_mode( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_delete_buffer( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_detach( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_display_menu( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_display_message( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_display_panes( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_find_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_has_session( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_if_shell( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_join_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_kill_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_kill_server( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_kill_session( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_kill_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_last_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_last_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_list_buffers( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_list_clients( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_list_commands( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_list_keys( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_list_panes( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_list_sessions( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_list_shells( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_list_windows( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_load_buffer( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_move_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_new_session( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_new_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_next_layout( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_next_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_paste_buffer( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_previous_layout( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_previous_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_refresh( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_rename_session( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_rename_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_resize_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_respawn_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_respawn_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_restore_session( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_rotate_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_run_shell( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_save_buffer( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_save_session( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_select_layout( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_select_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_select_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_send_keys( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_send_prefix( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_set_buffer( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_set_environment( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_set_option( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_shell_profile( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_show_buffer( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_show_environment( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_show_messages( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_show_options( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_source_file( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_split_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_start_server( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_swap_pane( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_swap_window( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_switch_client( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_unbind( cmd_ctx *ctx, const cmd_parsed *a );

static int cmds_send_client_keys( cmd_ctx *ctx, const cmd_parsed *a, int repeat );
static int cmds_need_client( cmd_ctx *ctx );
static char *cmds_expand( cmd_ctx *ctx, const char *fmt, wt_session *s, wt_window *w, wt_pane *p );
static void cmds_new_path( cmd_ctx *ctx, const cmd_parsed *a, char *out, size_t size );
static char *cmds_rebuild( const char *name, const cmd_parsed *a, const char *extra );
static int cmds_chooser( cmd_ctx *ctx, const char *name, const cmd_parsed *a, const char *title );
static char *cmds_join_args( const cmd_parsed *a, int from );
static int cmds_size_arg( const char *s, int total );
static wt_pane *cmds_neighbour( wt_window *w, wt_pane *p, int dir );
static void cmds_unzoom( wt_window *w );
static void cmds_apply_preset( wt_window *w, int preset );
static int cmds_preset_from_name( const char *name );
static void cmds_unlink_pane( wt_pane *p );
static int cmds_buffer_index( cmd_ctx *ctx, const char *name, int *idx );
static int cmds_check_profile( cmd_ctx *ctx, const cmd_parsed *a );
static int cmds_read_line( FILE *f, util_buf *out );
static int cmds_clamped( const char *s, int lo, int hi );
static void cmds_capture_line( const vt_term *t, int y, util_buf *out, int keep_spaces );
static void cmds_drain( HANDLE rd, util_buf *out );
static int cmds_run_process( const char *command, util_buf *out, DWORD *code );
static wt_client *cmds_target_client( cmd_ctx *ctx, const char *name );

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static const char *cmds_preset_names[LAY_NPRESETS] =
{
	"even-horizontal", "even-vertical", "main-horizontal", "main-vertical", "tiled"
};

static const cmd_entry cmds_table[] =
{
	{ "attach-session", "attach", "dErt:c:x", 0, 0, "[-dEr] [-c working-directory] [-t target-session]", cmds_attach },
	{ "bind-key", "bind", "nrN:T:", 1, -1, "[-nr] [-T key-table] [-N note] key [command [arguments]]", cmds_bind },
	{ "break-pane", "breakp", "abdPF:n:s:t:", 0, 0, "[-abdP] [-n window-name] [-s src-pane] [-t dst-window]", cmds_break_pane },
	{ "capture-pane", "capturep", "aCeJNpPqS:E:t:b:", 0, 0, "[-aCeJNpPq] [-b buffer-name] [-E end-line] [-S start-line] [-t target-pane]", cmds_capture_pane },
	{ "capture-screen", NULL, "pt:", 0, 0, "[-p] [-t target-session]", cmds_capture_screen },
	{ "choose-buffer", NULL, "F:f:K:NO:rZt:", 0, 1, "[-NrZ] [-t target-pane] [template]", cmds_choose_buffer },
	{ "choose-client", NULL, "F:f:K:NO:rZt:", 0, 1, "[-NrZ] [-t target-pane] [template]", cmds_choose_client },
	{ "choose-tree", NULL, "F:f:GK:NO:rst:wZ", 0, 1, "[-GNrswZ] [-t target-pane] [template]", cmds_choose_tree },
	{ "clear-history", "clearhist", "Ht:", 0, 0, "[-H] [-t target-pane]", cmds_clear_history },
	{ "clock-mode", NULL, "t:", 0, 0, "[-t target-pane]", cmds_clock_mode },
	{ "command-prompt", NULL, "1beFiI:kNp:t:T:", 0, 1, "[-1bFikN] [-I inputs] [-p prompts] [-t target-client] [template]", cmds_command_prompt },
	{ "confirm-before", "confirm", "bc:p:t:y", 1, 1, "[-by] [-c confirm-key] [-p prompt] [-t target-client] command", cmds_confirm },
	{ "copy-mode", NULL, "deHMqs:St:u", 0, 0, "[-deHMqSu] [-t target-pane]", cmds_copy_mode },
	{ "delete-buffer", "deleteb", "b:", 0, 0, "[-b buffer-name]", cmds_delete_buffer },
	{ "detach-client", "detach", "aE:FPs:t:", 0, 0, "[-aFP] [-s target-session] [-t target-client]", cmds_detach },
	{ "display-menu", "menu", "b:c:C:H:s:S:MOt:T:x:y:", 1, -1, "[-MO] [-T title] [-x position] [-y position] name key command ...", cmds_display_menu },
	{ "display-message", "display", "acd:INpt:F:lv", 0, 1, "[-aIlNpv] [-d delay] [-t target-pane] [message]", cmds_display_message },
	{ "display-panes", "displayp", "bd:Nt:", 0, 1, "[-bN] [-d duration] [-t target-client] [template]", cmds_display_panes },
	{ "find-window", "findw", "CiNrTZt:", 1, 1, "[-CiNrTZ] [-t target-pane] match-string", cmds_find_window },
	{ "has-session", "has", "t:", 0, 0, "[-t target-session]", cmds_has_session },
	{ "if-shell", "if", "bFt:", 2, 3, "[-bF] [-t target-pane] shell-command command [command]", cmds_if_shell },
	{ "join-pane", "joinp", "bdfhvp:l:s:t:", 0, 0, "[-bdfhv] [-l size] [-s src-pane] [-t dst-pane]", cmds_join_pane },
	{ "kill-pane", "killp", "at:", 0, 0, "[-a] [-t target-pane]", cmds_kill_pane },
	{ "kill-server", NULL, "", 0, 0, "", cmds_kill_server },
	{ "kill-session", NULL, "aCt:", 0, 0, "[-aC] [-t target-session]", cmds_kill_session },
	{ "kill-window", "killw", "at:", 0, 0, "[-a] [-t target-window]", cmds_kill_window },
	{ "last-pane", "lastp", "det:Z", 0, 0, "[-deZ] [-t target-window]", cmds_last_pane },
	{ "last-window", "last", "t:", 0, 0, "[-t target-session]", cmds_last_window },
	{ "list-buffers", "lsb", "F:f:", 0, 0, "[-F format]", cmds_list_buffers },
	{ "list-clients", "lsc", "F:f:t:", 0, 0, "[-F format] [-t target-session]", cmds_list_clients },
	{ "list-commands", "lscm", "F:", 0, 1, "[command]", cmds_list_commands },
	{ "list-keys", "lsk", "1aNP:T:", 0, 1, "[-1aN] [-P prefix-string] [-T key-table] [key]", cmds_list_keys },
	{ "list-panes", "lsp", "asF:f:t:", 0, 0, "[-as] [-F format] [-t target-window]", cmds_list_panes },
	{ "list-sessions", "ls", "F:f:", 0, 0, "[-F format]", cmds_list_sessions },
	{ "list-shells", NULL, "", 0, 0, "", cmds_list_shells },
	{ "list-windows", "lsw", "aF:f:t:", 0, 0, "[-a] [-F format] [-t target-session]", cmds_list_windows },
	{ "load-buffer", "loadb", "b:t:w", 1, 1, "[-w] [-b buffer-name] path", cmds_load_buffer },
	{ "move-pane", "movep", "bdfhvp:l:s:t:", 0, 0, "[-bdfhv] [-l size] [-s src-pane] [-t dst-pane]", cmds_join_pane },
	{ "move-window", "movew", "abdkrs:t:", 0, 0, "[-abdkr] [-s src-window] [-t dst-window]", cmds_move_window },
	{ "new-session", "new", "Ac:dDe:EF:f:n:Ps:S:t:x:Xy:", 0, -1, "[-AdDEPX] [-c start-directory] [-n window-name] [-s session-name] [-S shell-profile] [-x width] [-y height] [shell-command]", cmds_new_session },
	{ "new-window", "neww", "abc:de:F:kn:Pt:S:", 0, -1, "[-abdkP] [-c start-directory] [-n window-name] [-S shell-profile] [-t target-window] [shell-command]", cmds_new_window },
	{ "next-layout", "nextl", "t:", 0, 0, "[-t target-window]", cmds_next_layout },
	{ "next-window", "next", "at:", 0, 0, "[-a] [-t target-session]", cmds_next_window },
	{ "paste-buffer", "pasteb", "db:prs:St:", 0, 0, "[-dpr] [-s separator] [-b buffer-name] [-t target-pane]", cmds_paste_buffer },
	{ "previous-layout", "prevl", "t:", 0, 0, "[-t target-window]", cmds_previous_layout },
	{ "previous-window", "prev", "at:", 0, 0, "[-a] [-t target-session]", cmds_previous_window },
	{ "refresh-client", "refresh", "A:B:cC:Df:F:l:LRSt:U", 0, 1, "[-cDlLRSU] [-t target-client] [adjustment]", cmds_refresh },
	{ "rename-session", "rename", "t:", 1, 1, "[-t target-session] new-name", cmds_rename_session },
	{ "rename-window", "renamew", "t:", 1, 1, "[-t target-window] new-name", cmds_rename_window },
	{ "resize-pane", "resizep", "DLMRTt:Ux:y:Z", 0, 1, "[-DLMRTUZ] [-x width] [-y height] [-t target-pane] [adjustment]", cmds_resize_pane },
	{ "respawn-pane", "respawnp", "c:e:kS:t:", 0, -1, "[-k] [-c start-directory] [-S shell-profile] [-t target-pane] [shell-command]", cmds_respawn_pane },
	{ "respawn-window", "respawnw", "c:e:kS:t:", 0, -1, "[-k] [-c start-directory] [-S shell-profile] [-t target-window] [shell-command]", cmds_respawn_window },
	{ "restore-session", "restore", "q", 0, 1, "[-q] [file]", cmds_restore_session },
	{ "rotate-window", "rotatew", "Dt:UZ", 0, 0, "[-DUZ] [-t target-window]", cmds_rotate_window },
	{ "run-shell", "run", "bd:Ct:c:E", 0, 1, "[-bC] [-t target-pane] shell-command", cmds_run_shell },
	{ "save-buffer", "saveb", "ab:", 1, 1, "[-a] [-b buffer-name] path", cmds_save_buffer },
	{ "save-session", "save", "q", 0, 1, "[-q] [file]", cmds_save_session },
	{ "select-layout", "selectl", "Enopt:", 0, 1, "[-Enop] [-t target-pane] [layout-name]", cmds_select_layout },
	{ "select-pane", "selectp", "DdegLlMmP:RT:t:UZ", 0, 0, "[-DdeLlMmRUZ] [-T title] [-t target-pane]", cmds_select_pane },
	{ "select-window", "selectw", "lnpTt:", 0, 0, "[-lnpT] [-t target-window]", cmds_select_window },
	{ "send-keys", "send", "c:FHKlMN:Rt:X", 0, -1, "[-FHKlMRX] [-N repeat-count] [-t target-pane] key ...", cmds_send_keys },
	{ "send-prefix", NULL, "2t:", 0, 0, "[-2] [-t target-pane]", cmds_send_prefix },
	{ "set-buffer", "setb", "ab:t:n:w", 0, 1, "[-aw] [-b buffer-name] [-n new-buffer-name] data", cmds_set_buffer },
	{ "set-environment", "setenv", "Fhgrt:u", 1, 2, "[-Fhgru] [-t target-session] name [value]", cmds_set_environment },
	{ "set-option", "set", "aFgopqst:uUw", 1, 2, "[-aFgopqsuUw] [-t target-pane] option [value]", cmds_set_option },
	{ "set-window-option", "setw", "aFgoqt:u", 1, 2, "[-aFgoqu] [-t target-window] option [value]", cmds_set_option },
	{ "shell-profile", NULL, "dDk:r:s:t:", 1, -1, "[-dD] [-s style] [-t title] [-k key] [-r run-template] name [command-line [VAR=value ...]]", cmds_shell_profile },
	{ "show-buffer", "showb", "b:", 0, 0, "[-b buffer-name]", cmds_show_buffer },
	{ "show-environment", "showenv", "hgst:", 0, 1, "[-hgs] [-t target-session] [name]", cmds_show_environment },
	{ "show-messages", "showmsgs", "JTt:", 0, 0, "[-JT] [-t target-client]", cmds_show_messages },
	{ "show-options", "show", "AgHpqst:vw", 0, 1, "[-AgHpqsvw] [-t target-pane] [option]", cmds_show_options },
	{ "show-window-options", "showw", "gvt:", 0, 1, "[-gv] [-t target-window] [option]", cmds_show_options },
	{ "source-file", "source", "Fnqt:v", 1, -1, "[-Fnqv] [-t target-pane] path ...", cmds_source_file },
	{ "split-window", "splitw", "bc:de:fF:hIl:p:PS:t:vZ", 0, -1, "[-bdefhIPvZ] [-c start-directory] [-l size] [-S shell-profile] [-t target-pane] [shell-command]", cmds_split_window },
	{ "start-server", "start", "", 0, 0, "", cmds_start_server },
	{ "swap-pane", "swapp", "dDs:t:UZ", 0, 0, "[-dDUZ] [-s src-pane] [-t dst-pane]", cmds_swap_pane },
	{ "swap-window", "swapw", "ds:t:", 0, 0, "[-d] [-s src-window] [-t dst-window]", cmds_swap_window },
	{ "switch-client", "switchc", "c:EFlnpt:rT:Z", 0, 0, "[-ElnprZ] [-c target-client] [-t target-session] [-T key-table]", cmds_switch_client },
	{ "unbind-key", "unbind", "anqT:", 0, 1, "[-anq] [-T key-table] key", cmds_unbind },
};

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Require an attached client (for overlays).
  * @param  ctx Context.
  * @retval 0 if there is one, -1 (error reported) if not.
  */
static int cmds_need_client( cmd_ctx *ctx )
{
	wt_client *c;
	int i;

	if ( ctx->c != NULL && ( ctx->c->flags & WT_CF_ATTACHED ) )
	{
		return 0;
	}
	// From the command line: use a client attached to the target session,
	// as tmux does.  Output then goes to that client, like a key binding.
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( ( c->flags & WT_CF_ATTACHED ) && !( c->flags & WT_CF_GONE ) && c->sess == ctx->s )
		{
			ctx->c = c;
			ctx->flags = ( ctx->flags & ~CMD_CTX_CLI ) | CMD_CTX_KEY;
			return 0;
		}
	}
	return cmd_error( ctx, "no current client" );
}

/**
  * @brief  Expand a format against a target.
  * @param  ctx Context (for the client).
  * @param  fmt Format.
  * @param  s Session, may be NULL.
  * @param  w Window, may be NULL.
  * @param  p Pane, may be NULL.
  * @retval Newly allocated result.
  */
static char *cmds_expand( cmd_ctx *ctx, const char *fmt, wt_session *s, wt_window *w, wt_pane *p )
{
	fmt_ctx fc;

	fmt_ctx_fill( &fc, ctx->c, s != NULL ? s : ctx->s, w != NULL ? w : ( s != NULL ? NULL : ctx->w ),
	              p != NULL ? p : ( w != NULL || s != NULL ? NULL : ctx->p ) );
	return fmt_expand( fmt, &fc, 0 );
}

/**
  * @brief  Start directory for a new pane: -c, else per new-pane-path.
  * @param  ctx Context.
  * @param  a Parsed arguments (-c).
  * @param  out Receives the directory ("" for the session default).
  * @param  size Size of out.
  * @retval None.
  */
static void cmds_new_path( cmd_ctx *ctx, const cmd_parsed *a, char *out, size_t size )
{
	const char *mode = opt_str( "new-pane-path" ), *home;
	char *v;

	out[0] = '\0';
	if ( CMDS_VALUE( a, 'c' ) != NULL )
	{
		v = cmds_expand( ctx, CMDS_VALUE( a, 'c' ), NULL, NULL, NULL );
		util_strlcpy( out, v, size );
		free( v );
		return;
	}
	if ( strcmp( mode, "current" ) == 0 && ctx->p != NULL )
	{
		srv_pane_cwd( ctx->p, out, size );
	}
	else if ( strcmp( mode, "home" ) == 0 )
	{
		home = getenv( "USERPROFILE" );
		util_strlcpy( out, home != NULL ? home : "", size );
	}
	else if ( ctx->s != NULL )
	{
		util_strlcpy( out, ctx->s->start_dir, size );
	}
	if ( out[0] == '\0' && ctx->c != NULL )
	{
		util_strlcpy( out, ctx->c->cwd, size );
	}
}

/**
  * @brief  Rebuild a command's text from its parsed form plus extra flags.
  * @param  name Command name.
  * @param  a Parsed arguments.
  * @param  extra Text inserted after the flags (e.g. "-S msys2").
  * @retval Newly allocated command text.
  */
static char *cmds_rebuild( const char *name, const cmd_parsed *a, const char *extra )
{
	const cmd_entry *e;
	const char *g;
	util_buf b;
	char *q;
	int amb, i, k;

	e = cmd_lookup( name, &amb );
	util_buf_init( &b );
	util_buf_adds( &b, name );
	for ( g = e != NULL ? e->getopt : ""; *g != '\0'; g++ )
	{
		if ( *g == ':' )
		{
			continue;
		}
		k = a->count[(unsigned char)*g];
		if ( g[1] == ':' )
		{
			if ( k > 0 && a->value[(unsigned char)*g] != NULL )
			{
				q = cmd_quote( a->value[(unsigned char)*g] );
				util_buf_addf( &b, " -%c %s", *g, q );
				free( q );
			}
			continue;
		}
		for ( i = 0; i < k; i++ )
		{
			util_buf_addf( &b, " -%c", *g );
		}
	}
	if ( extra != NULL )
	{
		util_buf_addf( &b, " %s", extra );
	}
	if ( a->argc > 0 )
	{
		util_buf_adds( &b, " --" );
		for ( i = 0; i < a->argc; i++ )
		{
			q = cmd_quote( a->argv[i] );
			util_buf_addf( &b, " %s", q );
			free( q );
		}
	}
	return util_buf_detach( &b );
}

/**
  * @brief  Offer the shell chooser instead of running a command right away.
  *
  * Only for key bindings and prompts of an attached client, without -S or
  * an explicit command, when shell-chooser is on and there is a choice.
  *
  * @param  ctx Context.
  * @param  name Command name to re-run.
  * @param  a Parsed arguments.
  * @param  title Menu title.
  * @retval 1 if the chooser was opened, 0 to go ahead normally.
  */
static int cmds_chooser( cmd_ctx *ctx, const char *name, const cmd_parsed *a, const char *title )
{
	menu_item *items;
	const sh_profile *pr;
	char extra[64];
	int i, k, n = sh_count();

	if ( !( ctx->flags & CMD_CTX_KEY ) || ctx->c == NULL || !( ctx->c->flags & WT_CF_ATTACHED )
	  || CMDS_VALUE( a, 'S' ) != NULL || a->argc > 0 || !opt_flag( "shell-chooser" ) || n < 2 )
	{
		return 0;
	}
	items = util_calloc( (size_t)n + 1, sizeof *items );
	for ( i = 0, k = 0; i < n; i++ )
	{
		pr = sh_get( i );
		// A separator line between the shells and the AI assistants.
		if ( pr->ai && k > 0 && !sh_get( i - 1 )->ai )
		{
			items[k++].key = KEY_NONE;
		}
		snprintf( extra, sizeof extra, "-S %s", pr->name );
		items[k].name = util_strdup( pr->title );
		items[k].key = pr->key != 0 ? (key_code)(unsigned char)pr->key : KEY_NONE;
		items[k].cmd = cmds_rebuild( name, a, extra );
		k++;
	}
	menu_open_menu( ctx->c, title, items, k, -1, -1 );
	return 1;
}

/**
  * @brief  Join positional arguments into one command string.
  * @param  a Parsed arguments.
  * @param  from First argument to use.
  * @retval Newly allocated text, or NULL if there are none.
  */
static char *cmds_join_args( const cmd_parsed *a, int from )
{
	util_buf b;
	int i;

	if ( a->argc <= from )
	{
		return NULL;
	}
	if ( a->argc == from + 1 )
	{
		return util_strdup( a->argv[from] );
	}
	util_buf_init( &b );
	for ( i = from; i < a->argc; i++ )
	{
		if ( i > from )
		{
			util_buf_addc( &b, ' ' );
		}
		util_buf_adds( &b, a->argv[i] );
	}
	return util_buf_detach( &b );
}

/**
  * @brief  Parse a size: cells, or "N%" of total.
  * @param  s Size text.
  * @param  total Size the percentage refers to.
  * @retval Cells, or -1 if s is NULL / invalid.
  */
static int cmds_size_arg( const char *s, int total )
{
	char *end;
	long v;

	if ( s == NULL )
	{
		return -1;
	}
	v = strtol( s, &end, 10 );
	if ( end == s || v < 0 )
	{
		return -1;
	}
	if ( *end == '%' )
	{
		return (int)( (long)total * v / 100 );
	}
	return (int)v;
}

/**
  * @brief  Pane next to p in a direction, wrapping round, preferring the
  *         most recently used candidate (tmux's choice).
  * @param  w Window.
  * @param  p Pane.
  * @param  dir LAY_DIR_*.
  * @retval Neighbour, or NULL.
  */
static wt_pane *cmds_neighbour( wt_window *w, wt_pane *p, int dir )
{
	wt_pane *best = NULL, *q;
	int i, pass, edge, overlap, maxedge = 0, minedge = 0;

	for ( pass = 0; pass < 2 && best == NULL; pass++ )
	{
		if ( pass == 1 )
		{
			// Wrap: the panes on the opposite side of the window.
			maxedge = 0;
			minedge = 1 << 30;
			for ( i = 0; i < w->npanes; i++ )
			{
				q = w->panes[i];
				maxedge = UTIL_MAX( maxedge, ( dir == LAY_DIR_LEFT ) ? q->xoff + q->sx : q->yoff + q->sy );
				minedge = UTIL_MIN( minedge, ( dir == LAY_DIR_RIGHT ) ? q->xoff : q->yoff );
			}
		}
		for ( i = 0; i < w->npanes; i++ )
		{
			q = w->panes[i];
			if ( q == p )
			{
				continue;
			}
			if ( dir == LAY_DIR_LEFT || dir == LAY_DIR_RIGHT )
			{
				overlap = q->yoff < p->yoff + p->sy && p->yoff < q->yoff + q->sy;
				if ( pass == 0 )
				{
					edge = dir == LAY_DIR_LEFT ? q->xoff + q->sx + 1 == p->xoff : p->xoff + p->sx + 1 == q->xoff;
				}
				else
				{
					edge = dir == LAY_DIR_LEFT ? q->xoff + q->sx == maxedge : q->xoff == minedge;
				}
			}
			else
			{
				overlap = q->xoff < p->xoff + p->sx && p->xoff < q->xoff + q->sx;
				if ( pass == 0 )
				{
					edge = dir == LAY_DIR_UP ? q->yoff + q->sy + 1 == p->yoff : p->yoff + p->sy + 1 == q->yoff;
				}
				else
				{
					edge = dir == LAY_DIR_UP ? q->yoff + q->sy == maxedge : q->yoff == minedge;
				}
			}
			if ( edge && overlap && ( best == NULL || q->active_seq > best->active_seq ) )
			{
				best = q;
			}
		}
	}
	return best;
}

/**
  * @brief  Leave zoom if a window is zoomed.
  * @param  w Window.
  * @retval None.
  */
static void cmds_unzoom( wt_window *w )
{
	if ( w->zoomed != NULL )
	{
		w->zoomed = NULL;
		srv_window_layout_changed( w );
	}
}

/**
  * @brief  Apply a preset layout to a window.
  * @param  w Window.
  * @param  preset LAY_* preset.
  * @retval None.
  */
static void cmds_apply_preset( wt_window *w, int preset )
{
	lay_cell *root;

	cmds_unzoom( w );
	root = lay_preset( preset, (void **)w->panes, w->npanes, w->sx, w->sy,
	                   opt_num( "main-pane-width" ), opt_num( "main-pane-height" ) );
	if ( root == NULL )
	{
		return;
	}
	lay_free( w->root );
	w->root = root;
	w->layout_idx = preset;
	srv_window_layout_changed( w );
	srv_changed();
}

/**
  * @brief  Preset index from a (prefix of a) layout name.
  * @param  name Name.
  * @retval LAY_* preset, or -1.
  */
static int cmds_preset_from_name( const char *name )
{
	int i, found = -1, count = 0;

	for ( i = 0; i < LAY_NPRESETS; i++ )
	{
		if ( strcmp( cmds_preset_names[i], name ) == 0 )
		{
			return i;
		}
		if ( util_has_prefix( cmds_preset_names[i], name ) )
		{
			found = i;
			count++;
		}
	}
	return count == 1 ? found : -1;
}

/**
  * @brief  Take a pane out of its window's layout and pane list (it stays alive).
  * @param  p Pane.
  * @retval None.
  */
static void cmds_unlink_pane( wt_pane *p )
{
	wt_window *w = p->win;
	lay_cell *leaf;
	int i;

	cmds_unzoom( w );
	leaf = lay_find_pane( w->root, p );
	if ( leaf != NULL )
	{
		lay_remove( &w->root, leaf );
	}
	for ( i = 0; i < w->npanes; i++ )
	{
		if ( w->panes[i] == p )
		{
			memmove( &w->panes[i], &w->panes[i + 1], (size_t)( w->npanes - i - 1 ) * sizeof *w->panes );
			w->npanes--;
			break;
		}
	}
	if ( w->last == p )
	{
		w->last = NULL;
	}
	if ( w->active == p )
	{
		w->active = w->npanes > 0 ? w->panes[i > 0 ? i - 1 : 0] : NULL;
	}
	if ( w->root != NULL )
	{
		lay_resize_root( w->root, w->sx, w->sy );
		srv_window_layout_changed( w );
	}
}

/**
  * @brief  Resolve a buffer name ("bufferN" or N, newest is 0).
  * @param  ctx Context.
  * @param  name Name, NULL for the newest.
  * @param  idx Receives the index.
  * @retval 0 on success, -1 (error reported).
  */
static int cmds_buffer_index( cmd_ctx *ctx, const char *name, int *idx )
{
	const char *n = name;

	if ( n == NULL )
	{
		if ( srv_state.nbuffers == 0 )
		{
			return cmd_error( ctx, "no buffers" );
		}
		*idx = 0;
		return 0;
	}
	if ( util_has_prefix( n, "buffer" ) )
	{
		n += 6;
	}
	*idx = atoi( n );
	if ( *n < '0' || *n > '9' || *idx < 0 || *idx >= srv_state.nbuffers )
	{
		return cmd_error( ctx, "unknown buffer: %s", name );
	}
	return 0;
}

/**
  * @brief  Check a command's -S profile, if it has one.
  *
  * Panes restored from a save file quietly fall back to the default shell
  * when their profile has gone; a typed -S with a wrong name should say so
  * instead of starting a different shell.
  *
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 if there is no -S or the profile exists, -1 otherwise.
  */
static int cmds_check_profile( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *name = CMDS_VALUE( a, 'S' );

	if ( name != NULL && sh_find( name ) == NULL )
	{
		return cmd_error( ctx, "unknown shell profile: %s (see list-shells)", name );
	}
	return 0;
}

/**
  * @brief  Read one line of any length.
  * @param  f File.
  * @param  out Receives the line without its '\n' (data is never NULL).
  * @retval 1 if a line was read, 0 at the end of the file.
  */
static int cmds_read_line( FILE *f, util_buf *out )
{
	int ch, any = 0;

	util_buf_reset( out );
	util_buf_add( out, "", 0 );
	while ( ( ch = fgetc( f ) ) != EOF )
	{
		any = 1;
		if ( ch == '\n' )
		{
			break;
		}
		util_buf_addc( out, (char)ch );
	}
	return any;
}

/**
  * @brief  A number argument limited to a range (huge values do not overflow).
  * @param  s Decimal text.
  * @param  lo Smallest result.
  * @param  hi Largest result.
  * @retval The number, clamped to lo..hi.
  */
static int cmds_clamped( const char *s, int lo, int hi )
{
	long v = strtol( s, NULL, 10 );

	return v < lo ? lo : v > hi ? hi : (int)v;
}

/**
  * @brief  Append one line of a terminal as text.
  * @param  t Terminal.
  * @param  y Absolute line index.
  * @param  out Buffer.
  * @param  keep_spaces Keep trailing spaces (-N).
  * @retval None.
  */
static void cmds_capture_line( const vt_term *t, int y, util_buf *out, int keep_spaces )
{
	const vt_line *l = vt_get_line( t, y );
	size_t start = out->len;
	int x;

	if ( l == NULL )
	{
		return;
	}
	for ( x = 0; x < l->ncells; x++ )
	{
		if ( l->cells[x].attr & VT_ATTR_TAIL )
		{
			continue;
		}
		util_buf_add_utf8( out, l->cells[x].ch != 0 ? l->cells[x].ch : ' ' );
	}
	if ( !keep_spaces )
	{
		while ( out->len > start && out->data[out->len - 1] == ' ' )
		{
			out->data[--out->len] = '\0';
		}
	}
}

/**
  * @brief  Read whatever is waiting in a pipe without blocking.
  * @param  rd Read end of the pipe.
  * @param  out Buffer to append to, may be NULL to discard.
  * @retval None.
  */
static void cmds_drain( HANDLE rd, util_buf *out )
{
	char buf[4096];
	DWORD n, avail;

	while ( PeekNamedPipe( rd, NULL, 0, NULL, &avail, NULL ) && avail > 0 )
	{
		if ( !ReadFile( rd, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &n, NULL ) || n == 0 )
		{
			break;
		}
		if ( out != NULL )
		{
			util_buf_add( out, buf, n );
		}
	}
}

/**
  * @brief  Run a command through cmd.exe and collect its output.
  * @param  command Command text.
  * @param  out Receives stdout and stderr, may be NULL to discard.
  * @param  code Receives the exit code.
  * @retval 0 if it ran (possibly timing out), -1 if it could not start.
  */
static int cmds_run_process( const char *command, util_buf *out, DWORD *code )
{
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
	SECURITY_ATTRIBUTES sa;
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	HANDLE rd, wr, job;
	char *line;
	wchar_t *wl;
	uint64_t end = util_now_ms() + CMDS_RUN_TIMEOUT;
	BOOL ok;

	memset( &sa, 0, sizeof sa );
	sa.nLength = sizeof sa;
	sa.bInheritHandle = TRUE;
	if ( !CreatePipe( &rd, &wr, &sa, 0 ) )
	{
		return -1;
	}
	SetHandleInformation( rd, HANDLE_FLAG_INHERIT, 0 );
	// Everything the command starts goes in a job, so a timeout (or a
	// background child left holding the pipe) can be cleaned up as a whole;
	// the server's main thread must never wait on a straggler.
	job = CreateJobObjectW( NULL, NULL );
	if ( job != NULL )
	{
		memset( &lim, 0, sizeof lim );
		lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject( job, JobObjectExtendedLimitInformation, &lim, sizeof lim );
	}
	memset( &si, 0, sizeof si );
	si.cb = sizeof si;
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdInput = INVALID_HANDLE_VALUE;
	si.hStdOutput = wr;
	si.hStdError = wr;
	line = util_printf( "cmd.exe /d /c %s", command );
	wl = util_to_wide( line );
	free( line );
	ok = CreateProcessW( NULL, wl, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &si, &pi );
	free( wl );
	CloseHandle( wr );
	if ( !ok )
	{
		CloseHandle( rd );
		if ( job != NULL )
		{
			CloseHandle( job );
		}
		return -1;
	}
	if ( job != NULL )
	{
		AssignProcessToJobObject( job, pi.hProcess );
	}
	ResumeThread( pi.hThread );
	CloseHandle( pi.hThread );
	*code = 1;
	for ( ;; )
	{
		// Drain while waiting so a chatty command cannot fill the pipe and stall.
		cmds_drain( rd, out );
		if ( WaitForSingleObject( pi.hProcess, 20 ) == WAIT_OBJECT_0 )
		{
			GetExitCodeProcess( pi.hProcess, code );
			break;
		}
		if ( util_now_ms() > end )
		{
			if ( job != NULL )
			{
				TerminateJobObject( job, 1 );
			}
			TerminateProcess( pi.hProcess, 1 );
			break;
		}
	}
	// Only what is already there: a child still holding the pipe must not block us.
	cmds_drain( rd, out );
	if ( job != NULL )
	{
		CloseHandle( job );  // kills anything the command left running
	}
	CloseHandle( pi.hProcess );
	CloseHandle( rd );
	return 0;
}

/**
  * @brief  Find a client by name, or the context's client.
  * @param  ctx Context.
  * @param  name Client name, NULL for the current one.
  * @retval Client, or NULL (error reported).
  */
static wt_client *cmds_target_client( cmd_ctx *ctx, const char *name )
{
	int i;

	if ( name == NULL )
	{
		if ( ctx->c != NULL && ( ctx->c->flags & WT_CF_ATTACHED ) )
		{
			return ctx->c;
		}
		for ( i = 0; i < srv_state.nclients; i++ )
		{
			if ( ( srv_state.clients[i]->flags & WT_CF_ATTACHED ) && srv_state.clients[i]->sess == ctx->s )
			{
				return srv_state.clients[i];
			}
		}
		cmd_error( ctx, "no current client" );
		return NULL;
	}
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		if ( strcmp( srv_state.clients[i]->name, name ) == 0 )
		{
			return srv_state.clients[i];
		}
	}
	cmd_error( ctx, "can't find client: %s", name );
	return NULL;
}

// --- commands -----------------------------------------------------------------
//
// Every command below has the signature
//   int cmds_xxx( cmd_ctx *ctx, const cmd_parsed *a )
// receiving the context and its parsed arguments and returning 0 on success
// or -1 after reporting an error with cmd_error().

/**
  * @brief  attach-session: attach the client to a session.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_attach( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	int i;

	if ( srv_state.nsessions == 0 )
	{
		return cmd_error( ctx, "no sessions" );
	}
	if ( cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s ) != 0 )
	{
		return -1;
	}
	if ( ctx->c == NULL || !( ctx->c->flags & WT_CF_TTY ) )
	{
		return cmd_error( ctx, "not a terminal" );
	}
	if ( CMDS_FLAG( a, 'd' ) )
	{
		for ( i = 0; i < srv_state.nclients; i++ )
		{
			if ( srv_state.clients[i] != ctx->c && srv_state.clients[i]->sess == s )
			{
				srv_client_detach( srv_state.clients[i] );
			}
		}
	}
	if ( CMDS_VALUE( a, 'c' ) != NULL )
	{
		util_strlcpy( s->start_dir, CMDS_VALUE( a, 'c' ), sizeof s->start_dir );
	}
	srv_client_attach( ctx->c, s );
	ctx->s = s;
	ctx->w = s->cur;
	ctx->p = s->cur != NULL ? s->cur->active : NULL;
	return 0;
}

/**
  * @brief  bind-key: add a key binding.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_bind( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *table = CMDS_VALUE( a, 'T' );
	key_code key = key_parse( a->argv[0] );
	char *cmd;

	if ( key == KEY_NONE )
	{
		// Mouse key names (MouseDown1Pane, ...) are handled internally; accept quietly.
		if ( util_has_prefix( a->argv[0], "Mouse" ) || util_has_prefix( a->argv[0], "Wheel" )
		  || util_has_prefix( a->argv[0], "DoubleClick" ) || util_has_prefix( a->argv[0], "TripleClick" ) )
		{
			return 0;
		}
		return cmd_error( ctx, "unknown key: %s", a->argv[0] );
	}
	if ( a->argc < 2 )
	{
		return cmd_error( ctx, "no command for key: %s", a->argv[0] );
	}
	if ( CMDS_FLAG( a, 'n' ) )
	{
		table = "root";
	}
	if ( table == NULL )
	{
		table = "prefix";
	}
	cmd = a->argc == 2 ? util_strdup( a->argv[1] ) : cmd_join( a->argc - 1, a->argv + 1 );
	key_bind( table, key, cmd, CMDS_FLAG( a, 'r' ), CMDS_VALUE( a, 'N' ) );
	free( cmd );
	return 0;
}

/**
  * @brief  break-pane: move a pane into a new window of its own.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_break_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w, *nw;
	wt_pane *p;
	int idx = -1;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 's' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( w->npanes < 2 )
	{
		return cmd_error( ctx, "can't break with only one pane" );
	}
	if ( CMDS_VALUE( a, 't' ) != NULL && cmd_find_index( ctx, CMDS_VALUE( a, 't' ), &s, &idx ) != 0 )
	{
		return -1;
	}
	nw = srv_window_create( s, idx );
	if ( nw == NULL )
	{
		return cmd_error( ctx, "index %d in use", idx );
	}
	cmds_unlink_pane( p );
	p->win = nw;
	nw->panes = util_malloc( sizeof *nw->panes );
	nw->panes[0] = p;
	nw->npanes = 1;
	nw->active = p;
	nw->root = lay_new_root( p, nw->sx, nw->sy );
	if ( CMDS_VALUE( a, 'n' ) != NULL )
	{
		util_strlcpy( nw->name, CMDS_VALUE( a, 'n' ), sizeof nw->name );
		nw->auto_rename = 0;
	}
	else
	{
		util_strlcpy( nw->name, p->proc_name[0] != '\0' ? p->proc_name : p->profile, sizeof nw->name );
	}
	srv_window_layout_changed( nw );
	if ( !CMDS_FLAG( a, 'd' ) )
	{
		srv_session_select( s, nw );
	}
	srv_redraw_session( s );
	srv_changed();
	return 0;
}

/**
  * @brief  capture-pane: copy a pane's text to a buffer or print it.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_capture_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	util_buf b;
	const char *sv = CMDS_VALUE( a, 'S' ), *ev = CMDS_VALUE( a, 'E' );
	int hist, start, end, y;
	const vt_line *l;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	hist = vt_history_size( p->term );
	// Clamp to the lines that exist before adding hist: -S 2147483647 must
	// not overflow into a two-billion-line loop.
	start = sv == NULL ? 0 : ( strcmp( sv, "-" ) == 0 ? -hist : cmds_clamped( sv, -hist, p->term->rows - 1 ) );
	end = ev == NULL || strcmp( ev, "-" ) == 0 ? p->term->rows - 1 : cmds_clamped( ev, -hist, p->term->rows - 1 );
	start += hist;
	end += hist;
	util_buf_init( &b );
	for ( y = start; y <= end; y++ )
	{
		cmds_capture_line( p->term, y, &b, CMDS_FLAG( a, 'N' ) );
		l = vt_get_line( p->term, y );
		if ( !( CMDS_FLAG( a, 'J' ) && l != NULL && l->wrapped ) || y == end )
		{
			util_buf_addc( &b, '\n' );
		}
	}
	if ( CMDS_FLAG( a, 'p' ) )
	{
		util_buf_add( &ctx->out, b.data != NULL ? b.data : "", b.len );
	}
	else
	{
		srv_buffer_push( b.data != NULL ? b.data : "", 0 );
	}
	util_buf_free( &b );
	return 0;
}

/**
  * @brief  capture-screen: render a session as a client would see it, as text.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_capture_screen( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_client vc, *c = NULL;
	wt_session *s;
	ren_frame f;
	char *text;
	int i;

	if ( cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s ) != 0 )
	{
		return -1;
	}
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		if ( srv_state.clients[i]->sess == s && ( srv_state.clients[i]->flags & WT_CF_ATTACHED ) )
		{
			c = srv_state.clients[i];
			break;
		}
	}
	if ( c == NULL )
	{
		memset( &vc, 0, sizeof vc );
		vc.sess = s;
		vc.flags = WT_CF_ATTACHED;
		vc.sx = s->sx;
		vc.sy = s->sy + ( opt_flag( "status" ) ? 1 : 0 );
		c = &vc;
	}
	memset( &f, 0, sizeof f );
	f.sx = c->sx;
	f.sy = c->sy;
	f.cells = util_calloc( (size_t)f.sx * (size_t)f.sy, sizeof *f.cells );
	ren_compose( c, &f );
	text = ren_frame_text( &f );
	util_buf_adds( &ctx->out, text );
	free( text );
	free( f.cells );
	return 0;
}

/**
  * @brief  choose-buffer: pick a paste buffer to paste.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_choose_buffer( cmd_ctx *ctx, const cmd_parsed *a )
{
	menu_item *items;
	char *clip, preview[48];
	int i, n, j;
	const char *src;

	(void)a;
	if ( cmds_need_client( ctx ) != 0 )
	{
		return -1;
	}
	clip = clip_get();
	n = srv_state.nbuffers + ( clip != NULL ? 1 : 0 );
	if ( n == 0 )
	{
		return cmd_error( ctx, "no buffers" );
	}
	items = util_calloc( (size_t)n, sizeof *items );
	for ( i = 0; i < n; i++ )
	{
		src = clip != NULL ? ( i == 0 ? clip : srv_state.buffers[i - 1] ) : srv_state.buffers[i];
		for ( j = 0; src[j] != '\0' && j < (int)sizeof preview - 1; j++ )
		{
			preview[j] = ( src[j] == '\n' || src[j] == '\t' ) ? ' ' : src[j];
		}
		preview[j] = '\0';
		if ( clip != NULL && i == 0 )
		{
			items[i].name = util_printf( "clipboard: %s", preview );
			items[i].cmd = util_strdup( "paste-buffer -p" );
		}
		else
		{
			items[i].name = util_printf( "buffer%d: %s", clip != NULL ? i - 1 : i, preview );
			items[i].cmd = util_printf( "paste-buffer -p -b %d", clip != NULL ? i - 1 : i );
		}
		items[i].key = i < 10 ? (key_code)( '0' + i ) : KEY_NONE;
	}
	free( clip );
	menu_open_menu( ctx->c, "#[align=centre]Paste buffer", items, n, -1, -1 );
	return 0;
}

/**
  * @brief  choose-client: pick a client to detach.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_choose_client( cmd_ctx *ctx, const cmd_parsed *a )
{
	menu_item *items;
	wt_client *c;
	int i, n = 0;

	(void)a;
	if ( cmds_need_client( ctx ) != 0 )
	{
		return -1;
	}
	items = util_calloc( (size_t)srv_state.nclients + 1, sizeof *items );
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( !( c->flags & WT_CF_ATTACHED ) )
		{
			continue;
		}
		items[n].name = util_printf( "%s: %s [%dx%d]", c->name, c->sess != NULL ? c->sess->name : "",
		                             c->sx, c->sy );
		items[n].cmd = util_printf( "detach-client -t %s", c->name );
		items[n].key = n < 10 ? (key_code)( '0' + n ) : KEY_NONE;
		n++;
	}
	menu_open_menu( ctx->c, "#[align=centre]Detach client", items, n, -1, -1 );
	return 0;
}

/**
  * @brief  choose-tree: pick a session, window or pane.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_choose_tree( cmd_ctx *ctx, const cmd_parsed *a )
{
	if ( cmds_need_client( ctx ) != 0 )
	{
		return -1;
	}
	menu_open_tree( ctx->c, CMDS_FLAG( a, 's' ) ? MENU_TREE_SESSIONS : MENU_TREE_WINDOWS );
	return 0;
}

/**
  * @brief  clear-history: drop a pane's scrollback.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_clear_history( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( p->copy != NULL )
	{
		copy_exit( p );
	}
	vt_clear_history( p->term );
	return 0;
}

/**
  * @brief  clock-mode: show the big clock.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_clock_mode( cmd_ctx *ctx, const cmd_parsed *a )
{
	(void)a;
	if ( cmds_need_client( ctx ) != 0 )
	{
		return -1;
	}
	menu_open_clock( ctx->c );
	return 0;
}

/**
  * @brief  command-prompt: read a command (or fill a template) in the status line.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_command_prompt( cmd_ctx *ctx, const cmd_parsed *a )
{
	char *prompt = NULL, *initial = NULL, *comma;

	if ( cmds_need_client( ctx ) != 0 )
	{
		return -1;
	}
	if ( CMDS_VALUE( a, 'p' ) != NULL )
	{
		prompt = util_strdup( CMDS_VALUE( a, 'p' ) );
		comma = strchr( prompt, ',' );
		if ( comma != NULL )
		{
			*comma = '\0';  // several prompts: only the first is used
		}
	}
	if ( CMDS_VALUE( a, 'I' ) != NULL )
	{
		initial = cmds_expand( ctx, CMDS_VALUE( a, 'I' ), NULL, NULL, NULL );
	}
	menu_open_prompt( ctx->c, prompt, initial, a->argc > 0 ? a->argv[0] : NULL,
	                  CMDS_FLAG( a, '1' ) ? MENU_PF_SINGLE : 0 );
	free( prompt );
	free( initial );
	return 0;
}

/**
  * @brief  confirm-before: ask y/n, then run the command.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_confirm( cmd_ctx *ctx, const cmd_parsed *a )
{
	char *prompt;

	if ( cmds_need_client( ctx ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'y' ) )
	{
		return cmd_run_string( ctx, a->argv[0] );
	}
	if ( CMDS_VALUE( a, 'p' ) != NULL )
	{
		prompt = cmds_expand( ctx, CMDS_VALUE( a, 'p' ), NULL, NULL, NULL );
	}
	else
	{
		prompt = util_printf( "Confirm '%s'? (y/n)", a->argv[0] );
	}
	menu_open_confirm( ctx->c, prompt, a->argv[0] );
	free( prompt );
	return 0;
}

/**
  * @brief  copy-mode: enter (or with -q leave) copy mode.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_copy_mode( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'q' ) )
	{
		if ( p->copy != NULL )
		{
			copy_exit( p );
		}
		return 0;
	}
	copy_enter( p, ( CMDS_FLAG( a, 'u' ) ? COPY_PAGE_UP : 0 ) | ( CMDS_FLAG( a, 'e' ) ? COPY_EXIT_BOTTOM : 0 ) );
	srv_redraw_window( w );
	return 0;
}

/**
  * @brief  delete-buffer: delete a paste buffer.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_delete_buffer( cmd_ctx *ctx, const cmd_parsed *a )
{
	int idx;

	if ( cmds_buffer_index( ctx, CMDS_VALUE( a, 'b' ), &idx ) != 0 )
	{
		return -1;
	}
	free( srv_state.buffers[idx] );
	memmove( &srv_state.buffers[idx], &srv_state.buffers[idx + 1],
	         (size_t)( srv_state.nbuffers - idx - 1 ) * sizeof *srv_state.buffers );
	srv_state.nbuffers--;
	return 0;
}

/**
  * @brief  detach-client: detach one, all others, or all of a session's clients.
  *
  * -F (wtmux): the window closes for good: its session keeps running but
  * the window does not open again at the next start (prefix Q).
  *
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_detach( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_client *c;
	int i;

	if ( CMDS_VALUE( a, 's' ) != NULL )
	{
		if ( cmd_find_session( ctx, CMDS_VALUE( a, 's' ), &s ) != 0 )
		{
			return -1;
		}
		for ( i = 0; i < srv_state.nclients; i++ )
		{
			if ( srv_state.clients[i]->sess == s )
			{
				srv_client_detach( srv_state.clients[i] );
			}
		}
		return 0;
	}
	c = cmds_target_client( ctx, CMDS_VALUE( a, 't' ) );
	if ( c == NULL )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'a' ) )
	{
		for ( i = 0; i < srv_state.nclients; i++ )
		{
			if ( srv_state.clients[i] != c )
			{
				srv_client_detach( srv_state.clients[i] );
			}
		}
		return 0;
	}
	if ( CMDS_FLAG( a, 'F' ) && ( c->flags & WT_CF_ATTACHED ) && c->sess != NULL )
	{
		s = c->sess;
		for ( i = 0; i < srv_state.nclients; i++ )
		{
			if ( srv_state.clients[i] != c && srv_state.clients[i]->sess == s
			  && ( srv_state.clients[i]->flags & WT_CF_ATTACHED ) )
			{
				break;
			}
		}
		if ( i == srv_state.nclients )  // the only window showing it
		{
			s->reopen = 0;
			srv_changed();
		}
	}
	srv_client_detach( c );
	return 0;
}

/**
  * @brief  display-menu: show a menu of commands.
  * @param  ctx Context.
  * @param  a Arguments: triples of name, key, command; "" is a separator.
  * @retval 0 or -1.
  */
static int cmds_display_menu( cmd_ctx *ctx, const cmd_parsed *a )
{
	menu_item *items;
	const char *xs = CMDS_VALUE( a, 'x' ), *ys = CMDS_VALUE( a, 'y' );
	int i = 0, n = 0;

	if ( cmds_need_client( ctx ) != 0 )
	{
		return -1;
	}
	items = util_calloc( (size_t)a->argc + 1, sizeof *items );
	while ( i < a->argc )
	{
		if ( a->argv[i][0] == '\0' )
		{
			items[n].key = KEY_NONE;
			n++;
			i++;
			continue;
		}
		if ( i + 2 >= a->argc )
		{
			break;  // an incomplete name / key / command triple
		}
		items[n].name = cmds_expand( ctx, a->argv[i], NULL, NULL, NULL );
		items[n].key = a->argv[i + 1][0] != '\0' ? key_parse( a->argv[i + 1] ) : KEY_NONE;
		items[n].cmd = util_strdup( a->argv[i + 2] );
		n++;
		i += 3;
	}
	menu_open_menu( ctx->c, CMDS_VALUE( a, 'T' ), items, n,
	                xs != NULL && xs[0] >= '0' && xs[0] <= '9' ? atoi( xs ) : -1,
	                ys != NULL && ys[0] >= '0' && ys[0] <= '9' ? atoi( ys ) : -1 );
	return 0;
}

/**
  * @brief  display-message: show or print a format.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_display_message( cmd_ctx *ctx, const cmd_parsed *a )
{
	static const char def[] =
		"[#{session_name}] #{window_index}:#{window_name}, current pane #{pane_index} - (%H:%M %d-%b-%y)";
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	wt_client *c;
	fmt_ctx fc;
	char *text;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	fmt_ctx_fill( &fc, ctx->c, s, w, p );
	text = fmt_expand( a->argc > 0 ? a->argv[0] : ( CMDS_VALUE( a, 'F' ) != NULL ? CMDS_VALUE( a, 'F' ) : def ),
	                   &fc, 1 );
	if ( CMDS_FLAG( a, 'p' ) || ( ctx->flags & CMD_CTX_CONFIG ) )
	{
		cmd_print( ctx, "%s", text );
	}
	else
	{
		c = ( ctx->c != NULL && ( ctx->c->flags & WT_CF_ATTACHED ) ) ? ctx->c : NULL;
		if ( c == NULL )
		{
			int i;

			for ( i = 0; i < srv_state.nclients && c == NULL; i++ )
			{
				if ( ( srv_state.clients[i]->flags & WT_CF_ATTACHED ) && srv_state.clients[i]->sess == s )
				{
					c = srv_state.clients[i];
				}
			}
		}
		if ( c != NULL )
		{
			srv_client_message( c, "%s", text );
		}
		else
		{
			cmd_print( ctx, "%s", text );
		}
	}
	free( text );
	return 0;
}

/**
  * @brief  display-panes: show pane numbers; a digit selects a pane.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_display_panes( cmd_ctx *ctx, const cmd_parsed *a )
{
	(void)a;
	if ( cmds_need_client( ctx ) != 0 )
	{
		return -1;
	}
	menu_open_panes( ctx->c );
	return 0;
}

/**
  * @brief  find-window: select the first window whose name, title or
  *         visible text contains a string.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_find_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	util_buf b;
	int i, j, y, found = 0;

	if ( cmd_find_session( ctx, NULL, &s ) != 0 )
	{
		return -1;
	}
	util_buf_init( &b );
	for ( i = 0; i < s->nwins && !found; i++ )
	{
		w = s->wins[i];
		if ( strstr( w->name, a->argv[0] ) != NULL )
		{
			found = 1;
			break;
		}
		for ( j = 0; j < w->npanes && !found; j++ )
		{
			p = w->panes[j];
			if ( strstr( p->term->title, a->argv[0] ) != NULL )
			{
				found = 1;
				break;
			}
			util_buf_reset( &b );
			for ( y = 0; y < p->term->rows; y++ )
			{
				cmds_capture_line( p->term, vt_history_size( p->term ) + y, &b, 0 );
				util_buf_addc( &b, '\n' );
			}
			if ( b.data != NULL && strstr( b.data, a->argv[0] ) != NULL )
			{
				found = 1;
				srv_window_select( w, p );
			}
		}
		if ( found )
		{
			break;
		}
	}
	util_buf_free( &b );
	if ( !found )
	{
		return cmd_error( ctx, "no windows matching: %s", a->argv[0] );
	}
	srv_session_select( s, s->wins[i] );
	return 0;
}

/**
  * @brief  has-session: succeed if the session exists.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_has_session( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;

	return cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s );
}

/**
  * @brief  if-shell: run one of two commands depending on a condition.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_if_shell( cmd_ctx *ctx, const cmd_parsed *a )
{
	char *v;
	DWORD code = 1;
	int truth;

	if ( CMDS_FLAG( a, 'F' ) )
	{
		v = cmds_expand( ctx, a->argv[0], NULL, NULL, NULL );
		truth = v[0] != '\0' && strcmp( v, "0" ) != 0;
		free( v );
	}
	else
	{
		v = cmds_expand( ctx, a->argv[0], NULL, NULL, NULL );
		truth = cmds_run_process( v, NULL, &code ) == 0 && code == 0;
		free( v );
	}
	if ( truth )
	{
		return cmd_run_string( ctx, a->argv[1] );
	}
	if ( a->argc > 2 )
	{
		return cmd_run_string( ctx, a->argv[2] );
	}
	return 0;
}

/**
  * @brief  join-pane / move-pane: move a pane into another window as a split.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_join_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *ss, *ds;
	wt_window *sw, *dw;
	wt_pane *sp, *dp;
	lay_cell *leaf;
	lay_type type = CMDS_FLAG( a, 'h' ) ? LAY_LEFTRIGHT : LAY_TOPBOTTOM;
	int size, pos;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 's' ), &ss, &sw, &sp ) != 0
	  || cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &ds, &dw, &dp ) != 0 )
	{
		return -1;
	}
	if ( sp == dp )
	{
		return cmd_error( ctx, "source and target panes must be different" );
	}
	if ( CMDS_VALUE( a, 's' ) == NULL && sw == dw )
	{
		// Default source is the marked / last pane in tmux; use the last window's pane.
		if ( ds->last == NULL || ds->last->active == NULL )
		{
			return cmd_error( ctx, "no source pane" );
		}
		sw = ds->last;
		sp = sw->active;
	}
	// Checked again after the default source was chosen: joining a pane to
	// itself would unlink it and then find no leaf to split, leaving the
	// pane running in no window at all.
	if ( sp == dp || lay_find_pane( dw->root, dp ) == NULL )
	{
		return cmd_error( ctx, "source and target panes must be different" );
	}
	cmds_unzoom( dw );
	size = cmds_size_arg( CMDS_VALUE( a, 'l' ) != NULL ? CMDS_VALUE( a, 'l' ) : CMDS_VALUE( a, 'p' ),
	                      type == LAY_LEFTRIGHT ? dp->sx : dp->sy );
	if ( CMDS_VALUE( a, 'p' ) != NULL && CMDS_VALUE( a, 'l' ) == NULL )
	{
		size = ( type == LAY_LEFTRIGHT ? dp->sx : dp->sy ) * atoi( CMDS_VALUE( a, 'p' ) ) / 100;
	}
	if ( ( type == LAY_LEFTRIGHT ? dp->sx : dp->sy ) < 3 )
	{
		return cmd_error( ctx, "no space for new pane" );
	}
	if ( sw->npanes == 1 && sw != dw )
	{
		// Moving the only pane: the source window goes away afterwards.
		sw->npanes = 0;
		sw->active = NULL;
		lay_free( sw->root );
		sw->root = NULL;
	}
	else
	{
		cmds_unlink_pane( sp );
	}
	leaf = lay_find_pane( dw->root, dp );
	sp->win = dw;
	if ( lay_split( &dw->root, leaf, type, size, CMDS_FLAG( a, 'b' ), sp, NULL ) != 0 )
	{
		return cmd_error( ctx, "no space for new pane" );
	}
	for ( pos = 0; pos < dw->npanes && dw->panes[pos] != dp; pos++ )
	{
	}
	if ( !CMDS_FLAG( a, 'b' ) )
	{
		pos++;
	}
	dw->panes = util_realloc( dw->panes, (size_t)( dw->npanes + 1 ) * sizeof *dw->panes );
	memmove( &dw->panes[pos + 1], &dw->panes[pos], (size_t)( dw->npanes - pos ) * sizeof *dw->panes );
	dw->panes[pos] = sp;
	dw->npanes++;
	srv_window_layout_changed( dw );
	if ( !CMDS_FLAG( a, 'd' ) )
	{
		srv_window_select( dw, sp );
		srv_session_select( ds, dw );
	}
	if ( sw->npanes == 0 )
	{
		srv_window_destroy( sw );
	}
	srv_changed();
	return 0;
}

/**
  * @brief  kill-pane: destroy a pane (or all others with -a).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_kill_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'a' ) )
	{
		while ( w->npanes > 1 )
		{
			srv_pane_destroy( w->panes[w->panes[0] == p ? 1 : 0] );
		}
		return 0;
	}
	srv_pane_destroy( p );
	ctx->p = NULL;
	ctx->w = NULL;
	return 0;
}

/**
  * @brief  kill-server: save, then stop the server and everything in it.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_kill_server( cmd_ctx *ctx, const cmd_parsed *a )
{
	char *err = NULL;

	(void)a;
	// Keep the layout for the next start: kill-server is how a user stops
	// wtmux, not a request to forget the sessions.
	if ( opt_num( "auto-save-interval" ) > 0 && srv_state.nsessions > 0
	  && save_sessions( NULL, 1, &err ) != 0 )
	{
		cmd_error( ctx, "save failed: %s", err );
		free( err );
	}
	srv_state.ending = 1;
	srv_state.exiting = 1;
	// Before the reply goes out: once `wtmux kill-server` returns, the next
	// wtmux command must not reach this server any more.
	srv_stop_listening();
	return 0;
}

/**
  * @brief  kill-session: destroy a session (or all others with -a); -C only
  *         clears the session's bell and activity alerts, as in tmux.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_kill_session( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	int i;

	if ( cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'C' ) )
	{
		for ( i = 0; i < s->nwins; i++ )
		{
			s->wins[i]->flags &= ~( WT_WINF_BELL | WT_WINF_ACTIVITY );
		}
		srv_redraw_session( s );
		return 0;
	}
	if ( CMDS_FLAG( a, 'a' ) )
	{
		for ( i = srv_state.nsessions - 1; i >= 0; i-- )
		{
			if ( srv_state.sessions[i] != s )
			{
				srv_session_destroy( srv_state.sessions[i] );
			}
		}
		return 0;
	}
	srv_session_destroy( s );
	ctx->s = NULL;
	ctx->w = NULL;
	ctx->p = NULL;
	return 0;
}

/**
  * @brief  kill-window: destroy a window (or all others with -a).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_kill_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'a' ) )
	{
		while ( s->nwins > 1 )
		{
			srv_window_destroy( s->wins[s->wins[0] == w ? 1 : 0] );
		}
		return 0;
	}
	srv_window_destroy( w );
	ctx->w = NULL;
	ctx->p = NULL;
	return 0;
}

/**
  * @brief  last-pane: select the previously active pane.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_last_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 )
	{
		return -1;
	}
	if ( w->last == NULL )
	{
		return cmd_error( ctx, "no last pane" );
	}
	srv_window_select( w, w->last );
	return 0;
}

/**
  * @brief  last-window: select the previously current window.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_last_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;

	if ( cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s ) != 0 )
	{
		return -1;
	}
	if ( s->last == NULL )
	{
		return cmd_error( ctx, "no last window" );
	}
	srv_session_select( s, s->last );
	return 0;
}

/**
  * @brief  list-buffers: list paste buffers.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_list_buffers( cmd_ctx *ctx, const cmd_parsed *a )
{
	char preview[64];
	int i, j;

	(void)a;
	for ( i = 0; i < srv_state.nbuffers; i++ )
	{
		for ( j = 0; srv_state.buffers[i][j] != '\0' && j < (int)sizeof preview - 1; j++ )
		{
			preview[j] = srv_state.buffers[i][j] == '\n' ? ' ' : srv_state.buffers[i][j];
		}
		preview[j] = '\0';
		cmd_print( ctx, "buffer%d: %zu bytes: \"%s\"", i, strlen( srv_state.buffers[i] ), preview );
	}
	return 0;
}

/**
  * @brief  list-clients: list attached clients.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_list_clients( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *f = CMDS_VALUE( a, 'F' );
	wt_client *c;
	char *line;
	int i;

	for ( i = 0; i < srv_state.nclients; i++ )
	{
		c = srv_state.clients[i];
		if ( !( c->flags & WT_CF_ATTACHED ) )
		{
			continue;
		}
		if ( f != NULL )
		{
			fmt_ctx fc;

			fmt_ctx_fill( &fc, c, NULL, NULL, NULL );
			line = fmt_expand( f, &fc, 0 );
		}
		else
		{
			line = util_printf( "%s: %s [%dx%d]", c->name, c->sess != NULL ? c->sess->name : "", c->sx, c->sy );
		}
		cmd_print( ctx, "%s", line );
		free( line );
	}
	return 0;
}

/**
  * @brief  list-commands: list commands and their usage.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_list_commands( cmd_ctx *ctx, const cmd_parsed *a )
{
	size_t i;

	for ( i = 0; i < UTIL_ARRAY_LEN( cmds_table ); i++ )
	{
		if ( a->argc > 0 && strcmp( a->argv[0], cmds_table[i].name ) != 0 )
		{
			continue;
		}
		if ( cmds_table[i].alias != NULL )
		{
			cmd_print( ctx, "%s (%s) %s", cmds_table[i].name, cmds_table[i].alias, cmds_table[i].usage );
		}
		else
		{
			cmd_print( ctx, "%s %s", cmds_table[i].name, cmds_table[i].usage );
		}
	}
	return 0;
}

/**
  * @brief  list-keys: list bindings (-N: with descriptions).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_list_keys( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *only = CMDS_VALUE( a, 'T' );
	char name[48], prefix[48], *q;
	key_table **tables;
	key_table *t;
	key_code key = KEY_NONE;
	int n, i, j;

	if ( a->argc > 0 )
	{
		key = key_parse( a->argv[0] );
		if ( key == KEY_NONE )
		{
			return cmd_error( ctx, "unknown key: %s", a->argv[0] );
		}
	}
	key_name( key_parse( opt_str( "prefix" ) ), prefix, sizeof prefix );
	tables = key_tables( &n );
	for ( i = 0; i < n; i++ )
	{
		t = tables[i];
		if ( only != NULL && strcmp( t->name, only ) != 0 )
		{
			continue;
		}
		if ( CMDS_FLAG( a, 'N' ) && only == NULL && strcmp( t->name, "prefix" ) != 0 && strcmp( t->name, "root" ) != 0 )
		{
			continue;
		}
		for ( j = 0; j < t->n; j++ )
		{
			if ( key != KEY_NONE && t->b[j].key != key )
			{
				continue;
			}
			key_name( t->b[j].key, name, sizeof name );
			if ( CMDS_FLAG( a, 'N' ) )
			{
				if ( t->b[j].note == NULL && !CMDS_FLAG( a, 'a' ) )
				{
					continue;
				}
				cmd_print( ctx, "%s%s%-12s %s", strcmp( t->name, "prefix" ) == 0 ? prefix : "",
				           strcmp( t->name, "prefix" ) == 0 ? " " : "", name,
				           t->b[j].note != NULL ? t->b[j].note : t->b[j].cmd );
			}
			else
			{
				q = cmd_quote( name );
				cmd_print( ctx, "bind-key %s-T %-12s %-10s %s", t->b[j].repeat ? "-r " : "   ", t->name, q, t->b[j].cmd );
				free( q );
			}
			if ( CMDS_FLAG( a, '1' ) )
			{
				return 0;
			}
		}
	}
	if ( key != KEY_NONE && ctx->out.len == 0 )
	{
		return cmd_error( ctx, "unknown key: %s", a->argv[0] );
	}
	return 0;
}

/**
  * @brief  list-panes: list panes of a window, session (-s) or all (-a).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_list_panes( cmd_ctx *ctx, const cmd_parsed *a )
{
	static const char def[] = "#{pane_index}: [#{pane_width}x#{pane_height}] [history #{history_size}/"
	                          "#{history_limit}] #{pane_id} #{pane_profile} #{pane_current_path}"
	                          "#{?pane_active, (active),}";
	const char *f = CMDS_VALUE( a, 'F' ) != NULL ? CMDS_VALUE( a, 'F' ) : def;
	wt_session *s;
	wt_window *w;
	fmt_ctx fc;
	char *line;
	size_t errlen = ctx->err.len;
	int i, j, k, errors = ctx->errors;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 && !CMDS_FLAG( a, 'a' ) )
	{
		return -1;
	}
	// With -a a missing target does not matter: drop the error the lookup
	// just added, but not those of earlier commands (config errors).
	ctx->errors = errors;
	ctx->err.len = errlen;
	if ( ctx->err.data != NULL )
	{
		ctx->err.data[errlen] = '\0';
	}
	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		if ( !CMDS_FLAG( a, 'a' ) && srv_state.sessions[i] != s )
		{
			continue;
		}
		for ( j = 0; j < srv_state.sessions[i]->nwins; j++ )
		{
			wt_window *ww = srv_state.sessions[i]->wins[j];

			if ( !CMDS_FLAG( a, 'a' ) && !CMDS_FLAG( a, 's' ) && ww != w )
			{
				continue;
			}
			for ( k = 0; k < ww->npanes; k++ )
			{
				fmt_ctx_fill( &fc, ctx->c, srv_state.sessions[i], ww, ww->panes[k] );
				line = fmt_expand( f, &fc, 0 );
				if ( ( CMDS_FLAG( a, 'a' ) || CMDS_FLAG( a, 's' ) ) && CMDS_VALUE( a, 'F' ) == NULL )
				{
					cmd_print( ctx, "%s%s%d.%s", CMDS_FLAG( a, 'a' ) ? srv_state.sessions[i]->name : "",
					           CMDS_FLAG( a, 'a' ) ? ":" : "", ww->idx, line );
				}
				else
				{
					cmd_print( ctx, "%s", line );
				}
				free( line );
			}
		}
	}
	return 0;
}

/**
  * @brief  list-sessions: list sessions.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_list_sessions( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *f = CMDS_VALUE( a, 'F' );
	wt_session *s;
	fmt_ctx fc;
	char created[64], *line, *att;
	int i;

	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		fmt_ctx_fill( &fc, NULL, s, NULL, NULL );
		if ( f != NULL )
		{
			line = fmt_expand( f, &fc, 0 );
		}
		else
		{
			strftime( created, sizeof created, "%a %b %d %H:%M:%S %Y", localtime( &s->created ) );
			att = fmt_expand( "#{session_attached}", &fc, 0 );
			line = util_printf( "%s: %d windows (created %s)%s", s->name, s->nwins, created,
			                    atoi( att ) > 0 ? " (attached)" : "" );
			free( att );
		}
		cmd_print( ctx, "%s", line );
		free( line );
	}
	return 0;
}

/**
  * @brief  list-shells: list shell profiles.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_list_shells( cmd_ctx *ctx, const cmd_parsed *a )
{
	const sh_profile *p, *def = sh_default();
	int i;

	(void)a;
	for ( i = 0; i < sh_count(); i++ )
	{
		p = sh_get( i );
		cmd_print( ctx, "%-10s [%c] %-22s %s%s", p->name, p->key != 0 ? p->key : ' ', p->title, p->cmdline,
		           p == def ? " (default)" : "" );
	}
	return 0;
}

/**
  * @brief  list-windows: list windows of a session (or all with -a).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_list_windows( cmd_ctx *ctx, const cmd_parsed *a )
{
	static const char def[] = "#{window_index}: #{window_name}#{window_flags} (#{window_panes} panes) "
	                          "[#{window_width}x#{window_height}] [layout #{window_layout}] #{window_id}"
	                          "#{?window_active, (active),}";
	const char *f = CMDS_VALUE( a, 'F' ) != NULL ? CMDS_VALUE( a, 'F' ) : def;
	wt_session *s = NULL;
	fmt_ctx fc;
	char *line;
	int i, j;

	if ( !CMDS_FLAG( a, 'a' ) && cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s ) != 0 )
	{
		return -1;
	}
	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		if ( s != NULL && srv_state.sessions[i] != s )
		{
			continue;
		}
		for ( j = 0; j < srv_state.sessions[i]->nwins; j++ )
		{
			fmt_ctx_fill( &fc, ctx->c, srv_state.sessions[i], srv_state.sessions[i]->wins[j], NULL );
			line = fmt_expand( f, &fc, 0 );
			if ( s == NULL && CMDS_VALUE( a, 'F' ) == NULL )
			{
				cmd_print( ctx, "%s:%s", srv_state.sessions[i]->name, line );
			}
			else
			{
				cmd_print( ctx, "%s", line );
			}
			free( line );
		}
	}
	return 0;
}

/**
  * @brief  load-buffer: read a file into a paste buffer.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_load_buffer( cmd_ctx *ctx, const cmd_parsed *a )
{
	wchar_t *wp = util_to_wide( a->argv[0] );
	FILE *f = _wfopen( wp, L"rb" );
	util_buf b;
	char buf[4096];
	size_t n;

	free( wp );
	if ( f == NULL )
	{
		return cmd_error( ctx, "%s: can't open file", a->argv[0] );
	}
	util_buf_init( &b );
	while ( ( n = fread( buf, 1, sizeof buf, f ) ) > 0 )
	{
		util_buf_add( &b, buf, n );
	}
	fclose( f );
	srv_buffer_push( b.data != NULL ? b.data : "", CMDS_FLAG( a, 'w' ) );
	util_buf_free( &b );
	return 0;
}

/**
  * @brief  move-window: move a window to another index or session (-r renumbers).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_move_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *ss, *ds;
	wt_window *w, *other;
	int idx, i;

	if ( CMDS_FLAG( a, 'r' ) )
	{
		if ( cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &ds ) != 0 )
		{
			return -1;
		}
		srv_session_renumber( ds );
		return 0;
	}
	if ( cmd_find_window( ctx, CMDS_VALUE( a, 's' ), &ss, &w ) != 0
	  || cmd_find_index( ctx, CMDS_VALUE( a, 't' ), &ds, &idx ) != 0 )
	{
		return -1;
	}
	other = NULL;
	for ( i = 0; i < ds->nwins; i++ )
	{
		if ( ds->wins[i]->idx == idx )
		{
			other = ds->wins[i];
		}
	}
	if ( other == w )
	{
		return 0;
	}
	if ( other != NULL )
	{
		if ( !CMDS_FLAG( a, 'k' ) )
		{
			return cmd_error( ctx, "index in use: %d", idx );
		}
		// Free without the session cascade or renumbering: w takes its place.
		srv_window_free( other );
	}
	if ( ss == ds )
	{
		if ( idx < 0 )
		{
			for ( idx = opt_num( "base-index" ); ; idx++ )
			{
				for ( i = 0; i < ds->nwins && ds->wins[i]->idx != idx; i++ )
				{
				}
				if ( i == ds->nwins )
				{
					break;
				}
			}
		}
		srv_window_set_index( w, idx );
		if ( ds->cur == NULL )
		{
			srv_session_select( ds, w );
		}
		if ( opt_flag( "renumber-windows" ) )
		{
			srv_session_renumber( ds );
		}
		return 0;
	}
	// Moving between sessions: unlink from the source, link into the target.
	for ( i = 0; i < ss->nwins; i++ )
	{
		if ( ss->wins[i] == w )
		{
			memmove( &ss->wins[i], &ss->wins[i + 1], (size_t)( ss->nwins - i - 1 ) * sizeof *ss->wins );
			ss->nwins--;
			break;
		}
	}
	if ( ss->cur == w )
	{
		ss->cur = ss->last != NULL && ss->last != w ? ss->last : ( ss->nwins > 0 ? ss->wins[0] : NULL );
	}
	if ( ss->last == w )
	{
		ss->last = NULL;
	}
	other = srv_window_create( ds, idx );
	if ( other == NULL )
	{
		return cmd_error( ctx, "index in use: %d", idx );
	}
	// Reuse the slot srv_window_create made, but keep the moved window object.
	for ( i = 0; i < ds->nwins; i++ )
	{
		if ( ds->wins[i] == other )
		{
			ds->wins[i] = w;
		}
	}
	w->idx = other->idx;
	w->sess = ds;
	free( other );
	srv_window_resize( w, ds->sx, ds->sy );
	if ( !CMDS_FLAG( a, 'd' ) || ds->cur == NULL )
	{
		srv_session_select( ds, w );
	}
	if ( opt_flag( "renumber-windows" ) )
	{
		srv_session_renumber( ds );
	}
	if ( ss->nwins == 0 )
	{
		srv_session_destroy( ss );
	}
	else
	{
		if ( opt_flag( "renumber-windows" ) )
		{
			srv_session_renumber( ss );
		}
		srv_redraw_session( ss );
	}
	srv_changed();
	return 0;
}

/**
  * @brief  new-session: create a session (and attach unless -d).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_new_session( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *name = CMDS_VALUE( a, 's' );
	wt_session *s = NULL;
	wt_window *w;
	char *err = NULL, *command, cwd[WT_PATH_MAX];
	int sx, sy, detached = CMDS_FLAG( a, 'd' ), status = opt_flag( "status" ) ? 1 : 0;

	if ( name != NULL && ( strchr( name, ':' ) != NULL || strchr( name, '.' ) != NULL ) )
	{
		return cmd_error( ctx, "invalid session: %s", name );
	}
	if ( cmds_check_profile( ctx, a ) != 0 )
	{
		return -1;
	}
	// A plain "wtmux" going back to an existing session is handled before
	// this, in srv_handle_command(); "new-session" always makes one.
	if ( name != NULL && srv_session_find( name ) != NULL )
	{
		if ( CMDS_FLAG( a, 'A' ) )
		{
			s = srv_session_find( name );
		}
		else
		{
			return cmd_error( ctx, "duplicate session: %s", name );
		}
	}
	if ( !detached && ( ctx->c == NULL || !( ctx->c->flags & WT_CF_TTY ) ) )
	{
		return cmd_error( ctx, "open terminal failed: not a terminal" );
	}
	if ( s == NULL )
	{
		if ( !detached && ctx->c != NULL )
		{
			sx = ctx->c->sx;
			sy = ctx->c->sy - status;
		}
		else
		{
			sx = 80;
			sy = 24;
			sscanf( opt_str( "default-size" ), "%dx%d", &sx, &sy );
		}
		if ( CMDS_VALUE( a, 'x' ) != NULL && atoi( CMDS_VALUE( a, 'x' ) ) > 0 )
		{
			sx = atoi( CMDS_VALUE( a, 'x' ) );
		}
		if ( CMDS_VALUE( a, 'y' ) != NULL && atoi( CMDS_VALUE( a, 'y' ) ) > 0 )
		{
			sy = atoi( CMDS_VALUE( a, 'y' ) );
		}
		if ( CMDS_VALUE( a, 'c' ) != NULL )
		{
			util_strlcpy( cwd, CMDS_VALUE( a, 'c' ), sizeof cwd );
		}
		else
		{
			util_strlcpy( cwd, ctx->c != NULL ? ctx->c->cwd : "", sizeof cwd );
		}
		s = srv_session_create( name, cwd, sx, UTIL_MAX( sy, 1 ) );
		command = cmds_join_args( a, 0 );
		w = srv_window_new( s, -1, CMDS_VALUE( a, 'n' ), CMDS_VALUE( a, 'S' ), command, s->start_dir, &err );
		free( command );
		if ( w == NULL )
		{
			srv_session_destroy( s );
			cmd_error( ctx, "%s", err != NULL ? err : "create window failed" );
			free( err );
			return -1;
		}
		srv_session_select( s, w );
	}
	ctx->s = s;
	ctx->w = s->cur;
	ctx->p = s->cur != NULL ? s->cur->active : NULL;
	if ( CMDS_FLAG( a, 'P' ) )
	{
		cmd_print( ctx, "%s:", s->name );
	}
	if ( !detached )
	{
		srv_client_attach( ctx->c, s );
	}
	return 0;
}

/**
  * @brief  new-window: create a window (shell chooser from key bindings).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_new_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	char *err = NULL, *command, cwd[WT_PATH_MAX];
	int idx, i;

	if ( cmd_find_index( ctx, CMDS_VALUE( a, 't' ), &s, &idx ) != 0 || cmds_check_profile( ctx, a ) != 0 )
	{
		return -1;
	}
	if ( cmds_chooser( ctx, "new-window", a, "#[align=centre]New window" ) )
	{
		return 0;
	}
	if ( ( CMDS_FLAG( a, 'a' ) || CMDS_FLAG( a, 'b' ) ) && s->cur != NULL )
	{
		// Insert next to the current window, shifting the later ones up.
		idx = s->cur->idx + ( CMDS_FLAG( a, 'a' ) ? 1 : 0 );
		for ( i = s->nwins - 1; i >= 0 && s->wins[i]->idx >= idx; i-- )
		{
			s->wins[i]->idx++;  // windows are sorted, so order and uniqueness hold
		}
	}
	cmds_new_path( ctx, a, cwd, sizeof cwd );
	if ( idx >= 0 && CMDS_FLAG( a, 'k' ) )
	{
		for ( i = 0; i < s->nwins; i++ )
		{
			if ( s->wins[i]->idx == idx )
			{
				// No session cascade: the new window replaces this one.
				srv_window_free( s->wins[i] );
				break;
			}
		}
	}
	command = cmds_join_args( a, 0 );
	w = srv_window_new( s, idx, CMDS_VALUE( a, 'n' ), CMDS_VALUE( a, 'S' ), command, cwd, &err );
	free( command );
	if ( w == NULL )
	{
		cmd_error( ctx, "%s", err != NULL ? err : "create window failed" );
		free( err );
		if ( s->nwins == 0 )
		{
			srv_session_destroy( s );
		}
		return -1;
	}
	if ( !CMDS_FLAG( a, 'd' ) || s->cur == NULL )
	{
		srv_session_select( s, w );
	}
	ctx->s = s;
	ctx->w = w;
	ctx->p = w->active;
	if ( CMDS_FLAG( a, 'P' ) )
	{
		cmd_print( ctx, "%s:%d.%d", s->name, w->idx, srv_pane_index( w->active ) );
	}
	return 0;
}

/**
  * @brief  next-layout: cycle to the next preset layout.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_next_layout( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 )
	{
		return -1;
	}
	cmds_apply_preset( w, ( w->layout_idx + 1 ) % LAY_NPRESETS );
	return 0;
}

/**
  * @brief  next-window: select the next window (-a: with an alert).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_next_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	int i, k, n;

	if ( cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s ) != 0 )
	{
		return -1;
	}
	n = s->nwins;
	for ( i = 0; i < n && s->wins[i] != s->cur; i++ )
	{
	}
	for ( k = 1; k <= n; k++ )
	{
		wt_window *w = s->wins[( i + k ) % n];

		if ( !CMDS_FLAG( a, 'a' ) || ( w->flags & ( WT_WINF_BELL | WT_WINF_ACTIVITY ) ) )
		{
			if ( w == s->cur && CMDS_FLAG( a, 'a' ) )
			{
				break;
			}
			srv_session_select( s, w );
			return 0;
		}
	}
	return cmd_error( ctx, "no next window" );
}

/**
  * @brief  paste-buffer: paste the Windows clipboard or a buffer into a pane.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_paste_buffer( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	char *text = NULL;
	const char *sep = CMDS_VALUE( a, 's' );
	util_buf b;
	int idx = -1;
	const char *t;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( CMDS_VALUE( a, 'b' ) == NULL && opt_flag( "paste-from-clipboard" ) )
	{
		text = clip_get();
	}
	if ( text == NULL )
	{
		if ( cmds_buffer_index( ctx, CMDS_VALUE( a, 'b' ), &idx ) != 0 )
		{
			return -1;
		}
		text = util_strdup( srv_state.buffers[idx] );
	}
	if ( p->copy != NULL )
	{
		copy_exit( p );
	}
	if ( sep != NULL )
	{
		util_buf_init( &b );
		for ( t = text; *t != '\0'; t++ )
		{
			if ( *t == '\n' )
			{
				util_buf_adds( &b, sep );
			}
			else
			{
				util_buf_addc( &b, *t );
			}
		}
		free( text );
		text = util_buf_detach( &b );
		srv_pane_paste( p, text, CMDS_FLAG( a, 'p' ), 1 );
	}
	else
	{
		// From a key binding or menu: a person is pasting, so a multi-line
		// paste asks first.  Scripts and the command line never ask.
		srv_pane_paste_ask( ( ctx->flags & CMD_CTX_KEY ) ? ctx->c : NULL, p, text,
		                    CMDS_FLAG( a, 'p' ), CMDS_FLAG( a, 'r' ) );
	}
	free( text );
	if ( CMDS_FLAG( a, 'd' ) && idx >= 0 )
	{
		free( srv_state.buffers[idx] );
		memmove( &srv_state.buffers[idx], &srv_state.buffers[idx + 1],
		         (size_t)( srv_state.nbuffers - idx - 1 ) * sizeof *srv_state.buffers );
		srv_state.nbuffers--;
	}
	return 0;
}

/**
  * @brief  previous-layout: cycle to the previous preset layout.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_previous_layout( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 )
	{
		return -1;
	}
	cmds_apply_preset( w, ( w->layout_idx <= 0 ? LAY_NPRESETS : w->layout_idx ) - 1 );
	return 0;
}

/**
  * @brief  previous-window: select the previous window (-a: with an alert).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_previous_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	int i, k, n;

	if ( cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s ) != 0 )
	{
		return -1;
	}
	n = s->nwins;
	for ( i = 0; i < n && s->wins[i] != s->cur; i++ )
	{
	}
	for ( k = 1; k <= n; k++ )
	{
		wt_window *w = s->wins[( ( i - k ) % n + n ) % n];

		if ( !CMDS_FLAG( a, 'a' ) || ( w->flags & ( WT_WINF_BELL | WT_WINF_ACTIVITY ) ) )
		{
			if ( w == s->cur && CMDS_FLAG( a, 'a' ) )
			{
				break;
			}
			srv_session_select( s, w );
			return 0;
		}
	}
	return cmd_error( ctx, "no previous window" );
}

/**
  * @brief  refresh-client: repaint the client.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_refresh( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_client *c = cmds_target_client( ctx, CMDS_VALUE( a, 't' ) );

	if ( c == NULL )
	{
		return -1;
	}
	srv_redraw_client( c );
	return 0;
}

/**
  * @brief  rename-session.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_rename_session( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;

	if ( cmd_find_session( ctx, CMDS_VALUE( a, 't' ), &s ) != 0 )
	{
		return -1;
	}
	if ( a->argv[0][0] == '\0' || strchr( a->argv[0], ':' ) != NULL || strchr( a->argv[0], '.' ) != NULL )
	{
		return cmd_error( ctx, "invalid session: %s", a->argv[0] );
	}
	if ( srv_session_find( a->argv[0] ) != NULL && srv_session_find( a->argv[0] ) != s )
	{
		return cmd_error( ctx, "duplicate session: %s", a->argv[0] );
	}
	util_strlcpy( s->name, a->argv[0], sizeof s->name );
	srv_redraw_session( s );
	srv_changed();
	return 0;
}

/**
  * @brief  rename-window (turns automatic-rename off for the window).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_rename_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 )
	{
		return -1;
	}
	util_strlcpy( w->name, a->argv[0], sizeof w->name );
	w->auto_rename = 0;
	srv_redraw_session( s );
	srv_changed();
	return 0;
}

/**
  * @brief  resize-pane: move borders, set a size, or toggle zoom (-Z).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_resize_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	lay_cell *leaf, *c;
	int n = a->argc > 0 ? atoi( a->argv[0] ) : 1, want, delta, axis;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'Z' ) )
	{
		if ( w->active != p )
		{
			srv_window_select( w, p );
		}
		srv_window_zoom( w, -1 );
		srv_changed();
		return 0;
	}
	if ( CMDS_FLAG( a, 'M' ) || CMDS_FLAG( a, 'T' ) )
	{
		return 0;
	}
	cmds_unzoom( w );
	if ( n <= 0 )
	{
		n = 1;
	}
	leaf = lay_find_pane( w->root, p );
	if ( leaf == NULL )
	{
		return 0;
	}
	for ( axis = 0; axis < 2; axis++ )
	{
		const char *v = CMDS_VALUE( a, axis == 0 ? 'x' : 'y' );

		if ( v == NULL )
		{
			continue;
		}
		want = cmds_size_arg( v, axis == 0 ? w->sx : w->sy );
		delta = want - ( axis == 0 ? p->sx : p->sy );
		// Grow from the trailing edge if there is one, else from the leading one.
		for ( c = leaf; c->parent != NULL; c = c->parent )
		{
			if ( c->parent->type == ( axis == 0 ? LAY_LEFTRIGHT : LAY_TOPBOTTOM ) )
			{
				break;
			}
		}
		if ( c->parent == NULL || delta == 0 )
		{
			continue;
		}
		if ( c != c->parent->kids[c->parent->nkids - 1] )
		{
			lay_move_edge( c, delta );
		}
		else
		{
			int i;

			for ( i = 0; c->parent->kids[i] != c; i++ )
			{
			}
			lay_move_edge( c->parent->kids[i - 1], -delta );
		}
	}
	if ( CMDS_FLAG( a, 'L' ) )
	{
		lay_resize_pane( leaf, LAY_DIR_LEFT, n );
	}
	if ( CMDS_FLAG( a, 'R' ) )
	{
		lay_resize_pane( leaf, LAY_DIR_RIGHT, n );
	}
	if ( CMDS_FLAG( a, 'U' ) )
	{
		lay_resize_pane( leaf, LAY_DIR_UP, n );
	}
	if ( CMDS_FLAG( a, 'D' ) )
	{
		lay_resize_pane( leaf, LAY_DIR_DOWN, n );
	}
	srv_window_layout_changed( w );
	srv_changed();
	return 0;
}

/**
  * @brief  respawn-pane: restart a pane's process.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_respawn_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	char *err = NULL, *command;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( CMDS_VALUE( a, 'S' ) != NULL )
	{
		if ( sh_find( CMDS_VALUE( a, 'S' ) ) == NULL )
		{
			return cmd_error( ctx, "unknown shell profile: %s", CMDS_VALUE( a, 'S' ) );
		}
		util_strlcpy( p->profile, sh_find( CMDS_VALUE( a, 'S' ) )->name, sizeof p->profile );
	}
	if ( CMDS_VALUE( a, 'c' ) != NULL )
	{
		util_strlcpy( p->start_dir, CMDS_VALUE( a, 'c' ), sizeof p->start_dir );
	}
	command = cmds_join_args( a, 0 );
	if ( command != NULL )
	{
		free( p->command );
		p->command = command;
	}
	if ( srv_pane_respawn( p, CMDS_FLAG( a, 'k' ), &err ) != 0 )
	{
		cmd_error( ctx, "%s", err );
		free( err );
		return -1;
	}
	return 0;
}

/**
  * @brief  respawn-window: keep one pane and restart its process.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_respawn_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	char *err = NULL;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 )
	{
		return -1;
	}
	if ( !CMDS_FLAG( a, 'k' ) )
	{
		int i;

		for ( i = 0; i < w->npanes; i++ )
		{
			if ( w->panes[i]->pty != NULL )
			{
				return cmd_error( ctx, "window %s:%d still active", s->name, w->idx );
			}
		}
	}
	while ( w->npanes > 1 )
	{
		srv_pane_destroy( w->panes[1] );
	}
	if ( srv_pane_respawn( w->panes[0], 1, &err ) != 0 )
	{
		cmd_error( ctx, "%s", err );
		free( err );
		return -1;
	}
	return 0;
}

/**
  * @brief  restore-session: recreate sessions from the save file.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_restore_session( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *first = NULL;
	char *err = NULL;
	int n;

	n = save_restore( a->argc > 0 ? a->argv[0] : NULL, &first, &err );
	if ( n < 0 )
	{
		cmd_error( ctx, "%s", err != NULL ? err : "restore failed" );
		free( err );
		return -1;
	}
	free( err );
	if ( n == 0 )
	{
		if ( !CMDS_FLAG( a, 'q' ) )
		{
			if ( ctx->c != NULL && ( ctx->c->flags & WT_CF_ATTACHED ) )
			{
				srv_client_message( ctx->c, "Nothing to restore (saved sessions are already running)" );
			}
			else
			{
				cmd_print( ctx, "nothing to restore" );
			}
		}
		return 0;
	}
	if ( ctx->c != NULL && ( ctx->c->flags & WT_CF_ATTACHED ) && first != NULL )
	{
		srv_client_attach( ctx->c, first );
		srv_client_message( ctx->c, "Restored %d session%s", n, n == 1 ? "" : "s" );
	}
	else if ( !CMDS_FLAG( a, 'q' ) )
	{
		cmd_print( ctx, "restored %d session%s", n, n == 1 ? "" : "s" );
	}
	return 0;
}

/**
  * @brief  rotate-window: rotate pane positions (the active position stays active).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_rotate_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	lay_cell *leaves[256];
	wt_session *s;
	wt_window *w;
	void *first;
	int n, i, act = 0;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 )
	{
		return -1;
	}
	cmds_unzoom( w );
	n = lay_leaves( w->root, leaves, (int)UTIL_ARRAY_LEN( leaves ) );
	if ( n < 2 )
	{
		return 0;
	}
	for ( i = 0; i < n; i++ )
	{
		if ( leaves[i]->pane == w->active )
		{
			act = i;
		}
	}
	if ( CMDS_FLAG( a, 'D' ) )
	{
		first = leaves[n - 1]->pane;
		for ( i = n - 1; i > 0; i-- )
		{
			leaves[i]->pane = leaves[i - 1]->pane;
		}
		leaves[0]->pane = first;
	}
	else
	{
		first = leaves[0]->pane;
		for ( i = 0; i < n - 1; i++ )
		{
			leaves[i]->pane = leaves[i + 1]->pane;
		}
		leaves[n - 1]->pane = first;
	}
	srv_window_sync_order( w );
	srv_window_layout_changed( w );
	srv_window_select( w, leaves[act]->pane );
	srv_changed();
	return 0;
}

/**
  * @brief  run-shell: run a command through cmd.exe; its output is shown.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_run_shell( cmd_ctx *ctx, const cmd_parsed *a )
{
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	util_buf out;
	char *cmd, *line;
	wchar_t *wl;
	DWORD code = 0;

	if ( a->argc == 0 )
	{
		return 0;
	}
	cmd = cmds_expand( ctx, a->argv[0], NULL, NULL, NULL );
	if ( CMDS_FLAG( a, 'C' ) )
	{
		int rc = cmd_run_string( ctx, cmd );

		free( cmd );
		return rc;
	}
	if ( CMDS_FLAG( a, 'b' ) )
	{
		memset( &si, 0, sizeof si );
		si.cb = sizeof si;
		line = util_printf( "cmd.exe /d /c %s", cmd );
		wl = util_to_wide( line );
		free( line );
		if ( CreateProcessW( NULL, wl, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi ) )
		{
			CloseHandle( pi.hThread );
			CloseHandle( pi.hProcess );
		}
		free( wl );
		free( cmd );
		return 0;
	}
	util_buf_init( &out );
	if ( cmds_run_process( cmd, &out, &code ) != 0 )
	{
		util_buf_free( &out );
		cmd_error( ctx, "failed to run: %s", cmd );
		free( cmd );
		return -1;
	}
	if ( out.len > 0 )
	{
		util_buf_add( &ctx->out, out.data, out.len );
	}
	if ( code != 0 )
	{
		cmd_error( ctx, "'%s' returned %lu", cmd, (unsigned long)code );
	}
	util_buf_free( &out );
	free( cmd );
	return 0;
}

/**
  * @brief  save-buffer: write a paste buffer to a file.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_save_buffer( cmd_ctx *ctx, const cmd_parsed *a )
{
	wchar_t *wp;
	FILE *f;
	int idx;

	if ( cmds_buffer_index( ctx, CMDS_VALUE( a, 'b' ), &idx ) != 0 )
	{
		return -1;
	}
	wp = util_to_wide( a->argv[0] );
	f = _wfopen( wp, CMDS_FLAG( a, 'a' ) ? L"ab" : L"wb" );
	free( wp );
	if ( f == NULL )
	{
		return cmd_error( ctx, "%s: can't open file", a->argv[0] );
	}
	fwrite( srv_state.buffers[idx], 1, strlen( srv_state.buffers[idx] ), f );
	fclose( f );
	return 0;
}

/**
  * @brief  save-session: write all sessions to the save file now.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_save_session( cmd_ctx *ctx, const cmd_parsed *a )
{
	char path[WT_PATH_MAX], *err = NULL;

	if ( a->argc > 0 )
	{
		util_strlcpy( path, a->argv[0], sizeof path );
	}
	else
	{
		save_path( path, sizeof path );
	}
	if ( save_sessions( path, 1, &err ) != 0 )
	{
		cmd_error( ctx, "%s", err != NULL ? err : "save failed" );
		free( err );
		return -1;
	}
	if ( CMDS_FLAG( a, 'q' ) )
	{
		return 0;
	}
	if ( ctx->c != NULL && ( ctx->c->flags & WT_CF_ATTACHED ) )
	{
		srv_client_message( ctx->c, "Saved %d session%s to %s", srv_state.nsessions,
		                    srv_state.nsessions == 1 ? "" : "s", path );
	}
	else
	{
		cmd_print( ctx, "saved %d session%s to %s", srv_state.nsessions, srv_state.nsessions == 1 ? "" : "s", path );
	}
	return 0;
}

/**
  * @brief  select-layout: apply a preset or a layout string (-E spreads evenly).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_select_layout( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	lay_cell *root, *leaf;
	int preset, rc;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'n' ) )
	{
		return cmds_next_layout( ctx, a );
	}
	if ( CMDS_FLAG( a, 'p' ) )
	{
		return cmds_previous_layout( ctx, a );
	}
	if ( CMDS_FLAG( a, 'E' ) )
	{
		cmds_unzoom( w );
		leaf = lay_find_pane( w->root, p );
		if ( leaf != NULL )
		{
			lay_spread( leaf );
			srv_window_layout_changed( w );
			srv_changed();
		}
		return 0;
	}
	if ( CMDS_FLAG( a, 'o' ) )
	{
		return 0;
	}
	if ( a->argc == 0 )
	{
		cmds_apply_preset( w, w->layout_idx >= 0 ? w->layout_idx : LAY_EVEN_HORIZONTAL );
		return 0;
	}
	preset = cmds_preset_from_name( a->argv[0] );
	if ( preset >= 0 )
	{
		cmds_apply_preset( w, preset );
		return 0;
	}
	rc = lay_parse( a->argv[0], (void **)w->panes, w->npanes, &root );
	if ( rc != 0 )
	{
		return cmd_error( ctx, rc == -3 ? "layout does not match the number of panes: %s"
		                                : "invalid layout: %s", a->argv[0] );
	}
	cmds_unzoom( w );
	lay_free( w->root );
	w->root = root;
	lay_resize_root( w->root, w->sx, w->sy );
	srv_window_layout_changed( w );
	srv_changed();
	return 0;
}

/**
  * @brief  select-pane: make a pane active (by target, direction or -l).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_select_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p, *q = NULL;
	int dir = -1;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( CMDS_VALUE( a, 'T' ) != NULL )
	{
		util_strlcpy( p->term->title, CMDS_VALUE( a, 'T' ), sizeof p->term->title );
		srv_redraw_session( s );
		return 0;
	}
	if ( CMDS_FLAG( a, 'm' ) || CMDS_FLAG( a, 'M' ) || CMDS_FLAG( a, 'd' ) || CMDS_FLAG( a, 'e' ) )
	{
		return 0;
	}
	if ( CMDS_FLAG( a, 'l' ) )
	{
		if ( w->last == NULL )
		{
			return cmd_error( ctx, "no last pane" );
		}
		q = w->last;
	}
	else if ( CMDS_FLAG( a, 'L' ) )
	{
		dir = LAY_DIR_LEFT;
	}
	else if ( CMDS_FLAG( a, 'R' ) )
	{
		dir = LAY_DIR_RIGHT;
	}
	else if ( CMDS_FLAG( a, 'U' ) )
	{
		dir = LAY_DIR_UP;
	}
	else if ( CMDS_FLAG( a, 'D' ) )
	{
		dir = LAY_DIR_DOWN;
	}
	else
	{
		q = p;
	}
	if ( dir >= 0 )
	{
		if ( w->zoomed != NULL && !CMDS_FLAG( a, 'Z' ) )
		{
			cmds_unzoom( w );
		}
		q = cmds_neighbour( w, p, dir );
		if ( q == NULL )
		{
			return 0;
		}
	}
	srv_window_select( w, q );
	if ( s->cur != w )
	{
		srv_session_select( s, w );
	}
	ctx->p = q;
	return 0;
}

/**
  * @brief  select-window: make a window current (-l / -n / -p / -T).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_select_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;

	if ( CMDS_FLAG( a, 'l' ) )
	{
		return cmds_last_window( ctx, a );
	}
	if ( CMDS_FLAG( a, 'n' ) )
	{
		return cmds_next_window( ctx, a );
	}
	if ( CMDS_FLAG( a, 'p' ) )
	{
		return cmds_previous_window( ctx, a );
	}
	if ( cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s, &w ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'T' ) && s->cur == w && s->last != NULL )
	{
		w = s->last;
	}
	srv_session_select( s, w );
	if ( ctx->c != NULL && ( ctx->c->flags & WT_CF_ATTACHED ) && ctx->c->sess != s && ( ctx->flags & CMD_CTX_KEY ) )
	{
		srv_client_attach( ctx->c, s );
	}
	ctx->w = w;
	ctx->p = w->active;
	return 0;
}

/**
  * @brief  send-keys: send keys or text to a pane; -X runs a copy-mode command.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_send_keys( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	char *err = NULL;
	key_code key;
	int i, r, repeat = CMDS_VALUE( a, 'N' ) != NULL ? atoi( CMDS_VALUE( a, 'N' ) ) : 1;
	unsigned int byte;

	if ( CMDS_FLAG( a, 'K' ) )
	{
		return cmds_send_client_keys( ctx, a, repeat );
	}
	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	if ( repeat < 1 )
	{
		repeat = 1;
	}
	if ( CMDS_FLAG( a, 'X' ) )
	{
		if ( p->copy == NULL )
		{
			return cmd_error( ctx, "not in a mode" );
		}
		if ( a->argc == 0 )
		{
			return cmd_error( ctx, "no command" );
		}
		for ( r = 0; r < repeat && p->copy != NULL; r++ )
		{
			if ( copy_command( p, ctx->c, a->argv[0], a->argc > 1 ? a->argv[1] : NULL, &err ) != 0 )
			{
				cmd_error( ctx, "%s", err );
				free( err );
				return -1;
			}
		}
		srv_redraw_window( w );
		return 0;
	}
	if ( CMDS_FLAG( a, 'R' ) )
	{
		vt_reset( p->term );
		srv_redraw_window( w );
	}
	if ( CMDS_FLAG( a, 'M' ) )
	{
		return 0;
	}
	for ( r = 0; r < repeat; r++ )
	{
		for ( i = 0; i < a->argc; i++ )
		{
			if ( CMDS_FLAG( a, 'H' ) )
			{
				if ( sscanf( a->argv[i], "%x", &byte ) == 1 )
				{
					char c = (char)byte;

					srv_pane_write( p, &c, 1 );
				}
				continue;
			}
			key = CMDS_FLAG( a, 'l' ) ? KEY_NONE : key_parse( a->argv[i] );
			if ( key != KEY_NONE )
			{
				srv_pane_key( p, key );
			}
			else
			{
				srv_pane_write( p, a->argv[i], strlen( a->argv[i] ) );
			}
		}
	}
	return 0;
}

/**
  * @brief  send-keys -K: process keys as if typed into a client, so they go
  *         through the prefix and key tables (tmux 3.4).
  * @param  ctx Context.
  * @param  a Arguments (-c target client).
  * @param  repeat Repeat count.
  * @retval 0 or -1.
  */
static int cmds_send_client_keys( cmd_ctx *ctx, const cmd_parsed *a, int repeat )
{
	wt_client *c = cmds_target_client( ctx, CMDS_VALUE( a, 'c' ) );
	const char *s;
	key_code key;
	uint32_t cp;
	int i, r, k;

	if ( c == NULL )
	{
		return -1;
	}
	for ( r = 0; r < ( repeat > 0 ? repeat : 1 ); r++ )
	{
		for ( i = 0; i < a->argc && !( c->flags & WT_CF_GONE ); i++ )
		{
			key = key_parse( a->argv[i] );
			if ( key != KEY_NONE )
			{
				inp_key( c, key );
				continue;
			}
			// Not a key name: type the text character by character.
			for ( s = a->argv[i]; *s != '\0'; s += k )
			{
				k = util_utf8_decode( s, strlen( s ), &cp );
				if ( k <= 0 )
				{
					break;
				}
				inp_key( c, cp );
			}
		}
	}
	inp_flush_keys();
	return 0;
}

/**
  * @brief  send-prefix: send the prefix key to the pane.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_send_prefix( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p;
	key_code key;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
	{
		return -1;
	}
	key = key_parse( opt_str( CMDS_FLAG( a, '2' ) ? "prefix2" : "prefix" ) );
	if ( key != KEY_NONE )
	{
		srv_pane_key( p, key );
	}
	return 0;
}

/**
  * @brief  set-buffer: add or change a paste buffer (-w also sets the clipboard).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_set_buffer( cmd_ctx *ctx, const cmd_parsed *a )
{
	char *nv;
	int idx;

	if ( a->argc == 0 )
	{
		return 0;
	}
	if ( CMDS_FLAG( a, 'a' ) && srv_state.nbuffers > 0 )
	{
		if ( cmds_buffer_index( ctx, CMDS_VALUE( a, 'b' ), &idx ) != 0 )
		{
			return -1;
		}
		nv = util_printf( "%s%s", srv_state.buffers[idx], a->argv[0] );
		free( srv_state.buffers[idx] );
		srv_state.buffers[idx] = nv;
		if ( CMDS_FLAG( a, 'w' ) )
		{
			clip_set( nv );
		}
		return 0;
	}
	srv_buffer_push( a->argv[0], CMDS_FLAG( a, 'w' ) );
	return 0;
}

/**
  * @brief  set-environment: change the environment new panes start with.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_set_environment( cmd_ctx *ctx, const cmd_parsed *a )
{
	wchar_t *n = util_to_wide( a->argv[0] ), *v;
	char *val;

	if ( CMDS_FLAG( a, 'u' ) || CMDS_FLAG( a, 'r' ) )
	{
		SetEnvironmentVariableW( n, NULL );
		free( n );
		return 0;
	}
	val = a->argc > 1 ? ( CMDS_FLAG( a, 'F' ) ? cmds_expand( ctx, a->argv[1], NULL, NULL, NULL )
	                                          : util_strdup( a->argv[1] ) )
	                  : util_strdup( "" );
	v = util_to_wide( val );
	SetEnvironmentVariableW( n, v );
	// getenv() keeps its own copy of the environment.
	{
		char *both = util_printf( "%s=%s", a->argv[0], val );

		_putenv( both );
		free( both );
	}
	free( v );
	free( val );
	free( n );
	return 0;
}

/**
  * @brief  set-option / set-window-option.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_set_option( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *name = a->argv[0];
	char *value = NULL, *err = NULL;
	int flags = 0, rc, i;

	if ( CMDS_FLAG( a, 'u' ) || CMDS_FLAG( a, 'U' ) )
	{
		flags |= OPT_SET_UNSET;
	}
	if ( CMDS_FLAG( a, 'a' ) )
	{
		flags |= OPT_SET_APPEND;
	}
	if ( CMDS_FLAG( a, 'o' ) && opt_exists( name ) && name[0] == '@' && opt_str( name )[0] != '\0' )
	{
		return 0;
	}
	if ( a->argc > 1 )
	{
		value = CMDS_FLAG( a, 'F' ) ? cmds_expand( ctx, a->argv[1], NULL, NULL, NULL ) : util_strdup( a->argv[1] );
	}
	rc = opt_set( name, value, flags, &err );
	free( value );
	if ( rc != 0 )
	{
		if ( CMDS_FLAG( a, 'q' ) && rc == -1 )
		{
			free( err );
			return 0;
		}
		cmd_error( ctx, "%s", err != NULL ? err : "invalid option" );
		free( err );
		return -1;
	}
	if ( opt_affects_layout( name ) )
	{
		for ( i = 0; i < srv_state.nsessions; i++ )
		{
			wt_session *s = srv_state.sessions[i];
			int old = s->sx;

			// Force a recomputation even if the client sizes did not change.
			// With nobody attached the resize keeps the size it finds, so
			// put the real one back rather than leave a zero-width session.
			s->sx = 0;
			srv_session_resize( s );
			if ( s->sx == 0 )
			{
				s->sx = old;
			}
		}
	}
	for ( i = 0; i < srv_state.nclients; i++ )
	{
		srv_redraw_client( srv_state.clients[i] );
	}
	return 0;
}

/**
  * @brief  shell-profile: define, redefine, remove or make default a shell
  *         profile, or set the colours of its panes (-s).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_shell_profile( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *key = CMDS_VALUE( a, 'k' ), *style = CMDS_VALUE( a, 's' );
	fmt_style st;
	int i;

	if ( CMDS_FLAG( a, 'd' ) )
	{
		if ( sh_remove( a->argv[0] ) != 0 )
		{
			return cmd_error( ctx, "unknown shell profile: %s", a->argv[0] );
		}
		return 0;
	}
	if ( a->argc >= 2 )
	{
		sh_define( a->argv[0], CMDS_VALUE( a, 't' ), key != NULL ? key[0] : 0, a->argv[1],
		           CMDS_VALUE( a, 'r' ), a->argv + 2, a->argc - 2 );
	}
	else if ( sh_find( a->argv[0] ) == NULL )
	{
		return cmd_error( ctx, "unknown shell profile: %s", a->argv[0] );
	}
	if ( style != NULL )
	{
		fmt_style_default( &st );
		if ( strlen( style ) >= sizeof sh_find( a->argv[0] )->style || fmt_style_parse( style, &st ) != 0 )
		{
			return cmd_error( ctx, "bad style: %s", style );
		}
		sh_set_style( a->argv[0], strcmp( style, "default" ) == 0 ? "" : style );
		for ( i = 0; i < srv_state.nclients; i++ )
		{
			srv_redraw_client( srv_state.clients[i] );
		}
	}
	if ( CMDS_FLAG( a, 'D' ) )
	{
		opt_set( "default-profile", a->argv[0], 0, NULL );
	}
	return 0;
}

/**
  * @brief  show-buffer: print a paste buffer.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_show_buffer( cmd_ctx *ctx, const cmd_parsed *a )
{
	int idx;

	if ( cmds_buffer_index( ctx, CMDS_VALUE( a, 'b' ), &idx ) != 0 )
	{
		return -1;
	}
	cmd_print( ctx, "%s", srv_state.buffers[idx] );
	return 0;
}

/**
  * @brief  show-environment: print the server environment.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_show_environment( cmd_ctx *ctx, const cmd_parsed *a )
{
	wchar_t *env, *e;
	char *s;
	size_t n;

	env = GetEnvironmentStringsW();
	for ( e = env; e != NULL && *e != 0; e += wcslen( e ) + 1 )
	{
		if ( *e == '=' )
		{
			continue;
		}
		s = util_from_wide( e );
		n = a->argc > 0 ? strlen( a->argv[0] ) : 0;
		if ( a->argc == 0 || ( _strnicmp( s, a->argv[0], n ) == 0 && s[n] == '=' ) )
		{
			cmd_print( ctx, "%s", s );
		}
		free( s );
	}
	if ( env != NULL )
	{
		FreeEnvironmentStringsW( env );
	}
	if ( a->argc > 0 && ctx->out.len == 0 )
	{
		return cmd_error( ctx, "unknown variable: %s", a->argv[0] );
	}
	return 0;
}

/**
  * @brief  show-messages: print the message log.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_show_messages( cmd_ctx *ctx, const cmd_parsed *a )
{
	int i;

	(void)a;
	for ( i = 0; i < srv_state.nmessages; i++ )
	{
		cmd_print( ctx, "%s", srv_state.messages[i] );
	}
	return 0;
}

/**
  * @brief  show-options / show-window-options.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_show_options( cmd_ctx *ctx, const cmd_parsed *a )
{
	if ( opt_show( &ctx->out, a->argc > 0 ? a->argv[0] : NULL, CMDS_FLAG( a, 'v' ) ) != 0 )
	{
		if ( CMDS_FLAG( a, 'q' ) )
		{
			return 0;
		}
		return cmd_error( ctx, "invalid option: %s", a->argv[0] );
	}
	return 0;
}

/**
  * @brief  source-file: run commands from files.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_source_file( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *file = ctx->file;
	int line = ctx->line, i, rc = 0;
	char *path;

	if ( ctx->depth > 10 )
	{
		return cmd_error( ctx, "too many nested files" );
	}
	for ( i = 0; i < a->argc; i++ )
	{
		path = CMDS_FLAG( a, 'F' ) ? cmds_expand( ctx, a->argv[i], NULL, NULL, NULL ) : util_strdup( a->argv[i] );
		ctx->depth++;
		if ( cmd_source( ctx, path, CMDS_FLAG( a, 'q' ) ) != 0 && !CMDS_FLAG( a, 'q' ) )
		{
			ctx->file = file;
			ctx->line = line;
			cmd_error( ctx, "%s: No such file or directory", path );
			rc = -1;
		}
		ctx->depth--;
		ctx->file = file;
		ctx->line = line;
		free( path );
	}
	return rc;
}

/**
  * @brief  split-window: split a pane (shell chooser from key bindings).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_split_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s;
	wt_window *w;
	wt_pane *p, *np;
	lay_type type = CMDS_FLAG( a, 'h' ) ? LAY_LEFTRIGHT : LAY_TOPBOTTOM;
	char *err = NULL, *command, cwd[WT_PATH_MAX];
	int total, size = -1;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 || cmds_check_profile( ctx, a ) != 0 )
	{
		return -1;
	}
	if ( cmds_chooser( ctx, "split-window", a, "#[align=centre]New pane" ) )
	{
		return 0;
	}
	total = CMDS_FLAG( a, 'f' ) ? ( type == LAY_LEFTRIGHT ? w->sx : w->sy ) : ( type == LAY_LEFTRIGHT ? p->sx : p->sy );
	if ( CMDS_VALUE( a, 'l' ) != NULL )
	{
		size = cmds_size_arg( CMDS_VALUE( a, 'l' ), total );
	}
	else if ( CMDS_VALUE( a, 'p' ) != NULL )
	{
		size = total * atoi( CMDS_VALUE( a, 'p' ) ) / 100;
	}
	cmds_new_path( ctx, a, cwd, sizeof cwd );
	command = cmds_join_args( a, 0 );
	np = srv_pane_split( p, type, size, CMDS_FLAG( a, 'b' ), CMDS_FLAG( a, 'f' ), CMDS_VALUE( a, 'S' ),
	                     command, cwd, &err );
	free( command );
	if ( np == NULL )
	{
		cmd_error( ctx, "%s", err != NULL ? err : "split failed" );
		free( err );
		return -1;
	}
	if ( !CMDS_FLAG( a, 'd' ) )
	{
		srv_window_select( w, np );
		ctx->p = np;
	}
	if ( CMDS_FLAG( a, 'P' ) )
	{
		cmd_print( ctx, "%s:%d.%d", s->name, w->idx, srv_pane_index( np ) );
	}
	return 0;
}

/**
  * @brief  start-server: nothing to do (the server is running).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0.
  */
static int cmds_start_server( cmd_ctx *ctx, const cmd_parsed *a )
{
	(void)ctx;
	(void)a;
	return 0;
}

/**
  * @brief  swap-pane: exchange two panes (-U / -D with the previous / next).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_swap_pane( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s1, *s2;
	wt_window *w1, *w2;
	wt_pane *p1, *p2;
	lay_cell *l1, *l2;
	int i, i1 = -1, i2 = -1;

	if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s1, &w1, &p1 ) != 0 )
	{
		return -1;
	}
	if ( CMDS_FLAG( a, 'U' ) || CMDS_FLAG( a, 'D' ) )
	{
		if ( CMDS_VALUE( a, 's' ) != NULL && cmd_find_pane( ctx, CMDS_VALUE( a, 's' ), &s1, &w1, &p1 ) != 0 )
		{
			return -1;
		}
		for ( i = 0; i < w1->npanes && w1->panes[i] != p1; i++ )
		{
		}
		i = CMDS_FLAG( a, 'U' ) ? i - 1 : i + 1;
		i = ( i % w1->npanes + w1->npanes ) % w1->npanes;
		p2 = w1->panes[i];
		s2 = s1;
		w2 = w1;
	}
	else
	{
		if ( cmd_find_pane( ctx, CMDS_VALUE( a, 's' ), &s2, &w2, &p2 ) != 0 )
		{
			return -1;
		}
		if ( CMDS_VALUE( a, 's' ) == NULL )
		{
			return cmd_error( ctx, "no source pane" );
		}
	}
	if ( p1 == p2 )
	{
		return 0;
	}
	cmds_unzoom( w1 );
	cmds_unzoom( w2 );
	l1 = lay_find_pane( w1->root, p1 );
	l2 = lay_find_pane( w2->root, p2 );
	l1->pane = p2;
	l2->pane = p1;
	for ( i = 0; i < w1->npanes; i++ )
	{
		if ( w1->panes[i] == p1 )
		{
			i1 = i;
		}
	}
	for ( i = 0; i < w2->npanes; i++ )
	{
		if ( w2->panes[i] == p2 )
		{
			i2 = i;
		}
	}
	w1->panes[i1] = p2;
	w2->panes[i2] = p1;
	p1->win = w2;
	p2->win = w1;
	if ( w1 != w2 )
	{
		if ( w1->active == p1 )
		{
			w1->active = p2;
		}
		if ( w2->active == p2 )
		{
			w2->active = p1;
		}
		if ( w1->last == p1 )
		{
			w1->last = NULL;
		}
		if ( w2->last == p2 )
		{
			w2->last = NULL;
		}
	}
	srv_window_layout_changed( w1 );
	if ( w2 != w1 )
	{
		srv_window_layout_changed( w2 );
	}
	if ( !CMDS_FLAG( a, 'd' ) && w1 == w2 && ( CMDS_FLAG( a, 'U' ) || CMDS_FLAG( a, 'D' ) ) )
	{
		srv_window_select( w1, p1 );
	}
	srv_changed();
	return 0;
}

/**
  * @brief  swap-window: exchange the indexes of two windows of a session.
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_swap_window( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_session *s1, *s2;
	wt_window *w1, *w2;
	int i, i1 = -1, i2 = -1, t;

	if ( cmd_find_window( ctx, CMDS_VALUE( a, 's' ), &s1, &w1 ) != 0
	  || cmd_find_window( ctx, CMDS_VALUE( a, 't' ), &s2, &w2 ) != 0 )
	{
		return -1;
	}
	if ( s1 != s2 )
	{
		return cmd_error( ctx, "windows must be in the same session" );
	}
	if ( w1 == w2 )
	{
		return 0;
	}
	for ( i = 0; i < s1->nwins; i++ )
	{
		if ( s1->wins[i] == w1 )
		{
			i1 = i;
		}
		if ( s1->wins[i] == w2 )
		{
			i2 = i;
		}
	}
	t = w1->idx;
	w1->idx = w2->idx;
	w2->idx = t;
	s1->wins[i1] = w2;
	s1->wins[i2] = w1;
	if ( !CMDS_FLAG( a, 'd' ) )
	{
		srv_session_select( s1, w1 );
	}
	srv_redraw_session( s1 );
	srv_changed();
	return 0;
}

/**
  * @brief  switch-client: show another session, or switch key table (-T).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_switch_client( cmd_ctx *ctx, const cmd_parsed *a )
{
	wt_client *c = cmds_target_client( ctx, CMDS_VALUE( a, 'c' ) );
	wt_session *s = NULL;
	wt_window *w = NULL;
	wt_pane *p = NULL;
	int i, n;

	if ( c == NULL )
	{
		return -1;
	}
	if ( CMDS_VALUE( a, 'T' ) != NULL )
	{
		util_strlcpy( c->key_table, CMDS_VALUE( a, 'T' ), sizeof c->key_table );
		if ( strcmp( c->key_table, "root" ) == 0 )
		{
			c->key_table[0] = '\0';
		}
		c->dirty = 1;
		return 0;
	}
	n = srv_state.nsessions;
	if ( CMDS_FLAG( a, 'l' ) )
	{
		s = c->last_sess;
		if ( s == NULL )
		{
			return cmd_error( ctx, "can't find last session" );
		}
	}
	else if ( CMDS_FLAG( a, 'n' ) || CMDS_FLAG( a, 'p' ) )
	{
		for ( i = 0; i < n && srv_state.sessions[i] != c->sess; i++ )
		{
		}
		if ( n < 2 )
		{
			return cmd_error( ctx, "no other session" );
		}
		i = CMDS_FLAG( a, 'n' ) ? i + 1 : i - 1;
		s = srv_state.sessions[( i % n + n ) % n];
	}
	else
	{
		if ( CMDS_VALUE( a, 't' ) == NULL )
		{
			return cmd_error( ctx, "no target session" );
		}
		if ( cmd_find_pane( ctx, CMDS_VALUE( a, 't' ), &s, &w, &p ) != 0 )
		{
			return -1;
		}
		if ( w != NULL )
		{
			srv_session_select( s, w );
			srv_window_select( w, p );
		}
	}
	srv_client_attach( c, s );
	return 0;
}

/**
  * @brief  unbind-key: remove a binding (-a: all in the table).
  * @param  ctx Context.
  * @param  a Arguments.
  * @retval 0 or -1.
  */
static int cmds_unbind( cmd_ctx *ctx, const cmd_parsed *a )
{
	const char *table = CMDS_FLAG( a, 'n' ) ? "root" : ( CMDS_VALUE( a, 'T' ) != NULL ? CMDS_VALUE( a, 'T' ) : "prefix" );
	key_code key;

	if ( CMDS_FLAG( a, 'a' ) )
	{
		key_unbind_all( table );
		return 0;
	}
	if ( a->argc == 0 )
	{
		return cmd_error( ctx, "missing key" );
	}
	key = key_parse( a->argv[0] );
	if ( key == KEY_NONE )
	{
		if ( CMDS_FLAG( a, 'q' ) || util_has_prefix( a->argv[0], "Mouse" ) || util_has_prefix( a->argv[0], "Wheel" ) )
		{
			return 0;
		}
		return cmd_error( ctx, "unknown key: %s", a->argv[0] );
	}
	key_unbind( table, key );
	return 0;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

const cmd_entry *cmd_lookup( const char *name, int *ambiguous )
{
	const cmd_entry *found = NULL;
	size_t i, n = strlen( name );
	int count = 0;

	*ambiguous = 0;
	for ( i = 0; i < UTIL_ARRAY_LEN( cmds_table ); i++ )
	{
		if ( strcmp( cmds_table[i].name, name ) == 0
		  || ( cmds_table[i].alias != NULL && strcmp( cmds_table[i].alias, name ) == 0 ) )
		{
			return &cmds_table[i];
		}
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( cmds_table ); i++ )
	{
		if ( strncmp( cmds_table[i].name, name, n ) == 0 )
		{
			found = &cmds_table[i];
			count++;
		}
	}
	if ( count > 1 )
	{
		*ambiguous = 1;
		return NULL;
	}
	return found;
}

const cmd_entry *cmd_table( int *n )
{
	*n = (int)UTIL_ARRAY_LEN( cmds_table );
	return cmds_table;
}

int cmd_source( cmd_ctx *ctx, const char *path, int quiet )
{
	wchar_t *wp = util_to_wide( path );
	FILE *f = _wfopen( wp, L"rb" );
	util_buf chunk, lb;
	char *line;
	int lineno = 0, start = 0, depth = 0, i;
	size_t n;

	free( wp );
	if ( f == NULL )
	{
		if ( !quiet && ( ctx->flags & CMD_CTX_CONFIG ) && ctx->depth == 0 )
		{
			cmd_error( ctx, "%s: No such file or directory", path );
		}
		return -1;
	}
	util_buf_init( &chunk );
	util_buf_init( &lb );
	ctx->file = path;
	// Lines of any length: a fixed buffer would cut a long line in two and
	// run its tail as a command of its own.
	while ( cmds_read_line( f, &lb ) )
	{
		lineno++;
		line = lb.data;
		n = strlen( line );
		while ( n > 0 && ( line[n - 1] == '\n' || line[n - 1] == '\r' ) )
		{
			line[--n] = '\0';
		}
		if ( lineno == 1 && util_has_prefix( line, "\xEF\xBB\xBF" ) )
		{
			memmove( line, line + 3, n - 2 );
			n -= 3;
		}
		if ( chunk.len == 0 )
		{
			start = lineno;
		}
		// Keep reading while a { block is open or the line ends in a backslash.
		for ( i = 0; line[i] != '\0'; i++ )
		{
			if ( line[i] == '#' && ( i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t' ) && depth == 0 )
			{
				break;
			}
			if ( line[i] == '{' )
			{
				depth++;
			}
			else if ( line[i] == '}' && depth > 0 )
			{
				depth--;
			}
		}
		if ( n > 0 && line[n - 1] == '\\' )
		{
			line[n - 1] = '\0';
			util_buf_adds( &chunk, line );
			continue;
		}
		util_buf_adds( &chunk, line );
		util_buf_addc( &chunk, '\n' );
		if ( depth > 0 )
		{
			continue;
		}
		ctx->line = start;
		// %if / %endif directives are not supported; skip them.
		if ( chunk.data[strspn( chunk.data, " \t\n" )] != '\0' && chunk.data[strspn( chunk.data, " \t" )] != '%' )
		{
			cmd_run_string( ctx, chunk.data );
		}
		util_buf_reset( &chunk );
	}
	fclose( f );
	if ( chunk.len > 0 )
	{
		ctx->line = start;
		cmd_run_string( ctx, chunk.data );
	}
	util_buf_free( &chunk );
	util_buf_free( &lb );
	ctx->file = NULL;
	return 0;
}
