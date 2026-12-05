/* KonaOS kernel-private device-event interface (kernel/event).
 *
 * A device event is a signal a resident driver raises for an application
 * that subscribed to it: the driver keeps owning its interrupt and calls
 * event_post(), and the nucleus delivers the event to the subscriber - once
 * the subscriber is the process running again - by building a 22-byte frame
 * on the program's own stack and returning to the libkos trampoline.  The
 * rules are architecture 4.5/4.10; the frame layout, the pick/enter/unwind
 * primitives and every cell they read live in kernel/event/event_common.asm
 * (common memory: the delivery runs under the application's own latch).
 *
 * This header owns the table shape the assembly and the C halves share, the
 * fixed-core post path and the cold-half syscall and teardown bodies.  The
 * table is 4 subscriptions, one per (process, handle) pair, plus one
 * `in_handler` flag per process slot.
 *
 * Ledger (docs/memory.md): the table and the delivery state are permanent
 * common memory, reachable from driver-interrupt context, which runs with
 * the driver domain mapped at entries 3-6 and cold data hidden.
 */

#ifndef KONAOS_KERNEL_EVENT_EVENT_H
#define KONAOS_KERNEL_EVENT_EVENT_H

#include "kos/types.h"

/* Subscriptions: one row per (process, handle).  A second NOTIFY on a
 * handle the process already subscribed to replaces the handler. */
#define KOS_EVENT_MAX 4u

/* Row stride in bytes; the assembly walks the table with this stride and
 * reads the offsets below.  tests/test_events.py pins the two against each
 * other. */
#define KOS_EVENT_ROW_SIZE 12u

/* One flag per process slot (PROCESS_TABLE_SIZE), indexed by pid. */
#define KOS_EVENT_IN_HANDLER_SIZE 7u

/* Offsets inside one row, matching the assembly's byte addressing. */
#define KOS_EVENT_OFF_OWNER      0u /* process slot; 0 marks a free row  */
#define KOS_EVENT_OFF_BANK       1u /* the owner's page-zero identity         */
#define KOS_EVENT_OFF_PENDING    2u /* events waiting for delivery      */
#define KOS_EVENT_OFF_MISSED     4u /* events dropped since the last one */
#define KOS_EVENT_OFF_TRAMPOLINE 6u /* libkos's event entry, in the owner */
#define KOS_EVENT_OFF_HANDLER    8u /* the application handler          */
#define KOS_EVENT_OFF_HANDLE    10u /* the bound handle the row serves  */
#define KOS_EVENT_OFF_RESERVED  11u

/**
 * Kernel/assembly shared 12-byte subscription record, packed by SDCC and
 * indexed by sub-1 in common RAM. owner=0 makes the row free; a live row binds
 * one (pid, handle), page-zero identity, handler and trampoline.
 * pending/missed are saturating 16-bit counters drained together on delivery.
 * Fields follow KOS_EVENT_OFF_* and assembly EVENT_ROW; teardown invalidates
 * owner before reuse, with IRQ serialization. Not an application-owned
 * allocation.
 */
struct kos_event_row {
	uint8_t owner;      /* +0: the process slot, 0 when the row is free */
	uint8_t bank;       /* +1: the owner's page-zero identity */
	uint16_t pending;   /* +2 */
	uint16_t missed;    /* +4 */
	uint16_t trampoline;/* +6 */
	uint16_t handler;   /* +8 */
	uint8_t handle;     /* +10 */
	uint8_t reserved;   /* +11 */
};

/**
 * Common subscription pool, lifetime of the kernel. Init clears it before
 * drivers post; notify/teardown own row binding and serialized ISR posts own
 * counters. Assembly delivery sees it in either DAT context.
 */
extern struct kos_event_row kos_event_table[KOS_EVENT_MAX];
/**
 * Common per-pid nonnesting delivery flags. Enter sets, EVENT_RETURN and
 * process teardown clear; a suspended handler retains its pid slot.
 */
extern uint8_t kos_event_in_handler[KOS_EVENT_IN_HANDLER_SIZE];
/**
 * Common per-pid pointers to 22-byte frames borrowed from permanent process-
 * stack pages. Exit paths publish, EVENT_RETURN reuses, unwind consumes;
 * process lifetime bounds the pointers.
 */
extern uint16_t kos_event_frame[KOS_EVENT_IN_HANDLER_SIZE];
/**
 * Common per-pid page-zero identity saved on handler entry for EVENT_RETURN.
 * It identifies the working context, not a complete eight-page mapping
 * snapshot.
 */
extern uint8_t kos_event_frame_latch[KOS_EVENT_IN_HANDLER_SIZE];
/**
 * Common single-transition pointer selected by pick; zero means no deliverable
 * row. Valid only under the masked exit/EVENT_RETURN sequence until enter
 * consumes it; not the subscription record type.
 */
extern uint16_t kos_event_row;
/**
 * Common single-transition mapping value: 0 system, nonzero working page-zero
 * identity. Exit checks and EVENT_RETURN set it with IRQs masked before
 * pick/enter/unwind.
 */
extern uint8_t kos_event_latch;
/**
 * Common advisory scan hint, set by posts and recomputed by pick. It may
 * remain set after unsubscribe or initialization; owner/pending checks
 * determine actual delivery.
 */
extern uint8_t kos_event_maybe;

/* --- common primitives (kernel/event/event_common.asm) ------------------- */

/**
 * Return the working page-zero identity from irq_saved_latch when in_irq is
 * nonzero and that context is a program; otherwise return
 * kos_gate_saved_latch. IRQ/system paths rely on an active syscall crossing
 * for the fallback. No DAT change.
 */
uint8_t kos_event_post_bank(uint8_t in_irq);

/**
 * Assembly IRQ-exit helper: with IRQs masked, restored interrupted context and
 * saved register blocks still live, return if no application event is
 * deliverable, otherwise build a process-stack frame and enter the trampoline
 * through EI/RETI. Never called as an ordinary application C API.
 */
void kos_event_irq_exit(void);
/**
 * Assembly syscall-exit helper: requires restored caller mapping/SP, result
 * globals and ABI-preserved registers. Deliver only for an enabled caller
 * returning below common; otherwise return unchanged. Delivery embeds syscall
 * results and never returns to the gate.
 */
void kos_event_syscall_exit(void);

/**
 * Return kos_gate_saved_sp + 2, the frame above the trampoline RST return PC.
 * Requires an active EVENT_RETURN gate and readable common saved state; no
 * frame validation or ownership transfer.
 */
uint16_t kos_event_return_frame(void);

/**
 * With IRQs masked, scan the lowest pending row matching kos_event_latch,
 * excluding active handlers; publish its address in kos_event_row and return
 * that address, or zero. Common state only; no DAT change. The hint is
 * advisory and is cleared/rebuilt during a full scan.
 */
uint16_t kos_event_pick(void);

/**
 * Consume the selected row and published per-owner frame with IRQs masked.
 * Mark handler active, save its mapping identity, restore working context,
 * switch to frame stack and drain pending/missed. Enter trampoline through
 * EI/RETI with BC=handler, HL=count, DE=missed. No ordinary return.
 */
void kos_event_enter(void);

/**
 * Consume frame in HL (sdcccall(1)), restore kos_event_latch before SP, then
 * alternate and primary registers and interrupted PC. Caller supplies a valid
 * 22-byte frame on mapped permanent stack pages and masks IRQs. Leaves via
 * EI/RET; does not preserve a disabled original IFF.
 */
void kos_event_unwind(uint16_t frame);

/* --- fixed-core body (kernel/event/event.c) ------------------------------ */

/**
 * Initialize subscription fields and per-pid flags/frame pointers before
 * driver initialization. Requires exclusive startup access in system context;
 * the scan hint is not explicitly initialized. No allocation or IRQ enable.
 */
void kos_event_init(void);

/**
 * Post to sub in 1..KOS_EVENT_MAX; invalid/free rows are ignored. bank is the
 * served process page-zero identity: match saturates pending and sets the
 * hint, mismatch saturates missed. Fixed code/common state; no lock
 * internally, so caller serializes against teardown and other posts.
 */
void kos_event_post(uint16_t sub, uint8_t bank);

/* --- cold-half bodies (kernel/event/event_syscall.c) --------------------- */

/**
 * SYS_NOTIFY: block is a checked page-zero kos_notify_args address for the
 * running process. Success returns syscall result 0; invalid
 * block/reserved/code range gives EINVAL, namespace failure propagates,
 * unsubscribe without a row gives ENOENT, unsupported endpoint gives ENOTSUP,
 * full table gives ENOSPC. New driver negative status propagates; positive
 * refusal becomes EBUSY. New binding lives until handle/process teardown or
 * unsubscribe; handler/trampoline are borrowed process code below common.
 * Existing binding only replaces code pointers. Unsubscribe removes locally
 * and ignores driver refusal. Runs through the system-context syscall gate;
 * not reentrant.
 */
void kos_event_notify(uint16_t block);

/**
 * SYS_EVENT_RETURN: valid handler delivery closes handler-owned views, drains
 * another event or unwinds the saved frame with IRQs enabled. Invalid pid/flag
 * returns syscall EINVAL. Thus only the valid path never returns; requires the
 * trampoline-created frame and active gate.
 */
void kos_event_return(void);

/**
 * Remove rows matching pid/handle under saved-IFF IRQ lock. No return status
 * or driver call; VFS owns KOS_OP_RELEASE. Caller owns serialized handle
 * teardown; unrelated rows/handler flag remain.
 */
void kos_event_handle_release(uint8_t pid, uint8_t handle);

/**
 * Remove all pid rows and clear its handler flag when pid is in range, under
 * saved-IFF IRQ lock. Caller separately releases process mappings/views; no
 * driver notification or validation error.
 */
void kos_event_process_exit(uint8_t pid);

#endif /* KONAOS_KERNEL_EVENT_EVENT_H */
