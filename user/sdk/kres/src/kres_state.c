/* KRES shared adapter/workspace state. Separate from header/catalog helpers:
 * a reference to this resident data must not pin those helpers' code. */
#include "kres_internal.h"

/* The one shared I/O buffer: 512 bytes, never one per resource. */
/**
 * Singleton512-byte scratch used by core and adapters. All KRES operations
 * are serialized; callbacks must not reenter it.
 */
uint8_t kres_shared[KRES_RECORD_SIZE];

/* The platform adapter and catalog store, installed once by the
 * platform glue before the first call. */
/**
 * Borrowed installed I/O table; it and callbacks remain live throughout
 * containers/builds. Installation requires quiescent callers.
 */
const struct kres_io *kres_io;
/**
 * Borrowed writable catalog-store table; NULL after plain install, which
 * does not clear mutation hooks.
 */
const struct kres_cache *kres_cache;
/**
 * Borrowed stable installed context used by builder/creation/verification
 * and filesystem maintenance.
 */
void *kres_ctx;

/* The mutation-side entry points the read path reaches without linking
 * the mutation member: kres_open's create-on-missing fallback and
 * kres_close's flush.  kres_install_mut installs both, so a program
 * that links no mutation member keeps the read path self-contained
 * (design §8, "Library size"). */
/**
 * Mutation-member create callback, installed by kres_install_mut. Borrows
 * the terminated path; returns 0/negative creation status. Plain install
 * retains this slot; use only with the matching live adapter/context.
 */
int (*kres_create_hook)(const char *path);
/**
 * Mutation-member flush callback for a borrowed open writable container.
 * Returns 0 or the first commit/provider error; partial disk writes may
 * precede refusal. Plain install does not clear the slot.
 */
int (*kres_flush_hook)(kres_container *c);
/**
 * Packed-cache entry callback installed by successful cache construction.
 * Borrows live cached container/index; returns NULL or singleton expanded
 * entry bytes until another miss/build. Calls serialize shared scratch.
 */
const uint8_t *(*kres_catalog_hook)(kres_container *c, uint16_t index);
/**
 * Packed-cache lookup callback installed by successful cache construction.
 * Borrows container/name/explicit name length and returns entry index or
 * FFFFh for miss or storage failure. Plain install does not clear it.
 */
uint16_t (*kres_catalog_find_hook)(kres_container *c, const char *name,
				   uint8_t name_length);

/**
 * Store borrowed adapter/context pointers and clear the catalog-store
 * pointer. This does not clear existing mutation hooks or validate table
 * contents; install once before use and retain tables/context for all
 * operations.
 */
void kres_install(const struct kres_io *io, void *ctx)
{
	kres_io = io;
	kres_cache = (const struct kres_cache *)0;
	kres_ctx = ctx;
}

