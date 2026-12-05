/**
 * xmem.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_XMEM_H
#define KOS_SDK_XMEM_H

#include "kos/types.h"
#include "kos/xmem.h"

/**
 * Allocate undefined-content process-owned object using shared scratch; size
 * counts bytes or8KiB units under UNITS. Return positive handle or negative
 * errno; EINVAL bad zero/flags, ENOSPC exhausted size/pages/table. Caller
 * releases runtime object with xfree after closing views; rounded capacity
 * differs from request.
 */
int xalloc(unsigned int size, unsigned int flags);

/**
 * Release owned runtime object; return0 or negative EINVAL for
 * stale/foreign/segment handle, EBUSY while any referring view is open. EBUSY
 * preserves object/descriptors. Success invalidates closed prepared views
 * before freeing pages; generations wrap, no permanent uniqueness guarantee.
 */
int xfree(unsigned int handle);

/**
 * Copy between owned object at24-bit offset and current mapped caller buffer
 * through shared scratch; return transferred count or negative errno. High
 * byte rejects EINVAL locally; kernel bounds against ALLOCATED page capacity,
 * not requested logical bytes. length0 can use exact end and ignore buffer.
 * Source/destination bytes remain accessible for call; no alias/atomicity
 * guarantee.
 */
int xread(unsigned int handle, unsigned long offset, void *buffer,
		  unsigned int length);
/**
 * Copy between owned object at24-bit offset and current mapped caller buffer
 * through shared scratch; return transferred count or negative errno. High
 * byte rejects EINVAL locally; kernel bounds against ALLOCATED page capacity,
 * not requested logical bytes. length0 can use exact end and ignore buffer.
 * Source/destination bytes remain accessible for call; no alias/atomicity
 * guarantee.
 */
int xwrite(unsigned int handle, unsigned long offset,
		   const void *buffer, unsigned int length);

/**
 * Require nonnull writable native info record, else EINVAL; invoke INFO using
 * shared scratch. Return0 or negative syscall result. Reports
 * requested/rounded capacity in bytes or UNITS, no object ownership transfer.
 */
int xinfo(unsigned int handle, struct kos_xmem_info *out);

/**
 * Stage borrowed8page list/count/entry through shared scratch for one-way
 * takeover. Kernel validates before DI; accepted call abandons KonaOS and
 * never returns, refusal is negative error. Stop/reset requests may be ignored
 * failures, so do not infer every source/hardware device is acknowledged
 * quiescent. Prepare display before takeover; no returning bridge.
 */
int personality(const struct kos_personality_page *pages, unsigned char count,
		unsigned int entry);

/**
 * Caller-owned DATA-view descriptor borrowing object and kernel prepared id.
 * ptr/length describe prepared span, valid to access only while opened on top
 * of zone. xview does not activate; vfree clears ONLY id on success, retaining
 * stale other fields. Object,descriptor and each mapping activation have
 * distinct lifetimes.
 */
struct kview {
	unsigned char id;
	unsigned char zone;
	void *ptr;
	unsigned int length;
};

/**
 * Require nonnull writable v and offset high24..31 zero, else EINVAL without
 * output. Stage PREPARE through shared scratch, copy id/zone/address/span only
 * on nonnegative id, return0. Own prepared descriptor until vfree/object
 * free/exit; it does NOT map or activate it. Object, descriptor and activation
 * lifetimes are distinct.
 */
int xview(unsigned int handle, unsigned long offset, unsigned int length,
	  unsigned char zone, struct kview *v);
/**
 * Require nonnull prepared-view descriptor pointer. RST28 opens DATA view or
 * closes zone top, restoring predecessor/home map; return0 or negative
 * EINVAL/EBUSY. ptr valid for object span only while that view is top; caller
 * code/stack/data used across transition must remain mapped. Does not
 * allocate/free object or descriptor.
 */
int vopen(const struct kview *v);
/**
 * Require nonnull prepared-view descriptor pointer. RST28 opens DATA view or
 * closes zone top, restoring predecessor/home map; return0 or negative
 * EINVAL/EBUSY. ptr valid for object span only while that view is top; caller
 * code/stack/data used across transition must remain mapped. Does not
 * allocate/free object or descriptor.
 */
int vclose(const struct kview *v);
/**
 * Require nonnull top/v prepared descriptors for same DATA zone. Atomically
 * replace top mapping with v via RST28; return0 or negative error, refusal
 * preserves mapping. Caller code/stack must survive map change; descriptor
 * lifetime unchanged, old top becomes closed on success.
 */
int vreplace(const struct kview *top, const struct kview *v);
/**
 * Require nonnull accessible v (not checked), release v.id through shared
 * scratch. On exact0 clear ONLY id; ptr/zone/length remain stale. On refusal
 * retain id. Return result; close an open DATA view first, loader CODE
 * descriptors are pinned. Serialized scratch use required.
 */
int vfree(struct kview *v);

#endif /* KOS_SDK_XMEM_H */
