//  Description:
//
//		shells.h -- shell profiles: what can run in a new pane.
//
//		Built-in profiles are detected at server start (MSYS2, cmd, PowerShell
//		7, Windows PowerShell, Git Bash, WSL); the config file can add or
//		replace profiles with the shell-profile command.  The shell chooser
//		offered for new windows and splits lists the profiles in order.
//

#ifndef SHELLS_H
#define SHELLS_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <wchar.h>

#include "util.h"

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** One shell profile. */
typedef struct
{
	char    name[32];    // short id used with -S, e.g. "msys2"
	char    title[64];   // label in the shell chooser
	char    key;         // chooser shortcut, 0 for none
	char   *cmdline;     // interactive shell command line (UTF-8)
	char   *run;         // template to run a command, "%s" = quoted command; NULL = cmd /c
	char  **env;         // "NAME=value" entries added to the environment
	int     nenv;
	int     ps_hook;     // PowerShell: keep the process directory in step with $PWD
	int     ai;          // an AI coding assistant (Claude Code, Codex, ...), not a shell
	char    style[64];   // colours of its panes, e.g. "bg=#012456"; "" = the window's own
} sh_profile;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Detect the built-in profiles.
  * @retval None.
  */
void sh_init( void );

/**
  * @brief  Number of profiles.
  * @retval Count.
  */
int sh_count( void );

/**
  * @brief  Profile by position.
  * @param  i 0 .. sh_count()-1.
  * @retval Profile.
  */
const sh_profile *sh_get( int i );

/**
  * @brief  Profile by name (case-insensitive).
  * @param  name Name.
  * @retval Profile, or NULL.
  */
const sh_profile *sh_find( const char *name );

/**
  * @brief  The default profile (default-profile option, else the first).
  * @retval Profile, or NULL if there are none.
  */
const sh_profile *sh_default( void );

/**
  * @brief  Add or replace a profile.
  * @param  name Short name.
  * @param  title Chooser label, NULL to reuse the name.
  * @param  key Chooser shortcut, 0 for automatic.
  * @param  cmdline Interactive command line.
  * @param  run Command template ("%s"), may be NULL.
  * @param  env "NAME=value" entries.
  * @param  nenv Number of entries.
  * @retval None.
  */
void sh_define( const char *name, const char *title, char key, const char *cmdline,
                const char *run, char **env, int nenv );

/**
  * @brief  Set the colours a profile's panes are drawn with.
  *
  * They replace the default colours only: text a program colours itself
  * keeps its colours.
  *
  * @param  name Profile name.
  * @param  style A style such as "fg=#eeedf0,bg=#012456"; "" for the
  *         window's own colours.
  * @retval 0, or -1 if there is no such profile.
  */
int sh_set_style( const char *name, const char *style );

/**
  * @brief  Remove a profile.
  * @param  name Name.
  * @retval 0 if removed, -1 if not found.
  */
int sh_remove( const char *name );

/**
  * @brief  Build the command line that starts a pane.
  * @param  p Profile.
  * @param  command Command to run, or NULL for an interactive shell.
  * @retval Newly allocated UTF-8 command line.
  */
char *sh_command_line( const sh_profile *p, const char *command );

/**
  * @brief  Build an environment block: this process's environment, then the
  *         profile's entries, then extra entries (later ones win).
  * @param  p Profile, may be NULL.
  * @param  extra "NAME=value" entries.
  * @param  nextra Number of extra entries.
  * @retval Newly allocated block for CreateProcessW (UTF-16, double NUL).
  */
wchar_t *sh_env_block( const sh_profile *p, const char *const *extra, int nextra );

/**
  * @brief  Quote one argument for a Windows command line
  *         (CommandLineToArgvW / MSVCRT rules).
  * @param  s Argument.
  * @retval Newly allocated quoted argument.
  */
char *sh_quote( const char *s );

/**
  * @brief  Turn a running program's command line into a command to type
  *         into a fresh shell, so restoring a pane can start it again.
  *
  * The program is named by its bare name (it was found on the shell's
  * PATH when the user ran it), and every argument is quoted for the shell
  * that will read the line: POSIX single quotes for bash and other sh-like
  * shells, PowerShell single quotes, or cmd double quotes.
  *
  * The arguments can come from outside (a tool that starts ssh with a host
  * or path taken from a cloned repository), so when the shell is not one
  * of those, or an argument cannot be quoted so the shell passes it on
  * unchanged (control characters; " % ! for cmd; " for PowerShell), the
  * result is NULL and nothing is retyped.
  *
  * @param  shell_exe Image name of the pane's shell, e.g. "bash.exe".
  * @param  program Program name without .exe, e.g. "ssh".
  * @param  cmdline The program's Windows command line.
  * @retval Newly allocated command text, or NULL.
  */
char *sh_retype_command( const char *shell_exe, const char *program, const char *cmdline );

#endif  // SHELLS_H
