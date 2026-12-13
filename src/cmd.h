//  Description:
//
//		cmd.h -- tmux command language: parsing, targets and execution.
//
//		Syntax (the subset of tmux 3 used in practice):
//
//		  - words are separated by spaces or tabs;
//		  - 'single quotes' are literal, "double quotes" allow \" \\ \n \t
//		    and $VAR expansion, a backslash outside quotes escapes the next
//		    character, and ~ at the start of a word is the home directory;
//		  - an unquoted ';' or a newline ends a command, while "\;" is a
//		    literal ';' word, which is how bind-key receives several commands;
//		  - { ... } is one word holding the text between the braces;
//		  - '#' at the start of a word starts a comment; a backslash at the
//		    end of a line continues it.
//
//		Targets follow tmux: "session:window.pane", "%pane", "@window",
//		"$session", ":=index", "+" / "-" / "!" relative choices and so on.
//

#ifndef CMD_H
#define CMD_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define CMD_CTX_CONFIG  0x01  // from a config file
#define CMD_CTX_KEY     0x02  // from a key binding or an overlay of an attached client
#define CMD_CTX_CLI     0x04  // from a command-line client

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** One parsed command: its words. */
typedef struct
{
	int    argc;
	char **argv;
} cmd_args;

/** A sequence of commands. */
typedef struct
{
	cmd_args *cmds;
	int       n;
} cmd_list;

/** Where a command runs and where its output goes. */
typedef struct
{
	wt_client  *c;       // issuing client, may be NULL
	wt_session *s;       // current session / window / pane for default targets
	wt_window  *w;
	wt_pane    *p;
	int         flags;   // CMD_CTX_*
	int         errors;
	util_buf    out;     // printed output
	util_buf    err;     // error messages
	const char *file;    // config file being read, for error locations
	int         line;
	int         depth;   // source-file nesting
} cmd_ctx;

/** Options and arguments of one command after getopt-style parsing. */
typedef struct
{
	int          count[128];   // how often each flag letter was given
	const char  *value[128];   // value of flags that take one (last given)
	int          argc;         // positional arguments
	char       **argv;
} cmd_parsed;

/** A command definition. */
typedef struct
{
	const char *name;
	const char *alias;
	const char *getopt;  // flag letters; a letter followed by ':' takes a value
	int         min, max;  // positional argument count, max -1 = unlimited
	const char *usage;
	int ( *exec )( cmd_ctx *ctx, const cmd_parsed *a );
} cmd_entry;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Set up a context for a client's commands.
  *
  * The default targets are the client's session (attached clients), the
  * pane named by WTMUX_PANE (commands typed inside a pane) or the most
  * recently used session.
  *
  * @param  ctx Context to initialise.
  * @param  c Client, may be NULL.
  * @param  flags CMD_CTX_*.
  * @retval None.
  */
void cmd_ctx_init( cmd_ctx *ctx, wt_client *c, int flags );

/**
  * @brief  Free a context's buffers.
  * @param  ctx Context.
  * @retval None.
  */
void cmd_ctx_free( cmd_ctx *ctx );

/**
  * @brief  Deliver output and errors: printed for command clients, a view
  *         or a status message for attached clients, logged for config.
  * @param  ctx Context.
  * @retval None.
  */
void cmd_ctx_finish( cmd_ctx *ctx );

/**
  * @brief  Parse command text.
  * @param  text Text, possibly several lines.
  * @param  out Receives the commands.
  * @param  err Receives a newly allocated message on a syntax error.
  * @retval 0 on success, -1 on a syntax error.
  */
int cmd_parse( const char *text, cmd_list *out, char **err );

/**
  * @brief  Split argv words at ";" words into a command list (command line).
  * @param  argc Word count.
  * @param  argv Words.
  * @param  out Receives the commands (words are copied).
  * @retval None.
  */
void cmd_from_argv( int argc, char **argv, cmd_list *out );

/**
  * @brief  Free a command list.
  * @param  l List.
  * @retval None.
  */
void cmd_list_free( cmd_list *l );

/**
  * @brief  Run commands in order, stopping at the first error.
  * @param  ctx Context.
  * @param  l Commands.
  * @retval 0 on success, -1 if a command failed.
  */
int cmd_run_list( cmd_ctx *ctx, const cmd_list *l );

/**
  * @brief  Parse and run command text.
  * @param  ctx Context.
  * @param  text Command text.
  * @retval 0 on success, -1 on a syntax error or a failed command.
  */
int cmd_run_string( cmd_ctx *ctx, const char *text );

/**
  * @brief  Run one command given as words.
  * @param  ctx Context.
  * @param  argc Word count.
  * @param  argv Words; argv[0] is the command name.
  * @retval 0 on success, -1 on failure.
  */
int cmd_run_argv( cmd_ctx *ctx, int argc, char **argv );

/**
  * @brief  Report an error from a command.
  * @param  ctx Context.
  * @param  fmt printf format.
  * @retval -1, so commands can "return cmd_error( ... );".
  */
int cmd_error( cmd_ctx *ctx, const char *fmt, ... );

/**
  * @brief  Print command output.
  * @param  ctx Context.
  * @param  fmt printf format.
  * @retval None.
  */
void cmd_print( cmd_ctx *ctx, const char *fmt, ... );

/**
  * @brief  Quote a word so cmd_parse() reads it back unchanged.
  * @param  s Word.
  * @retval Newly allocated quoted word.
  */
char *cmd_quote( const char *s );

/**
  * @brief  Join words into command text; ";" words are kept as separators.
  * @param  argc Word count.
  * @param  argv Words.
  * @retval Newly allocated text.
  */
char *cmd_join( int argc, char *const *argv );

/**
  * @brief  Replace %% / %1 in a template with input (command-prompt,
  *         choose-tree).  Without a placeholder the input is appended.
  * @param  tmpl Template.
  * @param  input Text to insert (quoted characters are escaped).
  * @retval Newly allocated command text.
  */
char *cmd_template( const char *tmpl, const char *input );

/**
  * @brief  Resolve a session target.
  * @param  ctx Context (defaults).
  * @param  t Target, or NULL for the current session.
  * @param  s Receives the session.
  * @retval 0 on success, -1 (error already reported).
  */
int cmd_find_session( cmd_ctx *ctx, const char *t, wt_session **s );

/**
  * @brief  Resolve a window target.
  * @param  ctx Context.
  * @param  t Target, or NULL for the current window.
  * @param  s Receives the session.
  * @param  w Receives the window.
  * @retval 0 on success, -1 (error already reported).
  */
int cmd_find_window( cmd_ctx *ctx, const char *t, wt_session **s, wt_window **w );

/**
  * @brief  Resolve a pane target.
  * @param  ctx Context.
  * @param  t Target, or NULL for the current pane.
  * @param  s Receives the session.
  * @param  w Receives the window.
  * @param  p Receives the pane.
  * @retval 0 on success, -1 (error already reported).
  */
int cmd_find_pane( cmd_ctx *ctx, const char *t, wt_session **s, wt_window **w, wt_pane **p );

/**
  * @brief  Resolve a window index target such as ":3" or "main:3" that may
  *         name a free index (new-window -t, move-window -t).
  * @param  ctx Context.
  * @param  t Target.
  * @param  s Receives the session.
  * @param  idx Receives the index, or -1 if t names no index.
  * @retval 0 on success, -1 (error already reported).
  */
int cmd_find_index( cmd_ctx *ctx, const char *t, wt_session **s, int *idx );

/**
  * @brief  Run a file of commands (source-file and the config file).
  *
  * Lines are joined while a { block is open or a line ends in a
  * backslash, so errors can name the line a command started on.
  *
  * @param  ctx Context; its file / line are set while the file runs.
  * @param  path File to read (UTF-8 path).
  * @param  quiet Do not report a missing file.
  * @retval 0 on success, -1 if the file could not be read.
  */
int cmd_source( cmd_ctx *ctx, const char *path, int quiet );

/**
  * @brief  Look a command up by name, alias or unique prefix (cmds.c).
  * @param  name Name.
  * @param  ambiguous Set to 1 if the prefix matched several commands.
  * @retval Entry, or NULL.
  */
const cmd_entry *cmd_lookup( const char *name, int *ambiguous );

/**
  * @brief  The command table (cmds.c).
  * @param  n Receives the number of entries.
  * @retval Entries.
  */
const cmd_entry *cmd_table( int *n );

#endif  // CMD_H
