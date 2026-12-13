//  Description:
//
//		format.h -- tmux formats ("#{session_name}", "#W", "#{?a,b,c}") and
//		styles ("fg=green,bg=black,bold").
//
//		Expansion keeps "#[style]" sequences in the result untouched; the
//		renderer interprets them while drawing, which is what lets a status
//		line change colour part way along.
//

#ifndef FORMAT_H
#define FORMAT_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdint.h>

#include "wtmux.h"

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define FMT_ALIGN_NONE    0
#define FMT_ALIGN_LEFT    1
#define FMT_ALIGN_CENTRE  2
#define FMT_ALIGN_RIGHT   3

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** A drawing style. */
typedef struct
{
	uint32_t fg, bg;   // VT_COLOR_*
	uint16_t attr;     // VT_ATTR_*
	int      align;    // FMT_ALIGN_*, only meaningful inside status lines
	int      fill;     // 1 if "fill=" was given (status line background)
	uint32_t fill_bg;
} fmt_style;

/** What a format is expanded against; any member may be NULL. */
typedef struct
{
	wt_client  *c;
	wt_session *s;
	wt_window  *w;
	wt_pane    *p;
	int         status;  // expanding text the renderer styles: '#' in values comes out as "##"
} fmt_ctx;

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Reset a style to the terminal default.
  * @param  st Style.
  * @retval None.
  */
void fmt_style_default( fmt_style *st );

/**
  * @brief  Parse a colour: black..white, brightred.., colour0-255 / color0-255,
  *         #rrggbb, default, terminal.
  * @param  s Colour name.
  * @param  out Receives the VT_COLOR_* value.
  * @retval 0 on success, -1 if not a colour.
  */
int fmt_colour_parse( const char *s, uint32_t *out );

/**
  * @brief  Apply a comma or space separated style string on top of a style.
  * @param  s Style string such as "fg=red,bold" or "default".
  * @param  st Style to modify.
  * @retval 0 on success, -1 if any part was not understood (the rest is
  *         still applied).
  */
int fmt_style_parse( const char *s, fmt_style *st );

/**
  * @brief  Style from an option: default style with the option's value applied.
  * @param  option Option name.
  * @param  st Receives the style.
  * @retval None.
  */
void fmt_style_option( const char *option, fmt_style *st );

/**
  * @brief  Expand a format.
  * @param  fmt Format string.
  * @param  ctx Objects to take values from.
  * @param  with_time Also expand strftime-style % sequences.
  * @retval Newly allocated result.
  */
char *fmt_expand( const char *fmt, const fmt_ctx *ctx, int with_time );

/**
  * @brief  Fill a context for a client's current session / window / pane.
  * @param  ctx Context to fill.
  * @param  c Client, may be NULL.
  * @param  s Session, may be NULL (taken from c).
  * @param  w Window, may be NULL (taken from s).
  * @param  p Pane, may be NULL (taken from w).
  * @retval None.
  */
void fmt_ctx_fill( fmt_ctx *ctx, wt_client *c, wt_session *s, wt_window *w, wt_pane *p );

/**
  * @brief  Window flags as shown in the status line ("*", "-", "Z", ...).
  * @param  w Window.
  * @param  out Receives the flags.
  * @param  size Size of out.
  * @retval None.
  */
void fmt_window_flags( const wt_window *w, char *out, size_t size );

#endif  // FORMAT_H
