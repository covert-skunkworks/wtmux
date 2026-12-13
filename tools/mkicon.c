//  Description:
//
//		mkicon.c -- draw the wtmux icon and write it as a Windows .ico file.
//
//		  make icon       writes res/wtmux.ico and build/icon-preview.png
//
//		The icon is drawn in code rather than kept as a picture made in an
//		image editor, so a change to it is a text diff and rebuilding it
//		needs nothing but the C compiler.  The finished res/wtmux.ico is
//		committed, so a normal build does not run this program.
//
//		The picture is a terminal window split into two panes, with tmux's
//		green status line along the bottom: a prompt ">_" in the left pane
//		and lines of text in the right one.  Each size is drawn on its own
//		rather than scaled down from the largest, with rectangle edges on
//		whole pixels, so the 16 and 24 pixel icons stay sharp.
//
//		An .ico file is a directory of images (all values little-endian):
//
//		  off size field
//		  0     2    reserved, 0
//		  2     2    type, 1 = icon
//		  4     2    number of images
//		  6    16n   one entry per image: width, height (0 means 256),
//		             palette size (0), reserved, planes (1), bits per pixel
//		             (32), size of the image data, offset of the image data
//
//		Images up to 64 pixels are a BITMAPINFOHEADER (height doubled),
//		BGRA rows bottom-up and a 1-bit transparency mask.  The 256 pixel
//		one is a PNG, which Windows Vista and later accept and which keeps
//		it small; it is compressed by a short deflate encoder of its own
//		(fixed Huffman codes, greedy matching), so no zlib is needed.
//
//		Portable C99 with no system headers beyond the standard library, so
//		it also builds on Linux and macOS (make icon HOSTCC=cc).
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//------------------------------------------------------------------------------
//------------------------------- Local macros and constants -------------------
//------------------------------------------------------------------------------

#define IC_GRID     16.0  // the drawing is laid out on a 16 x 16 grid
#define IC_MAX      256   // largest image
#define IC_WINDOW   32768 // deflate's match window
#define IC_HASH     ( 1 << 15 )
#define IC_CHAIN    64    // match candidates tried per position
#define IC_TILE     128   // preview: small sizes are magnified to about this
#define IC_GAP      16    // preview: space around the tiles

//------------------------------------------------------------------------------
//------------------------------- Local types and structures -------------------
//------------------------------------------------------------------------------

typedef struct
{
	uint8_t *data;
	size_t   len;
	size_t   cap;
} ic_buf;

typedef struct
{
	ic_buf   *out;
	uint32_t  bits;  // pending bits, the oldest in bit 0
	int       nbits;
} ic_bits;

typedef enum
{
	IC_RECT,  // x0 y0 x1 y1
	IC_ROUND, // x0 y0 x1 y1 with corner radius r
	IC_LINE   // from x0 y0 to x1 y1, r wide, round ends
} ic_kind;

typedef struct
{
	ic_kind  kind;
	double   x0, y0, x1, y1, r;
	uint32_t rgb;
	int      clip;  // only where it lies inside the window outline
} ic_shape;

//------------------------------------------------------------------------------
//------------------------------- Local variables ------------------------------
//------------------------------------------------------------------------------

static const int ic_sizes[] = { 16, 20, 24, 32, 40, 48, 64, 256 };

#define IC_NSIZES   (int)( sizeof ic_sizes / sizeof ic_sizes[0] )

// Colours: a near-black window body, tmux's green for the status line and
// the active pane's border, light text.
#define IC_TITLE    0xC9D1D9
#define IC_BODY     0x0D1117
#define IC_GREEN    0x2EA043
#define IC_GREEN_DK 0x1A7F37
#define IC_PROMPT   0xF0F6FC
#define IC_TEXT     0x6E7681

static const uint16_t ic_len_base[29] =
{
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
	35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t ic_len_extra[29] =
{
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t ic_dist_base[30] =
{
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
	1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const uint8_t ic_dist_extra[30] =
{
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

static uint32_t ic_crc_table[256];

//------------------------------------------------------------------------------
//------------------------------- Local functions ------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Append bytes to a buffer, growing it; exits when out of memory.
  *
  * @param  b The buffer.
  * @param  p The bytes.
  * @param  n How many.
  *
  * @retval None.
  */
static void ic_put( ic_buf *b, const void *p, size_t n )
{
	uint8_t *d;
	size_t cap;

	if ( n == 0 )
	{
		return;  // IEND has no data; memcpy from NULL is undefined even for 0
	}
	if ( b->len + n > b->cap )
	{
		cap = b->cap ? b->cap : 4096;
		while ( cap < b->len + n )
		{
			cap *= 2;
		}
		d = realloc( b->data, cap );
		if ( d == NULL )
		{
			fprintf( stderr, "mkicon: out of memory\n" );
			exit( 1 );
		}
		b->data = d;
		b->cap = cap;
	}
	memcpy( b->data + b->len, p, n );
	b->len += n;
}

/**
  * @brief  Append one byte.
  *
  * @param  b The buffer.
  * @param  v The byte.
  *
  * @retval None.
  */
static void ic_put8( ic_buf *b, unsigned v )
{
	uint8_t c = (uint8_t)v;

	ic_put( b, &c, 1 );
}

static void ic_put16le( ic_buf *b, unsigned v ) { ic_put8( b, v & 0xFF ); ic_put8( b, ( v >> 8 ) & 0xFF ); }
static void ic_put32le( ic_buf *b, uint32_t v ) { ic_put16le( b, v & 0xFFFF ); ic_put16le( b, v >> 16 ); }
static void ic_put32be( ic_buf *b, uint32_t v ) { ic_put8( b, v >> 24 ); ic_put8( b, ( v >> 16 ) & 0xFF ); ic_put8( b, ( v >> 8 ) & 0xFF ); ic_put8( b, v & 0xFF ); }

// --- Drawing -----------------------------------------------------------------

/**
  * @brief  Turn a grid coordinate into a whole pixel.
  *
  * Positions in the right or bottom half are measured from that edge, so a
  * shape laid out symmetrically on the grid stays symmetric at sizes where
  * a grid line falls half way between two pixels.
  *
  * @param  g The grid coordinate, 0 to 16.
  * @param  s The image size in pixels.
  *
  * @retval The pixel coordinate.
  */
static double ic_snap( double g, int s )
{
	double u = s / IC_GRID;

	if ( g <= IC_GRID / 2 )
	{
		return floor( g * u + 0.5 );
	}
	return s - floor( ( IC_GRID - g ) * u + 0.5 );
}

/**
  * @brief  Tell whether a point lies inside a shape.
  *
  * @param  sh The shape, in pixels.
  * @param  x The point.
  * @param  y The point.
  *
  * @retval 1 inside, 0 outside.
  */
static int ic_inside( const ic_shape *sh, double x, double y )
{
	double dx, dy, cx, cy, len2, t;

	switch ( sh->kind )
	{
	case IC_RECT:
		return x >= sh->x0 && x < sh->x1 && y >= sh->y0 && y < sh->y1;
	case IC_ROUND:
		if ( x < sh->x0 || x >= sh->x1 || y < sh->y0 || y >= sh->y1 )
		{
			return 0;
		}
		// Distance from the nearest corner's centre, outside the straight part.
		cx = x < sh->x0 + sh->r ? sh->x0 + sh->r : x > sh->x1 - sh->r ? sh->x1 - sh->r : x;
		cy = y < sh->y0 + sh->r ? sh->y0 + sh->r : y > sh->y1 - sh->r ? sh->y1 - sh->r : y;
		return ( x - cx ) * ( x - cx ) + ( y - cy ) * ( y - cy ) <= sh->r * sh->r;
	case IC_LINE:
		dx = sh->x1 - sh->x0;
		dy = sh->y1 - sh->y0;
		len2 = dx * dx + dy * dy;
		t = len2 > 0 ? ( ( x - sh->x0 ) * dx + ( y - sh->y0 ) * dy ) / len2 : 0;
		t = t < 0 ? 0 : t > 1 ? 1 : t;
		cx = sh->x0 + t * dx - x;
		cy = sh->y0 + t * dy - y;
		return cx * cx + cy * cy <= sh->r * sh->r / 4;
	}
	return 0;
}

/**
  * @brief  Lay out the picture for one size.
  *
  * Coordinates are on the 16 x 16 grid; rectangles are snapped to whole
  * pixels.  From 32 pixels up the prompt's ">" is two anti-aliased strokes;
  * below that it is a staircase of whole pixels, because an anti-aliased
  * diagonal that small is only a grey smear.  The first shape is the window
  * outline that clip refers to.
  *
  * @param  s The image size in pixels.
  * @param  out Receives the shapes, in drawing order.
  *
  * @retval The number of shapes.
  */
static int ic_layout( int s, ic_shape *out )
{
	double u = s / IC_GRID;
	double wx0 = ic_snap( 1, s ), wx1 = ic_snap( 15, s );
	double wy0 = ic_snap( 2, s ), wy1 = ic_snap( 14, s );
	double title = ic_snap( 4, s ), status = ic_snap( 12, s );
	double split = ic_snap( 9, s );
	double line = s >= 32 ? floor( u + 0.5 ) : 1;  // stroke width in pixels
	double top, x;  // small sizes: the first row of the prompt, its left edge
	int n = 0, h = s < 24 ? 2 : 3, k, d;

#define IC_ADD( k, a, b, c, d, rr, col, cl ) \
	do { ic_shape t_ = { k, a, b, c, d, rr, col, cl }; out[n++] = t_; } while ( 0 )

	// Window, title bar, status line.
	IC_ADD( IC_ROUND, wx0, wy0, wx1, wy1, 1.25 * u, IC_BODY, 0 );
	IC_ADD( IC_RECT, wx0, wy0, wx1, title, 0, IC_TITLE, 1 );
	IC_ADD( IC_RECT, wx0, status, wx1, wy1, 0, IC_GREEN, 1 );
	if ( s >= 32 )
	{
		// The session name at the left end of the status line.
		IC_ADD( IC_RECT, wx0, status, ic_snap( 4.5, s ), wy1, 0, IC_GREEN_DK, 1 );
	}

	// The border between the panes, green as tmux draws the active one.
	IC_ADD( IC_RECT, split, title, split + line, status, 0, IC_GREEN, 0 );

	if ( s >= 32 )
	{
		// Left pane: the prompt ">_".
		IC_ADD( IC_LINE, 2.6 * u, 5.6 * u, 4.6 * u, 7.5 * u, 1.15 * u, IC_PROMPT, 0 );
		IC_ADD( IC_LINE, 4.6 * u, 7.5 * u, 2.6 * u, 9.4 * u, 1.15 * u, IC_PROMPT, 0 );
		IC_ADD( IC_RECT, ic_snap( 5.5, s ), ic_snap( 9, s ), ic_snap( 8, s ), ic_snap( 9, s ) + line,
		        0, IC_PROMPT, 0 );

		// Right pane: three lines of output.
		IC_ADD( IC_RECT, split + 2 * line, ic_snap( 5, s ), ic_snap( 14, s ), ic_snap( 5, s ) + line,
		        0, IC_TEXT, 0 );
		IC_ADD( IC_RECT, split + 2 * line, ic_snap( 7, s ), ic_snap( 12.5, s ), ic_snap( 7, s ) + line,
		        0, IC_TEXT, 0 );
		IC_ADD( IC_RECT, split + 2 * line, ic_snap( 9, s ), ic_snap( 13.5, s ), ic_snap( 9, s ) + line,
		        0, IC_TEXT, 0 );
	}
	else
	{
		// The ">" is 2h + 1 rows of two pixels, stepping right to its tip
		// and back, centred between the title bar and the status line.
		top = floor( ( title + status - ( 2 * h + 1 ) ) / 2 );
		x = ic_snap( 2, s );
		for ( k = 0; k <= 2 * h; k++ )
		{
			d = k <= h ? k : 2 * h - k;
			IC_ADD( IC_RECT, x + d, top + k, x + d + 2, top + k + 1, 0, IC_PROMPT, 0 );
		}
		IC_ADD( IC_RECT, ic_snap( 5.5, s ), top + 2 * h, ic_snap( 8, s ), top + 2 * h + 1, 0, IC_PROMPT, 0 );

		// Output lines on every other row, level with the prompt.
		IC_ADD( IC_RECT, split + 2, top, ic_snap( 14, s ), top + 1, 0, IC_TEXT, 0 );
		IC_ADD( IC_RECT, split + 2, top + 2, ic_snap( 12.5, s ), top + 3, 0, IC_TEXT, 0 );
		IC_ADD( IC_RECT, split + 2, top + 4, ic_snap( 13.5, s ), top + 5, 0, IC_TEXT, 0 );
	}

#undef IC_ADD
	return n;
}

/**
  * @brief  Draw the icon at one size.
  *
  * Each pixel is sampled on a grid of points and the colours of the shapes
  * covering each point averaged, which smooths the round corners and the
  * diagonal strokes.
  *
  * @param  s The size in pixels.
  * @param  rgba Receives s * s pixels, 4 bytes each, not premultiplied.
  *
  * @retval None.
  */
static void ic_draw( int s, uint8_t *rgba )
{
	ic_shape sh[32];
	int n, x, y, i, j, k, top, hit;
	int ss = s >= 128 ? 4 : 16;  // samples per pixel along each axis
	double r, g, b, px, py;
	uint8_t *p;

	n = ic_layout( s, sh );
	for ( y = 0; y < s; y++ )
	{
		for ( x = 0; x < s; x++ )
		{
			r = g = b = 0;
			hit = 0;
			for ( j = 0; j < ss; j++ )
			{
				for ( i = 0; i < ss; i++ )
				{
					px = x + ( i + 0.5 ) / ss;
					py = y + ( j + 0.5 ) / ss;
					top = -1;
					for ( k = 0; k < n; k++ )
					{
						if ( ( !sh[k].clip || ic_inside( &sh[0], px, py ) ) && ic_inside( &sh[k], px, py ) )
						{
							top = k;
						}
					}
					if ( top >= 0 )
					{
						r += ( sh[top].rgb >> 16 ) & 0xFF;
						g += ( sh[top].rgb >> 8 ) & 0xFF;
						b += sh[top].rgb & 0xFF;
						hit++;
					}
				}
			}
			p = rgba + ( (size_t)y * s + x ) * 4;
			if ( hit == 0 )
			{
				p[0] = p[1] = p[2] = p[3] = 0;
				continue;
			}
			p[0] = (uint8_t)( r / hit + 0.5 );
			p[1] = (uint8_t)( g / hit + 0.5 );
			p[2] = (uint8_t)( b / hit + 0.5 );
			p[3] = (uint8_t)( 255.0 * hit / ( ss * ss ) + 0.5 );
		}
	}
}

// --- PNG ---------------------------------------------------------------------

/**
  * @brief  Write bits, oldest first, as deflate packs them.
  *
  * @param  b The bit writer.
  * @param  v The bits.
  * @param  n How many, at most 24.
  *
  * @retval None.
  */
static void ic_bits_put( ic_bits *b, uint32_t v, int n )
{
	b->bits |= v << b->nbits;
	b->nbits += n;
	while ( b->nbits >= 8 )
	{
		ic_put8( b->out, b->bits & 0xFF );
		b->bits >>= 8;
		b->nbits -= 8;
	}
}

/**
  * @brief  Write a Huffman code, which deflate stores highest bit first.
  *
  * @param  b The bit writer.
  * @param  code The code.
  * @param  n Its length in bits.
  *
  * @retval None.
  */
static void ic_bits_code( ic_bits *b, uint32_t code, int n )
{
	uint32_t r = 0;
	int i;

	for ( i = 0; i < n; i++ )
	{
		r = ( r << 1 ) | ( ( code >> i ) & 1 );
	}
	ic_bits_put( b, r, n );
}

/**
  * @brief  Write a literal / length symbol with deflate's fixed codes.
  *
  * @param  b The bit writer.
  * @param  sym 0-255 a byte, 256 end of block, 257-285 a match length.
  *
  * @retval None.
  */
static void ic_bits_sym( ic_bits *b, int sym )
{
	if ( sym < 144 )
	{
		ic_bits_code( b, 0x30 + sym, 8 );
	}
	else if ( sym < 256 )
	{
		ic_bits_code( b, 0x190 + sym - 144, 9 );
	}
	else if ( sym < 280 )
	{
		ic_bits_code( b, sym - 256, 7 );
	}
	else
	{
		ic_bits_code( b, 0xC0 + sym - 280, 8 );
	}
}

/**
  * @brief  Write a back reference.
  *
  * @param  b The bit writer.
  * @param  len The match length, 3 to 258.
  * @param  dist How far back it starts, 1 to 32768.
  *
  * @retval None.
  */
static void ic_bits_match( ic_bits *b, int len, int dist )
{
	int i = 28, j = 29;

	while ( ic_len_base[i] > len )
	{
		i--;
	}
	ic_bits_sym( b, 257 + i );
	ic_bits_put( b, (uint32_t)( len - ic_len_base[i] ), ic_len_extra[i] );
	while ( ic_dist_base[j] > dist )
	{
		j--;
	}
	ic_bits_code( b, (uint32_t)j, 5 );
	ic_bits_put( b, (uint32_t)( dist - ic_dist_base[j] ), ic_dist_extra[j] );
}

/**
  * @brief  Compress data as one zlib stream (RFC 1950 around RFC 1951).
  *
  * A single block with the fixed Huffman codes and greedy matching.  Far
  * from zlib's best, but an icon is mostly runs of one colour, which this
  * already shrinks to a few percent.
  *
  * @param  out Receives the stream.
  * @param  d The data.
  * @param  n Its length.
  *
  * @retval None.
  */
static void ic_zlib( ic_buf *out, const uint8_t *d, size_t n )
{
	int32_t *head = malloc( IC_HASH * sizeof *head );
	int32_t *prev = malloc( ( n + 1 ) * sizeof *prev );
	ic_bits b = { out, 0, 0 };
	uint32_t s1 = 1, s2 = 0, h;
	size_t i, k, max, len, best, dist;
	int32_t cand;
	int chain;

	if ( head == NULL || prev == NULL )
	{
		fprintf( stderr, "mkicon: out of memory\n" );
		exit( 1 );
	}
	for ( i = 0; i < IC_HASH; i++ )
	{
		head[i] = -1;
	}

	ic_put8( out, 0x78 );  // deflate, 32 KB window
	ic_put8( out, 0x01 );  // no dictionary; header checksum
	ic_bits_put( &b, 1, 1 );  // last block
	ic_bits_put( &b, 1, 2 );  // fixed Huffman codes

#define IC_HASH3( p ) ( ( ( (uint32_t)( p )[0] << 10 ) ^ ( (uint32_t)( p )[1] << 5 ) ^ ( p )[2] ) & ( IC_HASH - 1 ) )

	i = 0;
	while ( i < n )
	{
		best = 0;
		dist = 0;
		if ( i + 3 <= n )
		{
			max = n - i < 258 ? n - i : 258;
			cand = head[IC_HASH3( d + i )];
			for ( chain = 0; cand >= 0 && i - (size_t)cand <= IC_WINDOW && chain < IC_CHAIN; chain++ )
			{
				for ( len = 0; len < max && d[cand + len] == d[i + len]; len++ )
				{
				}
				if ( len > best )
				{
					best = len;
					dist = i - (size_t)cand;
					if ( len == max )
					{
						break;
					}
				}
				cand = prev[cand];
			}
		}
		if ( best < 3 )
		{
			best = 1;
			ic_bits_sym( &b, d[i] );
		}
		else
		{
			ic_bits_match( &b, (int)best, (int)dist );
		}
		for ( k = i; k < i + best; k++ )
		{
			if ( k + 3 <= n )
			{
				h = IC_HASH3( d + k );
				prev[k] = head[h];
				head[h] = (int32_t)k;
			}
		}
		i += best;
	}

#undef IC_HASH3

	ic_bits_sym( &b, 256 );
	if ( b.nbits > 0 )
	{
		ic_bits_put( &b, 0, 8 - b.nbits );
	}

	for ( i = 0; i < n; i++ )
	{
		s1 = ( s1 + d[i] ) % 65521;
		s2 = ( s2 + s1 ) % 65521;
	}
	ic_put32be( out, ( s2 << 16 ) | s1 );
	free( head );
	free( prev );
}

/**
  * @brief  The CRC-32 that PNG chunks carry.
  *
  * @param  p The bytes.
  * @param  n How many.
  *
  * @retval The CRC.
  */
static uint32_t ic_crc( const uint8_t *p, size_t n )
{
	uint32_t c = 0xFFFFFFFF, v;
	size_t i;
	int k;

	if ( ic_crc_table[1] == 0 )
	{
		for ( i = 0; i < 256; i++ )
		{
			v = (uint32_t)i;
			for ( k = 0; k < 8; k++ )
			{
				v = ( v & 1 ) ? 0xEDB88320 ^ ( v >> 1 ) : v >> 1;
			}
			ic_crc_table[i] = v;
		}
	}
	for ( i = 0; i < n; i++ )
	{
		c = ic_crc_table[( c ^ p[i] ) & 0xFF] ^ ( c >> 8 );
	}
	return c ^ 0xFFFFFFFF;
}

/**
  * @brief  Append a PNG chunk.
  *
  * @param  out The PNG being built.
  * @param  type The four-letter chunk type.
  * @param  data The chunk's data.
  * @param  n Its length.
  *
  * @retval None.
  */
static void ic_chunk( ic_buf *out, const char *type, const uint8_t *data, size_t n )
{
	size_t at;

	ic_put32be( out, (uint32_t)n );
	at = out->len;
	ic_put( out, type, 4 );
	ic_put( out, data, n );
	ic_put32be( out, ic_crc( out->data + at, n + 4 ) );
}

/**
  * @brief  Encode an RGBA image as a PNG.
  *
  * @param  out Receives the PNG.
  * @param  rgba The pixels, not premultiplied.
  * @param  w The width.
  * @param  h The height.
  *
  * @retval None.
  */
static void ic_png( ic_buf *out, const uint8_t *rgba, int w, int h )
{
	static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
	ic_buf hdr = { 0 }, raw = { 0 }, z = { 0 };
	int y;

	ic_put( out, sig, sizeof sig );
	ic_put32be( &hdr, (uint32_t)w );
	ic_put32be( &hdr, (uint32_t)h );
	ic_put8( &hdr, 8 );  // bits per channel
	ic_put8( &hdr, 6 );  // RGBA
	ic_put8( &hdr, 0 );  // deflate
	ic_put8( &hdr, 0 );  // adaptive filtering
	ic_put8( &hdr, 0 );  // not interlaced
	ic_chunk( out, "IHDR", hdr.data, hdr.len );

	// Filter type 0 (none) on every row: the matcher finds the repeats
	// across rows by itself.
	for ( y = 0; y < h; y++ )
	{
		ic_put8( &raw, 0 );
		ic_put( &raw, rgba + (size_t)y * w * 4, (size_t)w * 4 );
	}
	ic_zlib( &z, raw.data, raw.len );
	ic_chunk( out, "IDAT", z.data, z.len );
	ic_chunk( out, "IEND", NULL, 0 );
	free( hdr.data );
	free( raw.data );
	free( z.data );
}

// --- ICO and preview ---------------------------------------------------------

/**
  * @brief  Encode an image the way .ico files store sizes below 256.
  *
  * @param  out Receives the BITMAPINFOHEADER, the pixels and the mask.
  * @param  rgba The pixels, not premultiplied.
  * @param  s The size.
  *
  * @retval None.
  */
static void ic_dib( ic_buf *out, const uint8_t *rgba, int s )
{
	int stride = ( ( s + 31 ) / 32 ) * 4;  // mask rows are whole 32-bit words
	int x, y, bit;
	const uint8_t *p;
	uint8_t m;

	ic_put32le( out, 40 );  // header size
	ic_put32le( out, (uint32_t)s );
	ic_put32le( out, (uint32_t)( 2 * s ) );  // the pixels and the mask
	ic_put16le( out, 1 );  // planes
	ic_put16le( out, 32 );  // bits per pixel
	ic_put32le( out, 0 );  // uncompressed
	ic_put32le( out, (uint32_t)( s * s * 4 + stride * s ) );
	ic_put32le( out, 0 );
	ic_put32le( out, 0 );
	ic_put32le( out, 0 );
	ic_put32le( out, 0 );

	for ( y = s - 1; y >= 0; y-- )
	{
		for ( x = 0; x < s; x++ )
		{
			p = rgba + ( (size_t)y * s + x ) * 4;
			ic_put8( out, p[2] );
			ic_put8( out, p[1] );
			ic_put8( out, p[0] );
			ic_put8( out, p[3] );
		}
	}
	// The mask is for programs that ignore alpha: 1 = transparent.
	for ( y = s - 1; y >= 0; y-- )
	{
		for ( x = 0; x < stride * 8; x += 8 )
		{
			m = 0;
			for ( bit = 0; bit < 8; bit++ )
			{
				if ( x + bit < s && rgba[( (size_t)y * s + x + bit ) * 4 + 3] == 0 )
				{
					m |= (uint8_t)( 0x80 >> bit );
				}
			}
			ic_put8( out, m );
		}
	}
}

/**
  * @brief  Write a buffer to a file.
  *
  * @param  path The file.
  * @param  b The contents.
  *
  * @retval 0 on success, -1 if the file could not be written.
  */
static int ic_save( const char *path, const ic_buf *b )
{
	FILE *f = fopen( path, "wb" );
	int ok;

	if ( f == NULL )
	{
		fprintf( stderr, "mkicon: cannot create %s\n", path );
		return -1;
	}
	ok = fwrite( b->data, 1, b->len, f ) == b->len;
	if ( fclose( f ) != 0 || !ok )
	{
		fprintf( stderr, "mkicon: cannot write %s\n", path );
		return -1;
	}
	return 0;
}

/**
  * @brief  Paint every size, magnified, on a light and a dark background.
  *
  * The two rows show what Explorer and a dark taskbar would show.  Below
  * each magnified tile is the icon at its real size.
  *
  * @param  img The images, one per entry of ic_sizes.
  * @param  out Receives the preview as a PNG.
  *
  * @retval None.
  */
static void ic_preview( uint8_t *const *img, ic_buf *out )
{
	static const uint32_t bg[2] = { 0xFFFFFF, 0x202020 };
	int w = IC_GAP, h, row_h = IC_MAX + IC_GAP + 64 + IC_GAP;
	int i, r, x, y, f, s, ox, oy, c;
	uint8_t *pix;
	const uint8_t *p;
	uint8_t *q;

	for ( i = 0; i < IC_NSIZES; i++ )
	{
		s = ic_sizes[i];
		f = s >= IC_TILE ? 1 : IC_TILE / s;
		w += s * f + IC_GAP;
	}
	h = 2 * row_h + IC_GAP;
	pix = malloc( (size_t)w * h * 4 );
	if ( pix == NULL )
	{
		fprintf( stderr, "mkicon: out of memory\n" );
		exit( 1 );
	}
	for ( y = 0; y < h; y++ )
	{
		for ( x = 0; x < w; x++ )
		{
			q = pix + ( (size_t)y * w + x ) * 4;
			r = y < row_h + IC_GAP / 2 ? 0 : 1;
			q[0] = (uint8_t)( bg[r] >> 16 );
			q[1] = (uint8_t)( bg[r] >> 8 );
			q[2] = (uint8_t)bg[r];
			q[3] = 255;
		}
	}
	for ( r = 0; r < 2; r++ )
	{
		ox = IC_GAP;
		for ( i = 0; i < IC_NSIZES; i++ )
		{
			s = ic_sizes[i];
			f = s >= IC_TILE ? 1 : IC_TILE / s;
			oy = IC_GAP + r * row_h;
			for ( y = 0; y < s * f; y++ )
			{
				for ( x = 0; x < s * f; x++ )
				{
					p = img[i] + ( (size_t)( y / f ) * s + x / f ) * 4;
					q = pix + ( (size_t)( oy + y ) * w + ox + x ) * 4;
					for ( c = 0; c < 3; c++ )
					{
						q[c] = (uint8_t)( ( p[c] * p[3] + q[c] * ( 255 - p[3] ) + 127 ) / 255 );
					}
				}
			}
			// The real size, under the tile.
			oy += IC_MAX + IC_GAP;
			for ( y = 0; y < s && s <= 64; y++ )
			{
				for ( x = 0; x < s; x++ )
				{
					p = img[i] + ( (size_t)y * s + x ) * 4;
					q = pix + ( (size_t)( oy + y ) * w + ox + x ) * 4;
					for ( c = 0; c < 3; c++ )
					{
						q[c] = (uint8_t)( ( p[c] * p[3] + q[c] * ( 255 - p[3] ) + 127 ) / 255 );
					}
				}
			}
			ox += s * f + IC_GAP;
		}
	}
	ic_png( out, pix, w, h );
	free( pix );
}

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  mkicon ICO-FILE [PREVIEW-PNG]
  *
  * @param  argc The argument count.
  * @param  argv The output paths.
  *
  * @retval 0 on success, 1 on failure.
  */
int main( int argc, char **argv )
{
	uint8_t *img[IC_NSIZES];
	ic_buf data[IC_NSIZES];
	ic_buf ico = { 0 }, prev = { 0 };
	uint32_t offset;
	int i, s, rc = 0;

	if ( argc < 2 || argc > 3 )
	{
		fprintf( stderr, "usage: mkicon ICO-FILE [PREVIEW-PNG]\n" );
		return 1;
	}

	memset( data, 0, sizeof data );
	for ( i = 0; i < IC_NSIZES; i++ )
	{
		s = ic_sizes[i];
		img[i] = malloc( (size_t)s * s * 4 );
		if ( img[i] == NULL )
		{
			fprintf( stderr, "mkicon: out of memory\n" );
			return 1;
		}
		ic_draw( s, img[i] );
		if ( s >= 256 )
		{
			ic_png( &data[i], img[i], s, s );
		}
		else
		{
			ic_dib( &data[i], img[i], s );
		}
	}

	ic_put16le( &ico, 0 );
	ic_put16le( &ico, 1 );  // icon
	ic_put16le( &ico, IC_NSIZES );
	offset = 6 + 16 * IC_NSIZES;
	for ( i = 0; i < IC_NSIZES; i++ )
	{
		s = ic_sizes[i];
		ic_put8( &ico, s >= 256 ? 0 : (unsigned)s );
		ic_put8( &ico, s >= 256 ? 0 : (unsigned)s );
		ic_put8( &ico, 0 );  // no palette
		ic_put8( &ico, 0 );
		ic_put16le( &ico, 1 );  // planes
		ic_put16le( &ico, 32 );  // bits per pixel
		ic_put32le( &ico, (uint32_t)data[i].len );
		ic_put32le( &ico, offset );
		offset += (uint32_t)data[i].len;
	}
	for ( i = 0; i < IC_NSIZES; i++ )
	{
		ic_put( &ico, data[i].data, data[i].len );
	}
	if ( ic_save( argv[1], &ico ) != 0 )
	{
		rc = 1;
	}

	if ( argc == 3 )
	{
		ic_preview( img, &prev );
		if ( ic_save( argv[2], &prev ) != 0 )
		{
			rc = 1;
		}
	}

	for ( i = 0; i < IC_NSIZES; i++ )
	{
		free( img[i] );
		free( data[i].data );
	}
	free( ico.data );
	free( prev.data );
	return rc;
}
