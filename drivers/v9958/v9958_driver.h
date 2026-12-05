/*
 * Internal interface of the V9958 video driver (drivers/v9958/). v9958.c owns
 * the GRAPHIC 6 display state, the ported initialization and command
 * sequencing, the expansion pages, and the output-only 85x26 text terminal
 * renderer; v9958_io.asm owns every port access, the timing-critical streaming
 * loops and the renderer's hot path (the print run's direct VRAM writes and
 * the printable-byte fast path); v9958_font.asm is the mapped segment (the
 * font pages and the expansion pages); v9958_boot.c owns the boot-tier
 * bring-up and v9958_proto.c the resident-driver protocol dispatch. The driver
 * reaches the nucleus only through the driver bootstrap interface
 * (drivers/include/driver.h); it reads its mapped segment inside a bulk-map
 * span. Not a kernel ABI. The ported behavior is the hardware-proven 85x26,
 * 6x8 CP850 GRAPHIC 6 bring-up of the pinned Zephyr-80 reference (LunchCrema
 * V9958, commit 2c6b9650): software-paced bootstrap with the front porch
 * bypassed, native WAIT from R#25.WTE=1 on, palette programmed only after the
 * porch is enabled, circular page-zero bitmap cleared, sprite cursor
 * initialized, then the display enabled. The VDP interrupt is never enabled.
 * The terminal is a straight port of the reference's ANSI/VT100-light CONOUT
 * parser and drawing algorithms with the CP/M dispatch table, BIOS addresses,
 * HID coupling and historical packet ceiling removed. It is strictly
 * output-only: bytes arrive through v9958_char_putc()/v9958_char_write(), and
 * nothing here knows about SIO, IOC or HID.
 */

#ifndef KONAOS_DRIVERS_V9958_DRIVER_H
#define KONAOS_DRIVERS_V9958_DRIVER_H

#include "driver.h"
#include "kos/protocol.h"

/* --- GRAPHIC 6 layout (hardware-proven 85x26 console baseline) ---------
 *
 * 512x256-byte page-zero bitmap (256 scanlines of one 256-byte G6 pitch),
 * 85 columns of 6-pixel cells, 26 rows of 8-line cells, display offset
 * 4 source lines.  Only the layout constants the core owns in package
 * 18 are declared here; the character renderer/terminal arrives with the
 * console package. */

#define V9958_GLYPH_BYTES       8u   /* 6x8 font: 8 rows per glyph        */

/* --- 85x26 6x8 output terminal (ported reference renderer) ------------
 *
 * The terminal state machine, CR/LF/BS/TAB/FF handling, ANSI/VT100-light
 * CSI movement/erase/SGR/save-restore/DECAWM/IL/DL behavior, the
 * circular R#23 scrolling and the sprite cursor are ported one-to-one
 * from the pinned reference implementation.  It is output-only: bytes
 * arrive exclusively through the generic character interface. */
#define V9958_COLUMNS        85u  /* logical text columns                 */
#define V9958_ROWS           26u  /* logical text rows                    */
#define V9958_CELL_WIDTH     6u   /* pixels per character cell            */
#define V9958_CELL_HEIGHT    8u   /* scanlines per character cell         */
#define V9958_DISPLAY_OFFSET 4u   /* fixed lines above logical row zero   */
#define V9958_OUT_RUN_SIZE   64u  /* print-run batching bound (bytes)     */
/**
 * Last logical terminal row index,25 for 26-row grid. Scroll exposes/clears
 * this row after advancing circular origin.
 */
#define V9958_SCROLL_BOTTOM  (V9958_ROWS - 1u)
/**
 * Logical terminal bitmap width 512 pixels; validated public pointer/render
 * coordinates use this bound.
 */
#define V9958_PIXEL_WIDTH    (V9958_COLUMNS * V9958_CELL_WIDTH)
/**
 * Visible terminal bitmap height 208 pixels; pointer y must be below this
 * bound.
 */
#define V9958_PIXEL_HEIGHT   (V9958_ROWS * V9958_CELL_HEIGHT)

/*
 * Output parser states (ported ESC/CSI state machine).
 */
#define V9958_TERM_NORMAL    0u
#define V9958_TERM_ESC       1u
#define V9958_TERM_CSI       2u
#define V9958_TERM_ESC_HASH  3u  /* ESC # x: consume one final byte      */
#define V9958_TERM_CHARSET   4u  /* ESC ( ) O x: consume one final byte  */

/*
 * The mapped segment (v9958_font.asm, architecture 5.6): the font
 * scanline-major in eight 256-byte pages, and the expansion pages, three per
 * colour pair (normal, then reverse). Both are page-aligned (the manifest's
 * "align": 256).
 */
#define V9958_FONT_PAGES   8u
#define V9958_EXPAND_PAGES 6u
/**
 * Immutable mapped CP850 font bytes, page-aligned for assembly glyph lookup.
 * Driver owns image-lifetime storage; readable only inside domain page-zero
 * bulk span.
 */
extern const uint8_t v9958_font_pages[V9958_FONT_PAGES * 256u];
/**
 * Mutable mapped six-page glyph expansion storage initialized before renderer
 * use. Driver owns image lifetime; page-zero bulk span required for access.
 */
extern uint8_t v9958_expand[V9958_EXPAND_PAGES * 256u];

/* --- Sprite-mode-2 allocations (SAT + patterns + colours) -------------
 *
 * Slot 0 is the text cursor (pattern 0), slot 1 the pointer (pattern 1),
 * slot 2 holds the D8h terminator.  A hidden sprite shows the blank
 * pattern 2 at a fixed Y, so hiding one never ends evaluation before the
 * other; a visible sprite whose Y would be D8h is drawn one line higher.
 * The colour table holds 16 bytes per slot. */

#define V9958_CURSOR_PATTERN_A16 1u
#define V9958_CURSOR_PATTERN_ADDR 0xF800u
#define V9958_CURSOR_COLOR_A16   1u
#define V9958_CURSOR_COLOR_ADDR  0xF000u
#define V9958_CURSOR_SAT_A16     1u
#define V9958_CURSOR_SAT_ADDR    0xF200u
#define V9958_POINTER_SAT_ADDR   0xF204u
#define V9958_SAT_END_ADDR       0xF208u
#define V9958_CURSOR_COLOR_INDEX 0x0Bu /* yellow, proven on the card     */
#define V9958_POINTER_COLOR_INDEX 0x0Fu /* white                         */
#define V9958_SAT_TERMINATOR     0xD8u /* sprite-mode-2 end of the SAT  */
#define V9958_SPRITE_HIDDEN_Y    0x00u /* a hidden slot's fixed Y        */
#define V9958_CURSOR_PATTERN     0u
#define V9958_POINTER_PATTERN    1u
#define V9958_BLANK_PATTERN      2u
#define V9958_SPRITE_PATTERNS    3u    /* 8 bytes each                   */
#define V9958_CURSOR_PATTERN_ROW 0xE0u /* six-pixel top bar glyph row    */
#define V9958_CURSOR_COLORS      16u
#define V9958_SPRITE_COLORS      32u   /* slots 0 and 1                  */
#define V9958_SAT_ENTRY          4u

/*
 * v9958_write_vram addresses VRAM's upper 64 KiB only.
 */
#if defined(__SDCC)
_Static_assert(V9958_CURSOR_PATTERN_A16 == 1u && V9958_CURSOR_COLOR_A16 == 1u &&
	       V9958_CURSOR_SAT_A16 == 1u,
	       "v9958_write_vram addresses VRAM's upper 64 KiB");
#endif

/* --- Command-engine register block (R#32..R#46 via the indirect port) -
 *
 * Offsets inside the 15-byte block; R#46 is last and starts the command.
 * HMMV = fill rectangle, HMMM = copy rectangle.  These are the command
 * codes used by the reference renderer and clear/cursor setup. */

#define V9958_CMD_SX_LO  0u
#define V9958_CMD_SX_HI  1u
#define V9958_CMD_SY_LO  2u
#define V9958_CMD_SY_HI  3u
#define V9958_CMD_DX_LO  4u
#define V9958_CMD_DX_HI  5u
#define V9958_CMD_DY_LO  6u
#define V9958_CMD_DY_HI  7u
#define V9958_CMD_NX_LO  8u
#define V9958_CMD_NX_HI  9u
#define V9958_CMD_NY_LO  10u
#define V9958_CMD_NY_HI  11u
#define V9958_CMD_COLOR  12u
#define V9958_CMD_ARG    13u
#define V9958_CMD_CODE   14u

#define V9958_CMD_HMMV   0xC0u
#define V9958_CMD_HMMM   0xD0u
#define V9958_CMD_LMMV   0x80u
#define V9958_CMD_EOR    0x03u
/**
 * VDP dot-fill EOR command encoding used for cell inversion, independent of
 * HMMV packed-byte fills.
 */
#define V9958_CMD_LMMV_EOR (V9958_CMD_LMMV | V9958_CMD_EOR)

/*
 * Clear-screen fill: the full 256-line page-zero bitmap in the default
 * background (palette index 4, packed byte 44h).
 */
#define V9958_CLEAR_WIDTH_LO  0x00u
#define V9958_CLEAR_WIDTH_HI  0x02u /* 512 pixels                          */
#define V9958_CLEAR_HEIGHT_LO 0x00u
#define V9958_CLEAR_HEIGHT_HI 0x01u /* 256 lines                           */
#define V9958_CLEAR_COLOR     0x44u
#define V9958_FILL_COLOR_REVERSE 0xFFu /* white background (reverse video) */
#define V9958_COLOR_NORMAL  0x04u
#define V9958_COLOR_REVERSE 0x0Fu
/**
 * Four-bit blue/white palette-index XOR for LMMV EOR in GRAPHIC6; not a packed
 * two-pixel byte.
 */
#define V9958_INVERT_COLOR  (V9958_COLOR_NORMAL ^ V9958_COLOR_REVERSE)
/*
 * The packed fill bytes are the 4-bit pixel repeated in both nibbles; a
 * palette change must change all four names together.
 */
#if defined(__SDCC)
_Static_assert(V9958_CLEAR_COLOR ==
	       ((V9958_COLOR_NORMAL << 4) | V9958_COLOR_NORMAL),
	       "the clear colour packs the normal pixel twice");
_Static_assert(V9958_FILL_COLOR_REVERSE ==
	       ((V9958_COLOR_REVERSE << 4) | V9958_COLOR_REVERSE),
	       "the reverse fill packs the reverse pixel twice");
#endif

/**
 * --- Port-call ABI with v9958_io.asm ---------------------------------- All
 * single-byte port writes are issued by the stream primitives; the caller
 * stages its byte in this block. The assembler consumes `src` at offsets
 * 0..1 and `length` (little-endian, 1..65535) at offsets 2..3; the layout is
 * part of the driver-private ABI.
 */
struct v9958_block {
	const uint8_t *src;
	uint16_t length;
};

#if defined(__SDCC)
_Static_assert(sizeof(struct v9958_block) == 4,
	       "v9958_block must be 4 packed bytes");
_Static_assert(__builtin_offsetof(struct v9958_block, length) == 2,
	       "v9958_block length offset");
#endif /* __SDCC */

/**
 * v9958_io.asm entry points.
 */
void v9958_io_bootstrap_delay(void);
/**
 * Write value to VDP register reg with bootstrap software delay and a two-byte
 * command latch. Caller serializes VDP state; assembly preserves entry IFF and
 * does not allocate or report hardware failure.
 */
void v9958_io_reg_paced(uint8_t value, uint8_t reg);
/**
 * Write value/reg pair to VDP command port under captured DI/IFF restoration.
 * Caller has native WAIT configured and serializes register/latch use; no
 * status or mapping change.
 */
void v9958_io_reg(uint8_t value, uint8_t reg);
/**
 * Poll command-engine busy using selected status 2 unless exclusive status 0
 * mode suppresses poll; caller has valid VDP setup. No timeout/error result or
 * allocation; hardware noncompletion can block.
 */
void v9958_io_wait_command(void);
/**
 * Write value directly to configuration latch. Caller maintains matching
 * config_shadow and orders porch/WAIT/interrupt routing; primitive has no
 * validation or IFF change.
 */
void v9958_io_latch_write(uint8_t value);
/**
 * Stream full nonzero block length from borrowed readable src to
 * command/control port using assembly helper. Caller validates block and VDP
 * setup/serialization; assembly stream does not mask interrupts. No
 * timeout/failure or source ownership transfer.
 */
void v9958_io_stream_ctrl(struct v9958_block *block);
/**
 * Stream full nonzero block length from borrowed readable src to VRAM data
 * port using assembly helper. Caller validates block and VDP
 * setup/serialization; assembly stream does not mask interrupts. No
 * timeout/failure or source ownership transfer.
 */
void v9958_io_stream_data(struct v9958_block *block);
/**
 * Stream full nonzero block length from borrowed readable src to palette port
 * using assembly helper. Caller validates block and VDP setup/serialization;
 * assembly stream does not mask interrupts. No timeout/failure or source
 * ownership transfer.
 */
void v9958_io_stream_palette(struct v9958_block *block);
/**
 * Stream full nonzero block length from borrowed readable src to indirect
 * register port using assembly helper. Caller validates block and VDP
 * setup/serialization; assembly stream does not mask interrupts. No
 * timeout/failure or source ownership transfer.
 */
void v9958_io_stream_indirect(struct v9958_block *block);

/**
 * Private-stack wrapper for terminal byte: borrowed state/ch follow worker
 * contract. Save caller SP, switch to renderer stack and bracket sprites
 * around worker; restore stack and return signed result. Nonreentrant
 * singleton saved-SP cell, code/state/domain remain mapped.
 */
int v9958_char_putc(void *state, char ch);
/**
 * Private-stack wrapper for borrowed state/buf/len terminal write. Worker
 * returns len or ENODEV/EINVAL; exclusive hold counts drop. Nonreentrant
 * renderer stack/saved-SP and sprite bracket restored on return; caller source
 * must stay mapped for entire call.
 */
int v9958_char_write(void *state, const char *buf, uint16_t len);
/**
 * Private-stack/sprite transaction for nonnull frame already validated against
 * immutable descriptor. Worker may return EINVAL after partial VRAM mutation;
 * wrapper always synchronizes/clears render flag and restores caller stack. No
 * nested renderer entry permitted.
 */
int v9958_render_transaction(struct kos_ipc_frame *frame);

/**
 * Singleton permanent terminal/display state shared by C and assembly.
 * Serialized foreground renderer owns cursor/parser/run/cache fields; IRQ
 * subscription owns acknowledgment separately. Header assertions pin internal
 * offsets.
 */
struct v9958_state {
	uint8_t config_shadow;         /* latch shadow; D0 always preserved */
	uint8_t scroll_origin;         /* physical scanline of row zero    */

	/* --- terminal parser (ported state machine) --- */
	uint8_t term_state;      /* V9958_TERM_*                        */
	uint8_t esc_count;       /* triple-ESC display reset counter    */
	uint8_t csi_private;     /* nonzero after a CSI '?' prefix      */
	uint8_t csi_param_count; /* stored numeric parameters (max 2)   */
	uint8_t csi_accum;       /* parameter being accumulated         */
	uint8_t csi_param0;
	uint8_t csi_param1;

	/* --- cursor and rendition --- */
	uint8_t text_col;        /* internal 0-based logical column     */
	uint8_t text_row;        /* internal 0-based logical row        */
	uint8_t cursor_visible;  /* sprite cursor shown                 */
	uint8_t current_attr;    /* SGR attribute; bit 0 = reverse      */
	uint8_t saved_col;       /* ESC 7 / CSI s saved state           */
	uint8_t saved_row;
	uint8_t saved_attr;
	uint8_t auto_wrap;       /* DECAWM; 1 = enabled (default)       */

	/* --- print-run batching (64 bytes, reference policy) --- */
	uint8_t out_run_count;
	uint8_t out_run_col;     /* origin cell of the pending run      */
	uint8_t out_run_row;

	/* --- exclusive handle (the console's restore contract) --- */
	uint8_t exclusive;       /* a program holds the object      */
	uint16_t dropped;        /* terminal bytes dropped while held */

	/* --- last cursor sprite state committed to VRAM --- */
	uint8_t cursor_sat_valid;
	uint8_t cursor_sat_visible;
	uint8_t cursor_sat_x;
	uint8_t cursor_sat_y;

	/*
	 * Nonzero while KVIDEO_OP_RENDER owns the presentation boundary.
	 */
	uint8_t render_active;

	/* --- the pointer sprite (KVIDEO_OP_POINTER) --- */
	uint8_t pointer_visible;
	uint8_t pointer_x;       /* sprite X: the pixel column / 2       */
	uint8_t pointer_y;       /* the pixel row in the text area       */
	/*
	 * Slot 1's SAT entry as last committed (Y, X, pattern, 0); a Y of
	 * V9958_SAT_TERMINATOR, never committed, marks it unknown.
	 */
	uint8_t pointer_sat[V9958_SAT_ENTRY];
};

/*
 * The assembly renderer (v9958_io.asm) reads these fields by offset.
 */
#if defined(__SDCC)
_Static_assert(__builtin_offsetof(struct v9958_state, scroll_origin) == 1,
	       "v9958_io.asm V9958_ST_ORIGIN");
_Static_assert(__builtin_offsetof(struct v9958_state, term_state) == 2,
	       "v9958_io.asm V9958_ST_TERM");
_Static_assert(__builtin_offsetof(struct v9958_state, esc_count) == 3,
	       "v9958_io.asm V9958_ST_ESC");
_Static_assert(__builtin_offsetof(struct v9958_state, text_col) == 9,
	       "v9958_io.asm V9958_ST_COL");
_Static_assert(__builtin_offsetof(struct v9958_state, text_row) == 10,
	       "v9958_io.asm V9958_ST_ROW");
_Static_assert(__builtin_offsetof(struct v9958_state, cursor_visible) == 11,
	       "v9958_io.asm V9958_ST_CURSOR");
_Static_assert(__builtin_offsetof(struct v9958_state, current_attr) == 12,
	       "v9958_io.asm V9958_ST_ATTR");
_Static_assert(__builtin_offsetof(struct v9958_state, out_run_count) == 17,
	       "v9958_io.asm V9958_ST_RUN_COUNT");
_Static_assert(__builtin_offsetof(struct v9958_state, out_run_col) == 18,
	       "v9958_io.asm V9958_ST_RUN_COL");
_Static_assert(__builtin_offsetof(struct v9958_state, out_run_row) == 19,
	       "v9958_io.asm V9958_ST_RUN_ROW");
_Static_assert(__builtin_offsetof(struct v9958_state, exclusive) == 20,
	       "v9958_io.asm V9958_ST_EXCLUSIVE");
_Static_assert(__builtin_offsetof(struct v9958_state, pointer_visible) == 28,
	       "v9958_io.asm V9958_ST_POINTER");
/*
 * v9958_term_set_defaults zeroes term_state .. out_run_count as one run.
 */
#define V9958_ST_DEFAULTS_END 18u
_Static_assert(__builtin_offsetof(struct v9958_state, term_state) == 2 &&
	       __builtin_offsetof(struct v9958_state, out_run_count) ==
		       V9958_ST_DEFAULTS_END - 1u,
	       "v9958_term_set_defaults field run");
_Static_assert(V9958_OUT_RUN_SIZE == 64u && V9958_COLUMNS == 85u &&
	       V9958_CELL_WIDTH == 6u && V9958_CELL_HEIGHT == 8u,
	       "v9958_io.asm renderer constants");
#endif /* __SDCC */

/**
 * The renderer's hot path (v9958_io.asm): v9958_out_flush renders the pending
 * print run, coalescing spaces into HMMV fills and atlas-contiguous glyphs
 * into wider HMMM copies, and empties it; v9958_term_write appends the plain
 * printable bytes of `buf` to the run while the parser is in its normal state
 * and the run has room before the right margin, and passes every other byte to
 * v9958_term_feed.
 */
void v9958_out_flush(void);
/**
 * Feed len borrowed readable bytes through optimized printable-run path and C
 * control parser. Nonzero len and mapped source are caller preconditions; no
 * retained pointer or returned error. Singleton terminal state spans calls,
 * caller wrapper owns private stack/sprite bracket.
 */
void v9958_term_write(const uint8_t *buf, uint16_t len);
/**
 * Consume one terminal byte using singleton NORMAL/ESC/CSI/charset state,
 * dispatch controls/glyphs and flush where ordering requires. Parser state
 * persists across writes; reset/helper errors have no return channel. Caller
 * initializes/serializes renderer and keeps domain mapped.
 */
void v9958_term_feed(uint8_t byte);
/**
 * Runtime relocated pointer to print-run buffer established by defaults/reset;
 * C and assembly share it, contents valid only below out_run_count.
 */
extern uint8_t *v9958_run_ptr;

/**
 * Flush text then invert count cells at validated x/y by LMMV EOR, splitting
 * at circular bitmap boundary. Caller bounds nonzero count/geometry; uses
 * shared command scratch and current origin. No error result, rollback or
 * terminal attribute mutation.
 */
void v9958_render_invert(uint8_t x, uint8_t y, uint8_t count);
/**
 * Feed len borrowed bytes as printable glyphs for a validated render TEXT
 * record. Geometry/state set by second-pass caller; byte values are literal
 * glyph indices, no escape parsing. No error result; run buffer may flush to
 * VRAM.
 */
void v9958_render_text_data(const uint8_t *buf, uint16_t len);
/**
 * Scroll validated full-width region top/height by one cell in direction with
 * attr background. Flush, adjust circular origin, preserve fixed outside rows
 * before clearing margin, then program R23/update pointer. Caller validates
 * bounds/direction and serializes shared command state; no rollback/error
 * result.
 */
void v9958_render_scroll(uint8_t top, uint8_t height, uint8_t direction,
			 uint8_t attr);
/**
 * Synchronize pending output/cursor before clearing render_active. Called by
 * private-stack wrapper on success or error unless exclusive hold suppresses
 * finish sync; does not undo partial terminal/VRAM updates.
 */
void v9958_render_finish_worker(void);
/**
 * Second pass of prevalidated immutable descriptor stream on renderer private
 * stack. Hold counts dropped length; otherwise mark render_active, apply
 * TEXT/INVERT/SCROLL/STATE records and return length. Late copy failure
 * returns EINVAL after partial VRAM/state mutation; assembly wrapper always
 * invokes finish cleanup unless exclusive hold skips it. Descriptor contents
 * must remain unchanged between passes.
 */
int v9958_driver_render_worker(struct kos_ipc_frame *frame);

/*
 * Internal result convention of the bring-up chain.
 */
#define V9958_OK   0
/**
 * Driver-internal failure sentinel distinct from native negative KOS errno;
 * display helpers translate where applicable.
 */
#define V9958_FAIL (-1)

/**
 * Initialize route shadow 0 and terminal defaults then full display sequence.
 * Return init result (currently V9958_OK unconditionally). Boot owns
 * hardware/mapping/common stack; no allocation or error rollback.
 */
int v9958_display_bringup(void);

/**
 * Reset parser/rendition/run state, hide pointer and run full display
 * initialization. Return 0 or ENODEV if init helper reports failure; current
 * init always OK and waits can block. No ROMFS font reload: mapped
 * font/expansion pages persist; exclusive flag is caller-owned.
 */
int v9958_display_reset(void);

/**
 * Borrow permanent bootstrap api pointer for renderer span callbacks. Init
 * calls before any mapped-font access; caller supplies nonnull stable table.
 */
void v9958_set_api(const struct driver_api *api);

/**
 * Attempt page-zero bulk mapping through permanent API, intentionally discard
 * failure. Caller ensures serialized no-borrow/no-open-span context so mapped
 * font/expansion pages are available; code/state/private stack remain in hot
 * domain. No independent return status or IFF change.
 */
void v9958_span_open(void);
/**
 * End renderer page-zero bulk span through bootstrap callback. Caller has
 * stopped reading mapped font/expansion pages; no result or independent IFF
 * management.
 */
void v9958_span_close(void);
/**
 * Build six 256-byte glyph expansion pages in mapped segment using
 * normal/reverse tables. Initialize runtime pointer, open bulk span, fill
 * tables and close it. bulk_map result is ignored; caller must be
 * serialized/nonborrowed with valid domain pages so span succeeds. No failure
 * result or retained caller pointer.
 */
void v9958_expand_init(void);

/**
 * Increment boot marker and invoke initial display bring-up, ignoring its
 * result. Caller supplies masked boot-domain mapping/common stack and
 * initialized image/BSS; no bootstrap API or retained caller pointer.
 */
void v9958_boot_entry(void);

/**
 * Serve visible VIDEO frame through terminal/native/render/pointer/info paths
 * and exclusive lifecycle. Claim VDP IRQ before publishing hold; release
 * clears software hold/sub/status then resets display before releasing claim
 * (release status ignored). Return helper errors/count, EBUSY duplicate/claim
 * refusal, EINVAL unknown/malformed render. No provider unload or rollback of
 * partial VRAM changes.
 */
int16_t v9958_driver_dispatch(struct kos_ipc_frame *frame);
/**
 * Borrow boot API, initialize relocated batch pointers, build mapped expansion
 * pages and return 0. bulk_map failure is ignored by expansion helper;
 * loader/domain and serialized nonborrow context are required. Display
 * bring-up belongs to boot entry.
 */
uint8_t v9958_driver_init(const struct driver_boot *boot);

/**
 * Require nonnull state or ENODEV. For five native port streams require
 * nonnull payload/nonzero length then stream full 16-bit block; caller owns
 * visible readable bytes/VDP serialization. PRESENT requires length 0, flushes
 * pending text then waits; RESET length 0 runs full display reset. Return
 * 0/helper status, EINVAL malformed or ENOTSUP unknown. No exclusive check in
 * this core primitive and no hardware timeout/rollback.
 */
int v9958_send(void *state, uint8_t operation, const void *payload,
	       uint16_t length);

/**
 * Reject exclusive hold EBUSY. Hide sentinel ignores y; otherwise validate
 * x<512/y<208 or EINVAL, store half-resolution x and pixel y, then SAT before
 * changed visibility sprites update. Return 0; serialized VDP state, no
 * allocation/result rollback.
 */
int v9958_pointer(uint16_t x, uint16_t y);

/**
 * R#8 sprites on while the cursor or the pointer is visible, else off
 * (v9958_io.asm, the bracket's restore).
 */
void v9958_sprites_restore(void);

/**
 * Singleton permanent terminal/display state shared by C and assembly.
 * Serialized foreground renderer owns cursor/parser/run/cache fields; IRQ
 * subscription owns acknowledgment separately. Header assertions pin internal
 * offsets.
 */
extern struct v9958_state v9958_state;
/**
 * Boot-segment diagnostic marker incremented on entry. Driver image owns
 * lifetime; no hardware acceptance or reset-completion guarantee.
 */
extern volatile uint8_t v9958_boot_runs;

/**
 * For nonnull state, return 0 if no exclusive hold; otherwise saturating-add
 * amount to dropped count and return 1. No port access, identity check or
 * external delivery; terminal callers suppress drawing when 1.
 */
int v9958_overtaken(struct v9958_state *state, uint16_t amount);

#endif /* KONAOS_DRIVERS_V9958_DRIVER_H */
