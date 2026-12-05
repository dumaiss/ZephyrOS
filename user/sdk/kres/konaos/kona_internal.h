/* KRES KonaOS edition: private glue between the adapter members (not
 * installed). */

#ifndef KRES_KONA_INTERNAL_H
#define KRES_KONA_INTERNAL_H

/**
 * Open the mapped SDK path, then associate its handle with an existing/free
 * context slot. Slot exhaustion attempts close and reports EBUSY;
 * replacement attempts close of the previous handle. Those close failures
 * are ignored.
 */
int kres_kona_open(void *ctx, const char *path, unsigned int flags);
/**
 * Attempt close of the matching handle and clear its slot even on failure.
 * An absent context succeeds; clearing means failed close cannot be retried
 * through this slot.
 */
int kres_kona_close(void *ctx);
/**
 * Seek the borrowed handle to END and return that position through nonnull
 * out. This changes shared file position; negative seek results propagate.
 */
int kres_kona_size(void *ctx, uint32_t *out);
/**
 * Read at most one 4096-byte IPC descriptor and return its byte count or
 * error. Larger requests deliberately return a short count for the core's
 * continuation loop.
 */
int kres_kona_read(void *ctx, void *dst, unsigned int size);
/**
 * Seek the borrowed handle to the requested absolute offset and reduce
 * nonnegative positions to success. Native signed-long offset
 * representability is a caller obligation.
 */
int kres_kona_seek(void *ctx, uint32_t offset);
/**
 * Forward sync through the context's borrowed handle; missing context
 * returns EIO.
 */
int kres_kona_sync(void *ctx);

/**
 * Resolve the SDK handle for an open adapter context, or EIO when no slot
 * owns that identity. The handle is borrowed, not duplicated.
 */
int kres_kona_handle(void *ctx);

/**
 * Copy an ordinary path, or map an appended ~/# swap suffix into an 8.3
 * basename (temporary ~ becomes $). Caller supplies a terminated path and
 * sufficient nonoverlapping output space; no capacity argument bounds the
 * copy.
 */
/**
 * Short-extension limitation: the extension-copy length includes the appended
 * suffix when fewer than three extension bytes precede it. For example,
 * a.x~ maps to a$.x~ and a.xy~ maps to a$.xy~; a.xyz~ maps to a$.xyz.
 * Truncated stems/extensions may collide. This helper bounds neither output
 * capacity nor path length; callers supply valid buffers and paths.
 */
void kres_kona_map_swap_name(char *out, const char *path);

#endif /* KRES_KONA_INTERNAL_H */
