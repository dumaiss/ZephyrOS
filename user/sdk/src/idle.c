/**
 * idle.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

/** Private assembly wait: last points to common IRQ-source marker; future maskable IRQ is caller precondition. Returns immediately if IFF disabled; NMI-only wakes repeat HALT. No local SP/map switch. */
void kos_idle_halt(volatile uint8_t *last);

/**
 * Program-lifetime cached timer-probe
 * state:0unasked,1halt-capable,2never-halt. idle alone writes; it does not
 * track later source liveness.
 */
static unsigned char idle_mode; /* 0 = not asked yet, 1 = halt, 2 = never */

/**
 *  Cache one timer bind/type probe as halt-capable or never-halt; unbind
 * errors ignored.
 * @see user/sdk/include/kos/process.h for caller contract.
 */
void idle(void)
{
	if (idle_mode == 0u) {
		unsigned char type = 0u;
		int handle = bind("/dev/timer", 0u, &type);

		idle_mode = 2u;
		if (handle >= 0) {
			(void)unbind((unsigned char)handle);
			if (type == KOS_TYPE_TIMER) {
				idle_mode = 1u;
			}
		}
	}
	if (idle_mode == 1u) {
		kos_idle_halt((volatile uint8_t *)KOS_IRQ_LAST_SOURCE);
	}
}
