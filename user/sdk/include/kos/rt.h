/**
 * rt.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_RT_H
#define KOS_SDK_RT_H

#include "kos/types.h"
#include "kos/errno.h"
#include "kos/rt.h"

/**
 * Refuse already-open/rate out of range; register NMI route before binding
 * exclusive rtclock so first tick sees handler. Validate IOC type, start
 * clock, publish handle+1 only on success. After bind/type/start failure
 * attempt unbind and route release ignoring cleanup errors. Handler/code/data
 * obey common RT ABI; shared state nonreentrant.
 */
int rt_open(const void *handler, unsigned int rate_hz);

/**
 * Accept0..255us and store shared gap for future rate/open commands;0 asks
 * controller default. Larger values EINVAL; no immediate hardware action.
 */
int rt_gap(unsigned int us);

/**
 * Require an open clock and rate0 or supported range, else EINVAL. Send rate
 * command with current stored gap;0 stops clock but retains route/hold. Return
 * provider result.
 */
int rt_rate(unsigned int rate_hz);

/**
 * Return0 if already closed. Clear local handle first, attempt stop, unbind
 * and route release, IGNORING all results; always return0. No acknowledged
 * stop guarantee and no automatic retry on a later close.
 */
int rt_close(void);

/**
 * Require nonnull out, stage RT_INFO through shared scratch and return raw
 * status. Caller provides writable native info record; no mapping or hardware
 * hold acquired.
 */
int rt_info(struct kos_rt_info *out);

#endif /* KOS_SDK_RT_H */
