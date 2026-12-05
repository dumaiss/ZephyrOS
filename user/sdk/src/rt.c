/**
 * rt.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos/protocol.h"
#include "kos_internal.h"

/**
 * SDK-owned live rtclock handle+1 or0closed. rt_open publishes after
 * route/bind/start; rt_close clears before ignored stop/release attempts. No
 * concurrent owner; kernel route/clock hold are separate resources.
 */
static unsigned char rt_clock_handle;

/**
 * Per-program requested lane gap,0controller default, retained across closes.
 * rt_gap writes; later rt_clock_rate uses it, not an immediate hardware
 * change.
 */
static unsigned char rt_gap_us;

/**
 * Send IOC RT_CLOCK with configured gap, rate and guard6us using
 * descriptor-free IPC; return result. Caller owns live exclusive rtclock
 * handle; gap is shared per-program state, no local timing measurement.
 */
static int rt_clock_rate(unsigned char handle, unsigned int rate_hz)
{
	struct kos_ipc_request req;

	req.frame.op = KIOC_OP_RT_CLOCK;
	req.frame.flags = 0u;
	req.frame.desc = KOS_IPC_DESC_NONE;
	req.frame.arg0 = rt_gap_us;
	req.frame.arg1 = (uint16_t)rate_hz;
	/* The inline command loop feeds a paced slot within 6 us. */
	req.frame.payload[0] = 6u;
	req.buffer = (void *)0;
	req.length = 0u;
	req.direction = KOS_IPC_DESC_IN;
	return call(handle, &req);
}

/**
 * Attempt raw RT_RELEASE through singleton scratch, ignoring result. It
 * releases route, not an independently acknowledged controller stop.
 */
static void rt_release(void)
{
	(void)kos_ipc_raw(KOS_SYSCALL_RT_RELEASE, &kos_scratch.rt_register);
}

/**
 *  Refuse already-open/rate out of range; register NMI route before binding
 * exclusive rtclock so first tick sees handler.
 * @see user/sdk/include/kos/rt.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Reject local double-open/rate before acquiring resources.
 * 2. Install route before any clock can start; registration refusal acquires
 * nothing.
 * 3. Acquire exclusive controller hold and validate type; failed paths attempt
 * release in reverse order.
 * 4. Start clock only after route/hold, then publish handle+1; failed start
 * attempts both cleanups.
 */
int rt_open(const void *handler, unsigned int rate_hz)
{
	unsigned char type = 0u;
	int handle;
	int result;

	/* Phase 1 — Reject local double-open/rate before acquiring resources. */
	if (rt_clock_handle != 0u) {
		return -KOS_EBUSY;
	}
	if (rate_hz < KOS_RT_RATE_MIN || rate_hz > KOS_RT_RATE_MAX) {
		return -KOS_EINVAL;
	}
	/* Phase 2 — Install route before any clock can start; registration
	 * refusal acquires nothing. */
	kos_scratch.rt_register.handler = (uint16_t)handler;
	result = kos_ipc_raw(KOS_SYSCALL_RT_REGISTER,
			     &kos_scratch.rt_register);
	if (result < 0) {
		return result;
	}
	/* Phase 3 — Acquire exclusive controller hold and validate type;
	 * failed paths attempt release in reverse order. */
	handle = bind("/dev/rtclock", KOS_BIND_EXCLUSIVE, &type);
	if (handle < 0) {
		rt_release();
		return handle;
	}
	if (type != KOS_TYPE_IOC) {
		(void)unbind((unsigned char)handle);
		rt_release();
		return -KOS_ENODEV;
	}
	/* Phase 4 — Start clock only after route/hold, then publish handle+1;
	 * failed start attempts both cleanups. */
	result = rt_clock_rate((unsigned char)handle, rate_hz);
	if (result < 0) {
		(void)unbind((unsigned char)handle);
		rt_release();
		return result;
	}
	rt_clock_handle = (unsigned char)(handle + 1);
	return 0;
}

/**
 *  Accept0..255us and store shared gap for future rate/open commands;0 asks
 * controller default.
 * @see user/sdk/include/kos/rt.h for caller contract.
 */
int rt_gap(unsigned int us)
{
	if (us > 255u) {
		return -KOS_EINVAL;
	}
	rt_gap_us = (unsigned char)us;
	return 0;
}

/**
 *  Require an open clock and rate0 or supported range, else EINVAL.
 * @see user/sdk/include/kos/rt.h for caller contract.
 */
int rt_rate(unsigned int rate_hz)
{
	if (rt_clock_handle == 0u) {
		return -KOS_EINVAL;
	}
	if (rate_hz != 0u &&
	    (rate_hz < KOS_RT_RATE_MIN || rate_hz > KOS_RT_RATE_MAX)) {
		return -KOS_EINVAL;
	}
	return rt_clock_rate((unsigned char)(rt_clock_handle - 1u), rate_hz);
}

/**
 *  Return0 if already closed.
 * @see user/sdk/include/kos/rt.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Closed state returns0 without calls.
 * 2. Capture handle then clear local ownership BEFORE stop attempt; later
 * close cannot retry.
 * 3. Attempt clock stop,unbind and route release in that order, ignoring
 * every result; return0.
 */
int rt_close(void)
{
	unsigned char handle;

	/* Phase 1 — Closed state returns0 without calls. */
	if (rt_clock_handle == 0u) {
		return 0;
	}
	/* Phase 2 — Capture handle and clear local ownership before stop.
	 * A later close cannot retry ignored cleanup failures. */
	handle = (unsigned char)(rt_clock_handle - 1u);
	rt_clock_handle = 0u;
	/* Phase 3 — Attempt clock stop,unbind and route release in that
	 * order, ignoring every result; return0. */
	(void)rt_clock_rate(handle, 0u);
	(void)unbind(handle);
	rt_release();
	return 0;
}

/**
 *  Require nonnull out, stage RT_INFO through shared scratch and return raw
 * status.
 * @see user/sdk/include/kos/rt.h for caller contract.
 */
int rt_info(struct kos_rt_info *out)
{
	if (out == (struct kos_rt_info *)0) {
		return -KOS_EINVAL;
	}
	kos_scratch.rt_info.buffer = (uint16_t)out;
	return kos_ipc_raw(KOS_SYSCALL_RT_INFO, &kos_scratch.rt_info);
}
