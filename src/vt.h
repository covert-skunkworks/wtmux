//  Description:
//
//		vt.h -- the terminal emulator behind every pane.
//
//		Each pane's child process runs behind a Windows pseudo console
//		(ConPTY), which turns everything the child does into an xterm-style
//		VT byte stream.  vt_write() parses that stream into a grid of cells
//		(the visible screen) plus a scrollback history, which the renderer
//		and copy mode then read directly.
//
//		Line addressing used by vt_get_line():
//
//		  index                          content
//		  0 .. hist_len-1                history, oldest first
//		  hist_len .. hist_len+rows-1    the visible screen, top first
//
//		While the alternate screen is active the history is hidden
//		(vt_history_size() returns 0), as in tmux: full-screen programs own
//		the whole display and their screens are not worth scrolling back to.
//
//		Colours are packed into a uint32_t: the top byte is the kind
//		(0 default, 1 palette index, 2 RGB) and the low 24 bits the value.
//

#ifndef VT_H
#define VT_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stddef.h>
#include <stdint.h>

#include "util.h"

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define VT_COLOR_DEFAULT          0u
#define VT_COLOR_IDX( n )         ( 0x01000000u | ( (uint32_t)( n ) & 0xFFu ) )
#define VT_COLOR_RGB( r, g, b )   ( 0x02000000u | ( ( (uint32_t)( r ) & 0xFFu ) << 16 ) \
                                    | ( ( (uint32_t)( g ) & 0xFFu ) << 8 ) | ( (uint32_t)( b ) & 0xFFu ) )
#define VT_COLOR_KIND( c )        ( ( c ) >> 24 )
#define VT_COLOR_VALUE( c )       ( ( c ) & 0xFFFFFFu )

#define VT_ATTR_BOLD       0x0001u
#define VT_ATTR_DIM        0x0002u
#define VT_ATTR_ITALIC     0x0004u
#define VT_ATTR_UNDERLINE  0x0008u
#define VT_ATTR_BLINK      0x0010u
#define VT_ATTR_REVERSE    0x0020u
#define VT_ATTR_HIDDEN     0x0040u
#define VT_ATTR_STRIKE     0x0080u
#define VT_ATTR_WIDE       0x0100u  // left half of a double-width character
#define VT_ATTR_TAIL       0x0200u  // right half of a double-width character, ch is 0

#define VT_MAX_PARAMS      32

// Mouse tracking modes reported by the child (vt_term.mouse_mode).
#define VT_MOUSE_NONE      0
#define VT_MOUSE_X10       9     // DECSET 9: press only
#define VT_MOUSE_NORMAL    1000  // press and release
#define VT_MOUSE_BUTTON    1002  // plus motion while a button is down
#define VT_MOUSE_ANY       1003  // plus all motion

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** One character cell. A blank cell has ch == ' '. */
typedef struct
{
	uint32_t ch;    // code point; 0 only in a VT_ATTR_TAIL cell
	uint32_t fg;    // VT_COLOR_*
	uint32_t bg;    // VT_COLOR_*
	uint16_t attr;  // VT_ATTR_*
	uint16_t pad;
} vt_cell;

/** One line of cells. */
typedef struct
{
	vt_cell *cells;
	int      ncells;   // number of valid cells; may differ from cols for history lines
	int      wrapped;  // 1 if the text continues on the next line (soft wrap)
} vt_line;

/** Saved cursor state (DECSC / DECRC and the 1048/1049 modes). */
typedef struct
{
	int     cx, cy;
	int     pending_wrap;
	int     origin;
	vt_cell pen;
	int     charset[2];
	int     gl;
} vt_saved;

/** A complete terminal emulator instance. */
typedef struct
{
	int       cols, rows;

	vt_line  *screen;        // the active screen: main_screen or alt_screen
	vt_line  *main_screen;   // rows lines
	vt_line  *alt_screen;    // rows lines
	int       alt_active;

	vt_line  *hist;          // ring buffer of hist_cap lines
	int       hist_cap;      // history-limit
	int       hist_len;      // lines currently stored
	int       hist_start;    // ring index of the oldest line
	uint64_t  hist_pushed;   // total lines ever pushed (lets copy mode keep its place)

	int       cx, cy;        // cursor, 0-based
	int       pending_wrap;  // DECAWM deferred wrap after writing the last column
	vt_cell   pen;           // current SGR state (ch unused)
	int       top, bottom;   // scroll region, inclusive, 0-based
	vt_saved  saved;         // DECSC slot for the main screen
	vt_saved  saved_alt;     // DECSC slot for the alternate screen

	int       mode_cursor_keys;    // DECCKM: arrows send ESC O x
	int       mode_keypad;         // DECKPAM application keypad
	int       mode_autowrap;       // DECAWM, default on
	int       mode_origin;         // DECOM
	int       mode_insert;         // IRM
	int       mode_newline;        // LNM: LF also does CR
	int       mode_cursor_visible; // DECTCEM, default on
	int       mode_reverse;        // DECSCNM reverse video
	int       mode_bracketed_paste;// 2004
	int       mode_focus;          // 1004
	int       mouse_mode;          // VT_MOUSE_*
	int       mouse_sgr;           // 1006 SGR mouse encoding
	int       cursor_style;        // DECSCUSR parameter, 0 = default

	uint8_t  *tabs;          // cols entries, 1 = tab stop
	int       charset[2];    // G0 / G1: 0 = ASCII, 1 = DEC special graphics
	int       gl;            // 0 = G0 shifted in, 1 = G1 (SO)

	// parser state, private to vt.c
	int       state;
	int       params[VT_MAX_PARAMS];
	int       nparams;
	int       param_started;
	char      inter[4];
	int       ninter;
	char      prefix;        // private marker '?', '>', '=' or '<', 0 if none
	util_buf  str;           // OSC / DCS payload being collected
	char      utf8[4];
	int       utf8_len;
	uint32_t  last_char;     // for REP

	char      title[256];    // OSC 0 / 2, UTF-8
	int       title_changed; // set when title changes; the owner clears it
	char      cwd[1024];     // OSC 7 or OSC 9;9 working directory, Windows form, "" if unknown
	util_buf  reply;         // bytes the emulator wants sent back to the child (DSR, DA, ...)
	util_buf  clip;          // OSC 52 clipboard text (decoded UTF-8) awaiting the owner
	int       clip_pending;  // 1 if clip holds a new clipboard request
	int       bells;         // BEL count; the owner resets it
	int       dirty;         // set on any visible change; the owner resets it
} vt_term;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Create a terminal with a blank screen.
  * @param  cols Width in columns (clamped to at least 1).
  * @param  rows Height in rows (clamped to at least 1).
  * @param  hist_limit Maximum number of history lines (0 disables history).
  * @retval New terminal, never NULL.
  */
vt_term *vt_create( int cols, int rows, int hist_limit );

/**
  * @brief  Free a terminal and everything it owns.
  * @param  t Terminal, may be NULL.
  * @retval None.
  */
void vt_destroy( vt_term *t );

/**
  * @brief  Feed bytes the child wrote; updates the screen, history and modes.
  *
  * Sequences split across calls are handled: the parser and the UTF-8
  * decoder keep their state between calls.
  *
  * @param  t Terminal.
  * @param  data Bytes from the pseudo console.
  * @param  len Number of bytes.
  * @retval None.
  */
void vt_write( vt_term *t, const char *data, size_t len );

/**
  * @brief  Change the screen size.
  *
  * Shrinking the height moves lines from the top of the main screen into the
  * history so the cursor stays on screen; growing adds blank lines at the
  * bottom.  Width changes truncate or extend lines (no reflow).  Tab stops
  * are reset to every 8 columns and the scroll region to the full screen.
  *
  * @param  t Terminal.
  * @param  cols New width (clamped to at least 1).
  * @param  rows New height (clamped to at least 1).
  * @retval None.
  */
void vt_resize( vt_term *t, int cols, int rows );

/**
  * @brief  Change the history limit, dropping the oldest lines if needed.
  * @param  t Terminal.
  * @param  limit New maximum number of history lines.
  * @retval None.
  */
void vt_set_history_limit( vt_term *t, int limit );

/**
  * @brief  Discard all history lines.
  * @param  t Terminal.
  * @retval None.
  */
void vt_clear_history( vt_term *t );

/**
  * @brief  Full reset (RIS), keeping the size and the history.
  * @param  t Terminal.
  * @retval None.
  */
void vt_reset( vt_term *t );

/**
  * @brief  Number of history lines currently visible to copy mode.
  * @param  t Terminal.
  * @retval hist_len, or 0 while the alternate screen is active.
  */
int vt_history_size( const vt_term *t );

/**
  * @brief  Total addressable lines: vt_history_size() + rows.
  * @param  t Terminal.
  * @retval Number of lines.
  */
int vt_total_lines( const vt_term *t );

/**
  * @brief  Get a line by absolute index (see the file header).
  * @param  t Terminal.
  * @param  y 0 .. vt_total_lines()-1.
  * @retval The line, or NULL if y is out of range.
  */
const vt_line *vt_get_line( const vt_term *t, int y );

/**
  * @brief  Get a cell; blank default cell if outside the line.
  * @param  t Terminal.
  * @param  x Column.
  * @param  y Absolute line index.
  * @param  out Receives the cell.
  * @retval None.
  */
void vt_get_cell( const vt_term *t, int x, int y, vt_cell *out );

#endif  // VT_H
