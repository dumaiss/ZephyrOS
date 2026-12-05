/* KRES byte reads and resource cursors. Kept separate from container
 * opening/catalog lookup and from the whole-record reads (kres_records.c)
 * so a kos_reader callback makes only this streaming path resident. */
#include "kres_internal.h"

/**
 * Clear an open logical descriptor's flag; NULL/already closed returns
 * EINVAL. No backing handle closes or pending mutation flushes here.
 */
int kres_rclose(kres_resource *r)
{
	if (r == (kres_resource *)0 || r->open == 0u) {
		return -KOS_EINVAL;
	}
	r->open = 0u;
	return 0;
}

/**
 * Set an open logical resource cursor to any uint 32 offset, including past
 * EOF. Subsequent reads return EOF; byte writes reject a cursor beyond used
 * length.
 */
int kres_seek(kres_resource *r, uint32_t offset)
{
	if (r == (kres_resource *)0 || r->open == 0u) {
		return -KOS_EINVAL;
	}
	r->cursor = offset;
	return 0;
}

/**
 * Read bounded chunks through shared staging, advancing cursor after each
 * positive read. Zero len/NULL/closed input is EINVAL. A later error
 * retains copied bytes and cursor progress; a short read ends the call.
 */
int kres_read(kres_resource *r, void *dst, uint16_t len)
{
	uint32_t at;
	uint16_t got = 0u;

	if (r == (kres_resource *)0 || r->open == 0u || dst == (void *)0 ||
	    len == 0u) {
		return -KOS_EINVAL;
	}
	if (r->cursor >= r->used_bytes) {
		return 0; /* end of file */
	}
	if ((uint32_t)len > r->used_bytes - r->cursor) {
		len = (uint16_t)(r->used_bytes - r->cursor);
	}
	at = r->start_record * KRES_RECORD_SIZE + r->cursor;
	while (len != 0u) {
		uint16_t chunk = (uint16_t)(KRES_RECORD_SIZE -
			 (at & (uint32_t)(KRES_RECORD_SIZE - 1u)));
		int result;

		if (chunk > len) {
			chunk = len;
		}
		result = kres_io->seek(r->container->io_ctx, at);
		if (result < 0) {
			return result;
		}
		result = kres_io->read(r->container->io_ctx, kres_shared,
				       chunk);
		if (result < 0) {
			return result;
		}
		if (result == 0) {
			break;
		}
		memcpy(dst, kres_shared, (uint16_t)result);
		dst = (uint8_t *)dst + result;
		got = (uint16_t)(got + (uint16_t)result);
		len = (uint16_t)(len - (uint16_t)result);
		at = (uint32_t)(at + (uint16_t)result);
		r->cursor = (uint32_t)(r->cursor + (uint16_t)result);
		if (result != (int)chunk) {
			break; /* a short read ends the walk */
		}
	}
	return got;
}

/**
 * Seek once and continue positive short reads directly into caller storage
 * up to used EOF. Cursor advances only after the whole loop exits normally;
 * a later error leaves changed destination bytes with the old cursor.
 * Adapter writes must be valid for the current destination mapping.
 */
int kres_read_direct(kres_resource *r, void *dst, uint16_t len)
{
	uint32_t at;
	uint16_t got = 0u;
	int result;

	if (r == (kres_resource *)0 || r->open == 0u || dst == (void *)0 ||
	    len == 0u) {
		return -KOS_EINVAL;
	}
	if (r->cursor >= r->used_bytes) {
		return 0; /* end of file */
	}
	if ((uint32_t)len > r->used_bytes - r->cursor) {
		len = (uint16_t)(r->used_bytes - r->cursor);
	}
	/* A sealed resource is contiguous in the file: one seek, then the
	 * whole range straight into the caller's buffer. */
	at = r->start_record * KRES_RECORD_SIZE + r->cursor;
	result = kres_io->seek(r->container->io_ctx, at);
	if (result < 0) {
		return result;
	}
	while (got < len) {
		result = kres_io->read(r->container->io_ctx,
				       (uint8_t *)dst + got,
				       (uint16_t)(len - got));
		if (result < 0) {
			return result;
		}
		if (result == 0) {
			break;
		}
		got = (uint16_t)(got + (uint16_t)result);
	}
	r->cursor = (uint32_t)(r->cursor + got);
	return got;
}
