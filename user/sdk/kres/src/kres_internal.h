/* KRES core internal state (private; not installed).
 *
 * One container context with one backing file, opened through the
 * installed `struct kres_io` adapter, and multiple in-process logical
 * resource descriptors.  A read-only container reads its sorted catalog
 * through a one-record cache; a writable container (and the sealed
 * builder) keeps its whole catalog in the installed catalog store.
 */

#ifndef KRES_INTERNAL_H
#define KRES_INTERNAL_H

/* The hosted <string.h> on the host, the SDK's klibc subset on the
 * target (--nostdinc: no hosted headers exist there). */
#if defined(__SDCC)
#include "klibc/string.h"
#else
#include <string.h>
#endif

#include "kos/errno.h"
#include "kos/kres.h"

#include "kres_layout.h"

/* The one shared I/O buffer: 512 bytes, never one per resource. */
/**
 * Singleton512-byte scratch used by core and adapters. All KRES operations
 * are serialized; callbacks must not reenter it.
 */
extern uint8_t kres_shared[KRES_RECORD_SIZE];

/* A whole zero record in const storage: the file-extension writes. */
/**
 * Immutable 512-byte zero source for extension/initialization, separate
 * from shared caller staging.
 */
extern const uint8_t kres_zero_page[KRES_RECORD_SIZE];

/* The platform adapter, installed before kres_open. */
/**
 * Borrowed installed I/O table; it and callbacks remain live throughout
 * containers/builds. Installation requires quiescent callers.
 */
extern const struct kres_io *kres_io;

/* The installed per-process context (kres_install). */
/**
 * Borrowed stable installed context used by builder/creation/verification
 * and filesystem maintenance.
 */
extern void *kres_ctx;

/* The catalog store (kres_install_mut; NULL after a read-only
 * install). */
/**
 * Borrowed writable catalog-store table; NULL after plain install, which
 * does not clear mutation hooks.
 */
extern const struct kres_cache *kres_cache;

/**
 * Borrowed kres_create_hook callback slot. Installed by the mutation or
 * cache member before use; plain install does not clear it. Calls are
 * serialized with shared KRES state and the owning member/context remains
 * live.
 */
extern int (*kres_create_hook)(const char *path);
/**
 * Borrowed kres_flush_hook callback slot. Installed by the mutation or
 * cache member before use; plain install does not clear it. Calls are
 * serialized with shared KRES state and the owning member/context remains
 * live.
 */
extern int (*kres_flush_hook)(kres_container *c);

/* The catalog cache (installed by kres_cache_catalog, so a program
 * that caches no catalog links none of it): entry `index` of a cached
 * container in the 64-byte entry form, and the lookup of `name`
 * (kres_find's answer). */
/**
 * Borrowed packed-catalog entry callback installed by cache construction.
 * c is a live cached container, index a valid catalog index. Returns NULL on
 * span failure or borrowed singleton expanded entry bytes until another cache
 * miss/build. Installation and calls are serialized with shared scratch.
 */
extern const uint8_t *(*kres_catalog_hook)(kres_container *c,
					    uint16_t index);
/**
 * Borrowed kres_catalog_find_hook callback slot. Installed by the mutation
 * or cache member before use; plain install does not clear it. Calls are
 * serialized with shared KRES state and the owning member/context remains
 * live.
 */
extern uint16_t (*kres_catalog_find_hook)(kres_container *c,
					  const char *name,
					  uint8_t name_length);

/* --- shared internals -------------------------------------------------- */

/* The byte offset of a record number. */
/**
 * Convert a caller-bounded record number to 32-bit byte offset by 512;
 * argument is evaluated once.
 */
#define kres_record_offset(record) ((uint32_t)(record) * KRES_RECORD_SIZE)

/* The longest path the core buffers (compaction's swap and recovery
 * spellings); the KonaOS edition's own limit is 127 bytes plus NUL. */
#define KRES_PATH_MAX 160u

/* No entry: kres_find's miss. */
#define KRES_NO_ENTRY 0xFFFFu

/**
 * Move exactly one 512-byte record per adapter call. Negative errors
 * propagate; short reads return completed-record count and short writes
 * EIO. Partial current-record bytes can already change storage.
 */
int kres_io_blocks(void *ctx, uint8_t *buffer, uint16_t count,
		   int writing);

/**
 * Seek to record*512 and delegate complete record transfers. Caller
 * supplies count*512 directly writable bytes and valid installed adapter;
 * result counts records, not bytes.
 */
int kres_read_records_at(void *ctx, uint32_t record, uint8_t *dst,
			 uint16_t count);

/**
 * Validate magic/version/CRC/flags and dual-or-sealed catalog geometry,
 * then fill container fields. A late capacity refusal can follow copied
 * extent fields; reserved trailing bytes and resource extents are checked
 * by kres_verify rather than this parser.
 */
int kres_header_parse(const uint8_t *header, kres_container *out);

/**
 * Serialize container metadata into a zeroed 512-byte header and append its
 * CRC. Caller supplies output storage and already validated format state;
 * there is no I/O or ownership transfer.
 */
void kres_header_emit(const kres_container *c, uint8_t *header);

/**
 * Zero and emit one 64-byte wire entry from caller-validated name and
 * extent values. name_length must fit 48; the helper does not validate
 * bounds or geometry.
 */
void kres_entry_emit(uint8_t *entry, const uint8_t *name,
		     uint8_t name_length, uint32_t start,
		     uint32_t allocated, uint32_t used);

/**
 * Expand a wire entry into caller info, clamping copied name length to 48
 * and appending NUL. This conversion does not validate the entry;
 * flags/extent values are copied as supplied.
 */
void kres_entry_info(const uint8_t *entry, struct kres_info *out);

/**
 * Accept a terminated nonempty name of at most 48 bytes; return its length
 * or FFFFh for NULL/empty/too long. No path normalization or character
 * folding occurs.
 */
uint16_t kres_name_check(const char *name);

/**
 * Compare explicit unsigned name bytes with a catalog entry, proper
 * prefixes first. Caller supplies valid lengths; return
 * negative/zero/positive ordering without locale or case folding.
 */
int kres_name_order(const uint8_t *name, uint8_t length,
		    const uint8_t *entry);

/**
 * Read an entry from published packed cache, mutable catalog store or
 * singleton file-record cache in that order. Returned storage is borrowed
 * until the next cache operation unless it is caller scratch; failure
 * returns NULL. Caller validates index and container lifetime.
 */
const uint8_t *kres_entry_at(kres_container *c, uint16_t index,
			     uint8_t *scratch);

/**
 * Binary-search sorted catalog entries and return one for match or zero
 * plus insertion position. Entry-access failure becomes EIO; pos is written
 * only on a completed search.
 */
int kres_search(kres_container *c, const char *name, uint8_t length,
		uint16_t *pos);

/**
 * Use a published cached hash lookup or binary search and return
 * index/FFFFh. All lookup errors collapse to the miss sentinel, so callers
 * cannot distinguish missing from failed storage access.
 */
uint16_t kres_find(kres_container *c, const char *name,
		   uint8_t name_length);

/**
 * Acquire an entry and copy 64 bytes into caller output unless already
 * there. NULL entry access becomes EIO; caller validates index and output
 * capacity.
 */
int kres_entry_get(kres_container *c, uint16_t index, uint8_t *out);

/**
 * Invalidate the singleton read-only record cache only when its owner
 * matches c. Storage is static and no file operation occurs.
 */
void kres_record_cache_drop(const kres_container *c);

/**
 * Copy catalog extent metadata into a zeroed caller resource, inheriting
 * container writability regardless of get flags. Caller provides writable r
 * and valid index; errors leave r untouched until entry acquisition
 * succeeds.
 */
int resource_fill(kres_container *c, uint16_t index, kres_resource *r);

/**
 * Validate an open nonempty resource subrange before initializing loader
 * progress. The container is borrowed; its backing extent must remain
 * stable until completion/cancel. A refusal leaves l untouched.
 */
int kres_load_range(struct kres_load *l, const kres_resource *r,
		    uint32_t offset, uint32_t length);

/**
 * Open/create a path using installed context, initialize dual catalog areas
 * and close on every checked outcome. Earlier initialization errors take
 * precedence over ignored close errors; output may be partially
 * overwritten.
 */
int kres_create_sized(const char *path, uint16_t catalog_records);

#endif /* KRES_INTERNAL_H */
