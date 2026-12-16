//  Description:
//
//		save.c -- save and restore sessions: windows, layouts, and each
//		pane's shell profile and working directory.
//
//		The file is plain text in the command syntax (so cmd_parse() reads
//		it back and quoting is handled in one place), one record per line:
//
//		  session  <name> <start-dir> [<flags>]
//		  window   <index> <name> <layout> <flags>
//		  pane     <profile> <cwd> <flags> [<command> [<resume>]]
//
//		Session flags: l = the session used last, which a plain "wtmux"
//		goes back to first after a restore; o = it had a window when the
//		windows were closed, so a plain "wtmux" opens it again.  A save with
//		no o anywhere (wtmux 1.1 wrote only l) reopens just the l session.
//		(wtmux 1.1 and older ignore flags they do not know.)
//		Window flags: a = current window, r = automatic-rename, z = zoomed.
//		Pane flags:   a = active pane.
//		<command> is what the pane was started with ('' for a plain shell).
//		<resume> is a program from restore-programs (ssh) that was running in
//		the shell, already quoted for that shell; restoring types it in once
//		the prompt is up, so ending it leaves the user at the shell again.
//		Layouts are tmux layout strings; their pane ids are ignored and panes
//		are assigned in the order of the pane lines, which is layout order.
//
//		Writes go to a temporary file that then replaces the old one, so a
//		crash mid-write never leaves a truncated save behind.  When the last
//		session ends the file is deleted: the user closed everything, so the
//		next start should be a fresh one.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmd.h"
#include "options.h"
#include "shells.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

typedef struct
{
	char *profile;
	char *cwd;
	char *flags;
	char *command;
	char *resume;
} save_pane;

typedef struct
{
	int        idx;
	char      *name;
	char      *layout;
	char      *flags;
	save_pane *panes;
	int        npanes;
} save_win;

typedef struct
{
	char     *name;
	char     *dir;
	int       last;  // the 'l' flag
	int       reopen;  // the 'o' flag
	save_win *wins;
	int       nwins;
} save_sess;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static int save_pane_index( const void *pane );
static void save_add_quoted( util_buf *b, const char *s );
static char *save_text( void );
static int save_write_file( const char *path, const char *text, char **err );
static void save_free( save_sess *ss, int n );
static wt_session *save_build( const save_sess *ss );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Pane id callback for lay_dump(): the position in its window.
  * @param  pane A wt_pane.
  * @retval Index from 0.
  */
static int save_pane_index( const void *pane )
{
	const wt_pane *p = pane;
	int i;

	for ( i = 0; i < p->win->npanes; i++ )
	{
		if ( p->win->panes[i] == p )
		{
			return i;
		}
	}
	return 0;
}

/**
  * @brief  Append a space and a quoted word.
  * @param  b Buffer.
  * @param  s Word.
  * @retval None.
  */
static void save_add_quoted( util_buf *b, const char *s )
{
	char *q = cmd_quote( s );

	util_buf_addc( b, ' ' );
	util_buf_adds( b, q );
	free( q );
}

/**
  * @brief  Describe all sessions in save-file form.
  * @retval Newly allocated text.
  */
static char *save_text( void )
{
	lay_cell *leaves[256];
	char layout[4096], cwd[WT_PATH_MAX], flags[8];
	const char *resume;
	wt_session *s, *last = srv_session_best();
	wt_window *w;
	wt_pane *p;
	util_buf b;
	int i, j, k, n, f;

	util_buf_init( &b );
	util_buf_adds( &b, "# wtmux saved sessions\n" );
	for ( i = 0; i < srv_state.nsessions; i++ )
	{
		s = srv_state.sessions[i];
		util_buf_adds( &b, "session" );
		save_add_quoted( &b, s->name );
		save_add_quoted( &b, s->start_dir );
		n = 0;
		if ( s == last )
		{
			flags[n++] = 'l';
		}
		if ( s->reopen )
		{
			flags[n++] = 'o';
		}
		flags[n] = '\0';
		save_add_quoted( &b, flags );
		util_buf_addc( &b, '\n' );
		for ( j = 0; j < s->nwins; j++ )
		{
			w = s->wins[j];
			if ( w->root == NULL || lay_dump( w->root, save_pane_index, layout, sizeof layout ) != 0 )
			{
				layout[0] = '\0';
			}
			f = 0;
			if ( w == s->cur )
			{
				flags[f++] = 'a';
			}
			if ( w->auto_rename )
			{
				flags[f++] = 'r';
			}
			if ( w->zoomed != NULL )
			{
				flags[f++] = 'z';
			}
			flags[f] = '\0';
			util_buf_addf( &b, "window %d", w->idx );
			save_add_quoted( &b, w->name );
			save_add_quoted( &b, layout );
			save_add_quoted( &b, flags );
			util_buf_addc( &b, '\n' );
			n = w->root != NULL ? lay_leaves( w->root, leaves, (int)UTIL_ARRAY_LEN( leaves ) ) : 0;
			for ( k = 0; k < n; k++ )
			{
				p = leaves[k]->pane;
				srv_pane_cwd( p, cwd, sizeof cwd );
				// A program may be tracked only to be ended (disconnect-programs);
				// only restore-programs are typed in again.
				resume = srv_resume_in( p->resume, "restore-programs" ) ? p->resume : NULL;
				util_buf_adds( &b, "pane" );
				save_add_quoted( &b, p->profile );
				save_add_quoted( &b, cwd );
				save_add_quoted( &b, p == w->active ? "a" : "" );
				if ( p->command != NULL || resume != NULL )
				{
					save_add_quoted( &b, p->command != NULL ? p->command : "" );
				}
				if ( resume != NULL )
				{
					save_add_quoted( &b, resume );
				}
				util_buf_addc( &b, '\n' );
			}
		}
	}
	return util_buf_detach( &b );
}

/**
  * @brief  Write text to a file atomically (temporary file, then rename).
  * @param  path Destination.
  * @param  text Contents.
  * @param  err Receives a newly allocated message on failure.
  * @retval 0 on success, -1 on failure.
  */
static int save_write_file( const char *path, const char *text, char **err )
{
	char *tmp = util_printf( "%s.tmp", path ), *dir, *slash;
	wchar_t *wtmp, *wpath, *wdir;
	FILE *f;
	size_t len = strlen( text );
	int rc = 0;

	// Create the directory (one level, e.g. %USERPROFILE%\.wtmux) if missing.
	dir = util_strdup( path );
	slash = strrchr( dir, '\\' );
	if ( slash == NULL )
	{
		slash = strrchr( dir, '/' );
	}
	if ( slash != NULL )
	{
		*slash = '\0';
		wdir = util_to_wide( dir );
		CreateDirectoryW( wdir, NULL );
		free( wdir );
	}
	free( dir );

	wtmp = util_to_wide( tmp );
	wpath = util_to_wide( path );
	f = _wfopen( wtmp, L"wb" );
	if ( f == NULL || fwrite( text, 1, len, f ) != len )
	{
		*err = util_printf( "cannot write %s", tmp );
		rc = -1;
	}
	if ( f != NULL && fclose( f ) != 0 && rc == 0 )
	{
		*err = util_printf( "cannot write %s", tmp );
		rc = -1;
	}
	if ( rc == 0 && !MoveFileExW( wtmp, wpath, MOVEFILE_REPLACE_EXISTING ) )
	{
		*err = util_printf( "cannot replace %s", path );
		rc = -1;
	}
	if ( rc != 0 )
	{
		DeleteFileW( wtmp );
	}
	free( wtmp );
	free( wpath );
	free( tmp );
	return rc;
}

/**
  * @brief  Free parsed save records.
  * @param  ss Sessions.
  * @param  n Count.
  * @retval None.
  */
static void save_free( save_sess *ss, int n )
{
	int i, j, k;

	for ( i = 0; i < n; i++ )
	{
		for ( j = 0; j < ss[i].nwins; j++ )
		{
			save_win *w = &ss[i].wins[j];

			for ( k = 0; k < w->npanes; k++ )
			{
				free( w->panes[k].profile );
				free( w->panes[k].cwd );
				free( w->panes[k].flags );
				free( w->panes[k].command );
				free( w->panes[k].resume );
			}
			free( w->panes );
			free( w->name );
			free( w->layout );
			free( w->flags );
		}
		free( ss[i].wins );
		free( ss[i].name );
		free( ss[i].dir );
	}
	free( ss );
}

/**
  * @brief  Create one session from its records and start its panes.
  * @param  ss Session record.
  * @retval The new session, or NULL if it had no usable windows.
  */
static wt_session *save_build( const save_sess *ss )
{
	wt_session *s;
	wt_window *w, *cur = NULL;
	wt_pane **panes, *active;
	lay_cell *root;
	char *err;
	int sx = 80, sy = 24, i, k, n;

	for ( i = 0; i < ss->nwins; i++ )
	{
		if ( ss->wins[i].npanes > 0 && sscanf( ss->wins[i].layout, "%*4x,%dx%d", &sx, &sy ) == 2 )
		{
			break;
		}
	}
	if ( sx < 1 || sy < 1 )
	{
		sx = 80;
		sy = 24;
	}
	s = srv_session_create( ss->name, ss->dir, sx, sy );
	for ( i = 0; i < ss->nwins; i++ )
	{
		const save_win *sw = &ss->wins[i];

		if ( sw->npanes == 0 )
		{
			continue;
		}
		w = srv_window_create( s, sw->idx );
		if ( w == NULL )
		{
			w = srv_window_create( s, -1 );
		}
		util_strlcpy( w->name, sw->name, sizeof w->name );
		w->auto_rename = strchr( sw->flags, 'r' ) != NULL;
		n = sw->npanes;
		panes = util_malloc( (size_t)n * sizeof *panes );
		active = NULL;
		for ( k = 0; k < n; k++ )
		{
			panes[k] = srv_pane_alloc( w, sw->panes[k].profile, sw->panes[k].command, sw->panes[k].cwd );
			if ( sw->panes[k].resume != NULL )
			{
				// Kept for the next save too, in case it fails to start now.
				panes[k]->resume = util_strdup( sw->panes[k].resume );
				panes[k]->resume_type = util_strdup( sw->panes[k].resume );
			}
			if ( strchr( sw->panes[k].flags, 'a' ) != NULL )
			{
				active = panes[k];
			}
		}
		w->panes = panes;
		w->npanes = n;
		w->active = active != NULL ? active : panes[0];
		if ( lay_parse( sw->layout, (void **)panes, n, &root ) != 0 )
		{
			root = lay_preset( LAY_TILED, (void **)panes, n, s->sx, s->sy,
			                   opt_num( "main-pane-width" ), opt_num( "main-pane-height" ) );
		}
		w->root = root;
		lay_resize_root( w->root, s->sx, s->sy );
		srv_window_layout_changed( w );
		for ( k = 0; k < n; k++ )
		{
			err = NULL;
			if ( srv_pane_start( panes[k], &err ) != 0 )
			{
				// Keep the layout: show why the pane is empty; respawn-pane retries.
				const char *msg = err != NULL ? err : "cannot start shell";

				panes[k]->dead = 1;
				vt_write( panes[k]->term, "\x1b[1m", 4 );
				vt_write( panes[k]->term, msg, strlen( msg ) );
				vt_write( panes[k]->term, "\x1b[m\r\n", 5 );
				srv_log( "restore: %s", msg );
			}
			free( err );
		}
		if ( strchr( sw->flags, 'z' ) != NULL && n > 1 )
		{
			w->zoomed = w->active;
			srv_window_layout_changed( w );
		}
		if ( strchr( sw->flags, 'a' ) != NULL || cur == NULL )
		{
			cur = w;
		}
	}
	if ( s->nwins == 0 )
	{
		srv_session_destroy( s );
		return NULL;
	}
	srv_session_select( s, cur );
	s->last = NULL;
	return s;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void save_path( char *out, size_t size )
{
	const char *opt = opt_str( "save-file" );
	char *p;

	if ( opt[0] != '\0' )
	{
		util_strlcpy( out, opt, size );
		return;
	}
	p = util_printf( "%s\\sessions.wtmux", srv_state.home );
	util_strlcpy( out, p, size );
	free( p );
}

int save_sessions( const char *path, int force, char **err )
{
	char file[WT_PATH_MAX], *text;
	wchar_t *w;

	if ( srv_state.ending && !force )
	{
		return 0;
	}
	if ( path == NULL )
	{
		save_path( file, sizeof file );
		path = file;
	}
	if ( srv_state.nsessions == 0 )
	{
		// Everything was closed on purpose: the next start begins afresh.
		w = util_to_wide( path );
		DeleteFileW( w );
		free( w );
		free( srv_state.last_saved );
		srv_state.last_saved = NULL;
		return 0;
	}
	text = save_text();
	if ( !force && srv_state.last_saved != NULL && strcmp( text, srv_state.last_saved ) == 0 )
	{
		free( text );
		return 0;
	}
	if ( save_write_file( path, text, err ) != 0 )
	{
		free( text );
		return -1;
	}
	free( srv_state.last_saved );
	srv_state.last_saved = text;
	return 0;
}

int save_restore( const char *path, wt_session **first, char **err )
{
	char file[WT_PATH_MAX], buf[4096], *errp = NULL;
	wchar_t *wp;
	FILE *f;
	util_buf text;
	cmd_list l;
	save_sess *ss = NULL, *cs = NULL;
	save_win *cw = NULL;
	wt_session *s, *show = NULL;
	size_t n;
	int nss = 0, i, count = 0, flagged = 0;
	cmd_args *a;

	if ( first != NULL )
	{
		*first = NULL;
	}
	if ( path == NULL )
	{
		save_path( file, sizeof file );
		path = file;
	}
	wp = util_to_wide( path );
	f = _wfopen( wp, L"rb" );
	free( wp );
	if ( f == NULL )
	{
		*err = util_printf( "no saved sessions (%s)", path );
		return -1;
	}
	util_buf_init( &text );
	while ( ( n = fread( buf, 1, sizeof buf, f ) ) > 0 )
	{
		util_buf_add( &text, buf, n );
	}
	fclose( f );
	if ( cmd_parse( text.data != NULL ? text.data : "", &l, &errp ) != 0 )
	{
		*err = util_printf( "%s: %s", path, errp );
		free( errp );
		util_buf_free( &text );
		return -1;
	}
	util_buf_free( &text );

	for ( i = 0; i < l.n; i++ )
	{
		a = &l.cmds[i];
		if ( strcmp( a->argv[0], "session" ) == 0 && a->argc >= 2 )
		{
			ss = util_realloc( ss, (size_t)( nss + 1 ) * sizeof *ss );
			cs = &ss[nss++];
			memset( cs, 0, sizeof *cs );
			cs->name = util_strdup( a->argv[1] );
			cs->dir = util_strdup( a->argc >= 3 ? a->argv[2] : "" );
			cs->last = a->argc >= 4 && strchr( a->argv[3], 'l' ) != NULL;
			cs->reopen = a->argc >= 4 && strchr( a->argv[3], 'o' ) != NULL;
			flagged |= cs->reopen;
			cw = NULL;
		}
		else if ( strcmp( a->argv[0], "window" ) == 0 && a->argc >= 4 && cs != NULL )
		{
			cs->wins = util_realloc( cs->wins, (size_t)( cs->nwins + 1 ) * sizeof *cs->wins );
			cw = &cs->wins[cs->nwins++];
			memset( cw, 0, sizeof *cw );
			cw->idx = atoi( a->argv[1] );
			cw->name = util_strdup( a->argv[2] );
			cw->layout = util_strdup( a->argv[3] );
			cw->flags = util_strdup( a->argc >= 5 ? a->argv[4] : "" );
		}
		else if ( strcmp( a->argv[0], "pane" ) == 0 && a->argc >= 3 && cw != NULL )
		{
			save_pane *sp;

			cw->panes = util_realloc( cw->panes, (size_t)( cw->npanes + 1 ) * sizeof *cw->panes );
			sp = &cw->panes[cw->npanes++];
			sp->profile = util_strdup( a->argv[1] );
			sp->cwd = util_strdup( a->argv[2] );
			sp->flags = util_strdup( a->argc >= 4 ? a->argv[3] : "" );
			sp->command = a->argc >= 5 ? util_strdup( a->argv[4] ) : NULL;
			sp->resume = a->argc >= 6 && a->argv[5][0] != '\0' ? util_strdup( a->argv[5] ) : NULL;
		}
	}
	cmd_list_free( &l );

	for ( i = 0; i < nss; i++ )
	{
		if ( srv_session_find( ss[i].name ) != NULL )
		{
			continue;  // already running (restore-session twice, or a clash)
		}
		s = save_build( &ss[i] );
		if ( s != NULL )
		{
			count++;
			s->reopen = ss[i].reopen;
			if ( show == NULL || ss[i].last )
			{
				show = s;
			}
		}
	}
	if ( show != NULL )
	{
		// Most recent, so a plain "wtmux" goes back to it and the others
		// keep their saved order behind it.
		show->active_seq = ++srv_state.seq;
		if ( !flagged )
		{
			show->reopen = 1;  // an older save: it only knew this one
		}
	}
	if ( first != NULL )
	{
		*first = show;
	}
	save_free( ss, nss );
	// Do not let the next auto-save think nothing changed.
	free( srv_state.last_saved );
	srv_state.last_saved = NULL;
	return count;
}
