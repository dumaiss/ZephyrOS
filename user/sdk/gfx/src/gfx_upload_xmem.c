/* libgfx: an upload from an XMEM object (Zephyr-80 Mk 2), a member of
 * its own.  The view is the caller's (struct gfx_xsrc): prepared at the
 * first byte a call needs and kept, closed, until a byte outside it is
 * asked for or gfx_upload_xmem_free. */
#include "kos.h"
#include "gfx_internal.h"


/**
 * Attempt to free the caller-owned prepared descriptor when id is nonzero.
 * src must be valid and the view closed; vfree failure is ignored and may
 * retain id. Object ownership remains with the caller.
 */
void gfx_upload_xmem_free(struct gfx_xsrc *src)
{
	if (src->view.id != 0u) {
		(void)vfree(&src->view);
	}
}

/**
 * Stream the requested object range through a reusable prepared DATA view,
 * opening only around each upload chunk. Zero length returns zero without
 * reading src. Nonzero transfers require a live object, initialized id and
 * exclusive closed view ownership; negative results can follow earlier VRAM
 * writes. vclose/vfree failures are ignored; signed target counts must
 * remain representable.
 *
 * Implementation walkthrough:
 * 1. Walk object bytes; retire a descriptor only when the next byte leaves
 * its range.
 * 2. Prepare a clipped descriptor without activating its DATA mapping.
 * 3. Activate before deriving the mapped upload pointer.
 * 4. Emit the chunk, attempt close, then advance only on successful upload.
 */
int gfx_upload_xmem(struct gfx_xsrc *src, uint32_t at, uint16_t length)
{
	int done = 0;
	int result;
	uint16_t into;
	uint16_t n;

	/* Phase 1 — Walk object bytes; retire a descriptor only when the next byte leaves its range. */
	while (length != 0u) {
		if (src->view.id != 0u &&
		    (at < src->view_at ||
		     at - src->view_at >= src->view.length)) {
			(void)vfree(&src->view);
		}
	/* Phase 2 — Prepare a clipped descriptor without activating its DATA mapping. */
		if (src->view.id == 0u) {
			result = xview(src->handle, at, 0xFFFFu, src->zone,
				       &src->view);
			if (result < 0) {
				src->view.id = 0u;
				return result;
			}
			src->view_at = at;
		}
	/* Phase 3 — Activate before deriving the mapped upload pointer. */
		result = vopen(&src->view);
		if (result < 0) {
			return result;
		}
		into = (uint16_t)(at - src->view_at);
		n = (uint16_t)(src->view.length - into);
		if (n > length) {
			n = length;
		}
	/* Phase 4 — Emit the chunk, attempt close, then advance only on successful upload. */
		result = gfx_upload_write((const uint8_t *)src->view.ptr + into,
					  n);
		(void)vclose(&src->view);
		if (result < 0) {
			return result;
		}
		at += n;
		length = (uint16_t)(length - n);
		done += (int)n;
	}
	return done;
}
