/**
 * Native real-time route ABI. One process owns a common-region NMI handler;
 * registration changes route only, separate exclusive /dev/rtclock IPC
 * starts/stops controller clock. Handler/code/data stay in common memory,
 * preserve used registers, push at most KOS_RT_STACK_MAX in addition to CPU
 * NMI PC, perform no syscall/map change and RETN within period. Register
 * syscall checks address range, not handler code/timing/stack compliance. RT
 * ownership blocks /system recovery accesses and reboot. Teardown/SDK close
 * attempt clock release; ignored provider failures are not acknowledged
 * hardware-stop proof. Physical timing remains separately validated.
 */

#ifndef KOS_RT_H
#define KOS_RT_H

#include "kos/types.h"

/**
 * RST30 selector for rt register; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_RT_REGISTER 0x10u
/**
 * RST30 selector for rt release; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_RT_RELEASE  0x11u
/**
 * RST30 selector for rt info; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_RT_INFO     0x12u

/* The RT region: common memory lent to the owner. */
#define KOS_RT_REGION_BASE 0xF000u
#define KOS_RT_REGION_SIZE 0x0D00u      /* F000h-FCFFh */

/* The rates the RT clock accepts, Hz. */
#define KOS_RT_RATE_MIN 1000u
#define KOS_RT_RATE_MAX 32000u

/* The handler's stack budget on the interrupted stack, bytes: one push
 * (the NMI's own return address comes on top).  The system's smallest
 * stacks are sized for a maskable interrupt plus this tick. */
#define KOS_RT_STACK_MAX 2u

/* The last maskable interrupt's source: a common byte the nucleus writes
 * at every maskable interrupt's entry and an NMI never touches.  No source
 * is KOS_IRQ_NO_SOURCE, so a wait that must not end on a tick (idle) can
 * store that value and halt until the byte changes. */
#define KOS_IRQ_LAST_SOURCE 0xFE06u
#define KOS_IRQ_NO_SOURCE   0xFFu

/**
 * Two-byte low-window NMI handler address. Caller owns common-region
 * position-independent code/data and obeys register/stack/RETN/no-mapping
 * rules; registration only routes vector, controller clock hold is separate.
 * Native SDCC layout is packed without inserted field padding; multibyte
 * fields are little-endian. Size/offset assertions pin the layout where
 * present. This record owns no allocation.
 */
struct kos_rt_register_args {
	uint16_t handler;
};

/* SYS_RT_RELEASE 11h {} -> 0.  A caller that does not hold the interrupt
 * changes nothing. */

/**
 * Two-byte low-window output pointer to writable eight-byte RT snapshot; no
 * interrupt ownership is acquired. Native SDCC layout is packed without
 * inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_rt_info_args {
	uint16_t buffer;
};

#define KOS_RT_FREE   0u   /* nobody holds the interrupt */
#define KOS_RT_MINE   1u   /* the caller holds it        */
#define KOS_RT_OTHER  2u   /* another program holds it   */

/**
 * Eight-byte RT snapshot of common region/base, held status relative to caller
 * and reserved0bytes. Nucleus owns route lifetime, caller owns copied
 * snapshot; no handler validity/timing proof. Native SDCC layout is packed
 * without inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_rt_info {
	uint16_t region_base;
	uint16_t region_size;
	uint8_t  held;        /* KOS_RT_FREE / _MINE / _OTHER */
	uint8_t  reserved[3];
};

#if defined(__SDCC)
_Static_assert(sizeof(struct kos_rt_register_args) == 2,
	       "rt register block must be 2 packed bytes");
_Static_assert(sizeof(struct kos_rt_info_args) == 2,
	       "rt info block must be 2 packed bytes");
_Static_assert(sizeof(struct kos_rt_info) == 8,
	       "rt info record must be 8 packed bytes");
#endif

#endif /* KOS_RT_H */
