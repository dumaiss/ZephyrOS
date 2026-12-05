/* KonaOS graphics lifecycle and process-local state. Exclusive
 * bind/type/direct-info negotiation precedes direct port access. Close
 * waits submitted hardware work, attempts unbind and discards queued work;
 * provider refusal is ignored. Mode metadata survives local close and is
 * not a current-session initialization certificate.
 */

#include "kos.h"

#include "kos/protocol.h"
#include "kos/gfx.h"
#include "gfx_internal.h"

/**
 * Process-local VIDEO lifecycle/mode metadata. gfx_open/close own the
 * handle; mode values are retained across close and require explicit
 * set_mode per session.
 */
struct gfx_state gfx_state;

/**
 * Issue the descriptor-free direct-info request through the live VIDEO
 * handle. Copy the payload only after a nonnegative primary result; return
 * provider/structural failure unchanged.
 */
static int gfx_call_direct_info(struct kvideo_direct_info *info)
{
	struct kos_ipc_request req;
	int result;

	req.frame.op = KVIDEO_OP_DIRECT_INFO;
	req.frame.flags = 0u;
	req.frame.desc = KOS_IPC_DESC_NONE;
	req.frame.arg0 = 0u;
	req.frame.arg1 = 0u;
	req.buffer = (void *)0;
	req.length = 0u;
	req.direction = KOS_IPC_DESC_IN;
	result = call((unsigned char)gfx_state.video_handle, &req);
	if (result < 0) {
		return result;
	}
	memcpy(info, req.frame.payload, sizeof(struct kvideo_direct_info));
	return 0;
}

/**
 * Acquire exclusive VIDEO ownership, validate object type and backend
 * version, mirror ports and install the RAM font. Refusals after bind call
 * gfx_close; unbind failure is ignored. Caller sets a mode after every
 * successful open, since retained mode metadata is not cleared here.
 *
 * Implementation walkthrough:
 * 1. Reject a second owner before acquiring VIDEO.
 * 2. Acquire the handle before requesting its direct-port contract.
 * 3. Publish validated backend state and install process font workspace.
 */
int gfx_open(void)
{
	struct kvideo_direct_info info;
	unsigned char type = 0u;
	int handle;
	int result;

	/* Phase 1 — Reject a second owner before acquiring VIDEO. */
	if (gfx_state.video_handle != 0) {
		return -KOS_EBUSY;
	}
	/* Phase 2 — Acquire the handle before requesting its direct-port contract. */
	handle = bind("/dev/video", KOS_BIND_EXCLUSIVE, &type);
	if (handle < 0) {
		return handle;
	}
	gfx_state.video_handle = handle;
	if (type != KOS_TYPE_VIDEO) {
		gfx_close();
		return -KOS_EINVAL;
	}
	result = gfx_call_direct_info(&info);
	if (result < 0) {
		gfx_close();
		return result;
	}
	if (info.version != KVIDEO_DIRECT_INFO_VERSION ||
	    info.backend != KVIDEO_BACKEND_V9958) {
		gfx_close();
		return -KOS_ENOTSUP;
	}
	/* Phase 3 — Publish validated backend state and install process font workspace. */
	gfx_state.backend = info.backend;
	gfx_state.caps = info.flags;
	gfx_state.info = info;
	/* The drawing assembly reaches the ports through the mirrored
	 * bytes from here on. */
	v9958_load_ports(&gfx_state.info);
	/* No upload survives a close: the pointer's SAT write waits only
	 * while the stream owns the VRAM address. */
	gfx_upload_active = 0u;
	/* The RAM font starts from the built-in (gfx_font.c). */
	gfx_font_install();
	gfx_draw_open = 1u;
	return 0;
}

/**
 * Wait for an already running engine command when mode_set is nonzero,
 * attempt unbind, and clear local ownership/drawing/batch flags. Pending
 * queued records are discarded; mode metadata is retained. The unbind
 * result is ignored, so local closure does not certify provider release.
 *
 * Implementation walkthrough:
 * 1. Skip absent ownership; otherwise wait only for submitted hardware
 * work.
 * 2. Attempt provider release before clearing the local handle.
 * 3. Discard queued records without submitting them.
 */
void gfx_close(void)
{
	/* Phase 1 — Skip absent ownership; otherwise wait only for submitted hardware work. */
	if (gfx_state.video_handle == 0) {
		return;
	}
	/* The release hands the screen back to the console: finish any
	 * command still drawing, so the engine is idle for the console's
	 * bring-up. */
	if (gfx_state.mode_set != 0u) {
		gfx_v9958_io_wait_command();
	}
	/* Phase 2 — Attempt provider release before clearing the local handle. */
	(void)unbind((unsigned char)gfx_state.video_handle);
	gfx_state.video_handle = 0;
	gfx_draw_open = 0u;
	gfx_draw_ready = 0u;
	gfx_draw_shape = 0u;
	/* The queue dies with the handle: whatever was pending never
	 * runs, and the next open starts an empty batch. */
	/* Phase 3 — Discard queued records without submitting them. */
	gfx_batch_depth = 0u;
	gfx_batch_count = 0u;
}

/**
 * Copy the retained mode metadata into caller storage only after
 * nonnull/open/mode_set checks. A successful reopen still requires
 * gfx_set_mode before this metadata describes that session.
 */
int gfx_get_info(struct gfx_info *info)
{
	if (info == (struct gfx_info *)0) {
		return -KOS_EINVAL;
	}
	if (gfx_state.video_handle == 0 || gfx_state.mode_set == 0u) {
		return -KOS_EINVAL;
	}
	info->mode = (enum gfx_mode)gfx_state.mode;
	info->width = gfx_state.width;
	info->height = gfx_state.height;
	info->bpp = gfx_state.bpp;
	info->page = gfx_state.shown_page;
	return 0;
}
