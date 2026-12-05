/* KonaOS TUI SDK: the core text-screen library.
 *
 * libtui uses the SDK VT100 key decoder and the logical text screen.  The
 * IOC translates keyboard events into VT100 bytes, the console transports
 * and renders bytes, and applications own UI policy.  A program includes
 * this header and links `libtui`; it never emits terminal sequences itself.
 *
 * Results.  Lifecycle, cursor, window, style, drawing, clear, save and
 * restore calls return 0 on success or a negated KOS_E* value on failure.
 * A null required pointer, an invalid enum, an invalid rectangle, an
 * operation before tui_init(), window-stack overflow/underflow, or an
 * unmatched tui_end() returns -KOS_EINVAL.  tui_putc() returns 1;
 * tui_write(), tui_puts() and their _xy forms return the number of input
 * bytes consumed, even where clipping prevents a cell change.  The
 * formatting calls return their formatted byte count.
 *
 * Geometry.  TUI v1 has one logical geometry, which tui_get_size()
 * reports; applications query it instead of embedding the numbers.
 *
 * Storage.  The library has static storage only: no heap and no OS-visible
 * global state.  Save/restore buffers belong to the caller.
 *
 * Lifecycle.  tui_init() makes the terminal and the model agree, and can be called again after tui_shutdown(); a second call while initialized returns
 * -KOS_EINVAL and leaves the screen untouched.  tui_shutdown() is
 * idempotent and attempts restoration of normal rendition and a visible cursor.
 */

#ifndef KONA_TUI_H
#define KONA_TUI_H

#include "kos/types.h"
#include "kos/errno.h"
#include "kos/key.h"

typedef uint16_t tui_key_t;
typedef uint8_t  tui_style_t;
typedef uint8_t  tui_frame_style_t;

/**
 * Caller-owned byte logical grid dimensions. tui_init clamps console INFO to compiled capacity;
 * this record owns no model storage and does not dynamically resize it.
 */
struct tui_size {
	uint8_t cols;
	uint8_t rows;
};

/**
 * Caller-owned byte rectangle. Windows use absolute screen coordinates; drawing/save operations
 * interpret rectangles relative to active window. Zero extents are operation-specific no-
 * ops/refusals; widened endpoint arithmetic belongs to each operation.
 */
struct tui_rect {
	uint8_t x;
	uint8_t y;
	uint8_t w;
	uint8_t h;
};

/**
 * Caller-owned two-byte saved cell: literal glyph and resolved attribute. Row-major save format
 * has no rectangle/window/cursor metadata; retain matching clipped geometry for restore. attr is
 * supported as0/1, independent of semantic style.
 */
struct tui_cell {
	uint8_t ch;
	uint8_t attr;
};

/**
 * @brief Query console geometry, clamp to compiled capacity and reset model before writing
 * initialization sequences. EINVAL rejects repeat init, ENOTSUP rejects zero grid; transport
 * errors propagate with partial output/model changes. Set initialized only after final flush
 * success.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int  tui_init(void);
/**
 * @brief If initialized, disable mouse, attempt pending flush and terminal restoration, then
 * clear initialized/depth regardless of errors. Idempotent best effort; successful physical
 * restoration is not acknowledged by this void API.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
void tui_shutdown(void);

/**
 * @brief Require initialized state, try semantic RENDER until ENOTSUP then permanently select
 * ANSI. If RENDER had worked, schedule full repaint before fallback. Return backend error with
 * its actual partial effects; explicit flush operates inside transactions too.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int  tui_flush(void);

/**
 * @brief Increment initialized transaction nesting up to eight, silently saturating; before init
 * do nothing. Caller must keep unmatched begins within the bound to retain nesting
 * correspondence.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
void tui_begin(void);
/**
 * @brief Reject uninitialized/unmatched end with EINVAL. Decrement depth before flushing at
 * zero; a flush failure does not restore transaction depth or undo output/model changes.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int  tui_end(void);

/**
 * @brief Copy clamped logical geometry to nonnull out while initialized, otherwise EINVAL; does
 * not query console again.
 * @param[out] out Writable result record/scalar; fields and partial-failure behavior are
 * described above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_get_size(struct tui_size *out);

/**
 * @brief Set logical window-relative cursor within both dimensions; EINVAL rejects
 * uninitialized/outside with state unchanged. No physical output occurs.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int     tui_gotoxy(uint8_t x, uint8_t y);
/**
 * @brief Return stored window-relative x without initialization check; it can equal window width
 * after text reaches the edge.
 * @return Stored scalar value as described above; no initialization error channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
uint8_t tui_wherex(void);
/**
 * @brief Return stored window-relative y without initialization check.
 * @return Stored scalar value as described above; no initialization error channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
uint8_t tui_wherey(void);

/**
 * @brief Schedule visible cursor state while initialized; otherwise EINVAL. Physical
 * synchronization occurs at flush.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_cursor_show(void);
/**
 * @brief Schedule hidden cursor state while initialized; otherwise EINVAL. Does not immediately
 * issue terminal output.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_cursor_hide(void);

/**
 * @brief Consume one byte through model text/control interpretation and return one, even if
 * clipped. EINVAL rejects uninitialized; cursor changes persist until altered.
 * @param[in] ch One byte glyph/control according to operation semantics.
 * @return Attempted/consumed byte count or negative admission error; clipping does not reduce
 * count.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_putc(char ch);
/**
 * @brief Consume readable NUL-terminated text into model/cursor and return attempted byte count.
 * EINVAL rejects null/uninitialized; caller bounds count to signed int range. No newline is
 * appended and no flush occurs.
 * @param[in] text Borrowed readable NUL-terminated string, or exactly length bytes for explicit-
 * length calls; embedded control handling is stated above.
 * @return Attempted/consumed byte count or negative admission error; clipping does not reduce
 * count.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_puts(const char *text);
/**
 * @brief Consume length bytes, including embedded controls/NUL, into model/cursor. After init,
 * zero length succeeds even for null text; otherwise null returns EINVAL. Signed result cannot
 * represent lengths above 32767 although all bytes are consumed.
 * @param[in] text Borrowed readable NUL-terminated string, or exactly length bytes for explicit-
 * length calls; embedded control handling is stated above.
 * @param[in] length Number of source bytes; output count may include clipped/control bytes.
 * @return Attempted/consumed byte count or negative admission error; clipping does not reduce
 * count.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_write(const char *text, uint16_t length);

/**
 * @brief Interpret one byte using local relative coordinates, preserving global cursor; returns
 * one even when clipped. EINVAL rejects uninitialized.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] ch One byte glyph/control according to operation semantics.
 * @return Attempted/consumed byte count or negative admission error; clipping does not reduce
 * count.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_putc_xy(uint8_t x, uint8_t y, char ch);
/**
 * @brief Consume a readable NUL string with local relative cursor, preserving global cursor.
 * EINVAL rejects null/uninitialized; caller bounds signed count. Control bytes retain their
 * ordinary cursor semantics.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] text Borrowed readable NUL-terminated string, or exactly length bytes for explicit-
 * length calls; embedded control handling is stated above.
 * @return Attempted/consumed byte count or negative admission error; clipping does not reduce
 * count.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_puts_xy(uint8_t x, uint8_t y, const char *text);

/**
 * @brief Write length literal glyph bytes at relative x/y with supported attr0/1; control bytes
 * are stored literally and global cursor/style persist. EINVAL rejects uninitialized or null
 * text even length0; empty/outside succeeds. Attribute is actually masked to a low nibble
 * without validation. Source remains caller-owned/readable for clipped span; no flush. Shared
 * assembly scratch and alternate registers require serialized foreground use.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] text Borrowed readable NUL-terminated string, or exactly length bytes for explicit-
 * length calls; embedded control handling is stated above.
 * @param[in] length Number of source bytes; output count may include clipped/control bytes.
 * @param[in] attr Resolved binary model attribute0normal/1reverse; literal-row implementation
 * masks low nibble without rejecting other values.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_put_text(uint8_t x, uint8_t y, const char *text, uint8_t length,
		 uint8_t attr);

/**
 * @brief Format into the active window and publish resulting logical cursor. EINVAL rejects
 * null/uninitialized; valid varargs/types, bounded numeric widths and total signed count are
 * caller obligations. Returns attempted byte count including clipped cells; does not flush.
 * @param[in] format Borrowed NUL-terminated format; varargs types match conversions and numeric
 * widths/count remain representable.
 * @return Attempted/consumed byte count or negative admission error; clipping does not reduce
 * count.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_printf(const char *format, ...);
/**
 * @brief Format using a local window-relative cursor, preserving global cursor.
 * Pointer/state/type/width/count obligations match tui_printf; positions clip through byte
 * interpreter and output is model-only.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] format Borrowed NUL-terminated format; varargs types match conversions and numeric
 * widths/count remain representable.
 * @return Attempted/consumed byte count or negative admission error; clipping does not reduce
 * count.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_printf_xy(uint8_t x, uint8_t y, const char *format, ...);

/**
 * @brief Blank active window/current attribute and home cursor. EINVAL rejects uninitialized; no
 * immediate output or window-stack change.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_clear(void);
/**
 * @brief Blank current row from logical cursor to right edge using current attribute. EINVAL
 * rejects uninitialized; just-past-right cursor is successful no-op.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_clreol(void);
/**
 * @brief Blank full active-window current row with current attribute, preserving cursor; EINVAL
 * rejects uninitialized.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_clrline(void);

/**
 * @brief Shift window rows downward from bottom toward cursor to preserve overlap, then blank
 * cursor row. EINVAL rejects uninitialized; cursor outside height is no-op. Schedules changed
 * cells; does not use semantic hardware scroll.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_insert_line(void);
/**
 * @brief Shift window rows upward toward cursor, preserving overlap, then blank last row. EINVAL
 * rejects uninitialized; cursor outside height is no-op. Cursor/style persist; output waits for
 * flush.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_delete_line(void);

/*
 * Move a full-width absolute screen region by one row without repainting
 * every retained cell.  The exposed row is filled with the current
 * attribute.  A console without semantic render scrolling returns
 * -KOS_ENOTSUP and leaves the logical screen unchanged.
 */
/**
 * Public enum constants for absolute semantic scroll direction. Values are native API constants;
 * callers validate against operation-specific checks, and no storage/resource is owned.
 */
enum {
	TUI_SCROLL_UP = 0,
	TUI_SCROLL_DOWN
};

/**
 * @brief Scroll a full-width absolute screen region one row in direction UP/DOWN. Require
 * nonzero height, valid direction and widened top+height within screen (implementation byte
 * addition can wrap). EINVAL rejects checked geometry/state; flush/provider errors propagate,
 * ENOTSUP refuses ANSI, nonexact success EIO. Flush occurs before semantic request; only exact
 * ten-byte acknowledgment shifts clean model. Earlier physical/flush effects can survive
 * failure. Global window/cursor/style persist; no transaction-depth deferral.
 * @param[in] top Zero-based absolute screen first row, independent of active window.
 * @param[in] height Requested visible row count; semantic scroll requires positive bounded
 * screen region.
 * @param[in] direction TUI_SCROLL_UP or TUI_SCROLL_DOWN.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_scroll_rows(uint8_t top, uint8_t height, uint8_t direction);

/* ---- window / clipping --------------------------------------------- */

/**
 * @brief Install nonempty absolute screen-bounded rectangle and home cursor. EINVAL rejects
 * state/bounds; nesting stack and cell contents remain unchanged.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] w Nonzero absolute window width in cells.
 * @param[in] h Nonzero absolute window height in cells.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_window(uint8_t x, uint8_t y, uint8_t w, uint8_t h);

/**
 * @brief Install full screen and home cursor while initialized, otherwise EINVAL. Does not clear
 * nesting stack or cells.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_reset_window(void);

/**
 * @brief Copy active absolute window to nonnull out while initialized, otherwise EINVAL.
 * @param[out] out Writable result record/scalar; fields and partial-failure behavior are
 * described above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_get_window(struct tui_rect *out);

/**
 * @brief Save only current rectangle on four-entry stack, install supplied absolute screen-
 * bounded rect and home cursor. EINVAL rejects null/state/bounds/full stack; cursor/style are
 * not saved and child need not fit parent.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_push_window(const struct tui_rect *rect);
/**
 * @brief Restore previous rectangle and home cursor after decrementing stack. EINVAL rejects
 * uninitialized/empty; does not restore cursor/style/cells from push time.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_pop_window(void);

/* ---- styles --------------------------------------------------------- */

/**
 * Public enum constants for semantic style selection. Values are native API constants; callers
 * validate against operation-specific checks, and no storage/resource is owned.
 */
enum {
	TUI_STYLE_NORMAL = 0,
	TUI_STYLE_TITLE,
	TUI_STYLE_SELECTED,
	TUI_STYLE_DISABLED,
	TUI_STYLE_ERROR,
	TUI_STYLE_INPUT,
	TUI_STYLE_STATUS,
	TUI_STYLE_ACCENT,
	TUI_STYLE_COUNT
};

/**
 * @brief Validate initialized semantic style, store style and resolved attribute; EINVAL
 * preserves state. Later set_attr can intentionally diverge stored style from attribute.
 * @param[in] style Semantic text style or frame enum as declared; supported ranges are checked
 * by public operation.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_set_style(tui_style_t style);
/**
 * @brief Return last stored semantic style without initialization check; explicit attribute
 * changes do not alter it.
 * @return Stored scalar value as described above; no initialization error channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
tui_style_t tui_get_style(void);

/**
 * @brief Store low-level attribute 0 or 1 while initialized; EINVAL otherwise. Does not update
 * semantic style or existing cells.
 * @param[in] attr Resolved binary model attribute0normal/1reverse; literal-row implementation
 * masks low nibble without rejecting other values.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_set_attr(uint8_t attr);
/**
 * @brief Return current resolved attribute without initialization check.
 * @return Stored scalar value as described above; no initialization error channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
uint8_t tui_get_attr(void);

/* ---- primitive drawing --------------------------------------------- */

/**
 * Public enum constants for frame glyph selection. Values are native API constants; callers
 * validate against operation-specific checks, and no storage/resource is owned.
 */
enum {
	TUI_FRAME_NONE = 0,
	TUI_FRAME_SINGLE,
	TUI_FRAME_DOUBLE
};

/**
 * @brief Resolve supplied style and fill window-clipped rectangle without changing global
 * style/cursor. EINVAL rejects uninitialized, invalid style or null rect; empty/outside is a
 * successful no-op. Does not flush.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @param[in] ch One byte glyph/control according to operation semantics.
 * @param[in] style Semantic text style or frame enum as declared; supported ranges are checked
 * by public operation.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_fill(const struct tui_rect *rect, char ch, tui_style_t style);

/**
 * @brief Draw clipped horizontal frame glyphs with current attribute. EINVAL rejects
 * uninitialized/invalid frame; NONE, zero width or outside row succeeds unchanged. Global
 * cursor/style are preserved.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] width Requested visible width in cells, clipped at active-window edge.
 * @param[in] style Semantic text style or frame enum as declared; supported ranges are checked
 * by public operation.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_hline(uint8_t x, uint8_t y, uint8_t width,
	      tui_frame_style_t style);

/**
 * @brief Draw clipped vertical frame glyphs with current attribute. EINVAL rejects
 * uninitialized/invalid frame; NONE, zero height or outside column succeeds unchanged.
 * @param[in] x Zero-based window-relative column, except absolute window installation uses
 * screen column.
 * @param[in] y Zero-based window-relative row, except absolute window installation uses screen
 * row.
 * @param[in] height Requested visible row count; semantic scroll requires positive bounded
 * screen region.
 * @param[in] style Semantic text style or frame enum as declared; supported ranges are checked
 * by public operation.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_vline(uint8_t x, uint8_t y, uint8_t height,
	      tui_frame_style_t style);

/**
 * @brief Clip rectangle but choose corners/edges against original bounds so clipping does not
 * invent borders. EINVAL rejects null/state/enums; NONE/empty succeeds unchanged. Use resolved
 * text_style without modifying current cursor/style; no flush.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @param[in] style Semantic text style or frame enum as declared; supported ranges are checked
 * by public operation.
 * @param[in] text_style Semantic style used for frame/title without changing current style.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_frame(const struct tui_rect *rect,
	      tui_frame_style_t style,
	      tui_style_t text_style);

/**
 * @brief Draw frame then title within original top edge with separator blanks. EINVAL rejects
 * invalid pointers/state/enums; empty is no-op, narrow/outside title omitted. Title can draw
 * with FRAME_NONE because title path follows successful frame no-op.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @param[in] style Semantic text style or frame enum as declared; supported ranges are checked
 * by public operation.
 * @param[in] text_style Semantic style used for frame/title without changing current style.
 * @param[in] title Borrowed readable NUL-terminated title, valid for complete call.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_frame_title(const struct tui_rect *rect,
		    tui_frame_style_t style,
		    tui_style_t text_style,
		    const char *title);

/* ---- keyboard ------------------------------------------------------- */

/* The keys are kos/key.h's: the same decoder, the same codes.  A program
 * that wants keys without the TUI (a graphics program) uses kos/key.h
 * directly. */
/**
 * Public enum constants for decoded key aliases and TUI mouse sentinel. Values are native API
 * constants; callers validate against operation-specific checks, and no storage/resource is
 * owned.
 */
enum {
	TUI_KEY_NONE      = KEY_NONE,

	TUI_KEY_ESC       = KEY_ESC,

	TUI_KEY_UP        = KEY_UP,
	TUI_KEY_DOWN      = KEY_DOWN,
	TUI_KEY_LEFT      = KEY_LEFT,
	TUI_KEY_RIGHT     = KEY_RIGHT,

	TUI_KEY_HOME      = KEY_HOME,
	TUI_KEY_END       = KEY_END,
	TUI_KEY_PGUP      = KEY_PGUP,
	TUI_KEY_PGDN      = KEY_PGDN,
	TUI_KEY_INSERT    = KEY_INSERT,
	TUI_KEY_DELETE    = KEY_DELETE,

	TUI_KEY_F1        = KEY_F1,
	TUI_KEY_F2        = KEY_F2,
	TUI_KEY_F3        = KEY_F3,
	TUI_KEY_F4        = KEY_F4,
	TUI_KEY_F5        = KEY_F5,
	TUI_KEY_F6        = KEY_F6,
	TUI_KEY_F7        = KEY_F7,
	TUI_KEY_F8        = KEY_F8,
	TUI_KEY_F9        = KEY_F9,
	TUI_KEY_F10       = KEY_F10,
	TUI_KEY_F11       = KEY_F11,
	TUI_KEY_F12       = KEY_F12,

	TUI_KEY_MOUSE     = 0x0140  /* the TUI's own: a mouse event */
};

/**
 * @brief Require initialized TUI then synchronize generation and return SDK key_pending. This
 * probes keyboard decoding only, not pending mouse events; EINVAL rejects uninitialized state.
 * @return SDK pending result or negative error; no mouse probe.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_key_pending(void);

/**
 * @brief Wait for a key or mouse event, polling keys each idle wake and mouse initially/every
 * third wake. Uninitialized returns NONE; persistent swallowed input errors can wait forever. No
 * independent wall-clock polling bound is proved.
 * @return Decoded key/mouse sentinel or TUI_KEY_NONE as described above.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
tui_key_t tui_getkey(void);

/**
 * @brief Return SDK key first, else poll enabled mouse once unless blocking-loop pacing
 * suppresses it. Uninitialized/no key/read error returns NONE; mouse event returns MOUSE. Shared
 * decoder/hook state is nonreentrant.
 * @return Decoded key/mouse sentinel or TUI_KEY_NONE as described above.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
tui_key_t tui_pollkey(void);

/* ---- mouse ---------------------------------------------------------- */

/*
 * Opt-in mouse.  tui_mouse_enable() after tui_init() opens the mouse and
 * the pointer, tracks over the pointer's 510 x 208 pixel text area and
 * shows the pointer.  From then on tui_pollkey()/tui_getkey() return
 * TUI_KEY_MOUSE when a mouse read changed something worth an event, after
 * any key already pending; tui_mouse_get() returns that event.  The
 * pointer follows the mouse on every read that moved it.
 *
 * Event kinds.  One read yields at most one event; `kind` names the first
 * of: a press, a release, wheel notches, a motion to another cell while a
 * button is held (a drag) or, with TUI_MOUSE_MOTION, without one.  Notches
 * that arrive with a press or release stay pending and come as a WHEEL
 * event of the next read; `wheel` is nonzero only on that event.
 */
/**
 * Public enum constants for mouse event priority/kinds. Values are native API constants; callers
 * validate against operation-specific checks, and no storage/resource is owned.
 */
enum {
	TUI_MOUSE_NONE = 0,
	TUI_MOUSE_PRESS,
	TUI_MOUSE_RELEASE,
	TUI_MOUSE_WHEEL,
	TUI_MOUSE_MOVE
};

/* `buttons`, `pressed` and `released`. */
#define TUI_MOUSE_LEFT   0x01u
#define TUI_MOUSE_RIGHT  0x02u
#define TUI_MOUSE_MIDDLE 0x04u

/* tui_mouse_enable() flags: also report motion with no button held. */
#define TUI_MOUSE_MOTION 0x01u

/**
 * Caller-owned cached mouse snapshot. Fixed6x8 pixel-to-cell conversion yields absolute col/row;
 * get computes signed current-window coordinates or both minus1. Event priority
 * press/release/wheel/move permits wheel deferral. get neither consumes nor queues events;
 * coordinates may update during a no-event poll.
 */
struct tui_mouse {
	uint8_t kind;
	uint8_t col;      /* screen cell: pixel x / 6, y / 8, on the screen */
	uint8_t row;
	int8_t  wcol;     /* the cell in the active window, both -1 outside */
	int8_t  wrow;
	uint8_t buttons;  /* held */
	uint8_t pressed;  /* went down since the previous read */
	uint8_t released; /* went up since the previous read */
	int16_t wheel;    /* signed notches, positive away from the user */
};

/**
 * @brief Require initialized render-capable console, store flags, acquire mouse/pointer and
 * position pointer before publishing hook. Repeat enable retains handles and updates flags.
 * Bind/move errors propagate; cleanup unbind errors are ignored and keyboard-only local state is
 * retained.
 * @param[in] flags Playback/mouse bits described above; unknown bits are not rejected by these
 * setters.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int  tui_mouse_enable(uint8_t flags);

/**
 * @brief Clear the installed hook before best-effort pointer hide and both unbinds. Disabled is
 * a no-op; no provider cleanup acknowledgment is returned.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
void tui_mouse_disable(void);

/**
 * @brief Copy latest retained event and compute coordinates against current active window;
 * outside yields both -1. EINVAL rejects null/disabled. Does not consume event or perform a
 * mouse read.
 * @param[out] ev Mouse snapshot result/input as declared; get copies cached state without
 * consuming it.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int  tui_mouse_get(struct tui_mouse *ev);

/**
 * @brief Return whether nonnegative event window coordinates fall inside rect; null
 * pointers/outside coordinates return zero. Uses active-window coordinates already stored in ev.
 * @param[in] ev Mouse snapshot result/input as declared; get copies cached state without
 * consuming it.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @return One for containment, zero otherwise.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int  tui_mouse_hit(const struct tui_mouse *ev, const struct tui_rect *rect);

/*
 * The way the key loop, tui_shutdown() and the widget runners reach the
 * mouse member: null until tui_mouse_enable() installs it, so a program
 * that never enables the mouse links no mouse code.  Layers over libtui
 * call through it; applications call the functions above.
 */
/**
 * Borrowed pointer to immutable optional mouse operations table, installed after enable succeeds
 * and cleared before disable cleanup. poll may update cached event; get copies without
 * consuming. Shared foreground use is nonreentrant; do not mutate callbacks or retain released
 * handles.
 */
struct tui_mouse_hook {
	int  (*poll)(void);
	void (*disable)(void);
	int  (*get)(struct tui_mouse *ev);
};

/**
 * Borrowed pointer to immutable optional mouse operations table, installed after enable succeeds
 * and cleared before disable cleanup. poll may update cached event; get copies without
 * consuming. Shared foreground use is nonreentrant; do not mutate callbacks or retain released
 * handles.
 */
extern const struct tui_mouse_hook *tui_mouse_hook;

/* ---- save / restore ------------------------------------------------- */

/**
 * @brief Return bytes for current-window-clipped rect, or zero for uninitialized/null/empty.
 * Saved bytes contain no rectangle metadata; caller retains matching geometry for restore.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @return Required clipped storage bytes, or zero as described above.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
uint16_t tui_saved_size(const struct tui_rect *rect);

/**
 * @brief Copy clipped logical cells/resolved attributes row-major into caller buffer. EINVAL
 * rejects uninitialized/null/insufficient capacity before cell copies. No console read,
 * allocation or flush occurs; buffer must not alias model storage.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @param[out] buffer Writable caller cell array receiving clipped row-major glyph/attribute
 * pairs; buffer_size is byte capacity.
 * @param[in] buffer_size Caller buffer capacity in bytes; nonzero for input, sufficient for
 * clipped saved-cell region for save/restore.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_save(const struct tui_rect *rect,
	     struct tui_cell *buffer,
	     uint16_t buffer_size);

/**
 * @brief Apply caller cell records row-major to the clipped current window, scheduling changed
 * cells. EINVAL rejects uninitialized/null/insufficient capacity before changes. Caller
 * preserves original geometry/content and nonaliasing storage; no console flush occurs.
 * @param[in] rect Borrowed rectangle in active-window coordinates except push_window uses an
 * absolute screen rectangle; operation-specific zero/clipping rules apply.
 * @param[in] buffer Readable caller cell array of clipped row-major glyph/attribute pairs;
 * retain compatible saved geometry, buffer_size is byte capacity.
 * @param[in] buffer_size Caller buffer capacity in bytes; nonzero for input, sufficient for
 * clipped saved-cell region for save/restore.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int tui_restore(const struct tui_rect *rect,
		const struct tui_cell *buffer,
		uint16_t buffer_size);

#endif
