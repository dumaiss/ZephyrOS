/**
 * seg.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos_internal.h"

/**
 *  Reject segment>255 or null out; marshal narrowed segment/reserved0/output
 * pointer through shared scratch.
 * @see user/sdk/include/kos/seg.h for caller contract.
 */
int seginfo(unsigned int segment, struct kos_seg_info *out)
{
	if (segment > 0xFFu || out == (struct kos_seg_info *)0) {
		return -KOS_EINVAL;
	}
	kos_scratch.seg_info.segment = (unsigned char)segment;
	kos_scratch.seg_info.reserved = 0u;
	kos_scratch.seg_info.buffer = (unsigned int)out;
	return kos_ipc_raw(KOS_SYSCALL_SEG_INFO, &kos_scratch.seg_info);
}

/**
 * Scan ids1..255 using seginfo, counting unbound DATA rows; return nth handle
 * or EINVAL. n0 rejected; ANY seginfo error ends search and is collapsed to
 * EINVAL. No object/view allocation.
 */
static int farmap_scan(unsigned int n)
{
	struct kos_seg_info info;
	unsigned int seen = 0u;
	unsigned int id;

	if (n == 0u) {
		return -KOS_EINVAL;
	}
	for (id = 1u; id <= 0xFFu; ++id) {
		if (seginfo(id, &info) != 0) {
			break;
		}
		if (info.kind != KOS_SEG_KIND_DATA || info.zone != 0u) {
			continue;
		}
		if (++seen == n) {
			return (int)info.handle;
		}
	}
	return -KOS_EINVAL;
}

/**
 *  Return1-based nth unbound DATA segment object handle via farmap_scan, or
 * EINVAL.
 * @see user/sdk/include/kos/seg.h for caller contract.
 */
int blob(unsigned int n)
{
	return farmap_scan(n);
}
