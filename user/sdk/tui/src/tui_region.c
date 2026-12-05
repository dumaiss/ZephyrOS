/* libtui caller-buffered save and restore of clipped cell regions.
 *
 * Rectangles are relative to the active window and clipped once by the
 * common clipping layer.  The caller owns the only backing store; this
 * member has no pool and never allocates or flushes.  Restore marks only
 * cells whose character or resolved attribute actually changes.
 */

#include "tui_internal.h"

/**
 * @brief Return two bytes per clipped cell by summing row widths. Caller supplies bounded
 * clipped rectangle; no buffer access occurs.
 */
static uint16_t tui_region_bytes(const struct tui_rect *rect)
{
	uint16_t cells = 0u;
	uint8_t y;

	for (y = 0u; y < rect->h; ++y) {
		cells = (uint16_t)(cells + rect->w);
	}
	return (uint16_t)(cells << 1);
}

/**
 * @brief Return bytes for current-window-clipped rect, or zero for uninitialized/null/empty.
 * Saved bytes contain no rectangle metadata; caller retains matching geometry for restore.
 */
uint16_t tui_saved_size(const struct tui_rect *rect)
{
	struct tui_rect clipped;

	if (tui_state.initialized == 0u ||
	    tui_priv_clip_rect(rect, &clipped) < 0) {
		return 0u;
	}
	return tui_region_bytes(&clipped);
}

/**
 * @brief Copy clipped logical cells/resolved attributes row-major into caller buffer. EINVAL
 * rejects uninitialized/null/insufficient capacity before cell copies. No console read,
 * allocation or flush occurs; buffer must not alias model storage.
 */
int tui_save(const struct tui_rect *rect, struct tui_cell *buffer,
	     uint16_t buffer_size)
{
	struct tui_rect clipped;
	uint16_t required;
	uint16_t at = 0u;
	uint8_t x;
	uint8_t y;

	if (tui_state.initialized == 0u ||
	    buffer == (struct tui_cell *)0) {
		return -KOS_EINVAL;
	}
	if (tui_priv_clip_rect(rect, &clipped) < 0) {
		return -KOS_EINVAL;
	}
	required = tui_region_bytes(&clipped);
	if (buffer_size < required) {
		return -KOS_EINVAL;
	}
	for (y = 0u; y < clipped.h; ++y) {
		for (x = 0u; x < clipped.w; ++x) {
			uint16_t index = TUI_CELL_INDEX(
				(uint8_t)(tui_state.window.x + clipped.x + x),
				(uint8_t)(tui_state.window.y + clipped.y + y));
			buffer[at].ch = tui_chars[index];
			buffer[at].attr = tui_priv_attr(index);
			++at;
		}
	}
	return 0;
}

/**
 * @brief Apply caller cell records row-major to the clipped current window, scheduling changed
 * cells. EINVAL rejects uninitialized/null/insufficient capacity before changes. Caller
 * preserves original geometry/content and nonaliasing storage; no console flush occurs.
 */
int tui_restore(const struct tui_rect *rect,
		const struct tui_cell *buffer, uint16_t buffer_size)
{
	struct tui_rect clipped;
	uint16_t required;
	uint16_t at = 0u;
	uint8_t x;
	uint8_t y;

	if (tui_state.initialized == 0u ||
	    buffer == (const struct tui_cell *)0) {
		return -KOS_EINVAL;
	}
	if (tui_priv_clip_rect(rect, &clipped) < 0) {
		return -KOS_EINVAL;
	}
	required = tui_region_bytes(&clipped);
	if (buffer_size < required) {
		return -KOS_EINVAL;
	}
	for (y = 0u; y < clipped.h; ++y) {
		for (x = 0u; x < clipped.w; ++x) {
			uint16_t index = TUI_CELL_INDEX(
				(uint8_t)(tui_state.window.x + clipped.x + x),
				(uint8_t)(tui_state.window.y + clipped.y + y));
			tui_priv_set_cell((uint8_t)(clipped.x + x),
					  (uint8_t)(clipped.y + y),
					  buffer[at].ch, buffer[at].attr);
			++at;
		}
	}
	return 0;
}
