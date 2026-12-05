/* KonaOS kernel-private interrupt-registry interface (kernel/irq).
 *
 * The driver-facing interrupt contract is kernel/include/irq_types.h: the
 * `irq_source_t`/`irq_handler_t` types, the logical source enum, and the
 * result codes.  A resident driver claims and releases sources only
 * through the bootstrap interface's `irq_claim`/`irq_release`
 * (drivers/include/driver.h).
 *
 * This header owns the executive lifecycle, the dispatch
 * diagnostics, the platform quiesce hook, and the common-resident
 * interrupt-state lock.  Kernel subsystems include it from this explicit
 * owning path.
 */

#ifndef KONAOS_KERNEL_IRQ_PRIVATE_H
#define KONAOS_KERNEL_IRQ_PRIVATE_H

#include "irq_types.h"

/**
 * Initialize registry/diagnostics and install IM2, enabling IRQs on return.
 * Exclusive startup, system context and fixed/common state must be ready; does
 * not preserve entry IFF.
 */
void irq_init(void);
/**
 * Claim source with non-NULL handler in the linked fixed _CODE address range
 * and borrowed context. Returns IRQ_OK, IRQ_EINVAL for invalid source/address,
 * or IRQ_EBUSY when occupied. Caller keeps code/context live through release;
 * no allocation. Context is published before handler under saved-IFF lock;
 * driver code uses the fixed IPC trampoline.
 */
int irq_claim(irq_source_t source, irq_handler_t handler, void *context);
/**
 * Release source registration. Returns IRQ_OK, IRQ_EINVAL for invalid source,
 * IRQ_ENOENT if unclaimed. Clears borrowed pointers under saved-IFF lock; does
 * not quiesce hardware or free context. Caller coordinates peripheral
 * shutdown.
 */
int irq_release(irq_source_t source);

/**
 * Write five bytes to out: unexpected and unclaimed uint16 little-endian, then
 * last source. out is borrowed writable memory, valid in system mapping.
 * Snapshot masks IRQs and restores prior IFF; counters wrap, with no status
 * return.
 */
void irq_diag_counters(uint8_t *out);

/**
 * Stop unclaimed CTC0, CTC2 or CTC3; other logical sources are ignored. Fixed
 * system-context IRQ hook, caller owns masked nonnested dispatch. No
 * acknowledgement or error status.
 */
void platform_irq_quiesce(irq_source_t source);
/**
 * Reset every physical CTC channel before personality takeover. Caller owns
 * serialized hardware shutdown; this changes no CPU interrupt mode/state and
 * returns no status.
 */
void platform_ctc_quiesce_all(void);

/**
 * Common-resident lock: sample IFF2 up to three times around the LD A,I IRQ
 * race, DI, return sampled enabled state as 0/1 in both A and L. No DAT or
 * stack switch. NMI is not masked; nested locks restore correctly only with
 * matching saved tokens.
 */
uint8_t irq_arch_lock(void);
/**
 * Restore a matching lock token: zero leaves IRQs masked, nonzero uses EI
 * followed by RET. sdcccall(1) argument in A; no DAT change and no validation.
 * Caller must not enable while another critical section owns the lock.
 */
void irq_arch_unlock(uint8_t enabled);
/**
 * System/fixed startup primitive: DI, initialize vector page and FF guard,
 * load I, select IM2, EI/RET. Leaves IRQs enabled regardless of entry state;
 * all transition state/stacks must already be reserved and valid.
 */
void irq_arch_init(void);

#endif /* KONAOS_KERNEL_IRQ_PRIVATE_H */
