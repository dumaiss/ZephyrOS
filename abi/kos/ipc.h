/**
 * Native synchronous IPC ABI. RST30 CALL uses a low0100h..1FFFh argument
 * block; current caller-map buffers are captured as bounded descriptors, not
 * cross-domain raw pointers. The common syscall gate saves caller SP/map/IFF,
 * selects system context on its common stack and restores caller context on
 * return. Carry-set structural error uses A errno; carry-clear HL is SIGNED
 * provider/nucleus result and can be negative. Completed endpoint invocation
 * writes frame.status at30, and CALL separately writes argument-block status
 * at42; early refusal can retain either stored value. Frame is6-byte
 * prefix+24payload+2status. Descriptor copies check direction/identity/extents
 * and use nucleus copy windows/borrowed spans; no mode10/11 aperture or fixed
 * driver bank model applies. Internal uint16 driver-window arithmetic has a
 * separately recorded wrap limitation; no universal arbitrary-pointer safety
 * guarantee. Native records below own the exact packing and values.
 */

#ifndef KOS_IPC_H
#define KOS_IPC_H

#include "kos/types.h"

/**
 * RST30 selector for call; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_CALL   0x07u

/* The request/reply frame: fixed size, copied at every crossing. */
#define KOS_IPC_FRAME_SIZE   32u
#define KOS_IPC_PAYLOAD_SIZE 24u

/* Nesting limit: calls deep (application -> VFS -> IOC-FAT -> IOC and the
 * loader's upcall chain).  A deeper call is refused with KOS_ENOSPC. */
#define KOS_IPC_MAX_NESTING 4u

/* Descriptor ids are small integers assigned by the nucleus; the frame
 * carries KOS_IPC_DESC_NONE when the call named no buffer. */
#define KOS_IPC_DESC_NONE 0xFFu

/* Largest caller buffer the nucleus captures (one bounded cluster). */
#define KOS_IPC_DESC_MAX 4096u

/* Buffer descriptor directions. */
#define KOS_IPC_DESC_IN  0u /* caller writes, driver reads (copy_in)  */
#define KOS_IPC_DESC_OUT 1u /* driver writes, caller reads (copy_out) */

/* Endpoint registration flags (driver bootstrap interface). */
#define KOS_IPC_EP_REENTRANT 0x01u /* a call into an active endpoint runs */

/**
 * Fixed32-byte request/reply envelope: op/flags/desc/arg0/arg1,24 payload
 * bytes, signed status at offset30. Caller owns request copy, nucleus captures
 * descriptor identity for synchronous lifetime. Completed endpoint writes
 * status; early refusal may leave incoming status unchanged. The six-byte
 * prefix plus24 payload plus2status is32, not8+24. Native SDCC layout is
 * packed without inserted field padding; multibyte fields are little-endian.
 * Size/offset assertions pin the layout where present. This record owns no
 * allocation.
 */
struct kos_ipc_frame {
	uint8_t op;                        /* protocol operation number  */
	uint8_t flags;                     /* protocol flags             */
	uint8_t desc;                      /* nucleus descriptor id      */
	uint8_t arg0;                      /* protocol word 0            */
	uint16_t arg1;                     /* protocol word 1            */
	uint8_t payload[KOS_IPC_PAYLOAD_SIZE]; /* inline payload words   */
	int16_t status;                    /* call status, filled by the nucleus */
};

/**
 * Forty-four-byte low-window CALL block:10-byte wrapper prefix,32-byte frame
 * and DISTINCT signed status at42. frame.status at30 within frame is
 * separately written on completed endpoint invocation. Carry-clear signed
 * primary result can be negative and early refusals can leave either stored
 * status unchanged. SDK serializes this global block. Native SDCC layout is
 * packed without inserted field padding; multibyte fields are little-endian.
 * Size/offset assertions pin the layout where present. This record owns no
 * allocation.
 */
struct kos_ipc_call_args {
	uint8_t handle;
	uint8_t op;
	uint8_t flags;
	uint8_t frame_length;
	uint16_t buffer;
	uint16_t length;
	uint8_t direction;
	uint8_t reserved;
	struct kos_ipc_frame frame;
	int16_t status;
};

#if defined(__SDCC)
_Static_assert(sizeof(struct kos_ipc_frame) == KOS_IPC_FRAME_SIZE,
	       "the IPC frame is fixed at 32 bytes");
_Static_assert(__builtin_offsetof(struct kos_ipc_frame, payload) == 6,
	       "IPC frame payload must follow the header words");
_Static_assert(__builtin_offsetof(struct kos_ipc_frame, status) == 30,
	       "IPC frame status must be the last field");
_Static_assert(sizeof(struct kos_ipc_call_args) == 44,
	       "IPC call argument block must be 44 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_ipc_call_args, frame) == 10,
	       "IPC call frame offset");
_Static_assert(__builtin_offsetof(struct kos_ipc_call_args, status) == 42,
	       "IPC call status offset");
#endif

#endif /* KOS_IPC_H */
