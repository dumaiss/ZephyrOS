/**
 * idle_input.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#define KOS_IDLE_INPUT_WAKES  16u
#define KOS_IDLE_INPUT_WINDOW 156u

/**
 * Shared count of future fast idle_input calls, refreshed to156 on input and
 * decremented once per call. It is not an independently measured IRQ/timer
 * count.
 */
static unsigned char idle_input_fast; /* wakes left at the per-tick rate */

/**
 *  When fast counter nonzero, decrement once per call and invoke idle once;
 * otherwise invoke idle16times.
 * @see user/sdk/include/kos/process.h for caller contract.
 */
void idle_input(void)
{
	unsigned char wakes;

	if (idle_input_fast != 0u) {
		--idle_input_fast;
		idle();
		return;
	}
	for (wakes = 0u; wakes < KOS_IDLE_INPUT_WAKES; ++wakes) {
		idle();
	}
}

/**
 *  Set singleton fast-call budget to156 for later idle_input calls; does not
 * inspect timer or drain input.
 * @see user/sdk/include/kos/process.h for caller contract.
 */
void idle_input_ready(void)
{
	idle_input_fast = KOS_IDLE_INPUT_WINDOW;
}
