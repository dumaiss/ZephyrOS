/**
 * reader.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos/reader.h"

/**
 * Require borrowed source record and nonnull data even for empty source/EOF,
 * else EINVAL. Return0 at offset>=size; clamp requested to remaining bytes and
 * memcpy into caller destination. Caller supplies valid writable extent and
 * source data addressable by target pointer arithmetic; no
 * allocation/ownership transfer.
  * Requested positive return must fit signed int (<=32767); larger copied
 * lengths can return a negative bit pattern, not a genuine adapter errno.
 */
static int memory_read_at(void *context, uint32_t offset, void *dst,
			  uint16_t requested)
{
	kos_memory_source_t *source = (kos_memory_source_t *)context;

	if (source == (kos_memory_source_t *)0 || source->data == (void *)0) {
		return -KOS_EINVAL;
	}
	if (offset >= source->size) {
		return 0; /* the end */
	}
	if ((uint32_t)requested > source->size - offset) {
		requested = (uint16_t)(source->size - offset);
	}
	memcpy(dst, (const unsigned char *)source->data + offset, requested);
	return (int)requested;
}

/**
 *  Require nonnull out/source and data unless size0; on success borrow BOTH
 * record and bytes, install callback and captured size, return0.
 * @see user/sdk/include/kos/reader.h for caller contract.
 */
int kos_reader_from_memory(kos_reader_t *out, kos_memory_source_t *source)
{
	if (out == (kos_reader_t *)0 || source == (kos_memory_source_t *)0 ||
	    (source->data == (void *)0 && source->size != 0u)) {
		return -KOS_EINVAL;
	}
	out->context = source;
	out->read_at = memory_read_at;
	out->size = source->size;
	return 0;
}
