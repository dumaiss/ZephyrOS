/* Shared widget string/clipping/drawing helpers. String callers provide a NUL
 * before uint16 index wrap; scans have no general source-capacity bound. */

#include "widget_internal.h"

/**
 * @brief Scan a caller-readable NUL-terminated string with uint16 index. Caller guarantees
 * termination before index wrap; no capacity limit or null check occurs.
 */
uint16_t w_strlen(const char *text)
{
	uint16_t length = 0u;

	while (text[length] != '\0') {
		++length;
	}
	return length;
}

/**
 * @brief Clip nonzero widget rectangle to active window and initialize out. Null output, zero
 * extent or unavailable window returns EINVAL; fully outside succeeds with zero dimensions.
 */
int w_clip(uint8_t x, uint8_t y, uint8_t w, uint8_t h,
	   struct tui_rect *out)
{
	struct tui_rect window;
	uint8_t clipped_w;
	uint8_t clipped_h;

	if (out == (struct tui_rect *)0 || w == 0u || h == 0u) {
		return -KOS_EINVAL;
	}
	if (tui_get_window(&window) < 0) {
		return -KOS_EINVAL;
	}
	out->x = 0u;
	out->y = 0u;
	out->w = 0u;
	out->h = 0u;
	if (x >= window.w || y >= window.h) {
		return 0;
	}
	clipped_w = (uint8_t)(window.w - x);
	if (w < clipped_w) {
		clipped_w = w;
	}
	clipped_h = (uint8_t)(window.h - y);
	if (h < clipped_h) {
		clipped_h = h;
	}
	out->x = x;
	out->y = y;
	out->w = clipped_w;
	out->h = clipped_h;
	return 0;
}

/**
 * @brief Attempt at most max NUL-string bytes via one-cell tui_fill, stopping on its first
 * error. Return successful fill-call count, including fully clipped cells; x+at narrows to byte,
 * so caller bounds coordinate addition. Does not change global style.
 */
uint8_t w_text(uint8_t x, uint8_t y, const char *text, uint8_t max,
	       tui_style_t style)
{
	struct tui_rect cell;
	uint8_t at = 0u;

	while (at < max && text[at] != '\0') {
		cell.x = (uint8_t)(x + at);
		cell.y = y;
		cell.w = 1u;
		cell.h = 1u;
		if (tui_fill(&cell, text[at], style) < 0) {
			break;
		}
		++at;
	}
	return at;
}

/**
 * @brief Attempt rectangular space fill using supplied style and ignore its result. No
 * allocation, cursor movement or implicit flush occurs.
 */
void w_blank(uint8_t x, uint8_t y, uint8_t w, uint8_t h,
	     tui_style_t style)
{
	struct tui_rect rect;

	rect.x = x;
	rect.y = y;
	rect.w = w;
	rect.h = h;
	(void)tui_fill(&rect, ' ', style);
}

/**
 * @brief Accept nonzero button masks containing only OK/CANCEL/YES/NO bits; return zero for
 * foreign bits or empty mask.
 */
int w_button_mask_valid(uint16_t mask)
{
	uint16_t allowed = (uint16_t)(TUI_BUTTON(TUI_ID_OK) |
				      TUI_BUTTON(TUI_ID_CANCEL) |
				      TUI_BUTTON(TUI_ID_YES) |
				      TUI_BUTTON(TUI_ID_NO));

	return mask != 0u && (uint16_t)(mask & (uint16_t)~allowed) == 0u;
}
