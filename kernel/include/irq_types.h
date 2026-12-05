/*
 * KonaOS interrupt contract (types and result codes).
 *
 * This header is what a MOD module and the driver ABI need: the
 * `irq_source_t`/`irq_handler_t` types, the logical source enum, and the
 * claim/release result codes.  The executive lifecycle and registry
 * controls are kernel-private (kernel/irq/irq_private.h).
 */
#ifndef KONAOS_IRQ_H
#define KONAOS_IRQ_H

#include "kos/types.h"

/**
 * One-byte logical registration id; valid registry sources are below
 * IRQ_SOURCE_COUNT, subject to platform callback eligibility checks.
 */
typedef uint8_t irq_source_t;
/**
 * Borrowed callback/context pair; invoked on executive ISR stack with
 * IRQs masked. Handler must obey fixed-residency and nonnested IRQ rules.
 */
typedef void (*irq_handler_t)(void *context);

/**
 * Logical interrupt-source ids and count shared with driver registration.
 * irq_source_t is one byte; irq_handler_t borrows context and runs under
 * nonnested IRQ executive restrictions. IRQ_VDP_FF is the FF fallback id, not
 * a separately installed normal source. IRQ_OK/EINVAL/EBUSY/ENOENT are
 * registry result codes, not positive syscall errno values.
 */
enum {
	IRQ_CTC0 = 0,
	IRQ_CTC1,
	IRQ_CTC2,
	IRQ_CTC3,
	IRQ_SIO0,
	IRQ_SIO1,
	IRQ_VDP_FF,
	IRQ_SOURCE_COUNT
};

#define IRQ_OK       0
#define IRQ_EINVAL  -1
#define IRQ_EBUSY   -2
#define IRQ_ENOENT  -3

/*
 * The executive lifecycle, the dispatch diagnostics, the platform quiesce
 * hooks, and the interrupt-state lock are kernel-private and live in
 * kernel/irq/irq_private.h.  A resident driver uses only the bootstrap
 * interface's `irq_claim`/`irq_release` (drivers/include/driver.h).
 */

#endif
