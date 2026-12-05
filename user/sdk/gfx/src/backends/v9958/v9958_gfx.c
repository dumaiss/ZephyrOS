/* libgfx V9958 backend (user/sdk/gfx/src/backends/v9958/).
 *
 * Mode setup, the display switch, the page switch and the palette, in
 * C over the assembly port layer (v9958_io.asm owns every A0h-A4h
 * access; the drawing itself is the gfx_*.asm modules).  The ports
 * come from the KVIDEO_OP_DIRECT_INFO record, not from board
 * constants; the register numbers are V9958 facts.
 *
 * gfx_set_mode's register set mirrors the proven bring-up baseline
 * (drivers/v9958/v9958.c v9958_init_g6) through native-WAIT writes:
 * stop any command left running, R#8 = 64Kx4 DRAM with sprites off,
 * then R#0..R#27 in the baseline's values - every mode 212 lines,
 * non-interlaced (R#9 = 80h), display off (R#1 = 00h, IE0 off), status
 * register 2 selected, display offset 0 - and R#25 last with WTE on
 * (plus YJK for the YJK mode).  The release's display init guarantees
 * the hardware WAIT is on, so no write is software-paced.
 *
 * The tables are const (a program cannot hold an initialized
 * non-const static array).
 */

#include "kos/gfx.h"
#include "gfx_internal.h"

/* The common register values, in write order (value, register): R#1
 * (display off, IE0 off), page-zero addressing, the base-table zeros,
 * the border, R#9's 212 non-interlaced lines, the selectors and R#23's
 * display offset.  R#8, R#0 and R#25 are per-mode and written around
 * it. */
static const uint8_t v9958_common_regs[][2] = {
	{GFX_V9958_R1_DISPLAY_OFF, GFX_V9958_REG_R1},
	{GFX_V9958_R2_PAGE_ZERO, 2u},
	{0x00u, 3u},
	{0x00u, 4u},
	{0x00u, 5u},
	{0x00u, 6u},
	{0x00u, 7u},                  /* black border              */
	{GFX_V9958_R9_212, 9u},
	{0x00u, 10u},
	{0x00u, 11u},
	{0x00u, 12u},
	{0x00u, 13u},
	{0x00u, 14u},                 /* A16..A14 = 0              */
	{GFX_V9958_R15_STATUS2, GFX_V9958_REG_R15},
	{0x00u, 16u},
	{0x00u, 17u},
	{0x00u, 18u},
	{0x00u, 19u},
	{0x00u, 23u},                 /* display offset 0          */
	{0x00u, 26u},
	{0x00u, 27u},
};
#define V9958_COMMON_REG_COUNT \
	(sizeof(v9958_common_regs) / sizeof(v9958_common_regs[0]))

/**
 * Mirror the borrowed direct-info record into the assembly port bytes. The
 * exclusive VIDEO handle must remain live while those bytes are used.
 */
void v9958_load_ports(const struct kvideo_direct_info *info)
{
	gfx_v9958_port_cmd = info->command_port;
	gfx_v9958_port_indirect = info->indirect_port;
	gfx_v9958_port_data = info->data_port;
	gfx_v9958_port_palette = info->palette_port;
}

/**
 * Wait for the engine, stop its command, and program the complete mode
 * baseline with display off. R25 is written after the baseline; pointer
 * installation state is invalidated. The caller validates mode and
 * capabilities.
 *
 * Implementation walkthrough:
 * 1. Derive R0/R25 encoding for the validated mode.
 * 2. Wait and stop the engine before programming the baseline.
 * 3. Write WAIT/YJK/YAE enable last, then invalidate pointer installation
 * state.
 */
void v9958_set_mode(struct gfx_state *state, enum gfx_mode mode)
{
	uint8_t r0 = (mode == GFX_MODE_512x212_16) ?
		GFX_V9958_R0_G6 : GFX_V9958_R0_G7;
	uint8_t r25 = GFX_V9958_R25_WAIT_ON;
	uint8_t i;

	/* Phase 1 — Derive R0/R25 encoding for the validated mode. */
	if (mode == GFX_MODE_256x212_YJK) {
		r25 |= GFX_V9958_R25_YJK;
	} else if (mode == GFX_MODE_256x212_YJK_YAE) {
		r25 |= GFX_V9958_R25_YJK | GFX_V9958_R25_YAE;
	}
	/* Phase 2 — Wait and stop the engine before programming the baseline. */
	v9958_load_ports(&state->info);
	/* A previous holder may have left a command running: the mode set
	 * waits for it (the register writes must not race the engine). */
	gfx_v9958_io_wait_command();
	gfx_v9958_io_reg(0x00u, GFX_V9958_REG_R46);
	gfx_v9958_io_reg(GFX_V9958_R8_64K_DRAM | GFX_V9958_R8_SPRITES_OFF,
			 GFX_V9958_REG_R8);
	gfx_v9958_io_reg(r0, GFX_V9958_REG_R0);
	for (i = 0u; i < V9958_COMMON_REG_COUNT; ++i) {
		gfx_v9958_io_reg(v9958_common_regs[i][0],
				 v9958_common_regs[i][1]);
	}
	/* Phase 3 — Write WAIT/YJK/YAE enable last, then invalidate pointer installation state. */
	gfx_v9958_io_reg(r25, GFX_V9958_REG_R25);
	/* The registers above turned the pointer off (sprites off, SI
	 * clear, the sprite bases zero): the band is the program's again
	 * and the next show installs the tables anew. */
	gfx_v9958_r1 = GFX_V9958_R1_DISPLAY_OFF;
	gfx_pointer_flags = 0u;
}

/**
 * Update the R1 display bit while retaining the pointer SI bit; the caller
 * supplies a validated open context and boolean enabled value.
 */
void v9958_display_enable(struct gfx_state *state, uint8_t enabled)
{
	v9958_load_ports(&state->info);
	gfx_v9958_r1 = (uint8_t)((gfx_v9958_r1 & GFX_V9958_R1_SI) |
				 (enabled != 0u ? GFX_V9958_R1_DISPLAY_ON :
				  GFX_V9958_R1_DISPLAY_OFF));
	gfx_v9958_io_reg(gfx_v9958_r1, GFX_V9958_REG_R1);
}

/**
 * Reload the context port bytes and poll command completion without a
 * timeout. This does not execute queued software drawing records.
 */
void v9958_wait_command(struct gfx_state *state)
{
	v9958_load_ports(&state->info);
	gfx_v9958_io_wait_command();
}

/**
 * Reload the context ports and wait for VR low then high, including when
 * entry occurs during retrace. No timeout is implemented.
 */
void v9958_wait_vblank(struct gfx_state *state)
{
	v9958_load_ports(&state->info);
	gfx_v9958_io_wait_vblank();
}

/**
 * Wait for the command engine and then the next retrace before writing the
 * validated page bit. The caller flushes queued records before this backend
 * call.
 */
void v9958_show_page(struct gfx_state *state, uint8_t page)
{
	v9958_load_ports(&state->info);
	gfx_v9958_io_wait_command();
	gfx_v9958_io_wait_vblank();
	gfx_v9958_io_reg((uint8_t)(GFX_V9958_R2_PAGE_ZERO |
				  (page != 0u ? GFX_V9958_R2_PAGE_BIT
					      : 0u)),
			 GFX_V9958_REG_R2);
}

/**
 * Wait for the engine and write count RGB entries after discarding each
 * channel's low five bits. The caller validates first/count and supplies
 * count readable entries.
 */
void v9958_set_palette(struct gfx_state *state, uint8_t first,
		       uint8_t count, const struct gfx_rgb *colors)
{
	uint8_t i;

	v9958_load_ports(&state->info);
	gfx_v9958_io_wait_command();
	for (i = 0u; i < count; ++i) {
		gfx_v9958_io_reg((uint8_t)(first + i), GFX_V9958_REG_R16);
		gfx_v9958_io_palette_byte((uint8_t)(((colors[i].r >> 5) << 4) |
						    (colors[i].b >> 5)));
		gfx_v9958_io_palette_byte((uint8_t)(colors[i].g >> 5));
	}
}
