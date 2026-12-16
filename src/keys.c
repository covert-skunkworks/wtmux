//  Description:
//
//		keys.c -- key codes, key names, key tables and key encoding.
//
//		The default tables follow tmux 3.4 so muscle memory carries over;
//		the few additions (prefix C-s / C-r to save and restore sessions,
//		y to copy in vi copy mode) do not shadow any tmux default.
//
//		Pane input is encoded as xterm would send it.  The pseudo console
//		turns those sequences back into Windows key events for console
//		programs, so cmd.exe and PowerShell still see Ctrl+Left and friends.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "keys.h"

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

typedef struct
{
	const char *name;
	key_code    key;
} key_name_entry;

typedef struct
{
	const char *table;
	const char *key;
	int         repeat;
	const char *cmd;
	const char *note;
} key_default;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

// First match wins when printing, so canonical names come first.
static const key_name_entry key_names[] =
{
	{ "Enter", KEY_ENTER }, { "Tab", KEY_TAB }, { "Escape", KEY_ESCAPE },
	{ "Space", ' ' }, { "BSpace", KEY_BSPACE }, { "BTab", KEY_BTAB },
	{ "Up", KEY_UP }, { "Down", KEY_DOWN }, { "Left", KEY_LEFT },
	{ "Right", KEY_RIGHT }, { "Home", KEY_HOME }, { "End", KEY_END },
	{ "IC", KEY_IC }, { "DC", KEY_DC }, { "PPage", KEY_PPAGE },
	{ "NPage", KEY_NPAGE }, { "Insert", KEY_IC }, { "Delete", KEY_DC },
	{ "PageUp", KEY_PPAGE }, { "PgUp", KEY_PPAGE }, { "PageDown", KEY_NPAGE },
	{ "PgDn", KEY_NPAGE }, { "Backspace", KEY_BSPACE }, { "Esc", KEY_ESCAPE },
	{ "Return", KEY_ENTER },
};

static const key_default key_defaults[] =
{
	// prefix table
	{ "prefix", "C-b", 0, "send-prefix", "Send the prefix key" },
	{ "prefix", "C-o", 0, "rotate-window", "Rotate through the panes" },
	{ "prefix", "C-r", 0, "restore-session", "Restore the saved sessions" },
	{ "prefix", "C-s", 0, "save-session", "Save sessions, layouts and pane directories" },
	{ "prefix", "Space", 0, "next-layout", "Select next layout" },
	{ "prefix", "!", 0, "break-pane", "Break pane to a new window" },
	{ "prefix", "\"", 0, "split-window", "Split window vertically" },
	{ "prefix", "#", 0, "list-buffers", "List all paste buffers" },
	{ "prefix", "$", 0, "command-prompt -I \"#S\" \"rename-session -- '%%'\"", "Rename current session" },
	{ "prefix", "%", 0, "split-window -h", "Split window horizontally" },
	{ "prefix", "&", 0, "confirm-before -p \"kill-window #W? (y/n)\" kill-window", "Kill current window" },
	{ "prefix", "'", 0, "command-prompt -p index \"select-window -t ':%%'\"", "Prompt for window index to select" },
	{ "prefix", "(", 0, "switch-client -p", "Switch to previous client" },
	{ "prefix", ")", 0, "switch-client -n", "Switch to next client" },
	{ "prefix", ",", 0, "command-prompt -I \"#W\" \"rename-window -- '%%'\"", "Rename current window" },
	{ "prefix", "-", 0, "delete-buffer", "Delete the most recent paste buffer" },
	{ "prefix", ".", 0, "command-prompt \"move-window -t '%%'\"", "Move the current window" },
	{ "prefix", "/", 0, "command-prompt -1 -p key \"list-keys -1N '%%'\"", "Describe key binding" },
	{ "prefix", "0", 0, "select-window -t :=0", "Select window 0" },
	{ "prefix", "1", 0, "select-window -t :=1", "Select window 1" },
	{ "prefix", "2", 0, "select-window -t :=2", "Select window 2" },
	{ "prefix", "3", 0, "select-window -t :=3", "Select window 3" },
	{ "prefix", "4", 0, "select-window -t :=4", "Select window 4" },
	{ "prefix", "5", 0, "select-window -t :=5", "Select window 5" },
	{ "prefix", "6", 0, "select-window -t :=6", "Select window 6" },
	{ "prefix", "7", 0, "select-window -t :=7", "Select window 7" },
	{ "prefix", "8", 0, "select-window -t :=8", "Select window 8" },
	{ "prefix", "9", 0, "select-window -t :=9", "Select window 9" },
	{ "prefix", ":", 0, "command-prompt", "Prompt for a command" },
	{ "prefix", ";", 0, "last-pane", "Move to the previously active pane" },
	{ "prefix", "<", 0, "display-menu -T \"#[align=centre]#{window_index}:#{window_name}\" "
	                    "\"Swap Left\" l \"swap-window -t :-1\" "
	                    "\"Swap Right\" r \"swap-window -t :+1\" \"\" "
	                    "\"Kill\" X kill-window "
	                    "\"Respawn\" R \"respawn-window -k\" "
	                    "\"Rename\" n \"command-prompt -I \\\"#W\\\" \\\"rename-window -- '%%'\\\"\" \"\" "
	                    "\"New After\" w \"new-window -a\"", "Display window menu" },
	{ "prefix", "=", 0, "choose-buffer", "Choose a paste buffer from a list" },
	{ "prefix", ">", 0, "display-menu -T \"#[align=centre]#{pane_index} (#{pane_id})\" "
	                    "\"Horizontal Split\" h \"split-window -h\" "
	                    "\"Vertical Split\" v \"split-window -v\" \"\" "
	                    "\"Swap Up\" u \"swap-pane -U\" "
	                    "\"Swap Down\" d \"swap-pane -D\" \"\" "
	                    "\"Kill\" X kill-pane "
	                    "\"Respawn\" R \"respawn-pane -k\" "
	                    "\"Zoom\" z \"resize-pane -Z\"", "Display pane menu" },
	{ "prefix", "?", 0, "list-keys -N", "List key bindings" },
	{ "prefix", "D", 0, "choose-client", "Choose and detach a client from a list" },
	{ "prefix", "E", 0, "select-layout -E", "Spread panes out evenly" },
	{ "prefix", "L", 0, "switch-client -l", "Switch to the last client" },
	{ "prefix", "[", 0, "copy-mode", "Enter copy mode" },
	{ "prefix", "]", 0, "paste-buffer -p", "Paste the Windows clipboard (or the most recent buffer)" },
	{ "prefix", "c", 0, "new-window", "Create a new window" },
	{ "prefix", "d", 0, "detach-client", "Detach the current client" },
	{ "prefix", "Q", 0, "confirm-before -p \"Close this window? It will not open at the next start (y/n)\" \"detach-client -F\"",
	  "Close this window; its session keeps running but it does not reopen" },
	{ "prefix", "f", 0, "command-prompt \"find-window -Z -- '%%'\"", "Search for a pane" },
	{ "prefix", "i", 0, "display-message", "Display window information" },
	{ "prefix", "l", 0, "last-window", "Select the previously current window" },
	{ "prefix", "n", 0, "next-window", "Select the next window" },
	{ "prefix", "o", 0, "select-pane -t :.+", "Select the next pane" },
	{ "prefix", "p", 0, "previous-window", "Select the previous window" },
	{ "prefix", "q", 0, "display-panes", "Display pane numbers" },
	{ "prefix", "r", 0, "refresh-client", "Redraw the current client" },
	{ "prefix", "s", 0, "choose-tree -Zs", "Choose a session from a list" },
	{ "prefix", "t", 0, "clock-mode", "Show a clock" },
	{ "prefix", "w", 0, "choose-tree -Zw", "Choose a window from a list" },
	{ "prefix", "x", 0, "confirm-before -p \"kill-pane #P? (y/n)\" kill-pane", "Kill the active pane" },
	{ "prefix", "z", 0, "resize-pane -Z", "Zoom the active pane" },
	{ "prefix", "{", 0, "swap-pane -U", "Swap the active pane with the pane above" },
	{ "prefix", "}", 0, "swap-pane -D", "Swap the active pane with the pane below" },
	{ "prefix", "~", 0, "show-messages", "Show messages" },
	{ "prefix", "PPage", 0, "copy-mode -u", "Enter copy mode and scroll up" },
	{ "prefix", "Up", 1, "select-pane -U", "Select the pane above the active pane" },
	{ "prefix", "Down", 1, "select-pane -D", "Select the pane below the active pane" },
	{ "prefix", "Left", 1, "select-pane -L", "Select the pane to the left of the active pane" },
	{ "prefix", "Right", 1, "select-pane -R", "Select the pane to the right of the active pane" },
	{ "prefix", "M-1", 0, "select-layout even-horizontal", "Set the even-horizontal layout" },
	{ "prefix", "M-2", 0, "select-layout even-vertical", "Set the even-vertical layout" },
	{ "prefix", "M-3", 0, "select-layout main-horizontal", "Set the main-horizontal layout" },
	{ "prefix", "M-4", 0, "select-layout main-vertical", "Set the main-vertical layout" },
	{ "prefix", "M-5", 0, "select-layout tiled", "Select the tiled layout" },
	{ "prefix", "M-n", 0, "next-window -a", "Select the next window with an alert" },
	{ "prefix", "M-o", 0, "rotate-window -D", "Rotate through the panes in reverse" },
	{ "prefix", "M-p", 0, "previous-window -a", "Select the previous window with an alert" },
	{ "prefix", "M-Up", 1, "resize-pane -U 5", "Resize the pane up by 5" },
	{ "prefix", "M-Down", 1, "resize-pane -D 5", "Resize the pane down by 5" },
	{ "prefix", "M-Left", 1, "resize-pane -L 5", "Resize the pane left by 5" },
	{ "prefix", "M-Right", 1, "resize-pane -R 5", "Resize the pane right by 5" },
	{ "prefix", "C-Up", 1, "resize-pane -U", "Resize the pane up" },
	{ "prefix", "C-Down", 1, "resize-pane -D", "Resize the pane down" },
	{ "prefix", "C-Left", 1, "resize-pane -L", "Resize the pane left" },
	{ "prefix", "C-Right", 1, "resize-pane -R", "Resize the pane right" },

	// copy-mode-vi table
	{ "copy-mode-vi", "C-b", 0, "send -X page-up", NULL },
	{ "copy-mode-vi", "C-c", 0, "send -X cancel", NULL },
	{ "copy-mode-vi", "C-d", 0, "send -X halfpage-down", NULL },
	{ "copy-mode-vi", "C-e", 0, "send -X scroll-down", NULL },
	{ "copy-mode-vi", "C-f", 0, "send -X page-down", NULL },
	{ "copy-mode-vi", "C-h", 0, "send -X cursor-left", NULL },
	{ "copy-mode-vi", "C-j", 0, "send -X copy-selection-and-cancel", NULL },
	{ "copy-mode-vi", "Enter", 0, "send -X copy-selection-and-cancel", NULL },
	{ "copy-mode-vi", "C-u", 0, "send -X halfpage-up", NULL },
	{ "copy-mode-vi", "C-v", 0, "send -X rectangle-toggle", NULL },
	{ "copy-mode-vi", "C-y", 0, "send -X scroll-up", NULL },
	{ "copy-mode-vi", "Escape", 0, "send -X clear-selection", NULL },
	{ "copy-mode-vi", "Space", 0, "send -X begin-selection", NULL },
	{ "copy-mode-vi", "$", 0, "send -X end-of-line", NULL },
	{ "copy-mode-vi", ",", 0, "send -X jump-reverse", NULL },
	{ "copy-mode-vi", "/", 0, "command-prompt -p \"(search down)\" \"send -X search-forward '%%'\"", NULL },
	{ "copy-mode-vi", "0", 0, "send -X start-of-line", NULL },
	{ "copy-mode-vi", ":", 0, "command-prompt -p \"(goto line)\" \"send -X goto-line '%%'\"", NULL },
	{ "copy-mode-vi", ";", 0, "send -X jump-again", NULL },
	{ "copy-mode-vi", "?", 0, "command-prompt -p \"(search up)\" \"send -X search-backward '%%'\"", NULL },
	{ "copy-mode-vi", "A", 0, "send -X append-selection-and-cancel", NULL },
	{ "copy-mode-vi", "B", 0, "send -X previous-space", NULL },
	{ "copy-mode-vi", "D", 0, "send -X copy-end-of-line", NULL },
	{ "copy-mode-vi", "E", 0, "send -X next-space-end", NULL },
	{ "copy-mode-vi", "F", 0, "command-prompt -1 -p \"(jump backward)\" \"send -X jump-backward '%%'\"", NULL },
	{ "copy-mode-vi", "G", 0, "send -X history-bottom", NULL },
	{ "copy-mode-vi", "H", 0, "send -X top-line", NULL },
	{ "copy-mode-vi", "J", 0, "send -X scroll-down", NULL },
	{ "copy-mode-vi", "K", 0, "send -X scroll-up", NULL },
	{ "copy-mode-vi", "L", 0, "send -X bottom-line", NULL },
	{ "copy-mode-vi", "M", 0, "send -X middle-line", NULL },
	{ "copy-mode-vi", "N", 0, "send -X search-reverse", NULL },
	{ "copy-mode-vi", "T", 0, "command-prompt -1 -p \"(jump to backward)\" \"send -X jump-to-backward '%%'\"", NULL },
	{ "copy-mode-vi", "V", 0, "send -X select-line", NULL },
	{ "copy-mode-vi", "W", 0, "send -X next-space", NULL },
	{ "copy-mode-vi", "^", 0, "send -X back-to-indentation", NULL },
	{ "copy-mode-vi", "b", 0, "send -X previous-word", NULL },
	{ "copy-mode-vi", "e", 0, "send -X next-word-end", NULL },
	{ "copy-mode-vi", "f", 0, "command-prompt -1 -p \"(jump forward)\" \"send -X jump-forward '%%'\"", NULL },
	{ "copy-mode-vi", "g", 0, "send -X history-top", NULL },
	{ "copy-mode-vi", "h", 0, "send -X cursor-left", NULL },
	{ "copy-mode-vi", "j", 0, "send -X cursor-down", NULL },
	{ "copy-mode-vi", "k", 0, "send -X cursor-up", NULL },
	{ "copy-mode-vi", "l", 0, "send -X cursor-right", NULL },
	{ "copy-mode-vi", "n", 0, "send -X search-again", NULL },
	{ "copy-mode-vi", "o", 0, "send -X other-end", NULL },
	{ "copy-mode-vi", "q", 0, "send -X cancel", NULL },
	{ "copy-mode-vi", "t", 0, "command-prompt -1 -p \"(jump to forward)\" \"send -X jump-to-forward '%%'\"", NULL },
	{ "copy-mode-vi", "v", 0, "send -X rectangle-toggle", NULL },
	{ "copy-mode-vi", "w", 0, "send -X next-word", NULL },
	{ "copy-mode-vi", "y", 0, "send -X copy-selection-and-cancel", NULL },
	{ "copy-mode-vi", "{", 0, "send -X previous-paragraph", NULL },
	{ "copy-mode-vi", "}", 0, "send -X next-paragraph", NULL },
	{ "copy-mode-vi", "BSpace", 0, "send -X cursor-left", NULL },
	{ "copy-mode-vi", "Up", 0, "send -X cursor-up", NULL },
	{ "copy-mode-vi", "Down", 0, "send -X cursor-down", NULL },
	{ "copy-mode-vi", "Left", 0, "send -X cursor-left", NULL },
	{ "copy-mode-vi", "Right", 0, "send -X cursor-right", NULL },
	{ "copy-mode-vi", "Home", 0, "send -X start-of-line", NULL },
	{ "copy-mode-vi", "End", 0, "send -X end-of-line", NULL },
	{ "copy-mode-vi", "NPage", 0, "send -X page-down", NULL },
	{ "copy-mode-vi", "PPage", 0, "send -X page-up", NULL },
	{ "copy-mode-vi", "C-Up", 0, "send -X scroll-up", NULL },
	{ "copy-mode-vi", "C-Down", 0, "send -X scroll-down", NULL },

	// copy-mode (emacs) table
	{ "copy-mode", "C-Space", 0, "send -X begin-selection", NULL },
	{ "copy-mode", "C-a", 0, "send -X start-of-line", NULL },
	{ "copy-mode", "C-b", 0, "send -X cursor-left", NULL },
	{ "copy-mode", "C-c", 0, "send -X cancel", NULL },
	{ "copy-mode", "C-e", 0, "send -X end-of-line", NULL },
	{ "copy-mode", "C-f", 0, "send -X cursor-right", NULL },
	{ "copy-mode", "C-g", 0, "send -X clear-selection", NULL },
	{ "copy-mode", "C-k", 0, "send -X copy-end-of-line", NULL },
	{ "copy-mode", "C-n", 0, "send -X cursor-down", NULL },
	{ "copy-mode", "C-p", 0, "send -X cursor-up", NULL },
	{ "copy-mode", "C-r", 0, "command-prompt -p \"(search up)\" \"send -X search-backward '%%'\"", NULL },
	{ "copy-mode", "C-s", 0, "command-prompt -p \"(search down)\" \"send -X search-forward '%%'\"", NULL },
	{ "copy-mode", "C-v", 0, "send -X page-down", NULL },
	{ "copy-mode", "C-w", 0, "send -X copy-selection-and-cancel", NULL },
	{ "copy-mode", "Enter", 0, "send -X copy-selection-and-cancel", NULL },
	{ "copy-mode", "Escape", 0, "send -X cancel", NULL },
	{ "copy-mode", "Space", 0, "send -X page-down", NULL },
	{ "copy-mode", ",", 0, "send -X jump-reverse", NULL },
	{ "copy-mode", ";", 0, "send -X jump-again", NULL },
	{ "copy-mode", "F", 0, "command-prompt -1 -p \"(jump backward)\" \"send -X jump-backward '%%'\"", NULL },
	{ "copy-mode", "N", 0, "send -X search-reverse", NULL },
	{ "copy-mode", "R", 0, "send -X rectangle-toggle", NULL },
	{ "copy-mode", "T", 0, "command-prompt -1 -p \"(jump to backward)\" \"send -X jump-to-backward '%%'\"", NULL },
	{ "copy-mode", "f", 0, "command-prompt -1 -p \"(jump forward)\" \"send -X jump-forward '%%'\"", NULL },
	{ "copy-mode", "g", 0, "command-prompt -p \"(goto line)\" \"send -X goto-line '%%'\"", NULL },
	{ "copy-mode", "n", 0, "send -X search-again", NULL },
	{ "copy-mode", "q", 0, "send -X cancel", NULL },
	{ "copy-mode", "t", 0, "command-prompt -1 -p \"(jump to forward)\" \"send -X jump-to-forward '%%'\"", NULL },
	{ "copy-mode", "M-<", 0, "send -X history-top", NULL },
	{ "copy-mode", "M->", 0, "send -X history-bottom", NULL },
	{ "copy-mode", "M-b", 0, "send -X previous-word", NULL },
	{ "copy-mode", "M-f", 0, "send -X next-word-end", NULL },
	{ "copy-mode", "M-m", 0, "send -X back-to-indentation", NULL },
	{ "copy-mode", "M-r", 0, "send -X middle-line", NULL },
	{ "copy-mode", "M-v", 0, "send -X page-up", NULL },
	{ "copy-mode", "M-w", 0, "send -X copy-selection-and-cancel", NULL },
	{ "copy-mode", "M-{", 0, "send -X previous-paragraph", NULL },
	{ "copy-mode", "M-}", 0, "send -X next-paragraph", NULL },
	{ "copy-mode", "Up", 0, "send -X cursor-up", NULL },
	{ "copy-mode", "Down", 0, "send -X cursor-down", NULL },
	{ "copy-mode", "Left", 0, "send -X cursor-left", NULL },
	{ "copy-mode", "Right", 0, "send -X cursor-right", NULL },
	{ "copy-mode", "Home", 0, "send -X start-of-line", NULL },
	{ "copy-mode", "End", 0, "send -X end-of-line", NULL },
	{ "copy-mode", "NPage", 0, "send -X page-down", NULL },
	{ "copy-mode", "PPage", 0, "send -X page-up", NULL },
	{ "copy-mode", "C-Up", 0, "send -X scroll-up", NULL },
	{ "copy-mode", "C-Down", 0, "send -X scroll-down", NULL },
};

static key_table **key_all;
static int         key_nall;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static key_code key_canonical( key_code key );
static int key_modifier_param( key_code key );
static void key_free_binding( key_binding *b );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Bring a key into the canonical form described in keys.h.
  * @param  key Key as parsed or translated.
  * @retval Canonical key.
  */
static key_code key_canonical( key_code key )
{
	key_code base = key & KEY_BASE_MASK;
	key_code mods = key & KEY_MOD_MASK;

	if ( ( mods & KEY_CTRL ) != 0 && base < KEY_SPECIAL )
	{
		if ( base >= 'A' && base <= 'Z' )
		{
			base += 32;
		}
		if ( base == 'm' )
		{
			return KEY_ENTER | ( mods & ~KEY_CTRL );
		}
		if ( base == 'i' )
		{
			return KEY_TAB | ( mods & ~KEY_CTRL );
		}
		if ( base == '[' )
		{
			return KEY_ESCAPE | ( mods & ~KEY_CTRL );
		}
		if ( base == '@' || base == '2' )
		{
			base = ' ';
		}
	}
	// Shift is folded into the character for printable keys ("S-a" == "A").
	if ( ( mods & KEY_SHIFT ) != 0 && base < KEY_SPECIAL && base != KEY_TAB )
	{
		if ( base >= 'a' && base <= 'z' && ( mods & KEY_CTRL ) == 0 )
		{
			base -= 32;
		}
		mods &= ~KEY_SHIFT;
	}
	if ( base == KEY_TAB && ( mods & KEY_SHIFT ) != 0 )
	{
		return KEY_BTAB | ( mods & ~KEY_SHIFT );
	}
	return base | mods;
}

/**
  * @brief  xterm modifier parameter (1 + shift + 2*alt + 4*ctrl).
  * @param  key Key with modifiers.
  * @retval Parameter value; 1 means no modifiers.
  */
static int key_modifier_param( key_code key )
{
	int m = 1;

	if ( key & KEY_SHIFT )
	{
		m += 1;
	}
	if ( key & KEY_META )
	{
		m += 2;
	}
	if ( key & KEY_CTRL )
	{
		m += 4;
	}
	return m;
}

/**
  * @brief  Free the strings owned by a binding.
  * @param  b Binding.
  * @retval None.
  */
static void key_free_binding( key_binding *b )
{
	free( b->cmd );
	free( b->note );
	b->cmd = NULL;
	b->note = NULL;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

key_code key_parse( const char *s )
{
	key_code mods = 0;
	uint32_t cp;
	size_t i, len;
	int n;

	if ( s == NULL || *s == '\0' )
	{
		return KEY_NONE;
	}
	// "^x" is an old spelling of C-x.
	if ( s[0] == '^' && s[1] != '\0' && s[2] == '\0' )
	{
		return key_canonical( (key_code)(unsigned char)s[1] | KEY_CTRL );
	}
	while ( s[0] != '\0' && s[1] == '-' && s[2] != '\0' )
	{
		if ( s[0] == 'C' || s[0] == 'c' )
		{
			mods |= KEY_CTRL;
		}
		else if ( s[0] == 'M' || s[0] == 'm' )
		{
			mods |= KEY_META;
		}
		else if ( s[0] == 'S' || s[0] == 's' )
		{
			mods |= KEY_SHIFT;
		}
		else
		{
			break;
		}
		s += 2;
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( key_names ); i++ )
	{
		if ( util_strcasecmp( s, key_names[i].name ) == 0 )
		{
			return key_canonical( key_names[i].key | mods );
		}
	}
	if ( ( s[0] == 'F' || s[0] == 'f' ) && s[1] >= '1' && s[1] <= '9' )
	{
		int f = atoi( s + 1 );

		if ( f >= 1 && f <= 12 && strlen( s ) <= 3 )
		{
			return key_canonical( ( KEY_F1 + (key_code)( f - 1 ) ) | mods );
		}
	}
	len = strlen( s );
	n = util_utf8_decode( s, len, &cp );
	if ( n <= 0 || (size_t)n != len || cp < 0x20 || cp == 0x7F )
	{
		return KEY_NONE;
	}
	return key_canonical( cp | mods );
}

void key_name( key_code key, char *out, size_t size )
{
	key_code base = key & KEY_BASE_MASK;
	char tmp[48];
	char ch[5];
	size_t i;
	int n;

	tmp[0] = '\0';
	if ( key == KEY_NONE )
	{
		util_strlcpy( out, "None", size );
		return;
	}
	if ( key & KEY_CTRL )
	{
		strcat( tmp, "C-" );
	}
	if ( key & KEY_META )
	{
		strcat( tmp, "M-" );
	}
	if ( key & KEY_SHIFT )
	{
		strcat( tmp, "S-" );
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( key_names ); i++ )
	{
		if ( key_names[i].key == base )
		{
			strcat( tmp, key_names[i].name );
			util_strlcpy( out, tmp, size );
			return;
		}
	}
	if ( base >= KEY_F1 && base <= KEY_F12 )
	{
		n = (int)strlen( tmp );
		snprintf( tmp + n, sizeof tmp - (size_t)n, "F%d", (int)( base - KEY_F1 + 1 ) );
		util_strlcpy( out, tmp, size );
		return;
	}
	n = util_utf8_encode( base, ch );
	ch[n] = '\0';
	strcat( tmp, ch );
	util_strlcpy( out, tmp, size );
}

key_code key_from_console( uint16_t vk, uint32_t ch, uint32_t state )
{
	int ctrl = ( state & ( KEY_CS_LEFT_CTRL | KEY_CS_RIGHT_CTRL ) ) != 0;
	int alt = ( state & ( KEY_CS_LEFT_ALT | KEY_CS_RIGHT_ALT ) ) != 0;
	int shift = ( state & KEY_CS_SHIFT ) != 0;
	key_code mods = 0, base = KEY_NONE;

	switch ( vk )
	{
		case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_CAPITAL:
		case VK_LWIN: case VK_RWIN: case VK_NUMLOCK: case VK_SCROLL:
		case VK_LSHIFT: case VK_RSHIFT: case VK_LCONTROL: case VK_RCONTROL:
		case VK_LMENU: case VK_RMENU: case VK_APPS:
			return KEY_NONE;
		case VK_UP: base = KEY_UP; break;
		case VK_DOWN: base = KEY_DOWN; break;
		case VK_LEFT: base = KEY_LEFT; break;
		case VK_RIGHT: base = KEY_RIGHT; break;
		case VK_HOME: base = KEY_HOME; break;
		case VK_END: base = KEY_END; break;
		case VK_INSERT: base = KEY_IC; break;
		case VK_DELETE: base = KEY_DC; break;
		case VK_PRIOR: base = KEY_PPAGE; break;
		case VK_NEXT: base = KEY_NPAGE; break;
		case VK_RETURN: base = KEY_ENTER; break;
		case VK_ESCAPE: base = KEY_ESCAPE; break;
		case VK_BACK: base = KEY_BSPACE; break;
		case VK_TAB: base = shift ? KEY_BTAB : KEY_TAB; shift = 0; break;
		default:
			if ( vk >= VK_F1 && vk <= VK_F12 )
			{
				base = KEY_F1 + (key_code)( vk - VK_F1 );
			}
			break;
	}
	if ( base != KEY_NONE )
	{
		// Numeric keypad keys with Num Lock on carry a character instead.
		if ( base != KEY_ENTER && base != KEY_ESCAPE && base != KEY_BSPACE
		  && base != KEY_TAB && base != KEY_BTAB && ch >= 0x20 && !ctrl && !alt )
		{
			return ch;
		}
		mods = ( ctrl ? KEY_CTRL : 0 ) | ( alt ? KEY_META : 0 ) | ( shift ? KEY_SHIFT : 0 );
		return key_canonical( base | mods );
	}

	// AltGr arrives as Ctrl+Alt; a printable result means a real character.
	if ( ctrl && alt && ch > 0x20 && ch != 0x7F )
	{
		return ch;
	}
	if ( vk == VK_SPACE )
	{
		mods = ( ctrl ? KEY_CTRL : 0 ) | ( alt ? KEY_META : 0 );
		return key_canonical( ' ' | mods );
	}
	if ( ch != 0 && ch < 0x20 )
	{
		// Ctrl+letter produces the control code; recover the letter.
		if ( ch <= 26 )
		{
			base = ch + 'a' - 1;
		}
		else
		{
			base = ch + 0x40;  // 0x1c..0x1f -> \ ] ^ _
		}
		mods = KEY_CTRL | ( alt ? KEY_META : 0 );
		return key_canonical( base | mods );
	}
	if ( ch == ' ' )
	{
		mods = ( ctrl ? KEY_CTRL : 0 ) | ( alt ? KEY_META : 0 );
		return key_canonical( ' ' | mods );
	}
	if ( ch >= 0x20 && ch != 0x7F )
	{
		return key_canonical( ch | ( alt ? KEY_META : 0 ) );
	}
	if ( ch == 0x7F )
	{
		return key_canonical( KEY_BSPACE | ( ctrl ? KEY_CTRL : 0 ) | ( alt ? KEY_META : 0 ) );
	}
	// No character: Ctrl+digit, Ctrl+Shift+letter on some layouts, ...
	if ( ( ctrl || alt ) && ( ( vk >= 'A' && vk <= 'Z' ) || ( vk >= '0' && vk <= '9' ) ) )
	{
		base = ( vk >= 'A' && vk <= 'Z' ) ? (key_code)( vk + 32 ) : (key_code)vk;
		if ( alt && !ctrl && shift && vk >= 'A' && vk <= 'Z' )
		{
			base = vk;
		}
		mods = ( ctrl ? KEY_CTRL : 0 ) | ( alt ? KEY_META : 0 );
		return key_canonical( base | mods );
	}
	return KEY_NONE;
}

int key_encode( key_code key, int app_cursor, util_buf *out )
{
	static const char cursor_chars[] = "ABDCHF";  // Up Down Left Right Home End
	static const int tilde_codes[] = { 2, 3, 5, 6 };  // IC DC PPage NPage
	static const int fkey_codes[] = { 11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 23, 24 };
	key_code base = key & KEY_BASE_MASK;
	int m = key_modifier_param( key );

	if ( key == KEY_NONE )
	{
		return -1;
	}
	if ( base >= KEY_UP && base <= KEY_END )
	{
		char c = cursor_chars[base - KEY_UP];

		if ( m > 1 )
		{
			util_buf_addf( out, "\x1b[1;%d%c", m, c );
		}
		else if ( app_cursor )
		{
			util_buf_addf( out, "\x1bO%c", c );
		}
		else
		{
			util_buf_addf( out, "\x1b[%c", c );
		}
		return 0;
	}
	if ( base >= KEY_IC && base <= KEY_NPAGE )
	{
		int code = tilde_codes[base - KEY_IC];

		if ( m > 1 )
		{
			util_buf_addf( out, "\x1b[%d;%d~", code, m );
		}
		else
		{
			util_buf_addf( out, "\x1b[%d~", code );
		}
		return 0;
	}
	if ( base >= KEY_F1 && base <= KEY_F12 )
	{
		int f = (int)( base - KEY_F1 );

		if ( f < 4 )
		{
			if ( m > 1 )
			{
				util_buf_addf( out, "\x1b[1;%d%c", m, "PQRS"[f] );
			}
			else
			{
				util_buf_addf( out, "\x1bO%c", "PQRS"[f] );
			}
		}
		else if ( m > 1 )
		{
			util_buf_addf( out, "\x1b[%d;%d~", fkey_codes[f], m );
		}
		else
		{
			util_buf_addf( out, "\x1b[%d~", fkey_codes[f] );
		}
		return 0;
	}
	if ( base == KEY_BTAB )
	{
		util_buf_adds( out, "\x1b[Z" );
		return 0;
	}
	if ( key & KEY_META )
	{
		util_buf_addc( out, '\x1b' );
	}
	if ( base == KEY_BSPACE )
	{
		util_buf_addc( out, ( key & KEY_CTRL ) ? '\x08' : '\x7f' );
		return 0;
	}
	if ( key & KEY_CTRL )
	{
		if ( base >= 'a' && base <= 'z' )
		{
			util_buf_addc( out, (char)( base - 'a' + 1 ) );
			return 0;
		}
		if ( base == ' ' || base == '@' )
		{
			util_buf_addc( out, '\0' );
			return 0;
		}
		if ( base >= '[' && base <= '_' )
		{
			util_buf_addc( out, (char)( base - 0x40 ) );
			return 0;
		}
		if ( base == '?' )
		{
			util_buf_addc( out, '\x7f' );
			return 0;
		}
		// Other Ctrl combinations have no control code; send the key itself.
	}
	if ( base >= KEY_SPECIAL )
	{
		return -1;
	}
	util_buf_add_utf8( out, base );
	return 0;
}

key_table *key_table_get( const char *name, int create )
{
	key_table *t;
	int i;

	for ( i = 0; i < key_nall; i++ )
	{
		if ( strcmp( key_all[i]->name, name ) == 0 )
		{
			return key_all[i];
		}
	}
	if ( !create )
	{
		return NULL;
	}
	t = util_calloc( 1, sizeof *t );
	t->name = util_strdup( name );
	key_all = util_realloc( key_all, (size_t)( key_nall + 1 ) * sizeof *key_all );
	key_all[key_nall++] = t;
	return t;
}

key_table **key_tables( int *n )
{
	*n = key_nall;
	return key_all;
}

void key_bind( const char *table, key_code key, const char *cmd, int repeat, const char *note )
{
	key_table *t = key_table_get( table, 1 );
	key_binding *b = NULL;
	int i;

	for ( i = 0; i < t->n; i++ )
	{
		if ( t->b[i].key == key )
		{
			b = &t->b[i];
			key_free_binding( b );
			break;
		}
	}
	if ( b == NULL )
	{
		t->b = util_realloc( t->b, (size_t)( t->n + 1 ) * sizeof *t->b );
		b = &t->b[t->n++];
	}
	b->key = key;
	b->cmd = util_strdup( cmd );
	b->note = note != NULL ? util_strdup( note ) : NULL;
	b->repeat = repeat;
}

int key_unbind( const char *table, key_code key )
{
	key_table *t = key_table_get( table, 0 );
	int i;

	if ( t == NULL )
	{
		return -1;
	}
	for ( i = 0; i < t->n; i++ )
	{
		if ( t->b[i].key == key )
		{
			key_free_binding( &t->b[i] );
			memmove( &t->b[i], &t->b[i + 1], (size_t)( t->n - i - 1 ) * sizeof *t->b );
			t->n--;
			return 0;
		}
	}
	return -1;
}

void key_unbind_all( const char *table )
{
	key_table *t = key_table_get( table, 0 );
	int i;

	if ( t == NULL )
	{
		return;
	}
	for ( i = 0; i < t->n; i++ )
	{
		key_free_binding( &t->b[i] );
	}
	t->n = 0;
}

const key_binding *key_lookup( const char *table, key_code key )
{
	key_table *t = key_table_get( table, 0 );
	int i;

	if ( t == NULL )
	{
		return NULL;
	}
	for ( i = 0; i < t->n; i++ )
	{
		if ( t->b[i].key == key )
		{
			return &t->b[i];
		}
	}
	return NULL;
}

void key_default_bindings( void )
{
	size_t i;
	key_code k;

	key_table_get( "root", 1 );
	key_table_get( "prefix", 1 );
	for ( i = 0; i < UTIL_ARRAY_LEN( key_defaults ); i++ )
	{
		k = key_parse( key_defaults[i].key );
		if ( k != KEY_NONE )
		{
			key_bind( key_defaults[i].table, k, key_defaults[i].cmd,
			          key_defaults[i].repeat, key_defaults[i].note );
		}
	}
}
