/*
 * KonaOS SYS_PERSONALITY (Zephyr-80 Mk2, abi/kos/xmem.h, docs/abi.md
 * section 8.4, architecture 2.7.6): the one-way handoff to another
 * machine whose 64 KiB space the program built in its object pages.
 * The body runs in cold set 1, beside the object table it resolves the
 * records through (kos_xmem_page); the switch that maps the pages and
 * jumps is fixed-region code (kernel/memory/mk2/dat_map.asm).
 */

#include "kos/syscall.h"
#include "kos/xmem.h"
#include "kos/errno.h"
#include "kos/ipc.h"
#include "kos/protocol.h"
#include "kos/ksound.h"
#include "process.h"
#include "kernel/memory/mk2/pages.h"
#include "kernel/ipc/ipc.h"
#include "kernel/irq/irq_private.h"
#include "kernel/syscall/rt.h"
#include "kernel/vfs/vfs.h"

#include "diag.h"
#include "xmem.h"

/**
 * Attempt one synchronous teardown IPC to named published endpoint. name must
 * be NUL-terminated in at most seven bytes: copy into eight-byte stack rel
 * before cold-set-0 lookup evicts this cold set. Missing endpoint is silently
 * skipped and IPC status is ignored; no acknowledged device shutdown is
 * promised.
 */
static void personality_call(const char *name, uint8_t op, uint8_t arg0,
			     uint16_t arg1)
{
	struct kos_ipc_frame frame;
	char rel[8];
	uint8_t endpoint;
	uint8_t i = 0u;

	do {
		rel[i] = name[i];
	} while (name[i++] != '\0');
	endpoint = vfs_ns_publication_endpoint(rel);
	if (endpoint == 0u) {
		return;
	}
	frame.op = op;
	frame.flags = 0u;
	frame.desc = KOS_IPC_DESC_NONE;
	frame.arg0 = arg0;
	frame.arg1 = arg1;
	(void)ipc_nucleus_call(endpoint, &frame);
}

/**
 * Return whether a 16-bit logical address lies in the half-open linked fixed
 * switch byte range. This compares marker addresses; it does not validate the
 * destination instruction stream.
 */
static uint8_t personality_in_switch(uint16_t address)
{
	return (uint8_t)(address >= (uint16_t)kos_personality_switch &&
			 address < (uint16_t)kos_personality_switch_end);
}

/**
 * Validate eight page records and resolve caller-owned SRAM pages before
 * irreversible takeover. Invalid block/list/count/reserved/handle/page or
 * entry push overlap with fixed switch returns EINVAL. After DI, reset RT
 * routing, attempt IOC RT release and sound reset without checking IPC
 * statuses, stop all CTC channels and call fixed switch. Accepted handoff
 * abandons process/object/driver state in place and never returns; no
 * rollback or returning-personality bridge exists.
 *
 * Implementation walkthrough:
 * 1. Validate complete argument/list window and copy list to stack before
 * resolving
 * pages.
 * 2. Resolve all eight caller-owned pages and reserved fields before any teardown.
 * 3. Refuse entry push bytes overlapping fixed switch; this is not general code
 * validation.
 * 4. Begin irreversible handoff: idle RT route, attempt unchecked IPC shutdowns,
 * stop
 * CTC.
 * 5. Fixed switch maps takeover pages and enters entry; process/object state is
 * abandoned.
 */
void kos_personality_enter(uint16_t block)
{
	struct kos_personality_args *args =
		(struct kos_personality_args *)block;
	struct kos_personality_page list[KOS_PERSONALITY_PAGES];
	uint8_t pages[KOS_PERSONALITY_PAGES];
	uint8_t pid = process_current_pid();
	uint16_t entry;
	uint8_t i;

	/* Phase 1: Validate complete argument/list window and copy list to stack before
	 * resolving pages.
	 */
	if (!kos_syscall_block_ok(block, sizeof(*args)) ||
	    args->count != KOS_PERSONALITY_PAGES || args->reserved != 0u ||
	    !kos_syscall_buffer_ok(args->list, (uint16_t)sizeof(list))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	entry = args->entry;
	kos_pages_copy(kos_caller_map(), args->list, (const uint8_t *)0,
		       (uint16_t)list, (uint16_t)sizeof(list));
	/* Phase 2: Resolve all eight caller-owned pages and reserved fields before any
	 * teardown.
	 */
	for (i = 0u; i < KOS_PERSONALITY_PAGES; ++i) {
		pages[i] = kos_xmem_page(list[i].handle, list[i].page, pid);
		if (pages[i] == 0u || list[i].reserved != 0u) {
			kos_syscall_error(KOS_EINVAL);
			return;
		}
	}
	/* Phase 3: Refuse entry push bytes overlapping fixed switch; this is not general
	 * code validation.
	 */
	if (personality_in_switch((uint16_t)(entry - 2u)) ||
	    personality_in_switch((uint16_t)(entry - 1u))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}

	/* Phase 4: Begin irreversible handoff: idle RT route, attempt unchecked IPC
	 * shutdowns, stop CTC.
	 */
	__asm__("di");
	kos_rt_quiesce();
	personality_call("/ioc", KOS_OP_RELEASE, KIOC_RT_OBJECT, 1u);
	personality_call("/sound", KSOUND_OP_RESET, 0u, 0u);
	platform_ctc_quiesce_all();
	/* Phase 5: Fixed switch maps takeover pages and enters entry; process/object
	 * state is abandoned.
	 */
	kos_personality_switch(pages, entry);
}
