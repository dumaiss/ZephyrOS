/* libgfx private state and the V9958 backend interface.  Not part of
 * the public SDK surface: a program includes only kos/gfx.h.
 *
 * Every routine that draws or moves pixels is assembly
 * (backends/v9958/gfx_*.asm, docs/gfx-sdk.md 2.6); the C side is the
 * setup: open/close, the mode, the display, the palette, the fonts'
 * tables and the atlas layout.  The drawing state the assembly tests
 * lives in the assembly (gfx_cmd.asm); C writes it at open, mode set and
 * close.
 *
 * One graphics context per process, held in the one module-level
 * gfx_state.  The whole block is BSS (programs hold no initialized
 * non-const statics), so a closed context is video_handle == 0 (bind
 * returns handles >= 1). mode_set describes retained metadata, not a fresh
 * session: close/open does not clear it; call set_mode after every open.
 */

#ifndef KOS_SDK_GFX_INTERNAL_H
#define KOS_SDK_GFX_INTERNAL_H

#include "kos/gfx.h"

#define GFX_WIDTH_G6  512u
#define GFX_WIDTH_G7  256u
#define GFX_HEIGHT    212u
#define GFX_BPP_G6    4u
#define GFX_BPP_G7    8u

/**
 * Private process-local handle/backend/mode record shared between C and
 * backend dispatch; no wire serialization. Handle ownership and mode
 * readiness are distinct, and mode metadata is retained across close.
 */
struct gfx_state {
	int video_handle;              /* 0 while closed, >= 1 the handle */
	uint8_t backend;               /* KVIDEO_BACKEND_*         */
	uint16_t caps;                 /* KVIDEO_* flags           */
	uint8_t mode_set;              /* 1 after gfx_set_mode     */
	uint8_t mode;                  /* enum gfx_mode once set   */
	uint8_t shown_page;            /* R#2's page bit, set at mode/set */
	uint16_t width;
	uint16_t height;
	uint8_t bpp;
	struct kvideo_direct_info info; /* the record gfx_open asked */
};

/**
 * Process-local VIDEO lifecycle/mode metadata. gfx_open/close own the
 * handle; mode values are retained across close and require explicit
 * set_mode per session.
 */
extern struct gfx_state gfx_state;

/* --- the drawing state (gfx_cmd.asm) --------------------------------- */

/**
 * Assembly mirror of local graphics handle ownership; close clears it.
 */
extern uint8_t gfx_draw_open;      /* 1 while the handle is held */
/**
 * Assembly mode-ready flag published by set_mode and cleared by close.
 */
extern uint8_t gfx_draw_ready;     /* 1 while open with a mode set */
/**
 * Assembly mirror of the selected graphics mode for packing and shape
 * policy.
 */
extern uint8_t gfx_draw_mode;      /* enum gfx_mode */
/**
 * Assembly pixel width for coordinate checks; mode setup owns updates.
 */
extern uint16_t gfx_draw_width;    /* the mode's width in dots */
/**
 * Shape policy selector:0 raw YJK unsupported,1 palette index,2 full 8-bit
 * colour.
 */
extern uint8_t gfx_draw_shape;     /* 2 G7, 1 G6/YAE (index 0..15), 0 none */
/**
 * Saturating nesting counter for process-local drawing batches; close
 * discards it.
 */
extern uint8_t gfx_batch_depth;    /* gfx_begin nesting */
/**
 * Number of pending 16-byte command records; issue clears it after ordered
 * submission.
 */
extern uint8_t gfx_batch_count;    /* queued command blocks */

/* --- the fonts (gfx_font.c, gfx_font4.c) ------------------------------
 *
 * The RAM fonts are row-major: one 256-byte page per glyph row, indexed
 * by the character code, so the text loop reaches a glyph's row with the
 * code alone.  A row byte holds the row's pixels pre-scaled as an index
 * into the colour pair's expansion table: the 6x8's six pixels (bit 5
 * the left) times 4, the 4x6's four pixels (bit 3 the left) times 2.
 * The pages, and the two pages of the expansion tables the text path
 * builds per colour pair, are 256-byte aligned inside one area. */
#define GFX_FONT_GLYPH_BYTES   8u
#define GFX_FONT_GLYPH_COUNT   256u
/**
 * Size of all 256 eight-byte 6x8 glyphs; macro arithmetic has no side
 * effects.
 */
#define GFX_FONT_SIZE          (GFX_FONT_GLYPH_BYTES * GFX_FONT_GLYPH_COUNT)
#define GFX_FONT_GLYPH_WIDTH   6u
#define GFX_FONT_GLYPH_HEIGHT  8u

/* The const 4x6 table stores glyphs at an 8-byte stride (six rows, two
 * pads), as the asset generator emits it. */
#define GFX_FONT4_GLYPH_BYTES  6u
#define GFX_FONT4_GLYPH_STRIDE 8u
/**
 * Size of all 256 eight-byte-stride 4x6 asset glyphs including pads.
 */
#define GFX_FONT4_SIZE         (GFX_FONT4_GLYPH_STRIDE * GFX_FONT_GLYPH_COUNT)
#define GFX_FONT4_GLYPH_WIDTH  4u
#define GFX_FONT4_GLYPH_HEIGHT 6u

#define GFX_FONT6_PAGES  8u
#define GFX_FONT4_PAGES  6u
#define GFX_PAIR_PAGES   2u
/**
 * Shared aligned text workspace page count including fonts and expansion
 * tables.
 */
#define GFX_TEXT_PAGES   (GFX_FONT6_PAGES + GFX_FONT4_PAGES + GFX_PAIR_PAGES)

#if defined(__SDCC)
_Static_assert(GFX_FONT_SIZE == 2048, "the font is 2048 bytes");
_Static_assert(GFX_FONT4_SIZE == 2048, "the 4x6 table is 2048 bytes");
#endif /* __SDCC */

/* The pages' high bytes (gfx_font.c sets them at gfx_open). */
/**
 * High-byte page base of the eight aligned 6x8 glyph row pages;
 * initialized by font install.
 */
extern uint8_t gfx_font6_page;
/**
 * High-byte page base of the six 4x6 row pages within the shared text
 * workspace.
 */
extern uint8_t gfx_font4_page;
/**
 * High-byte page base of the text expansion-table workspace, rebuilt on
 * colour/kind changes.
 */
extern uint8_t gfx_pair_page;

/**
 * Align the shared text workspace into font and expansion pages and
 * transpose the built-in 6x8 font into RAM. This resets that font copy;
 * atlas invalidation is handled by callers of the public mutation API.
 */
void gfx_font_install(void);

/**
 * Lazily populate the process-local 4x6 RAM pages once, then retain edits
 * until explicit reset. The active latch belongs to this font member.
 */
void gfx_font4_install(void);
/**
 * Validate six-row input, initialize the RAM font if needed and replace the
 * low-four-bit glyph pixels. Public dispatch owns graphics checks and atlas
 * stale marks.
 */
int gfx_font4_set_glyph(uint8_t code, const uint8_t rows[6]);
/**
 * Initialize the RAM font if needed and restore one glyph from the built-in
 * eight-byte-stride asset. Public dispatch marks the atlas stale.
 */
int gfx_font4_reset_glyph(uint8_t code);
/**
 * Restore every built-in 4x6 glyph and publish the RAM-copy active latch.
 */
void gfx_font4_reset(void);

/**
 * Require nonnull eight-row input and place each low-six-bit row in its
 * transposed page by shifting left two bits. The private helper does not
 * check graphics ownership or mark atlas staleness.
 */
int gfx_font_set_glyph6(uint8_t code, const uint8_t rows[8]);
/**
 * Copy the built-in eight-row glyph into the transposed RAM pages. The
 * caller owns font initialization and atlas stale-bit updates.
 */
int gfx_font_reset_glyph6(uint8_t code);
/**
 * Reinstall the built-in 6x8 font and its text workspace page layout.
 */
void gfx_font_reset6(void);

/* The redefined-glyph marks (gfx_font4.c sets a glyph's bit; the atlas
 * draw clears it once every atlas redraws the cell): one bit per code,
 * per font. */
/**
 * 256 stale bits for mutable 6x8 glyphs; mutation sets bits and atlas
 * rendering clears/redraws them.
 */
extern uint8_t gfx_font_stale6[32];
/**
 * 256 stale bits for mutable 4x6 glyphs; mutation sets bits and atlas
 * rendering clears/redraws them.
 */
extern uint8_t gfx_font_stale4[32];

/* --- the glyph atlas (gfx_atlas.c lays it out; gfx_atlas_draw.asm) ---- */

#define GFX_ATLAS_SLOTS_MAX 8u
#define GFX_ATLAS_SLOT_FREE 0xFFu

/**
 * Atlas layout publication flag. Setup clears it before rebuilding;
 * renderer requires it and matching mode.
 */
extern uint8_t gfx_atlas_active;   /* 1 after a successful setup */
/**
 * Mode identity captured for the configured atlas; renderer refuses a mode
 * mismatch.
 */
extern uint8_t gfx_atlas_mode;     /* the setup's mode (packing changes) */
/**
 * Font selector for cells and stale-bit table used by transparent drawing.
 */
extern uint8_t gfx_atlas_font;     /* GFX_FONT_* */
/**
 * Configured glyph cell width in pixels; used for placement and copy
 * widths.
 */
extern uint8_t gfx_atlas_gw;       /* the glyph width, 4 or 6 dots */
/**
 * Configured glyph cell height in rows; used for bounds and slot geometry.
 */
extern uint8_t gfx_atlas_ch;       /* the cell height, 6 or 8 lines */
/**
 * First byte glyph code in the configured atlas range.
 */
extern uint8_t gfx_atlas_first;
/**
 * Configured range length, at most 256 when caller arithmetic does not
 * wrap.
 */
extern uint16_t gfx_atlas_count;
/**
 * Whole glyph cells per 256-byte VRAM row under the current mode packing.
 */
extern uint8_t gfx_atlas_per_row;  /* glyphs per atlas row */
/**
 * Number of cell rows required for the configured glyph range.
 */
extern uint8_t gfx_atlas_rows;     /* atlas rows of glyphs */
/**
 * Number of complete colour/mask slots fitting the caller-owned band.
 */
extern uint8_t gfx_atlas_slots;    /* atlases the band holds */
/**
 * Wrapping byte use clock; ad_touch updates it without renormalization.
 */
extern uint8_t gfx_atlas_lru_next;
/**
 * Slot key array: free sentinel, palette colour, or the YAE mask key;
 * renderer publishes after build.
 */
extern uint8_t gfx_atlas_slot_color[GFX_ATLAS_SLOTS_MAX]; /* FREE or colour */
/**
 * Byte use stamps owned by renderer slot selection; wrap does not preserve
 * unlimited-age order.
 */
extern uint8_t gfx_atlas_slot_lru[GFX_ATLAS_SLOTS_MAX];   /* higher: recent */
/**
 * VRAM row origins assigned by setup; caller reserves the whole band
 * against other uses.
 */
extern uint16_t gfx_atlas_slot_y[GFX_ATLAS_SLOTS_MAX];    /* each slot's top */
/**
 * 256-entry pixel-X layout table indexed by glyph offset within configured
 * range.
 */
extern uint16_t gfx_atlas_cell_x[256]; /* per range index: the cell's x */
/**
 * 256-entry row-Y layout table indexed by glyph offset within configured
 * range.
 */
extern uint8_t gfx_atlas_cell_y[256];  /* and its line inside the slot */

/**
 * Lay out the caller-reserved spare-line band as glyph cells and colour
 * slots. Initial argument refusals retain the prior atlas; after active is
 * cleared, later size/refusal leaves the atlas inactive. No VRAM bytes are
 * uploaded here; transparent drawing builds slots lazily.
 */
int gfx_atlas_setup(enum gfx_font font, uint16_t y, uint16_t lines,
		    uint8_t first, uint16_t count);


/**
 * Mirror the borrowed direct-info record into the assembly port bytes. The
 * exclusive VIDEO handle must remain live while those bytes are used.
 */
void v9958_load_ports(const struct kvideo_direct_info *info);
/**
 * Wait for the engine, stop its command, and program the complete mode
 * baseline with display off. R25 is written after the baseline; pointer
 * installation state is invalidated. The caller validates mode and
 * capabilities.
 */
void v9958_set_mode(struct gfx_state *state, enum gfx_mode mode);
/**
 * Update the R1 display bit while retaining the pointer SI bit; the caller
 * supplies a validated open context and boolean enabled value.
 */
void v9958_display_enable(struct gfx_state *state, uint8_t enabled);
/**
 * Wait for the engine and write count RGB entries after discarding each
 * channel's low five bits. The caller validates first/count and supplies
 * count readable entries.
 */
void v9958_set_palette(struct gfx_state *state, uint8_t first,
		       uint8_t count, const struct gfx_rgb *colors);
/**
 * Reload the context port bytes and poll command completion without a
 * timeout. This does not execute queued software drawing records.
 */
void v9958_wait_command(struct gfx_state *state);
/**
 * Reload the context ports and wait for VR low then high, including when
 * entry occurs during retrace. No timeout is implemented.
 */
void v9958_wait_vblank(struct gfx_state *state);
/**
 * Wait for the command engine and then the next retrace before writing the
 * validated page bit. The caller flushes queued records before this backend
 * call.
 */
void v9958_show_page(struct gfx_state *state, uint8_t page);

/* --- the backend's port layer (backends/v9958/v9958_io.asm) ----------
 *
 * The ports are the record's, mirrored into these bytes at gfx_open, so
 * the OUT forms can use them. */
/**
 * Command/status port mirrored from the validated exclusive direct-info
 * record.
 */
extern uint8_t gfx_v9958_port_cmd;
/**
 * Indirect command-byte port mirrored from the validated direct-info
 * record.
 */
extern uint8_t gfx_v9958_port_indirect;
/**
 * CPU VRAM byte port mirrored from the validated direct-info record.
 */
extern uint8_t gfx_v9958_port_data;
/**
 * Palette byte port mirrored from the validated direct-info record.
 */
extern uint8_t gfx_v9958_port_palette;
/**
 * Write value then register|80h through mirrored command port. Caller owns
 * exclusive VDP access and serializes two-byte latch use; no local IRQ
 * masking or timeout occurs.
 */
void gfx_v9958_io_reg(uint8_t value, uint8_t reg);
/**
 * Poll selected status 2 until CE clears, resetting the command latch on
 * each read. Caller ensures status 2 selection/exclusive ownership; this
 * wait has no timeout and does not flush software records.
 */
void gfx_v9958_io_wait_command(void);
/**
 * Poll selected status 2 for VR low then high without timeout. Caller owns
 * the selector and serializes other direct accesses.
 */
void gfx_v9958_io_wait_vblank(void);
/**
 * Wait for command completion, select R14 and write the CPU VRAM write
 * address. Caller supplies correctly encoded address and preserves it from
 * interfering accesses until its stream completes.
 */
void gfx_v9958_io_set_vram(uint8_t r14, uint16_t offset);
/**
 * Stream readable caller bytes through the data port using native WAIT
 * pacing. Caller owns the programmed VRAM address and keeps the source
 * mapped/stable; no local IRQ masking occurs.
 */
void gfx_v9958_io_stream_vram(const uint8_t *src, uint16_t length);
/**
 * Write one palette byte through the mirrored port. Caller owns palette
 * selector and pair ordering; no validation or local IRQ masking occurs.
 */
void gfx_v9958_io_palette_byte(uint8_t value);
/* R#1 as last written (the display bit, SI while the pointer shows). */
/**
 * Library R1 shadow retaining display and sprite SI bits across local
 * register updates.
 */
extern uint8_t gfx_v9958_r1;
/* 1 while an upload is open (gfx_upload.asm). */
/**
 * Process-local upload ownership flag; pointer movement defers SAT
 * addressing while nonzero.
 */
extern uint8_t gfx_upload_active;
/**
 * Transpose 256 eight-byte-stride constant glyphs into aligned row pages
 * supplied by page. Caller reserves the destination pages and readable
 * source asset; the 4x6 helper keeps six rows and narrows pixels into its
 * expansion representation.
 */
void gfx_font_transpose6(uint8_t page, const uint8_t *src);
/**
 * Transpose 256 eight-byte-stride constant glyphs into aligned row pages
 * supplied by page. Caller reserves the destination pages and readable
 * source asset; the 4x6 helper keeps six rows and narrows pixels into its
 * expansion representation.
 */
void gfx_font_transpose4(uint8_t page, const uint8_t *src);

/* --- the pointer (gfx_pointer.c sets up, gfx_pointer.asm moves) ------
 *
 * A 16x16 sprite-mode-2 sprite: slot 0 the pointer (pattern 0), slot 1
 * the D8h terminator.  The tables sit where the console keeps its own,
 * in page 1's lines 496-511, which the program gives up while the
 * pointer is in use: colours 1F000h, SAT 1F200h, patterns 1F800h.  The
 * state bytes live in the port layer (v9958_io.asm), so the mode set
 * clears them without linking the pointer. */
#define GFX_POINTER_INSTALLED 0x01u
#define GFX_POINTER_SHOWN     0x02u
/**
 * Installed/shown sprite flags; mode set clears installation and returns
 * its VRAM band.
 */
extern uint8_t gfx_pointer_flags;
/**
 * Last written Y/X sprite bytes, used to suppress redundant SAT writes; not
 * a deferred-position queue.
 */
extern uint8_t gfx_pointer_sat[2];  /* Y, X as last written */

#define GFX_POINTER_A16_A14     0x07u   /* R#14 for the band          */
#define GFX_POINTER_COLOR_ADDR  0x3000u /* 1F000h, low 14 bits        */
#define GFX_POINTER_SAT_ADDR    0x3200u /* 1F200h                     */
#define GFX_POINTER_PATTERN_ADDR 0x3800u /* 1F800h                    */
#define GFX_POINTER_BYTES       32u     /* one 16x16 pattern          */
#define GFX_POINTER_LINES       16u     /* colour bytes per sprite    */
#define GFX_POINTER_COLOR_MAX   15u
#define GFX_SAT_TERMINATOR      0xD8u

/**
 * Install sprite bases, pattern/colour tables and hidden SAT terminators,
 * then mark installed. The caller owns the pointer VRAM band and serializes
 * this direct-I/O sequence against uploads.
 */
void gfx_pointer_install(void);

/* V9958 register numbers (V9958 facts, private to the backend). */
#define GFX_V9958_REG_R0  0u
#define GFX_V9958_REG_R1  1u
#define GFX_V9958_REG_R2  2u
#define GFX_V9958_REG_R5  5u
#define GFX_V9958_REG_R6  6u
#define GFX_V9958_REG_R8  8u
#define GFX_V9958_REG_R11 11u
#define GFX_V9958_REG_R15 15u
#define GFX_V9958_REG_R16 16u
#define GFX_V9958_REG_R17 17u
#define GFX_V9958_REG_R25 25u
#define GFX_V9958_REG_R46 46u

#define GFX_V9958_REG_SELECT 0x80u

/* Register values every mode establishes, from the proven bring-up
 * baseline (drivers/v9958/v9958.c): page-zero addressing, 64Kx4 DRAMs,
 * 212 non-interlaced lines, sprites off, status register 2 selected,
 * display offset 0, WAIT on. */
#define GFX_V9958_R0_G6        0x0Au
#define GFX_V9958_R0_G7        0x0Eu
#define GFX_V9958_R1_DISPLAY_OFF 0x00u
#define GFX_V9958_R1_DISPLAY_ON  0x40u
#define GFX_V9958_R1_SI          0x02u /* 16x16 sprites              */
#define GFX_V9958_R2_PAGE_ZERO 0x1Fu
#define GFX_V9958_R2_PAGE_BIT  0x20u
#define GFX_V9958_R8_SPRITES_OFF 0x02u
#define GFX_V9958_R8_64K_DRAM  0x08u
#define GFX_V9958_R9_212       0x80u
/* The sprite tables' bases (the console's own, drivers/v9958):
 * SAT (R#11 << 15) | (R#5 << 7) = 1F200h, colours 512 below it,
 * patterns R#6 << 11 = 1F800h. */
#define GFX_V9958_R5_SPRITE_BASE    0xE4u
#define GFX_V9958_R6_SPRITE_PATTERN 0x3Fu
#define GFX_V9958_R11_SPRITE_ATTR   0x03u
#define GFX_V9958_R15_STATUS2  0x02u
#define GFX_V9958_R25_WAIT_ON  0x04u
#define GFX_V9958_R25_YJK      0x08u /* R#25 bit 3 */
#define GFX_V9958_R25_YAE      0x10u /* R#25 bit 4: palette pixels in YJK */

/* The command engine (the drawing assembly holds the command codes). */
#define GFX_V9958_STATUS2_CE 0x01u
#define GFX_V9958_STATUS2_VR 0x40u

#endif /* KOS_SDK_GFX_INTERNAL_H */
