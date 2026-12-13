//  Description:
//
//		clip.h -- Windows clipboard access for copy mode and paste.
//
//		Text is exchanged as UTF-8 with '\n' line ends; the conversion to the
//		clipboard's UTF-16 and "\r\n" happens here, so the rest of the
//		program never sees Windows line ends.
//

#ifndef CLIP_H
#define CLIP_H

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Create the hidden window that owns clipboard data we set.
  *
  * Must be called on the thread that later calls clip_set(), and that
  * thread must pump messages.
  *
  * @retval 0 on success, -1 if the window could not be created (clip_set()
  *         then falls back to an ownerless clipboard).
  */
int clip_init( void );

/**
  * @brief  Put text on the Windows clipboard.
  * @param  text UTF-8 text with '\n' line ends.
  * @retval 0 on success, -1 if the clipboard could not be opened or set.
  */
int clip_set( const char *text );

/**
  * @brief  Get text from the Windows clipboard.
  * @retval Newly allocated UTF-8 text with '\n' line ends, or NULL if the
  *         clipboard holds no text or could not be opened.
  */
char *clip_get( void );

#endif  // CLIP_H
