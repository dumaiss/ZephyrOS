/* KonaOS TUI SDK: optional procedural widgets.
 *
 * `libtui_widgets` is a separate archive over the public `libtui` core.
 * It has no object model, callbacks, heap, event loop, terminal
 * sequences, CP850 constants, or OS calls.  All coordinates are relative
 * to the active logical window; controls clip to it.
 *
 * Results.  Render-only calls return 0 or a negated KOS_E* value.  A null
 * required pointer or an invalid mask/rectangle is -KOS_EINVAL.
 * `tui_menu_run` returns the chosen item ID or TUI_ID_NONE on ESC or
 * invalid input.  `tui_message_box` and `tui_confirm` return the chosen
 * TUI_ID_* or TUI_ID_NONE when cancelled/refused.  `tui_input_run`
 * returns 1 on ENTER, 0 on ESC, or a negative error.
 *
 * Buttons.  A `buttons` mask has bit TUI_ID_* set for each button, using
 * TUI_BUTTON().  The only valid bits are OK, CANCEL, YES and NO; a zero
 * or foreign-bit mask is invalid.  Buttons are ordered OK, YES, NO,
 * CANCEL.  The first present button has focus; left/right or TAB moves
 * focus, ENTER chooses the focused ID, and ESC chooses CANCEL when
 * present or TUI_ID_NONE otherwise.
 *
 * Navigation.  Menus use left/right, ENTER, their declared shortcut, and
 * ESC.  The list box renderer does not implement navigation.  Input editing
 * accepts printable bytes, left/right, HOME/END, BS/DELETE; ENTER returns success
 * and ESC returns cancellation while retaining in-place edits.  `tui_menubar` reads `selected` as an item ID
 * (not an index); `tui_menu_run` starts on the first item.
 *
 * Modal storage.  Message and confirmation boxes are non-reentrant.  A
 * nested modal call is refused.  The separately linked modal member owns
 * one static 60 x 16 cell save buffer; render-only programs do not link
 * it.  Post-save modal exits attempt cell restoration; final flush errors are ignored.
 */

#ifndef KONA_TUI_WIDGETS_H
#define KONA_TUI_WIDGETS_H

#include "tui.h"

typedef uint16_t tui_id_t;

#define TUI_ID_NONE    0u
#define TUI_ID_OK      1u
#define TUI_ID_CANCEL  2u
#define TUI_ID_YES     3u
#define TUI_ID_NO      4u

/**
 * Form one uint16 button bit; caller supplies a representable shift id, while modal admission
 * accepts only known nonzero bits.
 */
#define TUI_BUTTON(id) ((uint16_t)(1u << (id)))

/**
 * Caller-owned immutable menu item array and readable NUL labels, borrowed throughout
 * render/blocking run. id is returned as supplied, shortcut NONE disables matching;
 * zero/duplicate ids are not rejected. Labels and accumulated geometry must fit implementation
 * arithmetic.
 */
struct tui_menu_item {
	const char *label;
	tui_key_t shortcut;
	tui_id_t id;
};

/**
 * Caller-owned mutable list descriptor borrowing immutable items/NUL strings. Render normalizes
 * selected/top only when box has usable interior; empty list resets both. No item/resource
 * ownership transfer or list interaction loop exists.
 */
struct tui_list {
	const char * const *items;
	uint16_t count;
	uint16_t selected;
	uint16_t top;
};

/**
 * @brief Blank and draw text on active window's last row using STATUS style. EINVAL rejects
 * null/unavailable window; caller supplies representable NUL string. Internal fill errors are
 * ignored; no flush or global cursor/style change.
 * @param[in] text Borrowed readable NUL-terminated string, or exactly length bytes for explicit-
 * length calls; embedded control handling is stated above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_statusbar(const char *text);

/**
 * @brief Draw borrowed labels across first row, resolve selected id to highlight and blank
 * remainder. EINVAL rejects null selected, invalid items or unavailable window. selected is read
 * but not written; labels/count stay caller-owned and internal fill errors are ignored.
 * @param[in] items Borrowed item array of count entries and readable NUL labels, stable
 * throughout blocking run where applicable.
 * @param[in] count Number of borrowed menu entries; run requires nonzero.
 * @param[in] selected Readable selected item ID used only for highlighting; tui_menubar does not
 * modify it.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_menubar(const struct tui_menu_item *items,
		uint8_t count,
		tui_id_t *selected);

/**
 * @brief Run a modal box for nonnull title/message and valid nonzero button mask; return chosen
 * id or NONE on refusal/cancellation/failure. Borrows strings for blocking call, attempts cell
 * restoration and ignores final flush; no cursor/style snapshot is saved.
 * @param[in] title Borrowed readable NUL-terminated title, valid for complete call.
 * @param[in] message Borrowed readable NUL-terminated message, retained during blocking dialog.
 * @param[in] buttons Nonzero mask of OK/CANCEL/YES/NO button bits only.
 * @return Selected item/button ID, or TUI_ID_NONE as described above.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
tui_id_t tui_message_box(const char *title,
			 const char *message,
			 uint16_t buttons);

/**
 * @brief Run YES/NO modal with YES initially focused; ESC returns NONE. Lifetime, shared storage
 * and best-effort restoration follow tui_message_box.
 * @param[in] title Borrowed readable NUL-terminated title, valid for complete call.
 * @param[in] message Borrowed readable NUL-terminated message, retained during blocking dialog.
 * @return Selected item/button ID, or TUI_ID_NONE as described above.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
tui_id_t tui_confirm(const char *title,
		     const char *message);

/**
 * @brief Draw clipped bracketed label with focus style; id is ignored by this render-only call.
 * EINVAL rejects null/unavailable window, outside succeeds unchanged. Caller bounds NUL label
 * length/arithmetic; no input or implicit flush occurs.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] label Borrowed readable NUL-terminated label with representable length and
 * geometry.
 * @param[in] id Caller item id; render-only button ignores it.
 * @param[in] focused Nonzero selects reverse focused appearance; no input focus ownership is
 * acquired.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_button(uint8_t x, uint8_t y,
	       const char *label,
	       tui_id_t id,
	       uint8_t focused);

/**
 * @brief Draw NUL text clipped from relative x/y with NORMAL style. EINVAL rejects
 * null/unavailable window; outside succeeds unchanged. No cursor/style change or flush.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] text Borrowed readable NUL-terminated string, or exactly length bytes for explicit-
 * length calls; embedded control handling is stated above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_label(uint8_t x, uint8_t y,
	      const char *text);

/**
 * @brief Render bounded caller buffer into a clipped input field without editing or termination.
 * EINVAL rejects null/zero size/zero width/unavailable window; outside succeeds unchanged.
 * Capacity scan reads at most size-1 bytes; no interaction or flush occurs.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] width Requested visible width in cells, clipped at active-window edge.
 * @param[in] buffer Readable caller text extent of buffer_size bytes; renderer reads at most
 * size-1 bytes and does not edit/terminate it.
 * @param[in] buffer_size Caller buffer capacity in bytes; nonzero for input, sufficient for
 * clipped saved-cell region for save/restore.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_input(uint8_t x, uint8_t y,
	      uint8_t width,
	      char *buffer,
	      uint16_t buffer_size);

/**
 * @brief Render bracket, X/space and borrowed label from nonnull checked value without modifying
 * it. EINVAL rejects null/unavailable window; outside succeeds unchanged. This is render-only
 * and does not toggle state.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] label Borrowed readable NUL-terminated label with representable length and
 * geometry.
 * @param[in] checked Readable boolean display value; render call does not toggle it.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_checkbox(uint8_t x, uint8_t y,
		 const char *label,
		 uint8_t *checked);

/**
 * @brief Validate borrowed item strings, clip/frame box and normalize caller-owned selected/top
 * to keep selection visible. EINVAL rejects pointers/items/clip failure; empty/small clips may
 * return before normalization. Draw only; no arrow/page input loop is implemented and internal
 * output errors can be ignored.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @param[in,out] list Caller-owned mutable list descriptor borrowing item strings; selected/top
 * may be normalized.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_listbox(const struct tui_rect *rect,
		struct tui_list *list);

/**
 * @brief Validate borrowed labels, repeatedly draw/flush and process arrows, shortcuts,
 * ENTER/ESC or mouse. Return selected id or NONE for cancellation/admission/output failure.
 * Mouse label boundaries use eight-bit arithmetic; caller bounds total menu geometry. No
 * background/cursor restoration occurs.
 * @param[in] items Borrowed item array of count entries and readable NUL labels, stable
 * throughout blocking run where applicable.
 * @param[in] count Number of borrowed menu entries; run requires nonzero.
 * @return Selected item/button ID, or TUI_ID_NONE as described above.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
tui_id_t tui_menu_run(const struct tui_menu_item *items,
		      uint8_t count);

/**
 * @brief Edit caller buffer in place with insertion/deletion and horizontal viewport, returning
 * one on ENTER, zero on ESC or EINVAL for admission/flush failure. Initial scan forces
 * termination at size-1; ESC retains edits and cursor changes. Buffer remains caller-owned; no
 * saved-screen/cursor rollback occurs.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] width Requested visible width in cells, clipped at active-window edge.
 * @param[in,out] buffer Writable caller text extent of buffer_size bytes; initial truncation and
 * all edits persist on ESC/error.
 * @param[in] buffer_size Caller buffer capacity in bytes; nonzero for input, sufficient for
 * clipped saved-cell region for save/restore.
 * @return One on ENTER, zero on ESC, or negative admission/flush error; edits persist.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_input_run(uint8_t x, uint8_t y,
		  uint8_t width,
		  char *buffer,
		  uint16_t buffer_size);

#endif /* KONA_TUI_WIDGETS_H */
