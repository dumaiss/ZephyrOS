/* KRES: the KonaOS edition's install pieces (libkres).
 *
 * The platform glue installs one of the two io tables once, before the
 * first container call:
 *
 * - readers: kres_install(&kres_io_konaos_read, &ctx) — no mutation
 *   member and no XMEM is linked; lookups read the sorted catalog one
 *   512-byte record at a time;
 * - writers: kres_install_mut(&kres_io_konaos, &kres_cache_xmem,
 *   &ctx) — the full adapter, the mutation machinery and the XMEM
 *   catalog store.
 *
 * The catalog store holds a writable container's (or the builder's)
 * whole catalog in 16 KiB XMEM chunks of 256 entries, allocated as the
 * catalog grows; release attempts to free them at close, ignoring free errors.
 */

#ifndef KOS_KRES_KONAOS_H
#define KOS_KRES_KONAOS_H

#include "kos/kres.h"

/* The read side: open/close/size/read/seek/sync; the mutation-side
 * slots are NULL. */
/**
 * Immutable borrowed read adapter table. Mutation callbacks are NULL;
 * table/slot state is process-local.
 */
extern const struct kres_io kres_io_konaos_read;

/* The full adapter, over the SDK file API.  A write beyond the
 * physical end extends the file with zero records; `truncate` shrinks
 * only; the compaction swap names map to 8.3. */
/**
 * Immutable full SDK-file adapter table. Read caps one descriptor, write
 * does not split; mutation requires writable provider support.
 */
extern const struct kres_io kres_io_konaos;

/* The catalog store in XMEM: up to 16 chunks of 16 KiB (4,096
 * entries) per store, two stores (a compaction's source and target). */
/**
 * Immutable XMEM catalog backend table for two stores of at most 16
 * chunks/4096 entries each. Release ignores xfree errors.
 */
extern const struct kres_cache kres_cache_xmem;

/* The catalog cache in an XMEM object (kres_cache_catalog): `ctx` is
 * a struct kres_xspan naming the object and the cache's first byte in
 * it; kres_catalog_bytes gives the size to allocate.  kres_span_xmem
 * reaches it by xread/xwrite.  On Zephyr-80 Mk 2 kres_span_xview also
 * shows it through views the span prepares in the caller's data zone
 * `zone` (one at a time, with close/free attempted before return), so the cache
 * is built in place: the catalog read straight into the object in
 * multi-record reads and the hash table entered there.  struct kview
 * is kos.h's (kos/xmem.h): include kos.h first. */
/**
 * Caller-owned XMEM cache context borrowing handle/base/zone. Start with no
 * owned view; map overwrites view metadata and unmap attempts close/free.
 * Caller bounds native 24-bit base arithmetic and object capacity and
 * retains object through cache use.
 */
struct kres_xspan {
	unsigned int handle;
	uint32_t base;
	unsigned char zone;
	struct kview view;
};

/**
 * Immutable borrowed object-copy span table with no mapping callbacks;
 * xspan owns its object lifetime.
 */
extern const struct kres_span kres_span_xmem;

/**
 * Immutable mapped object span table; each map owns one prepared/active
 * view until unmap attempts close/free.
 */
extern const struct kres_span kres_span_xview;

/* The stepwise loader into an XMEM object (Zephyr-80 Mk 2): `length`
 * bytes of `r` from `offset` go to the object `handle` from byte `at`,
 * through a view the loader prepares in the caller's data zone `zone`.
 * Each step opens the view, reads and closes it (it never crosses the
 * view's end), so the zone shows between steps what it showed before;
 * the load prepares the next view when it reaches the end of one and
 * frees it at the end or at kres_load_cancel.  The view is one of the
 * system's views while the load runs.  Steps and cancel are
 * kres_load_step(&x->load, max) and kres_load_cancel(&x->load).
 *
 * Between steps `view` is prepared and closed, and x->load.dst is the
 * view address past the last step's bytes: the caller opens the view
 * (vopen(&x->view)) to read what the step loaded, e.g. to upload it,
 * and closes it before the next step.  `flags` KRES_XLOAD_KEEP keeps
 * the view after the step that completes the load, so the last step's
 * bytes are read the same way; kres_load_cancel then frees it. */
/**
 * Caller-owned loader with embedded core descriptor first, enabling the
 * window callback cast. Borrow handle/zone and keep all destination
 * arithmetic in bounds. view_at identifies prepared metadata; KEEP retains
 * a closed descriptor after final step. Caller closes any separately shown
 * view before step/cancel and releases object only after view cleanup.
 */
struct kres_xload {
	struct kres_load load;   /* first: the core's descriptor */
	unsigned int handle;
	uint32_t origin;         /* the object offset of the first byte */
	uint32_t length;
	uint32_t view_at;        /* the object offset the view starts at */
	unsigned char zone;
	unsigned char flags;
	struct kview view;
};

#define KRES_XLOAD_KEEP 0x01u   /* keep the view after the last step */

/**
 * Initialize the embedded nonempty resource range, then borrow the
 * object/zone and install the window callback with id zero. Caller must
 * cancel any prior load first, bound object destination arithmetic and
 * retain container/object lifetime through completion/cancel.
 * @param[in,out] x Caller-owned XMEM loader state; close/cancel prior
 * ownership before reuse.
 * @param[in] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] offset Resource-relative absolute byte offset; no wrap of the
 * selected range.
 * @param[in] length Nonzero resource range byte count, bounded by the
 * borrowed resource and destination.
 * @param[in] handle Live caller-owned XMEM object; this operation does not
 * free the object.
 * @param[in] at Destination/source object byte offset as declared;
 * base+extent must not wrap native 24-bit bounds.
 * @param[in] zone Caller-reserved DATA zone for temporary view activation.
 * @param[in] flags Only the documented open/policy/window flags for this
 * operation.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid/empty/out-of-resource span; destination object/view validity is checked later by step.
 */
int kres_xload_begin(struct kres_xload *x, const kres_resource *r,
		     uint32_t offset, uint32_t length, unsigned int handle,
		     uint32_t at, unsigned char zone, unsigned char flags);

/**
 * Run a step, then reopen its view and publish the first delivered byte
 * only after successful activation. Use KEEP for the final step; caller
 * closes the shown view before any next step/cancel. Reopen failure does
 * not undo committed load progress or bytes and leaves *data untouched.
 * @param[in,out] x Caller-owned XMEM loader state; close/cancel prior
 * ownership before reuse.
 * @param[in] max Maximum bytes in this step, in the range 1..32767.
 * @param[out] data Receives the first loaded byte pointer only after
 * successful view activation.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_EINVAL Invalid core step parameters or invalid descriptor reopening; other activation/read errors propagate.
 */
int kres_xload_show(struct kres_xload *x, uint16_t max,
		    const uint8_t **data);

/**
 * Open one logical resource, refuse sizes above max or 32767, and load
 * nonempty contents through temporary view steps. Zero-sized resources need
 * no view. Cleanup calls are attempted with ignored statuses; errors can
 * follow partial destination writes.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] name Readable NUL-terminated resource name of 1..48 unsigned
 * bytes.
 * @param[in] handle Live caller-owned XMEM object; this operation does not
 * free the object.
 * @param[in] at Destination/source object byte offset as declared;
 * base+extent must not wrap native 24-bit bounds.
 * @param[in] max Destination byte capacity; resource length must also fit
 * 32767.
 * @param[in] zone Caller-reserved DATA zone for temporary view activation.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_ENOENT Missing resource or collapsed lookup failure.
 * @retval -KOS_ENOSPC Resource exceeds max or 32767; open/read/view errors otherwise propagate.
 */
int kres_xget(kres_container *c, const char *name, unsigned int handle,
	      uint32_t at, uint16_t max, unsigned char zone);

#endif /* KOS_KRES_KONAOS_H */
