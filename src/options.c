//  Description:
//
//		options.c -- the option table behind set-option / show-options.
//
//		Defaults follow tmux 3.4 except where Windows usage argues
//		otherwise: mouse is on (the console's own selection is disabled
//		while wtmux runs, so without it there would be no mouse selection at
//		all).  Options marked "wtmux" below do not exist in tmux.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "keys.h"
#include "options.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define OPT_STR     0
#define OPT_NUM     1
#define OPT_FLAG    2
#define OPT_CHOICE  3
#define OPT_KEY     4

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

typedef struct
{
	const char *name;
	int         type;
	const char *def;
	const char *choices;  // "a|b|c" for OPT_CHOICE
	int         min, max; // OPT_NUM range
	char       *value;
} opt_entry;

typedef struct
{
	char *name;
	char *value;
} opt_user;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static opt_entry opt_table[] =
{
	{ "prefix", OPT_KEY, "C-b", NULL, 0, 0, NULL },
	{ "prefix2", OPT_KEY, "None", NULL, 0, 0, NULL },
	{ "base-index", OPT_NUM, "0", NULL, 0, 10000, NULL },  // window indexes count up from it
	{ "pane-base-index", OPT_NUM, "0", NULL, 0, 1, NULL },
	{ "mouse", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "mode-keys", OPT_CHOICE, "emacs", "emacs|vi", 0, 0, NULL },
	{ "status-keys", OPT_CHOICE, "emacs", "emacs|vi", 0, 0, NULL },
	{ "status", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "status-position", OPT_CHOICE, "bottom", "top|bottom", 0, 0, NULL },
	{ "status-interval", OPT_NUM, "15", NULL, 0, INT_MAX, NULL },
	{ "status-justify", OPT_CHOICE, "left", "left|centre|right|absolute-centre", 0, 0, NULL },
	{ "status-style", OPT_STR, "bg=green,fg=black", NULL, 0, 0, NULL },
	{ "status-left", OPT_STR, "[#{session_name}] ", NULL, 0, 0, NULL },
	{ "status-left-length", OPT_NUM, "10", NULL, 0, SHRT_MAX, NULL },
	{ "status-left-style", OPT_STR, "default", NULL, 0, 0, NULL },
	{ "status-right", OPT_STR, " \"#{=21:pane_title}\" %H:%M %d-%b-%y", NULL, 0, 0, NULL },
	{ "status-right-length", OPT_NUM, "40", NULL, 0, SHRT_MAX, NULL },
	{ "status-right-style", OPT_STR, "default", NULL, 0, 0, NULL },
	{ "window-status-format", OPT_STR, "#I:#W#{?window_flags,#{window_flags}, }", NULL, 0, 0, NULL },
	{ "window-status-current-format", OPT_STR, "#I:#W#{?window_flags,#{window_flags}, }", NULL, 0, 0, NULL },
	{ "window-status-style", OPT_STR, "default", NULL, 0, 0, NULL },
	{ "window-status-current-style", OPT_STR, "default", NULL, 0, 0, NULL },
	{ "window-status-last-style", OPT_STR, "default", NULL, 0, 0, NULL },
	{ "window-status-activity-style", OPT_STR, "reverse", NULL, 0, 0, NULL },
	{ "window-status-bell-style", OPT_STR, "reverse", NULL, 0, 0, NULL },
	{ "window-status-separator", OPT_STR, " ", NULL, 0, 0, NULL },
	{ "message-style", OPT_STR, "bg=yellow,fg=black", NULL, 0, 0, NULL },
	{ "message-command-style", OPT_STR, "bg=black,fg=yellow", NULL, 0, 0, NULL },
	{ "mode-style", OPT_STR, "bg=yellow,fg=black", NULL, 0, 0, NULL },
	{ "menu-style", OPT_STR, "default", NULL, 0, 0, NULL },
	{ "menu-selected-style", OPT_STR, "bg=yellow,fg=black", NULL, 0, 0, NULL },
	{ "menu-border-style", OPT_STR, "default", NULL, 0, 0, NULL },
	{ "pane-border-style", OPT_STR, "default", NULL, 0, 0, NULL },
	{ "pane-active-border-style", OPT_STR, "fg=green", NULL, 0, 0, NULL },
	{ "display-time", OPT_NUM, "750", NULL, 0, INT_MAX, NULL },
	{ "display-panes-time", OPT_NUM, "1000", NULL, 1, INT_MAX, NULL },
	{ "display-panes-colour", OPT_STR, "blue", NULL, 0, 0, NULL },
	{ "display-panes-active-colour", OPT_STR, "red", NULL, 0, 0, NULL },
	{ "clock-mode-colour", OPT_STR, "blue", NULL, 0, 0, NULL },
	{ "clock-mode-style", OPT_CHOICE, "24", "12|24", 0, 0, NULL },
	{ "history-limit", OPT_NUM, "2000", NULL, 0, 1000000, NULL },  // per pane, allocated up front
	{ "repeat-time", OPT_NUM, "500", NULL, 0, SHRT_MAX, NULL },
	{ "escape-time", OPT_NUM, "500", NULL, 0, INT_MAX, NULL },
	{ "renumber-windows", OPT_FLAG, "off", NULL, 0, 0, NULL },
	{ "automatic-rename", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "allow-rename", OPT_FLAG, "off", NULL, 0, 0, NULL },
	// "external" as in tmux: copying sets the clipboard, but programs in panes
	// (OSC 52) cannot; "on" lets a remote host or a printed file replace it.
	{ "set-clipboard", OPT_CHOICE, "external", "off|external|on", 0, 0, NULL },
	{ "set-titles", OPT_FLAG, "off", NULL, 0, 0, NULL },
	{ "set-titles-string", OPT_STR, "#S:#I:#W - \"#T\"", NULL, 0, 0, NULL },
	{ "main-pane-width", OPT_NUM, "80", NULL, 1, INT_MAX, NULL },
	{ "main-pane-height", OPT_NUM, "24", NULL, 1, INT_MAX, NULL },
	{ "monitor-activity", OPT_FLAG, "off", NULL, 0, 0, NULL },
	{ "monitor-bell", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "bell-action", OPT_CHOICE, "any", "any|none|current|other", 0, 0, NULL },
	{ "visual-activity", OPT_FLAG, "off", NULL, 0, 0, NULL },
	{ "visual-bell", OPT_FLAG, "off", NULL, 0, 0, NULL },
	{ "remain-on-exit", OPT_FLAG, "off", NULL, 0, 0, NULL },
	{ "detach-on-destroy", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "destroy-unattached", OPT_FLAG, "off", NULL, 0, 0, NULL },
	{ "exit-empty", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "focus-events", OPT_FLAG, "off", NULL, 0, 0, NULL },
	{ "word-separators", OPT_STR, "!\"#$%&'()*+,-./:;<=>?@[\\]^`{|}~", NULL, 0, 0, NULL },
	{ "wrap-search", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "buffer-limit", OPT_NUM, "50", NULL, 1, INT_MAX, NULL },
	{ "message-limit", OPT_NUM, "1000", NULL, 0, INT_MAX, NULL },
	{ "default-size", OPT_STR, "80x24", NULL, 0, 0, NULL },
	{ "default-terminal", OPT_STR, "xterm-256color", NULL, 0, 0, NULL },
	{ "default-command", OPT_STR, "", NULL, 0, 0, NULL },
	{ "default-shell", OPT_STR, "", NULL, 0, 0, NULL },
	// wtmux
	{ "default-profile", OPT_STR, "", NULL, 0, 0, NULL },
	{ "shell-chooser", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "new-pane-path", OPT_CHOICE, "current", "current|session|home", 0, 0, NULL },
	{ "auto-save-interval", OPT_NUM, "30", NULL, 0, INT_MAX, NULL },
	{ "auto-restore", OPT_FLAG, "on", NULL, 0, 0, NULL },
	// The first wtmux window opens the others that were open last time.
	{ "reopen-windows", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "save-file", OPT_STR, "", NULL, 0, 0, NULL },
	{ "paste-from-clipboard", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "paste-confirm", OPT_FLAG, "off", NULL, 0, 0, NULL },
	// enter: a mouse selection stays until Enter (or the right button)
	// copies it, as in the Windows console; release: copied at once (tmux).
	{ "mouse-copy", OPT_CHOICE, "enter", "enter|release", 0, 0, NULL },
	{ "mouse-right-click", OPT_CHOICE, "paste", "paste|menu|none", 0, 0, NULL },
	{ "powershell-cwd-hook", OPT_FLAG, "on", NULL, 0, 0, NULL },
	{ "restore-programs", OPT_STR, "ssh", NULL, 0, 0, NULL },
	// Ended while no wtmux window is open, so a login is never left open
	// unattended; typed in again (if in restore-programs) when one is.
	{ "disconnect-programs", OPT_STR, "ssh", NULL, 0, 0, NULL },
};

static opt_user *opt_users;
static int       opt_nusers;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static opt_entry *opt_find( const char *name );
static int opt_check( const opt_entry *o, const char *value, char **canon, char **err );
static int opt_set_user( const char *name, const char *value, int flags );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Find an option by exact name.
  * @param  name Option name.
  * @retval Entry, or NULL.
  */
static opt_entry *opt_find( const char *name )
{
	size_t i;

	for ( i = 0; i < UTIL_ARRAY_LEN( opt_table ); i++ )
	{
		if ( strcmp( opt_table[i].name, name ) == 0 )
		{
			return &opt_table[i];
		}
	}
	return NULL;
}

/**
  * @brief  Validate a value and convert it to its stored form.
  * @param  o Option.
  * @param  value Proposed value.
  * @param  canon Receives the newly allocated stored form.
  * @param  err Receives a newly allocated error message on failure.
  * @retval 0 if valid, -2 if not.
  */
static int opt_check( const opt_entry *o, const char *value, char **canon, char **err )
{
	const char *p, *bar;
	char *end;
	long v;

	switch ( o->type )
	{
		case OPT_NUM:
			v = strtol( value, &end, 10 );
			if ( *value == '\0' || *end != '\0' || v < o->min || v > o->max )
			{
				*err = util_printf( "value is invalid: %s", value );
				return -2;
			}
			*canon = util_printf( "%ld", v );
			return 0;

		case OPT_FLAG:
			if ( strcmp( value, "on" ) == 0 || strcmp( value, "1" ) == 0
			  || strcmp( value, "yes" ) == 0 )
			{
				*canon = util_strdup( "on" );
				return 0;
			}
			if ( strcmp( value, "off" ) == 0 || strcmp( value, "0" ) == 0
			  || strcmp( value, "no" ) == 0 )
			{
				*canon = util_strdup( "off" );
				return 0;
			}
			*err = util_printf( "bad value: %s", value );
			return -2;

		case OPT_CHOICE:
			for ( p = o->choices; p != NULL && *p != '\0'; p = bar != NULL ? bar + 1 : NULL )
			{
				bar = strchr( p, '|' );
				if ( ( bar != NULL && strlen( value ) == (size_t)( bar - p )
				       && strncmp( p, value, (size_t)( bar - p ) ) == 0 )
				  || ( bar == NULL && strcmp( p, value ) == 0 ) )
				{
					*canon = util_strdup( value );
					return 0;
				}
			}
			// tmux also spells "centre" as "center".
			if ( strcmp( value, "center" ) == 0 && strstr( o->choices, "centre" ) != NULL )
			{
				*canon = util_strdup( "centre" );
				return 0;
			}
			*err = util_printf( "unknown value: %s", value );
			return -2;

		case OPT_KEY:
			if ( util_strcasecmp( value, "None" ) != 0 && key_parse( value ) == KEY_NONE )
			{
				*err = util_printf( "bad key: %s", value );
				return -2;
			}
			*canon = util_strdup( value );
			return 0;

		default:
			*canon = util_strdup( value );
			return 0;
	}
}

/**
  * @brief  Set a user ("@name") option.
  * @param  name Option name including the '@'.
  * @param  value Value, may be NULL with OPT_SET_UNSET.
  * @param  flags OPT_SET_* bits.
  * @retval 0.
  */
static int opt_set_user( const char *name, const char *value, int flags )
{
	char *nv;
	int i;

	for ( i = 0; i < opt_nusers; i++ )
	{
		if ( strcmp( opt_users[i].name, name ) == 0 )
		{
			break;
		}
	}
	if ( flags & OPT_SET_UNSET )
	{
		if ( i < opt_nusers )
		{
			free( opt_users[i].name );
			free( opt_users[i].value );
			opt_users[i] = opt_users[--opt_nusers];
		}
		return 0;
	}
	if ( i == opt_nusers )
	{
		opt_users = util_realloc( opt_users, (size_t)( opt_nusers + 1 ) * sizeof *opt_users );
		opt_users[i].name = util_strdup( name );
		opt_users[i].value = util_strdup( "" );
		opt_nusers++;
	}
	if ( flags & OPT_SET_APPEND )
	{
		nv = util_printf( "%s%s", opt_users[i].value, value != NULL ? value : "" );
	}
	else
	{
		nv = util_strdup( value != NULL ? value : "" );
	}
	free( opt_users[i].value );
	opt_users[i].value = nv;
	return 0;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void opt_init( void )
{
	const char *ed;
	size_t i;

	for ( i = 0; i < UTIL_ARRAY_LEN( opt_table ); i++ )
	{
		free( opt_table[i].value );
		opt_table[i].value = util_strdup( opt_table[i].def );
	}
	// Like tmux: vi keys in copy mode if the user's editor is vi-like.
	ed = getenv( "VISUAL" );
	if ( ed == NULL || *ed == '\0' )
	{
		ed = getenv( "EDITOR" );
	}
	if ( ed != NULL && strstr( ed, "vi" ) != NULL )
	{
		opt_set( "mode-keys", "vi", 0, NULL );
		opt_set( "status-keys", "vi", 0, NULL );
	}
}

int opt_set( const char *name, const char *value, int flags, char **err )
{
	opt_entry *o;
	char *canon = NULL;
	char *dummy = NULL;
	int rc;

	if ( err == NULL )
	{
		err = &dummy;
	}
	if ( name[0] == '@' )
	{
		return opt_set_user( name, value, flags );
	}
	o = opt_find( name );
	if ( o == NULL )
	{
		*err = util_printf( "invalid option: %s", name );
		free( dummy );
		return -1;
	}
	if ( flags & OPT_SET_UNSET )
	{
		free( o->value );
		o->value = util_strdup( o->def );
		return 0;
	}
	if ( value == NULL )
	{
		if ( o->type != OPT_FLAG )
		{
			*err = util_printf( "no value for option: %s", name );
			free( dummy );
			return -2;
		}
		value = strcmp( o->value, "on" ) == 0 ? "off" : "on";
	}
	if ( ( flags & OPT_SET_APPEND ) && o->type == OPT_STR )
	{
		canon = util_printf( "%s%s", o->value, value );
	}
	else
	{
		rc = opt_check( o, value, &canon, err );
		if ( rc != 0 )
		{
			free( dummy );
			return rc;
		}
	}
	free( o->value );
	o->value = canon;
	return 0;
}

const char *opt_str( const char *name )
{
	opt_entry *o;
	int i;

	if ( name[0] == '@' )
	{
		for ( i = 0; i < opt_nusers; i++ )
		{
			if ( strcmp( opt_users[i].name, name ) == 0 )
			{
				return opt_users[i].value;
			}
		}
		return "";
	}
	o = opt_find( name );
	return o != NULL && o->value != NULL ? o->value : "";
}

int opt_num( const char *name )
{
	return atoi( opt_str( name ) );
}

int opt_flag( const char *name )
{
	return strcmp( opt_str( name ), "on" ) == 0;
}

int opt_exists( const char *name )
{
	return name[0] == '@' || opt_find( name ) != NULL;
}

int opt_show( util_buf *out, const char *name, int value_only )
{
	const char *v;
	size_t i;
	int j;

	if ( name != NULL )
	{
		if ( !opt_exists( name ) )
		{
			return -1;
		}
		v = opt_str( name );
		if ( value_only )
		{
			util_buf_addf( out, "%s\n", v );
		}
		else
		{
			util_buf_addf( out, "%s \"%s\"\n", name, v );
		}
		return 0;
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( opt_table ); i++ )
	{
		util_buf_addf( out, "%s \"%s\"\n", opt_table[i].name, opt_table[i].value );
	}
	for ( j = 0; j < opt_nusers; j++ )
	{
		util_buf_addf( out, "%s \"%s\"\n", opt_users[j].name, opt_users[j].value );
	}
	return 0;
}

int opt_affects_layout( const char *name )
{
	return strcmp( name, "status" ) == 0 || strcmp( name, "status-position" ) == 0
	    || strcmp( name, "history-limit" ) == 0 || strcmp( name, "main-pane-width" ) == 0
	    || strcmp( name, "main-pane-height" ) == 0;
}
