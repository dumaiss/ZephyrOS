/* KonaOS native segment ABI (public native ABI).
 *
 * Every executable segment is an object of its own pages. CODE segments
 * run in a declared CODE zone through the loader's prepared view. DATA
 * segments are unbound blobs or linked at a DATA zone's base. SYS_SEG_INFO
 * describes the calling process's segment by container id (1..count),
 * including its object handle, zone and CODE view. Segment objects stay
 * owned by the process until exit. Syscall 27h is reserved (KOS_ENOSYS).
 */

#ifndef KOS_SEG_H
#define KOS_SEG_H

#include "kos/types.h"
#include "kos/errno.h"

/**
 * RST30 selector for seg info; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_SEG_INFO 0x26u

/* --- segment kinds ------------------------------------------------------ */

/* Executable container kinds. */
#define KOS_SEG_KIND_DATA     2u
/* Mk2: code linked at its CODE zone's base, shown there by its view. */
#define KOS_SEG_KIND_CODE     3u

/* --- load states -------------------------------------------------------- */

/* Every segment of the running process's container is placed by the
 * loader or the whole exec fails, so a live segment reports LOADED. */
#define KOS_SEG_STATE_LOADED 1u

/**
 * Twelve-byte loader-segment snapshot: logical size, kind/state, process-owned
 * object handle, zone, CODE descriptor id, base and flags0. Segment
 * objects/pinned CODE descriptors live until exit; DATA descriptor/activation
 * lifetimes remain separate. Native SDCC layout is packed without inserted
 * field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_seg_info {
	uint16_t size;   /* image + BSS, the segment's logical size */
	uint8_t  kind;   /* KOS_SEG_KIND_CODE or KOS_SEG_KIND_DATA  */
	uint8_t  state;  /* KOS_SEG_STATE_*                         */
	uint16_t handle; /* the xmem object handle                  */
	uint8_t  zone;   /* zone id 1-4; 0: an unbound blob         */
	uint8_t  view;   /* CODE: its prepared view id; DATA: 0     */
	uint16_t base;   /* the zone's base address; blob: 0        */
	uint16_t flags;  /* 0                                       */
};

/**
 * Four-byte low-window SEG_INFO request with segment id1..count,reserved0 and
 * borrowed writable output pointer. Does not allocate a segment or map its
 * zone. Native SDCC layout is packed without inserted field padding; multibyte
 * fields are little-endian. Size/offset assertions pin the layout where
 * present. This record owns no allocation.
 */
struct kos_seg_info_args {
	uint8_t  segment;
	uint8_t  reserved;
	uint16_t buffer;
};

#if defined(__SDCC)
_Static_assert(sizeof(struct kos_seg_info) == 12,
	       "Mk2 seg info record must be 12 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_seg_info, zone) == 6 &&
	       __builtin_offsetof(struct kos_seg_info, view) == 7 &&
	       __builtin_offsetof(struct kos_seg_info, base) == 8 &&
	       __builtin_offsetof(struct kos_seg_info, flags) == 10,
	       "Mk2 seg info zone, view, base, flags");
#endif

#endif /* KOS_SEG_H */
