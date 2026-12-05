/* KRES named-resource API. The portable core serializes access through
 * borrowed adapter/store tables and singleton scratch. Resources are
 * contiguous 512-byte-record extents with a sorted catalog. Mutable commit
 * orders payload sync, inactive catalog sync and selecting header sync; in-
 * place payload writes are not transactional and durability depends on the
 * adapter/filesystem. Sealed containers are read-only. Return values are
 * call-specific counts/status or negated errors; target counts must fit
 * signed int. Source contracts below define actual cleanup and partial
 * effects.
 */

#ifndef KOS_KRES_H
#define KOS_KRES_H

#include "kos/types.h"

/* Format constants (docs/kres-sdk-design.md §4). */
#define KRES_RECORD_SIZE     512u
#define KRES_ENTRIES_PER_RECORD 8u
#define KRES_NAME_MAX        48u
#define KRES_RESOURCE_MAX    65535u /* the 16-bit resource count       */
#define KRES_RECORD_LIMIT    65535u

/* Open flags. */
#define KRES_OPEN_READ   0x01u /* existing container, read path      */
#define KRES_OPEN_WRITE  0x02u /* existing container, mutation       */
#define KRES_OPEN_CREATE 0x04u /* create an empty container if the
				  file is missing (with WRITE)        */

/* Compaction policies (kres_compact). */
#define KRES_TIGHT 0x01u /* copy only the used records               */
#define KRES_SEAL  0x02u /* rebuild as a sealed container            */

/* KRES-specific errors, returned negated.  Common conditions use the
 * KOS codes (kos/errno.h): bad names and bounds KOS_EINVAL, duplicate
 * names KOS_EEXIST, missing resources KOS_ENOENT, sealed mutations
 * KOS_EROFS, adapter failures KOS_EIO, exhausted storage KOS_ENOSPC. */
#define KRES_E_FULL   0x30 /* the 65,536th resource                 */
#define KRES_E_RECLIM 0x31 /* the 65,535-record limit               */
#define KRES_E_BAD    0x32 /* not a valid KRES file                 */
#define KRES_E_GROW   0x33 /* a growth request cannot be satisfied  */

/* One catalog entry, as kres_stat and the iterator report it. */
/**
 * Caller-owned resource metadata result. Name is NUL-terminated;
 * lengths/extents are decoded values, not a packed disk entry.
 */
struct kres_info {
	uint8_t name[KRES_NAME_MAX + 1u]; /* NUL-terminated */
	uint8_t name_length;       /* 1..48 */
	uint8_t flags;             /* zero */
	uint8_t reserved;
	uint32_t used_bytes;
	uint32_t allocated_records;
};

/**
 * Borrowed adapter vtable retained for all core operations. read/write
 * return transferred byte counts (zero read is EOF), other callbacks return
 * zero or negative error; positive counts must not exceed requests.
 * Callbacks share stable ctx identity/file position and must not reenter
 * shared core state. Required mutation callbacks must exist before
 * mutation/builder use.
 */
struct kres_io {
	/* All callbacks borrow ctx and serialize backing-file position.
	 * read/write return bounded byte counts or negative errors; the
	 * remaining callbacks return zero or a negative error. */
	/** Borrow path/flags and associate one backing file with stable ctx;0 or negative error. */
	int (*open)(void *ctx, const char *path, unsigned int flags);
	/** Attempt ctx backing-file release;0 or negative error. Backend may discard local state on failure. */
	int (*close)(void *ctx);
	/** Write file byte length to out;0 or negative error. Adapter may change cursor. */
	int (*size)(void *ctx, uint32_t *out);
	/** Write up to size bytes into buf; return 0 EOF, positive<=size, or negative error. */
	int (*read)(void *ctx, void *buf, unsigned int size);
	/** Read size bytes from buf; return transferred bytes<=size or negative error; partial output may precede error. */
	int (*write)(void *ctx, const void *buf, unsigned int size);
	/** Set backing cursor absolutely;0 or negative error; core does not own an independent cursor. */
	int (*seek)(void *ctx, uint32_t absolute_offset);
	/** Request persistence of preceding output;0 or negative error, with actual durability defined by adapter/storage. */
	int (*sync)(void *ctx);
	/** Set/shrink physical length as adapter permits; core uses zero writes to extend.0 or negative error. */
	int (*truncate)(void *ctx, uint32_t length);
	/** Borrow both paths and rename through provider;0 or negative error, no universal atomicity promise. */
	int (*rename)(void *ctx, const char *from, const char *to);
	/** Borrow path and attempt removal;0 or negative error; maintenance may ignore this result. */
	int (*unlink)(void *ctx, const char *path);
};

typedef struct kres_container kres_container;
typedef struct kres_resource kres_resource;

/* Byte access to memory the caller provides for the catalog cache
 * (kres_cache_catalog): `get` copies `len` bytes at `offset` into
 * `dst`, `put` stores them; both return 0 or a negated error.  `map`
 * (NULL when the memory cannot be shown) shows the bytes from `offset`
 * for plain access: their address, with *len, in the bytes wanted, out
 * the bytes shown (1 to the wanted), or NULL; `unmap` ends the shown
 * bytes before the next map or get/put.  With `map` the cache is built
 * in place: the catalog read straight into the shown memory in
 * multi-record reads, the hash table entered there.
 * kres_span_mem reaches plain memory (ctx: its first byte); the
 * KonaOS edition adds an XMEM object (kos/kres_konaos.h). */
/**
 * Borrowed cache-memory vtable. get/put copy exact requested bytes with
 * zero/negative status. map clips *len to 1..requested and returns a
 * writable pointer until unmap; no mapped pointer survives unmap or another
 * operation. Both map/unmap are supplied together or neither. Caller owns
 * capacity, stable backing bytes and lifetime.
 */
struct kres_span {
	int (*get)(void *ctx, uint32_t offset, void *dst, uint16_t len);
	int (*put)(void *ctx, uint32_t offset, const void *src, uint16_t len);
	uint8_t *(*map)(void *ctx, uint32_t offset, uint16_t *len);
	void (*unmap)(void *ctx);
};

/**
 * Immutable plain-memory span table; caller owns capacity/lifetime and
 * target 16-bit offset addressability.
 */
extern const struct kres_span kres_span_mem;

/* --- container and resource state ----------------------------------------
 *
 * The field layout below is private: callers allocate the descriptors
 * and pass pointers, but only the library reads or writes the fields.
 * A descriptor is valid until its kres_close/kres_rclose, or until the
 * containing descriptor is closed.  Record numbers fit 16 bits (the
 * 65,535-record limit is checked at open). */

/**
 * Caller-allocated private-state descriptor, not a packed wire layout. Core
 * owns fields while opened; resources/iterators/loads borrow it and must
 * stop before close. Adapter slot identity uses its address. Only
 * serialized foreground operations are supported; dirty working catalog and
 * on-disk committed generation differ.
 */
struct kres_container {
	void *io_ctx;            /* the adapter's per-open context      */
	uint8_t opened;          /* an open succeeded                   */
	uint8_t sealed;          /* the SEALED header flag              */
	uint8_t writable;        /* opened with KRES_OPEN_WRITE         */
	uint8_t dirty;           /* catalog/header changes pending      */
	uint32_t generation;     /* committed generation                */
	uint32_t next_record;    /* the allocation mark                 */
	uint16_t resource_count; /* live catalog entries                */
	uint8_t active_area;     /* 0 = catalog A, 1 = catalog B        */
	uint16_t catalog_start[2];   /* the two catalog extents (a sealed */
	uint16_t catalog_records[2]; /* container uses A only)            */
	uint16_t epoch;          /* bumped when catalog entries move    */
	uint32_t file_size;      /* backing file length                 */
	uint8_t catalog_width;   /* a cached entry's bytes (0: unknown) */
	uint16_t catalog_mask;   /* the cache's hash slots - 1          */
	const struct kres_span *catalog_span; /* the cached catalog,  */
	void *catalog_ctx;                    /* NULL: not cached     */
};

/**
 * Caller-allocated logical cursor/extent snapshot borrowing a container; no
 * independent handle is owned. Core owns fields until rclose; parent must
 * remain open and stable. epoch repairs catalog index by start record for
 * mutations, without making independent descriptor snapshots coherent after
 * relocation/deletion.
 */
struct kres_resource {
	kres_container *container;
	uint8_t open;
	uint8_t writable;    /* open for write */
	uint16_t entry_index; /* the entry's position at `epoch` */
	uint16_t epoch;
	uint32_t start_record;
	uint32_t allocated_records;
	uint32_t used_bytes;
	uint32_t cursor;     /* logical byte offset */
};

/* The catalog walk, in name order. */
/**
 * Caller-owned sorted-catalog cursor borrowing its container. No
 * snapshot/epoch tracking protects against mutation during iteration.
 */
struct kres_iter {
	kres_container *container;
	uint16_t index;
};

/* What kres_verify found: the live resource extents, the catalog
 * extents (both areas of a mutable container) and the records below
 * the allocation mark that neither references (abandoned, reclaimed by
 * compaction). */
/**
 * Caller-owned verification accounting output, written only after all
 * passes succeed. Live/catalog/abandoned record totals partition the
 * allocation mark excluding the header.
 */
struct kres_usage {
	uint16_t resources;
	uint32_t catalog_capacity;  /* entries the active catalog holds */
	uint32_t next_record;
	uint32_t live_records;
	uint32_t catalog_records;
	uint32_t abandoned_records;
};

/* --- container -------------------------------------------------------- */

/* The catalog store: the working copy of a writable container's
 * catalog (and of the sealed builder's), reached through a small
 * interface so the host backs it with memory (kres_cache_mem) and the
 * KonaOS edition with XMEM.  Every call is keyed by `ctx`.
 *
 *   load(ctx, start, count)   start a store holding the `count` entries
 *                             of the catalog at record `start` (count 0
 *                             starts an empty store);
 *   entry(ctx, index, out)    copy entry `index` into the 64-byte `out`;
 *   put(ctx, index, entry)    replace entry `index`;
 *   insert(ctx, index, count) open a slot at `index` among `count`
 *                             entries (its bytes are then put);
 *   remove(ctx, index, count) close the slot at `index`;
 *   store(ctx, start, count)  write the `count` entries as whole records
 *                             at record `start`, the final record
 *                             zero-padded;
 *   release(ctx)              drop the store.
 *
 * All return 0 or a negated error; a store that cannot grow answers
 * -KOS_ENOSPC.  No backend pointer escapes.  Read-only containers do
 * not use it: they read the catalog one record at a time. */
/**
 * Borrowed working-catalog store vtable keyed by stable ctx. All callbacks
 * return zero/negative status. entry/put use 64 bytes; insert/remove shift
 * live entries; store writes whole 512-byte records with zero padding.
 * Backends may retain growth/partial movement after failure; release
 * semantics depend on the installed backend.
 */
struct kres_cache {
	int (*load)(void *ctx, uint16_t start, uint16_t count);
	int (*entry)(void *ctx, uint16_t index, uint8_t *out);
	int (*put)(void *ctx, uint16_t index, const uint8_t *entry);
	int (*insert)(void *ctx, uint16_t index, uint16_t count);
	int (*remove)(void *ctx, uint16_t index, uint16_t count);
	int (*store)(void *ctx, uint16_t start, uint16_t count);
	int (*release)(void *ctx);
};

/* The memory backend (kres_cache_mem.c): host heap, two stores. */
/**
 * Immutable host heap catalog backend table; two stores own growable entry
 * arrays.
 */
extern const struct kres_cache kres_cache_mem;

/**
 * Store borrowed adapter/context pointers and clear the catalog-store
 * pointer. This does not clear existing mutation hooks or validate table
 * contents; install once before use and retain tables/context for all
 * operations.
 * @param[in] io Borrowed adapter table whose required callbacks remain
 * valid for all operations.
 * @param[in] ctx Stable borrowed context identity used by the installed
 * callbacks.
 */
void kres_install(const struct kres_io *io, void *ctx);

/**
 * Install borrowed adapter/context/cache pointers and mutation hooks
 * without validating callbacks. Returns zero; tables and context must
 * outlive all operations, and installation is serialized with every
 * container/build call.
 * @param[in] io Borrowed adapter table whose required callbacks remain
 * valid for all operations.
 * @param[in] cache Borrowed writable catalog backend table, retained
 * through every active store.
 * @param[in] ctx Stable borrowed context identity used by the installed
 * callbacks.
 * @return Zero on success, or a negated error as described above.
 */
int kres_install_mut(const struct kres_io *io,
		     const struct kres_cache *cache, void *ctx);

/**
 * Validate install/flags and reset caller descriptor, open without CREATE
 * first, optionally create on ENOENT, then parse header and load writable
 * catalog. Sealed WRITE opens remain read-only. Failure attempts close and
 * clears opened, with cleanup status ignored; this is not the full verify
 * pass.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] path Readable NUL-terminated backing/output path within
 * adapter path limits.
 * @param[in] flags Only the documented open/policy/window flags for this
 * operation.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL NULL container, missing adapter/READ flag or writable open without cache.
 * @retval -KRES_E_BAD Invalid header/catalog geometry or insufficient physical catalog bytes.
 * @retval -KOS_EIO Nonexact header read; other adapter/store errors propagate.
 */
int kres_open(kres_container *c, const char *path, unsigned int flags);
/**
 * Create a mutable container with one record in each catalog area; this
 * uses the installed mutation-capable adapter and can truncate an existing
 * path.
 * @param[in] path Readable NUL-terminated backing/output path within
 * adapter path limits.
 * @return Zero on success, or a negated error as described above.
 */
int kres_create_container(const char *path);
/**
 * Flush writable state, attempt backing close and release its catalog
 * store, drop caches and clear opened regardless of errors. First
 * flush/close error is returned; release and secondary close failures are
 * ignored. Borrowed resource/load/iterator descriptors become unusable.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL NULL or locally closed container; otherwise first flush/close failure propagates.
 */
int kres_close(kres_container *c);
/**
 * Sync written payload, store/sync the inactive catalog, then write/sync a
 * header selecting it and publish clean state. c file_size can grow before
 * success; failed header sync may follow changed disk bytes. Ordered
 * commits depend on adapter durability and do not make in-place payload
 * writes transactional.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid/nonwritable container.
 * @retval -KOS_EROFS Sealed container passed writable guard.
 * @retval -KRES_E_RECLIM Inactive catalog cannot fit below allocation limit; store/provider errors propagate.
 */
int kres_flush(kres_container *c);


/**
 * Validate open container/output/name and WRITE permission, find name and
 * fill a logical descriptor. Lookup errors collapse to ENOENT through
 * kres_find; no file handle is duplicated. Read flags do not revoke
 * inherited container writability.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] name Readable NUL-terminated resource name of 1..48 unsigned
 * bytes.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] flags Only the documented open/policy/window flags for this
 * operation.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid container/output/name.
 * @retval -KOS_EROFS WRITE requested on a nonwritable container.
 * @retval -KOS_ENOENT Name not found, including a lookup storage failure collapsed to miss.
 */
int kres_get(kres_container *c, const char *name, kres_resource *r,
	     unsigned int flags);
/**
 * Validate writable mutable state/name/capacity, reserve a logical extent
 * and insert its sorted entry. On failure reset the append mark and attempt
 * removal after failed put, ignoring removal status; earlier store shifts
 * may remain. Optional r receives a borrowed resource only after insertion
 * succeeds.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] name Readable NUL-terminated resource name of 1..48 unsigned
 * bytes.
 * @param[in] capacity_records Requested reservation in 512-byte records;
 * create requires nonzero.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid container/name, zero reservation or nonwritable mutable container.
 * @retval -KOS_EROFS Container is sealed.
 * @retval -KOS_EEXIST Name already exists.
 * @retval -KRES_E_FULL Resource count limit reached.
 * @retval -KRES_E_RECLIM Record allocation limit reached; store failures otherwise propagate.
 */
int kres_create(kres_container *c, const char *name,
		uint16_t capacity_records, kres_resource *r);
/**
 * Clear an open logical descriptor's flag; NULL/already closed returns
 * EINVAL. No backing handle closes or pending mutation flushes here.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL NULL or already closed resource.
 */
int kres_rclose(kres_resource *r);
/**
 * Read bounded chunks through shared staging, advancing cursor after each
 * positive read. Zero len/NULL/closed input is EINVAL. A later error
 * retains copied bytes and cursor progress; a short read ends the call.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] dst Writable destination with sufficient caller-bounded extent
 * and stable mapping.
 * @param[in] len Byte count of the input/output extent; caller bounds
 * storage and signed target results.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_EINVAL NULL/closed resource, NULL destination or zero length; adapter errors otherwise propagate.
 */
int kres_read(kres_resource *r, void *dst, uint16_t len);
/**
 * Seek once and continue positive short reads directly into caller storage
 * up to used EOF. Cursor advances only after the whole loop exits normally;
 * a later error leaves changed destination bytes with the old cursor.
 * Adapter writes must be valid for the current destination mapping.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] dst Writable destination with sufficient caller-bounded extent
 * and stable mapping.
 * @param[in] len Byte count of the input/output extent; caller bounds
 * storage and signed target results.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_EINVAL NULL/closed resource, NULL destination or zero length; adapter errors otherwise propagate.
 */
int kres_read_direct(kres_resource *r, void *dst, uint16_t len);
/**
 * Require nonempty input and cursor at/before EOF, grow/extend as needed
 * and write staged chunks. Cursor advances after all payload writes; growth
 * or partial physical writes can precede an error, and a final
 * catalog-store error follows descriptor changes.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] src Readable caller bytes, stable and mapped throughout this
 * call.
 * @param[in] len Byte count of the input/output extent; caller bounds
 * storage and signed target results.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_EINVAL Invalid/nonwritable resource, NULL source, zero length or cursor past EOF.
 * @retval -KRES_E_RECLIM Growth exceeds record limit.
 * @retval -KOS_EIO Nonexact payload write; other allocation/store/provider failures propagate.
 */
int kres_write(kres_resource *r, const void *src, uint16_t len);
/**
 * Set an open logical resource cursor to any uint 32 offset, including past
 * EOF. Subsequent reads return EOF; byte writes reject a cursor beyond used
 * length.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] offset Resource-relative absolute byte offset; no wrap of the
 * selected range.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL NULL or closed resource; offsets past EOF are accepted.
 */
int kres_seek(kres_resource *r, uint32_t offset);
/**
 * Change logical length, relocating when capacity is exceeded or zeroing
 * the exposed in-place tail when growing. Shrink retains capacity and
 * clamps cursor. Final entry storage can fail after descriptor/output
 * changes; no full rollback is implemented.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] used_bytes Requested logical byte length, bounded by format
 * record limits.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid/nonwritable resource.
 * @retval -KOS_EIO Nonexact in-place zero-fill; growth/store/provider failures otherwise propagate.
 */
int kres_resize(kres_resource *r, uint32_t used_bytes);
/**
 * Require an open writable resource, retain capacity on non-growth
 * requests, otherwise relocate live bytes into exactly the requested
 * reservation. Cursor is retained; allocation/copy/store errors can have
 * partial effects.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] capacity_records Requested reservation in 512-byte records;
 * create requires nonzero.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid/nonwritable resource; relocation failures otherwise propagate.
 */
int kres_reserve(kres_resource *r, uint16_t capacity_records);

/**
 * Read resource-relative records up to allocation/used EOF, allowing a
 * partial final record. Copy staged bytes directly to caller output; errors
 * can follow an output prefix. Resource cursor is unchanged and target
 * total must fit signed int.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] first_record Resource-relative first record index.
 * @param[in] record_count Number of resource-relative records; caller
 * provides count*512 storage.
 * @param[in] dst Writable destination with sufficient caller-bounded extent
 * and stable mapping.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_EINVAL NULL/closed resource or NULL destination; count zero succeeds after these checks.
 */
int kres_read_records(kres_resource *r, uint16_t first_record,
		      uint16_t record_count, void *dst);
/**
 * Write complete resource-relative records, growing and extending as
 * necessary, then store descriptor metadata. Cursor is unchanged; used
 * length and earlier output can advance before failure. Target signed
 * byte-count representation bounds the useful result.
 * @param[in,out] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] first_record Resource-relative first record index.
 * @param[in] record_count Number of resource-relative records; caller
 * provides count*512 storage.
 * @param[in] src Readable caller bytes, stable and mapped throughout this
 * call.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_EINVAL Invalid/nonwritable resource or NULL source.
 * @retval -KRES_E_RECLIM Record/growth limit exceeded; other growth/I/O/store errors propagate.
 */
int kres_write_records(kres_resource *r, uint16_t first_record,
		       uint16_t record_count, const void *src);


/**
 * Find a named entry and copy its metadata into caller storage. Invalid
 * inputs return EINVAL, lookup miss/error becomes ENOENT, and a later
 * entry-access failure becomes EIO.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] name Readable NUL-terminated resource name of 1..48 unsigned
 * bytes.
 * @param[out] out Writable resource metadata result; name storage is part
 * of the record.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid container/output/name.
 * @retval -KOS_ENOENT Missing name or lookup failure collapsed to miss.
 * @retval -KOS_EIO Entry acquisition failed after lookup.
 */
int kres_stat(kres_container *c, const char *name, struct kres_info *out);
/**
 * Remove the named entry from the mutable working catalog and publish
 * count/epoch/dirty after success. Physical payload is abandoned for later
 * compaction; existing descriptors are not automatically closed.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] name Readable NUL-terminated resource name of 1..48 unsigned
 * bytes.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid container/name or nonwritable mutable container.
 * @retval -KOS_EROFS Container sealed.
 * @retval -KOS_ENOENT Name absent; lookup/store errors otherwise propagate.
 */
int kres_delete(kres_container *c, const char *name);
/**
 * Validate mutable state and both names, find their positions,
 * remove/insert when ordering changes and put the renamed entry.
 * Epoch/dirty are published last; store failures can leave partially
 * shifted working catalog with no rollback.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] old_name Readable existing NUL-terminated resource name of
 * 1..48 bytes.
 * @param[in] new_name Readable replacement NUL-terminated resource name of
 * 1..48 bytes.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid container/name or nonwritable mutable container.
 * @retval -KOS_EROFS Container sealed.
 * @retval -KOS_ENOENT Source absent.
 * @retval -KOS_EEXIST Target exists, including the same name; lookup/store errors otherwise propagate.
 */
int kres_rename(kres_container *c, const char *old_name,
		const char *new_name);
/**
 * Initialize a borrowed open-container iterator at entry zero. Catalog
 * mutation during enumeration is caller-controlled; there is no snapshot or
 * epoch pin.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in,out] it Caller-owned iterator borrowing its open container.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid container/iterator.
 */
int kres_iter_begin(kres_container *c, struct kres_iter *it);
/**
 * Copy the current sorted entry and advance index only after success.
 * Return one for an entry, zero at end, EINVAL for invalid state or EIO for
 * entry access failure.
 * @param[in,out] it Caller-owned iterator borrowing its open container.
 * @param[out] out Writable resource metadata result; name storage is part
 * of the record.
 * @return One for an entry, zero at end, or a negated error.
 * @retval -KOS_EINVAL Invalid iterator/output/parent state.
 * @retval -KOS_EIO Entry acquisition failed.
 */
int kres_iter_next(struct kres_iter *it, struct kres_info *out);

/**
 * Require an open sealed container and output pointer, scan once for packed
 * width if unknown, then return entry-plus-hash bytes. The width is
 * retained in c; this does not allocate or prove caller span capacity.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[out] bytes Writable 32-bit result for required cache bytes.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid/nonsealed container or NULL output.
 * @retval -KRES_E_BAD Unpackable name/16-bit entry extent; adapter errors otherwise propagate.
 */
int kres_catalog_bytes(kres_container *c, uint32_t *bytes);
/**
 * Measure required bytes, withdraw any old published span, build packed
 * entries/hash table in caller storage, then publish hooks/context/span
 * last. Failure leaves partial storage and catalog_span NULL; caller
 * retains ownership of all cache memory.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] span Borrowed byte-access table; callbacks/context/storage
 * outlive the cache.
 * @param[in] ctx Stable borrowed context identity used by the installed
 * callbacks.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL NULL span or invalid/nonsealed container.
 * @retval -KOS_EIO Mapping/table-access failure or early EOF; span/format errors otherwise propagate.
 */
int kres_cache_catalog(kres_container *c, const struct kres_span *span,
		       void *ctx);

/* --- the stepwise loader -----------------------------------------------
 *
 * Loads `length` bytes of an open resource from byte `offset` into
 * `dst` in steps: each kres_load_step reads at most `max` (1 to 32,767)
 * bytes straight into the destination - one seek and the file reads,
 * no staging copy - and returns between steps, so the caller runs its
 * own work (the music) in between.  A step returns the bytes it loaded,
 * 0 once complete, or a negated error. Progress stays at the previous
 * step on read failure, although a destination prefix may have changed.  The load keeps the container's file position to itself:
 * every step seeks, so other reads may run between steps, and the
 * resource's cursor is not touched.  kres_load_cancel ends a load at
 * any point and attempts destination release, ignoring its status; after
 * completion it attempts release of any kept prepared view. The
 * container stays open until the load ends.  The fields are private. */
/**
 * Caller-owned incremental-load state borrowing a stable container extent
 * and destination. Progress commits per successful step; errors may leave
 * destination bytes changed. Window CLOSE/END/RELEASE results are ignored
 * by core. Cancel invalidates progress without certifying acknowledged view
 * cleanup.
 */
struct kres_load {
	kres_container *container;
	uint32_t at;      /* the next byte's file offset */
	uint32_t left;    /* bytes still to load         */
	uint8_t *dst;     /* the next byte's destination */
	/* The destination window (the KonaOS XMEM loader): open shows the
	 * destination of the next byte in `dst` and its room in *room,
	 * close puts the window back, end follows the step that completes
	 * the load (the window frees itself unless it is kept), release
	 * frees it (kres_load_cancel). */
	int (*window)(struct kres_load *l, uint8_t op, uint16_t *room);
};

#define KRES_WINDOW_OPEN    0u
#define KRES_WINDOW_CLOSE   1u
#define KRES_WINDOW_RELEASE 2u
#define KRES_WINDOW_END     3u

/**
 * Require a nonnull caller destination, initialize its nonempty resource
 * subrange and borrow contiguous writable storage for the whole range.
 * Bounds against that destination are caller-owned.
 * @param[in,out] l Caller-owned initialized load descriptor; its parent
 * container stays open.
 * @param[in] r Caller-owned logical resource descriptor borrowing its
 * container; retain parent lifetime.
 * @param[in] offset Resource-relative absolute byte offset; no wrap of the
 * selected range.
 * @param[in] length Nonzero resource range byte count, bounded by the
 * borrowed resource and destination.
 * @param[in] dst Writable destination with sufficient caller-bounded extent
 * and stable mapping.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Invalid resource/load/destination or empty/out-of-range resource span.
 */
int kres_load_begin(struct kres_load *l, const kres_resource *r,
		    uint32_t offset, uint32_t length, void *dst);
/**
 * Open a destination window if present, seek and fill a bounded step, close
 * the window, then commit progress only after all reads succeed. On partial
 * failure bytes may change while at/left/dst retain the prior step
 * position. CLOSE/END statuses are ignored; adapters must bound positive
 * counts.
 * @param[in,out] l Caller-owned initialized load descriptor; its parent
 * container stays open.
 * @param[in] max Maximum bytes in this step, in the range 1..32767.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_EINVAL NULL loader, max outside 1..32767 or noncomplete load without open parent.
 * @retval -KOS_EIO Backing EOF before selected step bytes; window/adapter errors otherwise propagate.
 */
int kres_load_step(struct kres_load *l, uint16_t max);
/**
 * Attempt window RELEASE, then clear progress/container/destination even
 * when release fails. Return EINVAL for NULL, otherwise zero; caller must
 * close a separately shown view first and cannot infer acknowledged
 * cleanup.
 * @param[in,out] l Caller-owned initialized load descriptor; its parent
 * container stays open.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL NULL loader; otherwise zero even when release is refused.
 */
int kres_load_cancel(struct kres_load *l);

/* --- maintenance ------------------------------------------------------ */

/**
 * Borrow a named resource, create/truncate a destination file, copy
 * record-sized chunks and close both paths. Source/read or nonexact output
 * errors retain a partial destination; close failure becomes EIO only if no
 * earlier error. Resource-close status is ignored.
 * @param[in,out] c Caller-owned container descriptor, open for this
 * operation unless this call opens it.
 * @param[in] name Readable NUL-terminated resource name of 1..48 unsigned
 * bytes.
 * @param[in] path Readable NUL-terminated backing/output path within
 * adapter path limits.
 * @return Zero on success, or a negated error as described above.
 */
int kres_extract(kres_container *c, const char *name, const char *path);

/**
 * Build a temporary mutable/sealed container before swapping original to
 * recovery and temporary to original. Checked failures attempt
 * unlink/rename cleanup with ignored statuses; provider atomicity and
 * helper error limitations prevent an unconditional recovery guarantee.
 * @param[in] path Readable NUL-terminated backing/output path within
 * adapter path limits.
 * @param[in] flags Only the documented open/policy/window flags for this
 * operation.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Missing adapter/path, unsupported flags or overlong swap name; helper/provider errors propagate.
 */
int kres_compact(const char *path, unsigned int flags);

/**
 * Open through installed context, validate header/reserved bytes, entry
 * geometry/order and live-extent overlap, then attempt close. Return the
 * validation result while ignoring close status; successful verification
 * depends on a stable file during the pass.
 * @param[in] path Readable NUL-terminated backing/output path within
 * adapter path limits.
 * @param[out] usage Optional writable extent-accounting output; NULL omits
 * it.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Missing adapter/path.
 * @retval -KRES_E_BAD Malformed/truncated header, entry, ordering or overlapping live extents.
 * @retval -KOS_EIO Entry access failure; provider failures otherwise propagate.
 */
int kres_verify(const char *path, struct kres_usage *usage);

/* --- the sealed builder ----------------------------------------------- */

/**
 * Require adapter/cache/path and no active builder, truncate/create the
 * output and write an invalid zero header before loading an empty catalog
 * store. Publish builder state only after setup; failure attempts close but
 * does not remove the file.
 * @param[in] path Readable NUL-terminated backing/output path within
 * adapter path limits.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Missing adapter/cache/path.
 * @retval -KOS_EBUSY Builder already open.
 * @retval -KOS_EIO Nonexact zero-header write; adapter/store errors otherwise propagate.
 */
int kres_build_begin(const char *path);
/**
 * Finish the prior resource before validating the next name, find its
 * sorted insertion point and insert its provisional entry. Duplicate names
 * return EEXIST; entry/store failures may follow prior finalization or
 * catalog shifts.
 * @param[in] name Readable NUL-terminated resource name of 1..48 unsigned
 * bytes.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Builder absent or invalid name.
 * @retval -KOS_EEXIST Duplicate resource name.
 * @retval -KRES_E_FULL Resource count limit; prior-finalization/store errors otherwise propagate.
 */
int kres_build_add(const char *name);
/**
 * Write record-sized chunks from caller storage, padding the final partial
 * record. A prior partial write forbids another write for that entry.
 * Completed records advance builder counters; a later error retains that
 * prefix and physical output.
 * @param[in] src Readable caller bytes, stable and mapped throughout this
 * call.
 * @param[in] len Byte count of the input/output extent; caller bounds
 * storage and signed target results.
 * @return Transferred byte count, zero for the documented empty/completed
 * case, or a negative result; target signed count limits apply.
 * @retval -KOS_EINVAL Builder/resource absent, NULL/empty input or prior partial final record.
 * @retval -KRES_E_RECLIM Record limit reached.
 * @retval -KOS_EIO Nonexact record write; provider errors otherwise propagate.
 */
int kres_build_write(const void *src, uint16_t len);
/**
 * Finish the last resource, store and sync the catalog, then emit/sync the
 * sealed header last. Successful publication releases store and closes
 * output; failures call abort with its cleanup status ignored. Durability
 * depends on adapter sync/storage semantics.
 * @return Zero on success, or a negated error as described above.
 * @retval -KOS_EINVAL Builder absent.
 * @retval -KRES_E_RECLIM Catalog cannot fit; store/provider/finalization failures otherwise propagate.
 */
int kres_build_end(void);
/**
 * Attempt close/release when a build is open, then clear builder flags and
 * count. Return close status; release status is ignored and the output file
 * is retained.
 * @return Zero on success, or a negated error as described above.
 */
int kres_build_abort(void);

#endif /* KOS_KRES_H */
