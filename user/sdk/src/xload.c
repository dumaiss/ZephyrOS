/**
 * xload.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

/* The largest file `xload` takes, and the chunk the plain path moves. */
#define XLOAD_PLAIN_MAX    0x8000u /* 32 KiB: a whole object      */
#define XLOAD_CHUNK        512u

/**
 * Per-program singleton512-byte file-to-object staging owned by xload helpers.
 * Borrowed during each read/xwrite; concurrent/event use is forbidden. Avoids
 * placing this storage on caller stack, no default-stack size claim.
 */
static unsigned char xload_buffer[XLOAD_CHUNK];

#define XLOAD_FLAGS        KOS_XMEM_FLAG_NONE

/**
 * Stream validated positive size from file through singleton512-byte buffer
 * into object. Clamp chunks; read0/short xwrite become EINVAL, negative errors
 * propagate. Partial object remains for outer cleanup; caller owns file/object
 * and serializes buffer.
 */
static int xload_fill_plain(int object, int file, unsigned int size)
{
	unsigned int offset = 0u;

	while (offset < size) {
		unsigned int chunk = size - offset;
		int count;
		int written;

		if (chunk > XLOAD_CHUNK) {
			chunk = XLOAD_CHUNK;
		}
		count = read((unsigned int)file, xload_buffer, chunk);
		if (count <= 0) {
			return (count < 0) ? count : -KOS_EINVAL;
		}
		written = xwrite((unsigned int)object, offset, xload_buffer,
				 (unsigned int)count);
		if (written != count) {
			return (written < 0) ? written : -KOS_EINVAL;
		}
		offset += (unsigned int)count;
	}
	return 0;
}

/**
 *  Accept flagsNONE, nonempty file<=32KiB via stat, allocate object then
 * open/read/xwrite it.
 * @see user/sdk/include/kos/seg.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Validate flags and file metadata before owning object/pages.
 * 2. Allocate object, then open source; failed open attempts object release.
 * 3. Transfer bounded chunks; file/object remain outer-owned until transfer
 * completes.
 * 4. Attempt source close on success/error, and object release on failure;
 * ignored cleanup can fail.
 */
int xload(const char *path, unsigned int flags)
{
	struct kfs_stat info;
	unsigned int limit;
	int file;
	int object;
	int result;

	/* Phase 1 — Validate flags and file metadata before owning
	 * object/pages. */
	if ((flags & ~XLOAD_FLAGS) != 0u) {
		return -KOS_EINVAL;
	}
	limit = XLOAD_PLAIN_MAX;
	result = stat(path, &info);
	if (result != 0) {
		return result;
	}
	if (info.size == 0ul) {
		return -KOS_EINVAL;
	}
	if (info.size > (uint32_t)limit) {
		return -KOS_ENOSPC;
	}
	/* Phase 2 — Allocate object, then open source; failed open attempts
	 * object release. */
	object = xalloc((unsigned int)info.size, flags);
	if (object < 0) {
		return object;
	}
	file = open(path, KFS_O_READ);
	if (file < 0) {
		(void)xfree((unsigned int)object);
		return file;
	}
	{
		/* Phase 3 — Transfer bounded chunks; file/object remain
		 * outer-owned until transfer completes. */
		result = xload_fill_plain(object, file,
					  (unsigned int)info.size);
	}
	/* Phase 4 — Attempt source close on success/error, and object release
	 * on failure; ignored cleanup can fail. */
	(void)close((unsigned int)file);
	if (result != 0) {
		(void)xfree((unsigned int)object);
		return result;
	}
	return object;
}
