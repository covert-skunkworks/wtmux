//  Description:
//
//		options.h -- the option table behind set-option / show-options.
//
//		tmux keeps server, session, window and pane options in separate
//		inheriting scopes.  wtmux keeps a single global scope: every option
//		set with -g, -s, -w or none at all lands in the same table.  That
//		covers the way nearly all configurations use options while keeping
//		lookups trivial; the scope flags are accepted so tmux.conf lines work
//		unchanged.
//
//		Values are stored as strings and converted on use.  Names starting
//		with '@' are user options (as used by tmux plugins) and accept any
//		value.
//

#ifndef OPTIONS_H
#define OPTIONS_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include "util.h"

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define OPT_SET_APPEND  0x01  // set -a: append to a string option
#define OPT_SET_UNSET   0x02  // set -u: back to the default

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Load the defaults.  Must be called once before anything else.
  * @retval None.
  */
void opt_init( void );

/**
  * @brief  Set an option.
  *
  * A flag option given no value toggles.  Unique prefixes of option names
  * are not accepted (tmux does not accept them either).
  *
  * @param  name Option name.
  * @param  value New value, may be NULL for a flag toggle or with OPT_SET_UNSET.
  * @param  flags OPT_SET_* bits.
  * @param  err Receives a newly allocated error message on failure.
  * @retval 0 on success, -1 unknown option, -2 invalid value.
  */
int opt_set( const char *name, const char *value, int flags, char **err );

/**
  * @brief  Get an option's value as a string.
  * @param  name Option name.
  * @retval The value (owned by the table), or "" if the option is unknown.
  */
const char *opt_str( const char *name );

/**
  * @brief  Get a numeric option.
  * @param  name Option name.
  * @retval The value, or 0 if unknown.
  */
int opt_num( const char *name );

/**
  * @brief  Get a flag option.
  * @param  name Option name.
  * @retval 1 if on, 0 if off or unknown.
  */
int opt_flag( const char *name );

/**
  * @brief  Check whether an option exists.
  * @param  name Option name.
  * @retval 1 if it exists.
  */
int opt_exists( const char *name );

/**
  * @brief  Append "name value" lines for show-options.
  * @param  out Buffer.
  * @param  name One option, or NULL for all.
  * @param  value_only Non-zero to print only the value (show -v).
  * @retval 0 on success, -1 if name is unknown.
  */
int opt_show( util_buf *out, const char *name, int value_only );

/**
  * @brief  Report whether an option's value changes the screen layout or
  *         look, so the server knows to redraw / resize after set-option.
  * @param  name Option name.
  * @retval 1 for status, status-position and similar, 0 otherwise.
  */
int opt_affects_layout( const char *name );

#endif  // OPTIONS_H
