//  Description:
//
//		util.c -- small shared helpers for wtmux: checked allocation, a
//		growable byte buffer, UTF-8 / UTF-16 conversion and character widths.
//
//		The width table is a deliberately compact approximation of Unicode
//		East Asian Width plus the common emoji blocks.  It only has to agree
//		with what the Windows console renders, and the console itself uses a
//		similar coarse table, so a full UCD import would not buy accuracy.
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "util.h"

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

typedef struct
{
	uint32_t lo;
	uint32_t hi;
} util_range;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

// Zero-width: combining marks, joiners and variation selectors.
static const util_range util_zero[] =
{
	{ 0x0300, 0x036F }, { 0x0483, 0x0489 }, { 0x0591, 0x05BD },
	{ 0x0610, 0x061A }, { 0x064B, 0x065F }, { 0x0670, 0x0670 },
	{ 0x06D6, 0x06DC }, { 0x0900, 0x0903 }, { 0x093A, 0x094F },
	{ 0x0E31, 0x0E31 }, { 0x0E34, 0x0E3A }, { 0x0E47, 0x0E4E },
	{ 0x1AB0, 0x1AFF }, { 0x1DC0, 0x1DFF }, { 0x200B, 0x200F },
	{ 0x202A, 0x202E }, { 0x2060, 0x2064 }, { 0x20D0, 0x20FF },
	{ 0xFE00, 0xFE0F }, { 0xFE20, 0xFE2F }, { 0xFEFF, 0xFEFF },
	{ 0x1F3FB, 0x1F3FF }, { 0xE0100, 0xE01EF },
};

// Double-width: CJK, Hangul, fullwidth forms and emoji blocks.
static const util_range util_wide[] =
{
	{ 0x1100, 0x115F }, { 0x231A, 0x231B }, { 0x2329, 0x232A },
	{ 0x23E9, 0x23EC }, { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 },
	{ 0x25FD, 0x25FE }, { 0x2614, 0x2615 }, { 0x2648, 0x2653 },
	{ 0x267F, 0x267F }, { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 },
	{ 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 },
	{ 0x26CE, 0x26CE }, { 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA },
	{ 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 }, { 0x26FA, 0x26FA },
	{ 0x26FD, 0x26FD }, { 0x2705, 0x2705 }, { 0x270A, 0x270B },
	{ 0x2728, 0x2728 }, { 0x274C, 0x274C }, { 0x274E, 0x274E },
	{ 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 },
	{ 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF }, { 0x2B1B, 0x2B1C },
	{ 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 }, { 0x2E80, 0x303E },
	{ 0x3041, 0x33FF }, { 0x3400, 0x4DBF }, { 0x4E00, 0x9FFF },
	{ 0xA000, 0xA4CF }, { 0xA960, 0xA97F }, { 0xAC00, 0xD7A3 },
	{ 0xF900, 0xFAFF }, { 0xFE10, 0xFE19 }, { 0xFE30, 0xFE6F },
	{ 0xFF00, 0xFF60 }, { 0xFFE0, 0xFFE6 }, { 0x16FE0, 0x16FE4 },
	{ 0x17000, 0x18AFF }, { 0x1B000, 0x1B2FF }, { 0x1F004, 0x1F004 },
	{ 0x1F0CF, 0x1F0CF }, { 0x1F18E, 0x1F18E }, { 0x1F191, 0x1F19A },
	{ 0x1F200, 0x1F251 }, { 0x1F300, 0x1F64F }, { 0x1F680, 0x1F6FF },
	{ 0x1F7E0, 0x1F7EB }, { 0x1F90C, 0x1F9FF }, { 0x1FA70, 0x1FAFF },
	{ 0x20000, 0x2FFFD }, { 0x30000, 0x3FFFD },
};

//------------------------------------------------------------------------------
//------------------------------- Local function prototypes --------------------
//------------------------------------------------------------------------------

static void util_fatal( const char *what );
static int util_in_table( uint32_t cp, const util_range *t, size_t n );
static void util_buf_grow( util_buf *b, size_t extra );

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Report an unrecoverable error and exit.
  * @param  what Description of what failed.
  * @retval None (does not return).
  */
static void util_fatal( const char *what )
{
	fprintf( stderr, "wtmux: fatal: %s\n", what );
	exit( 1 );
}

/**
  * @brief  Binary search a sorted range table.
  * @param  cp Code point to look for.
  * @param  t Sorted, non-overlapping ranges.
  * @param  n Number of ranges.
  * @retval 1 if cp lies in one of the ranges, 0 otherwise.
  */
static int util_in_table( uint32_t cp, const util_range *t, size_t n )
{
	size_t lo = 0, hi = n;

	if ( n == 0 || cp < t[0].lo || cp > t[n - 1].hi )
	{
		return 0;
	}
	while ( lo < hi )
	{
		size_t mid = ( lo + hi ) / 2;

		if ( cp > t[mid].hi )
		{
			lo = mid + 1;
		}
		else if ( cp < t[mid].lo )
		{
			hi = mid;
		}
		else
		{
			return 1;
		}
	}
	return 0;
}

/**
  * @brief  Make room for at least extra more bytes plus a terminator.
  * @param  b Buffer.
  * @param  extra Bytes about to be appended.
  * @retval None.
  */
static void util_buf_grow( util_buf *b, size_t extra )
{
	size_t need = b->len + extra + 1;

	if ( need <= b->cap )
	{
		return;
	}
	if ( b->cap == 0 )
	{
		b->cap = 64;
	}
	while ( b->cap < need )
	{
		b->cap *= 2;
	}
	b->data = util_realloc( b->data, b->cap );
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

void *util_malloc( size_t n )
{
	void *p = malloc( n ? n : 1 );

	if ( p == NULL )
	{
		util_fatal( "out of memory" );
	}
	return p;
}

void *util_calloc( size_t n, size_t sz )
{
	void *p = calloc( n ? n : 1, sz ? sz : 1 );

	if ( p == NULL )
	{
		util_fatal( "out of memory" );
	}
	return p;
}

void *util_realloc( void *p, size_t n )
{
	void *q = realloc( p, n ? n : 1 );

	if ( q == NULL )
	{
		util_fatal( "out of memory" );
	}
	return q;
}

char *util_strdup( const char *s )
{
	return util_strndup( s ? s : "", s ? strlen( s ) : 0 );
}

char *util_strndup( const char *s, size_t n )
{
	size_t len = 0;
	char *p;

	while ( len < n && s[len] != '\0' )
	{
		len++;
	}
	p = util_malloc( len + 1 );
	memcpy( p, s, len );
	p[len] = '\0';
	return p;
}

char *util_vprintf( const char *fmt, va_list ap )
{
	va_list ap2;
	char *p;
	int n;

	va_copy( ap2, ap );
	n = vsnprintf( NULL, 0, fmt, ap2 );
	va_end( ap2 );
	if ( n < 0 )
	{
		return util_strdup( "" );
	}
	p = util_malloc( (size_t)n + 1 );
	vsnprintf( p, (size_t)n + 1, fmt, ap );
	return p;
}

char *util_printf( const char *fmt, ... )
{
	va_list ap;
	char *p;

	va_start( ap, fmt );
	p = util_vprintf( fmt, ap );
	va_end( ap );
	return p;
}

void util_strlcpy( char *dst, const char *src, size_t size )
{
	size_t n;

	if ( size == 0 )
	{
		return;
	}
	if ( src == NULL )
	{
		src = "";
	}
	n = strlen( src );
	if ( n >= size )
	{
		n = size - 1;
	}
	memcpy( dst, src, n );
	dst[n] = '\0';
}

int util_strcasecmp( const char *a, const char *b )
{
	unsigned char ca, cb;

	do
	{
		ca = (unsigned char)*a++;
		cb = (unsigned char)*b++;
		if ( ca >= 'A' && ca <= 'Z' )
		{
			ca = (unsigned char)( ca + 32 );
		}
		if ( cb >= 'A' && cb <= 'Z' )
		{
			cb = (unsigned char)( cb + 32 );
		}
	}
	while ( ca != 0 && ca == cb );
	return (int)ca - (int)cb;
}

int util_has_prefix( const char *s, const char *prefix )
{
	return strncmp( s, prefix, strlen( prefix ) ) == 0;
}

void util_buf_init( util_buf *b )
{
	b->data = NULL;
	b->len = 0;
	b->cap = 0;
}

void util_buf_free( util_buf *b )
{
	free( b->data );
	util_buf_init( b );
}

void util_buf_reset( util_buf *b )
{
	b->len = 0;
	if ( b->data != NULL )
	{
		b->data[0] = '\0';
	}
}

void util_buf_add( util_buf *b, const void *data, size_t len )
{
	util_buf_grow( b, len );
	if ( len > 0 )
	{
		memcpy( b->data + b->len, data, len );
	}
	b->len += len;
	b->data[b->len] = '\0';
}

void util_buf_adds( util_buf *b, const char *s )
{
	util_buf_add( b, s, strlen( s ) );
}

void util_buf_addc( util_buf *b, char c )
{
	util_buf_add( b, &c, 1 );
}

void util_buf_addf( util_buf *b, const char *fmt, ... )
{
	va_list ap;
	char *s;

	va_start( ap, fmt );
	s = util_vprintf( fmt, ap );
	va_end( ap );
	util_buf_adds( b, s );
	free( s );
}

void util_buf_add_utf8( util_buf *b, uint32_t cp )
{
	char tmp[4];
	int n = util_utf8_encode( cp, tmp );

	util_buf_add( b, tmp, (size_t)n );
}

void util_buf_consume( util_buf *b, size_t n )
{
	if ( n >= b->len )
	{
		util_buf_reset( b );
		return;
	}
	memmove( b->data, b->data + n, b->len - n );
	b->len -= n;
	b->data[b->len] = '\0';
}

char *util_buf_detach( util_buf *b )
{
	char *p = b->data;

	if ( p == NULL )
	{
		p = util_strdup( "" );
	}
	util_buf_init( b );
	return p;
}

int util_utf8_encode( uint32_t cp, char out[4] )
{
	if ( cp > 0x10FFFF || ( cp >= 0xD800 && cp <= 0xDFFF ) )
	{
		cp = 0xFFFD;
	}
	if ( cp < 0x80 )
	{
		out[0] = (char)cp;
		return 1;
	}
	if ( cp < 0x800 )
	{
		out[0] = (char)( 0xC0 | ( cp >> 6 ) );
		out[1] = (char)( 0x80 | ( cp & 0x3F ) );
		return 2;
	}
	if ( cp < 0x10000 )
	{
		out[0] = (char)( 0xE0 | ( cp >> 12 ) );
		out[1] = (char)( 0x80 | ( ( cp >> 6 ) & 0x3F ) );
		out[2] = (char)( 0x80 | ( cp & 0x3F ) );
		return 3;
	}
	out[0] = (char)( 0xF0 | ( cp >> 18 ) );
	out[1] = (char)( 0x80 | ( ( cp >> 12 ) & 0x3F ) );
	out[2] = (char)( 0x80 | ( ( cp >> 6 ) & 0x3F ) );
	out[3] = (char)( 0x80 | ( cp & 0x3F ) );
	return 4;
}

int util_utf8_decode( const char *s, size_t len, uint32_t *cp )
{
	const unsigned char *u = (const unsigned char *)s;
	uint32_t v, min;
	int need, i;

	if ( len == 0 )
	{
		return 0;
	}
	if ( u[0] < 0x80 )
	{
		*cp = u[0];
		return 1;
	}
	if ( ( u[0] & 0xE0 ) == 0xC0 )
	{
		need = 2;
		v = u[0] & 0x1F;
		min = 0x80;
	}
	else if ( ( u[0] & 0xF0 ) == 0xE0 )
	{
		need = 3;
		v = u[0] & 0x0F;
		min = 0x800;
	}
	else if ( ( u[0] & 0xF8 ) == 0xF0 )
	{
		need = 4;
		v = u[0] & 0x07;
		min = 0x10000;
	}
	else
	{
		*cp = 0xFFFD;
		return 1;
	}
	for ( i = 1; i < need; i++ )
	{
		if ( (size_t)i >= len )
		{
			return 0;
		}
		if ( ( u[i] & 0xC0 ) != 0x80 )
		{
			*cp = 0xFFFD;
			return 1;
		}
		v = ( v << 6 ) | ( u[i] & 0x3F );
	}
	if ( v < min || v > 0x10FFFF || ( v >= 0xD800 && v <= 0xDFFF ) )
	{
		v = 0xFFFD;
	}
	*cp = v;
	return need;
}

int util_wcwidth( uint32_t cp )
{
	if ( cp < 0x300 )
	{
		return 1;
	}
	if ( util_in_table( cp, util_zero, UTIL_ARRAY_LEN( util_zero ) ) )
	{
		return 0;
	}
	if ( util_in_table( cp, util_wide, UTIL_ARRAY_LEN( util_wide ) ) )
	{
		return 2;
	}
	return 1;
}

int util_str_width( const char *s )
{
	size_t len = strlen( s );
	uint32_t cp;
	int w = 0, n;

	while ( len > 0 )
	{
		n = util_utf8_decode( s, len, &cp );
		if ( n == 0 )
		{
			break;
		}
		w += util_wcwidth( cp );
		s += n;
		len -= (size_t)n;
	}
	return w;
}

wchar_t *util_to_wide( const char *s )
{
	wchar_t *w;
	int n;

	if ( s == NULL )
	{
		s = "";
	}
	n = MultiByteToWideChar( CP_UTF8, 0, s, -1, NULL, 0 );
	if ( n <= 0 )
	{
		w = util_malloc( sizeof *w );
		w[0] = 0;
		return w;
	}
	w = util_malloc( (size_t)n * sizeof *w );
	MultiByteToWideChar( CP_UTF8, 0, s, -1, w, n );
	return w;
}

char *util_from_wide( const wchar_t *w )
{
	char *s;
	int n;

	if ( w == NULL )
	{
		w = L"";
	}
	n = WideCharToMultiByte( CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL );
	if ( n <= 0 )
	{
		return util_strdup( "" );
	}
	s = util_malloc( (size_t)n );
	WideCharToMultiByte( CP_UTF8, 0, w, -1, s, n, NULL, NULL );
	return s;
}

uint64_t util_now_ms( void )
{
	return (uint64_t)GetTickCount64();
}
