/* KonaOS libgfx: the glyph atlas's layout (docs/gfx-sdk.md sections 14
 * and 14.1).
 *
 * gfx_text_atlas gives libgfx an off-screen band and a glyph range.
 * One atlas per text colour holds the range's glyphs in that colour on
 * colour 0; the band holds as many atlases (slots) as fit.  This file
 * lays the band out - the slots' lines and every glyph's cell - so the
 * transparent draw (backends/v9958/gfx_atlas_draw.asm) builds atlases
 * and copies cells with table lookups only.
 *
 * No VIDEO IPC.
 */

#include "kos.h"

#include "kos/gfx.h"
#include "gfx_internal.h"

/**
 * Atlas layout publication flag. Setup clears it before rebuilding;
 * renderer requires it and matching mode.
 */
uint8_t gfx_atlas_active;
/**
 * Mode identity captured for the configured atlas; renderer refuses a mode
 * mismatch.
 */
uint8_t gfx_atlas_mode;
/**
 * Font selector for cells and stale-bit table used by transparent drawing.
 */
uint8_t gfx_atlas_font;
/**
 * Configured glyph cell width in pixels; used for placement and copy
 * widths.
 */
uint8_t gfx_atlas_gw;
/**
 * Configured glyph cell height in rows; used for bounds and slot geometry.
 */
uint8_t gfx_atlas_ch;
/**
 * First byte glyph code in the configured atlas range.
 */
uint8_t gfx_atlas_first;
/**
 * Configured range length, at most 256 when caller arithmetic does not
 * wrap.
 */
uint16_t gfx_atlas_count;
/**
 * Whole glyph cells per 256-byte VRAM row under the current mode packing.
 */
uint8_t gfx_atlas_per_row;
/**
 * Number of cell rows required for the configured glyph range.
 */
uint8_t gfx_atlas_rows;
/**
 * Number of complete colour/mask slots fitting the caller-owned band.
 */
uint8_t gfx_atlas_slots;
/**
 * Wrapping byte use clock; ad_touch updates it without renormalization.
 */
uint8_t gfx_atlas_lru_next;
/**
 * Slot key array: free sentinel, palette colour, or the YAE mask key;
 * renderer publishes after build.
 */
uint8_t gfx_atlas_slot_color[GFX_ATLAS_SLOTS_MAX];
/**
 * Byte use stamps owned by renderer slot selection; wrap does not preserve
 * unlimited-age order.
 */
uint8_t gfx_atlas_slot_lru[GFX_ATLAS_SLOTS_MAX];
/**
 * VRAM row origins assigned by setup; caller reserves the whole band
 * against other uses.
 */
uint16_t gfx_atlas_slot_y[GFX_ATLAS_SLOTS_MAX];
/**
 * 256-entry pixel-X layout table indexed by glyph offset within configured
 * range.
 */
uint16_t gfx_atlas_cell_x[256];
/**
 * 256-entry row-Y layout table indexed by glyph offset within configured
 * range.
 */
uint8_t gfx_atlas_cell_y[256];

/**
 * Lay out the caller-reserved spare-line band as glyph cells and colour
 * slots. Initial argument refusals retain the prior atlas; after active is
 * cleared, later size/refusal leaves the atlas inactive. No VRAM bytes are
 * uploaded here; transparent drawing builds slots lazily.
 *
 * Implementation walkthrough:
 * 1. Validate mode, band and glyph selectors before disabling the prior
 * atlas.
 * 2. Withdraw atlas visibility before rebuilding cell geometry.
 * 3. Lay out cells row by row using the mode-specific byte packing.
 * 4. Check slot capacity before publishing per-slot metadata.
 * 5. Invalidate colour slots, establish their Y origins and enable the
 * layout last.
 */
int gfx_atlas_setup(enum gfx_font font, uint16_t y, uint16_t lines,
		    uint8_t first, uint16_t count)
{
	uint8_t g6;
	uint8_t row_bytes;
	uint8_t i;
	uint16_t slot_lines;
	uint16_t index;
	uint16_t cell_x;
	uint8_t cell_y;
	uint8_t col;

	/* Phase 1 — Validate mode, band and glyph selectors before disabling the prior atlas. */
	if (gfx_state.video_handle == 0 || gfx_state.mode_set == 0u) {
		return -KOS_EINVAL;
	}
	if (gfx_state.mode == (uint8_t)GFX_MODE_256x212_YJK) {
		return -KOS_ENOTSUP;
	}
	if (font != GFX_FONT_6X8 && font != GFX_FONT_4X6) {
		return -KOS_EINVAL;
	}
	/* The band must sit whole in one page's spare lines: 212-255 or
	 * 468-511 (the visible lines are 0-211 and 256-467). */
	if (((y < 212u || (uint16_t)(y + lines) > 256u) &&
	     (y < 468u || (uint16_t)(y + lines) > 512u)) ||
	    lines == 0u) {
		return -KOS_EINVAL;
	}
	if (count == 0u || (uint16_t)(first + count) > 256u) {
		return -KOS_EINVAL;
	}
	g6 = gfx_state.mode == (uint8_t)GFX_MODE_512x212_16 ? 1u : 0u;
	/* Phase 2 — Withdraw atlas visibility before rebuilding cell geometry. */
	gfx_atlas_active = 0u;
	if (font == GFX_FONT_4X6) {
		gfx_atlas_gw = GFX_FONT4_GLYPH_WIDTH;
		gfx_atlas_ch = GFX_FONT4_GLYPH_HEIGHT;
		row_bytes = g6 != 0u ? 2u : 4u;
	} else {
		gfx_atlas_gw = GFX_FONT_GLYPH_WIDTH;
		gfx_atlas_ch = GFX_FONT_GLYPH_HEIGHT;
		row_bytes = g6 != 0u ? 3u : 6u;
	}
	/* 256 bytes to a row: 128 glyphs at 2 bytes, 85 at 3, 64 at 4,
	 * 42 at 6. */
	if (row_bytes == 2u) {
		gfx_atlas_per_row = 128u;
	} else if (row_bytes == 3u) {
		gfx_atlas_per_row = 85u;
	} else if (row_bytes == 4u) {
		gfx_atlas_per_row = 64u;
	} else {
		gfx_atlas_per_row = 42u;
	}
	/* The cells, row by row: x steps by the glyph width, a full row
	 * moves down one cell. */
	/* Phase 3 — Lay out cells row by row using the mode-specific byte packing. */
	gfx_atlas_rows = 1u;
	col = 0u;
	cell_x = 0u;
	cell_y = 0u;
	for (index = 0u; index < count; ++index) {
		if (col == gfx_atlas_per_row) {
			col = 0u;
			cell_x = 0u;
			cell_y = (uint8_t)(cell_y + gfx_atlas_ch);
			++gfx_atlas_rows;
		}
		gfx_atlas_cell_x[index] = cell_x;
		gfx_atlas_cell_y[index] = cell_y;
		cell_x = (uint16_t)(cell_x + gfx_atlas_gw);
		++col;
	}
	/* Phase 4 — Check slot capacity before publishing per-slot metadata. */
	slot_lines = (uint16_t)((uint16_t)gfx_atlas_rows * gfx_atlas_ch);
	if (lines < slot_lines) {
		return -KOS_EINVAL;
	}
	gfx_atlas_mode = gfx_state.mode;
	gfx_atlas_font = (uint8_t)font;
	gfx_atlas_first = first;
	gfx_atlas_count = count;
	gfx_atlas_slots = (uint8_t)(lines / slot_lines);
	if (gfx_atlas_slots > GFX_ATLAS_SLOTS_MAX) {
		gfx_atlas_slots = GFX_ATLAS_SLOTS_MAX;
	}
	/* YJK+YAE draws each glyph from the mask atlas and its colour's:
	 * the band holds both. */
	if (gfx_state.mode == (uint8_t)GFX_MODE_256x212_YJK_YAE &&
	    gfx_atlas_slots < 2u) {
		return -KOS_EINVAL;
	}
	/* Phase 5 — Invalidate colour slots, establish their Y origins and enable the layout last. */
	gfx_atlas_lru_next = 0u;
	for (i = 0u; i < GFX_ATLAS_SLOTS_MAX; ++i) {
		gfx_atlas_slot_color[i] = GFX_ATLAS_SLOT_FREE;
		gfx_atlas_slot_lru[i] = 0u;
		gfx_atlas_slot_y[i] = (uint16_t)(y + (uint16_t)i * slot_lines);
	}
	gfx_atlas_active = 1u;
	return 0;
}

/**
 * Delegate band layout to gfx_atlas_setup; the caller owns exclusion of
 * pointer tables and other VRAM users from this band.
 */
int gfx_text_atlas(enum gfx_font font, uint16_t y, uint16_t lines,
		   uint8_t first, uint16_t count)
{
	return gfx_atlas_setup(font, y, lines, first, count);
}
