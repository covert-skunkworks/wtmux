//  Description:
//
//		clip.c -- Windows clipboard access for copy mode and paste.
//
//		OpenClipboard() fails while another program holds the clipboard
//		open (clipboard managers and remote-desktop clients do this briefly
//		all the time), so every open is retried for a short while before
//		giving up.
//
//		The clipboard is opened with a hidden message-only window as owner:
//		with a NULL owner EmptyClipboard() leaves the clipboard ownerless and
//		SetClipboardData() is documented to fail.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "clip.h"
#include "util.h"

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static HWND clip_owner;

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static int clip_open( void );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Open the clipboard, retrying while another program holds it.
  * @retval 0 on success, -1 on failure.
  */
static int clip_open( void )
{
	int i;

	for ( i = 0; i < 20; i++ )
	{
		if ( OpenClipboard( clip_owner ) )
		{
			return 0;
		}
		Sleep( 10 );
	}
	return -1;
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

int clip_init( void )
{
	clip_owner = CreateWindowExW( 0, L"STATIC", L"wtmux-clipboard", 0, 0, 0, 0, 0,
	                              HWND_MESSAGE, NULL, GetModuleHandleW( NULL ), NULL );
	return clip_owner != NULL ? 0 : -1;
}

int clip_set( const char *text )
{
	util_buf crlf;
	wchar_t *w, *dst;
	HGLOBAL mem;
	size_t n;
	const char *s;

	// The clipboard convention is CRLF; copy mode produces bare LF.
	util_buf_init( &crlf );
	for ( s = text; *s != '\0'; s++ )
	{
		if ( *s == '\n' && ( s == text || s[-1] != '\r' ) )
		{
			util_buf_addc( &crlf, '\r' );
		}
		util_buf_addc( &crlf, *s );
	}
	w = util_to_wide( crlf.data != NULL ? crlf.data : "" );
	util_buf_free( &crlf );
	n = ( wcslen( w ) + 1 ) * sizeof *w;

	mem = GlobalAlloc( GMEM_MOVEABLE, n );
	if ( mem == NULL )
	{
		free( w );
		return -1;
	}
	dst = GlobalLock( mem );
	if ( dst == NULL )
	{
		GlobalFree( mem );
		free( w );
		return -1;
	}
	memcpy( dst, w, n );
	GlobalUnlock( mem );
	free( w );

	if ( clip_open() != 0 )
	{
		GlobalFree( mem );
		return -1;
	}
	EmptyClipboard();
	if ( SetClipboardData( CF_UNICODETEXT, mem ) == NULL )
	{
		CloseClipboard();
		GlobalFree( mem );
		return -1;
	}
	// The clipboard owns mem now.
	CloseClipboard();
	return 0;
}

char *clip_get( void )
{
	const wchar_t *w;
	wchar_t *copy;
	HANDLE h;
	char *s, *d;
	const char *p;
	size_t max, n;

	if ( clip_open() != 0 )
	{
		return NULL;
	}
	h = GetClipboardData( CF_UNICODETEXT );
	if ( h == NULL )
	{
		CloseClipboard();
		return NULL;
	}
	w = GlobalLock( h );
	if ( w == NULL )
	{
		CloseClipboard();
		return NULL;
	}
	// Any program can put text on the clipboard, with or without the
	// terminating NUL the format calls for: stay inside the memory block.
	max = GlobalSize( h ) / sizeof *w;
	for ( n = 0; n < max && w[n] != 0; n++ )
	{
	}
	copy = util_malloc( ( n + 1 ) * sizeof *copy );
	memcpy( copy, w, n * sizeof *w );
	copy[n] = 0;
	GlobalUnlock( h );
	CloseClipboard();
	s = util_from_wide( copy );
	free( copy );

	// CRLF (and lone CR from old Mac-style sources) become LF.
	for ( p = s, d = s; *p != '\0'; p++ )
	{
		if ( *p == '\r' )
		{
			*d++ = '\n';
			if ( p[1] == '\n' )
			{
				p++;
			}
			continue;
		}
		*d++ = *p;
	}
	*d = '\0';
	return s;
}
