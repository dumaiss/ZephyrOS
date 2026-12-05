/**
 * reader_stdio.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos/reader.h"

/**
 * Require nonnull borrowed FILE*, else EINVAL. Compare ftell to signed offset;
 * seek SET only if unequal, then fread byte items. Mutates stream
 * logical/provider positions and flags; fread error can appear as short/zero
 * count. Caller bounds offset by signed long and owns writable destination.
 */
static int stdio_read_at(void *context, uint32_t offset, void *dst,
			 uint16_t requested)
{
	FILE *stream = (FILE *)context;
	int result;

	if (stream == (FILE *)0) {
		return -KOS_EINVAL;
	}
	/* A sequential read is served from the stream's own buffer: seek
	 * only when the stream is somewhere else (ftell is the stream's
	 * logical position, so the caller's own use of the stream is
	 * seen too). */
	if (ftell(stream) != (long)offset) {
		result = fseek(stream, (long)offset, SEEK_SET);
		if (result < 0) {
			return result;
		}
	}
	return (int)fread(dst, 1u, (size_t)requested, stream);
}

/**
 *  Require nonnull out/stream, seek stream END then ftell; propagate failure,
 * leaving source position/flags possibly changed and out untouched.
 * @see user/sdk/include/kos/reader.h for caller contract.
 */
int kos_reader_from_stdio(kos_reader_t *out, FILE *stream)
{
	long size;
	int result;

	if (out == (kos_reader_t *)0 || stream == (FILE *)0) {
		return -KOS_EINVAL;
	}
	result = fseek(stream, 0, SEEK_END);
	if (result != 0) {
		return result;
	}
	size = ftell(stream);
	if (size < 0) {
		return (int)size;
	}
	out->context = stream;
	out->read_at = stdio_read_at;
	out->size = (uint32_t)size;
	return 0;
}
