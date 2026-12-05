/* KRES: the KonaOS edition's XMEM destinations (libkres member).
 *
 * The catalog cache's span over an XMEM object (xread/xwrite at the
 * caller's base offset; on Zephyr-80 Mk 2 also shown through a view, so
 * the cache is built in place), and on Zephyr-80 Mk 2 the stepwise loader's
 * XMEM destination: a view of the object prepared in the caller's data
 * zone, opened and closed inside every step (a zone's views stack, so
 * the loader leaves the zone as it found it between steps), prepared
 * again when the load crosses the view's end and, with KRES_XLOAD_KEEP,
 * kept after the last step until kres_load_cancel; a step whose bytes
 * stay shown (kres_xload_show); a whole resource into an object
 * (kres_xget).
 */

#include "kos.h"

#include "kos/kres.h"
#include "kos/kres_konaos.h"
#include "kos/errno.h"

#include "kres_internal.h"

/* Object offsets use the native 24-bit copy/view contract; callers bound base addition. */
#define XSPAN_AT(x, offset) ((unsigned long)((x)->base + (offset)))

/**
 * Copy the requested span bytes at base+offset through XMEM. Caller bounds
 * addition to the native 24-bit object range and supplies valid storage;
 * any nonnegative copy result becomes success, without an exact-length
 * check.
 */
static int span_xmem_get(void *ctx, uint32_t offset, void *dst,
			 uint16_t len)
{
	const struct kres_xspan *x = (const struct kres_xspan *)ctx;
	int result = xread(x->handle, XSPAN_AT(x, offset), dst, len);

	return result < 0 ? result : 0;
}

/**
 * Copy the requested span bytes at base+offset through XMEM. Caller bounds
 * addition to the native 24-bit object range and supplies valid storage;
 * any nonnegative copy result becomes success, without an exact-length
 * check.
 */
static int span_xmem_put(void *ctx, uint32_t offset, const void *src,
			 uint16_t len)
{
	const struct kres_xspan *x = (const struct kres_xspan *)ctx;
	int result = xwrite(x->handle, XSPAN_AT(x, offset), src, len);

	return result < 0 ? result : 0;
}

/**
 * Immutable borrowed object-copy span table with no mapping callbacks;
 * xspan owns its object lifetime.
 */
const struct kres_span kres_span_xmem = { span_xmem_get, span_xmem_put,
					  0, 0 };


/**
 * Prepare then activate one DATA view over base+offset, returning its
 * clipped pointer/length. The xspan must own no preexisting view because
 * the descriptor is overwritten. On activation refusal vfree is attempted;
 * cleanup status is ignored and NULL reports either refusal.
 *
 * Implementation walkthrough:
 * 1. Prepare metadata; caller must supply no existing owned view.
 * 2. Activate only after successful preparation; attempt free on refusal.
 * 3. Publish pointer and clipped extent only after activation succeeds.
 */
static uint8_t *span_xview_map(void *ctx, uint32_t offset, uint16_t *len)
{
	struct kres_xspan *x = (struct kres_xspan *)ctx;

	/* Phase 1 — Prepare metadata; caller must supply no existing owned view. */
	if (xview(x->handle, XSPAN_AT(x, offset), *len, x->zone,
		  &x->view) < 0) {
		x->view.id = 0u;
		return (uint8_t *)0;
	}
	/* Phase 2 — Activate only after successful preparation; attempt free on refusal. */
	if (vopen(&x->view) < 0) {
		(void)vfree(&x->view);
		return (uint8_t *)0;
	}
	/* Phase 3 — Publish pointer and clipped extent only after activation succeeds. */
	*len = (uint16_t)x->view.length;
	return (uint8_t *)x->view.ptr;
}

/**
 * Attempt to close then free the xspan's active view in that order.
 * Exclusive descriptor/zone-top ownership is required; both statuses are
 * ignored.
 *
 * Implementation walkthrough:
 * 1. Close the activation before attempting descriptor release.
 * 2. Attempt descriptor release; ignored errors remain caller cleanup
 * limitations.
 */
static void span_xview_unmap(void *ctx)
{
	struct kres_xspan *x = (struct kres_xspan *)ctx;

	/* Phase 1 — Close the activation before attempting descriptor release. */
	(void)vclose(&x->view);
	/* Phase 2 — Attempt descriptor release; ignored errors remain caller cleanup limitations. */
	(void)vfree(&x->view);
}

/**
 * Immutable mapped object span table; each map owns one prepared/active
 * view until unmap attempts close/free.
 */
const struct kres_span kres_span_xview = { span_xmem_get, span_xmem_put,
					   span_xview_map, span_xview_unmap };

/**
 * Implement loader OPEN/CLOSE/END/RELEASE operations around a kept prepared
 * view. OPEN reuses a covering descriptor or prepares a new one before
 * activation; CLOSE returns its actual status. KEEP affects END only and
 * retains closed metadata. Release/free errors are ignored; the caller
 * closes any separately shown activation first.
 *
 * Implementation walkthrough:
 * 1. Dispatch close and end/release separately; KEEP retains metadata only.
 * 2. Locate the next object byte from committed loader progress.
 * 3. Prepare a new clipped view only when no covering descriptor remains.
 * 4. Activate and expose the remaining mapped window to this step.
 */
static int xload_window(struct kres_load *l, uint8_t op, uint16_t *room)
{
	struct kres_xload *x = (struct kres_xload *)l;
	uint32_t at;
	int result;

	/* Phase 1 — Dispatch close and end/release separately; KEEP retains metadata only. */
	if (op == KRES_WINDOW_CLOSE) {
		return vclose(&x->view);
	}
	if (op == KRES_WINDOW_END && (x->flags & KRES_XLOAD_KEEP) != 0u) {
		return 0; /* kept for the caller until kres_load_cancel */
	}
	if (op >= KRES_WINDOW_RELEASE) {
		if (x->view.id != 0u) {
			(void)vfree(&x->view);
		}
		return 0;
	}
	/* The next byte's object offset; the view shows
	 * [view_at, view_at + view.length). */
	/* Phase 2 — Locate the next object byte from committed loader progress. */
	at = x->origin + (x->length - l->left);
	if (x->view.id != 0u &&
	    (at < x->view_at || at - x->view_at >= x->view.length)) {
		(void)vfree(&x->view);
	}
	/* Phase 3 — Prepare a new clipped view only when no covering descriptor remains. */
	if (x->view.id == 0u) {
		uint32_t want = l->left;

		if (want > 0xFFFFu) {
			want = 0xFFFFu; /* the zone clips it */
		}
		result = xview(x->handle, at, (unsigned int)want, x->zone,
			       &x->view);
		if (result < 0) {
			return result;
		}
		x->view_at = at;
	}
	/* Phase 4 — Activate and expose the remaining mapped window to this step. */
	result = vopen(&x->view);
	if (result < 0) {
		return result;
	}
	{
		uint16_t into = (uint16_t)(at - x->view_at);

		l->dst = (uint8_t *)x->view.ptr + into;
		*room = (uint16_t)(x->view.length - into);
	}
	return 0;
}

/**
 * Initialize the embedded nonempty resource range, then borrow the
 * object/zone and install the window callback with id zero. Caller must
 * cancel any prior load first, bound object destination arithmetic and
 * retain container/object lifetime through completion/cancel.
 */
int kres_xload_begin(struct kres_xload *x, const kres_resource *r,
		     uint32_t offset, uint32_t length, unsigned int handle,
		     uint32_t at, unsigned char zone, unsigned char flags)
{
	int result = kres_load_range(&x->load, r, offset, length);

	if (result < 0) {
		return result;
	}
	x->handle = handle;
	x->origin = at;
	x->length = length;
	x->view_at = 0u;
	x->zone = zone;
	x->flags = flags;
	x->view.id = 0u;
	x->load.window = xload_window;
	return 0;
}

/**
 * Run a step, then reopen its view and publish the first delivered byte
 * only after successful activation. Use KEEP for the final step; caller
 * closes the shown view before any next step/cancel. Reopen failure does
 * not undo committed load progress or bytes and leaves *data untouched.
 *
 * Implementation walkthrough:
 * 1. Commit a bounded load step before attempting to show its bytes.
 * 2. Reopen only a retained prepared descriptor; refusal cannot undo
 * progress.
 * 3. Publish the first byte after activation, leaving closure to the
 * caller.
 */
int kres_xload_show(struct kres_xload *x, uint16_t max,
		    const uint8_t **data)
{
	/* Phase 1 — Commit a bounded load step before attempting to show its bytes. */
	int got = kres_load_step(&x->load, max);
	int result;

	/* Phase 2 — Reopen only a retained prepared descriptor; refusal cannot undo progress. */
	if (got > 0) {
		result = vopen(&x->view);
		if (result < 0) {
			return result;
		}
	/* Phase 3 — Publish the first byte after activation, leaving closure to the caller. */
		*data = x->load.dst - got;
	}
	return got;
}

/**
 * Open one logical resource, refuse sizes above max or 32767, and load
 * nonempty contents through temporary view steps. Zero-sized resources need
 * no view. Cleanup calls are attempted with ignored statuses; errors can
 * follow partial destination writes.
 *
 * Implementation walkthrough:
 * 1. Borrow the named resource before checking destination capacity.
 * 2. Refuse unrepresentable/oversized results before preparing views.
 * 3. Load through temporary windows, preserving partial bytes on error.
 * 4. Close the logical descriptor; ignore cleanup results as implemented.
 */
int kres_xget(kres_container *c, const char *name, unsigned int handle,
	      uint32_t at, uint16_t max, unsigned char zone)
{
	kres_resource r;
	struct kres_xload x;
	/* Phase 1 — Borrow the named resource before checking destination capacity. */
	int result = kres_get(c, name, &r, KRES_OPEN_READ);

	if (result < 0) {
		return result;
	}
	/* Phase 2 — Refuse unrepresentable/oversized results before preparing views. */
	if (r.used_bytes > (uint32_t)max || r.used_bytes > 0x7FFFu) {
		result = -KOS_ENOSPC;
	} else if (r.used_bytes != 0u) {
	/* Phase 3 — Load through temporary windows, preserving partial bytes on error. */
		result = kres_xload_begin(&x, &r, 0u, r.used_bytes, handle, at,
					  zone, 0u);
		while (result > 0 || (result == 0 && x.load.left != 0u)) {
			result = kres_load_step(&x.load, 0x7FFFu);
		}
		if (result < 0) {
			(void)kres_load_cancel(&x.load);
		} else {
			result = (int)r.used_bytes;
		}
	}
	/* Phase 4 — Close the logical descriptor; ignore cleanup results as implemented. */
	(void)kres_rclose(&r);
	return result;
}
