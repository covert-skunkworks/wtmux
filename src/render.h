//  Description:
//
//		render.h -- compose what a client sees and send the difference.
//
//		Each attached client has a frame: a grid of cells exactly the size of
//		its terminal.  ren_client() composes a fresh frame (panes, borders,
//		status line, overlays), compares it with the previous one and sends
//		only the changed cells as VT sequences.  Over a named pipe to a
//		console that is much cheaper than repainting, and it avoids the
//		flicker conhost shows when large areas are rewritten.
//

#ifndef RENDER_H
#define RENDER_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include "format.h"
#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** A frame being composed. */
typedef struct
{
	vt_cell *cells;      // sx * sy
	int      sx, sy;
	int      cx, cy;     // cursor position
	int      cursor_on;
	int      cursor_style;
} ren_frame;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Compose a client's frame and send what changed.
  * @param  c Attached client.
  * @retval None.
  */
void ren_client( wt_client *c );

/**
  * @brief  Compose a frame for a client (or a virtual client) without sending.
  * @param  c Client; only its session, size and overlays are used.
  * @param  f Frame to fill; cells must hold c->sx * c->sy entries.
  * @retval None.
  */
void ren_compose( wt_client *c, ren_frame *f );

/**
  * @brief  Convert a frame to plain text lines (for capture-client).
  * @param  f Frame.
  * @retval Newly allocated UTF-8 text, one line per row.
  */
char *ren_frame_text( const ren_frame *f );

/**
  * @brief  Put one character.
  * @param  f Frame.
  * @param  x Column (ignored if outside).
  * @param  y Row (ignored if outside).
  * @param  ch Code point.
  * @param  st Style.
  * @retval None.
  */
void ren_put( ren_frame *f, int x, int y, uint32_t ch, const fmt_style *st );

/**
  * @brief  Draw plain UTF-8 text.
  * @param  f Frame.
  * @param  x Start column.
  * @param  y Row.
  * @param  maxw Maximum columns to use.
  * @param  s Text.
  * @param  st Style.
  * @retval Columns drawn.
  */
int ren_text( ren_frame *f, int x, int y, int maxw, const char *s, const fmt_style *st );

/**
  * @brief  Draw text containing #[style] sequences.
  * @param  f Frame.
  * @param  x Start column.
  * @param  y Row.
  * @param  maxw Maximum columns to use.
  * @param  s Text.
  * @param  st Base style; updated with the style in effect at the end.
  * @retval Columns drawn.
  */
int ren_styled( ren_frame *f, int x, int y, int maxw, const char *s, fmt_style *st );

/**
  * @brief  Display width of text containing #[style] sequences.
  * @param  s Text.
  * @retval Columns.
  */
int ren_styled_width( const char *s );

/**
  * @brief  Fill a rectangle with blanks.
  * @param  f Frame.
  * @param  x Left.
  * @param  y Top.
  * @param  w Width.
  * @param  h Height.
  * @param  st Style.
  * @retval None.
  */
void ren_fill( ren_frame *f, int x, int y, int w, int h, const fmt_style *st );

/**
  * @brief  Draw a single-line box outline.
  * @param  f Frame.
  * @param  x Left.
  * @param  y Top.
  * @param  w Width including the border.
  * @param  h Height including the border.
  * @param  st Style.
  * @retval None.
  */
void ren_box( ren_frame *f, int x, int y, int w, int h, const fmt_style *st );

/**
  * @brief  Row of the status line for a client, or -1 if it is off.
  * @param  c Client.
  * @retval Row.
  */
int ren_status_row( const wt_client *c );

/**
  * @brief  First row of the window area for a client.
  * @param  c Client.
  * @retval Row (1 with status-position top, else 0).
  */
int ren_window_row( const wt_client *c );

#endif  // RENDER_H
