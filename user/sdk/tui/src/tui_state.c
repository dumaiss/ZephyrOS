/* Private libtui storage.
 *
 * One definition shared by the screen, lifecycle and transaction members:
 * the logical cell map, dirty/invert bitmaps, flush buffers and state, and
 * the mouse hook (null until tui_mouse_enable).  A program links only the
 * storage its called members need.
 */

#include "tui_internal.h"

/**
 * Library-owned logical surface: stride-capacity characters and paired4-bit attributes (even
 * cell low nibble). Current model semantics support normal/reverse0/1. Save records are
 * separate; accessors do not themselves schedule dirty output.
 */
uint8_t tui_chars[TUI_CELL_COUNT];
/**
 * Library-owned logical surface: stride-capacity characters and paired4-bit attributes (even
 * cell low nibble). Current model semantics support normal/reverse0/1. Save records are
 * separate; accessors do not themselves schedule dirty output.
 */
uint8_t tui_attrs[TUI_ATTR_BYTES];

/**
 * @brief Return one cell's low/high packed attribute nibble. Caller bounds linear index to
 * capacity; no initialization or mapping check occurs.
 */
uint8_t tui_priv_attr(uint16_t index)
{
	uint8_t pair = tui_attrs[(uint16_t)(index >> 1)];

	return (uint8_t)(((index & 1u) != 0u ? (uint8_t)(pair >> 4) : pair) &
			 0x0Fu);
}

/**
 * @brief Write character and one attribute nibble, preserving its neighbour. Caller bounds index
 * and supplies attribute 0/1; does not update dirty maps or row hints.
 */
void tui_priv_store(uint16_t index, uint8_t ch, uint8_t attr)
{
	uint8_t *pair = &tui_attrs[(uint16_t)(index >> 1)];

	tui_chars[index] = ch;
	if ((index & 1u) != 0u) {
		*pair = (uint8_t)((*pair & 0x0Fu) | (uint8_t)(attr << 4));
	} else {
		*pair = (uint8_t)((*pair & 0xF0u) | (attr & 0x0Fu));
	}
}
/**
 * Model-owned full-redraw and attribute-only toggle bitmaps plus per-row scan hints. Dirty
 * dominates invert; a set hint without bits is harmless, clear hint with live bits loses output.
 * RENDER retires acknowledged spans individually; ANSI clears maps only after final success.
 */
uint8_t tui_dirty[TUI_DIRTY_BYTES];
/**
 * Model-owned full-redraw and attribute-only toggle bitmaps plus per-row scan hints. Dirty
 * dominates invert; a set hint without bits is harmless, clear hint with live bits loses output.
 * RENDER retires acknowledged spans individually; ANSI clears maps only after final success.
 */
uint8_t tui_invert[TUI_DIRTY_BYTES];
/**
 * Shared foreground ANSI/RENDER request scratch, aliased as tui_render. Backends are mutually
 * exclusive during a flush; callbacks/reentrant model mutation may not reuse it. Capacity
 * depends on compiled grid and eight-bit request arithmetic.
 */
uint8_t tui_run[TUI_RUN_MAX];
/**
 * Model-owned full-redraw and attribute-only toggle bitmaps plus per-row scan hints. Dirty
 * dominates invert; a set hint without bits is harmless, clear hint with live bits loses output.
 * RENDER retires acknowledged spans individually; ANSI clears maps only after final success.
 */
uint8_t tui_row_pending[TUI_MAX_ROWS];
