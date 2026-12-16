//  Description:
//
//		shells.c -- shell profiles: what can run in a new pane.
//
//		Directory tracking is the subtle part.  The server reads a pane's
//		current directory from the shell process itself (its PEB), which
//		works for cmd and MSYS2 bash because both keep the Win32 directory in
//		step with cd.  PowerShell does not: Set-Location only changes $PWD.
//		So PowerShell profiles start with a small prompt wrapper (passed with
//		-EncodedCommand to avoid any quoting trouble) that copies $PWD into
//		the process directory each time the prompt is drawn.  It calls the
//		user's own prompt function, so custom prompts keep working.
//
//		MSYS2 and Git Bash get CHERE_INVOKING=1, which stops /etc/profile
//		from changing to $HOME, so they start in the directory we ask for.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "options.h"
#include "shells.h"

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define SH_MAX  32

// Windows PowerShell's own console: its shortcut draws DarkYellow on
// DarkMagenta and recolours those two to near-white on this blue.
#define SH_PS_STYLE  "fg=#eeedf0,bg=#012456"

// Shell families, for quoting a command typed into a restored pane.
#define SH_KIND_POSIX  0  // bash, sh, zsh: single quotes, ' as '\''
#define SH_KIND_CMD    1  // cmd.exe: double quotes
#define SH_KIND_PS     2  // PowerShell: single quotes, ' as ''

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

/** One MSYS2 environment. */
typedef struct
{
	const char *name;     // profile name, also the prefix folder under the MSYS2 root
	const char *msystem;  // value of MSYSTEM
	const char *title;    // chooser label, as in MSYS2's start menu
	char        key;      // chooser shortcut
	int         arm64;    // needs an ARM64 host to run its programs
} sh_msys_env;

/** An AI coding assistant that runs in a terminal. */
typedef struct
{
	const char *name;   // profile name, also the program's name
	const char *title;  // chooser label
	char        key;    // chooser shortcut (the shells keep the obvious letters)
} sh_ai_tool;

typedef BOOL ( WINAPI *sh_wow64_fn )( HANDLE, USHORT *, USHORT * );

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static sh_profile sh_list[SH_MAX];
static int        sh_n;
static char       sh_builtin_default[32];  // default when default-profile is unset

// MSYS2 environments in the order of MSYS2's documentation.  CLANG32 has been
// retired upstream but older installs may still have it.
static const sh_msys_env sh_msys_envs[] =
{
	{ "msys",       "MSYS",       "MSYS2 MSYS",       's', 0 },
	{ "ucrt64",     "UCRT64",     "MSYS2 UCRT64",     'u', 0 },
	{ "clang64",    "CLANG64",    "MSYS2 CLANG64",    'a', 0 },
	{ "clangarm64", "CLANGARM64", "MSYS2 CLANGARM64", 'r', 1 },
	{ "mingw64",    "MINGW64",    "MSYS2 MINGW64",    'm', 0 },
	{ "mingw32",    "MINGW32",    "MSYS2 MINGW32",    'i', 0 },
	{ "clang32",    "CLANG32",    "MSYS2 CLANG32",    'k', 0 },
};

// AI assistants offered in the chooser when installed, each started straight
// in the new pane (closing the pane when it exits, like any command).
static const sh_ai_tool sh_ai_tools[] =
{
	{ "claude",   "Claude Code",        'd' },
	{ "codex",    "Codex CLI",          'x' },
	{ "gemini",   "Gemini CLI",         'n' },
	{ "copilot",  "GitHub Copilot CLI", 'o' },
	{ "aider",    "Aider",              'e' },
	{ "opencode", "OpenCode",           'z' },
	{ "qwen",     "Qwen Code",          'q' },
};

// Which MSYS2 environment is the default (and what "msys2" means), best first.
static const char *sh_msys_preference[] =
{
	"mingw64", "ucrt64", "clang64", "clangarm64", "mingw32", "clang32", "msys"
};

static const char sh_ps_hook[] =
	"$global:__wtmux_prompt = $function:prompt\n"
	"function global:prompt {\n"
	"  $l = $executionContext.SessionState.Path.CurrentLocation\n"
	"  if ($l.Provider.Name -eq 'FileSystem') {\n"
	"    [System.IO.Directory]::SetCurrentDirectory($l.ProviderPath)\n"
	"  }\n"
	"  & $global:__wtmux_prompt\n"
	"}\n";

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static int sh_file_exists( const char *path );
static int sh_dir_has_programs( const char *dir );
static int sh_reg_string( HKEY root, const wchar_t *key, const wchar_t *value, REGSAM view, char *out, size_t size );
static int sh_find_installed( const wchar_t *name_prefix, char *out, size_t size );
static int sh_msys2_root( char *out, size_t size );
static int sh_git_check( const char *root );
static int sh_git_root( char *out, size_t size );
static const char *sh_git_msystem( const char *root );
static int sh_search_path( const wchar_t *exe, char *out, size_t size );
static int sh_host_arm64( void );
static int sh_wsl_has_distro( void );
static void sh_add_msys2( void );
static void sh_add_gitbash( void );
static int sh_find_ai_tool( const char *name, char *out, size_t size );
static void sh_add_ai_tools( void );
static void sh_env_path( const char *var, const char *fallback, const char *suffix, char *out, size_t size );
static char *sh_base64_utf16( const char *s );
static char sh_free_key( char want );
static int sh_key_used( char k );
static void sh_free_profile( sh_profile *p );
static char **sh_split_cmdline( const char *s, int *argc );
static int sh_ps_quote_len( const char *p );
static int sh_add_arg( util_buf *b, const char *arg, int kind );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Test whether a file exists.
  * @param  path UTF-8 path.
  * @retval 1 if it exists and is not a directory.
  */
static int sh_file_exists( const char *path )
{
	wchar_t *w = util_to_wide( path );
	DWORD a = GetFileAttributesW( w );

	free( w );
	return a != INVALID_FILE_ATTRIBUTES && ( a & FILE_ATTRIBUTE_DIRECTORY ) == 0;
}

/**
  * @brief  Test whether a folder holds at least one program (*.exe).
  *
  * An MSYS2 environment counts as installed only when packages have put
  * programs into its bin folder; the empty prefix folders a fresh install
  * creates do not count.
  *
  * @param  dir UTF-8 folder path.
  * @retval 1 if it contains an .exe file.
  */
static int sh_dir_has_programs( const char *dir )
{
	WIN32_FIND_DATAW fd;
	wchar_t *w;
	char *pat;
	HANDLE h;

	pat = util_printf( "%s\\*.exe", dir );
	w = util_to_wide( pat );
	free( pat );
	h = FindFirstFileW( w, &fd );
	free( w );
	if ( h == INVALID_HANDLE_VALUE )
	{
		return 0;
	}
	FindClose( h );
	return 1;
}

/**
  * @brief  Read a string value from the registry.
  * @param  root HKEY_LOCAL_MACHINE or HKEY_CURRENT_USER.
  * @param  key Subkey path.
  * @param  value Value name.
  * @param  view KEY_WOW64_64KEY, KEY_WOW64_32KEY or 0.
  * @param  out Receives the UTF-8 value without a trailing backslash.
  * @param  size Size of out.
  * @retval 1 if found and non-empty, 0 otherwise.
  */
static int sh_reg_string( HKEY root, const wchar_t *key, const wchar_t *value, REGSAM view, char *out, size_t size )
{
	wchar_t buf[MAX_PATH * 2];
	DWORD type, n = sizeof buf - sizeof buf[0];
	HKEY h;
	char *s;
	size_t len;
	LONG rc;

	if ( RegOpenKeyExW( root, key, 0, KEY_READ | view, &h ) != ERROR_SUCCESS )
	{
		return 0;
	}
	rc = RegQueryValueExW( h, value, NULL, &type, (LPBYTE)buf, &n );
	RegCloseKey( h );
	if ( rc != ERROR_SUCCESS || ( type != REG_SZ && type != REG_EXPAND_SZ ) || n < sizeof buf[0] )
	{
		return 0;
	}
	buf[n / sizeof buf[0]] = 0;
	s = util_from_wide( buf );
	len = strlen( s );
	while ( len > 3 && ( s[len - 1] == '\\' || s[len - 1] == '/' ) )
	{
		s[--len] = '\0';
	}
	util_strlcpy( out, s, size );
	free( s );
	return out[0] != '\0';
}

/**
  * @brief  Find an installed program's folder from Windows' list of
  *         installed programs (the Uninstall registry keys).
  * @param  name_prefix Start of the DisplayName, e.g. L"MSYS2".
  * @param  out Receives the InstallLocation.
  * @param  size Size of out.
  * @retval 1 if found, 0 otherwise.
  */
static int sh_find_installed( const wchar_t *name_prefix, char *out, size_t size )
{
	static const wchar_t uninstall[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
	static const REGSAM views[] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
	HKEY roots[2] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }, h;
	wchar_t sub[256], path[400], name[256];
	DWORD i, n, type, nb;
	size_t plen = wcslen( name_prefix );
	int r, v;

	for ( r = 0; r < 2; r++ )
	{
		for ( v = 0; v < 2; v++ )
		{
			if ( RegOpenKeyExW( roots[r], uninstall, 0, KEY_READ | views[v], &h ) != ERROR_SUCCESS )
			{
				continue;
			}
			for ( i = 0; ; i++ )
			{
				n = UTIL_ARRAY_LEN( sub );
				if ( RegEnumKeyExW( h, i, sub, &n, NULL, NULL, NULL, NULL ) != ERROR_SUCCESS )
				{
					break;
				}
				_snwprintf( path, UTIL_ARRAY_LEN( path ), L"%ls\\%ls", uninstall, sub );
				path[UTIL_ARRAY_LEN( path ) - 1] = 0;
				nb = sizeof name - sizeof name[0];
				name[0] = 0;
				{
					HKEY k;

					if ( RegOpenKeyExW( roots[r], path, 0, KEY_READ | views[v], &k ) == ERROR_SUCCESS )
					{
						if ( RegQueryValueExW( k, L"DisplayName", NULL, &type, (LPBYTE)name, &nb ) != ERROR_SUCCESS
						  || type != REG_SZ )
						{
							name[0] = 0;
						}
						else
						{
							name[nb / sizeof name[0]] = 0;
						}
						RegCloseKey( k );
					}
				}
				if ( wcsncmp( name, name_prefix, plen ) == 0
				  && sh_reg_string( roots[r], path, L"InstallLocation", views[v], out, size ) )
				{
					RegCloseKey( h );
					return 1;
				}
			}
			RegCloseKey( h );
		}
	}
	return 0;
}

/**
  * @brief  Locate the MSYS2 installation.
  *
  * In order: %WTMUX_MSYS2_ROOT%, the MSYS2 entry in the installed-programs
  * list (covers installs on other drives or folders), then the usual
  * default folders.  A candidate counts only if it has usr\bin\bash.exe.
  *
  * @param  out Receives the root folder.
  * @param  size Size of out.
  * @retval 1 if found, 0 otherwise.
  */
static int sh_msys2_root( char *out, size_t size )
{
	static const char *defaults[] = { "\\msys64", "\\tools\\msys64", "\\msys32" };
	char cand[MAX_PATH * 3], bash[MAX_PATH * 3 + 32];
	const char *env = getenv( "WTMUX_MSYS2_ROOT" ), *drive = getenv( "SystemDrive" );
	size_t i;

	if ( env != NULL && *env != '\0' )
	{
		util_strlcpy( out, env, size );
		snprintf( bash, sizeof bash, "%s\\usr\\bin\\bash.exe", out );
		return sh_file_exists( bash );
	}
	if ( sh_find_installed( L"MSYS2", cand, sizeof cand ) )
	{
		snprintf( bash, sizeof bash, "%s\\usr\\bin\\bash.exe", cand );
		if ( sh_file_exists( bash ) )
		{
			util_strlcpy( out, cand, size );
			return 1;
		}
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( defaults ); i++ )
	{
		snprintf( cand, sizeof cand, "%s%s", drive != NULL ? drive : "C:", defaults[i] );
		snprintf( bash, sizeof bash, "%s\\usr\\bin\\bash.exe", cand );
		if ( sh_file_exists( bash ) )
		{
			util_strlcpy( out, cand, size );
			return 1;
		}
	}
	return 0;
}

/**
  * @brief  Test whether a folder is a Git for Windows install with Git Bash.
  *
  * An MSYS2 install also has usr\bin\bash.exe and may have git in it;
  * git-bash.exe or cmd\git.exe is what only Git for Windows has.
  *
  * @param  root Candidate root folder.
  * @retval 1 if it is Git for Windows and has bash.
  */
static int sh_git_check( const char *root )
{
	char *bash, *launcher, *wrapper;
	int ok;

	bash = util_printf( "%s\\usr\\bin\\bash.exe", root );
	launcher = util_printf( "%s\\git-bash.exe", root );
	wrapper = util_printf( "%s\\cmd\\git.exe", root );
	ok = sh_file_exists( bash ) && ( sh_file_exists( launcher ) || sh_file_exists( wrapper ) );
	free( bash );
	free( launcher );
	free( wrapper );
	return ok;
}

/**
  * @brief  Locate Git for Windows (for Git Bash).
  *
  * In order: %WTMUX_GIT_ROOT%, the installer's registry entry (machine
  * wide in the 64- and 32-bit views, then per user), the usual install
  * folders (Program Files, per-user, Scoop), and finally git.exe on PATH,
  * which is how a portable Git unpacked anywhere is found.
  *
  * @param  out Receives the root folder.
  * @param  size Size of out.
  * @retval 1 if found, 0 otherwise.
  */
static int sh_git_root( char *out, size_t size )
{
	static const REGSAM views[] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY, 0 };
	static const char *dirs[][2] =
	{
		{ "ProgramFiles",      "\\Git" },
		{ "ProgramW6432",      "\\Git" },
		{ "ProgramFiles(x86)", "\\Git" },
		{ "LOCALAPPDATA",      "\\Programs\\Git" },
		{ "SCOOP",             "\\apps\\git\\current" },
		{ "USERPROFILE",       "\\scoop\\apps\\git\\current" },
	};
	HKEY roots[3] = { HKEY_LOCAL_MACHINE, HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER };
	char cand[MAX_PATH * 3], *bash, *p;
	const char *env = getenv( "WTMUX_GIT_ROOT" ), *v;
	size_t i, len;
	int ok;

	if ( env != NULL && *env != '\0' )
	{
		// An explicit choice only needs a bash to run.
		util_strlcpy( out, env, size );
		len = strlen( out );
		while ( len > 3 && ( out[len - 1] == '\\' || out[len - 1] == '/' ) )
		{
			out[--len] = '\0';
		}
		bash = util_printf( "%s\\usr\\bin\\bash.exe", out );
		ok = sh_file_exists( bash );
		free( bash );
		return ok;
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( views ); i++ )
	{
		if ( sh_reg_string( roots[i], L"Software\\GitForWindows", L"InstallPath", views[i], cand, sizeof cand )
		  && sh_git_check( cand ) )
		{
			util_strlcpy( out, cand, size );
			return 1;
		}
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( dirs ); i++ )
	{
		// Skip unset variables: an empty prefix would test a folder in
		// the root of the current drive.
		v = getenv( dirs[i][0] );
		if ( v == NULL || *v == '\0' )
		{
			continue;
		}
		snprintf( cand, sizeof cand, "%s%s", v, dirs[i][1] );
		if ( sh_git_check( cand ) )
		{
			util_strlcpy( out, cand, size );
			return 1;
		}
	}
	if ( sh_search_path( L"git.exe", cand, sizeof cand ) )
	{
		// git.exe sits in cmd, bin or mingw64\bin under the root: try one
		// and two folders above the one it is in.
		for ( i = 0; i < 3; i++ )
		{
			p = strrchr( cand, '\\' );
			if ( p == NULL || p - cand < 3 )
			{
				break;
			}
			*p = '\0';
			if ( i > 0 && sh_git_check( cand ) )
			{
				util_strlcpy( out, cand, size );
				return 1;
			}
		}
	}
	return 0;
}

/**
  * @brief  The MSYSTEM a Git for Windows install needs.
  *
  * 64-bit Git keeps its programs in mingw64, 32-bit Git in mingw32 and the
  * ARM64 build in clangarm64.  /etc/profile puts the folder matching
  * MSYSTEM on PATH, so a wrong value leaves bash without git.
  *
  * @param  root Git for Windows root folder.
  * @retval The MSYSTEM value, MINGW64 if no git.exe is found.
  */
static const char *sh_git_msystem( const char *root )
{
	static const char *envs[][2] =
	{
		{ "clangarm64", "CLANGARM64" },
		{ "mingw64",    "MINGW64" },
		{ "mingw32",    "MINGW32" },
	};
	char *git;
	size_t i;
	int ok;

	for ( i = 0; i < UTIL_ARRAY_LEN( envs ); i++ )
	{
		git = util_printf( "%s\\%s\\bin\\git.exe", root, envs[i][0] );
		ok = sh_file_exists( git );
		free( git );
		if ( ok )
		{
			return envs[i][1];
		}
	}
	return "MINGW64";
}

/**
  * @brief  Find a program on PATH.
  * @param  exe Program file name, e.g. L"pwsh.exe".
  * @param  out Receives the full path.
  * @param  size Size of out.
  * @retval 1 if found, 0 otherwise.
  */
static int sh_search_path( const wchar_t *exe, char *out, size_t size )
{
	wchar_t buf[MAX_PATH];
	DWORD r;
	char *s;

	// A result of MAX_PATH or more is the size needed, and buf is unwritten.
	r = SearchPathW( NULL, exe, NULL, MAX_PATH, buf, NULL );
	if ( r == 0 || r >= MAX_PATH )
	{
		return 0;
	}
	s = util_from_wide( buf );
	util_strlcpy( out, s, size );
	free( s );
	return 1;
}

/**
  * @brief  Whether this PC has an ARM64 processor.
  *
  * IsWow64Process2 reports the native machine even for an emulated x64
  * process; it is looked up at run time because older Windows 10 lacks it.
  *
  * @retval 1 on ARM64 Windows.
  */
static int sh_host_arm64( void )
{
	USHORT proc = 0, native = 0;
	SYSTEM_INFO si;
	sh_wow64_fn fn = NULL;
	FARPROC fp = GetProcAddress( GetModuleHandleW( L"kernel32.dll" ), "IsWow64Process2" );

	if ( fp != NULL )
	{
		memcpy( &fn, &fp, sizeof fp );
		if ( fn( GetCurrentProcess(), &proc, &native ) )
		{
			return native == 0xAA64;  // IMAGE_FILE_MACHINE_ARM64
		}
	}
	GetNativeSystemInfo( &si );
	return si.wProcessorArchitecture == 12;  // PROCESSOR_ARCHITECTURE_ARM64
}

/**
  * @brief  Whether at least one WSL distribution is installed.
  *
  * wsl.exe exists on every recent Windows 10 even without WSL set up, so
  * the registered distributions are what decides.
  *
  * @retval 1 if a distribution is registered for this user.
  */
static int sh_wsl_has_distro( void )
{
	wchar_t sub[128];
	DWORD n = UTIL_ARRAY_LEN( sub );
	HKEY h;
	LONG rc;

	if ( RegOpenKeyExW( HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Lxss", 0,
	                    KEY_READ, &h ) != ERROR_SUCCESS )
	{
		return 0;
	}
	rc = RegEnumKeyExW( h, 0, sub, &n, NULL, NULL, NULL, NULL );
	RegCloseKey( h );
	return rc == ERROR_SUCCESS;
}

/**
  * @brief  Add a profile for every installed MSYS2 environment.
  * @retval None.
  */
static void sh_add_msys2( void )
{
	char root[MAX_PATH * 3], bash[MAX_PATH * 3 + 32], bin[MAX_PATH * 3 + 32];
	char cmd[MAX_PATH * 3 + 64], run[MAX_PATH * 3 + 64], msystem[32];
	char *env[2];
	int arm64 = sh_host_arm64();
	size_t i;

	if ( !sh_msys2_root( root, sizeof root ) )
	{
		return;
	}
	snprintf( bash, sizeof bash, "%s\\usr\\bin\\bash.exe", root );
	snprintf( cmd, sizeof cmd, "\"%s\" --login -i", bash );
	snprintf( run, sizeof run, "\"%s\" --login -c %%s", bash );
	for ( i = 0; i < UTIL_ARRAY_LEN( sh_msys_envs ); i++ )
	{
		// MSYS is the base system and always there; the others need
		// programs in their own bin folder, and CLANGARM64 an ARM64 PC.
		if ( i > 0 )
		{
			snprintf( bin, sizeof bin, "%s\\%s\\bin", root, sh_msys_envs[i].name );
			if ( !sh_dir_has_programs( bin ) || ( sh_msys_envs[i].arm64 && !arm64 ) )
			{
				continue;
			}
		}
		snprintf( msystem, sizeof msystem, "MSYSTEM=%s", sh_msys_envs[i].msystem );
		env[0] = msystem;
		env[1] = "CHERE_INVOKING=1";
		sh_define( sh_msys_envs[i].name, sh_msys_envs[i].title, sh_msys_envs[i].key, cmd, run, env, 2 );
	}
	for ( i = 0; i < UTIL_ARRAY_LEN( sh_msys_preference ); i++ )
	{
		if ( sh_find( sh_msys_preference[i] ) != NULL )
		{
			util_strlcpy( sh_builtin_default, sh_msys_preference[i], sizeof sh_builtin_default );
			break;
		}
	}
}

/**
  * @brief  Add the Git Bash profile if Git for Windows is installed.
  *
  * usr\bin\bash.exe is started directly, not git-bash.exe, which would
  * open a mintty window of its own instead of running in the pane.
  *
  * @retval None.
  */
static void sh_add_gitbash( void )
{
	char root[MAX_PATH * 3], cmd[MAX_PATH * 3 + 64], run[MAX_PATH * 3 + 64], msystem[32];
	char *env[2];

	if ( !sh_git_root( root, sizeof root ) )
	{
		return;
	}
	snprintf( cmd, sizeof cmd, "\"%s\\usr\\bin\\bash.exe\" --login -i", root );
	snprintf( run, sizeof run, "\"%s\\usr\\bin\\bash.exe\" --login -c %%s", root );
	snprintf( msystem, sizeof msystem, "MSYSTEM=%s", sh_git_msystem( root ) );
	env[0] = msystem;
	env[1] = "CHERE_INVOKING=1";
	sh_define( "gitbash", "Git Bash", 'g', cmd, run, env, 2 );
}

/**
  * @brief  Find an AI assistant's program: on PATH, else where its installer
  *         usually puts it.
  *
  * npm installs a .cmd launcher (in %APPDATA%\npm), native installers and
  * pipx an .exe (Claude Code's in %USERPROFILE%\.local\bin).
  *
  * @param  name Program name without extension.
  * @param  out Receives the full path.
  * @param  size Size of out.
  * @retval 1 if found (out ends in .exe, .cmd or .bat), 0 otherwise.
  */
static int sh_find_ai_tool( const char *name, char *out, size_t size )
{
	static const char *exts[] = { ".exe", ".cmd", ".bat" };
	static const struct { const char *var, *dir; } dirs[] =
	{
		{ "USERPROFILE", "\\.local\\bin\\" }, { "APPDATA", "\\npm\\" },
	};
	char file[64];
	const char *v;
	wchar_t *w;
	size_t i, k;
	int found;

	for ( i = 0; i < UTIL_ARRAY_LEN( exts ); i++ )
	{
		snprintf( file, sizeof file, "%s%s", name, exts[i] );
		w = util_to_wide( file );
		found = sh_search_path( w, out, size );
		free( w );
		for ( k = 0; k < UTIL_ARRAY_LEN( dirs ) && !found; k++ )
		{
			v = getenv( dirs[k].var );
			if ( v != NULL && *v != '\0' )
			{
				snprintf( out, size, "%s%s%s", v, dirs[k].dir, file );
				found = sh_file_exists( out );
			}
		}
		if ( found )
		{
			return 1;
		}
	}
	return 0;
}

/**
  * @brief  Add a profile for each AI assistant that is installed.
  *
  * A .cmd or .bat launcher cannot be started directly, so it runs through
  * cmd /s /c, which keeps the quoted path intact.  The run template adds
  * the command given with -S (split-window -S claude "--continue").
  *
  * @retval None.
  */
static void sh_add_ai_tools( void )
{
	char path[MAX_PATH * 3], comspec[MAX_PATH * 3], cmd[MAX_PATH * 6 + 64], run[MAX_PATH * 6 + 64];
	size_t i, n;

	sh_env_path( "ComSpec", "C:\\Windows\\System32\\cmd.exe", "", comspec, sizeof comspec );
	for ( i = 0; i < UTIL_ARRAY_LEN( sh_ai_tools ); i++ )
	{
		if ( !sh_find_ai_tool( sh_ai_tools[i].name, path, sizeof path ) )
		{
			continue;
		}
		n = strlen( path );
		if ( n > 4 && util_strcasecmp( path + n - 4, ".exe" ) == 0 )
		{
			snprintf( cmd, sizeof cmd, "\"%s\"", path );
			snprintf( run, sizeof run, "\"%s\" %%r", path );
		}
		else
		{
			snprintf( cmd, sizeof cmd, "\"%s\" /d /s /c \"\"%s\"\"", comspec, path );
			snprintf( run, sizeof run, "\"%s\" /d /s /c \"\"%s\" %%r\"", comspec, path );
		}
		sh_define( sh_ai_tools[i].name, sh_ai_tools[i].title, sh_ai_tools[i].key, cmd, run, NULL, 0 );
		sh_list[sh_n - 1].ai = 1;
	}
}

/**
  * @brief  Build a path from an environment variable plus a suffix.
  * @param  var Variable name, e.g. "SystemRoot".
  * @param  fallback Value if the variable is not set.
  * @param  suffix Text appended.
  * @param  out Receives the path.
  * @param  size Size of out.
  * @retval None.
  */
static void sh_env_path( const char *var, const char *fallback, const char *suffix, char *out, size_t size )
{
	const char *v = getenv( var );
	char *s;

	s = util_printf( "%s%s", v != NULL && *v != '\0' ? v : fallback, suffix );
	util_strlcpy( out, s, size );
	free( s );
}

/**
  * @brief  Base64 of the UTF-16LE encoding of a string (-EncodedCommand).
  * @param  s UTF-8 text.
  * @retval Newly allocated base64 text.
  */
static char *sh_base64_utf16( const char *s )
{
	static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	wchar_t *w = util_to_wide( s );
	size_t n = wcslen( w ) * 2, i;
	unsigned char *b = util_malloc( n + 2 );
	util_buf out;
	uint32_t v;

	for ( i = 0; i < n / 2; i++ )
	{
		b[i * 2] = (unsigned char)( w[i] & 0xFF );
		b[i * 2 + 1] = (unsigned char)( ( w[i] >> 8 ) & 0xFF );
	}
	free( w );
	util_buf_init( &out );
	for ( i = 0; i < n; i += 3 )
	{
		v = (uint32_t)b[i] << 16;
		if ( i + 1 < n )
		{
			v |= (uint32_t)b[i + 1] << 8;
		}
		if ( i + 2 < n )
		{
			v |= b[i + 2];
		}
		util_buf_addc( &out, tab[( v >> 18 ) & 63] );
		util_buf_addc( &out, tab[( v >> 12 ) & 63] );
		util_buf_addc( &out, i + 1 < n ? tab[( v >> 6 ) & 63] : '=' );
		util_buf_addc( &out, i + 2 < n ? tab[v & 63] : '=' );
	}
	free( b );
	return util_buf_detach( &out );
}

/**
  * @brief  Pick a chooser shortcut not used by another profile.
  * @param  want Preferred key, 0 for none.
  * @retval The key, or a free digit, or 0.
  */
static char sh_free_key( char want )
{
	char k;

	if ( want != 0 && !sh_key_used( want ) )
	{
		return want;
	}
	for ( k = '1'; k <= '9'; k++ )
	{
		if ( !sh_key_used( k ) )
		{
			return k;
		}
	}
	return 0;
}

/**
  * @brief  Test whether a chooser shortcut is taken.
  * @param  k Key.
  * @retval 1 if a profile uses it.
  */
static int sh_key_used( char k )
{
	int i;

	for ( i = 0; i < sh_n; i++ )
	{
		if ( sh_list[i].key == k )
		{
			return 1;
		}
	}
	return 0;
}

/**
  * @brief  Free the strings owned by a profile.
  * @param  p Profile.
  * @retval None.
  */
static void sh_free_profile( sh_profile *p )
{
	int i;

	free( p->cmdline );
	free( p->run );
	for ( i = 0; i < p->nenv; i++ )
	{
		free( p->env[i] );
	}
	free( p->env );
	memset( p, 0, sizeof *p );
}

/**
  * @brief  Split a Windows command line into arguments.
  *
  * Uses the Microsoft C runtime's rules, which is how the program itself
  * read them: spaces separate arguments outside quotes; 2n backslashes
  * before a quote give n backslashes and the quote opens or closes, 2n+1
  * give n backslashes and a literal quote; other backslashes are literal;
  * "" inside quotes is a literal quote.  The first argument (the program)
  * only knows quotes, no escapes.
  *
  * @param  s Command line, UTF-8.
  * @param  argc Receives the number of arguments.
  * @retval Newly allocated array of newly allocated strings.
  */
static char **sh_split_cmdline( const char *s, int *argc )
{
	char **argv = NULL;
	util_buf b;
	int n = 0, quoted, slashes, i;

	for ( ;; )
	{
		while ( *s == ' ' || *s == '\t' )
		{
			s++;
		}
		if ( *s == '\0' )
		{
			break;
		}
		util_buf_init( &b );
		quoted = 0;
		while ( *s != '\0' && ( quoted || ( *s != ' ' && *s != '\t' ) ) )
		{
			if ( *s == '\\' && n > 0 )
			{
				for ( slashes = 0; *s == '\\'; s++ )
				{
					slashes++;
				}
				for ( i = 0; i < ( *s == '"' ? slashes / 2 : slashes ); i++ )
				{
					util_buf_addc( &b, '\\' );
				}
				if ( *s == '"' && slashes % 2 == 1 )
				{
					util_buf_addc( &b, '"' );
					s++;
				}
			}
			else if ( *s == '"' )
			{
				if ( quoted && s[1] == '"' && n > 0 )
				{
					util_buf_addc( &b, '"' );
					s += 2;
				}
				else
				{
					quoted = !quoted;
					s++;
				}
			}
			else
			{
				util_buf_addc( &b, *s++ );
			}
		}
		argv = util_realloc( argv, (size_t)( n + 1 ) * sizeof *argv );
		argv[n++] = util_buf_detach( &b );
	}
	*argc = n;
	return argv;
}

/**
  * @brief  Whether a UTF-8 position starts one of PowerShell's single quotes.
  *
  * PowerShell treats the typographic quotes U+2018..U+201B exactly like
  * the ASCII apostrophe, so each of them can end a '...' string.
  *
  * @param  p Position in the argument.
  * @retval Length of the quote character (1 or 3), or 0.
  */
static int sh_ps_quote_len( const char *p )
{
	const unsigned char *u = (const unsigned char *)p;

	if ( u[0] == '\'' )
	{
		return 1;
	}
	if ( u[0] == 0xE2 && u[1] == 0x80 && u[2] >= 0x98 && u[2] <= 0x9B )
	{
		return 3;
	}
	return 0;
}

/**
  * @brief  Append a space and one argument, quoted for a shell if needed.
  *
  * The text is typed into an interactive shell, so the quoting must make
  * the shell hand the program exactly this argument: nothing expanded
  * again (arguments are what the program already received), nothing split,
  * nothing run.  Where a shell has no reliable way to do that, the argument
  * is refused and the command is not retyped at all:
  *
  *   any shell    control characters (a CR would end the line early, TAB
  *                completes, others are editing keys);
  *   cmd          ", % and ! (cmd ends a "..." at every quote, and expands
  *                %VAR% and !VAR! even inside quotes);
  *   PowerShell   " and empty arguments (Windows PowerShell 5.1 drops or
  *                mangles them when it starts a program).
  *
  * @param  b Buffer.
  * @param  arg Argument.
  * @param  kind SH_KIND_*.
  * @retval 0 on success, -1 if the argument cannot be typed safely.
  */
static int sh_add_arg( util_buf *b, const char *arg, int kind )
{
	const unsigned char *u;
	const char *safe, *p;
	int bare = 1, slashes, i, n;

	for ( u = (const unsigned char *)arg; *u != '\0'; u++ )
	{
		if ( *u < 0x20 || *u == 0x7F || ( u[0] == 0xC2 && u[1] >= 0x80 && u[1] <= 0x9F ) )
		{
			return -1;
		}
	}
	if ( ( kind == SH_KIND_CMD && strpbrk( arg, "\"%!" ) != NULL )
	  || ( kind == SH_KIND_PS && ( *arg == '\0' || strchr( arg, '"' ) != NULL ) ) )
	{
		return -1;
	}
	safe = kind == SH_KIND_POSIX ? "-_./:@=+,%" : kind == SH_KIND_PS ? "-_./:\\=+@" : "-_./:\\=+,@#$~";
	for ( p = arg; *p != '\0'; p++ )
	{
		if ( !( ( *p >= 'a' && *p <= 'z' ) || ( *p >= 'A' && *p <= 'Z' ) || ( *p >= '0' && *p <= '9' )
		     || strchr( safe, *p ) != NULL
		     // Non-ASCII is plain text to bash and cmd, but PowerShell has
		     // look-alike quotes and dashes, so it always gets '...'.
		     || ( (unsigned char)*p >= 0x80 && kind != SH_KIND_PS ) ) )
		{
			bare = 0;
			break;
		}
	}
	if ( *arg == '\0'
	  || ( kind == SH_KIND_PS && *arg == '@' )      // splatting
	  || ( kind == SH_KIND_POSIX && *arg == '=' )   // zsh: =cmd expands to a path
	  // Windows PowerShell splits "-a.b" and "-a:b" into two arguments for
	  // a program; quoted it passes them whole.
	  || ( kind == SH_KIND_PS && *arg == '-' && strpbrk( arg, ".:" ) != NULL ) )
	{
		bare = 0;
	}
	util_buf_addc( b, ' ' );
	if ( bare )
	{
		util_buf_adds( b, arg );
		return 0;
	}
	if ( kind == SH_KIND_CMD )
	{
		// No quotes inside (refused above), so only backslashes before the
		// closing quote need doubling for the C runtime's argument rules.
		util_buf_addc( b, '"' );
		util_buf_adds( b, arg );
		for ( slashes = 0, p = arg + strlen( arg ); p > arg && p[-1] == '\\'; p-- )
		{
			slashes++;
		}
		for ( i = 0; i < slashes; i++ )
		{
			util_buf_addc( b, '\\' );
		}
		util_buf_addc( b, '"' );
		return 0;
	}
	util_buf_addc( b, '\'' );
	for ( p = arg; *p != '\0'; p += n )
	{
		n = kind == SH_KIND_PS ? sh_ps_quote_len( p ) : 0;
		if ( n > 0 )
		{
			// Doubling a quote, of any of the four kinds, makes it literal.
			util_buf_add( b, p, (size_t)n );
			util_buf_add( b, p, (size_t)n );
		}
		else if ( *p == '\'' )
		{
			util_buf_adds( b, "'\\''" );  // POSIX: close, escaped quote, reopen
			n = 1;
		}
		else
		{
			util_buf_addc( b, *p );
			n = 1;
		}
	}
	util_buf_addc( b, '\'' );
	return 0;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void sh_init( void )
{
	char path[MAX_PATH * 3], cmd[MAX_PATH * 3 + 64], run[MAX_PATH * 3 + 64];
	int have_pwsh = 0;

	sh_add_msys2();

	sh_env_path( "ComSpec", "C:\\Windows\\System32\\cmd.exe", "", path, sizeof path );
	snprintf( cmd, sizeof cmd, "\"%s\"", path );
	snprintf( run, sizeof run, "\"%s\" /c %%r", path );
	sh_define( "cmd", "Command Prompt", 'c', cmd, run, NULL, 0 );

	// PowerShell 7: the standard install folder, else wherever PATH finds it
	// (Microsoft Store and preview installs).
	sh_env_path( "ProgramFiles", "C:\\Program Files", "\\PowerShell\\7\\pwsh.exe", path, sizeof path );
	if ( sh_file_exists( path ) || sh_search_path( L"pwsh.exe", path, sizeof path ) )
	{
		snprintf( cmd, sizeof cmd, "\"%s\" -NoLogo", path );
		snprintf( run, sizeof run, "\"%s\" -NoLogo -Command %%r", path );
		sh_define( "pwsh", "PowerShell 7", 'p', cmd, run, NULL, 0 );
		sh_list[sh_n - 1].ps_hook = 1;
		have_pwsh = 1;
	}

	sh_env_path( "SystemRoot", "C:\\Windows", "\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",
	             path, sizeof path );
	if ( sh_file_exists( path ) )
	{
		snprintf( cmd, sizeof cmd, "\"%s\" -NoLogo", path );
		snprintf( run, sizeof run, "\"%s\" -NoLogo -Command %%r", path );
		sh_define( "powershell", "Windows PowerShell", have_pwsh ? 'w' : 'p', cmd, run, NULL, 0 );
		sh_list[sh_n - 1].ps_hook = 1;
		util_strlcpy( sh_list[sh_n - 1].style, SH_PS_STYLE, sizeof sh_list[0].style );
	}

	sh_add_gitbash();

	sh_env_path( "SystemRoot", "C:\\Windows", "\\System32\\wsl.exe", path, sizeof path );
	if ( sh_file_exists( path ) && sh_wsl_has_distro() )
	{
		snprintf( cmd, sizeof cmd, "\"%s\"", path );
		snprintf( run, sizeof run, "\"%s\" -- bash -lc %%s", path );
		sh_define( "wsl", "WSL", 'l', cmd, run, NULL, 0 );
	}

	sh_add_ai_tools();
}

int sh_count( void )
{
	return sh_n;
}

const sh_profile *sh_get( int i )
{
	return ( i >= 0 && i < sh_n ) ? &sh_list[i] : NULL;
}

const sh_profile *sh_find( const char *name )
{
	int i;

	if ( name == NULL )
	{
		return NULL;
	}
	for ( i = 0; i < sh_n; i++ )
	{
		if ( util_strcasecmp( sh_list[i].name, name ) == 0 )
		{
			return &sh_list[i];
		}
	}
	// "msys2" was the single MSYS2 profile of earlier versions; older save
	// files and configs use it, so it means the preferred MSYS2 environment.
	if ( util_strcasecmp( name, "msys2" ) == 0 && sh_builtin_default[0] != '\0' )
	{
		return sh_find( sh_builtin_default );
	}
	return NULL;
}

const sh_profile *sh_default( void )
{
	const sh_profile *p = sh_find( opt_str( "default-profile" ) );

	if ( p != NULL )
	{
		return p;
	}
	p = sh_find( sh_builtin_default );
	if ( p != NULL )
	{
		return p;
	}
	return sh_n > 0 ? &sh_list[0] : NULL;
}

void sh_define( const char *name, const char *title, char key, const char *cmdline,
                const char *run, char **env, int nenv )
{
	sh_profile *p = NULL;
	char style[sizeof sh_list[0].style] = "";
	int i, ps_hook = 0;

	for ( i = 0; i < sh_n; i++ )
	{
		if ( util_strcasecmp( sh_list[i].name, name ) == 0 )
		{
			p = &sh_list[i];
			ps_hook = p->ps_hook;
			util_strlcpy( style, p->style, sizeof style );
			if ( key == 0 )
			{
				key = p->key;
			}
			sh_free_profile( p );
			break;
		}
	}
	if ( p == NULL )
	{
		if ( sh_n == SH_MAX )
		{
			return;
		}
		p = &sh_list[sh_n++];
		memset( p, 0, sizeof *p );
	}
	util_strlcpy( p->name, name, sizeof p->name );
	util_strlcpy( p->title, title != NULL && *title != '\0' ? title : name, sizeof p->title );
	p->key = 0;
	p->key = sh_free_key( key );
	p->cmdline = util_strdup( cmdline );
	p->run = run != NULL && *run != '\0' ? util_strdup( run ) : NULL;
	p->env = util_calloc( (size_t)( nenv > 0 ? nenv : 1 ), sizeof *p->env );
	for ( i = 0; i < nenv; i++ )
	{
		p->env[i] = util_strdup( env[i] );
	}
	p->nenv = nenv;
	// A redefinition of a PowerShell profile keeps the directory hook if the
	// command still runs PowerShell.
	p->ps_hook = ps_hook || strstr( cmdline, "powershell" ) != NULL || strstr( cmdline, "pwsh" ) != NULL;
	// ... and its colours.
	util_strlcpy( p->style, style, sizeof p->style );
}

int sh_set_style( const char *name, const char *style )
{
	int i;

	for ( i = 0; i < sh_n; i++ )
	{
		if ( util_strcasecmp( sh_list[i].name, name ) == 0 )
		{
			util_strlcpy( sh_list[i].style, style, sizeof sh_list[i].style );
			return 0;
		}
	}
	return -1;
}

int sh_remove( const char *name )
{
	int i;

	for ( i = 0; i < sh_n; i++ )
	{
		if ( util_strcasecmp( sh_list[i].name, name ) == 0 )
		{
			sh_free_profile( &sh_list[i] );
			memmove( &sh_list[i], &sh_list[i + 1], (size_t)( sh_n - i - 1 ) * sizeof sh_list[0] );
			sh_n--;
			return 0;
		}
	}
	return -1;
}

char *sh_command_line( const sh_profile *p, const char *command )
{
	util_buf b;
	const char *t;
	char *q, *enc;

	if ( command == NULL || *command == '\0' )
	{
		if ( p->ps_hook && opt_flag( "powershell-cwd-hook" ) )
		{
			enc = sh_base64_utf16( sh_ps_hook );
			q = util_printf( "%s -NoExit -EncodedCommand %s", p->cmdline, enc );
			free( enc );
			return q;
		}
		return util_strdup( p->cmdline );
	}
	if ( p->run == NULL )
	{
		return util_printf( "cmd.exe /c %s", command );
	}
	util_buf_init( &b );
	for ( t = p->run; *t != '\0'; t++ )
	{
		if ( t[0] == '%' && t[1] == 's' )
		{
			q = sh_quote( command );
			util_buf_adds( &b, q );
			free( q );
			t++;
		}
		else if ( t[0] == '%' && t[1] == 'r' )
		{
			util_buf_adds( &b, command );
			t++;
		}
		else if ( t[0] == '%' && t[1] == '%' )
		{
			util_buf_addc( &b, '%' );
			t++;
		}
		else
		{
			util_buf_addc( &b, *t );
		}
	}
	return util_buf_detach( &b );
}

wchar_t *sh_env_block( const sh_profile *p, const char *const *extra, int nextra )
{
	wchar_t *env = GetEnvironmentStringsW(), *e, *w, *block;
	char **list = NULL, *s;
	const char *add, *eq;
	size_t total = 1, len;
	int n = 0, i, j, k, nadd;

	for ( e = env; e != NULL && *e != 0; e += wcslen( e ) + 1 )
	{
		list = util_realloc( list, (size_t)( n + 1 ) * sizeof *list );
		list[n++] = util_from_wide( e );
	}
	if ( env != NULL )
	{
		FreeEnvironmentStringsW( env );
	}
	nadd = ( p != NULL ? p->nenv : 0 ) + nextra;
	for ( k = 0; k < nadd; k++ )
	{
		add = k < ( p != NULL ? p->nenv : 0 ) ? p->env[k] : extra[k - ( p != NULL ? p->nenv : 0 )];
		if ( add[0] == '\0' )
		{
			continue;  // an empty "VAR=value" argument; add + 1 would be past its end
		}
		eq = strchr( add + 1, '=' );
		if ( eq == NULL )
		{
			continue;
		}
		len = (size_t)( eq - add ) + 1;  // compare "NAME=" case-insensitively
		for ( i = 0; i < n; i++ )
		{
			if ( strlen( list[i] ) >= len && _strnicmp( list[i], add, len ) == 0 )
			{
				break;
			}
		}
		if ( i < n )
		{
			free( list[i] );
		}
		else
		{
			list = util_realloc( list, (size_t)( n + 1 ) * sizeof *list );
			i = n++;
		}
		list[i] = util_strdup( add );
	}
	for ( i = 0; i < n; i++ )
	{
		w = util_to_wide( list[i] );
		total += wcslen( w ) + 1;
		free( w );
	}
	block = util_malloc( total * sizeof *block );
	for ( i = 0, j = 0; i < n; i++ )
	{
		w = util_to_wide( list[i] );
		len = wcslen( w ) + 1;
		memcpy( block + j, w, len * sizeof *w );
		j += (int)len;
		free( w );
		s = list[i];
		free( s );
	}
	block[j] = 0;
	free( list );
	return block;
}

char *sh_quote( const char *s )
{
	util_buf b;
	int bs = 0;

	if ( *s != '\0' && strpbrk( s, " \t\"" ) == NULL )
	{
		return util_strdup( s );
	}
	util_buf_init( &b );
	util_buf_addc( &b, '"' );
	for ( ; *s != '\0'; s++ )
	{
		if ( *s == '\\' )
		{
			bs++;
			continue;
		}
		if ( *s == '"' )
		{
			// Backslashes before a quote are doubled, and the quote escaped.
			while ( bs-- > 0 )
			{
				util_buf_adds( &b, "\\\\" );
			}
			util_buf_adds( &b, "\\\"" );
			bs = 0;
			continue;
		}
		while ( bs > 0 )
		{
			util_buf_addc( &b, '\\' );
			bs--;
		}
		util_buf_addc( &b, *s );
	}
	// Trailing backslashes precede the closing quote, so double them.
	while ( bs-- > 0 )
	{
		util_buf_adds( &b, "\\\\" );
	}
	util_buf_addc( &b, '"' );
	return util_buf_detach( &b );
}

char *sh_retype_command( const char *shell_exe, const char *program, const char *cmdline )
{
	static const char *posix[] = { "bash", "sh", "zsh", "dash", "ksh", "mksh", "ash" };
	char **argv, *dot, base[64];
	util_buf b;
	int argc, kind = -1, i, rc = 0;
	size_t k;

	util_strlcpy( base, shell_exe, sizeof base );
	dot = strrchr( base, '.' );
	if ( dot != NULL && util_strcasecmp( dot, ".exe" ) == 0 )
	{
		*dot = '\0';
	}
	if ( util_strcasecmp( base, "cmd" ) == 0 )
	{
		kind = SH_KIND_CMD;
	}
	else if ( util_strcasecmp( base, "powershell" ) == 0 || util_strcasecmp( base, "pwsh" ) == 0 )
	{
		kind = SH_KIND_PS;
	}
	for ( k = 0; k < UTIL_ARRAY_LEN( posix ) && kind < 0; k++ )
	{
		if ( util_strcasecmp( base, posix[k] ) == 0 )
		{
			kind = SH_KIND_POSIX;
		}
	}
	// Other shells (fish, nushell, ...) quote differently: better not to
	// retype than to type something that runs another command.
	if ( kind < 0 )
	{
		return NULL;
	}
	argv = sh_split_cmdline( cmdline, &argc );
	util_buf_init( &b );
	// PowerShell runs a quoted program name only after &; a bare name
	// never needs quoting.
	util_buf_adds( &b, program );
	for ( i = 1; i < argc && rc == 0; i++ )
	{
		rc = sh_add_arg( &b, argv[i], kind );
	}
	for ( i = 0; i < argc; i++ )
	{
		free( argv[i] );
	}
	free( argv );
	if ( rc != 0 )
	{
		util_buf_free( &b );
		return NULL;
	}
	return util_buf_detach( &b );
}
