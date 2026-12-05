/**
 * event.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_EVENT_H
#define KOS_SDK_EVENT_H

#include "kos/types.h"
#include "kos/errno.h"

/**
 * Application callback on the permanent process stack with IRQs enabled,
 * count/missed accumulated by nucleus. Handler and all reachable code remain
 * permanent and never enter CODE veneers. Return normally to trampoline;
 * nucleus unwinds/redelivers retained event frame. Keep work short and avoid
 * state interrupted foreground code can be mutating. Low marshaling section
 * is saved, but console/key/stdio/global SDK state is not generally reentrant.
 */
typedef void (*kos_event_handler_t)(unsigned int count, unsigned int missed);

/**
 * Marshal the truncated8-bit handle, handler address and permanent trampoline
 * through shared scratch. Handler0 unsubscribes; return raw syscall status.
 * Handler and reachable code must remain permanent, avoid interrupted mutable
 * SDK state outside the saved low-data blocks, and obey the event ABI.
 */
int notify(int handle, kos_event_handler_t handler);

/**
 * Encode period_counts as four little-endian payload bytes and call TIMER
 * EVENT without a descriptor. Return provider result. Zero stops; nonzero
 * periods use modular signed-half-range scheduling assumptions; no independent
 * hardware timing guarantee.
 */
int timer_event(int handle, uint32_t period_counts);

#endif /* KOS_SDK_EVENT_H */
