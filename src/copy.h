//  Description:
//
//		copy.h -- copy mode: scroll back through a pane, select and copy.
//
//		Positions are absolute line indexes as used by vt_get_line(): the
//		history first, then the screen.  New output pushes lines into the
//		history without changing the index of the lines already there,
//		except when the history is full and the oldest lines are dropped;
//		copy_sync() compensates for that so the view and the selection stay
//		on the same text while the program keeps writing.
//

#ifndef COPY_H
#define COPY_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define COPY_PAGE_UP      0x01  // copy-mode -u
#define COPY_EXIT_BOTTOM  0x02  // copy-mode -e: leave when scrolled to the bottom
#define COPY_BY_MOUSE     0x04  // entered for a mouse selection (see mouse_sel)

#define COPY_SEL_CHAR     0
#define COPY_SEL_WORD     1
#define COPY_SEL_LINE     2

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** Copy mode state of one pane. */
typedef struct copy_mode
{
	int       top;           // absolute index of the first visible line
	int       oy;            // lines scrolled back from the bottom (derived from top)
	int       cx, cy;        // cursor in view coordinates
	int       want_x;        // column remembered across up / down movement
	uint64_t  pushed;        // term->hist_pushed at the last sync
	int       hist_len;      // vt_history_size() at the last sync
	int       sel_active;
	int       sel_x, sel_y;  // selection anchor (absolute line)
	int       sel_mode;      // COPY_SEL_*
	int       rect;          // rectangle selection
	int       exit_bottom;
	int       by_mouse;      // copy mode was entered by the mouse, not a key
	int       mouse_sel;     // a finished mouse selection waits for Enter (mouse-copy enter)
	char      search[256];
	int       search_back;   // direction of the last search
	char      jump_type;     // 'f', 'F', 't' or 'T'
	uint32_t  jump_char;
} copy_mode;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Enter copy mode (no-op if already in it, except for -u paging).
  * @param  p Pane.
  * @param  flags COPY_PAGE_UP / COPY_EXIT_BOTTOM / COPY_BY_MOUSE.
  * @retval None.
  */
void copy_enter( wt_pane *p, int flags );

/**
  * @brief  Leave copy mode.
  * @param  p Pane.
  * @retval None.
  */
void copy_exit( wt_pane *p );

/**
  * @brief  Run a copy-mode command (send-keys -X).
  * @param  p Pane in copy mode.
  * @param  c Client that issued it, may be NULL.
  * @param  name Command name such as "cursor-up" or "copy-selection".
  * @param  arg Argument (search string, jump character, line number), may be NULL.
  * @param  err Receives a newly allocated message for unknown commands.
  * @retval 0 on success, -1 unknown command.
  */
int copy_command( wt_pane *p, wt_client *c, const char *name, const char *arg, char **err );

/**
  * @brief  Keep the view and selection on the same text after new output.
  * @param  p Pane in copy mode.
  * @retval None.
  */
void copy_sync( wt_pane *p );

/**
  * @brief  Scroll the view (mouse wheel).
  * @param  p Pane in copy mode.
  * @param  lines Positive scrolls back (up), negative forward (down).
  * @retval None.
  */
void copy_scroll( wt_pane *p, int lines );

/**
  * @brief  Start a mouse selection at a view position.
  * @param  p Pane in copy mode.
  * @param  x Column in the pane.
  * @param  y Row in the pane.
  * @param  mode COPY_SEL_CHAR, _WORD (double click) or _LINE (triple click).
  * @retval None.
  */
void copy_mouse_start( wt_pane *p, int x, int y, int mode );

/**
  * @brief  Extend a mouse selection to a view position.
  * @param  p Pane in copy mode.
  * @param  x Column in the pane (may be outside: the view scrolls).
  * @param  y Row in the pane (may be outside: the view scrolls).
  * @retval None.
  */
void copy_mouse_extend( wt_pane *p, int x, int y );

/**
  * @brief  Text of the current selection.
  * @param  p Pane in copy mode.
  * @retval Newly allocated UTF-8 text, or NULL if nothing is selected.
  */
char *copy_selection_text( const wt_pane *p );

/**
  * @brief  Copy the selection to a paste buffer and the Windows clipboard.
  * @param  p Pane in copy mode.
  * @param  append Append to the newest buffer instead of adding one.
  * @retval 0 if something was copied, -1 if nothing was selected.
  */
int copy_copy_selection( wt_pane *p, int append );

/**
  * @brief  Whether a cell lies inside the selection.
  * @param  p Pane in copy mode.
  * @param  x Column.
  * @param  absy Absolute line index.
  * @retval 1 if selected.
  */
int copy_is_selected( const wt_pane *p, int x, int absy );

/**
  * @brief  Position indicator text, e.g. "[12/340]".
  * @param  p Pane in copy mode.
  * @param  out Receives the text.
  * @param  size Size of out.
  * @retval None.
  */
void copy_position( const wt_pane *p, char *out, size_t size );

#endif  // COPY_H
