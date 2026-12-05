/* KRES core: shared state and byte-level helpers (private).
 *
 * Owns the one shared I/O buffer, the installed adapter, the header
 * parser, the entry emit/parse forms, the name rules and the catalog
 * lookup: a one-record cache over the sorted catalog of a read-only
 * container, the catalog store for a writable one, and the binary
 * search over either.  Compiled for both the host and the Z80.
 */

#include "kres_internal.h"


/**
 * Store the unsigned value as little-endian bytes at caller-provided
 * writable storage. No alignment or capacity check occurs.
 */
void kres_put16(uint8_t *at, uint16_t value)
{
	at[0] = (uint8_t)value;
	at[1] = (uint8_t)(value >> 8);
}

/**
 * Store the unsigned value as little-endian bytes at caller-provided
 * writable storage. No alignment or capacity check occurs.
 */
void kres_put32(uint8_t *at, uint32_t value)
{
	at[0] = (uint8_t)value;
	at[1] = (uint8_t)(value >> 8);
	at[2] = (uint8_t)(value >> 16);
	at[3] = (uint8_t)(value >> 24);
}

/**
 * Decode little-endian bytes from caller-provided readable storage without
 * alignment assumptions or bounds checks.
 */
uint16_t kres_get16(const uint8_t *at)
{
	return (uint16_t)at[0] | ((uint16_t)at[1] << 8);
}

/**
 * Decode little-endian bytes from caller-provided readable storage without
 * alignment assumptions or bounds checks.
 */
uint32_t kres_get32(const uint8_t *at)
{
	return (uint32_t)at[0] | ((uint32_t)at[1] << 8) |
	       ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

/**
 * Compute CRC-16/CCITT over header bytes before the check field, starting
 * FFFFh with polynomial 1021h and no reflection. Caller provides those
 * readable bytes.
 */
uint16_t kres_header_check(const uint8_t *header)
{
	uint16_t crc = 0xFFFFu;
	uint8_t i;

	for (i = 0u; i < KRES_HDR_CHECK; ++i) {
		uint8_t bit;

		crc ^= (uint16_t)header[i] << 8;
		for (bit = 0u; bit < 8u; ++bit) {
			crc = (crc & 0x8000u) != 0u
				      ? (uint16_t)((crc << 1) ^ 0x1021u)
				      : (uint16_t)(crc << 1);
		}
	}
	return crc;
}


/**
 * Move exactly one 512-byte record per adapter call. Negative errors
 * propagate; short reads return completed-record count and short writes
 * EIO. Partial current-record bytes can already change storage.
 */
int kres_io_blocks(void *ctx, uint8_t *buffer, uint16_t count, int writing)
{
	uint16_t i;

	for (i = 0u; i < count; ++i) {
		int result;

		if (writing) {
			result = kres_io->write(ctx, buffer,
						KRES_RECORD_SIZE);
		} else {
			result = kres_io->read(ctx, buffer,
					       KRES_RECORD_SIZE);
		}
		if (result < 0) {
			return result;
		}
		if (result != (int)KRES_RECORD_SIZE) {
			return writing ? -KOS_EIO : (int)i;
		}
		buffer += KRES_RECORD_SIZE;
	}
	return (int)count;
}

/**
 * Seek to record*512 and delegate complete record transfers. Caller
 * supplies count*512 directly writable bytes and valid installed adapter;
 * result counts records, not bytes.
 */
int kres_read_records_at(void *ctx, uint32_t record, uint8_t *dst,
			 uint16_t count)
{
	int result;

	result = kres_io->seek(ctx, kres_record_offset(record));
	if (result < 0) {
		return result;
	}
	return kres_io_blocks(ctx, dst, count, 0);
}

/* --- the header -------------------------------------------------------- */

/**
 * Test that a catalog extent begins at record one or later and ends no
 * later than next, using subtraction to avoid addition overflow.
 */
static int extent_ok(uint32_t start, uint32_t records, uint32_t next)
{
	return start >= 1u && start <= next && records <= next - start;
}

/**
 * Validate magic/version/CRC/flags and dual-or-sealed catalog geometry,
 * then fill container fields. A late capacity refusal can follow copied
 * extent fields; reserved trailing bytes and resource extents are checked
 * by kres_verify rather than this parser.
 */
int kres_header_parse(const uint8_t *header, kres_container *out)
{
	uint32_t next_record;
	uint32_t flags;
	uint32_t a_start;
	uint32_t a_records;
	uint32_t b_start;
	uint32_t b_records;
	uint16_t count;
	uint8_t active;
	uint8_t sealed;

	/* The fixed fields sit as adjacent pairs: one 32-bit compare per
	 * pair (magic "KRES", major|minor, record size|reserved). */
	if (kres_get32(header + KRES_HDR_MAGIC) != 0x5345524Bu ||
	    kres_get32(header + KRES_HDR_MAJOR) !=
		    (KRES_HDR_MAJOR_VALUE |
		     ((uint32_t)KRES_HDR_MINOR_VALUE << 16)) ||
	    kres_get32(header + KRES_HDR_RECORD_SIZE) != KRES_RECORD_SIZE ||
	    kres_get16(header + KRES_HDR_CHECK) !=
		    kres_header_check(header)) {
		return -KRES_E_BAD;
	}
	flags = kres_get32(header + KRES_HDR_FLAGS);
	if ((flags & ~(uint32_t)KRES_HDR_FLAG_SEALED) != 0u) {
		return -KRES_E_BAD;
	}
	sealed = (uint8_t)(flags & KRES_HDR_FLAG_SEALED);
	active = header[KRES_HDR_ACTIVE_AREA];
	count = kres_get16(header + KRES_HDR_RES_COUNT);
	next_record = kres_get32(header + KRES_HDR_NEXT_RECORD);
	a_start = kres_get32(header + KRES_HDR_CAT_A_START);
	a_records = kres_get32(header + KRES_HDR_CAT_A_RECS);
	b_start = kres_get32(header + KRES_HDR_CAT_B_START);
	b_records = kres_get32(header + KRES_HDR_CAT_B_RECS);
	if (next_record > KRES_RECORD_LIMIT ||
	    !extent_ok(a_start, a_records, next_record)) {
		return -KRES_E_BAD;
	}
	if (sealed != 0u) {
		/* One catalog, no commit machinery. */
		if (active != 0u || b_start != 0u || b_records != 0u ||
		    kres_get32(header + KRES_HDR_GENERATION) != 0u) {
			return -KRES_E_BAD;
		}
	} else {
		/* Two disjoint catalog areas, each at least one record. */
		if (active > 1u || a_records == 0u || b_records == 0u ||
		    !extent_ok(b_start, b_records, next_record) ||
		    (a_start < b_start + b_records &&
		     b_start < a_start + a_records)) {
			return -KRES_E_BAD;
		}
	}
	out->catalog_start[0] = (uint16_t)a_start;
	out->catalog_records[0] = (uint16_t)a_records;
	out->catalog_start[1] = (uint16_t)b_start;
	out->catalog_records[1] = (uint16_t)b_records;
	if (kres_catalog_fill(count) > out->catalog_records[active]) {
		return -KRES_E_BAD;
	}
	out->sealed = sealed;
	out->generation = kres_get32(header + KRES_HDR_GENERATION);
	out->active_area = active;
	out->resource_count = count;
	out->next_record = next_record;
	return 0;
}


/**
 * Zero and emit one 64-byte wire entry from caller-validated name and
 * extent values. name_length must fit 48; the helper does not validate
 * bounds or geometry.
 */
void kres_entry_emit(uint8_t *entry, const uint8_t *name,
		     uint8_t name_length, uint32_t start,
		     uint32_t allocated, uint32_t used)
{
	memset(entry, 0, KRES_ENTRY_SIZE);
	memcpy(entry + KRES_ENT_NAME, name, name_length);
	kres_put32(entry + KRES_ENT_START, start);
	kres_put32(entry + KRES_ENT_ALLOCATED, allocated);
	kres_put32(entry + KRES_ENT_USED, used);
	entry[KRES_ENT_NAME_LENGTH] = name_length;
}

/**
 * Expand a wire entry into caller info, clamping copied name length to 48
 * and appending NUL. This conversion does not validate the entry;
 * flags/extent values are copied as supplied.
 */
void kres_entry_info(const uint8_t *entry, struct kres_info *out)
{
	uint8_t length = entry[KRES_ENT_NAME_LENGTH];

	if (length > KRES_NAME_MAX) {
		length = KRES_NAME_MAX; /* never past the buffer */
	}
	memcpy(out->name, entry + KRES_ENT_NAME, length);
	out->name[length] = 0u;
	out->name_length = length;
	out->flags = entry[KRES_ENT_FLAGS];
	out->reserved = 0u;
	out->used_bytes = kres_get32(entry + KRES_ENT_USED);
	out->allocated_records = kres_get32(entry + KRES_ENT_ALLOCATED);
}


/**
 * Accept a terminated nonempty name of at most 48 bytes; return its length
 * or FFFFh for NULL/empty/too long. No path normalization or character
 * folding occurs.
 */
uint16_t kres_name_check(const char *name)
{
	uint16_t length = 0u;

	if (name == (const char *)0) {
		return 0xFFFFu;
	}
	while (name[length] != '\0') {
		if (length >= KRES_NAME_MAX) {
			return 0xFFFFu;
		}
		++length;
	}
	return (length == 0u) ? 0xFFFFu : length;
}

/**
 * Compare explicit unsigned name bytes with a catalog entry, proper
 * prefixes first. Caller supplies valid lengths; return
 * negative/zero/positive ordering without locale or case folding.
 */
int kres_name_order(const uint8_t *name, uint8_t length,
		    const uint8_t *entry)
{
	uint8_t entry_length = entry[KRES_ENT_NAME_LENGTH];
	uint8_t common = (length < entry_length) ? length : entry_length;
	uint8_t i;

	for (i = 0u; i < common; ++i) {
		if (name[i] != entry[KRES_ENT_NAME + i]) {
			return (name[i] < entry[KRES_ENT_NAME + i]) ? -1 : 1;
		}
	}
	return (int)length - (int)entry_length;
}

/* --- the catalog -------------------------------------------------------- */

/* The record cache: one catalog record of one read-only container. */
/**
 * Singleton read-only catalog record, separate from kres_shared so
 * verification bitmap state survives reads.
 */
static uint8_t record_cache[KRES_RECORD_SIZE];
/**
 * Identity owning the read-only record cache; NULL withdraws cache
 * validity.
 */
static const kres_container *record_owner;
/**
 * Physical catalog record associated with record_owner.
 */
static uint16_t record_number;

/**
 * Invalidate the singleton read-only record cache only when its owner
 * matches c. Storage is static and no file operation occurs.
 */
void kres_record_cache_drop(const kres_container *c)
{
	if (record_owner == c) {
		record_owner = (const kres_container *)0;
	}
}

/**
 * Read an entry from published packed cache, mutable catalog store or
 * singleton file-record cache in that order. Returned storage is borrowed
 * until the next cache operation unless it is caller scratch; failure
 * returns NULL. Caller validates index and container lifetime.
 */
const uint8_t *kres_entry_at(kres_container *c, uint16_t index,
			     uint8_t *scratch)
{
	uint16_t record;

	if (c->catalog_span != (const struct kres_span *)0) {
		return kres_catalog_hook(c, index);
	}
	if (c->writable != 0u) {
		if (kres_cache->entry(c, index, scratch) < 0) {
			return (const uint8_t *)0;
		}
		return (const uint8_t *)scratch;
	}
	record = (uint16_t)(c->catalog_start[c->active_area] + (index >> 3));
	if (record_owner != c || record_number != record) {
		record_owner = (const kres_container *)0;
		if (kres_io->seek(c->io_ctx, kres_record_offset(record)) < 0 ||
		    kres_io->read(c->io_ctx, record_cache,
				  KRES_RECORD_SIZE) !=
			    (int)KRES_RECORD_SIZE) {
			return (const uint8_t *)0;
		}
		record_owner = c;
		record_number = record;
	}
	return record_cache + ((uint16_t)(index & 7u) << 6);
}

/**
 * Binary-search sorted catalog entries and return one for match or zero
 * plus insertion position. Entry-access failure becomes EIO; pos is written
 * only on a completed search.
 */
int kres_search(kres_container *c, const char *name, uint8_t length,
		uint16_t *pos)
{
	uint8_t scratch[KRES_ENTRY_SIZE];
	uint16_t low = 0u;
	uint16_t high = c->resource_count;

	while (low < high) {
		uint16_t mid = (uint16_t)(low + ((uint16_t)(high - low) >> 1));
		const uint8_t *entry = kres_entry_at(c, mid, scratch);
		int order;

		if (entry == (const uint8_t *)0) {
			return -KOS_EIO;
		}
		order = kres_name_order((const uint8_t *)name, length, entry);
		if (order == 0) {
			*pos = mid;
			return 1;
		}
		if (order < 0) {
			high = mid;
		} else {
			low = (uint16_t)(mid + 1u);
		}
	}
	*pos = low;
	return 0;
}

/**
 * Use a published cached hash lookup or binary search and return
 * index/FFFFh. All lookup errors collapse to the miss sentinel, so callers
 * cannot distinguish missing from failed storage access.
 */
uint16_t kres_find(kres_container *c, const char *name,
		   uint8_t name_length)
{
	uint16_t pos;

	if (c->catalog_span != (const struct kres_span *)0) {
		return kres_catalog_find_hook(c, name, name_length);
	}
	return kres_search(c, name, name_length, &pos) == 1 ? pos
							     : KRES_NO_ENTRY;
}

/**
 * Acquire an entry and copy 64 bytes into caller output unless already
 * there. NULL entry access becomes EIO; caller validates index and output
 * capacity.
 */
int kres_entry_get(kres_container *c, uint16_t index, uint8_t *out)
{
	const uint8_t *entry = kres_entry_at(c, index, out);

	if (entry == (const uint8_t *)0) {
		return -KOS_EIO;
	}
	if (entry != out) {
		memcpy(out, entry, KRES_ENTRY_SIZE);
	}
	return 0;
}
