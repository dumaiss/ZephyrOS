/* libtui cursor, text writing and control-byte handling.
 *
 * Drawing is window-relative and clipped.  Text never wraps or scrolls
 * implicitly: a printable byte past the right edge is consumed without
 * touching another row, and LF clamps at the window's bottom row.  The
 * logical map is the only screen state; nothing is written to the console
 * here.
 */

#include "tui_internal.h"

/**
 * @brief Clip rect to the active window, returning zero for empty and EINVAL for null pointers.
 * Initializes output before reading input, so rect/clipped must not alias; caller establishes
 * valid window geometry.
 */
int tui_priv_clip_rect(const struct tui_rect *rect,
		       struct tui_rect *clipped)
{
	uint8_t w;
	uint8_t h;

	if (rect == (const struct tui_rect *)0 ||
	    clipped == (struct tui_rect *)0) {
		return -KOS_EINVAL;
	}
	clipped->x = 0u;
	clipped->y = 0u;
	clipped->w = 0u;
	clipped->h = 0u;
	if (rect->w == 0u || rect->h == 0u) {
		return 0;
	}
	if (rect->x >= tui_state.window.w || rect->y >= tui_state.window.h) {
		return 0;
	}
	w = (uint8_t)(tui_state.window.w - rect->x);
	if (rect->w < w) {
		w = rect->w;
	}
	h = (uint8_t)(tui_state.window.h - rect->y);
	if (rect->h < h) {
		h = rect->h;
	}
	clipped->x = rect->x;
	clipped->y = rect->y;
	clipped->w = w;
	clipped->h = h;
	return 0;
}

/**
 * @brief Clip one relative cell, update packed model and schedule full redraw or invert-only
 * toggle. Existing full dirty remains dominant; two attribute-only toggles cancel. model_only
 * bypasses scheduling for already-rendered operations; attributes are caller-resolved 0/1.
 * Implementation walkthrough:
 * 1. Clip and skip identical cell.
 * 2. Store without scheduling only for already-rendered model update.
 * 3. Character change requires full redraw; attribute-only changes toggle invert.
 */
void tui_priv_set_cell(uint8_t x, uint8_t y, uint8_t ch, uint8_t attr)
{
	uint16_t index;

	/* Phase 1: Clip and skip identical cell. */
	if (x >= tui_state.window.w || y >= tui_state.window.h) {
		return;
	}
	index = TUI_CELL_INDEX((uint8_t)(tui_state.window.x + x),
			       (uint8_t)(tui_state.window.y + y));
	if (tui_chars[index] == ch && tui_priv_attr(index) == attr) {
		return;
	}
	/* Phase 2: Store without scheduling only for already-rendered model update. */
	if (tui_state.model_only != 0u) {
		tui_priv_store(index, ch, attr);
		return;
	}
	if (TUI_DIRTY_TEST(index)) {
		tui_priv_store(index, ch, attr);
		tui_row_pending[(uint8_t)(tui_state.window.y + y)] = 1u;
		return;
	}
	/* Phase 3: Character change requires full redraw; attribute-only changes toggle invert. */
	if (tui_chars[index] != ch) {
		tui_priv_store(index, ch, attr);
		TUI_INVERT_CLEAR(index);
		TUI_DIRTY_SET(index);
		tui_row_pending[(uint8_t)(tui_state.window.y + y)] = 1u;
		return;
	}
	/* With the two-valued attribute model, an attr-only change is its own
	 * inverse.  Two changes before a flush cancel without touching VRAM. */
	tui_priv_store(index, ch, attr);
	if (TUI_INVERT_TEST(index)) {
		TUI_INVERT_CLEAR(index);
	} else {
		TUI_INVERT_SET(index);
	}
	tui_row_pending[(uint8_t)(tui_state.window.y + y)] = 1u;
}

/**
 * @brief Fill each cell in a caller-clipped rectangle through change tracking. Null/empty is a
 * no-op; no flush or ownership transfer occurs.
 */
void tui_priv_fill_clipped(const struct tui_rect *clipped, uint8_t ch,
			   uint8_t attr)
{
	uint8_t x;
	uint8_t y;

	if (clipped == (const struct tui_rect *)0 || clipped->w == 0u ||
	    clipped->h == 0u) {
		return;
	}
	for (y = 0u; y < clipped->h; ++y) {
		for (x = 0u; x < clipped->w; ++x) {
			tui_priv_set_cell(
				(uint8_t)(clipped->x + x),
				(uint8_t)(clipped->y + y), ch, attr);
		}
	}
}

/* Move the local cursor one cell right, clamping at the window edge. */
/**
 * @brief Increment a local x cursor until it reaches window width, allowing exactly one just-
 * past-right position without wrap.
 */
static void tui_advance(uint8_t *x)
{
	if (*x < tui_state.window.w) {
		++*x;
	}
}

/**
 * @brief Interpret printable bytes and BS/TAB/LF/CR using caller-owned local x/y. Printable
 * output clips without wrapping; LF clamps bottom, TAB clamps to final column, other controls
 * are ignored. Requires initialized nonempty window and valid mutable cursor pointers.
 * Implementation walkthrough:
 * 1. Printable path clips and advances without wrap.
 * 2. Interpret BS/TAB/LF/CR against active nonempty window.
 * 3. Ignore other controls without model/output change.
 */
void tui_priv_put_byte(uint8_t *x, uint8_t *y, uint8_t ch)
{
	struct tui_rect *window = &tui_state.window;
	uint8_t next;

	/* Phase 1: Printable path clips and advances without wrap. */
	if (ch >= 0x20u) {
		tui_priv_set_cell(*x, *y, ch, tui_state.attr);
		tui_advance(x);
		return;
	}

	/* Phase 2: Interpret BS/TAB/LF/CR against active nonempty window. */
	switch (ch) {
	case 0x08u: /* BS */
		if (*x > 0u) {
			--*x;
		}
		break;
	case 0x09u: /* TAB */
		if (*x < window->w) {
			next = (uint8_t)(((*x >> 3) + 1u) << 3);
			if (next >= window->w) {
				next = (uint8_t)(window->w - 1u);
			}
			*x = next;
		}
		break;
	case 0x0Au: /* LF */
		if ((uint8_t)(*y + 1u) < window->h) {
			++*y;
		} else {
			*y = (uint8_t)(window->h - 1u);
		}
		break;
	case 0x0Du: /* CR */
		*x = 0u;
		break;
	/* Phase 3: Ignore other controls without model/output change. */
	default:
		break;
	}
}

/**
 * @brief Set logical window-relative cursor within both dimensions; EINVAL rejects
 * uninitialized/outside with state unchanged. No physical output occurs.
 */
int tui_gotoxy(uint8_t x, uint8_t y)
{
	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	if (x >= tui_state.window.w || y >= tui_state.window.h) {
		return -KOS_EINVAL;
	}
	tui_state.cursor_x = x;
	tui_state.cursor_y = y;
	return 0;
}

/**
 * @brief Return stored window-relative x without initialization check; it can equal window width
 * after text reaches the edge.
 */
uint8_t tui_wherex(void)
{
	return tui_state.cursor_x;
}

/**
 * @brief Return stored window-relative y without initialization check.
 */
uint8_t tui_wherey(void)
{
	return tui_state.cursor_y;
}

/**
 * @brief Schedule visible cursor state while initialized; otherwise EINVAL. Physical
 * synchronization occurs at flush.
 */
int tui_cursor_show(void)
{
	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	tui_state.cursor_visible = 1u;
	return 0;
}

/**
 * @brief Schedule hidden cursor state while initialized; otherwise EINVAL. Does not immediately
 * issue terminal output.
 */
int tui_cursor_hide(void)
{
	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	tui_state.cursor_visible = 0u;
	return 0;
}

/**
 * @brief Consume one byte through model text/control interpretation and return one, even if
 * clipped. EINVAL rejects uninitialized; cursor changes persist until altered.
 */
int tui_putc(char ch)
{
	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	tui_priv_put_byte(&tui_state.cursor_x, &tui_state.cursor_y,
			  (uint8_t)ch);
	return 1;
}

/**
 * @brief Consume readable NUL-terminated text into model/cursor and return attempted byte count.
 * EINVAL rejects null/uninitialized; caller bounds count to signed int range. No newline is
 * appended and no flush occurs.
 */
int tui_puts(const char *text)
{
	int count = 0;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	if (text == (const char *)0) {
		return -KOS_EINVAL;
	}
	while (*text != '\0') {
		tui_priv_put_byte(&tui_state.cursor_x, &tui_state.cursor_y,
				  (uint8_t)*text);
		++text;
		++count;
	}
	return count;
}

/**
 * @brief Consume length bytes, including embedded controls/NUL, into model/cursor. After init,
 * zero length succeeds even for null text; otherwise null returns EINVAL. Signed result cannot
 * represent lengths above 32767 although all bytes are consumed.
 */
int tui_write(const char *text, uint16_t length)
{
	uint16_t i;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	if (length == 0u) {
		return 0;
	}
	if (text == (const char *)0) {
		return -KOS_EINVAL;
	}
	for (i = 0u; i < length; ++i) {
		tui_priv_put_byte(&tui_state.cursor_x, &tui_state.cursor_y,
				  (uint8_t)text[i]);
	}
	return (int)length;
}

/**
 * @brief Interpret one byte using local relative coordinates, preserving global cursor; returns
 * one even when clipped. EINVAL rejects uninitialized.
 */
int tui_putc_xy(uint8_t x, uint8_t y, char ch)
{
	uint8_t draw_x = x;
	uint8_t draw_y = y;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	tui_priv_put_byte(&draw_x, &draw_y, (uint8_t)ch);
	return 1;
}

/**
 * @brief Consume a readable NUL string with local relative cursor, preserving global cursor.
 * EINVAL rejects null/uninitialized; caller bounds signed count. Control bytes retain their
 * ordinary cursor semantics.
 */
int tui_puts_xy(uint8_t x, uint8_t y, const char *text)
{
	uint8_t draw_x = x;
	uint8_t draw_y = y;
	int count = 0;

	if (tui_state.initialized == 0u) {
		return -KOS_EINVAL;
	}
	if (text == (const char *)0) {
		return -KOS_EINVAL;
	}
	while (*text != '\0') {
		tui_priv_put_byte(&draw_x, &draw_y, (uint8_t)*text);
		++text;
		++count;
	}
	return count;
}
