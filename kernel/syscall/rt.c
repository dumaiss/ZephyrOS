/*
 * KonaOS Mk2 real-time interrupt routing (architecture 4.12).
 *
 * The IO controller pulses NMI. Every page-zero image carries JP
 * KOS_RT_VECTOR at 0066h, installed by bootstrap or exec. The common vector
 * targets the owner's handler or KOS_RT_IDLE (RETN); its target changes
 * with one 16-bit store. Object copies use copy windows and leave page zero
 * intact. The NMI path performs no mapping changes.
 * One process owns the interrupt. Its exit releases registration and its
 * /dev/rtclock hold. Nothing here runs on the tick.
 */

#include "kos/errno.h"
#include "kos/rt.h"
#include "memory.h"
#include "process.h"
#include "kernel/syscall/diag.h"
#include "kernel/syscall/rt.h"

/**
 * Cold RT routing owner encoded pid+1, zero free. Registration/release own
 * mutation; it tracks handler routing separately from device/clock ownership.
 */
static uint8_t rt_owner;


_Static_assert(KOS_RT_VECTOR == 0xEF08u && KOS_RT_IDLE == 0xEF0Bu,
	       "rt_route stores the target at KOS_RT_VECTOR + 1 (EF09h)");

/**
 * Store HL target at EF09h with one Z80 word store, then RET (naked
 * sdcccall(1)). Caller keeps common vector valid; no DI/EI, remap or stack
 * switch occurs. AF/BC/DE/IX/IY and alternate registers untouched; HL remains
 * target. NMI observes instruction boundaries; no general multiprocessor
 * atomicity claim.
 */
static void rt_route(uint16_t target) __naked
{
	(void)target;
	__asm
		ld	(0xEF09),hl
		ret
	__endasm;
}

/**
 * Initialize common JP idle plus RETN bytes and clear RT owner before any
 * owned NMI source runs. Caller supplies exclusive boot phase and common
 * mapping. Bootstrap/loader separately install page-zero JP vectors; no timer
 * is started here.
 *
 * Implementation walkthrough:
 * 1. Install JP idle target and RETN bytes before any owned NMI source can run.
 * 2. Publish unowned routing after complete vector construction; caller owns
 * exclusive boot phase.
 */
void kos_rt_boot(void)
{
	volatile uint8_t *vector = (volatile uint8_t *)KOS_RT_VECTOR;

	/* Phase 1: Install JP idle target and RETN bytes before any owned NMI source can
	 * run.
	 */
	vector[0] = 0xC3u;                           /* JP KOS_RT_IDLE */
	vector[1] = (uint8_t)KOS_RT_IDLE;
	vector[2] = (uint8_t)(KOS_RT_IDLE >> 8);
	vector[3] = 0xEDu;                           /* RETN           */
	vector[4] = 0x45u;
	/* Phase 2: Publish unowned routing after complete vector construction; caller
	 * owns exclusive boot phase.
	 */
	rt_owner = 0u;
}


/**
 * If pid owns RT routing, install idle target before clearing ownership.
 * Other owners remain unchanged; does not release a device handle or stop the
 * IOC clock itself. Caller supplies supported pid and lifecycle
 * serialization.
 */
void kos_rt_release_process(uint8_t pid)
{
	if (rt_owner != 0u && rt_owner == (uint8_t)(pid + 1u)) {
		rt_route(KOS_RT_IDLE);
		rt_owner = 0u;
	}
}

/**
 * Unconditionally install common idle RETN target and clear RT owner.
 * Takeover caller masks IRQs; this neither stops NMI generation nor
 * acknowledges an IOC release.
 */
void kos_rt_quiesce(void)
{
	rt_route(KOS_RT_IDLE);
	rt_owner = 0u;
}

/**
 * Validate block and handler inside KOS_RT_REGION_BASE..BASE+SIZE, then
 * refuse other owner with EBUSY or publish pid+1 and route to handler. Return
 * zero/EINVAL/EBUSY. Address range is checked, executable bytes and handler
 * correctness are caller responsibilities; no timer start or DAT change.
 */
void kos_rt_register(uint16_t block)
{
	const struct kos_rt_register_args *args =
		(const struct kos_rt_register_args *)block;
	uint8_t me = (uint8_t)(process_current_pid() + 1u);
	uint16_t handler;

	if (!kos_syscall_block_ok(block, sizeof(*args))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	handler = args->handler;
	if (handler < KOS_RT_REGION_BASE ||
	    handler >= (uint16_t)(KOS_RT_REGION_BASE + KOS_RT_REGION_SIZE)) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	if (rt_owner != 0u && rt_owner != me) {
		kos_syscall_error(KOS_EBUSY);
		return;
	}
	rt_owner = me;
	rt_route(handler);
	kos_syscall_success(0);
}

/**
 * Release routing only if current process owns it, then publish success zero
 * even when it owned nothing. Device/clock release is independent.
 */
void kos_rt_release(void)
{
	kos_rt_release_process(process_current_pid());
	kos_syscall_success(0);
}

/**
 * Validate block/output window, stage eight-byte region/owner-state record
 * and copy to caller. Publish zero, EINVAL or EFAULT if copy helper reports
 * failure. Shared staging is serialized; no routing change or mapping
 * activation.
 */
void kos_rt_info(uint16_t block)
{
	const struct kos_rt_info_args *args =
		(const struct kos_rt_info_args *)block;
	uint8_t *record = kos_user_copy_staging;
	uint8_t me = (uint8_t)(process_current_pid() + 1u);

	if (!kos_syscall_block_ok(block, sizeof(*args)) ||
	    !kos_syscall_buffer_ok(args->buffer,
				   (uint16_t)sizeof(struct kos_rt_info))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	record[0] = (uint8_t)KOS_RT_REGION_BASE;
	record[1] = (uint8_t)(KOS_RT_REGION_BASE >> 8);
	record[2] = (uint8_t)KOS_RT_REGION_SIZE;
	record[3] = (uint8_t)(KOS_RT_REGION_SIZE >> 8);
	record[4] = rt_owner == 0u ? KOS_RT_FREE
		: (rt_owner == me ? KOS_RT_MINE : KOS_RT_OTHER);
	record[5] = 0u;
	record[6] = 0u;
	record[7] = 0u;
	if (kos_syscall_bank_write(args->buffer,
				   (uint16_t)sizeof(struct kos_rt_info)) != 0u) {
		kos_syscall_error(KOS_EFAULT);
		return;
	}
	kos_syscall_success(0);
}
