/*
 * KonaOS nucleus: the real-time interrupt (architecture 4.12, abi/kos/rt.h).
 * Cold syscall bodies, the boot-time vectors and the release hooks.
 */

#ifndef KOS_KERNEL_SYSCALL_RT_H
#define KOS_KERNEL_SYSCALL_RT_H

#include "kos/types.h"
#include "memory.h"

/**
 * Initialize common JP idle plus RETN bytes and clear RT owner before any
 * owned NMI source runs. Caller supplies exclusive boot phase and common
 * mapping. Bootstrap/loader separately install page-zero JP vectors; no timer
 * is started here.
 */
void kos_rt_boot(void);


/**
 * Inspect common vector target without a DAT change. Nonzero means target
 * differs from idle, not that IOC clock is active or an acknowledged RT owner
 * exists; caller must not infer hardware status.
 */
#define KOS_RT_ROUTED() \
	(*(volatile const uint16_t *)(KOS_RT_VECTOR + 1u) != KOS_RT_IDLE)

/**
 * If pid owns RT routing, install idle target before clearing ownership.
 * Other owners remain unchanged; does not release a device handle or stop the
 * IOC clock itself. Caller supplies supported pid and lifecycle
 * serialization.
 */
void kos_rt_release_process(uint8_t pid);

/**
 * Unconditionally install common idle RETN target and clear RT owner.
 * Takeover caller masks IRQs; this neither stops NMI generation nor
 * acknowledges an IOC release.
 */
void kos_rt_quiesce(void);

/**
 * Validate block and handler inside KOS_RT_REGION_BASE..BASE+SIZE, then
 * refuse other owner with EBUSY or publish pid+1 and route to handler. Return
 * zero/EINVAL/EBUSY. Address range is checked, executable bytes and handler
 * correctness are caller responsibilities; no timer start or DAT change.
 */
void kos_rt_register(uint16_t block);
/**
 * Release routing only if current process owns it, then publish success zero
 * even when it owned nothing. Device/clock release is independent.
 */
void kos_rt_release(void);
/**
 * Validate block/output window, stage eight-byte region/owner-state record
 * and copy to caller. Publish zero, EINVAL or EFAULT if copy helper reports
 * failure. Shared staging is serialized; no routing change or mapping
 * activation.
 */
void kos_rt_info(uint16_t block);

#endif /* KOS_KERNEL_SYSCALL_RT_H */
