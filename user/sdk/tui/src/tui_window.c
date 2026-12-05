/* libtui logical windows and whole-region clear/line operations.
 *
 * Windows are absolute rectangles on the logical surface.  Cursor and
 * drawing coordinates are relative to the active window, and every path
 * clips through the screen member's common clipping layer.  Line
 * insertion and deletion shift only the active window; nothing is sent
 * to the console here.
 */

#include "tui_internal.h"

/**
 * @brief Return whether nonempty absolute rect fits logical screen using widened endpoints.
 * Caller supplies nonnull rect; this checks screen, not parent-window containment.
 */
static int tui_rect_fits(const struct tui_rect *rect)
{
	uint16_t right;
	uint16_t bottom;

	if (rect->w == 0u || rect->h == 0u) {
		return 0;
	}
	right = (uint16_t)rect->x + (uint16_t)rect->w;
	bottom = (uint16_t)rect->y + (uint16_t)rect->h;
	return right <= (uint16_t)tui_state.screen.cols &&
	       bottom <= (uint16_t)tui_state.screen.rows;
}

/**
 * @brief Copy a validated absolute window and home logical cursor. Does not change screen cells,
 * style, saved window stack or physical output.
 */
static void tui_install_window(const struct tui_rect *rect)
{
	tui_state.window = *rect;
	tui_state.cursor_x = 0u;
	tui_state.cursor_y = 0u;
}

/**
 * @brief Fill one active-window row with spaces/current attribute through model change tracking;
 * caller provides valid relative y.
 */
static void tui_blank_row(uint8_t y)
{
	struct tui_rect row;

	row.x = 0u;
	row.y = y;
	row.w = tui_state.window.w;
	row.h = 1u;
	tui_priv_fill_clipped(&row, 0x20u, tui_state.attr);
}

/**
 * @brief Install nonempty absolute screen-bounded rectangle and home cursor. EINVAL rejects
 * state/bounds; nesting stack and cell contents remain unchanged.
 */
int tui_window(uint8_t x, uint8_t y, uint8_t w, uint8_t h)
{
	struct tui_rect rect;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	rect.x = x;
	rect.y = y;
	rect.w = w;
	rect.h = h;
	if (!tui_rect_fits(&rect)) {
		return -KOS_EINVAL;
	}
	tui_install_window(&rect);
	return 0;
}

/**
 * @brief Install full screen and home cursor while initialized, otherwise EINVAL. Does not clear
 * nesting stack or cells.
 */
int tui_reset_window(void)
{
	struct tui_rect rect;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	rect.x = 0u;
	rect.y = 0u;
	rect.w = tui_state.screen.cols;
	rect.h = tui_state.screen.rows;
	tui_install_window(&rect);
	return 0;
}

/**
 * @brief Copy active absolute window to nonnull out while initialized, otherwise EINVAL.
 */
int tui_get_window(struct tui_rect *out)
{
	if (tui_state.initialized == 0u ||
	    out == (struct tui_rect *)0) {
		return -KOS_EINVAL;
	}
	*out = tui_state.window;
	return 0;
}

/**
 * @brief Save only current rectangle on four-entry stack, install supplied absolute screen-
 * bounded rect and home cursor. EINVAL rejects null/state/bounds/full stack; cursor/style are
 * not saved and child need not fit parent.
 */
int tui_push_window(const struct tui_rect *rect)
{
	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	if (rect == (const struct tui_rect *)0 ||
	    !tui_rect_fits(rect)) {
		return -KOS_EINVAL;
	}
	if (tui_state.window_depth >= TUI_WINDOW_STACK_MAX) {
		return -KOS_EINVAL;
	}
	tui_state.window_stack[tui_state.window_depth] = tui_state.window;
	++tui_state.window_depth;
	tui_install_window(rect);
	return 0;
}

/**
 * @brief Restore previous rectangle and home cursor after decrementing stack. EINVAL rejects
 * uninitialized/empty; does not restore cursor/style/cells from push time.
 */
int tui_pop_window(void)
{
	if (tui_state.initialized == 0u ||
	    tui_state.window_depth == 0u) {
		return -KOS_EINVAL;
	}
	--tui_state.window_depth;
	tui_install_window(&tui_state.window_stack[tui_state.window_depth]);
	return 0;
}

/**
 * @brief Blank active window/current attribute and home cursor. EINVAL rejects uninitialized; no
 * immediate output or window-stack change.
 */
int tui_clear(void)
{
	struct tui_rect rect;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	rect.x = 0u;
	rect.y = 0u;
	rect.w = tui_state.window.w;
	rect.h = tui_state.window.h;
	tui_priv_fill_clipped(&rect, 0x20u, tui_state.attr);
	tui_state.cursor_x = 0u;
	tui_state.cursor_y = 0u;
	return 0;
}

/**
 * @brief Blank current row from logical cursor to right edge using current attribute. EINVAL
 * rejects uninitialized; just-past-right cursor is successful no-op.
 */
int tui_clreol(void)
{
	struct tui_rect rect;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	if (tui_state.cursor_x >= tui_state.window.w) {
		return 0;
	}
	rect.x = tui_state.cursor_x;
	rect.y = tui_state.cursor_y;
	rect.w = (uint8_t)(tui_state.window.w - tui_state.cursor_x);
	rect.h = 1u;
	tui_priv_fill_clipped(&rect, 0x20u, tui_state.attr);
	return 0;
}

/**
 * @brief Blank full active-window current row with current attribute, preserving cursor; EINVAL
 * rejects uninitialized.
 */
int tui_clrline(void)
{
	struct tui_rect rect;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	rect.x = 0u;
	rect.y = tui_state.cursor_y;
	rect.w = tui_state.window.w;
	rect.h = 1u;
	tui_priv_fill_clipped(&rect, 0x20u, tui_state.attr);
	return 0;
}

/**
 * @brief Shift window rows downward from bottom toward cursor to preserve overlap, then blank
 * cursor row. EINVAL rejects uninitialized; cursor outside height is no-op. Schedules changed
 * cells; does not use semantic hardware scroll.
 * Implementation walkthrough:
 * 1. Admit live in-window cursor.
 * 2. Copy bottom-up so overlapping rows retain source.
 * 3. Blank newly exposed cursor row using current attribute.
 */
int tui_insert_line(void)
{
	uint8_t x;
	uint8_t y;

	/* Phase 1: Admit live in-window cursor. */
	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	if (tui_state.cursor_y >= tui_state.window.h) {
		return 0;
	}
	/* Phase 2: Copy bottom-up so overlapping rows retain source. */
	y = (uint8_t)(tui_state.window.h - 1u);
	while (y > tui_state.cursor_y) {
		for (x = 0u; x < tui_state.window.w; ++x) {
			uint16_t source = TUI_CELL_INDEX(
				(uint8_t)(tui_state.window.x + x),
				(uint8_t)(tui_state.window.y + y - 1u));
			tui_priv_set_cell(x, y, tui_chars[source],
					  tui_priv_attr(source));
		}
		--y;
	}
	/* Phase 3: Blank newly exposed cursor row using current attribute. */
	tui_blank_row(tui_state.cursor_y);
	return 0;
}

/**
 * @brief Shift window rows upward toward cursor, preserving overlap, then blank last row. EINVAL
 * rejects uninitialized; cursor outside height is no-op. Cursor/style persist; output waits for
 * flush.
 * Implementation walkthrough:
 * 1. Admit live in-window cursor.
 * 2. Copy top-down to preserve overlapping rows.
 * 3. Blank newly exposed last window row.
 */
int tui_delete_line(void)
{
	uint8_t x;
	uint8_t y;

	/* Phase 1: Admit live in-window cursor. */
	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	if (tui_state.cursor_y >= tui_state.window.h) {
		return 0;
	}
	/* Phase 2: Copy top-down to preserve overlapping rows. */
	y = tui_state.cursor_y;
	while ((uint8_t)(y + 1u) < tui_state.window.h) {
		for (x = 0u; x < tui_state.window.w; ++x) {
			uint16_t source = TUI_CELL_INDEX(
				(uint8_t)(tui_state.window.x + x),
				(uint8_t)(tui_state.window.y + y + 1u));
			tui_priv_set_cell(x, y, tui_chars[source],
					  tui_priv_attr(source));
		}
		++y;
	}
	/* Phase 3: Blank newly exposed last window row. */
	tui_blank_row((uint8_t)(tui_state.window.h - 1u));
	return 0;
}
