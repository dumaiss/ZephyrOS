/* KRES core: the catalog cache (libkres member).
 *
 * A sealed container's catalog packed into memory the caller provides:
 * entry i at i * width, width = the longest name + 9 bytes:
 *
 *   [0, n)     the name, zero-padded to n (the longest name's length)
 *   n          the name length
 *   n + 1      the start record (16 bits)
 *   n + 3      the allocated records (16 bits)
 *   n + 5      the used bytes (32 bits)
 *
 * then the hash table: slots of the entry index + 1 (0: empty), a power
 * of two at least twice the entries, open addressing with linear
 * probing.  A lookup reads a run of up to eight slots and the entries
 * they name, each expanded into the 64-byte entry form the descriptor
 * fill and the walk read.  No card read.
 */

#include "kres_internal.h"

#define CAT_TAIL  9u /* length, start, allocated, used */
#define CAT_RUN   8u /* slots a lookup reads at once */

/* The last entry expanded (the lookup's hit is the fill's entry). */
/**
 * Singleton expanded 64-byte packed-catalog entry; returned pointers are
 * invalidated by another owner/index miss.
 */
static uint8_t cat_last[KRES_ENTRY_SIZE];
/**
 * Identity of the container whose expanded entry is currently cached, NULL
 * when invalid.
 */
static const kres_container *cat_last_owner;
/**
 * Catalog index associated with cat_last_owner; valid only while the owner
 * matches.
 */
static uint16_t cat_last_index;

/**
 * Compute index*width by shifts/additions, avoiding a linked 32-bit
 * multiply on the target. Callers keep packed widths below 64.
 */
static uint32_t cat_offset(uint16_t index, uint8_t width)
{
	uint32_t at = 0u;
	uint32_t step = index;

	while (width != 0u) {
		if ((width & 1u) != 0u) {
			at += step;
		}
		step <<= 1;
		width >>= 1;
	}
	return at;
}

/**
 * Hash exactly length unsigned name bytes using a wrapping 16-bit XOR djb2
 * recurrence, folding the high byte for low-bit table masks.
 */
static uint16_t cat_hash(const uint8_t *name, uint8_t length)
{
	uint16_t h = 5381u;

	while (length != 0u) {
		h = (uint16_t)((uint16_t)(h << 5) + h) ^ *name++;
		--length;
	}
	return (uint16_t)(h ^ (h >> 8));
}

/**
 * Expand a packed cached entry into the singleton 64-byte scratch record
 * and cache its owner/index. Returned bytes are borrowed until the next
 * cache miss/build; a span error invalidates ownership and returns NULL.
 */
static const uint8_t *cat_entry(kres_container *c, uint16_t index)
{
	uint8_t names = (uint8_t)(c->catalog_width - CAT_TAIL);
	uint8_t tail[CAT_TAIL];

	if (cat_last_owner == c && cat_last_index == index) {
		return cat_last;
	}
	cat_last_owner = (const kres_container *)0;
	if (c->catalog_span->get(c->catalog_ctx,
				 cat_offset(index, c->catalog_width),
				 cat_last, c->catalog_width) < 0) {
		return (const uint8_t *)0;
	}
	/* The tail moves to the entry form's offsets (48 and up, past
	 * every name byte the comparison reads). */
	memcpy(tail, cat_last + names, CAT_TAIL);
	cat_last[KRES_ENT_NAME_LENGTH] = tail[0];
	kres_put32(cat_last + KRES_ENT_START, kres_get16(tail + 1));
	kres_put32(cat_last + KRES_ENT_ALLOCATED, kres_get16(tail + 3));
	memcpy(cat_last + KRES_ENT_USED, tail + 5, 4u);
	cat_last_owner = c;
	cat_last_index = index;
	return cat_last;
}

/**
 * Probe wrapped runs of hash slots and compare expanded entries. The cache
 * must have a valid empty terminator slot; span/entry failure is collapsed
 * to the same sentinel as a missing name.
 */
static uint16_t cat_find(kres_container *c, const char *name,
			 uint8_t length)
{
	uint8_t slots[2u * CAT_RUN];
	uint32_t table = cat_offset(c->resource_count, c->catalog_width);
	uint16_t h = (uint16_t)(cat_hash((const uint8_t *)name, length) &
				c->catalog_mask);

	for (;;) {
		uint16_t room = (uint16_t)(c->catalog_mask - h + 1u);
		uint8_t count = CAT_RUN;
		uint8_t k;

		if (room < count) {
			count = (uint8_t)room;
		}
		if (c->catalog_span->get(c->catalog_ctx,
					 table + ((uint32_t)h << 1), slots,
					 (uint16_t)count << 1) < 0) {
			return KRES_NO_ENTRY;
		}
		for (k = 0u; k < count; ++k) {
			uint16_t slot = kres_get16(slots + (k << 1));
			const uint8_t *entry;

			if (slot == 0u) {
				return KRES_NO_ENTRY;
			}
			entry = cat_entry(c, (uint16_t)(slot - 1u));
			if (entry == (const uint8_t *)0) {
				return KRES_NO_ENTRY;
			}
			if (kres_name_order((const uint8_t *)name, length,
					    entry) == 0) {
				return (uint16_t)(slot - 1u);
			}
		}
		h = (uint16_t)((h + count) & c->catalog_mask);
	}
}

/**
 * Choose a power-of-two slot count at least twice count, then narrow
 * slots-1 to uint 16. Counts requiring more than 65536 slots exceed the
 * representable hash-mask design and are a separate capacity limitation.
 */
static uint16_t cat_mask(uint16_t count)
{
	uint32_t slots = 2u;

	while (slots < (uint32_t)count << 1) {
		slots <<= 1;
	}
	return (uint16_t)(slots - 1u);
}

/**
 * Linearly probe through get/put until an empty slot and store index+1.
 * Caller ensures a valid power-of-two mask and spare empty slot; span
 * errors propagate and no rollback is needed before the final put.
 */
static int cat_enter(const struct kres_span *span, void *ctx,
		     uint32_t table, uint16_t mask, uint16_t h,
		     uint16_t index)
{
	uint8_t slot[2];
	int result;

	for (;;) {
		result = span->get(ctx, table + ((uint32_t)h << 1), slot, 2u);
		if (result < 0) {
			return result;
		}
		if (kres_get16(slot) == 0u) {
			break;
		}
		h = (uint16_t)((h + 1u) & mask);
	}
	kres_put16(slot, (uint16_t)(index + 1u));
	return span->put(ctx, table + ((uint32_t)h << 1), slot, 2u);
}

/**
 * Continue positive short adapter reads until the requested catalog bytes
 * are present. Zero becomes EIO; errors retain the already written prefix.
 * Adapter positive counts must not exceed the request.
 */
static int cat_read(kres_container *c, uint8_t *dst, uint16_t bytes)
{
	int result;

	while (bytes != 0u) {
		result = kres_io->read(c->io_ctx, dst, bytes);
		if (result <= 0) {
			return result < 0 ? result : -KOS_EIO;
		}
		dst += (uint16_t)result;
		bytes = (uint16_t)(bytes - (uint16_t)result);
	}
	return 0;
}

/**
 * Validate name length and 16-bit extent fields, update longest and
 * optionally compact records in place. dst must be at or before src with
 * enough space; failures can follow earlier packed entries.
 */
static int cat_pack(uint8_t *dst, const uint8_t *src, uint8_t count,
		    uint8_t width, uint8_t *longest)
{
	uint8_t names = (uint8_t)(width - CAT_TAIL);

	while (count-- != 0u) {
		uint8_t length = src[KRES_ENT_NAME_LENGTH];
		uint32_t start = kres_get32(src + KRES_ENT_START);
		uint32_t allocated = kres_get32(src + KRES_ENT_ALLOCATED);
		uint32_t used = kres_get32(src + KRES_ENT_USED);

		if (length == 0u || length > KRES_NAME_MAX ||
		    start > 0xFFFFu || allocated > 0xFFFFu) {
			return -KRES_E_BAD;
		}
		if (length > *longest) {
			*longest = length;
		}
		if (dst != (uint8_t *)0) {
			if (length > names) {
				return -KRES_E_BAD;
			}
			memmove(dst, src, names);
			dst[names] = length;
			kres_put16(dst + names + 1u, (uint16_t)start);
			kres_put16(dst + names + 3u, (uint16_t)allocated);
			kres_put32(dst + names + 5u, used);
			dst += width;
		}
		src += KRES_ENTRY_SIZE;
	}
	return 0;
}

/**
 * Read the sealed catalog sequentially, measuring longest names or packing
 * into a caller span. Mapped runs are unmapped before get/put or the next
 * map; fallback staging uses the shared record. Failure may leave partial
 * cache bytes but does not publish the cache.
 *
 * Implementation walkthrough:
 * 1. Initialize scan outputs and seek once to sealed catalog A.
 * 2. Bound each read run and try mapping destination bytes directly.
 * 3. Read and pack before unmapping; no mapped pointer survives the unmap.
 * 4. Unmap direct runs or write staged entries and enter fallback hash
 * slots.
 * 5. Advance packed position only after the run succeeds.
 */
static int cat_walk(kres_container *c, const struct kres_span *span,
		    void *ctx, uint32_t bytes, uint8_t *longest,
		    uint8_t *mapped)
{
	uint16_t index = 0u;
	uint8_t width = c->catalog_width;
	uint32_t out = 0u;
	uint32_t table = cat_offset(c->resource_count, width);
	int result;

	/* Phase 1 — Initialize scan outputs and seek once to sealed catalog A. */
	*longest = 0u;
	*mapped = span != (const struct kres_span *)0 && span->map;
	result = kres_io->seek(c->io_ctx,
			       kres_record_offset(c->catalog_start[0]));
	if (result < 0) {
		return result;
	}
	/* Phase 2 — Bound each read run and try mapping destination bytes directly. */
	while (index < c->resource_count) {
		uint16_t left = (uint16_t)(c->resource_count - index);
		uint16_t records = (uint16_t)((left + 7u) >> 3);
		uint16_t shown = 0u;
		uint8_t *raw = (uint8_t *)0;
		uint8_t count;
		uint8_t k;

		if (records > 8u) {
			records = 8u; /* one 4 KiB read */
		}
		if (*mapped) {
			shown = (uint16_t)(records << 9);
			if ((uint32_t)shown > bytes - out) {
				shown = (uint16_t)(bytes - out);
			}
			raw = span->map(ctx, out, &shown);
			if (raw == (uint8_t *)0) {
				return -KOS_EIO;
			}
			if (shown < KRES_RECORD_SIZE) {
				span->unmap(ctx); /* too few: one record */
				raw = (uint8_t *)0;
			} else {
				records = (uint16_t)(shown >> 9);
			}
		}
		if (raw == (uint8_t *)0) {
			records = 1u;
		}
		count = (uint8_t)(left < (uint16_t)(records << 3)
					  ? left : (uint16_t)(records << 3));
	/* Phase 3 — Read and pack before unmapping; no mapped pointer survives the unmap. */
		result = cat_read(c, raw != (uint8_t *)0 ? raw : kres_shared,
				  (uint16_t)(records << 9));
		if (result == 0) {
			result = cat_pack(span == (const struct kres_span *)0
						  ? (uint8_t *)0
						  : raw != (uint8_t *)0
						  ? raw : kres_shared,
					  raw != (uint8_t *)0 ? raw
							      : kres_shared,
					  count, width, longest);
		}
	/* Phase 4 — Unmap direct runs or write staged entries and enter fallback hash slots. */
		if (raw != (uint8_t *)0) {
			span->unmap(ctx);
		} else if (result == 0 && span != (const struct kres_span *)0) {
			result = span->put(ctx, out, kres_shared,
					   (uint16_t)((uint16_t)count * width));
			/* The packed names are still in the buffer. */
			for (k = 0u; result >= 0 && !*mapped && k < count;
			     ++k) {
				const uint8_t *packed =
					kres_shared + cat_offset(k, width);

				result = cat_enter(span, ctx, table,
						   cat_mask(c->resource_count),
						   (uint16_t)(cat_hash(packed,
						    packed[width - CAT_TAIL]) &
						    cat_mask(c->resource_count)),
						   (uint16_t)(index + k));
			}
		}
		if (result < 0) {
			return result;
		}
	/* Phase 5 — Advance packed position only after the run succeeds. */
		index = (uint16_t)(index + count);
		out += cat_offset(count, width);
	}
	return 0;
}

/**
 * Zero the mapped hash region, gather bounded batches of home slots before
 * remapping to the table, then enter indices directly or via get/put when
 * the table is clipped. Unmap every successful map before the next
 * operation; failures leave partial table contents.
 *
 * Implementation walkthrough:
 * 1. Zero the table in bounded mappings, unmapping each run.
 * 2. Gather name hashes before changing the mapping to table storage.
 * 3. Use get for a packed entry that straddles the shown window.
 * 4. Map the table, insert directly only when fully shown, otherwise unmap
 * and use get/put.
 */
static int cat_table(kres_container *c, const struct kres_span *span,
		     void *ctx, uint32_t bytes)
{
	uint8_t width = c->catalog_width;
	uint8_t names = (uint8_t)(width - CAT_TAIL);
	uint16_t mask = cat_mask(c->resource_count);
	uint32_t table = cat_offset(c->resource_count, width);
	uint32_t at = table;
	uint16_t index = 0u;
	uint16_t *home = (uint16_t *)kres_shared;
	uint16_t shown;
	uint8_t *p;

	/* Phase 1 — Zero the table in bounded mappings, unmapping each run. */
	while (at < bytes) {
		shown = (uint16_t)(bytes - at > 0x8000u ? 0x8000u
							: bytes - at);
		p = span->map(ctx, at, &shown);
		if (p == (uint8_t *)0) {
			return -KOS_EIO;
		}
		memset(p, 0, shown);
		span->unmap(ctx);
		at += shown;
	}
	/* Phase 2 — Gather name hashes before changing the mapping to table storage. */
	while (index < c->resource_count) {
		uint16_t left = (uint16_t)(c->resource_count - index);
		uint16_t batch;
		uint16_t k;

		if (left > KRES_RECORD_SIZE / 2u) {
			left = KRES_RECORD_SIZE / 2u;
		}
		shown = (uint16_t)((uint16_t)left * width);
		p = span->map(ctx, cat_offset(index, width), &shown);
		if (p == (uint8_t *)0) {
			return -KOS_EIO;
		}
		batch = 0u;
		while (batch < left && shown >= width) {
			home[batch++] = (uint16_t)(cat_hash(p, p[names]) &
						   mask);
			p += width;
			shown = (uint16_t)(shown - width);
		}
		span->unmap(ctx);
	/* Phase 3 — Use get for a packed entry that straddles the shown window. */
		if (batch == 0u) {
			/* An entry across the shown end: through get. */
			uint8_t name[KRES_NAME_MAX + 1u];

			if (span->get(ctx, cat_offset(index, width), name,
				      (uint16_t)(names + 1u)) < 0) {
				return -KOS_EIO;
			}
			home[batch++] = (uint16_t)(cat_hash(name, name[names]) &
						   mask);
		}
	/* Phase 4 — Map the table, insert directly only when fully shown, otherwise unmap and use get/put. */
		shown = (uint16_t)(((uint32_t)mask + 1u) << 1);
		p = span->map(ctx, table, &shown);
		if (p == (uint8_t *)0) {
			return -KOS_EIO;
		}
		if (shown == (uint16_t)(((uint32_t)mask + 1u) << 1)) {
			for (k = 0u; k < batch; ++k) {
				uint16_t h = home[k];

				while (kres_get16(p + (h << 1)) != 0u) {
					h = (uint16_t)((h + 1u) & mask);
				}
				kres_put16(p + (h << 1),
					   (uint16_t)(index + k + 1u));
			}
			span->unmap(ctx);
		} else {
			span->unmap(ctx);
			for (k = 0u; k < batch; ++k) {
				if (cat_enter(span, ctx, table, mask, home[k],
					      (uint16_t)(index + k)) < 0) {
					return -KOS_EIO;
				}
			}
		}
		index = (uint16_t)(index + batch);
	}
	return 0;
}

/**
 * Require an open sealed container and output pointer, scan once for packed
 * width if unknown, then return entry-plus-hash bytes. The width is
 * retained in c; this does not allocate or prove caller span capacity.
 */
int kres_catalog_bytes(kres_container *c, uint32_t *bytes)
{
	uint8_t longest;
	uint8_t mapped;
	int result;

	if (c == (kres_container *)0 || c->opened == 0u ||
	    c->sealed == 0u || bytes == (uint32_t *)0) {
		return -KOS_EINVAL;
	}
	if (c->catalog_width == 0u) {
		result = cat_walk(c, (const struct kres_span *)0,
				  (void *)0, 0u, &longest, &mapped);
		if (result < 0) {
			return result;
		}
		c->catalog_width = (uint8_t)(longest + CAT_TAIL);
	}
	*bytes = cat_offset(c->resource_count, c->catalog_width) +
		 (((uint32_t)cat_mask(c->resource_count) + 1u) << 1);
	return 0;
}

/**
 * Measure required bytes, withdraw any old published span, build packed
 * entries/hash table in caller storage, then publish hooks/context/span
 * last. Failure leaves partial storage and catalog_span NULL; caller
 * retains ownership of all cache memory.
 *
 * Implementation walkthrough:
 * 1. Validate span and measure required cache storage.
 * 2. Withdraw the old cache before constructing the replacement.
 * 3. Pack catalog then build mapped hash slots as needed.
 * 4. Publish callbacks and borrowed span only after the whole build
 * succeeds.
 */
int kres_cache_catalog(kres_container *c, const struct kres_span *span,
		       void *ctx)
{
	uint32_t bytes;
	uint32_t at;
	uint8_t longest;
	uint8_t mapped;
	int result;

	/* Phase 1 — Validate span and measure required cache storage. */
	if (span == (const struct kres_span *)0) {
		return -KOS_EINVAL;
	}
	result = kres_catalog_bytes(c, &bytes);
	if (result < 0) {
		return result;
	}
	/* Phase 2 — Withdraw the old cache before constructing the replacement. */
	c->catalog_span = (const struct kres_span *)0;
	cat_last_owner = (const kres_container *)0;
	if (!span->map) {
		/* An empty table first: the walk enters each entry. */
		at = cat_offset(c->resource_count, c->catalog_width);
		memset(kres_shared, 0, KRES_RECORD_SIZE);
		while (at < bytes) {
			uint16_t chunk = KRES_RECORD_SIZE;

			if (bytes - at < chunk) {
				chunk = (uint16_t)(bytes - at);
			}
			result = span->put(ctx, at, kres_shared, chunk);
			if (result < 0) {
				return result;
			}
			at += chunk;
		}
	}
	/* Phase 3 — Pack catalog then build mapped hash slots as needed. */
	result = cat_walk(c, span, ctx, bytes, &longest, &mapped);
	if (result == 0 && mapped) {
		result = cat_table(c, span, ctx, bytes);
	}
	if (result < 0) {
		return result;
	}
	/* Phase 4 — Publish callbacks and borrowed span only after the whole build succeeds. */
	kres_catalog_hook = cat_entry;
	kres_catalog_find_hook = cat_find;
	c->catalog_mask = cat_mask(c->resource_count);
	c->catalog_ctx = ctx;
	c->catalog_span = span;
	return 0;
}

/* --- plain memory --------------------------------------------------- */

/* A byte offset into the caller's memory: 16 bits on the Z80. */
#if defined(__SDCC)
#define SPAN_AT(offset) ((uint16_t)(offset))
#else
#define SPAN_AT(offset) (offset)
#endif

/**
 * Copy caller-bounded bytes to/from plain borrowed span storage. Target
 * offsets narrow to 16 bits; no bounds, overlap or lifetime checks occur.
 */
static int span_mem_get(void *ctx, uint32_t offset, void *dst, uint16_t len)
{
	memcpy(dst, (const uint8_t *)ctx + SPAN_AT(offset), len);
	return 0;
}

/**
 * Copy caller-bounded bytes to/from plain borrowed span storage. Target
 * offsets narrow to 16 bits; no bounds, overlap or lifetime checks occur.
 */
static int span_mem_put(void *ctx, uint32_t offset, const void *src,
			uint16_t len)
{
	memcpy((uint8_t *)ctx + SPAN_AT(offset), src, len);
	return 0;
}

/**
 * Return a direct pointer into caller-bounded plain span storage without
 * changing requested length. Target offsets narrow to 16 bits and the
 * pointer remains caller-owned.
 */
static uint8_t *span_mem_map(void *ctx, uint32_t offset, uint16_t *len)
{
	(void)len;
	return (uint8_t *)ctx + SPAN_AT(offset);
}

/**
 * End a plain-memory map without action; storage lifetime remains the
 * caller's.
 */
static void span_mem_unmap(void *ctx)
{
	(void)ctx;
}

/**
 * Immutable plain-memory span table; caller owns capacity/lifetime and
 * target 16-bit offset addressability.
 */
const struct kres_span kres_span_mem = { span_mem_get, span_mem_put,
					 span_mem_map, span_mem_unmap };
