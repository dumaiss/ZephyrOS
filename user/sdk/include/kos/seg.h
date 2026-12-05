/**
 * seg.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_SEG_H
#define KOS_SDK_SEG_H

#include "kos/types.h"
#include "kos/seg.h"

/**
 * Reject segment>255 or null out; marshal narrowed segment/reserved0/output
 * pointer through shared scratch. Return syscall status; kernel validates
 * id/output. Caller owns writable record.
 */
int seginfo(unsigned int segment, struct kos_seg_info *out);

/**
 * Return1-based nth unbound DATA segment object handle via farmap_scan, or
 * EINVAL. Borrow loader-owned object until process exit; xfree refuses segment
 * objects.
 */
int blob(unsigned int n);

/**
 * Accept flagsNONE, nonempty file<=32KiB via stat, allocate object then
 * open/read/xwrite it. Return owned object handle; failures attempt
 * close/xfree as applicable, IGNORING cleanup results. Success ignores close
 * result. No unconditional leak-free/acknowledged-cleanup guarantee; static
 * buffer and scratch require serialized use.
 */
int xload(const char *path, unsigned int flags);

#endif /* KOS_SDK_SEG_H */
