/* KonaOS libgfx: mode setup, the display switch and page flipping.
 *
 * gfx_set_mode establishes a complete known register state from any
 * VDP state, with the display off; gfx_display_enable is the only call
 * that turns it on.  gfx_show_page switches the displayed page at the
 * next vertical blank; gfx_wait_vblank waits for one; gfx_wait waits
 * for the command engine, and gfx_timing_mark writes the timing replay's
 * marker.  All go straight to the backend: no VIDEO IPC.
 */

#include "kos.h"

#include "kos/gfx.h"
#include "gfx_internal.h"

/**
 * Validate mode, ownership and YJK capability, flush queued records, then
 * establish display-off backend state and publish geometry/drawing flags. A
 * failed flush is collapsed to EINVAL before register changes.
 *
 * Implementation walkthrough:
 * 1. Validate selector, ownership, backend and capability before hardware
 * changes.
 * 2. Submit old-mode queued records before changing register encoding.
 * 3. Program display-off baseline before publishing C and assembly
 * geometry.
 */
int gfx_set_mode(enum gfx_mode mode)
{
	/* Phase 1 — Validate selector, ownership, backend and capability before hardware changes. */
	switch (mode) {
	case GFX_MODE_512x212_16:
	case GFX_MODE_256x212_256:
	case GFX_MODE_256x212_YJK:
	case GFX_MODE_256x212_YJK_YAE:
		break;
	default:
		return -KOS_EINVAL;
	}
	if (gfx_state.video_handle == 0) {
		return -KOS_EINVAL;
	}
	if (gfx_state.backend != KVIDEO_BACKEND_V9958) {
		return -KOS_ENOTSUP;
	}
	if ((mode == GFX_MODE_256x212_YJK ||
	     mode == GFX_MODE_256x212_YJK_YAE) &&
	    (gfx_state.caps & KVIDEO_YJK) == 0u) {
		return -KOS_ENOTSUP;
	}
	/* A queued batch holds records validated in the current mode:
	 * it executes before the register state changes. */
	/* Phase 2 — Submit old-mode queued records before changing register encoding. */
	if (gfx_flush() < 0) {
		return -KOS_EINVAL;
	}
	/* Phase 3 — Program display-off baseline before publishing C and assembly geometry. */
	v9958_set_mode(&gfx_state, mode);
	gfx_state.mode_set = 1u;
	gfx_state.mode = (uint8_t)mode;
	gfx_state.shown_page = 0u;
	if (mode == GFX_MODE_512x212_16) {
		gfx_state.width = GFX_WIDTH_G6;
		gfx_state.height = GFX_HEIGHT;
		gfx_state.bpp = GFX_BPP_G6;
	} else {
		gfx_state.width = GFX_WIDTH_G7;
		gfx_state.height = GFX_HEIGHT;
		gfx_state.bpp = GFX_BPP_G7;
	}
	/* The drawing assembly's view of the mode. */
	gfx_draw_mode = (uint8_t)mode;
	gfx_draw_width = gfx_state.width;
	/* Shape 1 checks the colour is 0..15: the 16-colour mode's and
	 * YJK+YAE's palette indices. */
	gfx_draw_shape = mode == GFX_MODE_256x212_256 ? 2u :
		(mode == GFX_MODE_512x212_16 ||
		 mode == GFX_MODE_256x212_YJK_YAE) ? 1u : 0u;
	gfx_draw_ready = 1u;
	return 0;
}

/**
 * Accept only enabled 0 or 1 with open/mode_set state, then update the
 * backend display bit. The caller establishes the mode for the current open
 * session.
 */
int gfx_display_enable(uint8_t enabled)
{
	if (enabled > 1u) {
		return -KOS_EINVAL;
	}
	if (gfx_state.video_handle == 0 || gfx_state.mode_set == 0u) {
		return -KOS_EINVAL;
	}
	v9958_display_enable(&gfx_state, enabled);
	return 0;
}

/**
 * Validate page 0/1 and mode state, flush the software queue, then switch
 * at retrace and publish shown_page. A flush failure becomes EINVAL.
 */
int gfx_show_page(uint8_t page)
{
	if (gfx_state.video_handle == 0 || gfx_state.mode_set == 0u) {
		return -KOS_EINVAL;
	}
	if (page > 1u) {
		return -KOS_EINVAL;
	}
	/* A queued batch flushes first, so the switch follows every
	 * command the application queued. */
	if (gfx_flush() < 0) {
		return -KOS_EINVAL;
	}
	v9958_show_page(&gfx_state, page);
	gfx_state.shown_page = page;
	return 0;
}

/**
 * Require open/mode_set, flush software records and wait for the next
 * retrace. A flush failure becomes EINVAL; polling has no timeout.
 */
int gfx_wait_vblank(void)
{
	if (gfx_state.video_handle == 0 || gfx_state.mode_set == 0u) {
		return -KOS_EINVAL;
	}
	if (gfx_flush() < 0) {
		return -KOS_EINVAL;
	}
	v9958_wait_vblank(&gfx_state);
	return 0;
}

/**
 * Require an open handle and wait for hardware command completion. Software
 * records inside a pending batch remain queued; call gfx_flush to submit
 * them first.
 */
int gfx_wait(void)
{
	if (gfx_state.video_handle == 0) {
		return -KOS_EINVAL;
	}
	v9958_wait_command(&gfx_state);
	return 0;
}

/**
 * Write palette selector R16=15 only when the graphics handle is live. This
 * alters the hardware palette pointer and does not flush the command queue.
 */
void gfx_timing_mark(void)
{
	if (gfx_state.video_handle == 0) {
		return;
	}
	gfx_v9958_io_reg(15u, GFX_V9958_REG_R16);
}
