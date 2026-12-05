/**
 * view.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos_internal.h"

/**
 *  Require nonnull writable v and offset high24..31 zero, else EINVAL without
 * output.
 * @see user/sdk/include/kos/xmem.h for caller contract.
 */
int xview(unsigned int handle, unsigned long offset, unsigned int length,
	  unsigned char zone, struct kview *v)
{
	int id;

	if (v == (struct kview *)0 || (unsigned char)(offset >> 24) != 0u) {
		return -KOS_EINVAL;
	}
	kos_scratch.view_prepare.handle = handle;
	kos_scratch.view_prepare.offset = (unsigned int)offset;
	kos_scratch.view_prepare.offset_high = (unsigned char)(offset >> 16);
	kos_scratch.view_prepare.zone = zone;
	kos_scratch.view_prepare.length = length;
	kos_scratch.view_prepare.address = 0u;
	kos_scratch.view_prepare.span = 0u;
	id = kos_ipc_raw(KOS_SYSCALL_VIEW_PREPARE, &kos_scratch.view_prepare);
	if (id < 0) {
		return id;
	}
	v->id = (unsigned char)id;
	v->zone = zone;
	v->ptr = (void *)kos_scratch.view_prepare.address;
	v->length = kos_scratch.view_prepare.span;
	return 0;
}

/**
 *  Require nonnull accessible v (not checked), release v.id through shared
 * scratch.
 * @see user/sdk/include/kos/xmem.h for caller contract.
 */
int vfree(struct kview *v)
{
	int result;

	kos_scratch.view_release.view = v->id;
	kos_scratch.view_release.reserved = 0u;
	result = kos_ipc_raw(KOS_SYSCALL_VIEW_RELEASE,
			     &kos_scratch.view_release);
	if (result == 0) {
		v->id = 0u;
	}
	return result;
}
