/**
 * xmem.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos_internal.h"

/**
 *  Allocate undefined-content process-owned object using shared scratch; size
 * counts bytes or8KiB units under UNITS.
 * @see user/sdk/include/kos/xmem.h for caller contract.
 */
int xalloc(unsigned int size, unsigned int flags)
{
	kos_scratch.xmem_alloc.size = size;
	kos_scratch.xmem_alloc.flags = flags;
	return kos_ipc_raw(KOS_SYSCALL_XMEM_ALLOC,
			   &kos_scratch.xmem_alloc);
}

/**
 *  Release owned runtime object; return0 or negative EINVAL for
 * stale/foreign/segment handle, EBUSY while any referring view is open.
 * @see user/sdk/include/kos/xmem.h for caller contract.
 */
int xfree(unsigned int handle)
{
	kos_scratch.xmem_free.handle = handle;
	return kos_ipc_raw(KOS_SYSCALL_XMEM_FREE, &kos_scratch.xmem_free);
}

/**
 * Reject offsets outside24bits, marshal read/write buffer/length/reserved0 in
 * shared scratch and return raw result. Caller supplies valid
 * object/range/mapped buffer; kernel validates allocated-capacity extent.
 * Zero-length object-end operations bypass buffer validation. No local
 * ownership change.
 */
static int zxmem_io(unsigned char number, unsigned int handle,
		    unsigned long offset, const void *buffer,
		    unsigned int length)
{
	if ((unsigned char)(offset >> 24) != 0u) {
		return -KOS_EINVAL;
	}
	kos_scratch.xmem_io.handle = handle;
	kos_scratch.xmem_io.offset = (unsigned int)offset;
	kos_scratch.xmem_io.buffer = (unsigned int)buffer;
	kos_scratch.xmem_io.length = length;
	kos_scratch.xmem_io.offset_high = (unsigned char)(offset >> 16);
	kos_scratch.xmem_io.reserved = 0u;
	return kos_ipc_raw(number, &kos_scratch.xmem_io);
}

/**
 *  Copy between owned object at24-bit offset and current mapped caller buffer
 * through shared scratch; return transferred count or negative errno.
 * @see user/sdk/include/kos/xmem.h for caller contract.
 */
int xread(unsigned int handle, unsigned long offset, void *buffer,
		  unsigned int length)
{
	return zxmem_io(KOS_SYSCALL_XMEM_READ, handle, offset, buffer,
			length);
}

/**
 *  Copy between owned object at24-bit offset and current mapped caller buffer
 * through shared scratch; return transferred count or negative errno.
 * @see user/sdk/include/kos/xmem.h for caller contract.
 */
int xwrite(unsigned int handle, unsigned long offset,
		   const void *buffer, unsigned int length)
{
	return zxmem_io(KOS_SYSCALL_XMEM_WRITE, handle, offset, buffer,
			length);
}

/**
 *  Require nonnull writable native info record, else EINVAL; invoke INFO using
 * shared scratch.
 * @see user/sdk/include/kos/xmem.h for caller contract.
 */
int xinfo(unsigned int handle, struct kos_xmem_info *out)
{
	if (out == (struct kos_xmem_info *)0) {
		return -KOS_EINVAL;
	}
	kos_scratch.xmem_info.handle = handle;
	kos_scratch.xmem_info.buffer = (unsigned int)out;
	return kos_ipc_raw(KOS_SYSCALL_XMEM_INFO, &kos_scratch.xmem_info);
}
