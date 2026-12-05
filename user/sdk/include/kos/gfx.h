/* KonaOS native graphics API. Link LIBS=gfx and acquire exclusive VIDEO
 * ownership with gfx_open, then call gfx_set_mode for every session before
 * drawing. Direct accesses use the validated provider port record and
 * shared process state; serialize foreground calls and keep callbacks from
 * touching VDP latches or shared graphics state. gfx_close attempts unbind
 * and clears local ownership even on refusal. Signed target byte counts
 * must fit 32767 to remain distinguishable from negative errors.
 */

#ifndef KOS_SDK_GFX_H
#define KOS_SDK_GFX_H

#include "kos/types.h"
#include "kos/errno.h"
#include "kos/kvideo.h"

/* The graphics modes.  Every mode is 212 lines, non-interlaced.
 *
 * GFX_MODE_256x212_YJK_YAE mixes a host-encoded YJK picture with
 * 16-colour palette pixels, one byte per pixel: bits 7-4 the pixel's
 * palette index (A set) or its 4-bit luminance (A clear), bit 3 A, and
 * bits 2-0 its share of the J/K colour its four-pixel group (x & ~3)
 * shares.  A drawing call's colour is a palette index 0..15; it changes
 * only bits 7-3 of a group the shape covers in part, so the picture
 * pixels around it keep their colour (docs/gfx-sdk.md, the YAE mode). */
/**
 * Graphics mode selector; all implemented modes have 212 noninterlaced
 * visible lines. Enum layout is compiler-facing API, not a serialized wire
 * record.
 */
enum gfx_mode {
	GFX_MODE_512x212_16,   /* 512 x 212, 4 bpp, 16-colour palette   */
	GFX_MODE_256x212_256,  /* 256 x 212, 8 bpp                     */
	GFX_MODE_256x212_YJK,  /* 256 x 212, host-encoded YJK bytes    */
	GFX_MODE_256x212_YJK_YAE /* 256 x 212, YJK + palette pixels    */
};

typedef uint8_t gfx_color_t;

/* One palette entry in the portable representation: 8 bits per channel;
 * the backend converts to its hardware's scale. */
/**
 * Caller-owned RGB value with 8-bit channels; backend discards low five
 * bits. Fields r/g/b are copied during palette calls.
 */
struct gfx_rgb {
	uint8_t r;
	uint8_t g;
	uint8_t b;
};

/* The current mode's geometry (gfx_get_info). */
/**
 * Caller-owned current metadata snapshot, filled by get_info. This is an
 * SDK record, not VDP register storage; mode/width/height/bpp/page describe
 * retained mode state.
 */
struct gfx_info {
	enum gfx_mode mode;
	uint16_t width;
	uint16_t height;
	uint8_t bpp;
	uint8_t page;
};

/**
 * Acquire exclusive VIDEO ownership, validate object type and backend
 * version, mirror ports and install the RAM font. Refusals after bind call
 * gfx_close; unbind failure is ignored. Caller sets a mode after every
 * successful open, since retained mode metadata is not cleared here.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EBUSY A local VIDEO handle is already open.
 * @retval -KOS_EINVAL Bound object is not VIDEO.
 * @retval -KOS_ENOTSUP Direct-info version/backend is unsupported; bind/call errors otherwise propagate.
 */
int gfx_open(void);

/**
 * Wait for an already running engine command when mode_set is nonzero,
 * attempt unbind, and clear local ownership/drawing/batch flags. Pending
 * queued records are discarded; mode metadata is retained. The unbind
 * result is ignored, so local closure does not certify provider release.
 */
void gfx_close(void);

/**
 * Copy the retained mode metadata into caller storage only after
 * nonnull/open/mode_set checks. A successful reopen still requires
 * gfx_set_mode before this metadata describes that session.
 * @param[out] info Writable graphics metadata result.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL NULL output, absent handle or no retained mode metadata.
 */
int gfx_get_info(struct gfx_info *info);

/**
 * Validate mode, ownership and YJK capability, flush queued records, then
 * establish display-off backend state and publish geometry/drawing flags. A
 * failed flush is collapsed to EINVAL before register changes.
 * @param[in] mode One supported graphics mode selector.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid selector, absent handle or failed flush.
 * @retval -KOS_ENOTSUP Unsupported backend or missing YJK capability.
 */
int gfx_set_mode(enum gfx_mode mode);

/**
 * Accept only enabled 0 or 1 with open/mode_set state, then update the
 * backend display bit. The caller establishes the mode for the current open
 * session.
 * @param[in] enabled Boolean display value, exactly 0 or 1.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL enabled is not 0/1, handle absent or mode metadata unset.
 */
int gfx_display_enable(uint8_t enabled);

/**
 * Clear page-zero visible lines with COPY colour after normal shape
 * validation. Within a batch this queues records; outside it submits
 * immediately. EINVAL rejects unavailable mode/invalid colour; YJK accepts
 * only its supported aligned fill path.
 * @param[in] color Mode colour byte; palette modes require 0..15 for
 * drawing.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_clear(gfx_color_t color);

/* The operation a shape draws with: GFX_OP_COPY writes the colour,
 * GFX_OP_XOR combines it with what is there, so a shape drawn twice
 * restores the screen (a cursor, a play marker, a selection). */
/**
 * Drawing operation selector COPY/XOR; invalid selectors are refused by
 * shape entry checks.
 */
enum gfx_op {
	GFX_OP_COPY,
	GFX_OP_XOR
};

/**
 * Increment the process-local batch nesting count while graphics is open,
 * saturating at its maximum. No result or error is reported; a closed
 * context is ignored.
 */
void gfx_begin(void);
/**
 * Require an open context and nonzero batch depth, decrement it and execute
 * queued records only when it reaches zero. Return zero or EINVAL;
 * execution preserves nesting semantics but waits can block without
 * timeout.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_end(void);
/**
 * Require an open context and execute queued drawing records in order,
 * clearing count after submission. Nesting depth is retained. Return zero
 * or EINVAL; hardware polling has no timeout.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_flush(void);

/**
 * Require an open handle and wait for hardware command completion. Software
 * records inside a pending batch remain queued; call gfx_flush to submit
 * them first.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL No local VIDEO handle is open.
 */
int gfx_wait(void);

/**
 * Validate page 0/1 and mode state, flush the software queue, then switch
 * at retrace and publish shown_page. A flush failure becomes EINVAL.
 * @param[in] page Displayed VRAM page, exactly 0 or 1.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid page, unavailable context/mode or failed flush.
 */
int gfx_show_page(uint8_t page);

/**
 * Require open/mode_set, flush software records and wait for the next
 * retrace. A flush failure becomes EINVAL; polling has no timeout.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Unavailable context/mode or failed flush.
 */
int gfx_wait_vblank(void);

/**
 * Write palette selector R16=15 only when the graphics handle is live. This
 * alters the hardware palette pointer and does not flush the command queue.
 */
void gfx_timing_mark(void);

/**
 * Validate ready state, operation, geometry and mode colour, then
 * submit/queue a fill. Zero width/height is a no-op after state validation.
 * YJK requires aligned COPY or returns ENOTSUP; invalid
 * bounds/alignment/colour/op returns EINVAL. YAE preserves shared colour
 * bits on partial groups.
 * @param[in] x Horizontal pixel coordinate in the current mode.
 * @param[in] y VRAM row within 0..511; the whole requested rectangle/band
 * must satisfy its bounds.
 * @param[in] width Rectangle width in pixels, subject to mode byte/group
 * alignment.
 * @param[in] height Rectangle height in pixel rows.
 * @param[in] color Mode colour byte; palette modes require 0..15 for
 * drawing.
 * @param[in] op COPY or XOR drawing operation.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_fill_rect(uint16_t x, uint16_t y, uint16_t width, uint16_t height,
		  gfx_color_t color, enum gfx_op op);

/**
 * Draw an outline without overlapping corner pixels using validated shape
 * commands. Geometry/colour/op refusals are EINVAL, raw YJK is ENOTSUP;
 * zero dimensions produce no output after applicable validation. Commands
 * may be queued by an active batch.
 * @param[in] x Horizontal pixel coordinate in the current mode.
 * @param[in] y VRAM row within 0..511; the whole requested rectangle/band
 * must satisfy its bounds.
 * @param[in] width Rectangle width in pixels, subject to mode byte/group
 * alignment.
 * @param[in] height Rectangle height in pixel rows.
 * @param[in] color Mode colour byte; palette modes require 0..15 for
 * drawing.
 * @param[in] op COPY or XOR drawing operation.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_rect(uint16_t x, uint16_t y, uint16_t width, uint16_t height,
	     gfx_color_t color, enum gfx_op op);

/**
 * Draw both endpoints of a validated line, submitting or queuing one
 * logical command (masked commands in YAE). Invalid
 * geometry/colour/op/state is EINVAL; raw YJK is ENOTSUP.
 * @param[in] x 0 Horizontal source/destination/end-point coordinate in mode
 * pixels.
 * @param[in] y 0 Vertical source/destination/end-point coordinate in the
 * 512-row VRAM space.
 * @param[in] x 1 Horizontal source/destination/end-point coordinate in mode
 * pixels.
 * @param[in] y 1 Vertical source/destination/end-point coordinate in the
 * 512-row VRAM space.
 * @param[in] color Mode colour byte; palette modes require 0..15 for
 * drawing.
 * @param[in] op COPY or XOR drawing operation.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_line(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,
	     gfx_color_t color, enum gfx_op op);

/**
 * Draw a validated pixel with COPY/XOR, using masked palette commands in
 * YAE. Invalid coordinate/colour/op/state is EINVAL; raw YJK is ENOTSUP. An
 * active batch defers submission.
 * @param[in] x Horizontal pixel coordinate in the current mode.
 * @param[in] y VRAM row within 0..511; the whole requested rectangle/band
 * must satisfy its bounds.
 * @param[in] color Mode colour byte; palette modes require 0..15 for
 * drawing.
 * @param[in] op COPY or XOR drawing operation.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_point(uint16_t x, uint16_t y, gfx_color_t color, enum gfx_op op);

/**
 * Validate the complete bounding box and shape mode before the midpoint
 * walk; zero radii use point/line paths. Invalid state/geometry/colour/op
 * is EINVAL, raw YJK ENOTSUP. Nonoverlapping spans support XOR restoration;
 * active batching defers commands.
 * @param[in] cx Ellipse horizontal centre in mode pixels.
 * @param[in] cy Ellipse vertical centre in VRAM rows.
 * @param[in] rx Horizontal radius whose whole bounding box fits the mode
 * width.
 * @param[in] ry Vertical radius whose whole bounding box fits 512 rows.
 * @param[in] color Mode colour byte; palette modes require 0..15 for
 * drawing.
 * @param[in] op COPY or XOR drawing operation.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_ellipse(uint16_t cx, uint16_t cy, uint16_t rx, uint16_t ry,
		gfx_color_t color, enum gfx_op op);

/**
 * Validate the complete bounding box and shape mode before the midpoint
 * walk; zero radii use point/line paths. Invalid state/geometry/colour/op
 * is EINVAL, raw YJK ENOTSUP. Nonoverlapping spans support XOR restoration;
 * active batching defers commands.
 * @param[in] cx Ellipse horizontal centre in mode pixels.
 * @param[in] cy Ellipse vertical centre in VRAM rows.
 * @param[in] rx Horizontal radius whose whole bounding box fits the mode
 * width.
 * @param[in] ry Vertical radius whose whole bounding box fits 512 rows.
 * @param[in] color Mode colour byte; palette modes require 0..15 for
 * drawing.
 * @param[in] op COPY or XOR drawing operation.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_fill_ellipse(uint16_t cx, uint16_t cy, uint16_t rx, uint16_t ry,
		     gfx_color_t color, enum gfx_op op);

/**
 * Validate both rectangles and mode byte/group alignment before submitting
 * an overlap-directed HMMM. Zero dimensions are a no-op after applicable
 * checks; bad state/bounds/alignment is EINVAL. Source/destination may use
 * either VRAM page and queued copies execute in order.
 * @param[in] src_x Horizontal source/destination/end-point coordinate in
 * mode pixels.
 * @param[in] src_y Vertical source/destination/end-point coordinate in the
 * 512-row VRAM space.
 * @param[in] dst_x Horizontal source/destination/end-point coordinate in
 * mode pixels.
 * @param[in] dst_y Vertical source/destination/end-point coordinate in the
 * 512-row VRAM space.
 * @param[in] width Rectangle width in pixels, subject to mode byte/group
 * alignment.
 * @param[in] height Rectangle height in pixel rows.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_copy_rect(uint16_t src_x, uint16_t src_y, uint16_t dst_x,
		  uint16_t dst_y, uint16_t width, uint16_t height);

/* The built-in fonts.  gfx_open copies the 6x8 font into a 2,048-byte
 * RAM font; the 4x6 font's RAM copy is made at its first use.  These
 * calls change those copies, so a redefined glyph is what the next
 * draw uses; transparent drawing maintains colour/mask VRAM atlases.
 * `rows` holds the font's row
 * bytes (8 for the 6x8, 6 for the 4x6) whose low bits are the pixels
 * - six for the 6x8, four for the 4x6.  No VIDEO IPC. */
/**
 * Byte-font selector 6x8/4x6. RAM glyph pages are library-owned and
 * atlas rendering observes public stale-bit updates.
 */
enum gfx_font {
	GFX_FONT_6X8 = 0,
	GFX_FONT_4X6 = 1,
};
/**
 * Require an open context and supported font, then replace one glyph. A
 * successful replacement sets that font's stale bit so every built atlas
 * redraws it at its next transparent use.
 * @param[in] font 6x8 or 4x6 selector.
 * @param[in] code Byte glyph index 0..255.
 * @param[in] rows Readable glyph rows:8 low-six-bit rows for 6x8 or 6
 * low-four-bit rows for 4x6.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Absent handle, unsupported font or NULL rows.
 */
int gfx_font_set_glyph(enum gfx_font font, uint8_t code,
		       const uint8_t *rows);
/**
 * Require an open context and supported font, restore one built-in glyph
 * and mark it stale only on success.
 * @param[in] font 6x8 or 4x6 selector.
 * @param[in] code Byte glyph index 0..255.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Absent handle or unsupported font.
 */
int gfx_font_reset_glyph(enum gfx_font font, uint8_t code);
/**
 * Restore an entire font and mark all 256 glyphs stale. Any selector other
 * than 4x6 takes the 6x8 branch; unlike single-glyph dispatch this void
 * call has no ownership/selector refusal.
 * @param[in] font 4x6 selects that font; all other values take the 6x8
 * reset branch.
 */
void gfx_font_reset(enum gfx_font font);

/* Opaque text.  `fg` and `bg` are the mode's colour (0..15 in the
 * 16-colour and YJK+YAE modes); a zeroed style is the opaque 6x8 font. */
/**
 * Caller-owned four-byte foreground/background/flags/font style, borrowed
 * during text calls. Palette modes constrain both colours to 0..15.
 */
struct gfx_text_style {
	gfx_color_t fg;
	gfx_color_t bg;
	uint8_t flags;
	uint8_t font;
};

/* The style flags: GFX_TEXT_TRANSPARENT draws only the foreground
 * pixels (each glyph is a VDP logical copy with transparency from the
 * glyph atlas gfx_text_atlas set up), leaving the background
 * untouched. */
#define GFX_TEXT_TRANSPARENT 0x01u
/* GFX_TEXT_CELL: opaque text changes only its glyph cells' pixels.  In
 * YJK+YAE the string is not widened: a four-pixel group it covers only
 * in part (at most one at each end) keeps its bits 2-0, so the group's
 * other pixels stay as they were (each such byte is read back and
 * rewritten: about 8 rows x 6 VRAM reads and writes more than the
 * widened draw).  The other modes draw opaque text that way already. */
#define GFX_TEXT_CELL 0x02u

/**
 * Delegate band layout to gfx_atlas_setup; the caller owns exclusion of
 * pointer tables and other VRAM users from this band.
 * @param[in] font 6x8 or 4x6 selector.
 * @param[in] y VRAM row within 0..511; the whole requested rectangle/band
 * must satisfy its bounds.
 * @param[in] lines Caller-reserved spare-line band height; true nonwrapping
 * range must fit one page.
 * @param[in] first First glyph/palette index as declared.
 * @param[in] count Number of glyphs/palette entries; range addition must
 * not wrap.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Absent context/mode, invalid font/range/band or insufficient slots.
 * @retval -KOS_ENOTSUP Raw YJK has no glyph-atlas drawing path.
 * @pre True, nonwrapping band and glyph ranges are caller obligations;
 * count <=256-first protects the256-entry layout tables. Setup uses narrowed
 * sums and does not establish these bounds for wrapping inputs.
 */
int gfx_text_atlas(enum gfx_font font, uint16_t y, uint16_t lines,
		   uint8_t first, uint16_t count);

/**
 * Render byte glyphs only, clipping whole glyphs at the right edge; control
 * bytes are glyph codes. Require a nonnull valid style, ready state and
 * pointer when length is nonzero; invalid font/flags/colours/geometry is
 * EINVAL, raw YJK ENOTSUP. Opaque G6 requires even x. Transparent text
 * requires a matching atlas and returns the number of skipped out-of-range
 * glyphs; opaque success returns zero. Text borrows caller bytes/style only
 * during the call and flushes queued work before output.
 * @param[in] x Horizontal pixel coordinate in the current mode.
 * @param[in] y Top VRAM row; complete glyph height must fit in 0..511.
 * @param[in] text Readable NUL-terminated byte glyph string; NULL is
 * accepted as documented by this call.
 * @param[in] style Readable four-byte text style with valid
 * colour/font/flag values.
 * @return Zero for opaque success, skipped-glyph count for transparent
 * success, or a negated error.
 */
int gfx_text(uint16_t x, uint16_t y, const char *text,
	     const struct gfx_text_style *style);
/**
 * Render byte glyphs only, clipping whole glyphs at the right edge; control
 * bytes are glyph codes. Require a nonnull valid style, ready state and
 * pointer when length is nonzero; invalid font/flags/colours/geometry is
 * EINVAL, raw YJK ENOTSUP. Opaque G6 requires even x. Transparent text
 * requires a matching atlas and returns the number of skipped out-of-range
 * glyphs; opaque success returns zero. Text borrows caller bytes/style only
 * during the call and flushes queued work before output.
 * @param[in] x Horizontal pixel coordinate in the current mode.
 * @param[in] y Top VRAM row; complete glyph height must fit in 0..511.
 * @param[in] text Readable array of length byte glyph codes; NULL allowed
 * only with length zero.
 * @param[in] length Requested bytes, which may be zero; caller provides
 * that many readable glyph/payload bytes.
 * @param[in] style Readable four-byte text style with valid
 * colour/font/flag values.
 * @return Zero for opaque success, skipped-glyph count for transparent
 * success, or a negated error.
 */
int gfx_text_n(uint16_t x, uint16_t y, const char *text, uint16_t length,
	       const struct gfx_text_style *style);

/**
 * Count NUL-terminated byte glyphs and multiply by the selected 4/6-pixel
 * width modulo uint 16. NULL text or an unknown font returns zero; controls
 * have ordinary glyph width.
 * @param[in] text Readable NUL-terminated byte glyph string; NULL is
 * accepted as documented by this call.
 * @param[in] font 6x8 or 4x6 selector.
 * @return Pixel width modulo 65536, or zero for NULL/unknown font.
 */
uint16_t gfx_text_width(const char *text, enum gfx_font font);

/**
 * Require a palette-capable active mode, accept count zero without checking
 * colors/first, otherwise validate the 16-entry range and synchronously
 * write converted RGB values.
 * @param[in] first First glyph/palette index as declared.
 * @param[in] count Number of glyphs/palette entries; range addition must
 * not wrap.
 * @param[in] colors Readable array of count RGB entries; borrowed for this
 * call.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Unavailable context/mode or invalid nonempty pointer/range.
 * @retval -KOS_ENOTSUP Current mode has no programmable palette, even for count zero.
 */
int gfx_set_palette(uint8_t first, uint8_t count,
		    const struct gfx_rgb *colors);

/**
 * Validate ready state and visible coordinates, install sprite tables on
 * first use and show the sprite. A changed SAT position is deferred while
 * upload_active owns VRAM addressing; a later show is needed. Return zero
 * or EINVAL; caller reserves page-one lines 496..511 from first install
 * until mode set.
 * @param[in] x Horizontal pixel coordinate in the current mode.
 * @param[in] y Visible vertical coordinate 0..211.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_pointer_show(int x, int y);
/**
 * Require drawing-ready state and hide a shown sprite by disabling sprites
 * before clearing SI. Idempotent hide returns zero; unavailable mode
 * returns EINVAL. Hiding does not return the installed table band to caller
 * use.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_pointer_hide(void);

/**
 * Require drawing-ready state and colour <=15, copy 32 caller bytes (or the
 * default arrow for NULL), and retain them across mode sets. If installed,
 * upload immediately; custom pattern storage is library-owned.
 * @param[in] pattern Readable32-byte sprite pattern, or NULL for the
 * default arrow.
 * @param[in] color Mode colour byte; palette modes require 0..15 for
 * drawing.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_pointer_shape(const uint8_t *pattern, uint8_t color);

/**
 * Validate a nonempty mode-aligned rectangle in the 512-line VRAM space,
 * flush pending records, then establish one streaming upload. EINVAL
 * rejects invalid state/bounds/alignment or an active upload. Caller
 * ensures total packed byte count fits the 16-bit remaining counter; valid
 * geometric maxima can exceed it. The flush result is ignored before
 * activation.
 * @param[in] x Horizontal pixel coordinate in the current mode.
 * @param[in] y VRAM row within 0..511; the whole requested rectangle/band
 * must satisfy its bounds.
 * @param[in] width Rectangle width in pixels, subject to mode byte/group
 * alignment.
 * @param[in] height Rectangle height in pixel rows.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_upload_begin(uint16_t x, uint16_t y, uint16_t width,
		     uint16_t height);

/**
 * Borrow length readable bytes and stream them into the active upload.
 * Reject absent upload/NULL nonempty input or a chunk beyond remaining
 * bytes with EINVAL before pixel output; preserve position on oversized
 * refusal. Zero length returns zero but a full-width path may still
 * wait/set address. Success returns the byte count; counts above 32767 are
 * negative as target int without encoding errno. Caller retains stable
 * mapping and serializes other VRAM access.
 * @param[in] data Readable payload bytes retained and mapped for this call.
 * @param[in] length Requested bytes, which may be zero; caller provides
 * that many readable glyph/payload bytes.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 */
int gfx_upload_write(const void *data, uint16_t length);

/**
 * Clear active upload state, then return zero for exactly received bytes or
 * EINVAL for an incomplete/absent upload. Incomplete cancellation preserves
 * already written VRAM bytes; it does not roll back or submit deferred
 * pointer position.
 * @return Zero on success, or a negated error as described above.
 */
int gfx_upload_end(void);

#include "xmem.h"

/* Zephyr-80 Mk 2: stream `length` bytes of the
 * XMEM object `src->handle` from byte `at` into the current upload, as
 * gfx_upload_write streams a chunk, through a view in the data zone
 * `src->zone`.  The view stays prepared between calls (closed: the zone
 * shows what it showed before) and is prepared again only when `at`
 * leaves it, so an object staged in steps costs one view per 8 KiB
 * zone extent; gfx_upload_xmem_free attempts descriptor release.  The bytes written, or a
 * negated error (the view's, or gfx_upload_write's). */
/**
 * Caller-owned reusable upload source, borrowing a live object/zone.
 * Initialize view.id=0; view_at names its prepared extent. Keep view closed
 * and exclusively owned between uploads, then attempt free before object
 * release.
 */
struct gfx_xsrc {
	unsigned int handle;
	unsigned char zone;
	uint32_t view_at;        /* the object offset the view starts at */
	struct kview view;
};

/**
 * Stream the requested object range through a reusable prepared DATA view,
 * opening only around each upload chunk. Zero length returns zero without
 * reading src. Nonzero transfers require a live object, initialized id and
 * exclusive closed view ownership; negative results can follow earlier VRAM
 * writes. vclose/vfree failures are ignored; signed target counts must
 * remain representable.
 * @param[in,out] src Initialized caller-owned object/view source with a
 * closed, unshared descriptor.
 * @param[in] at Destination/source object byte offset as declared;
 * base+extent must not wrap native 24-bit bounds.
 * @param[in] length Requested bytes, which may be zero; caller provides
 * that many readable glyph/payload bytes.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 */
int gfx_upload_xmem(struct gfx_xsrc *src, uint32_t at, uint16_t length);
/**
 * Attempt to free the caller-owned prepared descriptor when id is nonzero.
 * src must be valid and the view closed; vfree failure is ignored and may
 * retain id. Object ownership remains with the caller.
 * @param[in] src Readable caller bytes, stable and mapped throughout this
 * call.
 */
void gfx_upload_xmem_free(struct gfx_xsrc *src);

/**
 * Require an active upload, decode a trusted terminated block into caller
 * storage, then pass its decoded extent to upload_write. Caller proves
 * input readability, valid nonzero backwards matches and output capacity
 * (up to 4096 bytes for the intended format), separate from input. Decoder
 * has no bounds/offset/overflow validation. Buffer changes precede upload
 * admission, so a rejected write can follow successful decoding.
 * @param[in] block Readable trusted, well-formed, terminated independent LZ
 * block.
 * @param[in] buffer Writable separate LZ decode workspace of sufficient
 * proven capacity.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 */
int gfx_upload_lz(const void *block, void *buffer);

#endif /* KOS_SDK_GFX_H */
