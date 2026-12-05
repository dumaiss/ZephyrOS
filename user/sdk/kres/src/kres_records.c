/* KRES whole-record reads of a resource (libkres member): its own
 * member, so a program that streams bytes (kres_read, kres_read_direct,
 * the kos_reader callbacks) links none of it. */
#include "kres_internal.h"

/**
 * Read resource-relative records up to allocation/used EOF, allowing a
 * partial final record. Copy staged bytes directly to caller output; errors
 * can follow an output prefix. Resource cursor is unchanged and target
 * total must fit signed int.
 */
int kres_read_records(kres_resource *r, uint16_t first_record,
		      uint16_t record_count, void *dst)
{
	uint16_t count = 0u;
	int total = 0;

	if (r == (kres_resource *)0 || r->open == 0u || dst == (void *)0) {
		return -KOS_EINVAL;
	}
	while (count < record_count &&
	       (uint32_t)first_record + count < r->allocated_records) {
		uint32_t record = (uint32_t)first_record + count;
		uint32_t at = (uint32_t)r->start_record + record;
		uint32_t record_begin = record * KRES_RECORD_SIZE;
		uint16_t want = KRES_RECORD_SIZE;
		int result;

		if (record_begin >= r->used_bytes) {
			break;
		}
		if (record_begin + KRES_RECORD_SIZE > r->used_bytes) {
			want = (uint16_t)(r->used_bytes - record_begin);
		}
		result = kres_io->seek(r->container->io_ctx,
				       at * KRES_RECORD_SIZE);
		if (result < 0) {
			return result;
		}
		result = kres_io->read(r->container->io_ctx, kres_shared,
				       want);
		if (result < 0) {
			return result;
		}
		memcpy(dst, kres_shared, (uint16_t)result);
		dst = (uint8_t *)dst + result;
		total += result;
		++count;
		if (result != (int)want) {
			break; /* a short read ends the walk */
		}
	}
	return total;
}

