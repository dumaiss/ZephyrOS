/* Separately linked modal member: message and confirmation boxes.
 *
 * The member owns the only hidden widget backing store, one static 60 x
 * 16 cell buffer.  It saves the covered region before drawing and
 * attempts restoration on every post-save exit path; final flush is ignored.  Modal calls are non-reentrant.  With
 * the mouse enabled, a left press on a button chooses it; the mouse is
 * reached through tui_mouse_hook only.
 */

#include "widget_internal.h"

#define W_MODAL_COLS 60u
#define W_MODAL_ROWS 16u

/**
 * Modal member owns60x16 saved-cell buffer, nonreentrancy latch, four click ranges and immutable
 * OK/YES/NO/CANCEL ordering. Save precedes active claim; post-save exits attempt restore, clear
 * active and ignore final flush. No caller cursor/style snapshot is retained.
 */
static struct tui_cell w_modal_cells[W_MODAL_COLS * W_MODAL_ROWS];
/**
 * Modal member owns60x16 saved-cell buffer, nonreentrancy latch, four click ranges and immutable
 * OK/YES/NO/CANCEL ordering. Save precedes active claim; post-save exits attempt restore, clear
 * active and ignore final flush. No caller cursor/style snapshot is retained.
 */
static uint8_t w_modal_active;
/* Where w_modal_buttons() drew each button, for the click test: the
 * first column and the column after it; unused buttons are empty. */
/**
 * Modal member owns60x16 saved-cell buffer, nonreentrancy latch, four click ranges and immutable
 * OK/YES/NO/CANCEL ordering. Save precedes active claim; post-save exits attempt restore, clear
 * active and ignore final flush. No caller cursor/style snapshot is retained.
 */
static uint8_t w_modal_button_x[4];
/**
 * Modal member owns60x16 saved-cell buffer, nonreentrancy latch, four click ranges and immutable
 * OK/YES/NO/CANCEL ordering. Save precedes active claim; post-save exits attempt restore, clear
 * active and ignore final flush. No caller cursor/style snapshot is retained.
 */
static uint8_t w_modal_button_end[4];

/**
 * Modal member owns60x16 saved-cell buffer, nonreentrancy latch, four click ranges and immutable
 * OK/YES/NO/CANCEL ordering. Save precedes active claim; post-save exits attempt restore, clear
 * active and ignore final flush. No caller cursor/style snapshot is retained.
 */
static const tui_id_t w_button_order[4] = {
	TUI_ID_OK, TUI_ID_YES, TUI_ID_NO, TUI_ID_CANCEL
};

/**
 * @brief Return immutable literal for known button id or empty literal otherwise; caller never
 * frees or modifies it.
 */
static const char *w_button_label(tui_id_t id)
{
	switch (id) {
	case TUI_ID_OK:
		return "OK";
	case TUI_ID_YES:
		return "YES";
	case TUI_ID_NO:
		return "NO";
	case TUI_ID_CANCEL:
		return "CANCEL";
	default:
		return "";
	}
}

/**
 * @brief Center a box limited to 60x16 inside current window. Caller has already checked window
 * availability; this helper ignores the repeated get_window result.
 */
static void w_modal_box(struct tui_rect *box)
{
	struct tui_rect window;

	(void)tui_get_window(&window);
	box->w = window.w > W_MODAL_COLS ? W_MODAL_COLS : window.w;
	box->h = window.h > W_MODAL_ROWS ? W_MODAL_ROWS : window.h;
	box->x = (uint8_t)((window.w - box->w) / 2u);
	box->y = (uint8_t)((window.h - box->h) / 2u);
}

/**
 * @brief Attempt one normal-style model cell write for message rendering; ignores fill error and
 * preserves global style/cursor.
 */
static void w_modal_put(uint8_t x, uint8_t y, char ch)
{
	struct tui_rect cell;

	cell.x = x;
	cell.y = y;
	cell.w = 1u;
	cell.h = 1u;
	(void)tui_fill(&cell, ch, TUI_STYLE_NORMAL);
}

/**
 * @brief Wrap message words/newlines into box interior, skipping repeated spaces and clipping
 * lines. Caller supplies nonnull readable NUL string and box at least 5x5; long words split
 * across rows, fills are best effort.
 * Implementation walkthrough:
 * 1. Read bounded box lines from trusted terminated message.
 * 2. Scan next word; repeated spaces are skipped.
 * 3. Split words at width and stop at interior line count.
 */
static void w_modal_message(const struct tui_rect *box, const char *message)
{
	uint8_t width = (uint8_t)(box->w - 4u);
	uint8_t lines = (uint8_t)(box->h - 4u);
	uint8_t line = 0u;
	uint8_t col = 0u;
	const char *p = message;

	/* Phase 1: Read bounded box lines from trusted terminated message. */
	while (*p != '\0' && line < lines) {
		const char *word;
		uint16_t length = 0u;
		uint16_t i = 0u;

		if (*p == '\n') {
			++p;
			++line;
			col = 0u;
			continue;
		}
		if (*p == ' ') {
			++p;
			continue;
		}
	/* Phase 2: Scan next word; repeated spaces are skipped. */
		word = p;
		while (word[length] != '\0' && word[length] != ' ' &&
		       word[length] != '\n') {
			++length;
		}
		if (col != 0u) {
			if (col >= width) {
				++line;
				col = 0u;
				if (line >= lines) {
					break;
				}
			} else {
				w_modal_put((uint8_t)(box->x + 2u + col),
					    (uint8_t)(box->y + 1u + line), ' ');
				++col;
			}
		}
	/* Phase 3: Split words at width and stop at interior line count. */
		while (i < length && line < lines) {
			if (col >= width) {
				++line;
				col = 0u;
				if (line >= lines) {
					break;
				}
			}
			w_modal_put((uint8_t)(box->x + 2u + col),
				    (uint8_t)(box->y + 1u + line),
				    word[i]);
			++col;
			++i;
		}
		p = word + length;
	}
}

/**
 * @brief Center known button labels, record byte click bounds and draw focused style. Caller
 * supplies at most four valid ids and box geometry; fill/button failures are ignored, ends clear
 * unused hit regions.
 */
static void w_modal_buttons(const struct tui_rect *box,
			    const tui_id_t *ids, uint8_t count,
			    uint8_t focus)
{
	uint16_t total = 0u;
	uint16_t start;
	uint8_t i;

	for (i = 0u; i < 4u; ++i) {
		w_modal_button_end[i] = 0u;
	}
	for (i = 0u; i < count; ++i) {
		total = (uint16_t)(total + w_strlen(w_button_label(ids[i])) +
				   5u);
	}
	if (total > box->w) {
		total = box->w;
	}
	start = (uint16_t)box->x + (uint16_t)((box->w - total) / 2u);
	if (start <= (uint16_t)box->x) {
		start = (uint16_t)box->x + 1u;
	}
	for (i = 0u; i < count; ++i) {
		const char *label = w_button_label(ids[i]);
		uint16_t width = (uint16_t)(w_strlen(label) + 4u);

		if (start >= (uint16_t)(box->x + box->w)) {
			break;
		}
		(void)tui_button((uint8_t)start,
				 (uint8_t)(box->y + box->h - 2u),
				 label, ids[i], i == focus);
		w_modal_button_x[i] = (uint8_t)start;
		w_modal_button_end[i] = (uint8_t)(start + width);
		start = (uint16_t)(start + width + 1u);
	}
}

/**
 * @brief Validate nonreentrant modal admission, save covered cells, draw and handle
 * focus/buttons, then attempt restore on every post-save exit. Return NONE on refusal/restore
 * failure; final flush is ignored so returned choice does not prove visible restoration. Shared
 * 60x16 buffer and hit arrays serialize modal calls.
 * Implementation walkthrough:
 * 1. Validate mask/nonreentrancy/window and derive present buttons.
 * 2. Save caller-covered region before claiming static modal storage.
 * 3. Draw and flush box before event loop.
 * 4. Resolve key/mouse selection and focus changes.
 * 5. Attempt restore on every post-save exit; release active flag then ignore final flush.
 */
static tui_id_t w_modal_run(const char *title, const char *message,
			    uint16_t buttons)
{
	struct tui_rect box;
	tui_id_t present[4];
	uint8_t count = 0u;
	uint8_t focus = 0u;
	uint8_t i;
	tui_id_t result = TUI_ID_NONE;
	tui_key_t key;

	/* Phase 1: Validate mask/nonreentrancy/window and derive present buttons. */
	if (title == (const char *)0 || message == (const char *)0 ||
	    !w_button_mask_valid(buttons) || w_modal_active != 0u) {
		return TUI_ID_NONE;
	}
	if (tui_get_window(&box) < 0) {
		return TUI_ID_NONE;
	}
	w_modal_box(&box);
	if (box.w < 5u || box.h < 5u) {
		return TUI_ID_NONE;
	}
	for (i = 0u; i < 4u; ++i) {
		if ((uint16_t)(buttons & TUI_BUTTON(w_button_order[i])) != 0u) {
			present[count] = w_button_order[i];
			++count;
		}
	}
	if (count == 0u) {
		return TUI_ID_NONE;
	}
	/* Phase 2: Save caller-covered region before claiming static modal storage. */
	if (tui_saved_size(&box) == 0u ||
	    tui_saved_size(&box) > (uint16_t)sizeof(w_modal_cells) ||
	    tui_save(&box, w_modal_cells,
		     (uint16_t)sizeof(w_modal_cells)) < 0) {
		return TUI_ID_NONE;
	}
	w_modal_active = 1u;

	/* Phase 3: Draw and flush box before event loop. */
	w_blank(box.x, box.y, box.w, box.h, TUI_STYLE_NORMAL);
	if (tui_frame_title(&box, TUI_FRAME_SINGLE, TUI_STYLE_TITLE,
			    title) < 0) {
		goto done;
	}
	w_modal_message(&box, message);
	w_modal_buttons(&box, present, count, focus);
	if (tui_flush() < 0) {
		goto done;
	}

	/* Phase 4: Resolve key/mouse selection and focus changes. */
	for (;;) {
		key = tui_getkey();
		if (key == TUI_KEY_MOUSE) {
			struct tui_mouse ev;

			if (tui_mouse_hook->get(&ev) < 0 ||
			    (ev.pressed & TUI_MOUSE_LEFT) == 0u ||
			    ev.wrow != (int8_t)(box.y + box.h - 2u)) {
				continue;
			}
			for (i = 0u; i < count; ++i) {
				if ((uint8_t)ev.wcol >= w_modal_button_x[i] &&
				    (uint8_t)ev.wcol < w_modal_button_end[i]) {
					break;
				}
			}
			if (i < count) {
				result = present[i];
				break;
			}
			continue;
		}
		if (key == TUI_KEY_ESC) {
			for (i = 0u; i < count; ++i) {
				if (present[i] == TUI_ID_CANCEL) {
					result = TUI_ID_CANCEL;
					break;
				}
			}
			break;
		}
		if (key == 0x000Du || key == 0x000Au) {
			result = present[focus];
			break;
		}
		if (key == TUI_KEY_LEFT || key == TUI_KEY_RIGHT ||
		    key == 0x0009u) {
			if (key == TUI_KEY_LEFT) {
				if (focus == 0u) {
					focus = (uint8_t)(count - 1u);
				} else {
					--focus;
				}
			} else {
				++focus;
				if (focus >= count) {
					focus = 0u;
				}
			}
			w_modal_buttons(&box, present, count, focus);
			if (tui_flush() < 0) {
				goto done;
			}
		}
	}

	/* Phase 5: Attempt restore on every post-save exit; release active flag then ignore final flush. */
done:
	if (tui_restore(&box, w_modal_cells,
			(uint16_t)sizeof(w_modal_cells)) < 0) {
		result = TUI_ID_NONE;
	}
	w_modal_active = 0u;
	(void)tui_flush();
	return result;
}

/**
 * @brief Run a modal box for nonnull title/message and valid nonzero button mask; return chosen
 * id or NONE on refusal/cancellation/failure. Borrows strings for blocking call, attempts cell
 * restoration and ignores final flush; no cursor/style snapshot is saved.
 */
tui_id_t tui_message_box(const char *title, const char *message,
			 uint16_t buttons)
{
	return w_modal_run(title, message, buttons);
}

/**
 * @brief Run YES/NO modal with YES initially focused; ESC returns NONE. Lifetime, shared storage
 * and best-effort restoration follow tui_message_box.
 */
tui_id_t tui_confirm(const char *title, const char *message)
{
	return w_modal_run(title, message,
			   (uint16_t)(TUI_BUTTON(TUI_ID_YES) |
				      TUI_BUTTON(TUI_ID_NO)));
}
