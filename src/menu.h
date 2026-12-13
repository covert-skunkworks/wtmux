//  Description:
//
//		menu.h -- per-client overlays: menus (including the shell chooser),
//		the command prompt, confirm-before, choose-tree, display-panes,
//		output views and the clock.
//
//		An overlay takes all keyboard input of its client until it closes.
//		Commands chosen in an overlay run with the client's current session,
//		window and pane as their context, just like a key binding.
//

#ifndef MENU_H
#define MENU_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include "render.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define MENU_MENU      1
#define MENU_PROMPT    2
#define MENU_CONFIRM   3
#define MENU_TREE      4
#define MENU_PANES     5
#define MENU_VIEW      6
#define MENU_CLOCK     7

#define MENU_PF_SINGLE  0x01  // command-prompt -1: one key completes the prompt

#define MENU_TREE_SESSIONS  0  // choose-tree -s: windows collapsed
#define MENU_TREE_WINDOWS   1  // choose-tree -w: windows expanded

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** One menu entry; a NULL or empty name is a separator line. */
typedef struct
{
	char     *name;
	key_code  key;
	char     *cmd;
} menu_item;

/** One line of choose-tree. */
typedef struct
{
	int  kind;     // 0 session, 1 window, 2 pane
	int  id;       // session / window / pane id
	int  depth;
} menu_tree_row;

/** An open overlay. */
/**
  * @brief  Called when a menu_open_confirm_fn() question is answered 'y'.
  * @param  c Client.
  * @param  data The data passed to menu_open_confirm_fn(); freed afterwards.
  * @retval None.
  */
typedef void ( *menu_confirm_fn )( wt_client *c, void *data );

typedef struct menu_overlay
{
	int             type;       // MENU_*
	int             pane_id;    // pane that was active when it opened

	// MENU_MENU
	char           *title;
	menu_item      *items;
	int             nitems;
	int             sel;
	int             x, y;       // requested position, -1 = centred

	// MENU_PROMPT / MENU_CONFIRM
	char           *prompt;
	uint32_t       *text;       // code points being edited
	int             len, cap, cursor;
	char           *tmpl;       // command template ("%%" replaced) or confirm command
	menu_confirm_fn confirm_fn;    // MENU_CONFIRM: called instead of running tmpl
	void           *confirm_data;  // malloc'd, freed with the overlay
	int             pflags;     // MENU_PF_*
	int             hist_pos;

	// MENU_TREE
	menu_tree_row  *rows;
	int             nrows;
	int             tree_mode;
	int             expanded_sid;  // session whose windows are shown in sessions mode

	// MENU_VIEW
	char          **lines;
	int             nlines;
	int             top;

	// MENU_PANES
	uint64_t        until;
} menu_overlay;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Open a menu; the client takes ownership of items.
  * @param  c Client.
  * @param  title Title (format, expanded now), may be NULL.
  * @param  items Entries (strings malloc'd; ownership passes to the menu).
  * @param  n Number of entries.
  * @param  x Column, or -1 to centre.
  * @param  y Row, or -1 to centre.
  * @retval None.
  */
void menu_open_menu( wt_client *c, const char *title, menu_item *items, int n, int x, int y );

/**
  * @brief  Open the command prompt.
  * @param  c Client.
  * @param  prompt Prompt text, NULL for ":".
  * @param  initial Initial input, may be NULL.
  * @param  tmpl Command template; "%%" and "%1" are replaced by the input.
  *         NULL runs the input itself as a command.
  * @param  flags MENU_PF_*.
  * @retval None.
  */
void menu_open_prompt( wt_client *c, const char *prompt, const char *initial,
                       const char *tmpl, int flags );

/**
  * @brief  Ask y/n before running a command.
  * @param  c Client.
  * @param  prompt Question.
  * @param  cmd Command to run on 'y'.
  * @retval None.
  */
void menu_open_confirm( wt_client *c, const char *prompt, const char *cmd );

/**
  * @brief  Ask y/n before calling a function.
  * @param  c Client.
  * @param  prompt Question.
  * @param  fn Called on 'y'.
  * @param  data malloc'd data for fn; the menu frees it whatever the answer.
  * @retval None.
  */
void menu_open_confirm_fn( wt_client *c, const char *prompt, menu_confirm_fn fn, void *data );

/**
  * @brief  Open choose-tree.
  * @param  c Client.
  * @param  mode MENU_TREE_SESSIONS or MENU_TREE_WINDOWS.
  * @retval None.
  */
void menu_open_tree( wt_client *c, int mode );

/**
  * @brief  Show pane numbers for display-panes-time.
  * @param  c Client.
  * @retval None.
  */
void menu_open_panes( wt_client *c );

/**
  * @brief  Show text in a scrollable view (output of list-keys and friends).
  * @param  c Client.
  * @param  text Text, lines separated by '\n'.
  * @retval None.
  */
void menu_open_view( wt_client *c, const char *text );

/**
  * @brief  Show the big clock over the active pane.
  * @param  c Client.
  * @retval None.
  */
void menu_open_clock( wt_client *c );

/**
  * @brief  Close the client's overlay, if any.
  * @param  c Client.
  * @retval None.
  */
void menu_close( wt_client *c );

/**
  * @brief  Free an overlay.
  * @param  m Overlay, may be NULL.
  * @retval None.
  */
void menu_free( menu_overlay *m );

/**
  * @brief  Give a key to the client's overlay.
  * @param  c Client with an overlay.
  * @param  key Key.
  * @retval None.
  */
void menu_key( wt_client *c, key_code key );

/**
  * @brief  Give a mouse press / wheel to the client's overlay.
  * @param  c Client with an overlay.
  * @param  x Column.
  * @param  y Row.
  * @param  button 0 left, 1 middle, 2 right, 64 wheel up, 65 wheel down.
  * @retval 1 if the overlay used it, 0 if it should go to the panes.
  */
int menu_mouse( wt_client *c, int x, int y, int button );

/**
  * @brief  Draw the overlay into a frame.
  * @param  c Client.
  * @param  f Frame.
  * @retval None.
  */
void menu_draw( wt_client *c, ren_frame *f );

/**
  * @brief  Expire timed overlays.
  * @param  c Client.
  * @param  now util_now_ms().
  * @retval Time of the next deadline, or 0 if none.
  */
uint64_t menu_tick( wt_client *c, uint64_t now );

#endif  // MENU_H
