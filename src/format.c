//  Description:
//
//		format.c -- tmux formats and styles.
//
//		Time expansion uses a small built-in strftime rather than the C
//		library's: msvcrt's strftime calls the invalid-parameter handler
//		(which aborts the process) on any specifier it does not know, and a
//		status line is user-supplied text.
//
//		Supported format syntax:
//
//		  ##            literal '#'          #,  literal ','
//		  #S #I #W ...  single-letter aliases (see fmt_alias)
//		  #{name}       variable
//		  #{?c,a,b}     a if c expands to non-empty and not "0", else b
//		  #{=N:x}       x truncated to N columns (negative: keep the end)
//		  #{==:a,b}     "1" if equal, else "0" (also !=, ||, &&)
//		  #{b:x} #{d:x} basename / dirname
//		  #[style]      passed through for the renderer
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "copy.h"
#include "format.h"
#include "options.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define FMT_MAX_DEPTH  10

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

typedef struct
{
	char        letter;
	const char *name;
} fmt_alias;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static const fmt_alias fmt_aliases[] =
{
	{ 'D', "pane_id" }, { 'F', "window_flags" }, { 'H', "host" },
	{ 'h', "host_short" }, { 'I', "window_index" }, { 'P', "pane_index" },
	{ 'S', "session_name" }, { 'T', "pane_title" }, { 'W', "window_name" },
};

static const char *fmt_colour_names[] =
{
	"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white"
};

static const char *fmt_months[] =
{
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

static const char *fmt_months_long[] =
{
	"January", "February", "March", "April", "May", "June", "July",
	"August", "September", "October", "November", "December"
};

static const char *fmt_days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };

static const char *fmt_days_long[] =
{
	"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
};

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void fmt_strftime( const char *fmt, util_buf *out );
static void fmt_expand_into( const char *fmt, size_t len, const fmt_ctx *ctx, util_buf *out, int depth );
static void fmt_eval( const char *expr, size_t len, const fmt_ctx *ctx, util_buf *out, int depth );
static int fmt_split_top( const char *s, size_t len, size_t *pos, int max );
static char *fmt_variable( const char *name, const fmt_ctx *ctx );
static int fmt_truthy( const char *s );
static int fmt_next_char( const char *s, size_t len, int status, uint32_t *cp );
static void fmt_truncate( util_buf *b, int n, int status );
static void fmt_add_value( util_buf *out, const char *v, const fmt_ctx *ctx );
static void fmt_hostname( char *out, size_t size, int short_name );
static int fmt_pane_id( const void *pane );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Pane id callback for lay_dump().
  * @param  pane A wt_pane.
  * @retval Its id.
  */
static int fmt_pane_id( const void *pane )
{
	return ( (const wt_pane *)pane )->id;
}

/**
  * @brief  Expand strftime-style sequences (a safe subset).
  * @param  fmt Template.
  * @param  out Receives the result.
  * @retval None.
  */
static void fmt_strftime( const char *fmt, util_buf *out )
{
	time_t now = time( NULL );
	struct tm tmv;
	const char *p;
	int h12;

	tmv = *localtime( &now );
	for ( p = fmt; *p != '\0'; p++ )
	{
		if ( *p != '%' || p[1] == '\0' )
		{
			util_buf_addc( out, *p );
			continue;
		}
		p++;
		h12 = tmv.tm_hour % 12 == 0 ? 12 : tmv.tm_hour % 12;
		switch ( *p )
		{
			case 'H': util_buf_addf( out, "%02d", tmv.tm_hour ); break;
			case 'I': util_buf_addf( out, "%02d", h12 ); break;
			case 'l': util_buf_addf( out, "%2d", h12 ); break;
			case 'k': util_buf_addf( out, "%2d", tmv.tm_hour ); break;
			case 'M': util_buf_addf( out, "%02d", tmv.tm_min ); break;
			case 'S': util_buf_addf( out, "%02d", tmv.tm_sec ); break;
			case 'p': util_buf_adds( out, tmv.tm_hour < 12 ? "AM" : "PM" ); break;
			case 'P': util_buf_adds( out, tmv.tm_hour < 12 ? "am" : "pm" ); break;
			case 'd': util_buf_addf( out, "%02d", tmv.tm_mday ); break;
			case 'e': util_buf_addf( out, "%2d", tmv.tm_mday ); break;
			case 'm': util_buf_addf( out, "%02d", tmv.tm_mon + 1 ); break;
			case 'y': util_buf_addf( out, "%02d", tmv.tm_year % 100 ); break;
			case 'Y': util_buf_addf( out, "%d", tmv.tm_year + 1900 ); break;
			case 'b': case 'h': util_buf_adds( out, fmt_months[tmv.tm_mon] ); break;
			case 'B': util_buf_adds( out, fmt_months_long[tmv.tm_mon] ); break;
			case 'a': util_buf_adds( out, fmt_days[tmv.tm_wday] ); break;
			case 'A': util_buf_adds( out, fmt_days_long[tmv.tm_wday] ); break;
			case 'u': util_buf_addf( out, "%d", tmv.tm_wday == 0 ? 7 : tmv.tm_wday ); break;
			case 'w': util_buf_addf( out, "%d", tmv.tm_wday ); break;
			case 'j': util_buf_addf( out, "%03d", tmv.tm_yday + 1 ); break;
			case 'R': util_buf_addf( out, "%02d:%02d", tmv.tm_hour, tmv.tm_min ); break;
			case 'T': util_buf_addf( out, "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec ); break;
			case 'D': util_buf_addf( out, "%02d/%02d/%02d", tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_year % 100 ); break;
			case 'F': util_buf_addf( out, "%d-%02d-%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday ); break;
			case 's': util_buf_addf( out, "%lld", (long long)now ); break;
			case 'n': util_buf_addc( out, '\n' ); break;
			case 't': util_buf_addc( out, '\t' ); break;
			case '%': util_buf_addc( out, '%' ); break;
			default:
				util_buf_addc( out, '%' );
				util_buf_addc( out, *p );
				break;
		}
	}
}

/**
  * @brief  Find top-level comma positions (not inside #{...} or #[...]).
  * @param  s Text.
  * @param  len Length.
  * @param  pos Receives comma offsets.
  * @param  max Capacity of pos.
  * @retval Number of commas found.
  */
static int fmt_split_top( const char *s, size_t len, size_t *pos, int max )
{
	size_t i;
	int depth = 0, n = 0;

	for ( i = 0; i < len; i++ )
	{
		if ( s[i] == '#' && i + 1 < len && ( s[i + 1] == '{' || s[i + 1] == '[' ) )
		{
			depth++;
			i++;
			continue;
		}
		if ( s[i] == '#' && i + 1 < len && ( s[i + 1] == ',' || s[i + 1] == '#' ) )
		{
			i++;
			continue;
		}
		if ( ( s[i] == '}' || s[i] == ']' ) && depth > 0 )
		{
			depth--;
			continue;
		}
		if ( s[i] == ',' && depth == 0 && n < max )
		{
			pos[n++] = i;
		}
	}
	return n;
}

/**
  * @brief  Truthiness of an expanded value.
  * @param  s Value.
  * @retval 1 if non-empty and not "0".
  */
static int fmt_truthy( const char *s )
{
	return s[0] != '\0' && strcmp( s, "0" ) != 0;
}

/**
  * @brief  Decode one character for truncation.
  * @param  s Text.
  * @param  len Bytes left.
  * @param  status Status-line text: "##" is one literal '#'.
  * @param  cp Receives the code point.
  * @retval Bytes used, or <= 0 at invalid UTF-8.
  */
static int fmt_next_char( const char *s, size_t len, int status, uint32_t *cp )
{
	if ( status && len >= 2 && s[0] == '#' && s[1] == '#' )
	{
		*cp = '#';
		return 2;  // never cut between the two, or "##[" would become a style
	}
	return util_utf8_decode( s, len, cp );
}

/**
  * @brief  Truncate a UTF-8 buffer to n columns (negative: keep the last -n).
  * @param  b Buffer.
  * @param  n Column count.
  * @param  status Status-line text (see fmt_next_char).
  * @retval None.
  */
static void fmt_truncate( util_buf *b, int n, int status )
{
	const char *s = b->data != NULL ? b->data : "";
	size_t len = b->len, i = 0, cut;
	uint32_t cp;
	int w = 0, total = 0, k;

	if ( n >= 0 )
	{
		while ( i < len )
		{
			k = fmt_next_char( s + i, len - i, status, &cp );
			if ( k <= 0 || w + util_wcwidth( cp ) > n )
			{
				break;
			}
			w += util_wcwidth( cp );
			i += (size_t)k;
		}
		b->len = i;
		if ( b->data != NULL )
		{
			b->data[i] = '\0';
		}
		return;
	}
	for ( i = 0; i < len && ( k = fmt_next_char( s + i, len - i, status, &cp ) ) > 0; i += (size_t)k )
	{
		total += util_wcwidth( cp );
	}
	cut = 0;
	while ( cut < len && total > -n )
	{
		k = fmt_next_char( s + cut, len - cut, status, &cp );
		if ( k <= 0 )
		{
			break;
		}
		total -= util_wcwidth( cp );
		cut += (size_t)k;
	}
	util_buf_consume( b, cut );
}

/**
  * @brief  Append a variable's value to an expansion.
  *
  * Values such as pane_title come from programs in panes.  In status-line
  * text a "#[...]" in them would be read as a style, letting any program
  * restyle or hide the status line, so there every '#' is doubled; the
  * renderer shows "##" as one '#'.
  *
  * @param  out Expansion.
  * @param  v Value.
  * @param  ctx Context (status member).
  * @retval None.
  */
static void fmt_add_value( util_buf *out, const char *v, const fmt_ctx *ctx )
{
	if ( !ctx->status )
	{
		util_buf_adds( out, v );
		return;
	}
	for ( ; *v != '\0'; v++ )
	{
		if ( *v == '#' )
		{
			util_buf_addc( out, '#' );
		}
		util_buf_addc( out, *v );
	}
}

/**
  * @brief  Host name of this machine.
  * @param  out Receives the name.
  * @param  size Size of out.
  * @param  short_name Cut at the first dot.
  * @retval None.
  */
static void fmt_hostname( char *out, size_t size, int short_name )
{
	static char cache[256];
	DWORD n = sizeof cache;
	char *dot;

	if ( cache[0] == '\0' && !GetComputerNameExA( ComputerNameDnsHostname, cache, &n ) )
	{
		n = sizeof cache;
		if ( !GetComputerNameA( cache, &n ) )
		{
			util_strlcpy( cache, "localhost", sizeof cache );
		}
	}
	util_strlcpy( out, cache, size );
	if ( short_name )
	{
		dot = strchr( out, '.' );
		if ( dot != NULL )
		{
			*dot = '\0';
		}
	}
}

/**
  * @brief  Value of a format variable.
  * @param  name Variable name.
  * @param  ctx Objects.
  * @retval Newly allocated value ("" if unknown or not applicable).
  */
static char *fmt_variable( const char *name, const fmt_ctx *ctx )
{
	wt_session *s = ctx->s;
	wt_window *w = ctx->w;
	wt_pane *p = ctx->p;
	wt_client *c = ctx->c;
	char tmp[WT_PATH_MAX];
	int i, n;

	if ( strcmp( name, "version" ) == 0 )
	{
		return util_strdup( WT_VERSION );
	}
	if ( strcmp( name, "host" ) == 0 || strcmp( name, "host_short" ) == 0 )
	{
		fmt_hostname( tmp, sizeof tmp, strcmp( name, "host_short" ) == 0 );
		return util_strdup( tmp );
	}
	if ( strcmp( name, "pid" ) == 0 )
	{
		return util_printf( "%lu", (unsigned long)GetCurrentProcessId() );
	}
	if ( strcmp( name, "socket_path" ) == 0 )
	{
		return util_from_wide( srv_state.pipe_name );
	}
	if ( c != NULL )
	{
		if ( strcmp( name, "client_prefix" ) == 0 )
		{
			return util_strdup( strcmp( c->key_table, "prefix" ) == 0 ? "1" : "0" );
		}
		if ( strcmp( name, "client_name" ) == 0 )
		{
			return util_strdup( c->name );
		}
		if ( strcmp( name, "client_width" ) == 0 )
		{
			return util_printf( "%d", c->sx );
		}
		if ( strcmp( name, "client_height" ) == 0 )
		{
			return util_printf( "%d", c->sy );
		}
		if ( strcmp( name, "client_session" ) == 0 )
		{
			return util_strdup( c->sess != NULL ? c->sess->name : "" );
		}
		if ( strcmp( name, "client_key_table" ) == 0 )
		{
			return util_strdup( c->key_table[0] != '\0' ? c->key_table : "root" );
		}
	}
	if ( s != NULL )
	{
		if ( strcmp( name, "session_name" ) == 0 )
		{
			return util_strdup( s->name );
		}
		if ( strcmp( name, "session_id" ) == 0 )
		{
			return util_printf( "$%d", s->id );
		}
		if ( strcmp( name, "session_windows" ) == 0 )
		{
			return util_printf( "%d", s->nwins );
		}
		if ( strcmp( name, "session_attached" ) == 0 )
		{
			for ( i = 0, n = 0; i < srv_state.nclients; i++ )
			{
				if ( srv_state.clients[i]->sess == s && ( srv_state.clients[i]->flags & WT_CF_ATTACHED ) )
				{
					n++;
				}
			}
			return util_printf( "%d", n );
		}
		if ( strcmp( name, "session_created" ) == 0 )
		{
			return util_printf( "%lld", (long long)s->created );
		}
		if ( strcmp( name, "session_path" ) == 0 )
		{
			return util_strdup( s->start_dir );
		}
	}
	if ( w != NULL )
	{
		if ( strcmp( name, "window_index" ) == 0 )
		{
			return util_printf( "%d", w->idx );
		}
		if ( strcmp( name, "window_name" ) == 0 )
		{
			return util_strdup( w->name );
		}
		if ( strcmp( name, "window_id" ) == 0 )
		{
			return util_printf( "@%d", w->id );
		}
		if ( strcmp( name, "window_flags" ) == 0 )
		{
			fmt_window_flags( w, tmp, sizeof tmp );
			return util_strdup( tmp );
		}
		if ( strcmp( name, "window_active" ) == 0 )
		{
			return util_strdup( w->sess != NULL && w->sess->cur == w ? "1" : "0" );
		}
		if ( strcmp( name, "window_last_flag" ) == 0 )
		{
			return util_strdup( w->sess != NULL && w->sess->last == w ? "1" : "0" );
		}
		if ( strcmp( name, "window_panes" ) == 0 )
		{
			return util_printf( "%d", w->npanes );
		}
		if ( strcmp( name, "window_zoomed_flag" ) == 0 )
		{
			return util_strdup( w->zoomed != NULL ? "1" : "0" );
		}
		if ( strcmp( name, "window_bell_flag" ) == 0 )
		{
			return util_strdup( ( w->flags & WT_WINF_BELL ) ? "1" : "0" );
		}
		if ( strcmp( name, "window_activity_flag" ) == 0 )
		{
			return util_strdup( ( w->flags & WT_WINF_ACTIVITY ) ? "1" : "0" );
		}
		if ( strcmp( name, "window_width" ) == 0 )
		{
			return util_printf( "%d", w->sx );
		}
		if ( strcmp( name, "window_height" ) == 0 )
		{
			return util_printf( "%d", w->sy );
		}
		if ( strcmp( name, "window_layout" ) == 0 && w->root != NULL )
		{
			lay_dump( w->root, fmt_pane_id, tmp, sizeof tmp );
			return util_strdup( tmp );
		}
	}
	if ( p != NULL )
	{
		if ( strcmp( name, "pane_index" ) == 0 )
		{
			return util_printf( "%d", srv_pane_index( p ) );
		}
		if ( strcmp( name, "pane_id" ) == 0 )
		{
			return util_printf( "%%%d", p->id );
		}
		if ( strcmp( name, "pane_title" ) == 0 )
		{
			if ( p->term->title[0] != '\0' )
			{
				return util_strdup( p->term->title );
			}
			fmt_hostname( tmp, sizeof tmp, 0 );
			return util_strdup( tmp );
		}
		if ( strcmp( name, "pane_current_command" ) == 0 )
		{
			return util_strdup( p->proc_name[0] != '\0' ? p->proc_name : p->profile );
		}
		if ( strcmp( name, "pane_current_path" ) == 0 )
		{
			srv_pane_cwd( p, tmp, sizeof tmp );
			return util_strdup( tmp );
		}
		if ( strcmp( name, "pane_start_path" ) == 0 )
		{
			return util_strdup( p->start_dir );
		}
		if ( strcmp( name, "pane_profile" ) == 0 )
		{
			return util_strdup( p->profile );
		}
		if ( strcmp( name, "pane_width" ) == 0 )
		{
			return util_printf( "%d", p->sx );
		}
		if ( strcmp( name, "pane_height" ) == 0 )
		{
			return util_printf( "%d", p->sy );
		}
		if ( strcmp( name, "pane_left" ) == 0 )
		{
			return util_printf( "%d", p->xoff );
		}
		if ( strcmp( name, "pane_top" ) == 0 )
		{
			return util_printf( "%d", p->yoff );
		}
		if ( strcmp( name, "pane_active" ) == 0 )
		{
			return util_strdup( p->win != NULL && p->win->active == p ? "1" : "0" );
		}
		if ( strcmp( name, "pane_dead" ) == 0 )
		{
			return util_strdup( p->dead ? "1" : "0" );
		}
		if ( strcmp( name, "pane_dead_status" ) == 0 )
		{
			return p->dead ? util_printf( "%lu", (unsigned long)p->exit_code ) : util_strdup( "" );
		}
		if ( strcmp( name, "pane_pid" ) == 0 )
		{
			return p->pty != NULL ? util_printf( "%lu", (unsigned long)pty_pid( p->pty ) ) : util_strdup( "" );
		}
		if ( strcmp( name, "pane_in_mode" ) == 0 )
		{
			return util_strdup( p->copy != NULL ? "1" : "0" );
		}
		if ( strcmp( name, "pane_mode" ) == 0 )
		{
			return util_strdup( p->copy != NULL ? "copy-mode" : "" );
		}
		if ( strcmp( name, "history_size" ) == 0 )
		{
			return util_printf( "%d", vt_history_size( p->term ) );
		}
		if ( strcmp( name, "history_limit" ) == 0 )
		{
			return util_printf( "%d", p->term->hist_cap );
		}
		if ( strcmp( name, "cursor_x" ) == 0 )
		{
			return util_printf( "%d", p->term->cx );
		}
		if ( strcmp( name, "cursor_y" ) == 0 )
		{
			return util_printf( "%d", p->term->cy );
		}
		if ( strcmp( name, "alternate_on" ) == 0 )
		{
			return util_strdup( p->term->alt_active ? "1" : "0" );
		}
		if ( strcmp( name, "mouse_any_flag" ) == 0 )
		{
			return util_strdup( p->term->mouse_mode != VT_MOUSE_NONE ? "1" : "0" );
		}
		if ( strcmp( name, "selection_present" ) == 0 )
		{
			return util_strdup( p->copy != NULL && p->copy->sel_active ? "1" : "0" );
		}
		if ( strcmp( name, "scroll_position" ) == 0 )
		{
			return p->copy != NULL ? util_printf( "%d", p->copy->oy ) : util_strdup( "" );
		}
	}
	if ( name[0] == '@' )
	{
		return util_strdup( opt_str( name ) );
	}
	if ( opt_exists( name ) )
	{
		return util_strdup( opt_str( name ) );
	}
	return util_strdup( "" );
}

/**
  * @brief  Evaluate the inside of a #{...}.
  * @param  expr Expression text.
  * @param  len Length of expr.
  * @param  ctx Objects.
  * @param  out Receives the value.
  * @param  depth Recursion depth.
  * @retval None.
  */
static void fmt_eval( const char *expr, size_t len, const fmt_ctx *ctx, util_buf *out, int depth )
{
	size_t commas[3];
	util_buf a, b;
	char *name, *v;
	const char *colon;
	int n, trunc;

	if ( depth > FMT_MAX_DEPTH )
	{
		return;
	}
	if ( len > 0 && expr[0] == '?' )
	{
		n = fmt_split_top( expr + 1, len - 1, commas, 2 );
		util_buf_init( &a );
		if ( n == 0 )
		{
			return;
		}
		// The condition is a variable name or a nested format.
		if ( memchr( expr + 1, '#', commas[0] ) != NULL )
		{
			fmt_expand_into( expr + 1, commas[0], ctx, &a, depth + 1 );
		}
		else
		{
			fmt_eval( expr + 1, commas[0], ctx, &a, depth + 1 );
		}
		if ( fmt_truthy( a.data != NULL ? a.data : "" ) )
		{
			fmt_expand_into( expr + 1 + commas[0] + 1,
			                 ( n > 1 ? commas[1] : len - 1 ) - commas[0] - 1, ctx, out, depth + 1 );
		}
		else if ( n > 1 )
		{
			fmt_expand_into( expr + 1 + commas[1] + 1, len - 1 - commas[1] - 1, ctx, out, depth + 1 );
		}
		util_buf_free( &a );
		return;
	}
	colon = memchr( expr, ':', len );
	// "=N:" truncates; "==:" is the comparison below and must not land here.
	if ( colon != NULL && expr[0] == '=' && expr[1] != '=' )
	{
		trunc = (int)UTIL_MAX( -100000L, UTIL_MIN( strtol( expr + 1, NULL, 10 ), 100000L ) );
		util_buf_init( &a );
		fmt_eval( colon + 1, len - (size_t)( colon + 1 - expr ), ctx, &a, depth + 1 );
		fmt_truncate( &a, trunc, ctx->status );
		util_buf_add( out, a.data != NULL ? a.data : "", a.len );
		util_buf_free( &a );
		return;
	}
	if ( colon != NULL && ( colon - expr == 1 || colon - expr == 2 )
	  && ( strncmp( expr, "==", 2 ) == 0 || strncmp( expr, "!=", 2 ) == 0
	    || strncmp( expr, "||", 2 ) == 0 || strncmp( expr, "&&", 2 ) == 0 ) )
	{
		const char *rest = colon + 1;
		size_t rlen = len - (size_t)( rest - expr );
		int r = 0;

		n = fmt_split_top( rest, rlen, commas, 1 );
		if ( n == 1 )
		{
			util_buf_init( &a );
			util_buf_init( &b );
			fmt_expand_into( rest, commas[0], ctx, &a, depth + 1 );
			fmt_expand_into( rest + commas[0] + 1, rlen - commas[0] - 1, ctx, &b, depth + 1 );
			if ( expr[0] == '=' || expr[0] == '!' )
			{
				r = strcmp( a.data != NULL ? a.data : "", b.data != NULL ? b.data : "" ) == 0;
				if ( expr[0] == '!' )
				{
					r = !r;
				}
			}
			else if ( expr[0] == '|' )
			{
				r = fmt_truthy( a.data != NULL ? a.data : "" ) || fmt_truthy( b.data != NULL ? b.data : "" );
			}
			else
			{
				r = fmt_truthy( a.data != NULL ? a.data : "" ) && fmt_truthy( b.data != NULL ? b.data : "" );
			}
			util_buf_free( &a );
			util_buf_free( &b );
		}
		util_buf_adds( out, r ? "1" : "0" );
		return;
	}
	if ( colon != NULL && colon - expr == 1 && ( expr[0] == 'b' || expr[0] == 'd' ) )
	{
		char *slash;

		util_buf_init( &a );
		fmt_eval( colon + 1, len - 2, ctx, &a, depth + 1 );
		v = util_buf_detach( &a );
		slash = strrchr( v, '\\' );
		if ( slash == NULL )
		{
			slash = strrchr( v, '/' );
		}
		if ( expr[0] == 'b' )
		{
			util_buf_adds( out, slash != NULL ? slash + 1 : v );
		}
		else
		{
			if ( slash != NULL )
			{
				*slash = '\0';
			}
			util_buf_adds( out, slash != NULL ? v : "." );
		}
		free( v );
		return;
	}
	name = util_strndup( expr, len );
	v = fmt_variable( name, ctx );
	fmt_add_value( out, v, ctx );
	free( v );
	free( name );
}

/**
  * @brief  Expand a format into a buffer.
  * @param  fmt Format text.
  * @param  len Length of fmt.
  * @param  ctx Objects.
  * @param  out Receives the result.
  * @param  depth Recursion depth.
  * @retval None.
  */
static void fmt_expand_into( const char *fmt, size_t len, const fmt_ctx *ctx, util_buf *out, int depth )
{
	size_t i, j, k;
	int nest;
	char *v;

	for ( i = 0; i < len; i++ )
	{
		if ( fmt[i] != '#' || i + 1 >= len )
		{
			util_buf_addc( out, fmt[i] );
			continue;
		}
		i++;
		switch ( fmt[i] )
		{
			case '#':
				util_buf_adds( out, ctx->status ? "##" : "#" );
				break;
			case ',':
				util_buf_addc( out, ',' );
				break;
			case '}':
				util_buf_addc( out, '}' );
				break;
			case '[':
				// Styles pass through; the renderer reads them.
				j = i;
				while ( j < len && fmt[j] != ']' )
				{
					j++;
				}
				util_buf_addc( out, '#' );
				util_buf_add( out, fmt + i, ( j < len ? j + 1 : j ) - i );
				i = j < len ? j : len - 1;
				break;
			case '{':
				nest = 1;
				for ( j = i + 1; j < len; j++ )
				{
					if ( fmt[j] == '{' && fmt[j - 1] == '#' )
					{
						nest++;
					}
					else if ( fmt[j] == '}' )
					{
						nest--;
						if ( nest == 0 )
						{
							break;
						}
					}
				}
				if ( j >= len )
				{
					util_buf_add( out, fmt + i - 1, len - i + 1 );
					return;
				}
				fmt_eval( fmt + i + 1, j - i - 1, ctx, out, depth + 1 );
				i = j;
				break;
			default:
				v = NULL;
				for ( k = 0; k < UTIL_ARRAY_LEN( fmt_aliases ); k++ )
				{
					if ( fmt_aliases[k].letter == fmt[i] )
					{
						v = fmt_variable( fmt_aliases[k].name, ctx );
						break;
					}
				}
				if ( v != NULL )
				{
					fmt_add_value( out, v, ctx );
					free( v );
				}
				else
				{
					util_buf_addc( out, '#' );
					util_buf_addc( out, fmt[i] );
				}
				break;
		}
	}
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void fmt_style_default( fmt_style *st )
{
	memset( st, 0, sizeof *st );
	st->fg = VT_COLOR_DEFAULT;
	st->bg = VT_COLOR_DEFAULT;
}

int fmt_colour_parse( const char *s, uint32_t *out )
{
	unsigned int r, g, b;
	size_t i;
	long n;
	char *end;

	if ( util_strcasecmp( s, "default" ) == 0 || util_strcasecmp( s, "terminal" ) == 0 )
	{
		*out = VT_COLOR_DEFAULT;
		return 0;
	}
	if ( s[0] == '#' && strlen( s ) == 7 && sscanf( s + 1, "%2x%2x%2x", &r, &g, &b ) == 3 )
	{
		*out = VT_COLOR_RGB( r, g, b );
		return 0;
	}
	if ( util_has_prefix( s, "colour" ) || util_has_prefix( s, "color" ) )
	{
		n = strtol( s + ( s[4] == 'u' ? 6 : 5 ), &end, 10 );
		if ( *end == '\0' && n >= 0 && n <= 255 )
		{
			*out = VT_COLOR_IDX( n );
			return 0;
		}
		return -1;
	}
	for ( i = 0; i < 8; i++ )
	{
		if ( util_strcasecmp( s, fmt_colour_names[i] ) == 0 )
		{
			*out = VT_COLOR_IDX( i );
			return 0;
		}
		if ( util_has_prefix( s, "bright" ) && util_strcasecmp( s + 6, fmt_colour_names[i] ) == 0 )
		{
			*out = VT_COLOR_IDX( i + 8 );
			return 0;
		}
	}
	n = strtol( s, &end, 10 );
	if ( *s != '\0' && *end == '\0' && n >= 0 && n <= 255 )
	{
		*out = VT_COLOR_IDX( n );
		return 0;
	}
	return -1;
}

int fmt_style_parse( const char *s, fmt_style *st )
{
	static const struct { const char *name; uint16_t attr; } attrs[] =
	{
		{ "bright", VT_ATTR_BOLD }, { "bold", VT_ATTR_BOLD }, { "dim", VT_ATTR_DIM },
		{ "underscore", VT_ATTR_UNDERLINE }, { "underline", VT_ATTR_UNDERLINE },
		{ "blink", VT_ATTR_BLINK }, { "reverse", VT_ATTR_REVERSE },
		{ "hidden", VT_ATTR_HIDDEN }, { "italics", VT_ATTR_ITALIC },
		{ "strikethrough", VT_ATTR_STRIKE },
	};
	char word[64];
	const char *p = s;
	size_t n, i;
	int rc = 0, found;
	uint32_t col;

	while ( *p != '\0' )
	{
		while ( *p == ',' || *p == ' ' )
		{
			p++;
		}
		n = strcspn( p, ", " );
		if ( n == 0 )
		{
			break;
		}
		if ( n >= sizeof word )
		{
			n = sizeof word - 1;
		}
		memcpy( word, p, n );
		word[n] = '\0';
		p += strcspn( p, ", " );

		if ( strcmp( word, "default" ) == 0 || strcmp( word, "none" ) == 0 )
		{
			st->fg = VT_COLOR_DEFAULT;
			st->bg = VT_COLOR_DEFAULT;
			st->attr = 0;
			continue;
		}
		if ( util_has_prefix( word, "fg=" ) )
		{
			if ( fmt_colour_parse( word + 3, &col ) == 0 )
			{
				st->fg = col;
			}
			else
			{
				rc = -1;
			}
			continue;
		}
		if ( util_has_prefix( word, "bg=" ) )
		{
			if ( fmt_colour_parse( word + 3, &col ) == 0 )
			{
				st->bg = col;
			}
			else
			{
				rc = -1;
			}
			continue;
		}
		if ( util_has_prefix( word, "fill=" ) )
		{
			if ( fmt_colour_parse( word + 5, &col ) == 0 )
			{
				st->fill = 1;
				st->fill_bg = col;
			}
			continue;
		}
		if ( util_has_prefix( word, "align=" ) )
		{
			if ( strcmp( word + 6, "left" ) == 0 )
			{
				st->align = FMT_ALIGN_LEFT;
			}
			else if ( strcmp( word + 6, "centre" ) == 0 || strcmp( word + 6, "center" ) == 0 )
			{
				st->align = FMT_ALIGN_CENTRE;
			}
			else if ( strcmp( word + 6, "right" ) == 0 )
			{
				st->align = FMT_ALIGN_RIGHT;
			}
			else
			{
				st->align = FMT_ALIGN_NONE;
			}
			continue;
		}
		// Layout-only keywords from tmux status formats; nothing to do.
		if ( util_has_prefix( word, "list" ) || util_has_prefix( word, "range" )
		  || strcmp( word, "norange" ) == 0 || strcmp( word, "push-default" ) == 0
		  || strcmp( word, "pop-default" ) == 0 || util_has_prefix( word, "acs" ) )
		{
			continue;
		}
		found = 0;
		for ( i = 0; i < UTIL_ARRAY_LEN( attrs ); i++ )
		{
			if ( strcmp( word, attrs[i].name ) == 0 )
			{
				st->attr = (uint16_t)( st->attr | attrs[i].attr );
				found = 1;
			}
			else if ( util_has_prefix( word, "no" ) && strcmp( word + 2, attrs[i].name ) == 0 )
			{
				st->attr = (uint16_t)( st->attr & ~attrs[i].attr );
				found = 1;
			}
		}
		if ( !found )
		{
			rc = -1;
		}
	}
	return rc;
}

void fmt_style_option( const char *option, fmt_style *st )
{
	fmt_style_default( st );
	fmt_style_parse( opt_str( option ), st );
}

char *fmt_expand( const char *fmt, const fmt_ctx *ctx, int with_time )
{
	util_buf tmp, out;
	const char *src = fmt;

	util_buf_init( &tmp );
	util_buf_init( &out );
	if ( with_time )
	{
		fmt_strftime( fmt, &tmp );
		src = tmp.data != NULL ? tmp.data : "";
	}
	fmt_expand_into( src, strlen( src ), ctx, &out, 0 );
	util_buf_free( &tmp );
	return util_buf_detach( &out );
}

void fmt_ctx_fill( fmt_ctx *ctx, wt_client *c, wt_session *s, wt_window *w, wt_pane *p )
{
	ctx->c = c;
	if ( s == NULL && c != NULL )
	{
		s = c->sess;
	}
	if ( w == NULL && s != NULL )
	{
		w = s->cur;
	}
	if ( p == NULL && w != NULL )
	{
		p = w->active;
	}
	ctx->s = s;
	ctx->w = w;
	ctx->p = p;
	ctx->status = 0;
}

void fmt_window_flags( const wt_window *w, char *out, size_t size )
{
	char tmp[8];
	int n = 0;

	if ( w->sess != NULL && w->sess->cur == w )
	{
		tmp[n++] = '*';
	}
	if ( w->sess != NULL && w->sess->last == w )
	{
		tmp[n++] = '-';
	}
	if ( w->flags & WT_WINF_ACTIVITY )
	{
		tmp[n++] = '#';
	}
	if ( w->flags & WT_WINF_BELL )
	{
		tmp[n++] = '!';
	}
	if ( w->zoomed != NULL )
	{
		tmp[n++] = 'Z';
	}
	tmp[n] = '\0';
	util_strlcpy( out, tmp, size );
}
