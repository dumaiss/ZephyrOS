/*
 * KonaOS V9958 video driver implementation (drivers/v9958/). The V9958 driver
 * as a resident driver image. This is the direct-hardware core ported from the
 * pinned Zephyr-80 reference (LunchCrema V9958, commit 2c6b9650): the exact
 * GRAPHIC 6 initialization discipline, the native VIDEO operation surface, the
 * low-level graphics/command primitives, and the output-only 85x26 text
 * terminal renderer (ANSI/VT100-light parser, circular R#23 scrolling, sprite
 * cursor) drawing glyphs straight into VRAM from the CP850 6x8 font in the
 * image's mapped segment. The port deliberately drops the reference's CP/M
 * dispatch table, BIOS addressing, HID entry points, VIDEO_SEND payload
 * ceiling and CP/M build layout. Driver layout: hot this file and
 * v9958_proto.c: the terminal renderer, the native operations, and the whole
 * display bring-up chain - the KVIDEO_RESET path is reachable after boot and
 * re-runs the same chain, so none of it is boot-only; boot v9958_boot.c: the
 * boot-once marker and the initial bring-up; mapped v9958_font.asm: the font
 * pages and the expansion pages the renderer reads inside a bulk-map span.
 * Initialization discipline (hardware-validated; never reordered): 1. preserve
 * D0 in the latch shadow, disable the U11 porch (D1=1), and software-pace
 * every bootstrap access; 2. R#25 = 00h (WTE=0, VDS=0), R#8 = 08h (64Kx4 DRAM
 * organization), stop any prior command, program the full display/selector
 * state; 3. R#25 = 04h (WTE=1, VDS=0), then enable the porch (D1=0); 4.
 * program the palette only here -- every byte under a real hardware WAIT
 * (WTE=0 loading corrupted palette low bits on the physical card); 5. clear
 * G6, initialize the sprite cursor, present, and finally enable the display.
 * VRAM holds no font: the renderer expands each glyph scanline through the
 * expansion pages, which the init builds once from the console's two colours
 * (v9958_build_expand). The bring-up leaves the VDP's interrupts off. The
 * frame interrupt is an exclusive holder's to enable; the hold claims
 * IRQ_VDP_FF and turns it into a device event (v9958_proto.c). The buffers and
 * state below live in the driver's DRIVER_IO data and are relocated with the
 * image.
 */

#include "kos/errno.h"
#include "driver.h"

#include "hardware.h"

#include "kos/protocol.h"
#include "kos/console_render.h"

#include "v9958_driver.h"

/**
 * Singleton permanent terminal/display state shared by C and assembly.
 * Serialized foreground renderer owns cursor/parser/run/cache fields; IRQ
 * subscription owns acknowledgment separately. Header assertions pin internal
 * offsets.
 */
struct v9958_state v9958_state;

/**
 * Driver-owned borrowed fixed bootstrap API pointer, initialized before
 * dispatch/IRQ use and retained for image lifetime.
 */
static const struct driver_api *v9958_api;

/**
 * Borrow permanent bootstrap api pointer for renderer span callbacks. Init
 * calls before any mapped-font access; caller supplies nonnull stable table.
 */
void v9958_set_api(const struct driver_api *api)
{
	v9958_api = api;
}

/**
 * Serialized 15-byte VDP command scratch; callers reset/fill it and stream
 * code register last. No concurrent renderer/device use.
 */
static uint8_t v9958_cmd[KOS_V9958_CMD_REGISTER_COUNT];

/**
 * Attempt page-zero bulk mapping through permanent API, intentionally discard
 * failure. Caller ensures serialized no-borrow/no-open-span context so mapped
 * font/expansion pages are available; code/state/private stack remain in hot
 * domain. No independent return status or IFF change.
 */
void v9958_span_open(void)
{
	(void)v9958_api->bulk_map();
}

/**
 * End renderer page-zero bulk span through bootstrap callback. Caller has
 * stopped reading mapped font/expansion pages; no result or independent IFF
 * management.
 */
void v9958_span_close(void)
{
	v9958_api->bulk_unmap();
}

/**
 * The expansion pages (v9958_font.asm), addressed through a pointer set at
 * init: an array address taken into a local is stored byte by byte, which the
 * MOD relocator cannot express.
 */
static uint8_t *v9958_expand_base;

/**
 * Print-run buffer (module BSS, relocated with the module image): the
 * reference batches up to 64 same-row characters and defers the cursor SAT
 * write and the present until a control operation, a flush point or the right
 * margin. The base is addressed through a runtime pointer: SDCC otherwise
 * folds variable indexing into `add a,#<sym` / `adc a,#>sym` byte-fragmented
 * address arithmetic, which the MOD v1 relocator cannot express. The pointer
 * is established by the terminal defaults (cold init and every reset); the
 * assembly renderer reads the run through it too.
 */
static uint8_t v9958_out_run[V9958_OUT_RUN_SIZE];
/**
 * Runtime relocated pointer to print-run buffer established by defaults/reset;
 * C and assembly share it, contents valid only below out_run_count.
 */
uint8_t *v9958_run_ptr;

/**
 * Real-card G6 baseline from the verified bring-up sequence (R#0..R#11); R#1
 * deliberately keeps the display disabled until VRAM setup ends.
 */
static const uint8_t v9958_g6_registers[12] = {
	KOS_V9958_R0_G6,             /* R#0: M5+M3 -> GRAPHIC 6          */
	KOS_V9958_R1_DISPLAY_OFF,    /* R#1: display off during setup   */
	KOS_V9958_R2_G6,             /* R#2: page-zero baseline         */
	0x00u,                       /* R#3                             */
	0x00u,                       /* R#4                             */
	KOS_V9958_R5_SPRITE_BASE,    /* R#5/R#11 -> color/SAT bases     */
	KOS_V9958_R6_SPRITE_PATTERN, /* R#6: sprite pattern table       */
	KOS_V9958_R7_BORDER,         /* R#7: text/backdrop color        */
	KOS_V9958_R8_64K_DRAM,       /* R#8: VR=1, 64Kx4 DRAMs          */
	KOS_V9958_R9_212_INTERLACE,  /* R#9: 212 lines, interlace       */
	0x00u,                       /* R#10                            */
	KOS_V9958_R11_SPRITE_ATTR    /* R#11                            */
};

/**
 * Palette entries 0..15, encoded as (R<<4)|B then G. Index 0 black, 4 blue, 15
 * white; the console renderer uses those.
 */
static const uint8_t v9958_palette[32] = {
	0x00u, 0x00u, 0x11u, 0x01u, 0x00u, 0x06u, 0x00u, 0x07u,
	0x05u, 0x00u, 0x07u, 0x03u, 0x50u, 0x00u, 0x06u, 0x06u,
	0x70u, 0x00u, 0x73u, 0x03u, 0x70u, 0x07u, 0x74u, 0x07u,
	0x00u, 0x05u, 0x67u, 0x00u, 0x55u, 0x05u, 0x77u, 0x07u
};

/**
 * Sprite assets and the console's colour pairs: two pixels of a font row (the
 * left one in the high bit) to one GRAPHIC 6 byte, normal (white on blue) and
 * reverse. The patterns are the cursor (the six-pixel top bar of a text cell),
 * the pointer (an arrow, hot spot at its top-left pixel) and the blank pattern
 * of a hidden slot; the colours are slot 0's (yellow) and slot 1's (white).
 */
static const uint8_t v9958_sprite_patterns[V9958_SPRITE_PATTERNS * 8u] = {
	0xE0u, 0xE0u, 0xE0u, 0xE0u, 0xE0u, 0xE0u, 0xE0u, 0xE0u,
	0x80u, 0xC0u, 0xE0u, 0xF0u, 0xF8u, 0xE0u, 0xB0u, 0x18u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
};
/**
 * Immutable 32-byte sprite-color asset:16 lines each for cursor/pointer;
 * uploaded at display reset.
 */
static const uint8_t v9958_sprite_colors[V9958_SPRITE_COLORS] = {
	0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu,
	0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu, 0x0Bu,
	0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu,
	0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu, 0x0Fu
};
/**
 * Immutable four-entry two-pixel expansion colors for normal white-on-blue
 * terminal glyphs.
 */
static const uint8_t v9958_pair_normal[4] = {
	0x44u, 0x4Fu, 0xF4u, 0xFFu
};
/**
 * Immutable four-entry two-pixel expansion colors for reverse terminal glyphs.
 */
static const uint8_t v9958_pair_reverse[4] = {
	0xFFu, 0xF4u, 0x4Fu, 0x44u
};

/**
 * Build six 256-byte glyph expansion pages in mapped segment using
 * normal/reverse tables. Initialize runtime pointer, open bulk span, fill
 * tables and close it. bulk_map result is ignored; caller must be
 * serialized/nonborrowed with valid domain pages so span succeeds. No failure
 * result or retained caller pointer.
 *
 * Implementation walkthrough:
 * 1. Resolve mapped destination pointer before span; callback refusal is
 * intentionally ignored.
 * 2. Build normal/reverse expansion tables only while domain page zero is
 * selected.
 * 3. End mapped lifetime before returning to caller frame visibility.
 */
void v9958_expand_init(void)
{
	uint8_t *dst;
	uint8_t set;

	/*
	 * Phase 1 — Resolve mapped destination pointer before span; callback refusal
	 * is intentionally ignored.
	 */
	v9958_expand_base = v9958_expand;
	(void)v9958_api->bulk_map();
	/*
	 * Phase 2 — Build normal/reverse expansion tables only while domain page zero
	 * is selected.
	 */
	dst = v9958_expand_base;
	for (set = 0u; set < 2u; ++set) {
		const uint8_t *table = (set != 0u) ?
			v9958_pair_reverse : v9958_pair_normal;
		uint8_t shift = 6u;

		do {
			uint8_t row = 0u;

			do {
				*dst++ = table[(uint8_t)((uint8_t)(row >> shift) &
							 0x03u)];
			} while (++row != 0u);
			shift = (uint8_t)(shift - 2u);
		} while (shift != 0u);
	}
	/*
	 * Phase 3 — End mapped lifetime before returning to caller frame visibility.
	 */
	v9958_api->bulk_unmap();
}

/**
 * Stream one borrowed stack byte to palette port with current native WAIT
 * setup. No error result or state ownership transfer; caller serializes VDP
 * two-byte protocol.
 */
static void v9958_write_palette_byte(uint8_t value)
{
	struct v9958_block block;

	block.src = &value;
	block.length = 1u;
	v9958_io_stream_palette(&block);
}

/**
 * Preserve route D0, set porch-off D1 in shadow/hardware latch, then software
 * bootstrap delay. Caller owns serialized VDP setup and uses paced accesses
 * while WAIT unavailable; no IRQ-source claim/status.
 */
static void v9958_porch_off(void)
{
	uint8_t value = (uint8_t)((v9958_state.config_shadow &
				   KOS_V9958_CONFIG_INT_ROUTE) |
				  KOS_V9958_CONFIG_PORCH_OFF);

	v9958_state.config_shadow = value;
	v9958_io_latch_write(value);
	v9958_io_bootstrap_delay();
}

/**
 * Preserve interrupt-route D0 while clearing porch-off D1 in shadow and
 * hardware latch. Native WAIT must already be enabled; no IRQ-source ownership
 * change.
 */
static void v9958_porch_on(void)
{
	uint8_t value = (uint8_t)(v9958_state.config_shadow &
				  KOS_V9958_CONFIG_INT_ROUTE);

	v9958_state.config_shadow = value;
	v9958_io_latch_write(value);
}

/**
 * Write count borrowed source bytes at upper 64-KiB VRAM addr. Wait prior
 * command, select R14/address then stream count. Caller supplies valid nonzero
 * count/source and VDP WAIT/port ownership; no bounds/status/timeout or
 * rollback. Address/source stack copies stay mapped.
 */
static void v9958_write_vram(const uint8_t *src, uint16_t addr,
			     uint8_t count)
{
	uint8_t address[2];
	struct v9958_block block;

	v9958_io_wait_command();
	v9958_io_reg((uint8_t)(0x04u | ((uint8_t)(addr >> 14) & 0x03u)),
		     KOS_V9958_REG_R14);
	address[0] = (uint8_t)(addr & 0xFFu);
	address[1] = (uint8_t)(((uint8_t)(addr >> 8) & 0x3Fu) | 0x40u);
	block.src = address;
	block.length = 2u;
	v9958_io_stream_ctrl(&block);
	block.src = src;
	block.length = count;
	v9958_io_stream_data(&block);
}

/**
 * Wait previous VDP command, select R17 and stream 15 readable borrowed
 * command bytes R32..R46, starting operation with last byte. Caller fills all
 * fields/serializes shared engine; no ownership transfer, timeout or result.
 */
static void v9958_start_command(const uint8_t *cmd)
{
	struct v9958_block block;

	v9958_io_wait_command();
	v9958_io_reg(KOS_V9958_CMD_REGISTER_BASE, KOS_V9958_REG_R17);
	block.src = cmd;
	block.length = KOS_V9958_CMD_REGISTER_COUNT;
	v9958_io_stream_indirect(&block);
}

/**
 * Zero shared 15-byte command scratch before filling a command. Caller
 * serializes renderer; does not stop hardware or change IFF/mapping.
 */
static void v9958_cmd_reset(void)
{
	uint8_t *cmd = v9958_cmd;
	uint8_t n = KOS_V9958_CMD_REGISTER_COUNT;

	do {
		*cmd++ = 0x00u;
	} while (--n != 0u);
}

/**
 * Return 8-bit circular scanline row*8+scroll_origin. Caller provides logical
 * row; truncation is deliberate 256-line wrap, no validation/state change.
 */
static uint8_t v9958_row_vram_y(uint8_t row)
{
	return (uint8_t)((uint8_t)(row * V9958_CELL_HEIGHT) +
			 v9958_state.scroll_origin);
}

/**
 * Derive cursor SAT from singleton logical position/visibility/origin,
 * skipping write when cache matches. Hidden uses blank pattern and terminator
 * Y is adjusted; write VRAM before publishing cache. Caller serializes VDP/run
 * and valid geometry; no result or rollback.
 */
static void v9958_cursor_write_sat(void)
{
	uint8_t sat[V9958_SAT_ENTRY];
	uint8_t x = (uint8_t)(v9958_state.text_col * 3u);
	uint8_t y;

	if (v9958_state.cursor_visible != 0u) {
		y = (uint8_t)(v9958_row_vram_y(v9958_state.text_row) - 1u);
	} else {
		y = V9958_SPRITE_HIDDEN_Y;
	}
	if (v9958_state.cursor_sat_valid != 0u &&
	    v9958_state.cursor_sat_visible == v9958_state.cursor_visible &&
	    (v9958_state.cursor_visible == 0u ||
	     (v9958_state.cursor_sat_x == x &&
	      v9958_state.cursor_sat_y == y))) {
		return;
	}
	sat[0] = y == V9958_SAT_TERMINATOR ? (uint8_t)(y - 1u) : y;
	sat[1] = x;
	sat[2] = v9958_state.cursor_visible != 0u ?
		V9958_CURSOR_PATTERN : V9958_BLANK_PATTERN;
	sat[3] = 0x00u;
	v9958_write_vram(sat, V9958_CURSOR_SAT_ADDR, V9958_SAT_ENTRY);
	v9958_state.cursor_sat_valid = 1u;
	v9958_state.cursor_sat_visible = v9958_state.cursor_visible;
	v9958_state.cursor_sat_x = x;
	v9958_state.cursor_sat_y = y;
}

/**
 * Derive pointer SAT from origin/position/visibility; write only changed first
 * three bytes, adjusting terminator Y. Shared cache mutated before VRAM write,
 * hardware wait has no failure result. Caller serializes VDP; no external
 * pointer ownership.
 */
static void v9958_pointer_write_sat(void)
{
	uint8_t *sat = v9958_state.pointer_sat;
	uint8_t x = 0u;
	uint8_t y = V9958_SPRITE_HIDDEN_Y;
	uint8_t pattern = V9958_BLANK_PATTERN;

	if (v9958_state.pointer_visible != 0u) {
		x = v9958_state.pointer_x;
		y = (uint8_t)(v9958_state.pointer_y +
			      v9958_state.scroll_origin - 1u);
		if (y == V9958_SAT_TERMINATOR) {
			--y;
		}
		pattern = V9958_POINTER_PATTERN;
	}
	if (sat[0] == y && sat[1] == x && sat[2] == pattern) {
		return;
	}
	sat[0] = y;
	sat[1] = x;
	sat[2] = pattern;
	v9958_write_vram(sat, V9958_POINTER_SAT_ADDR, V9958_SAT_ENTRY);
}

/* --- display state ------------------------------------------------------ */

/**
 * Disable porch and clear origin, then paced WAIT-off/DRAM/stop-command writes
 * followed by display-off baseline and all selectors/scroll registers.
 * Serialized init/reset owns hardware; no result or validation. Palette/VRAM
 * and display enable occur only in later phases.
 */
static void v9958_init_g6(void)
{
	uint8_t i;

	v9958_porch_off();
	v9958_state.scroll_origin = 0u;

	v9958_io_reg_paced(KOS_V9958_R25_WAIT_OFF, KOS_V9958_REG_R25);
	v9958_io_reg_paced(KOS_V9958_R8_64K_DRAM, KOS_V9958_REG_R8);

	/*
	 * A warm boot may follow a program that left a command active.
	 */
	v9958_io_reg_paced(0x00u, KOS_V9958_REG_R46);

	for (i = 0u; i < 12u; ++i) {
		v9958_io_reg_paced(v9958_g6_registers[i], i);
	}

	/*
	 * Explicitly establish every selector/latch used by later helpers; R#26/R#27
	 * are horizontal-scroll state that survives a warm boot.
	 */
	v9958_io_reg_paced(0x00u, KOS_V9958_REG_R14);
	v9958_io_reg_paced(KOS_V9958_R15_STATUS2, KOS_V9958_REG_R15);
	v9958_io_reg_paced(0x00u, KOS_V9958_REG_R16);
	v9958_io_reg_paced(0x00u, KOS_V9958_REG_R17);
	v9958_io_reg_paced(0x00u, KOS_V9958_REG_R18);
	v9958_io_reg_paced(KOS_V9958_R23_TEXT_BASE, KOS_V9958_REG_R23);
	v9958_io_reg_paced(0x00u, KOS_V9958_REG_R26);
	v9958_io_reg_paced(0x00u, KOS_V9958_REG_R27);
}

/**
 * Enable R25 WTE with paced register write before re-enabling porch. Caller
 * has completed display-off baseline and owns latch shadow; preserves route
 * D0. No result/timeout.
 */
static void v9958_enable_hardware_wait(void)
{
	v9958_io_reg_paced(KOS_V9958_R25_WAIT_ON, KOS_V9958_REG_R25);
	v9958_porch_on();
}

/**
 * Program all 16 selected palette entries from immutable 32-byte table with
 * per-byte pacing after native WAIT enabled. Caller owns VDP/latch and
 * bring-up order; no validation, acknowledgment or rollback.
 */
static void v9958_init_palette(void)
{
	uint8_t i;

	for (i = 0u; i < 16u; ++i) {
		v9958_io_reg_paced(i, KOS_V9958_REG_R16);
		v9958_write_palette_byte(v9958_palette[(uint16_t)i * 2u]);
		v9958_io_bootstrap_delay();
		v9958_write_palette_byte(
			v9958_palette[(uint16_t)i * 2u + 1u]);
		v9958_io_bootstrap_delay();
	}
}

/**
 * Set circular origin 0/R23, build whole 256-line HMMV fill using current
 * attribute background, start/wait completion. Serialized renderer owns
 * scratch/engine; no result/timeout or cursor reset here.
 */
static void v9958_clear_screen(void)
{
	uint8_t i;

	v9958_state.scroll_origin = 0u;
	v9958_io_reg(KOS_V9958_R23_TEXT_BASE, KOS_V9958_REG_R23);
	for (i = 0u; i < KOS_V9958_CMD_REGISTER_COUNT; ++i) {
		v9958_cmd[i] = 0x00u;
	}
	v9958_cmd[V9958_CMD_NX_LO] = V9958_CLEAR_WIDTH_LO;
	v9958_cmd[V9958_CMD_NX_HI] = V9958_CLEAR_WIDTH_HI;
	v9958_cmd[V9958_CMD_NY_LO] = V9958_CLEAR_HEIGHT_LO;
	v9958_cmd[V9958_CMD_NY_HI] = V9958_CLEAR_HEIGHT_HI;
	v9958_cmd[V9958_CMD_COLOR] =
		(v9958_state.current_attr & 0x01u) != 0u ?
		V9958_FILL_COLOR_REVERSE : V9958_CLEAR_COLOR;
	v9958_cmd[V9958_CMD_CODE] = V9958_CMD_HMMV;
	v9958_start_command(v9958_cmd);
	v9958_io_wait_command();
}

/**
 * Upload immutable sprite patterns/colors, invalidate software cursor/pointer
 * SAT cache, write cursor/terminator/pointer entries from current state.
 * Caller owns valid VDP setup and singleton renderer; no error result or
 * allocation.
 */
static void v9958_cursor_init(void)
{
	v9958_write_vram(v9958_sprite_patterns, V9958_CURSOR_PATTERN_ADDR,
			 V9958_SPRITE_PATTERNS * 8u);
	v9958_write_vram(v9958_sprite_colors, V9958_CURSOR_COLOR_ADDR,
			 V9958_SPRITE_COLORS);
	/*
	 * A display reset rewrites VRAM, so the software caches cannot prove that the
	 * SAT still contains its last remembered value. The pointer's unknown mark is
	 * the terminator, which slot 2 takes.
	 */
	v9958_state.cursor_sat_valid = 0u;
	v9958_cursor_write_sat();
	v9958_state.pointer_sat[0] = V9958_SAT_TERMINATOR;
	v9958_write_vram(v9958_state.pointer_sat, V9958_SAT_END_ADDR, 1u);
	v9958_pointer_write_sat();
}

/**
 * Reinitialize complete display in strict order: paced baseline with display
 * off, enable hardware WAIT/porch, palette, bitmap, sprites, command
 * completion, display on. Preserve route shadow. Return V9958_OK
 * unconditionally; hardware wait can block and no active failure detection
 * exists. Serialized reset/boot owns peripheral state.
 */
static int v9958_init_display(void)
{
	v9958_init_g6();
	v9958_enable_hardware_wait();
	v9958_init_palette();
	v9958_clear_screen();
	v9958_cursor_init();
	v9958_io_wait_command(); /* present */
	v9958_io_reg(KOS_V9958_R1_DISPLAY_ON, KOS_V9958_REG_R1);
	return V9958_OK;
}

/* ======================================================================
 * Output-only 85x26 text terminal (ported reference renderer)
 * ======================================================================
 *
 * The byte stream arrives exclusively through the terminal entries.  The
 * print run is drawn by direct VRAM writes (v9958_out_flush: the font
 * pages expanded through the current SGR attribute's colour pair),
 * erases are HMMV fills in the current background, scrolling advances the
 * circular R#23 origin by one 8-line cell and repaints only the fixed
 * margin and the newly exposed bottom row, and the sprite SAT tracks the
 * logical cursor.  Print runs batch up to 64 glyphs; every control
 * operation, cursor update and blocking point flushes them first, so
 * ordinary strings stay efficient and are never lost behind a later
 * operation.  Unknown or partial sequences are consumed and recovered
 * exactly like the reference; every coordinate is clamped, and every
 * fill is split at the end of the circular bitmap, so no parser input can
 * write outside the terminal state or the page-zero bitmap.
 */

/**
 * Return packed HMMV background color selected by current reverse bit. Pure
 * read of singleton attribute; no port access.
 */
static uint8_t v9958_fill_color(void)
{
	return (v9958_state.current_attr & 0x01u) != 0u ?
		V9958_FILL_COLOR_REVERSE : V9958_CLEAR_COLOR;
}

/*
 * Defined below; used by the parser's reset paths.
 */
static void v9958_term_set_defaults(void);
static void v9958_put_printable(uint8_t ch);

/**
 * Fill caller-validated col/row/width/height cell rectangle using current
 * attribute. Build command and split at circular physical 256-line boundary;
 * no geometry validation or result. Serialized scratch/engine, hardware waits
 * may block; caller flushes pending run first.
 */
static void v9958_fill_cells(uint8_t col, uint8_t row, uint8_t width,
			     uint8_t height)
{
	uint16_t dx = (uint16_t)col * V9958_CELL_WIDTH;
	uint16_t nx = (uint16_t)width * V9958_CELL_WIDTH;
	uint8_t ny = (uint8_t)(height * V9958_CELL_HEIGHT);
	uint8_t dy = v9958_row_vram_y(row);

	v9958_cmd_reset();
	v9958_cmd[V9958_CMD_DX_LO] = (uint8_t)(dx & 0xFFu);
	v9958_cmd[V9958_CMD_DX_HI] = (uint8_t)(dx >> 8);
	v9958_cmd[V9958_CMD_DY_LO] = dy;
	v9958_cmd[V9958_CMD_NX_LO] = (uint8_t)(nx & 0xFFu);
	v9958_cmd[V9958_CMD_NX_HI] = (uint8_t)(nx >> 8);
	v9958_cmd[V9958_CMD_NY_LO] = ny;
	v9958_cmd[V9958_CMD_COLOR] = v9958_fill_color();
	v9958_cmd[V9958_CMD_CODE] = V9958_CMD_HMMV;

	if ((uint8_t)(dy + ny) < dy) {
		uint8_t wrapped = (uint8_t)(dy + ny);

		v9958_cmd[V9958_CMD_NY_LO] = (uint8_t)(0u - dy);
		v9958_start_command(v9958_cmd);
		if (wrapped == 0u) {
			return;
		}
		v9958_cmd[V9958_CMD_DY_LO] = 0x00u;
		v9958_cmd[V9958_CMD_NY_LO] = wrapped;
	}
	v9958_start_command(v9958_cmd);
}

/**
 * Copy count full rows in caller-selected bottom-up/top-down order for
 * overlap. Count 0 no-op; caller validates source/destination spans and
 * direction. Build/start HMMM per row with circular origin, no
 * rollback/status; shared engine serialized.
 */
static void v9958_copy_rows(uint8_t src_row, uint8_t dst_row,
			    uint8_t count, uint8_t bottom_up)
{
	if (count == 0u) {
		return;
	}
	if (bottom_up != 0u) {
		src_row = (uint8_t)(src_row + count - 1u);
		dst_row = (uint8_t)(dst_row + count - 1u);
	}
	while (count != 0u) {
		v9958_cmd_reset();
		v9958_cmd[V9958_CMD_SY_LO] = v9958_row_vram_y(src_row);
		v9958_cmd[V9958_CMD_DY_LO] = v9958_row_vram_y(dst_row);
		v9958_cmd[V9958_CMD_NX_LO] =
			(uint8_t)(V9958_PIXEL_WIDTH & 0xFFu);
		v9958_cmd[V9958_CMD_NX_HI] =
			(uint8_t)(V9958_PIXEL_WIDTH >> 8);
		v9958_cmd[V9958_CMD_NY_LO] = V9958_CELL_HEIGHT;
		v9958_cmd[V9958_CMD_CODE] = V9958_CMD_HMMM;
		v9958_start_command(v9958_cmd);
		if (bottom_up != 0u) {
			--src_row;
			--dst_row;
		} else {
			++src_row;
			++dst_row;
		}
		--count;
	}
}

/* --- print run ------------------------------------------------------- */

/*
 * The pending run is rendered by v9958_out_flush (v9958_io.asm): direct VRAM
 * writes through the expansion pages, the run only spanning one text row
 * (appending at the right margin flushes first, see v9958_put_printable).
 */

/**
 * Flush pending glyph run, update cursor/pointer SAT then wait command engine.
 * Serialized renderer owns VDP and mapped-font span; no failure result or
 * timeout, terminal state stays owned.
 */
static void v9958_term_sync(void)
{
	v9958_out_flush();
	v9958_cursor_write_sat();
	v9958_pointer_write_sat();
	v9958_io_wait_command();
}

/* --- absolute render transactions ----------------------------------- */

/**
 * Feed len borrowed bytes as printable glyphs for a validated render TEXT
 * record. Geometry/state set by second-pass caller; byte values are literal
 * glyph indices, no escape parsing. No error result; run buffer may flush to
 * VRAM.
 */
void v9958_render_text_data(const uint8_t *buf, uint16_t len)
{
	while (len-- != 0u) {
		v9958_put_printable(*buf++);
	}
}

/**
 * Flush text then invert count cells at validated x/y by LMMV EOR, splitting
 * at circular bitmap boundary. Caller bounds nonzero count/geometry; uses
 * shared command scratch and current origin. No error result, rollback or
 * terminal attribute mutation.
 */
void v9958_render_invert(uint8_t x, uint8_t y, uint8_t count)
{
	uint16_t dx = (uint16_t)x * V9958_CELL_WIDTH;
	uint16_t nx = (uint16_t)count * V9958_CELL_WIDTH;
	uint8_t dy = v9958_row_vram_y(y);
	uint8_t ny = V9958_CELL_HEIGHT;

	v9958_out_flush();
	v9958_cmd_reset();
	v9958_cmd[V9958_CMD_DX_LO] = (uint8_t)(dx & 0xFFu);
	v9958_cmd[V9958_CMD_DX_HI] = (uint8_t)(dx >> 8);
	v9958_cmd[V9958_CMD_DY_LO] = dy;
	v9958_cmd[V9958_CMD_NX_LO] = (uint8_t)(nx & 0xFFu);
	v9958_cmd[V9958_CMD_NX_HI] = (uint8_t)(nx >> 8);
	v9958_cmd[V9958_CMD_NY_LO] = ny;
	v9958_cmd[V9958_CMD_COLOR] = V9958_INVERT_COLOR;
	v9958_cmd[V9958_CMD_CODE] = V9958_CMD_LMMV_EOR;

	if ((uint8_t)(dy + ny) < dy) {
		uint8_t wrapped = (uint8_t)(dy + ny);

		v9958_cmd[V9958_CMD_NY_LO] = (uint8_t)(0u - dy);
		v9958_start_command(v9958_cmd);
		if (wrapped == 0u) {
			return;
		}
		v9958_cmd[V9958_CMD_DY_LO] = 0u;
		v9958_cmd[V9958_CMD_NY_LO] = wrapped;
	}
	v9958_start_command(v9958_cmd);
}

/**
 * Scroll validated full-width region top/height by one cell in direction with
 * attr background. Flush, adjust circular origin, preserve fixed outside rows
 * before clearing margin, then program R23/update pointer. Caller validates
 * bounds/direction and serializes shared command state; no rollback/error
 * result.
 *
 * Implementation walkthrough:
 * 1. Flush glyphs before changing circular origin.
 * 2. Preserve rows outside scroll region in overlap-safe direction.
 * 3. Clear exposed row with requested background then restore rendition.
 * 4. Clear margin only after preserving fixed rows, then commit R23 and
 * pointer SAT.
 */
void v9958_render_scroll(uint8_t top, uint8_t height, uint8_t direction,
			 uint8_t attr)
{
	uint8_t bottom = (uint8_t)(top + height - 1u);
	uint8_t below = (uint8_t)(V9958_ROWS - bottom - 1u);
	uint8_t saved_attr = v9958_state.current_attr;
	uint8_t origin;

	/*
	 * Phase 1 — Flush glyphs before changing circular origin.
	 */
	v9958_out_flush();
	if (direction == KCONSOLE_SCROLL_UP)
		origin = (uint8_t)(v9958_state.scroll_origin + V9958_CELL_HEIGHT);
	else
		origin = (uint8_t)(v9958_state.scroll_origin - V9958_CELL_HEIGHT);
	v9958_state.scroll_origin = origin;

	/*
	 * Phase 2 — Preserve rows outside scroll region in overlap-safe direction.
	 */
	if (direction == KCONSOLE_SCROLL_UP) {
		if (top != 0u) v9958_copy_rows(0xffu, 0u, top, 1u);
		if (below != 0u)
			v9958_copy_rows(bottom, (uint8_t)(bottom + 1u),
					 below, 1u);
	} else {
		if (top != 0u) v9958_copy_rows(1u, 0u, top, 0u);
		if (below != 0u)
			v9958_copy_rows((uint8_t)(bottom + 2u),
					 (uint8_t)(bottom + 1u), below, 0u);
	}
	/*
	 * Phase 3 — Clear exposed row with requested background then restore
	 * rendition.
	 */
	v9958_state.current_attr = attr;
	v9958_fill_cells(0u,
		direction == KCONSOLE_SCROLL_UP ? bottom : top,
		V9958_COLUMNS, 1u);
	v9958_state.current_attr = saved_attr;

	/*
	 * R#23 exposes four scanlines before logical row zero. Clear that margin only
	 * after restoring fixed rows: on an upward move the new margin overlaps the
	 * lower half of old logical row zero, which is the source used to preserve a
	 * menu row.
	 */
	/*
	 * Phase 4 — Clear margin only after preserving fixed rows, then commit R23
	 * and pointer SAT.
	 */
	v9958_cmd_reset();
	v9958_cmd[V9958_CMD_DY_LO] =
		(uint8_t)(origin - V9958_DISPLAY_OFFSET);
	v9958_cmd[V9958_CMD_NX_LO] = V9958_CLEAR_WIDTH_LO;
	v9958_cmd[V9958_CMD_NX_HI] = V9958_CLEAR_WIDTH_HI;
	v9958_cmd[V9958_CMD_NY_LO] = V9958_DISPLAY_OFFSET;
	v9958_cmd[V9958_CMD_COLOR] = V9958_CLEAR_COLOR;
	v9958_cmd[V9958_CMD_CODE] = V9958_CMD_HMMV;
	v9958_start_command(v9958_cmd);
	v9958_io_wait_command();
	v9958_io_reg((uint8_t)(origin - V9958_DISPLAY_OFFSET),
		     KOS_V9958_REG_R23);
	v9958_pointer_write_sat();
}

/**
 * Synchronize pending output/cursor before clearing render_active. Called by
 * private-stack wrapper on success or error; does not undo partial
 * terminal/VRAM updates.
 */
void v9958_render_finish_worker(void)
{
	v9958_term_sync();
	v9958_state.render_active = 0u;
}

/* --- terminal cursor and text actions -------------------------------- */

/**
 * Advance circular origin one 8-line cell, clear margin/bottom row, wait then
 * commit R23. Caller flushes run and serializes VDP; no vertical-retrace wait,
 * rollback/status or cursor update here.
 */
static void v9958_scroll_up(void)
{
	uint8_t origin =
		(uint8_t)(v9958_state.scroll_origin + V9958_CELL_HEIGHT);

	v9958_state.scroll_origin = origin;

	v9958_cmd_reset();
	v9958_cmd[V9958_CMD_DY_LO] =
		(uint8_t)(origin - V9958_DISPLAY_OFFSET);
	v9958_cmd[V9958_CMD_NX_LO] = V9958_CLEAR_WIDTH_LO;
	v9958_cmd[V9958_CMD_NX_HI] = V9958_CLEAR_WIDTH_HI;
	v9958_cmd[V9958_CMD_NY_LO] = V9958_DISPLAY_OFFSET;
	v9958_cmd[V9958_CMD_COLOR] = V9958_CLEAR_COLOR;
	v9958_cmd[V9958_CMD_CODE] = V9958_CMD_HMMV;
	v9958_start_command(v9958_cmd);

	v9958_fill_cells(0u, V9958_SCROLL_BOTTOM, V9958_COLUMNS, 1u);
	v9958_io_wait_command();

	v9958_io_reg((uint8_t)(origin - V9958_DISPLAY_OFFSET),
		     KOS_V9958_REG_R23);
}

/**
 * Flush, scroll circular bitmap, set cursor column 0/bottom row then
 * synchronize. Serialized singleton renderer, no status or retained caller
 * pointer.
 */
static void v9958_text_scroll_up(void)
{
	v9958_out_flush();
	v9958_scroll_up();
	v9958_state.text_col = 0u;
	v9958_state.text_row = V9958_SCROLL_BOTTOM;
	v9958_term_sync();
}

/**
 * Advance one column; right margin wraps/advances row or scrolls when
 * auto_wrap enabled, otherwise clamps last column. Caller serializes valid
 * terminal coordinates/run ordering; no error result.
 */
static void v9958_advance_cursor(void)
{
	if ((uint8_t)(v9958_state.text_col + 1u) < V9958_COLUMNS) {
		v9958_state.text_col =
			(uint8_t)(v9958_state.text_col + 1u);
		return;
	}
	if (v9958_state.auto_wrap != 0u) {
		v9958_state.text_col = 0u;
		if ((uint8_t)(v9958_state.text_row + 1u) < V9958_ROWS) {
			v9958_state.text_row =
				(uint8_t)(v9958_state.text_row + 1u);
		} else {
			v9958_text_scroll_up();
		}
	} else {
		v9958_state.text_col = V9958_COLUMNS - 1u;
	}
}

/**
 * Flush pending run before column 0/row advance; bottom scrolls. Caller
 * serializes renderer; no error result, parser state not changed.
 */
static void v9958_newline(void)
{
	v9958_out_flush();
	v9958_state.text_col = 0u;
	if ((uint8_t)(v9958_state.text_row + 1u) < V9958_ROWS) {
		v9958_state.text_row =
			(uint8_t)(v9958_state.text_row + 1u);
	} else {
		v9958_text_scroll_up();
	}
}

/**
 * Append glyph ch to singleton same-row run, flushing at
 * capacity/attribute/row edge and advancing cursor. Render transaction
 * suppresses normal right-margin wrap synchronization. Caller initializes run
 * pointer and serializes renderer; no validation/error result.
 */
static void v9958_put_printable(uint8_t ch)
{
	uint8_t *run = v9958_run_ptr;

	if (v9958_state.out_run_count == V9958_OUT_RUN_SIZE) {
		if (v9958_state.render_active != 0u) {
			v9958_out_flush();
		} else {
			v9958_term_sync();
		}
	}
	if (v9958_state.out_run_count == 0u) {
		v9958_state.out_run_col = v9958_state.text_col;
		v9958_state.out_run_row = v9958_state.text_row;
	}
	run[v9958_state.out_run_count] = ch;
	v9958_state.out_run_count =
		(uint8_t)(v9958_state.out_run_count + 1u);

	if (v9958_state.text_col == (V9958_COLUMNS - 1u)) {
		v9958_out_flush();
		if (v9958_state.render_active == 0u) {
			v9958_advance_cursor();
			v9958_term_sync();
		}
	} else {
		v9958_advance_cursor();
	}
}

/**
 * Set terminal column 0 and synchronize pending output/cursor; row unchanged.
 * Serialized terminal state, no error result.
 */
static void v9958_term_cr(void)
{
	v9958_state.text_col = 0u;
	v9958_term_sync();
}

/**
 * Advance/scroll one row while retaining current column, then synchronize
 * cursor. Pending output/VRAM side effects are immediate.
 */
static void v9958_term_lf(void)
{
	uint8_t col = v9958_state.text_col;

	v9958_newline();
	v9958_state.text_col = col;
	v9958_term_sync();
}

/**
 * Move column 0, newline/scroll and synchronize cursor. Serialized terminal
 * renderer state only.
 */
static void v9958_term_nel(void)
{
	v9958_state.text_col = 0u;
	v9958_newline();
	v9958_term_sync();
}

/**
 * Move up one row if not at top and synchronize; top is a no-op with no
 * reverse scrolling. No column change.
 */
static void v9958_term_ri(void)
{
	if (v9958_state.text_row == 0u) {
		return;
	}
	v9958_state.text_row = (uint8_t)(v9958_state.text_row - 1u);
	v9958_term_sync();
}

/**
 * If column>0, move left one and synchronize; at column 0 no-op. Does not
 * erase glyphs or cross rows.
 */
static void v9958_term_bs(void)
{
	if (v9958_state.text_col == 0u) {
		return;
	}
	v9958_state.text_col = (uint8_t)(v9958_state.text_col - 1u);
	v9958_term_sync();
}

/**
 * Advance at least one cell to next 8-column tab stop via wrapping cursor
 * helper, then sync. Can scroll at margin/bottom; no spaces are written and no
 * result.
 */
static void v9958_term_tab(void)
{
	do {
		v9958_advance_cursor();
	} while ((v9958_state.text_col & 0x07u) != 0u);
	v9958_term_sync();
}

/**
 * Move up one row if not at top and synchronize; top is a no-op with no
 * reverse scrolling. No column change.
 */
static void v9958_term_cursor_up(void)
{
	if (v9958_state.text_row == 0u) {
		return;
	}
	v9958_state.text_row = (uint8_t)(v9958_state.text_row - 1u);
	v9958_term_sync();
}

/**
 * Move down one row clamped to bottom and synchronize; does not scroll beyond
 * bottom.
 */
static void v9958_term_cursor_down(void)
{
	if (v9958_state.text_row >= (V9958_ROWS - 1u)) {
		return;
	}
	v9958_state.text_row = (uint8_t)(v9958_state.text_row + 1u);
	v9958_term_sync();
}

/**
 * Move left one column clamped at 0 and synchronize; no cross-row motion.
 */
static void v9958_term_cursor_left(void)
{
	if (v9958_state.text_col == 0u) {
		return;
	}
	v9958_state.text_col = (uint8_t)(v9958_state.text_col - 1u);
	v9958_term_sync();
}

/**
 * Move right one column clamped at last and synchronize; no wrapping.
 */
static void v9958_term_cursor_right(void)
{
	if (v9958_state.text_col >= (V9958_COLUMNS - 1u)) {
		return;
	}
	v9958_state.text_col = (uint8_t)(v9958_state.text_col + 1u);
	v9958_term_sync();
}

/**
 * Flush pending text then fill from current column through end of row using
 * current background. Position unchanged; caller owns valid singleton
 * geometry, no result.
 */
static void v9958_clear_to_eol(void)
{
	v9958_out_flush();
	v9958_fill_cells(v9958_state.text_col, v9958_state.text_row,
			 (uint8_t)(V9958_COLUMNS - v9958_state.text_col), 1u);
}

/**
 * Save column, clear current row from column 0, restore column. Cursor sync is
 * caller-owned; VRAM clear uses current background attribute.
 */
static void v9958_clear_line(void)
{
	uint8_t col = v9958_state.text_col;

	v9958_state.text_col = 0u;
	v9958_clear_to_eol();
	v9958_state.text_col = col;
}

/**
 * Flush pending text then fill current row columns 0..cursor inclusive using
 * current background; position unchanged.
 */
static void v9958_clear_from_sol_to_cursor(void)
{
	v9958_out_flush();
	v9958_fill_cells(0u, v9958_state.text_row,
			 (uint8_t)(v9958_state.text_col + 1u), 1u);
}

/**
 * Clear cursor through remaining rows, using temporary cursor coordinates then
 * restore original and sync. Pending glyphs flushed before erase; no
 * result/rollback, shared terminal state serialized.
 */
static void v9958_ed_to_eos(void)
{
	uint8_t col = v9958_state.text_col;
	uint8_t row = v9958_state.text_row;
	uint8_t scan = (uint8_t)(row + 1u);

	v9958_clear_to_eol();
	while (scan < V9958_ROWS) {
		v9958_state.text_row = scan;
		v9958_state.text_col = 0u;
		v9958_clear_to_eol();
		++scan;
	}
	v9958_state.text_col = col;
	v9958_state.text_row = row;
	v9958_term_sync();
}

/**
 * Clear earlier rows plus current row through cursor inclusive, restore
 * row/column then sync. Current background applies; no result/rollback and
 * renderer serialized.
 */
static void v9958_ed_from_start(void)
{
	uint8_t col = v9958_state.text_col;
	uint8_t row = v9958_state.text_row;
	uint8_t scan;

	for (scan = 0u; scan < row; ++scan) {
		v9958_state.text_row = scan;
		v9958_state.text_col = 0u;
		v9958_clear_line();
	}
	v9958_state.text_row = row;
	v9958_state.text_col = col;
	v9958_clear_from_sol_to_cursor();
	v9958_term_sync();
}

/**
 * Flush text, clear bitmap/origin then home cursor and sync. Current rendition
 * preserved, no parser defaults reset or status.
 */
static void v9958_clear_screen_runtime(void)
{
	v9958_out_flush();
	v9958_clear_screen();
	v9958_state.text_col = 0u;
	v9958_state.text_row = 0u;
	v9958_term_sync();
}

/**
 * With n bounded to remaining rows, copy lower rows bottom-up then clear
 * inserted rows. Caller flushes text/serializes engine; cursor unchanged, no
 * validation/result/rollback.
 */
static void v9958_insert_lines(uint8_t n)
{
	uint8_t row = v9958_state.text_row;
	uint8_t shift = (uint8_t)(V9958_ROWS - row - n);

	if (shift != 0u) {
		v9958_copy_rows(row, (uint8_t)(row + n), shift, 1u);
	}
	v9958_fill_cells(0u, row, V9958_COLUMNS, n);
}

/**
 * Delete n rows at current cursor by upward VRAM copy then clear bottom n.
 * Caller bounds n to remaining rows and flushes pending text; position
 * unchanged, no rollback.
 */
static void v9958_delete_lines(uint8_t n)
{
	uint8_t row = v9958_state.text_row;
	uint8_t shift = (uint8_t)(V9958_ROWS - row - n);

	if (shift != 0u) {
		v9958_copy_rows((uint8_t)(row + n), row, shift, 0u);
	}
	v9958_fill_cells(0u, (uint8_t)(V9958_ROWS - n), V9958_COLUMNS, n);
}

/**
 * Return first CSI parameter or 1 when absent/zero; second/parser state
 * unchanged.
 */
static uint8_t v9958_param0_default1(void)
{
	if (v9958_state.csi_param_count == 0u ||
	    v9958_state.csi_param0 == 0u) {
		return 1u;
	}
	return v9958_state.csi_param0;
}

/**
 * Return second CSI parameter or 1 when absent/zero; parser state unchanged.
 */
static uint8_t v9958_param1_default1(void)
{
	if (v9958_state.csi_param_count < 2u ||
	    v9958_state.csi_param1 == 0u) {
		return 1u;
	}
	return v9958_state.csi_param1;
}

/**
 * Store accumulated 8-bit CSI value into first/second slot, increment count up
 * to 2 and clear accumulator. Extra values are discarded; no syntax error is
 * returned.
 */
static void v9958_store_param(void)
{
	if (v9958_state.csi_param_count >= 2u) {
		v9958_state.csi_accum = 0u; /* extra params are dropped */
		return;
	}
	if (v9958_state.csi_param_count == 0u) {
		v9958_state.csi_param0 = v9958_state.csi_accum;
	} else {
		v9958_state.csi_param1 = v9958_state.csi_accum;
	}
	v9958_state.csi_param_count =
		(uint8_t)(v9958_state.csi_param_count + 1u);
	v9958_state.csi_accum = 0u;
}

/**
 * Apply n clamped one-cell up moves through terminal cursor helper. n0 does
 * nothing; each move synchronizes and no ownership changes.
 */
static void v9958_ansi_cursor_up_n(uint8_t n)
{
	while (n != 0u) {
		v9958_term_cursor_up();
		--n;
	}
}

/**
 * Apply n clamped one-cell down moves through terminal cursor helper. n0 does
 * nothing; each move synchronizes and no ownership changes.
 */
static void v9958_ansi_cursor_down_n(uint8_t n)
{
	while (n != 0u) {
		v9958_term_cursor_down();
		--n;
	}
}

/**
 * Apply n clamped one-cell left moves through terminal cursor helper. n0 does
 * nothing; each move synchronizes and no ownership changes.
 */
static void v9958_ansi_cursor_left_n(uint8_t n)
{
	while (n != 0u) {
		v9958_term_cursor_left();
		--n;
	}
}

/**
 * Apply n clamped one-cell right moves through terminal cursor helper. n0 does
 * nothing; each move synchronizes and no ownership changes.
 */
static void v9958_ansi_cursor_right_n(uint8_t n)
{
	while (n != 0u) {
		v9958_term_cursor_right();
		--n;
	}
}

/**
 * Set column from first CSI parameter (1-based default 1), clamp last column
 * and sync. No row change or error result.
 */
static void v9958_ansi_cha(void)
{
	uint8_t col = (uint8_t)(v9958_param0_default1() - 1u);

	if (col >= V9958_COLUMNS) {
		col = V9958_COLUMNS - 1u;
	}
	v9958_state.text_col = col;
	v9958_term_sync();
}

/**
 * Set row from first CSI parameter (1-based default 1), clamp bottom and sync.
 * No column change or error result.
 */
static void v9958_ansi_vpa(void)
{
	uint8_t row = (uint8_t)(v9958_param0_default1() - 1u);

	if (row >= V9958_ROWS) {
		row = V9958_ROWS - 1u;
	}
	v9958_state.text_row = row;
	v9958_term_sync();
}

/**
 * Set row/column from first/second CSI parameters (1-based defaults 1), clamp
 * each to grid then sync. No validation error or allocation.
 */
static void v9958_ansi_cup(void)
{
	uint8_t row = (uint8_t)(v9958_param0_default1() - 1u);
	uint8_t col;

	if (row >= V9958_ROWS) {
		row = V9958_ROWS - 1u;
	}
	v9958_state.text_row = row;

	col = (uint8_t)(v9958_param1_default1() - 1u);
	if (col >= V9958_COLUMNS) {
		col = V9958_COLUMNS - 1u;
	}
	v9958_state.text_col = col;
	v9958_term_sync();
}

/**
 * Decode CSI J0/1/2 into cursor-to-end/start-to-cursor/full-screen erase;
 * unsupported other values no-op. Current attribute background used, no error
 * channel.
 */
static void v9958_ansi_ed(void)
{
	if (v9958_state.csi_param_count == 0u ||
	    v9958_state.csi_param0 == 0u) {
		v9958_ed_to_eos();
		return;
	}
	if (v9958_state.csi_param0 == 1u) {
		v9958_ed_from_start();
		return;
	}
	if (v9958_state.csi_param0 == 2u) {
		v9958_clear_screen_runtime();
	}
}

/**
 * Decode CSI K0 to cursor-to-end,1 to start-through-cursor; every other value
 * clears whole row. Caller owns parser parameters; no error result.
 */
static void v9958_ansi_el(void)
{
	if (v9958_state.csi_param_count == 0u ||
	    v9958_state.csi_param0 == 0u) {
		v9958_clear_to_eol();
		return;
	}
	if (v9958_state.csi_param0 == 1u) {
		v9958_clear_from_sol_to_cursor();
		return;
	}
	v9958_clear_line();
}

/**
 * Default CSI count 1, clamp to row remainder, flush then fill cells at cursor
 * using current background. Position unchanged; no error result.
 */
static void v9958_ansi_ech(void)
{
	uint8_t n = v9958_param0_default1();
	uint8_t avail =
		(uint8_t)(V9958_COLUMNS - v9958_state.text_col);

	if (avail == 0u) {
		return;
	}
	if (n > avail) {
		n = avail;
	}
	v9958_out_flush();
	v9958_fill_cells(v9958_state.text_col, v9958_state.text_row, n, 1u);
}

/**
 * Apply SGR 0/7/27 to current reverse-video bit; ignore every other param.
 * Caller flushes old-attribute text before changing state.
 */
static void v9958_sgr_apply(uint8_t param)
{
	if (param == 0u) {
		v9958_state.current_attr = 0u;
	} else if (param == 7u) {
		v9958_state.current_attr = 1u;
	} else if (param == 27u) {
		v9958_state.current_attr = 0u;
	}
}

/**
 * Flush pending run before applying up to two stored SGR parameters. No
 * parameters resets attribute; unsupported values ignored, no error result.
 */
static void v9958_ansi_sgr(void)
{
	v9958_out_flush();
	if (v9958_state.csi_param_count == 0u) {
		v9958_state.current_attr = 0u;
		return;
	}
	v9958_sgr_apply(v9958_state.csi_param0);
	if (v9958_state.csi_param_count >= 2u) {
		v9958_sgr_apply(v9958_state.csi_param1);
	}
}

/**
 * Copy current row/column/attribute into single saved terminal slot. No
 * nesting, allocation or VRAM update.
 */
static void v9958_ansi_save_cursor(void)
{
	v9958_state.saved_col = v9958_state.text_col;
	v9958_state.saved_row = v9958_state.text_row;
	v9958_state.saved_attr = v9958_state.current_attr;
}

/**
 * Restore saved row/column/attribute then synchronize output/cursor. Saved
 * values come from defaults or save helper, no bounds revalidation.
 */
static void v9958_ansi_restore_cursor(void)
{
	v9958_state.text_col = v9958_state.saved_col;
	v9958_state.text_row = v9958_state.saved_row;
	v9958_state.current_attr = v9958_state.saved_attr;
	v9958_term_sync();
}

/**
 * For private CSI, mode 7 enables autowrap;25 flushes then shows cursor/SAT;
 * other/absent mode ignored. Serialized parser/VDP state, no error result.
 */
static void v9958_ansi_decset(void)
{
	if (v9958_state.csi_param_count == 0u) {
		return;
	}
	if (v9958_state.csi_param0 == 7u) {
		v9958_state.auto_wrap = 1u;
		return;
	}
	if (v9958_state.csi_param0 == 25u) {
		v9958_out_flush();
		v9958_state.cursor_visible = 1u;
		v9958_cursor_write_sat();
	}
}

/**
 * For private CSI, mode 7 disables autowrap;25 flushes then hides cursor/SAT;
 * other/absent mode ignored. Serialized parser/VDP state, no error result.
 */
static void v9958_ansi_decrst(void)
{
	if (v9958_state.csi_param_count == 0u) {
		return;
	}
	if (v9958_state.csi_param0 == 7u) {
		v9958_state.auto_wrap = 0u;
		return;
	}
	if (v9958_state.csi_param0 == 25u) {
		v9958_out_flush();
		v9958_state.cursor_visible = 0u;
		v9958_cursor_write_sat();
	}
}

/**
 * Default CSI count 1 and clamp to remaining rows, flush then insert rows.
 * Caller owns validated current cursor/terminal state; no result or rollback.
 */
static void v9958_ansi_insert_lines(void)
{
	uint8_t n = v9958_param0_default1();
	uint8_t avail = (uint8_t)(V9958_ROWS - v9958_state.text_row);

	if (n > avail) {
		n = avail;
	}
	v9958_out_flush();
	v9958_insert_lines(n);
}

/**
 * Default CSI count to 1, clamp to remaining rows, flush pending run then
 * delete lines. Cursor position remains; no error result.
 */
static void v9958_ansi_delete_lines(void)
{
	uint8_t n = v9958_param0_default1();
	uint8_t avail = (uint8_t)(V9958_ROWS - v9958_state.text_row);

	if (n > avail) {
		n = avail;
	}
	v9958_out_flush();
	v9958_delete_lines(n);
}

/**
 * Execute final CSI command using at-most-two stored 8-bit parameters. Private
 * h/l handled separately; other private/unknown finals consumed. Operations
 * may flush/move/erase VRAM or mutate parser state; no reply/error channel,
 * singleton renderer serialized.
 *
 * Implementation walkthrough:
 * 1. Decode private DEC modes first; unsupported private finals are consumed.
 * 2. Apply supported terminal state/VRAM command with bounded stored
 * parameters.
 * 3. Consume unsupported final without inventing a reply or error channel.
 */
static void v9958_dispatch_csi(uint8_t command)
{
	/*
	 * Phase 1 — Decode private DEC modes first; unsupported private finals are
	 * consumed.
	 */
	if (v9958_state.csi_private != 0u) {
		if (command == 'h') {
			v9958_ansi_decset();
		} else if (command == 'l') {
			v9958_ansi_decrst();
		}
		return; /* unsupported DEC private: consumed */
	}

	/*
	 * Phase 2 — Apply supported terminal state/VRAM command with bounded stored
	 * parameters.
	 */
	switch (command) {
	case 'G':
		v9958_ansi_cha();
		break;
	case 'A':
		v9958_ansi_cursor_up_n(v9958_param0_default1());
		break;
	case 'B':
		v9958_ansi_cursor_down_n(v9958_param0_default1());
		break;
	case 'C':
		v9958_ansi_cursor_right_n(v9958_param0_default1());
		break;
	case 'D':
		v9958_ansi_cursor_left_n(v9958_param0_default1());
		break;
	case 'H':
	case 'f':
		v9958_ansi_cup();
		break;
	case 'd':
		v9958_ansi_vpa();
		break;
	case 'J':
		v9958_ansi_ed();
		break;
	case 'K':
		v9958_ansi_el();
		break;
	case 'X':
		v9958_ansi_ech();
		break;
	case 'm':
		v9958_ansi_sgr();
		break;
	case 's':
		v9958_ansi_save_cursor();
		break;
	case 'u':
		v9958_ansi_restore_cursor();
		break;
	case 'L':
		v9958_ansi_insert_lines();
		break;
	case 'M':
		v9958_ansi_delete_lines();
		break;
	/*
	 * Phase 3 — Consume unsupported final without inventing a reply or error
	 * channel.
	 */
	default:
		/*
		 * 'c', 'n' (device attributes/status) and every unknown final byte: consumed
		 * safely.
		 */
		break;
	}
}

/**
 * Accumulate decimal bytes modulo 256, accept initial private marker and up to
 * two semicolon-separated values. On final byte store parameter, reset
 * parser/ESC state before dispatch. Extra parameters discarded; no
 * syntax-error result or retained buffer.
 *
 * Implementation walkthrough:
 * 1. Accumulate 8-bit decimal value while parser stays CSI.
 * 2. Handle private marker/separator without dispatching partial sequence.
 * 3. Finalize parameter and reset parser/ESC before executing final byte.
 */
static void v9958_term_csi(uint8_t byte)
{
	/*
	 * Phase 1 — Accumulate 8-bit decimal value while parser stays CSI.
	 */
	if (byte >= '0' && byte <= '9') {
		v9958_state.csi_accum = (uint8_t)(
			(uint8_t)(v9958_state.csi_accum * 10u) +
			(uint8_t)(byte - '0'));
		return;
	}
	/*
	 * Phase 2 — Handle private marker/separator without dispatching partial
	 * sequence.
	 */
	if (byte == '?') {
		if (v9958_state.csi_param_count == 0u) {
			v9958_state.csi_private = 1u;
		}
		return;
	}
	if (byte == ';') {
		v9958_store_param();
		return;
	}
	/*
	 * Phase 3 — Finalize parameter and reset parser/ESC before executing final
	 * byte.
	 */
	v9958_store_param();
	v9958_state.term_state = V9958_TERM_NORMAL;
	v9958_state.esc_count = 0u;
	v9958_dispatch_csi(byte);
}

/**
 * Consume byte in ESC state: reset default state first, track consecutive
 * ESC/reset, select CSI/charset substate or execute supported control. Unknown
 * finals consumed; full-reset status ignored. Singleton parser state survives
 * across writes; no buffer retained.
 *
 * Implementation walkthrough:
 * 1. Default back to normal before interpreting final byte.
 * 2. Track consecutive ESC and perform full reset on third.
 * 3. Enter bounded parser substate or execute terminal control; unknown finals
 * consumed.
 */
static void v9958_term_esc(uint8_t byte)
{
	/*
	 * Phase 1 — Default back to normal before interpreting final byte.
	 */
	v9958_state.term_state = V9958_TERM_NORMAL;

	/*
	 * Phase 2 — Track consecutive ESC and perform full reset on third.
	 */
	if (byte == 0x1Bu) {
		v9958_out_flush();
		if (v9958_state.esc_count == 2u) {
			/*
			 * Third ESC: full display reset (RIS).
			 */
			v9958_term_set_defaults();
			(void)v9958_init_display();
			return;
		}
		v9958_state.esc_count =
			(uint8_t)(v9958_state.esc_count + 1u);
		v9958_state.term_state = V9958_TERM_ESC;
		return;
	}
	v9958_state.esc_count = 0u;

	/*
	 * Phase 3 — Enter bounded parser substate or execute terminal control;
	 * unknown finals consumed.
	 */
	switch (byte) {
	case '[':
		v9958_state.term_state = V9958_TERM_CSI;
		v9958_state.csi_param_count = 0u;
		v9958_state.csi_accum = 0u;
		v9958_state.csi_private = 0u;
		v9958_state.csi_param0 = 0u;
		v9958_state.csi_param1 = 0u;
		break;
	case '#':
		v9958_state.term_state = V9958_TERM_ESC_HASH;
		break;
	case '(':
	case ')':
	case 'O':
		v9958_state.term_state = V9958_TERM_CHARSET;
		break;
	case 'D':
		v9958_term_lf(); /* IND */
		break;
	case 'E':
		v9958_term_nel();
		break;
	case 'M':
		v9958_term_ri(); /* RI; scroll-down at top deferred */
		break;
	case '7':
		v9958_ansi_save_cursor();
		break;
	case '8':
		v9958_ansi_restore_cursor();
		break;
	case 'c':
		v9958_term_set_defaults();
		(void)v9958_init_display();
		break;
	default:
		/*
		 * ESC H/Z/=/ > and unknown ESC finals: consumed.
		 */
		break;
	}
}

/**
 * Consume one terminal byte using singleton NORMAL/ESC/CSI/charset state,
 * dispatch controls/glyphs and flush where ordering requires. Parser state
 * persists across writes; reset/helper errors have no return channel. Caller
 * initializes/serializes renderer and keeps domain mapped.
 *
 * Implementation walkthrough:
 * 1. Continue existing escape/parser substate before ordinary byte
 * interpretation.
 * 2. Flush pending glyph run before entering escape state or reset.
 * 3. Dispatch controls and printable bytes; unhandled controls only flush run.
 */
void v9958_term_feed(uint8_t byte)
{
	/*
	 * Phase 1 — Continue existing escape/parser substate before ordinary byte
	 * interpretation.
	 */
	if (v9958_state.term_state == V9958_TERM_ESC) {
		v9958_term_esc(byte);
		return;
	}
	if (v9958_state.term_state == V9958_TERM_CSI) {
		v9958_term_csi(byte);
		return;
	}
	if (v9958_state.term_state == V9958_TERM_ESC_HASH ||
	    v9958_state.term_state == V9958_TERM_CHARSET) {
		/*
		 * ESC # x / ESC ( ) O x: consume the one final byte.
		 */
		v9958_state.term_state = V9958_TERM_NORMAL;
		v9958_state.esc_count = 0u;
		return;
	}

	/*
	 * Phase 2 — Flush pending glyph run before entering escape state or reset.
	 */
	if (byte == 0x1Bu) {
		v9958_out_flush();
		if (v9958_state.esc_count == 2u) {
			/*
			 * Third ESC: full display reset (RIS).
			 */
			v9958_term_set_defaults();
			(void)v9958_init_display();
			return;
		}
		v9958_state.esc_count =
			(uint8_t)(v9958_state.esc_count + 1u);
		v9958_state.term_state = V9958_TERM_ESC;
		return;
	}
	v9958_state.esc_count = 0u;

	/*
	 * Phase 3 — Dispatch controls and printable bytes; unhandled controls only
	 * flush run.
	 */
	if (byte == 0x08u) {
		v9958_term_bs();
		return;
	}
	if (byte == 0x09u) {
		v9958_term_tab();
		return;
	}
	if (byte == 0x0Du) {
		v9958_term_cr();
		return;
	}
	if (byte == 0x0Au || byte == 0x0Bu) {
		v9958_term_lf(); /* LF and VT */
		return;
	}
	if (byte == 0x0Cu) {
		v9958_clear_screen_runtime(); /* FF */
		return;
	}
	if (byte >= 0x20u) {
		v9958_put_printable(byte);
		return;
	}
	/*
	 * NUL/BEL/SO/SI and every other control byte: consume after flushing the
	 * pending run (reference behavior).
	 */
	v9958_out_flush();
}

/**
 * Zero contiguous parser/cursor/rendition/run-count fields pinned by header
 * offsets, then enable cursor/autowrap and set runtime run pointer. Called
 * before init/reset; does not flush discarded run, clear exclusive state or
 * touch VDP by itself.
 */
static void v9958_term_set_defaults(void)
{
	/*
	 * term_state through out_run_count are contiguous (the offsets v9958_driver.h
	 * pins): zero them, then the two that default on.
	 */
	uint8_t *field = &v9958_state.term_state;
	uint8_t i;

	for (i = 0u; i < (uint8_t)(V9958_ST_DEFAULTS_END - 2u); ++i) {
		field[i] = 0u; /* V9958_TERM_NORMAL, home, normal video */
	}
	v9958_state.cursor_visible = 1u;
	v9958_state.auto_wrap = 1u;
	v9958_run_ptr = v9958_out_run;
}

/*
 * Terminal wrappers run workers on a private driver stack. Shared saved-SP
 * state requires one nonreentrant foreground renderer entry; code and driver
 * data remain mapped while nested glyph spans temporarily replace page zero.
 */

/**
 * For nonnull state, return 0 if no exclusive hold; otherwise saturating-add
 * amount to dropped count and return 1. No port access, identity check or
 * external delivery; terminal callers suppress drawing when 1.
 */
int v9958_overtaken(struct v9958_state *state, uint16_t amount)
{
	if (state->exclusive == 0u) {
		return 0u;
	}
	if (state->dropped > (uint16_t)(0xFFFFu - amount)) {
		state->dropped = 0xFFFFu;
	} else {
		state->dropped = (uint16_t)(state->dropped + amount);
	}
	return 1u;
}

/**
 * Require nonnull state or ENODEV. Exclusive takeover counts dropped byte and
 * returns 0; otherwise feed terminal parser then sync visible output. Borrowed
 * state must be singleton renderer state; no retained caller pointer.
 */
int v9958_char_putc_worker(void *vstate, char ch)
{
	struct v9958_state *state = (struct v9958_state *)vstate;

	if (state == (struct v9958_state *)0) {
		return (-KOS_ENODEV);
	}
	if (v9958_overtaken(state, 1u) != 0u) {
		return 0;
	}
	/*
	 * A standalone byte has no later flush opportunity in the console driver, so
	 * putc completes with a visible update.
	 */
	v9958_term_feed((uint8_t)ch);
	v9958_term_sync();
	return 0;
}

/**
 * Require nonnull state, then count/drop entire len during takeover. Outside
 * hold, zero len returns 0 and NULL nonempty buf EINVAL; otherwise process
 * full borrowed buffer and final sync, return len. Private-stack wrapper owns
 * stack/sprite bracket; hardware wait has no failure status.
 */
int v9958_char_write_worker(void *vstate, const char *buf, uint16_t len)
{
	struct v9958_state *state = (struct v9958_state *)vstate;

	if (state == (struct v9958_state *)0) {
		return (-KOS_ENODEV);
	}
	if (v9958_overtaken(state, len) != 0u) {
		return (int)len; /* dropped: the caller keeps its count */
	}
	if (len == 0u) {
		return 0;
	}
	if (buf == (const char *)0) {
		return (-KOS_EINVAL);
	}
	/*
	 * The whole 16-bit transfer is processed; the print run batches up to 64
	 * glyphs internally and one final sync makes it visible.
	 */
	v9958_term_write((const uint8_t *)buf, len);
	v9958_term_sync();
	return (int)len;
}

/**
 * Require nonnull state or ENODEV. For five native port streams require
 * nonnull payload/nonzero length then stream full 16-bit block; caller owns
 * visible readable bytes/VDP serialization. PRESENT requires length 0, flushes
 * pending text then waits; RESET length 0 runs full display reset. Return
 * 0/helper status, EINVAL malformed or ENOTSUP unknown. No exclusive check in
 * this core primitive and no hardware timeout/rollback.
 *
 * Implementation walkthrough:
 * 1. Require initialized state before native operation decoding.
 * 2. Validate streaming payload before any port I/O; select full 16-bit
 * stream.
 * 3. Flush terminal work before blocking command completion; reset has
 * separate zero-length contract.
 */
int v9958_send(void *vstate, uint8_t operation, const void *payload,
	       uint16_t length)
{
	struct v9958_state *state = (struct v9958_state *)vstate;
	struct v9958_block block;

	/*
	 * Phase 1 — Require initialized state before native operation decoding.
	 */
	if (state == (struct v9958_state *)0) {
		return (-KOS_ENODEV);
	}

	/*
	 * Phase 2 — Validate streaming payload before any port I/O; select full
	 * 16-bit stream.
	 */
	switch (operation) {
	case KVIDEO_CTRL_WRITE:
	case KVIDEO_DATA_WRITE:
	case KVIDEO_DATA_BLOCK:
	case KVIDEO_PALETTE_WRITE:
	case KVIDEO_INDIRECT_WRITE:
		/*
		 * Validate before any I/O: a malformed request must cause no port writes.
		 * The full 16-bit length is streamed.
		 */
		if (payload == (const void *)0 || length == 0u) {
			return (-KOS_EINVAL);
		}
		block.src = (const uint8_t *)payload;
		block.length = length;
		switch (operation) {
		case KVIDEO_CTRL_WRITE:
			v9958_io_stream_ctrl(&block);
			break;
		case KVIDEO_DATA_WRITE:
		case KVIDEO_DATA_BLOCK:
			v9958_io_stream_data(&block);
			break;
		case KVIDEO_PALETTE_WRITE:
			v9958_io_stream_palette(&block);
			break;
		default:
			v9958_io_stream_indirect(&block);
			break;
		}
		return 0;
	/*
	 * Phase 3 — Flush terminal work before blocking command completion; reset has
	 * separate zero-length contract.
	 */
	case KVIDEO_PRESENT:
		if (length != 0u) {
			return (-KOS_EINVAL);
		}
		/*
		 * Flush pending terminal output first: PRESENT is a blocking point, so
		 * nothing of the console stream may stay queued behind it.
		 */
		v9958_out_flush();
		v9958_io_wait_command();
		return 0;
	case KVIDEO_RESET:
		if (length != 0u) {
			return (-KOS_EINVAL);
		}
		return v9958_display_reset();
	default:
		return (-KOS_ENOTSUP);
	}
}

/**
 * Reject exclusive hold EBUSY. Hide sentinel ignores y; otherwise validate
 * x<512/y<208 or EINVAL, store half-resolution x and pixel y, then SAT before
 * changed visibility sprites update. Return 0; serialized VDP state, no
 * allocation/result rollback.
 */
int v9958_pointer(uint16_t x, uint16_t y)
{
	uint8_t visible = 0u;
	uint8_t changed;

	if (v9958_state.exclusive != 0u) {
		return (-KOS_EBUSY);
	}
	if (x != KVIDEO_POINTER_HIDE) {
		if (x >= V9958_PIXEL_WIDTH || y >= V9958_PIXEL_HEIGHT) {
			return (-KOS_EINVAL);
		}
		v9958_state.pointer_x = (uint8_t)(x >> 1);
		v9958_state.pointer_y = (uint8_t)y;
		visible = 1u;
	}
	changed = (uint8_t)(visible ^ v9958_state.pointer_visible);
	v9958_state.pointer_visible = visible;
	v9958_pointer_write_sat();
	if (changed != 0u) {
		v9958_sprites_restore();
	}
	return 0;
}

/**
 * Reset parser/rendition/run state, hide pointer and run full display
 * initialization. Return 0 or ENODEV if init helper reports failure; current
 * init always OK and waits can block. No ROMFS font reload: mapped
 * font/expansion pages persist; exclusive flag is caller-owned.
 */
int v9958_display_reset(void)
{
	v9958_term_set_defaults();
	v9958_state.pointer_visible = 0u;
	if (v9958_init_display() != V9958_OK) {
		return (-KOS_ENODEV);
	}
	return 0;
}

/**
 * Initialize route shadow 0 and terminal defaults then full display sequence.
 * Return init result (currently V9958_OK unconditionally). Boot owns
 * hardware/mapping/common stack; no allocation or error rollback.
 */
int v9958_display_bringup(void)
{
	v9958_state.config_shadow = 0x00u;
	v9958_term_set_defaults();
	return v9958_init_display();
}
