/**
 * personality.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos_internal.h"

/**
 *  Stage borrowed8page list/count/entry through shared scratch for one-way
 * takeover.
 * @see user/sdk/include/kos/xmem.h for caller contract.
 */
int personality(const struct kos_personality_page *pages, unsigned char count,
		unsigned int entry)
{
	kos_scratch.personality.list = (unsigned int)pages;
	kos_scratch.personality.count = count;
	kos_scratch.personality.reserved = 0u;
	kos_scratch.personality.entry = entry;
	return kos_ipc_raw(KOS_SYSCALL_PERSONALITY,
			   &kos_scratch.personality);
}
