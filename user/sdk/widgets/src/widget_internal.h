/* Private helpers shared by the procedural widget archive.
 *
 * Widgets use only the public tui.h surface.  This header carries no cell
 * map, no terminal knowledge and no core-private declaration.
 */

#ifndef KONA_WIDGET_INTERNAL_H
#define KONA_WIDGET_INTERNAL_H

#include "tui_widgets.h"

/**
 * @brief Scan a caller-readable NUL-terminated string with uint16 index. Caller guarantees
 * termination before index wrap; no capacity limit or null check occurs.
 */
uint16_t w_strlen(const char *text);

/* Clip a widget rectangle to the active window.  out->w/h are zero when
 * the rectangle is empty or entirely outside. */
/**
 * @brief Clip nonzero widget rectangle to active window and initialize out. Null output, zero
 * extent or unavailable window returns EINVAL; fully outside succeeds with zero dimensions.
 */
int w_clip(uint8_t x, uint8_t y, uint8_t w, uint8_t h,
	   struct tui_rect *out);

/* Draw at most max characters with one semantic style, one cell at a
 * time, so no global style is changed.  Returns the characters drawn. */
/**
 * @brief Attempt at most max NUL-string bytes via one-cell tui_fill, stopping on its first
 * error. Return successful fill-call count, including fully clipped cells; x+at narrows to byte,
 * so caller bounds coordinate addition. Does not change global style.
 */
uint8_t w_text(uint8_t x, uint8_t y, const char *text, uint8_t max,
	       tui_style_t style);

/**
 * @brief Attempt rectangular space fill using supplied style and ignore its result. No
 * allocation, cursor movement or implicit flush occurs.
 */
void w_blank(uint8_t x, uint8_t y, uint8_t w, uint8_t h,
	     tui_style_t style);

/**
 * @brief Accept nonzero button masks containing only OK/CANCEL/YES/NO bits; return zero for
 * foreign bits or empty mask.
 */
int w_button_mask_valid(uint16_t mask);

#endif /* KONA_WIDGET_INTERNAL_H */
