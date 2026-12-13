//  Description:
//
//		util.h -- small shared helpers for wtmux: checked allocation, a
//		growable byte buffer, UTF-8 / UTF-16 conversion and character widths.
//
//		Allocation failures are treated as fatal (the process prints a
//		message and exits).  A terminal multiplexer that runs out of memory
//		cannot do anything sensible, and checking every small allocation
//		would bury the real logic.
//

#ifndef UTIL_H
#define UTIL_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define UTIL_ARRAY_LEN( a )  ( sizeof( a ) / sizeof( ( a )[0] ) )
#define UTIL_MIN( a, b )     ( ( a ) < ( b ) ? ( a ) : ( b ) )
#define UTIL_MAX( a, b )     ( ( a ) > ( b ) ? ( a ) : ( b ) )

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** Growable byte buffer; data is always NUL-terminated after any add. */
typedef struct
{
	char   *data;
	size_t  len;
	size_t  cap;
} util_buf;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Allocate memory, exiting the process on failure.
  * @param  n Number of bytes (0 is treated as 1).
  * @retval Pointer to the new block, never NULL.
  */
void *util_malloc( size_t n );

/**
  * @brief  Allocate zeroed memory, exiting the process on failure.
  * @param  n Number of elements.
  * @param  sz Size of one element.
  * @retval Pointer to the new block, never NULL.
  */
void *util_calloc( size_t n, size_t sz );

/**
  * @brief  Resize a block, exiting the process on failure.
  * @param  p Block to resize, may be NULL.
  * @param  n New size in bytes.
  * @retval Pointer to the resized block, never NULL.
  */
void *util_realloc( void *p, size_t n );

/**
  * @brief  Duplicate a string.
  * @param  s String to copy; NULL is treated as "".
  * @retval Newly allocated copy.
  */
char *util_strdup( const char *s );

/**
  * @brief  Duplicate at most n bytes of a string.
  * @param  s String to copy.
  * @param  n Maximum number of bytes to copy.
  * @retval Newly allocated, NUL-terminated copy.
  */
char *util_strndup( const char *s, size_t n );

/**
  * @brief  printf into a newly allocated string.
  * @param  fmt printf format.
  * @retval Newly allocated result.
  */
char *util_printf( const char *fmt, ... );

/**
  * @brief  vprintf into a newly allocated string.
  * @param  fmt printf format.
  * @param  ap Arguments.
  * @retval Newly allocated result.
  */
char *util_vprintf( const char *fmt, va_list ap );

/**
  * @brief  Copy a string into a fixed buffer, always terminating it.
  * @param  dst Destination buffer.
  * @param  src Source string; NULL is treated as "".
  * @param  size Size of dst in bytes.
  * @retval None.
  */
void util_strlcpy( char *dst, const char *src, size_t size );

/**
  * @brief  ASCII case-insensitive string compare.
  * @param  a First string.
  * @param  b Second string.
  * @retval <0, 0 or >0 like strcmp.
  */
int util_strcasecmp( const char *a, const char *b );

/**
  * @brief  Test whether a string starts with a prefix.
  * @param  s String to test.
  * @param  prefix Prefix to look for.
  * @retval 1 if s starts with prefix, 0 otherwise.
  */
int util_has_prefix( const char *s, const char *prefix );

/**
  * @brief  Initialise an empty buffer.
  * @param  b Buffer to initialise.
  * @retval None.
  */
void util_buf_init( util_buf *b );

/**
  * @brief  Release a buffer's memory and leave it empty.
  * @param  b Buffer to free.
  * @retval None.
  */
void util_buf_free( util_buf *b );

/**
  * @brief  Empty a buffer but keep its memory.
  * @param  b Buffer to reset.
  * @retval None.
  */
void util_buf_reset( util_buf *b );

/**
  * @brief  Append bytes.
  * @param  b Buffer to append to.
  * @param  data Bytes to append.
  * @param  len Number of bytes.
  * @retval None.
  */
void util_buf_add( util_buf *b, const void *data, size_t len );

/**
  * @brief  Append a NUL-terminated string.
  * @param  b Buffer to append to.
  * @param  s String to append.
  * @retval None.
  */
void util_buf_adds( util_buf *b, const char *s );

/**
  * @brief  Append one byte.
  * @param  b Buffer to append to.
  * @param  c Byte to append.
  * @retval None.
  */
void util_buf_addc( util_buf *b, char c );

/**
  * @brief  Append printf-formatted text.
  * @param  b Buffer to append to.
  * @param  fmt printf format.
  * @retval None.
  */
void util_buf_addf( util_buf *b, const char *fmt, ... );

/**
  * @brief  Append a code point encoded as UTF-8.
  * @param  b Buffer to append to.
  * @param  cp Unicode code point.
  * @retval None.
  */
void util_buf_add_utf8( util_buf *b, uint32_t cp );

/**
  * @brief  Remove bytes from the front of a buffer.
  * @param  b Buffer.
  * @param  n Number of bytes to drop (clamped to the length).
  * @retval None.
  */
void util_buf_consume( util_buf *b, size_t n );

/**
  * @brief  Take ownership of a buffer's contents as a C string.
  * @param  b Buffer; it is left empty.
  * @retval Newly allocated NUL-terminated string (never NULL).
  */
char *util_buf_detach( util_buf *b );

/**
  * @brief  Encode a code point as UTF-8.
  * @param  cp Unicode code point (invalid values encode U+FFFD).
  * @param  out Receives 1 to 4 bytes.
  * @retval Number of bytes written.
  */
int util_utf8_encode( uint32_t cp, char out[4] );

/**
  * @brief  Decode one UTF-8 sequence.
  *
  * Malformed input decodes as U+FFFD consuming one byte, so a caller can
  * always make progress.
  *
  * @param  s Input bytes.
  * @param  len Number of bytes available.
  * @param  cp Receives the code point.
  * @retval Bytes consumed (1-4), or 0 if the sequence is incomplete.
  */
int util_utf8_decode( const char *s, size_t len, uint32_t *cp );

/**
  * @brief  Number of display columns a code point occupies.
  * @param  cp Unicode code point.
  * @retval 0 for combining / zero-width, 2 for East Asian wide, else 1.
  */
int util_wcwidth( uint32_t cp );

/**
  * @brief  Display width of a UTF-8 string.
  * @param  s UTF-8 string.
  * @retval Number of columns.
  */
int util_str_width( const char *s );

/**
  * @brief  Convert UTF-8 to a newly allocated UTF-16 string.
  * @param  s UTF-8 string; NULL is treated as "".
  * @retval Newly allocated wide string.
  */
wchar_t *util_to_wide( const char *s );

/**
  * @brief  Convert UTF-16 to a newly allocated UTF-8 string.
  * @param  w Wide string; NULL is treated as L"".
  * @retval Newly allocated UTF-8 string.
  */
char *util_from_wide( const wchar_t *w );

/**
  * @brief  Milliseconds from a monotonic clock.
  * @retval Current tick count in milliseconds.
  */
uint64_t util_now_ms( void );

#endif  // UTIL_H
