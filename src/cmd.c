//  Description:
//
//		cmd.c -- tmux command language: parsing, targets and execution.
//
//		The parser produces words exactly as tmux would for the forms that
//		appear in real configurations, so a tmux.conf can be reused.  The
//		command implementations themselves are in cmds.c; this file only
//		splits text into commands, parses flags getopt-style against each
//		command's flag string and resolves -t / -s targets.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "cmd.h"
#include "menu.h"
#include "options.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define CMD_NEST_MAX  64          // command lists running inside other commands
#define CMD_CHUNK     ( 1 << 20 ) // command output per message (well below PROTO_MAX_PAYLOAD)
#define CMD_INDEX_MAX 100000      // largest window index a target may name

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

/** Parser state while splitting text into commands. */
typedef struct
{
	cmd_list  *list;
	char     **words;
	int        nwords;
	util_buf   word;
	int        in_word;
} cmd_parser;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static int cmd_nesting;  // cmd_run_list calls in progress

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void cmd_end_word( cmd_parser *ps );
static void cmd_end_command( cmd_parser *ps );
static const char *cmd_expand_var( const char *p, util_buf *out );
static int cmd_is_number( const char *s );
static int cmd_pane_suffix( const char *s );
static wt_session *cmd_lookup_session( const char *name );
static wt_window *cmd_lookup_window( wt_session *s, const char *name, int *ambiguous );
static wt_pane *cmd_lookup_pane( wt_window *w, const char *name );
static void cmd_ctx_validate( cmd_ctx *ctx );
static void cmd_send_chunked( wt_client *c, uint32_t type, const char *data, size_t len );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Send command output in messages the client accepts.
  *
  * One message may carry at most PROTO_MAX_PAYLOAD bytes; a bigger one
  * (capture-pane -S - of a long history, show-buffer of a large paste)
  * makes the client drop the connection.  Pieces end on a UTF-8 character
  * boundary so each converts cleanly on its own.
  *
  * @param  c Client.
  * @param  type PROTO_PRINT or PROTO_ERROR.
  * @param  data Text, may be NULL when len is 0.
  * @param  len Byte count.
  * @retval None.
  */
static void cmd_send_chunked( wt_client *c, uint32_t type, const char *data, size_t len )
{
	size_t n;

	while ( len > 0 )
	{
		n = UTIL_MIN( len, (size_t)CMD_CHUNK );
		while ( n < len && n > 1 && ( (unsigned char)data[n] & 0xC0 ) == 0x80 )
		{
			n--;  // do not split a character
		}
		srv_client_send( c, type, data, n );
		data += n;
		len -= n;
	}
}

/**
  * @brief  Drop default targets that an earlier command destroyed.
  *
  * "kill-pane ; split-window" and the like must not use a freed window, so
  * before each command the context's session / window / pane are checked
  * against what still exists and replaced by the nearest survivor.
  *
  * @param  ctx Context.
  * @retval None.
  */
static void cmd_ctx_validate( cmd_ctx *ctx )
{
	int i, found = 0;

	for ( i = 0; i < srv_state.nsessions && ctx->s != NULL; i++ )
	{
		if ( srv_state.sessions[i] == ctx->s )
		{
			found = 1;
		}
	}
	if ( !found )
	{
		ctx->s = ( ctx->c != NULL && ( ctx->c->flags & WT_CF_ATTACHED ) && ctx->c->sess != NULL )
		         ? ctx->c->sess : srv_session_best();
		ctx->w = NULL;
		ctx->p = NULL;
	}
	found = 0;
	for ( i = 0; ctx->s != NULL && ctx->w != NULL && i < ctx->s->nwins; i++ )
	{
		if ( ctx->s->wins[i] == ctx->w )
		{
			found = 1;
		}
	}
	if ( !found )
	{
		ctx->w = ctx->s != NULL ? ctx->s->cur : NULL;
		ctx->p = NULL;
	}
	found = 0;
	for ( i = 0; ctx->w != NULL && ctx->p != NULL && i < ctx->w->npanes; i++ )
	{
		if ( ctx->w->panes[i] == ctx->p )
		{
			found = 1;
		}
	}
	if ( !found )
	{
		ctx->p = ctx->w != NULL ? ctx->w->active : NULL;
	}
}

/**
  * @brief  Finish the current word, if any.
  * @param  ps Parser.
  * @retval None.
  */
static void cmd_end_word( cmd_parser *ps )
{
	if ( !ps->in_word )
	{
		return;
	}
	ps->words = util_realloc( ps->words, (size_t)( ps->nwords + 1 ) * sizeof *ps->words );
	ps->words[ps->nwords++] = util_strdup( ps->word.data != NULL ? ps->word.data : "" );
	util_buf_reset( &ps->word );
	ps->in_word = 0;
}

/**
  * @brief  Finish the current command, if it has any words.
  * @param  ps Parser.
  * @retval None.
  */
static void cmd_end_command( cmd_parser *ps )
{
	cmd_list *l = ps->list;

	cmd_end_word( ps );
	if ( ps->nwords == 0 )
	{
		return;
	}
	l->cmds = util_realloc( l->cmds, (size_t)( l->n + 1 ) * sizeof *l->cmds );
	l->cmds[l->n].argc = ps->nwords;
	l->cmds[l->n].argv = ps->words;
	l->n++;
	ps->words = NULL;
	ps->nwords = 0;
}

/**
  * @brief  Expand $NAME or ${NAME} from the environment.
  * @param  p Points at the '$'.
  * @param  out Buffer receiving the value (or the '$' if no name follows).
  * @retval Pointer to the first character after the reference.
  */
static const char *cmd_expand_var( const char *p, util_buf *out )
{
	const char *start, *v;
	char *name;
	size_t n;

	if ( p[1] == '{' )
	{
		start = p + 2;
		n = strcspn( start, "}" );
		if ( start[n] != '}' )
		{
			util_buf_addc( out, '$' );
			return p + 1;
		}
		name = util_strndup( start, n );
		v = getenv( name );
		util_buf_adds( out, v != NULL ? v : "" );
		free( name );
		return start + n + 1;
	}
	start = p + 1;
	for ( n = 0; isalnum( (unsigned char)start[n] ) || start[n] == '_'; n++ )
	{
	}
	if ( n == 0 )
	{
		util_buf_addc( out, '$' );
		return p + 1;
	}
	name = util_strndup( start, n );
	v = getenv( name );
	util_buf_adds( out, v != NULL ? v : "" );
	free( name );
	return start + n;
}

/**
  * @brief  Test for an optionally '='-prefixed decimal number.
  * @param  s Text.
  * @retval 1 if s is digits (after an optional '=').
  */
static int cmd_is_number( const char *s )
{
	if ( *s == '=' )
	{
		s++;
	}
	if ( *s == '\0' )
	{
		return 0;
	}
	for ( ; *s != '\0'; s++ )
	{
		if ( !isdigit( (unsigned char)*s ) )
		{
			return 0;
		}
	}
	return 1;
}

/**
  * @brief  Test whether text looks like the pane part of a target.
  * @param  s Text after the last '.'.
  * @retval 1 if it is a pane spec.
  */
static int cmd_pane_suffix( const char *s )
{
	return cmd_is_number( s ) || s[0] == '%' || s[0] == '{' || strcmp( s, "!" ) == 0
	    || ( ( s[0] == '+' || s[0] == '-' ) && ( s[1] == '\0' || cmd_is_number( s + 1 ) ) );
}

/**
  * @brief  Find a session by $id, exact name or unique prefix.
  * @param  name Name.
  * @retval Session, or NULL.
  */
static wt_session *cmd_lookup_session( const char *name )
{
	wt_session *found = NULL, *s;
	size_t n = strlen( name );
	int i, count = 0;

	if ( name[0] == '$' && cmd_is_number( name + 1 ) )
	{
		return srv_session_by_id( atoi( name + 1 ) );
	}
	if ( name[0] == '=' )
	{
		return srv_session_find( name + 1 );
	}
	s = srv_session_find( name );
	if ( s != NULL )
	{
		return s;
	}
	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		if ( strncmp( srv_state.sessions[i]->name, name, n ) == 0 )
		{
			found = srv_state.sessions[i];
			count++;
		}
	}
	return count == 1 ? found : NULL;
}

/**
  * @brief  Find a window of a session by index, special token, @id or name.
  * @param  s Session.
  * @param  name Window spec ("" for the current window).
  * @param  ambiguous Set when a name prefix matched several windows.
  * @retval Window, or NULL.
  */
static wt_window *cmd_lookup_window( wt_session *s, const char *name, int *ambiguous )
{
	wt_window *found = NULL, *w;
	size_t n = strlen( name );
	int i, count = 0, idx, off;

	*ambiguous = 0;
	if ( name[0] == '\0' )
	{
		return s->cur;
	}
	if ( strcmp( name, "!" ) == 0 || strcmp( name, "{last}" ) == 0 )
	{
		return s->last;
	}
	if ( strcmp( name, "^" ) == 0 || strcmp( name, "{start}" ) == 0 )
	{
		return s->nwins > 0 ? s->wins[0] : NULL;
	}
	if ( strcmp( name, "$" ) == 0 || strcmp( name, "{end}" ) == 0 )
	{
		return s->nwins > 0 ? s->wins[s->nwins - 1] : NULL;
	}
	if ( name[0] == '+' || name[0] == '-' || strcmp( name, "{next}" ) == 0 || strcmp( name, "{previous}" ) == 0 )
	{
		off = 1;
		if ( ( name[0] == '+' || name[0] == '-' ) && name[1] != '\0' )
		{
			if ( !cmd_is_number( name + 1 ) )
			{
				return NULL;
			}
			off = atoi( name + 1 );
		}
		if ( name[0] == '-' || strcmp( name, "{previous}" ) == 0 )
		{
			off = -off;
		}
		for ( i = 0; i < s->nwins && s->wins[i] != s->cur; i++ )
		{
		}
		if ( s->nwins == 0 )
		{
			return NULL;
		}
		i = ( ( i + off ) % s->nwins + s->nwins ) % s->nwins;
		return s->wins[i];
	}
	if ( name[0] == '@' && cmd_is_number( name + 1 ) )
	{
		w = srv_window_by_id( atoi( name + 1 ) );
		return w != NULL && w->sess == s ? w : NULL;
	}
	if ( cmd_is_number( name ) )
	{
		idx = atoi( name[0] == '=' ? name + 1 : name );
		for ( i = 0; i < s->nwins; i++ )
		{
			if ( s->wins[i]->idx == idx )
			{
				return s->wins[i];
			}
		}
		return NULL;
	}
	if ( name[0] == '=' )
	{
		name++;
		n--;
	}
	for ( i = 0; i < s->nwins; i++ )
	{
		if ( strcmp( s->wins[i]->name, name ) == 0 )
		{
			return s->wins[i];
		}
	}
	for ( i = 0; i < s->nwins; i++ )
	{
		if ( strncmp( s->wins[i]->name, name, n ) == 0 )
		{
			found = s->wins[i];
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

/**
  * @brief  Find a pane of a window by index, special token or %id.
  * @param  w Window.
  * @param  name Pane spec ("" for the active pane).
  * @retval Pane, or NULL.
  */
static wt_pane *cmd_lookup_pane( wt_window *w, const char *name )
{
	wt_pane *p;
	int i, off, idx;

	if ( name[0] == '\0' )
	{
		return w->active;
	}
	if ( strcmp( name, "!" ) == 0 || strcmp( name, "{last}" ) == 0 )
	{
		return w->last;
	}
	if ( name[0] == '%' && cmd_is_number( name + 1 ) )
	{
		p = srv_pane_by_id( atoi( name + 1 ) );
		return p != NULL && p->win == w ? p : NULL;
	}
	if ( name[0] == '+' || name[0] == '-' || strcmp( name, "{next}" ) == 0 || strcmp( name, "{previous}" ) == 0 )
	{
		off = 1;
		if ( ( name[0] == '+' || name[0] == '-' ) && name[1] != '\0' )
		{
			off = atoi( name + 1 );
		}
		if ( name[0] == '-' || strcmp( name, "{previous}" ) == 0 )
		{
			off = -off;
		}
		for ( i = 0; i < w->npanes && w->panes[i] != w->active; i++ )
		{
		}
		if ( w->npanes == 0 )
		{
			return NULL;
		}
		i = ( ( i + off ) % w->npanes + w->npanes ) % w->npanes;
		return w->panes[i];
	}
	if ( strcmp( name, "{top-left}" ) == 0 || strcmp( name, "{start}" ) == 0 )
	{
		return w->npanes > 0 ? w->panes[0] : NULL;
	}
	if ( strcmp( name, "{bottom-right}" ) == 0 || strcmp( name, "{end}" ) == 0 )
	{
		return w->npanes > 0 ? w->panes[w->npanes - 1] : NULL;
	}
	if ( cmd_is_number( name ) )
	{
		idx = atoi( name[0] == '=' ? name + 1 : name ) - opt_num( "pane-base-index" );
		return idx >= 0 && idx < w->npanes ? w->panes[idx] : NULL;
	}
	return NULL;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void cmd_ctx_init( cmd_ctx *ctx, wt_client *c, int flags )
{
	wt_pane *p;

	memset( ctx, 0, sizeof *ctx );
	ctx->c = c;
	ctx->flags = flags;
	util_buf_init( &ctx->out );
	util_buf_init( &ctx->err );
	if ( c != NULL && ( c->flags & WT_CF_ATTACHED ) && c->sess != NULL )
	{
		ctx->s = c->sess;
	}
	else if ( c != NULL && c->env_pane >= 0 && ( p = srv_pane_by_id( c->env_pane ) ) != NULL )
	{
		ctx->p = p;
		ctx->w = p->win;
		ctx->s = p->win->sess;
		return;
	}
	else
	{
		ctx->s = srv_session_best();
	}
	ctx->w = ctx->s != NULL ? ctx->s->cur : NULL;
	ctx->p = ctx->w != NULL ? ctx->w->active : NULL;
}

void cmd_ctx_free( cmd_ctx *ctx )
{
	util_buf_free( &ctx->out );
	util_buf_free( &ctx->err );
}

void cmd_ctx_finish( cmd_ctx *ctx )
{
	wt_client *c = ctx->c;
	char *line, *nl;
	char *text;

	if ( ctx->flags & CMD_CTX_CONFIG )
	{
		text = ctx->err.data;
		while ( text != NULL && *text != '\0' )
		{
			nl = strchr( text, '\n' );
			line = nl != NULL ? util_strndup( text, (size_t)( nl - text ) ) : util_strdup( text );
			srv_state.cfg_errors = util_realloc( srv_state.cfg_errors,
			                                     (size_t)( srv_state.ncfg_errors + 1 ) * sizeof( char * ) );
			srv_state.cfg_errors[srv_state.ncfg_errors++] = line;
			srv_log( "%s", line );
			text = nl != NULL ? nl + 1 : NULL;
		}
		util_buf_reset( &ctx->err );
		return;
	}
	if ( c == NULL || ( c->flags & WT_CF_GONE ) )
	{
		return;
	}
	if ( !( c->flags & WT_CF_ATTACHED ) || ( ctx->flags & CMD_CTX_CLI ) )
	{
		cmd_send_chunked( c, PROTO_PRINT, ctx->out.data, ctx->out.len );
		cmd_send_chunked( c, PROTO_ERROR, ctx->err.data, ctx->err.len );
		return;
	}
	if ( ctx->err.len > 0 )
	{
		text = util_strdup( ctx->err.data );
		text[strcspn( text, "\n" )] = '\0';
		srv_client_message( c, "%s", text );
		free( text );
	}
	else if ( ctx->out.len > 0 )
	{
		menu_open_view( c, ctx->out.data );
	}
}

int cmd_parse( const char *text, cmd_list *out, char **err )
{
	cmd_parser ps;
	const char *p = text, *home;
	int depth;
	char q;

	memset( &ps, 0, sizeof ps );
	out->cmds = NULL;
	out->n = 0;
	ps.list = out;
	util_buf_init( &ps.word );
	while ( *p != '\0' )
	{
		switch ( *p )
		{
			case ' ': case '\t': case '\r':
				cmd_end_word( &ps );
				p++;
				break;

			case '\n': case ';':
				cmd_end_command( &ps );
				p++;
				break;

			case '#':
				if ( ps.in_word )
				{
					util_buf_addc( &ps.word, *p++ );
					break;
				}
				while ( *p != '\0' && *p != '\n' )
				{
					p++;
				}
				break;

			case '\\':
				if ( p[1] == '\n' )
				{
					p += 2;
					break;
				}
				if ( p[1] == '\r' && p[2] == '\n' )
				{
					p += 3;
					break;
				}
				if ( p[1] != '\0' )
				{
					util_buf_addc( &ps.word, p[1] );
					p += 2;
				}
				else
				{
					p++;
				}
				ps.in_word = 1;
				break;

			case '\'':
				p++;
				ps.in_word = 1;
				while ( *p != '\0' && *p != '\'' )
				{
					util_buf_addc( &ps.word, *p++ );
				}
				if ( *p != '\'' )
				{
					*err = util_strdup( "unterminated quote" );
					goto fail;
				}
				p++;
				break;

			case '"':
				p++;
				ps.in_word = 1;
				while ( *p != '\0' && *p != '"' )
				{
					if ( *p == '\\' && p[1] != '\0' )
					{
						p++;
						switch ( *p )
						{
							case 'n': util_buf_addc( &ps.word, '\n' ); break;
							case 't': util_buf_addc( &ps.word, '\t' ); break;
							case 'r': util_buf_addc( &ps.word, '\r' ); break;
							case 'e': util_buf_addc( &ps.word, '\x1b' ); break;
							case '\n': break;
							default: util_buf_addc( &ps.word, *p ); break;
						}
						p++;
					}
					else if ( *p == '$' )
					{
						p = cmd_expand_var( p, &ps.word );
					}
					else
					{
						util_buf_addc( &ps.word, *p++ );
					}
				}
				if ( *p != '"' )
				{
					*err = util_strdup( "unterminated quote" );
					goto fail;
				}
				p++;
				break;

			case '{':
				if ( ps.in_word )
				{
					util_buf_addc( &ps.word, *p++ );
					break;
				}
				// A block is one word holding the text between the braces.
				p++;
				depth = 1;
				ps.in_word = 1;
				while ( *p != '\0' )
				{
					if ( *p == '\'' || *p == '"' )
					{
						q = *p;
						util_buf_addc( &ps.word, *p++ );
						while ( *p != '\0' && *p != q )
						{
							if ( q == '"' && *p == '\\' && p[1] != '\0' )
							{
								util_buf_addc( &ps.word, *p++ );
							}
							util_buf_addc( &ps.word, *p++ );
						}
						if ( *p != '\0' )
						{
							util_buf_addc( &ps.word, *p++ );
						}
						continue;
					}
					// A comment ends at its line.  Newlines in the block become
					// ';', so a comment kept in the text would swallow every
					// command after it when the block runs.
					if ( *p == '#' && strchr( " \t\r\n;{", p[-1] ) != NULL )
					{
						while ( *p != '\0' && *p != '\n' )
						{
							p++;
						}
						continue;
					}
					if ( *p == '{' )
					{
						depth++;
					}
					else if ( *p == '}' && --depth == 0 )
					{
						break;
					}
					util_buf_addc( &ps.word, *p == '\n' ? ';' : *p );
					p++;
				}
				if ( *p != '}' )
				{
					*err = util_strdup( "unterminated {" );
					goto fail;
				}
				p++;
				cmd_end_word( &ps );
				break;

			case '~':
				if ( !ps.in_word && ( p[1] == '\0' || p[1] == '/' || p[1] == '\\' || p[1] == ' ' ) )
				{
					home = getenv( "USERPROFILE" );
					util_buf_adds( &ps.word, home != NULL ? home : "" );
					ps.in_word = 1;
					p++;
					break;
				}
				util_buf_addc( &ps.word, *p++ );
				ps.in_word = 1;
				break;

			case '$':
				p = cmd_expand_var( p, &ps.word );
				ps.in_word = 1;
				break;

			default:
				util_buf_addc( &ps.word, *p++ );
				ps.in_word = 1;
				break;
		}
	}
	cmd_end_command( &ps );
	util_buf_free( &ps.word );
	return 0;

fail:
	ps.in_word = 0;
	while ( ps.nwords > 0 )
	{
		free( ps.words[--ps.nwords] );
	}
	free( ps.words );
	util_buf_free( &ps.word );
	cmd_list_free( out );
	return -1;
}

void cmd_from_argv( int argc, char **argv, cmd_list *out )
{
	int i, start = 0, j;

	out->cmds = NULL;
	out->n = 0;
	for ( i = 0; i <= argc; i++ )
	{
		if ( i < argc && strcmp( argv[i], ";" ) != 0 )
		{
			continue;
		}
		if ( i > start )
		{
			out->cmds = util_realloc( out->cmds, (size_t)( out->n + 1 ) * sizeof *out->cmds );
			out->cmds[out->n].argc = i - start;
			out->cmds[out->n].argv = util_malloc( (size_t)( i - start ) * sizeof( char * ) );
			for ( j = start; j < i; j++ )
			{
				out->cmds[out->n].argv[j - start] = util_strdup( argv[j] );
			}
			out->n++;
		}
		start = i + 1;
	}
}

void cmd_list_free( cmd_list *l )
{
	int i, j;

	for ( i = 0; i < l->n; i++ )
	{
		for ( j = 0; j < l->cmds[i].argc; j++ )
		{
			free( l->cmds[i].argv[j] );
		}
		free( l->cmds[i].argv );
	}
	free( l->cmds );
	l->cmds = NULL;
	l->n = 0;
}

int cmd_run_list( cmd_ctx *ctx, const cmd_list *l )
{
	int i, rc = 0;

	// Commands run commands (if-shell, { } blocks, confirm-before, key
	// bindings through send-keys -K), each level taking stack.  A binding
	// that sends its own key, or a deeply nested block, would otherwise
	// recurse until the stack overflows and the server dies.
	if ( cmd_nesting >= CMD_NEST_MAX )
	{
		return cmd_error( ctx, "commands nested too deeply" );
	}
	cmd_nesting++;
	for ( i = 0; i < l->n && rc == 0; i++ )
	{
		rc = cmd_run_argv( ctx, l->cmds[i].argc, l->cmds[i].argv ) != 0 ? -1 : 0;
	}
	cmd_nesting--;
	return rc;
}

int cmd_run_string( cmd_ctx *ctx, const char *text )
{
	cmd_list l;
	char *err = NULL;
	int rc;

	if ( cmd_parse( text, &l, &err ) != 0 )
	{
		cmd_error( ctx, "%s", err );
		free( err );
		return -1;
	}
	rc = cmd_run_list( ctx, &l );
	cmd_list_free( &l );
	return rc;
}

int cmd_run_argv( cmd_ctx *ctx, int argc, char **argv )
{
	const cmd_entry *e;
	const char *pos;
	cmd_parsed a;
	int i, j, ambiguous;
	unsigned char ch;

	if ( argc == 0 )
	{
		return 0;
	}
	cmd_ctx_validate( ctx );
	e = cmd_lookup( argv[0], &ambiguous );
	if ( e == NULL )
	{
		return cmd_error( ctx, ambiguous ? "ambiguous command: %s" : "unknown command: %s", argv[0] );
	}
	memset( &a, 0, sizeof a );
	for ( i = 1; i < argc; i++ )
	{
		if ( argv[i][0] != '-' || argv[i][1] == '\0' )
		{
			break;
		}
		if ( strcmp( argv[i], "--" ) == 0 )
		{
			i++;
			break;
		}
		for ( j = 1; argv[i][j] != '\0'; j++ )
		{
			ch = (unsigned char)argv[i][j];
			pos = ch < 128 && ch != ':' ? strchr( e->getopt, (char)ch ) : NULL;
			if ( pos == NULL )
			{
				return cmd_error( ctx, "%s: unknown flag -%c", e->name, ch );
			}
			a.count[ch]++;
			if ( pos[1] == ':' )
			{
				if ( argv[i][j + 1] != '\0' )
				{
					a.value[ch] = &argv[i][j + 1];
				}
				else if ( i + 1 < argc )
				{
					a.value[ch] = argv[++i];
				}
				else
				{
					return cmd_error( ctx, "%s: -%c expects an argument", e->name, ch );
				}
				break;
			}
		}
	}
	a.argc = argc - i;
	a.argv = argv + i;
	if ( a.argc < e->min || ( e->max >= 0 && a.argc > e->max ) )
	{
		return cmd_error( ctx, "usage: %s %s", e->name, e->usage );
	}
	return e->exec( ctx, &a );
}

int cmd_error( cmd_ctx *ctx, const char *fmt, ... )
{
	va_list ap;
	char *text;

	va_start( ap, fmt );
	text = util_vprintf( fmt, ap );
	va_end( ap );
	if ( ctx->file != NULL )
	{
		util_buf_addf( &ctx->err, "%s:%d: %s\n", ctx->file, ctx->line, text );
	}
	else
	{
		util_buf_addf( &ctx->err, "%s\n", text );
	}
	ctx->errors++;
	free( text );
	return -1;
}

void cmd_print( cmd_ctx *ctx, const char *fmt, ... )
{
	va_list ap;
	char *text;

	va_start( ap, fmt );
	text = util_vprintf( fmt, ap );
	va_end( ap );
	util_buf_adds( &ctx->out, text );
	util_buf_addc( &ctx->out, '\n' );
	free( text );
}

char *cmd_quote( const char *s )
{
	util_buf b;

	if ( *s != '\0' && strpbrk( s, " \t\n\r'\"\\;#${}" ) == NULL && s[0] != '~' )
	{
		return util_strdup( s );
	}
	util_buf_init( &b );
	if ( strchr( s, '\'' ) == NULL )
	{
		util_buf_addc( &b, '\'' );
		util_buf_adds( &b, s );
		util_buf_addc( &b, '\'' );
		return util_buf_detach( &b );
	}
	util_buf_addc( &b, '"' );
	for ( ; *s != '\0'; s++ )
	{
		if ( *s == '"' || *s == '\\' || *s == '$' )
		{
			util_buf_addc( &b, '\\' );
		}
		if ( *s == '\n' )
		{
			util_buf_adds( &b, "\\n" );
			continue;
		}
		util_buf_addc( &b, *s );
	}
	util_buf_addc( &b, '"' );
	return util_buf_detach( &b );
}

char *cmd_join( int argc, char *const *argv )
{
	util_buf b;
	char *q;
	int i;

	util_buf_init( &b );
	for ( i = 0; i < argc; i++ )
	{
		if ( i > 0 )
		{
			util_buf_addc( &b, ' ' );
		}
		if ( strcmp( argv[i], ";" ) == 0 )
		{
			util_buf_addc( &b, ';' );
			continue;
		}
		q = cmd_quote( argv[i] );
		util_buf_adds( &b, q );
		free( q );
	}
	return util_buf_detach( &b );
}

char *cmd_template( const char *tmpl, const char *input )
{
	util_buf b;
	const char *t, *s;
	char quote = 0, *q;
	int used = 0;

	util_buf_init( &b );
	for ( t = tmpl; *t != '\0'; t++ )
	{
		if ( t[0] == '%' && ( t[1] == '%' || t[1] == '1' ) )
		{
			// Escape the input for the quoting context it lands in.
			if ( quote == '\'' )
			{
				for ( s = input; *s != '\0'; s++ )
				{
					if ( *s == '\'' )
					{
						util_buf_adds( &b, "'\\''" );
					}
					else
					{
						util_buf_addc( &b, *s );
					}
				}
			}
			else if ( quote == '"' )
			{
				for ( s = input; *s != '\0'; s++ )
				{
					if ( *s == '"' || *s == '\\' || *s == '$' )
					{
						util_buf_addc( &b, '\\' );
					}
					util_buf_addc( &b, *s );
				}
			}
			else
			{
				q = cmd_quote( input );
				util_buf_adds( &b, q );
				free( q );
			}
			used = 1;
			t++;
			continue;
		}
		if ( quote == 0 && ( *t == '\'' || *t == '"' ) )
		{
			quote = *t;
		}
		else if ( quote != 0 && *t == quote && !( quote == '"' && t > tmpl && t[-1] == '\\' ) )
		{
			quote = 0;
		}
		util_buf_addc( &b, *t );
	}
	if ( !used && *input != '\0' )
	{
		q = cmd_quote( input );
		util_buf_addc( &b, ' ' );
		util_buf_adds( &b, q );
		free( q );
	}
	return util_buf_detach( &b );
}

int cmd_find_session( cmd_ctx *ctx, const char *t, wt_session **s )
{
	wt_window *w;
	wt_pane *p;
	char *name;
	size_t n;

	if ( t == NULL || *t == '\0' )
	{
		if ( ctx->s == NULL )
		{
			return cmd_error( ctx, "no current session" );
		}
		*s = ctx->s;
		return 0;
	}
	if ( t[0] == '%' && cmd_is_number( t + 1 ) )
	{
		p = srv_pane_by_id( atoi( t + 1 ) );
		if ( p == NULL )
		{
			return cmd_error( ctx, "can't find pane: %s", t );
		}
		*s = p->win->sess;
		return 0;
	}
	if ( t[0] == '@' && cmd_is_number( t + 1 ) )
	{
		w = srv_window_by_id( atoi( t + 1 ) );
		if ( w == NULL )
		{
			return cmd_error( ctx, "can't find window: %s", t );
		}
		*s = w->sess;
		return 0;
	}
	n = strcspn( t, ":" );
	if ( n == 0 )
	{
		return cmd_find_session( ctx, NULL, s );
	}
	name = util_strndup( t, n );
	*s = cmd_lookup_session( name );
	if ( *s == NULL )
	{
		cmd_error( ctx, "can't find session: %s", name );
		free( name );
		return -1;
	}
	free( name );
	return 0;
}

int cmd_find_window( cmd_ctx *ctx, const char *t, wt_session **s, wt_window **w )
{
	char *copy, *colon, *dot, *wpart;
	wt_pane *p;
	int ambiguous = 0, rc = 0;

	if ( t == NULL || *t == '\0' )
	{
		if ( ctx->s == NULL || ( ctx->w == NULL && ctx->s->cur == NULL ) )
		{
			return cmd_error( ctx, "no current window" );
		}
		*s = ctx->s;
		*w = ctx->w != NULL && ctx->w->sess == ctx->s ? ctx->w : ctx->s->cur;
		return 0;
	}
	if ( t[0] == '%' && cmd_is_number( t + 1 ) )
	{
		p = srv_pane_by_id( atoi( t + 1 ) );
		if ( p == NULL )
		{
			return cmd_error( ctx, "can't find pane: %s", t );
		}
		*w = p->win;
		*s = p->win->sess;
		return 0;
	}
	copy = util_strdup( t );
	if ( copy[0] == '@' )
	{
		dot = strchr( copy, '.' );
		if ( dot != NULL )
		{
			*dot = '\0';
		}
		*w = cmd_is_number( copy + 1 ) ? srv_window_by_id( atoi( copy + 1 ) ) : NULL;
		if ( *w == NULL )
		{
			rc = cmd_error( ctx, "can't find window: %s", t );
		}
		else
		{
			*s = ( *w )->sess;
		}
		free( copy );
		return rc;
	}
	colon = strchr( copy, ':' );
	wpart = colon != NULL ? colon + 1 : copy;
	dot = strrchr( wpart, '.' );
	if ( dot != NULL && cmd_pane_suffix( dot + 1 ) )
	{
		*dot = '\0';
	}
	if ( colon != NULL )
	{
		*colon = '\0';
		if ( copy[0] == '\0' )
		{
			*s = ctx->s;
			if ( *s == NULL )
			{
				free( copy );
				return cmd_error( ctx, "no current session" );
			}
		}
		else
		{
			*s = cmd_lookup_session( copy );
			if ( *s == NULL )
			{
				rc = cmd_error( ctx, "can't find session: %s", copy );
				free( copy );
				return rc;
			}
		}
		*w = cmd_lookup_window( *s, wpart, &ambiguous );
	}
	else
	{
		*w = NULL;
		if ( ctx->s != NULL )
		{
			*s = ctx->s;
			*w = cmd_lookup_window( *s, wpart, &ambiguous );
		}
		if ( *w == NULL && !ambiguous )
		{
			*s = cmd_lookup_session( wpart );
			*w = *s != NULL ? ( *s )->cur : NULL;
		}
	}
	if ( *w == NULL )
	{
		rc = cmd_error( ctx, ambiguous ? "multiple windows match: %s" : "can't find window: %s", t );
	}
	free( copy );
	return rc;
}

int cmd_find_pane( cmd_ctx *ctx, const char *t, wt_session **s, wt_window **w, wt_pane **p )
{
	const char *dot;
	char *wtarget;
	wt_session *cs;
	wt_window *cw;
	int rc;

	if ( t == NULL || *t == '\0' )
	{
		if ( cmd_find_window( ctx, NULL, s, w ) != 0 )
		{
			return -1;
		}
		*p = ctx->p != NULL && ctx->p->win == *w ? ctx->p : ( *w )->active;
		if ( *p == NULL )
		{
			return cmd_error( ctx, "no current pane" );
		}
		return 0;
	}
	if ( t[0] == '%' && cmd_is_number( t + 1 ) )
	{
		*p = srv_pane_by_id( atoi( t + 1 ) );
		if ( *p == NULL )
		{
			return cmd_error( ctx, "can't find pane: %s", t );
		}
		*w = ( *p )->win;
		*s = ( *w )->sess;
		return 0;
	}
	dot = strrchr( t, '.' );
	if ( dot != NULL && cmd_pane_suffix( dot + 1 ) )
	{
		wtarget = util_strndup( t, (size_t)( dot - t ) );
		rc = cmd_find_window( ctx, wtarget, s, w );
		free( wtarget );
		if ( rc != 0 )
		{
			return -1;
		}
		*p = cmd_lookup_pane( *w, dot + 1 );
		if ( *p == NULL )
		{
			return cmd_error( ctx, "can't find pane: %s", t );
		}
		return 0;
	}
	if ( strchr( t, ':' ) == NULL && t[0] != '@' && cmd_pane_suffix( t ) )
	{
		if ( cmd_find_window( ctx, NULL, &cs, &cw ) != 0 )
		{
			return -1;
		}
		*p = cmd_lookup_pane( cw, t );
		if ( *p != NULL )
		{
			*s = cs;
			*w = cw;
			return 0;
		}
	}
	if ( cmd_find_window( ctx, t, s, w ) != 0 )
	{
		return -1;
	}
	*p = ( *w )->active;
	return 0;
}

int cmd_find_index( cmd_ctx *ctx, const char *t, wt_session **s, int *idx )
{
	const char *colon;
	char *name;
	wt_window *w;
	int ambiguous;

	*idx = -1;
	if ( t == NULL || *t == '\0' )
	{
		return cmd_find_session( ctx, NULL, s );
	}
	colon = strchr( t, ':' );
	if ( colon == NULL )
	{
		if ( cmd_is_number( t ) )
		{
			*idx = atoi( t[0] == '=' ? t + 1 : t );
			if ( strlen( t ) > 9 || *idx > CMD_INDEX_MAX )
			{
				return cmd_error( ctx, "window index too large: %s", t );
			}
			return cmd_find_session( ctx, NULL, s );
		}
		return cmd_find_session( ctx, t, s );
	}
	if ( colon == t )
	{
		if ( cmd_find_session( ctx, NULL, s ) != 0 )
		{
			return -1;
		}
	}
	else
	{
		name = util_strndup( t, (size_t)( colon - t ) );
		*s = cmd_lookup_session( name );
		free( name );
		if ( *s == NULL )
		{
			return cmd_error( ctx, "can't find session: %s", t );
		}
	}
	colon++;
	if ( *colon == '\0' )
	{
		return 0;
	}
	if ( cmd_is_number( colon ) )
	{
		// Bounded so new-window -a / -b, which shift indexes up by one, can
		// never overflow an int.
		*idx = atoi( colon[0] == '=' ? colon + 1 : colon );
		if ( strlen( colon ) > 9 || *idx > CMD_INDEX_MAX )
		{
			return cmd_error( ctx, "window index too large: %s", colon );
		}
		return 0;
	}
	w = cmd_lookup_window( *s, colon, &ambiguous );
	if ( w == NULL )
	{
		return cmd_error( ctx, "can't find window: %s", t );
	}
	*idx = w->idx;
	return 0;
}
