/**
 * timer.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "kos/protocol.h"

/* Consecutive readings without a full tick before a wait gives up on the
 * clock (see timer_wait_us). */
#define TIMER_STALL_READS 100000u

/**
 *  Bind timer publication, require TIMER type, return owned handle or error.
 * @see user/sdk/include/kos/timer.h for caller contract.
 */
int timer_open(void)
{
	unsigned char type = 0u;
	int handle = bind("/dev/timer", 0u, &type);

	if (handle < 0) {
		return handle;
	}
	if (type != KOS_TYPE_TIMER) {
		(void)unbind((unsigned char)handle);
		return -KOS_EINVAL;
	}
	return handle;
}

/**
 *  Reject null now; descriptor-free NOW then copy four little-endian payload
 * bytes only after nonnegative result.
 * @see user/sdk/include/kos/timer.h for caller contract.
 */
int timer_now(int handle, uint32_t *now)
{
	struct kos_ipc_request req;
	int result;

	if (now == (uint32_t *)0) {
		return -KOS_EINVAL;
	}
	req.frame.op = KTIMER_OP_NOW;
	req.frame.flags = 0u;
	req.frame.desc = KOS_IPC_DESC_NONE;
	req.frame.arg0 = 0u;
	req.frame.arg1 = 0u;
	req.buffer = (void *)0;
	req.length = 0u;
	req.direction = KOS_IPC_DESC_IN;
	result = call((unsigned char)handle, &req);
	if (result < 0) {
		return result;
	}
	/* The count is little-endian, the Z80's own order: the four bytes
	 * are the value (shifting each into place costs SDCC far more). */
	{
		uint8_t *out = (uint8_t *)now;

		out[0] = req.frame.payload[0];
		out[1] = req.frame.payload[1];
		out[2] = req.frame.payload[2];
		out[3] = req.frame.payload[3];
	}
	return 0;
}

/**
 *  Convert counts to microseconds using25*counts+3*counts/5 with target
 * unsigned32 intermediate wrap and truncation.
 * @see user/sdk/include/kos/timer.h for caller contract.
 */
uint32_t timer_us(uint32_t counts)
{
	/* 25.6 µs = 25 + 3/5.  The multiplies are shifts and adds, cheaper
	 * than a 32-bit multiply, and the shared library provides the long
	 * division the last term needs. */
	return (counts << 4) + (counts << 3) + counts +
	       (((counts << 1) + counts) / 5u);
}

/**
 *  Read initial count then poll until unsigned elapsed reaches
 * floor(us*5/128).
 * @see user/sdk/include/kos/timer.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Refuse failed initial snapshot before establishing elapsed origin.
 * 2. Convert requested microseconds DOWN to counts, avoiding intermediate
 * multiply overflow.
 * 3. Poll modular elapsed against target; propagate each read error.
 * 4. Reset stall only after full250-count progress;100000unsuccessful polls
 * time out.
 */
int timer_wait_us(int handle, uint32_t us)
{
	uint32_t start;
	uint32_t now;
	uint32_t counts;
	uint32_t last;
	uint32_t stalled = 0u;
	int result = timer_now(handle, &start);

	/* Phase 1 — Refuse failed initial snapshot before establishing
	 * elapsed origin. */
	if (result < 0) {
		return result;
	}
	/* Microseconds to counts: us * 5 / 128, split so every partial
	 * product stays inside 32 bits. */
	/* Phase 2 — Convert requested microseconds DOWN to counts, avoiding
	 * intermediate multiply overflow. */
	counts = ((us >> 7) << 2) + (us >> 7) +
		 ((((us & 0x7Fu) << 2) + (us & 0x7Fu)) >> 7);
	last = start;
	/* Phase 3 — Poll modular elapsed against target; propagate each read
	 * error. */
	for (;;) {
		result = timer_now(handle, &now);
		if (result < 0) {
			return result;
		}
		if ((now - start) >= counts) {
			return 0;
		}
		/* A clock that stops - a dead driver, a channel whose
		 * interrupt was lost - must not hang the caller: one tick
		 * has to arrive within this many readings. */
		/* Phase 4 — Reset stall only after full250-count
		 * progress;100000unsuccessful polls time out. */
		if ((now - last) >= KOS_TIMER_COUNTS_PER_TICK) {
			last = now;
			stalled = 0u;
		} else if (++stalled >= TIMER_STALL_READS) {
			return -KOS_ETIMEDOUT;
		}
	}
}
