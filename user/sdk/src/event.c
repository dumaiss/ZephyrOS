/**
 * event.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "kos/event.h"
#include "kos/protocol.h"
#include "kos/syscall.h"

#include "kos_internal.h"

/* The libkos trampoline the nucleus returns to for a delivery.  Its
 * address is only ever passed as the subscription block's `trampoline`; a
 * program never calls it. */
extern void kos_event_entry(unsigned int count, unsigned int missed);

/**
 *  Marshal the truncated8-bit handle, handler address and permanent trampoline
 * through shared scratch.
 * @see user/sdk/include/kos/event.h for caller contract.
 */
int notify(int handle, kos_event_handler_t handler)
{
	kos_scratch.notify.handle = (unsigned char)handle;
	kos_scratch.notify.reserved = 0u;
	kos_scratch.notify.handler = (unsigned int)handler;
	kos_scratch.notify.trampoline = (unsigned int)kos_event_entry;
	return kos_ipc_raw(KOS_SYSCALL_NOTIFY, &kos_scratch.notify);
}

/**
 *  Encode period_counts as four little-endian payload bytes and call TIMER
 * EVENT without a descriptor.
 * @see user/sdk/include/kos/event.h for caller contract.
 */
int timer_event(int handle, uint32_t period_counts)
{
	struct kos_ipc_request req;

	req.frame.op = KTIMER_OP_EVENT;
	req.frame.flags = 0u;
	req.frame.desc = KOS_IPC_DESC_NONE;
	req.frame.arg0 = 0u;
	req.frame.arg1 = 0u;
	req.frame.payload[0] = (unsigned char)(period_counts & 0xFFu);
	req.frame.payload[1] = (unsigned char)((period_counts >> 8) & 0xFFu);
	req.frame.payload[2] = (unsigned char)((period_counts >> 16) & 0xFFu);
	req.frame.payload[3] = (unsigned char)((period_counts >> 24) & 0xFFu);
	req.buffer = (void *)0;
	req.length = 0u;
	req.direction = KOS_IPC_DESC_IN;
	return call((unsigned char)handle, &req);
}
