/* Fixed-source native IRQ registry and dispatcher. */
#include "irq_types.h"
#include "platform.h"

#include "irq_private.h"

/**
 * Common byte set by the assembly source stub/gate, read by the nonnested ISR
 * dispatcher. Valid logical source ids are below IRQ_SOURCE_COUNT.
 */
extern volatile uint8_t irq_active_source;
/**
 * Linked _CODE end marker, not a byte to read. Registry validation uses its
 * address as the exclusive fixed-code upper bound; code_end.asm must be linked
 * last.
 */
extern uint8_t irq_kernel_code_end;

/**
 * IRQ executive-owned fixed-core callback table. NULL means unclaimed; claim
 * publishes context before handler under IRQ lock; dispatch runs nonnested
 * with IRQs masked.
 */
static irq_handler_t handlers[IRQ_SOURCE_COUNT];
/**
 * Borrowed callback contexts paired with handlers. The registrant keeps each
 * context live until release and any synchronous handler has returned;
 * executive does not allocate or free it.
 */
static void *contexts[IRQ_SOURCE_COUNT];
/**
 * Wrapping 16-bit count of out-of-range source ids, owned by ISR dispatch;
 * init clears and diagnostics snapshot under IRQ lock.
 */
static uint16_t unexpected;
/**
 * Wrapping 16-bit count of valid sources with no handler; increments before
 * platform quiesce. Diagnostics snapshot under IRQ lock.
 */
static uint16_t unclaimed;
/**
 * Most recent dispatcher source id, including invalid ids; initialized to
 * IRQ_SOURCE_COUNT sentinel.
 */
static irq_source_t last_source;

/**
 * Accept a non-NULL callback address in [KOS_NUCLEUS_BASE,
 * &irq_kernel_code_end). This is a range check, not an instruction-boundary or
 * signature proof. A driver registers the fixed IPC trampoline, which owns
 * domain mapping.
 */
static uint8_t handler_is_valid(irq_handler_t handler)
{
	uint16_t address = (uint16_t)handler;

	if (handler != (irq_handler_t)0) {
		if (address >= KOS_NUCLEUS_BASE &&
		    address < (uint16_t)&irq_kernel_code_end) {
			return 1;
		}
	}
	return 0;
}

/**
 * Clear callback/context registry and diagnostics before irq_arch_init
 * publishes IM2 and enables IRQs. Initialization requires system mapping and
 * exclusive startup ownership; it is not a preserve-IFF operation.
 */
void irq_init(void)
{
	uint8_t source;

	for (source = 0; source < IRQ_SOURCE_COUNT; ++source) {
		handlers[source] = (irq_handler_t)0;
		contexts[source] = (void *)0;
	}
	unexpected = 0;
	unclaimed = 0;
	last_source = IRQ_SOURCE_COUNT;
	irq_arch_init();
}

/**
 * Validate source and fixed-code callback before locking. Publish context
 * before callback while IRQs are masked; occupied slots return IRQ_EBUSY
 * without mutation. Restore the sampled IFF token after either locked path.
 */
int irq_claim(irq_source_t source, irq_handler_t handler, void *context)
{
	uint8_t enabled;
	int result = IRQ_OK;

	if (source >= IRQ_SOURCE_COUNT || !handler_is_valid(handler)) {
		return IRQ_EINVAL;
	}
	enabled = irq_arch_lock();
	if (handlers[source] != (irq_handler_t)0) {
		result = IRQ_EBUSY;
	} else {
		contexts[source] = context;
		handlers[source] = handler;
	}
	irq_arch_unlock(enabled);
	return result;
}

/**
 * Validate source, then clear callback and context together under saved-IFF
 * IRQ lock. Missing registrations return IRQ_ENOENT. Does not stop hardware or
 * free the borrowed context.
 */
int irq_release(irq_source_t source)
{
	uint8_t enabled;
	int result = IRQ_OK;

	if (source >= IRQ_SOURCE_COUNT) {
		return IRQ_EINVAL;
	}
	enabled = irq_arch_lock();
	if (handlers[source] == (irq_handler_t)0) {
		result = IRQ_ENOENT;
	} else {
		handlers[source] = (irq_handler_t)0;
		contexts[source] = (void *)0;
	}
	irq_arch_unlock(enabled);
	return result;
}

/**
 * Assembly-only system-context ISR on irq_isr_stack with IRQs masked. Record
 * source; invalid ids count as unexpected, unclaimed sources count and
 * quiesce, otherwise call the borrowed handler synchronously. Handler must
 * preserve nonnesting and restore any temporary mapping.
 */
void irq_dispatch(void)
{
	irq_source_t source = irq_active_source;
	irq_handler_t handler;

	last_source = source;
	if (source >= IRQ_SOURCE_COUNT) {
		++unexpected;
		return;
	}
	handler = handlers[source];
	if (handler == (irq_handler_t)0) {
		++unclaimed;
		platform_irq_quiesce(source);
		return;
	}
	handler(contexts[source]);
}

/**
 * Copy two wrapping 16-bit counters little-endian followed by last_source
 * while IRQs are masked. Caller supplies five writable bytes outside mappings
 * a callback can hide; the lock prevents torn counter pairs and restores prior
 * IFF.
 */
void irq_diag_counters(uint8_t *out)
{
	uint16_t snapshot;
	uint8_t state = irq_arch_lock();

	snapshot = unexpected;
	out[0] = (uint8_t)(snapshot & 0xFFu);
	out[1] = (uint8_t)(snapshot >> 8);
	snapshot = unclaimed;
	out[2] = (uint8_t)(snapshot & 0xFFu);
	out[3] = (uint8_t)(snapshot >> 8);
	out[4] = (uint8_t)last_source;
	irq_arch_unlock(state);
}
