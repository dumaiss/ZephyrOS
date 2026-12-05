/**
 * timer.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_TIMER_H
#define KOS_SDK_TIMER_H

#include "kos/types.h"
#include "kos/errno.h"

/**
 * Bind timer publication, require TIMER type, return owned handle or error.
 * Wrong type attempts unbind ignoring result; caller releases handle.
 */
int timer_open(void);

/**
 * Reject null now; descriptor-free NOW then copy four little-endian payload
 * bytes only after nonnegative result. Return0 or negative error. Borrowed
 * writable output and live timer handle required; driver snapshot can lag a
 * pending IRQ.
 */
int timer_now(int handle, uint32_t *now);

/**
 * Convert counts to microseconds using25*counts+3*counts/5 with target
 * unsigned32 intermediate wrap and truncation. Caller bounds elapsed interval
 * to avoid overflow; no clock read.
 */
uint32_t timer_us(uint32_t counts);

/**
 * Read initial count then poll until unsigned elapsed reaches floor(us*5/128).
 * Propagate timer errors; reset stall counter only after>=250counts and return
 * ETIMEDOUT after100000reads without that progress. Conversion rounds DOWN, so
 * not an at-least-us delay promise. Depends on live progressing clock;
 * IRQ/service time is unbounded here.
 */
int timer_wait_us(int handle, uint32_t us);

#endif /* KOS_SDK_TIMER_H */
