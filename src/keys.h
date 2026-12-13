//  Description:
//
//		keys.h -- key codes, key names, key tables and key encoding.
//
//		A key is a 32-bit value: the low 21 bits hold either a Unicode code
//		point or one of the KEY_* special keys (placed just above the
//		Unicode range), and the bits above hold modifiers.
//
//		Control combinations are stored as the lower-case letter plus
//		KEY_CTRL ("C-b" is 'b' | KEY_CTRL), except the three that terminals
//		cannot tell apart from plain keys: C-m is Enter ('\r'), C-i is Tab
//		('\t') and C-[ is Escape (0x1b).  key_parse() and
//		key_from_console() both produce this canonical form, so a binding
//		matches however the key was typed.
//
//		Bindings are stored as command text and parsed when they run, which
//		keeps this module independent of the command parser.
//

#ifndef KEYS_H
#define KEYS_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stddef.h>
#include <stdint.h>

#include "util.h"

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define KEY_NONE       0xFFFFFFFFu
#define KEY_BASE_MASK  0x001FFFFFu
#define KEY_META       0x01000000u
#define KEY_CTRL       0x02000000u
#define KEY_SHIFT      0x04000000u
#define KEY_MOD_MASK   ( KEY_META | KEY_CTRL | KEY_SHIFT )

#define KEY_SPECIAL    0x00110000u
#define KEY_F1         ( KEY_SPECIAL + 0 )   // F1 .. F12 are consecutive
#define KEY_F12        ( KEY_SPECIAL + 11 )
#define KEY_UP         ( KEY_SPECIAL + 20 )
#define KEY_DOWN       ( KEY_SPECIAL + 21 )
#define KEY_LEFT       ( KEY_SPECIAL + 22 )
#define KEY_RIGHT      ( KEY_SPECIAL + 23 )
#define KEY_HOME       ( KEY_SPECIAL + 24 )
#define KEY_END        ( KEY_SPECIAL + 25 )
#define KEY_IC         ( KEY_SPECIAL + 26 )
#define KEY_DC         ( KEY_SPECIAL + 27 )
#define KEY_PPAGE      ( KEY_SPECIAL + 28 )
#define KEY_NPAGE      ( KEY_SPECIAL + 29 )
#define KEY_BTAB       ( KEY_SPECIAL + 30 )
#define KEY_BSPACE     ( KEY_SPECIAL + 31 )

#define KEY_ENTER      0x0Du
#define KEY_TAB        0x09u
#define KEY_ESCAPE     0x1Bu

// Windows console control-key state bits (dwControlKeyState).
#define KEY_CS_RIGHT_ALT   0x0001u
#define KEY_CS_LEFT_ALT    0x0002u
#define KEY_CS_RIGHT_CTRL  0x0004u
#define KEY_CS_LEFT_CTRL   0x0008u
#define KEY_CS_SHIFT       0x0010u
#define KEY_CS_ENHANCED    0x0100u

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

typedef uint32_t key_code;

/** One binding in a key table. */
typedef struct
{
	key_code  key;
	char     *cmd;     // command text, parsed when the binding runs
	char     *note;    // description for list-keys -N, may be NULL
	int       repeat;  // bind -r: further keys need no prefix for repeat-time
} key_binding;

/** A named key table ("root", "prefix", "copy-mode", "copy-mode-vi", ...). */
typedef struct
{
	char        *name;
	key_binding *b;
	int          n;
} key_table;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Parse a key name such as "C-b", "M-Up", "F5", "Space" or "%".
  * @param  s Key name.
  * @retval The key, or KEY_NONE if the name is not valid.
  */
key_code key_parse( const char *s );

/**
  * @brief  Write the canonical name of a key.
  * @param  key Key.
  * @param  out Output buffer.
  * @param  size Size of out (32 bytes is always enough).
  * @retval None.
  */
void key_name( key_code key, char *out, size_t size );

/**
  * @brief  Translate a Windows console key-down event into a key.
  *
  * AltGr (reported by Windows as Left-Ctrl + Right-Alt) together with a
  * printable character yields the plain character, so European layouts can
  * type '@', '{', '[' and the like.
  *
  * @param  vk Virtual key code.
  * @param  ch Character produced (surrogate pairs already combined), 0 if none.
  * @param  state dwControlKeyState.
  * @retval The key, or KEY_NONE for keys that produce nothing on their own
  *         (Shift, Ctrl, Alt, Caps Lock, ...).
  */
key_code key_from_console( uint16_t vk, uint32_t ch, uint32_t state );

/**
  * @brief  Append the bytes a terminal would send for a key.
  * @param  key Key.
  * @param  app_cursor Non-zero if the pane enabled application cursor keys (DECCKM).
  * @param  out Buffer to append to.
  * @retval 0 on success, -1 if the key has no encoding.
  */
int key_encode( key_code key, int app_cursor, util_buf *out );

/**
  * @brief  Find a key table, optionally creating it.
  * @param  name Table name.
  * @param  create Non-zero to create a missing table.
  * @retval The table, or NULL if missing and not created.
  */
key_table *key_table_get( const char *name, int create );

/**
  * @brief  List all key tables.
  * @param  n Receives the number of tables.
  * @retval Array of tables (owned by this module).
  */
key_table **key_tables( int *n );

/**
  * @brief  Add or replace a binding.
  * @param  table Table name (created if needed).
  * @param  key Key.
  * @param  cmd Command text.
  * @param  repeat Non-zero for a repeatable binding.
  * @param  note Description, may be NULL.
  * @retval None.
  */
void key_bind( const char *table, key_code key, const char *cmd, int repeat, const char *note );

/**
  * @brief  Remove a binding.
  * @param  table Table name.
  * @param  key Key.
  * @retval 0 if removed, -1 if there was no such binding.
  */
int key_unbind( const char *table, key_code key );

/**
  * @brief  Remove every binding of a table.
  * @param  table Table name.
  * @retval None.
  */
void key_unbind_all( const char *table );

/**
  * @brief  Look a key up in a table.
  * @param  table Table name.
  * @param  key Key.
  * @retval The binding, or NULL.
  */
const key_binding *key_lookup( const char *table, key_code key );

/**
  * @brief  Install tmux's default bindings for the prefix, root and copy-mode tables.
  * @retval None.
  */
void key_default_bindings( void );

#endif  // KEYS_H
