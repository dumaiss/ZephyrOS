/*
 * KonaOS Mk2 native syscall dispatcher.
 *
 * The assembly gate converts the public register ABI to private C state.
 * Argument blocks occupy 0100h-1FFFh in the caller's page zero, mapped at
 * system entry 0. Buffers occupy 0100h-DFFFh and resolve through the caller
 * page list, including zones; DAT copy windows transfer their bytes.
 * GETINFO keeps the caller's page-0 identity in its bank field.
 * Failure returns A = KOS_E*, carry set and HL = 0; success clears carry
 * and returns the primary result in HL. Reserved calls return ENOSYS.
 */

#include "kos/rt.h"
#include "memory.h"
#include "kernel/syscall/rt.h"
#include "kernel.h"
#include "kos/syscall.h"
#include "kos/ipc.h"
#include "kos/seg.h"
#include "process.h"
#include "kos/protocol.h"
#include "ioc_protocol.h"

#include "kernel/event/event.h"
#include "kernel/ipc/ipc.h"
#include "kernel/memory/mk2/pages.h"
#include "kernel/vfs/vfs.h"

#include "kernel/irq/irq_private.h"

#include "syscall/diag.h"
#include "syscall/object.h"
#include "syscall/xmem.h"

/**
 * Assembly gate-owned request number, read by serialized fixed dispatcher.
 * Child syscalls may overwrite it across synchronous parent suspension;
 * parent continuation must not rely on its old value.
 */
uint8_t kos_syscall_number;
/**
 * Assembly gate-owned raw caller page-zero argument address. Each body
 * validates full size before dereference; no ownership of user storage
 * transfers.
 */
uint16_t kos_syscall_args;
/**
 * Serialized result errno byte, published by C helpers and consumed by
 * assembly return; meaningful as error only when result_c is set.
 */
uint8_t kos_syscall_result_a;
/**
 * Serialized carry marker: zero for success, one for error. This memory byte
 * is not the CPU carry flag until gate return.
 */
uint8_t kos_syscall_result_c;
/**
 * Serialized primary result word; error helper clears it. Common gate
 * installs it after restoring caller mapping/register context.
 */
uint16_t kos_syscall_result_hl;

/**
 * Shared 64-byte nucleus-owned staging for serialized syscall copy helpers.
 * Consumers bound chunks, supply validated caller ranges and do not retain
 * bytes across calls. Storage survives caller mapping changes; no
 * reentrant/IRQ use.
 */
uint8_t kos_user_copy_staging[KOS_SYSCALL_STAGE_SIZE];

/**
 * Copy length bytes from validated caller-map user_src into shared staging,
 * returning zero. Caller enforces length <= KOS_SYSCALL_STAGE_SIZE and user
 * range; neither is checked here. Nonreentrant copy windows/staging, no IRQ
 * use; mapping identity includes open zones.
 */
uint8_t kos_syscall_bank_read(uint16_t user_src, uint16_t length)
{
	kos_pages_copy(kos_caller_map(), user_src, (const uint8_t *)0,
		       (uint16_t)kos_user_copy_staging, length);
	return 0u;
}

/**
 * Copy length staging bytes to validated caller-map user_dst, returning zero.
 * Caller bounds length by KOS_SYSCALL_STAGE_SIZE and validates range. Staging
 * must already be filled; shared copy windows forbid reentry/IRQ use.
 */
uint8_t kos_syscall_bank_write(uint16_t user_dst, uint16_t length)
{
	kos_pages_copy((const uint8_t *)0, (uint16_t)kos_user_copy_staging,
		       kos_caller_map(), user_dst, length);
	return 0u;
}

/**
 * Decode two readable borrowed bytes little-endian; no range check, alignment
 * requirement, ownership transfer or state change.
 */
static uint16_t read_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

/**
 * Publish HL result, A=0 and carry-clear marker in shared gate result state.
 * Caller owns serialized syscall dispatch; actual CPU registers/flags are
 * installed by assembly return.
 */
void kos_syscall_success(uint16_t result)
{
	kos_syscall_result_hl = result;
	kos_syscall_result_a = 0;
	kos_syscall_result_c = 0;
}

/**
 * Publish HL=0, A=err and carry-set marker in shared gate state. err is a
 * positive KOS_E* supplied by caller; no validation or immediate CPU flag
 * change.
 */
void kos_syscall_error(uint8_t err)
{
	kos_syscall_result_hl = 0;
	kos_syscall_result_a = err;
	kos_syscall_result_c = 1;
}

/**
 * Return whether addr starts in 0100h..1FFFh and len fits before 2000h
 * without wrap. Zero len still requires an in-window address. This checks
 * arithmetic only; syscall gate supplies caller page zero at system entry 0.
 */
uint8_t kos_syscall_block_ok(uint16_t addr, uint16_t len)
{
	if (addr < KOS_SYSCALL_WINDOW_BASE ||
	    addr >= KOS_SYSCALL_WINDOW_END) {
		return 0;
	}
	return len <= (uint16_t)(KOS_SYSCALL_WINDOW_END - addr);
}

/* Local result/window aliases preserve the shared diag.h helper contract. */
#define syscall_success	kos_syscall_success
#define syscall_error	kos_syscall_error
#define block_ok	kos_syscall_block_ok

/**
 * Return whether addr starts in 0100h..DFFFh and len fits below E000h without
 * wrap. Zero length still needs valid start; no memory access or page
 * ownership check.
 */
uint8_t kos_syscall_buffer_ok(uint16_t addr, uint16_t len)
{
	if (addr < KOS_USER_BUFFER_BASE || addr >= KOS_USER_BUFFER_END) {
		return 0;
	}
	return len <= (uint16_t)(KOS_USER_BUFFER_END - addr);
}

/**
 * Ignore addr and return current process page-zero identity for provider
 * buffer ownership. Actual byte translation uses kos_caller_map, including
 * zones; this does not select a mapping.
 */
uint8_t kos_syscall_buffer_bank(uint16_t addr)
{
	(void)addr;
	return process_current_bank();
}

/**
 * Decode two-byte exit status from valid caller block and terminate via
 * process_exit. Invalid block terminates with KOS_EFAULT rather than
 * returning an error. Both paths abandon caller stack and never return.
 */
static void syscall_exit(uint16_t block)
{
	uint16_t status;

	/*
	 * SYS_EXIT does not return.  A malformed block cannot be reported,
	 * so it is defined to exit with KOS_EFAULT.
	 */
	if (!block_ok(block, 2)) {
		process_exit(KOS_EFAULT);
	}
	status = read_le16((const uint8_t *)block);
	process_exit(status);
}

/**
 * Validate six-byte argument window and current pid, then write size, ABI,
 * pid, page-zero identity and flags directly into caller page zero. Return
 * size or EINVAL; no allocation or mapping transition.
 */
static void syscall_getinfo(uint16_t block)
{
	uint8_t pid;
	uint8_t *record;

	if (!block_ok(block, KOS_GETINFO_SIZE)) {
		syscall_error(KOS_EINVAL);
		return;
	}
	pid = process_current_pid();
	if (pid >= PROCESS_TABLE_SIZE) {
		syscall_error(KOS_EINVAL);
		return;
	}
	record = (uint8_t *)block;
	record[0] = (uint8_t)KOS_GETINFO_SIZE;
	record[1] = (uint8_t)KOS_GETINFO_ABI;
	record[2] = pid;
	/* Mk2: the process's page-0 page (process.h). */
	record[3] = process_table[pid].bank;
	{
		uint16_t flags = process_table[pid].flags;

		record[4] = (uint8_t)(flags & 0xFFu);
		record[5] = (uint8_t)(flags >> 8);
	}
	syscall_success(KOS_GETINFO_SIZE);
}

/**
 * Look up /ioc and attempt IOC_CMD_RESET via synchronous nucleus IPC. Missing
 * endpoint returns ENODEV; every returning IPC attempt yields EIO regardless
 * of its status. Successful hardware reset cannot return. This routine does
 * not locally DI, stop CTC channels or jump to ROM; those effects belong to
 * controller reset.
 */
static void syscall_reboot(void)
{
	/*
	 * The Mk2 board reboots through the IOC (architecture 2.7.5): the
	 * IOC driver sends RESET, the controller holds the Z80 in reset,
	 * stops the RT clock and releases it into the pass-mode ROM view
	 * (the reset also stops the CTC through the backplane).  The call
	 * returns only when no reset came: a build without the IOC driver
	 * (KOS_ENODEV) or a controller that did not take the command
	 * (KOS_EIO).
	 */
	struct kos_ipc_frame frame;
	uint8_t ioc = vfs_ns_publication_endpoint("/ioc");

	if (ioc == 0u) {
		syscall_error(KOS_ENODEV);
		return;
	}
	frame.op = KIOC_OP_COMMAND;
	frame.flags = 0u;
	frame.desc = KOS_IPC_DESC_NONE;
	frame.arg0 = IOC_CMD_RESET;
	frame.arg1 = 0u;
	(void)ipc_nucleus_call(ioc, &frame);
	syscall_error(KOS_EIO);
}

/**
 * Preflight argument block/current VFS phase/depth/gate-frame capacity and
 * tail before allocating. Hold path workspace only through
 * normalization/preparation, release it before parent suspension. Translate
 * container refusals to EINVAL, NOSPACE to ENOSPC and BOARD to EBOARD; native
 * errors pass through. Successful child exit publishes status after restored
 * continuation, with no provider/workspace lifetime spanning launch.
 *
 * Implementation walkthrough:
 * 1. Refuse malformed arguments/phase/depth/oversize continuation before resource
 * allocation.
 * 2. Validate optional tail length and caller-map range before preparing startup
 * data.
 * 3. Hold path workspace through normalization and preparation, then release
 * before
 * suspension.
 * 4. Publish exact error translation after prepare rollback; no child is launched
 * on
 * refusal.
 * 5. Suspend only with provider/source/workspace lifetimes ended; publish child
 * status on resume.
 */
static void syscall_exec(uint16_t block)
{
	struct process_child child;
	uint8_t pid = process_current_pid();
	uint16_t len;
	uint16_t args;
	uint16_t args_length;
	int result;

	/* Phase 1: Refuse malformed arguments/phase/depth/oversize continuation before
	 * resource allocation.
	 */
	if (!block_ok(block, 8)) {
		syscall_error(KOS_EINVAL);
		return;
	}
	if (pid >= PROCESS_TABLE_SIZE || vfs_phase() != VFS_PHASE_READY) {
		syscall_error(KOS_EBUSY);
		return;
	}
	/*
	 * Depth and frame-size refusals allocate nothing.  The preflight
	 * measures this handler's frame; the copy the launch gate takes is
	 * deeper by KOS_EXEC_FRAME_SLACK at most (see process.h).
	 */
	if (process_active_count() >= KOS_EXEC_MAX_DEPTH) {
		syscall_error(KOS_EBUSY);
		return;
	}
	len = kos_process_continuation_size();
	if (len > KOS_EXEC_FRAME_SAVE - KOS_EXEC_FRAME_SLACK) {
		syscall_error(KOS_EBUSY);
		return;
	}
	/*
	 * The argument tail is validated before any allocation: a length
	 * over the startup-block maximum, or a buffer outside the caller
	 * window, is EINVAL with nothing allocated.  A zero length means no
	 * arguments and the pointer is ignored.
	 */
	/* Phase 2: Validate optional tail length and caller-map range before preparing
	 * startup data.
	 */
	args = read_le16((const uint8_t *)(block + 4));
	args_length = read_le16((const uint8_t *)(block + 6));
	if (args_length > KOS_STARTUP_TAIL_MAX ||
	    (args_length != 0 &&
	     !kos_syscall_buffer_ok(args, args_length))) {
		syscall_error(KOS_EINVAL);
		return;
	}
	/*
	 * The caller's path is staged in the VFS workspace's path view by
	 * the namespace family's own gate (`object_normalize_path`, exactly
	 * what `bind` uses): the address travels to a driver-domain provider in
	 * the bind frame, and a provider reads it while the window shows
	 * its own bank, so it must name fixed core - never the cold half
	 * for provider visibility. The loader reads the bound FILE through direct
	 * page-list descriptors or ROMFS page copy, and never touches workspace.
	 */
	/* Phase 3: Hold path workspace through normalization and preparation, then
	 * release before suspension.
	 */
	vfs_ws_enter(VFS_WS_VIEW_PATH);
	result = object_normalize_path(read_le16((const uint8_t *)block),
				       read_le16((const uint8_t *)(block + 2)));
	if (result == 0) {
		result = process_prepare(VFS_WS_NORM_A, pid, args,
					 args_length, &child);
	}
	vfs_ws_leave(VFS_WS_VIEW_PATH);
	/* Phase 4: Publish exact error translation after prepare rollback; no child is
	 * launched on refusal.
	 */
	if (result != 0) {
		/*
		 * Malformed containers (EXE_EXEC_ERR_* <= -0x20) are EINVAL
		 * - except two codes: a container that is well formed but
		 * needs more than the machine has (no free memory for a
		 * segment, no free slot) is KOS_ENOSPC, and one built for
		 * another CPU board is KOS_EBOARD, as abi/kos/syscall.h
		 * documents for SYS_EXEC.  Every other code is a native
		 * -KOS_E* passed through.
		 */
		syscall_error(result == EXE_EXEC_ERR_NOSPACE
				      ? KOS_ENOSPC
				      : (result == EXE_EXEC_ERR_BOARD
						 ? KOS_EBOARD
						 : (result <= -0x20
							    ? KOS_EINVAL
							    : (uint8_t)(uint16_t)(0u -
								(uint16_t)result))));
		return;
	}
	/* Phase 5: Suspend only with provider/source/workspace lifetimes ended; publish
	 * child status on resume.
	 */
	process_launch(&child);
	syscall_success(process_last_status);
}

/**
 * Serialized fixed-core dispatcher for gate-owned request/result globals.
 * Discard abandoned cold software frames at outermost entry and publish
 * ENOSYS default before family routing. Each cold target is entered through a
 * generated fixed veneer; target pointers and borrowed state must survive
 * remaps. Returning bodies publish results; valid exit/event
 * return/personality paths may abandon this call. No local SP or IFF
 * restoration.
 *
 * Implementation walkthrough:
 * 1. Discard abandoned cold frames only at fixed outermost dispatcher entry.
 * 2. Install default refusal before any family or individual dispatch.
 * 3. Select object and XMEM families through fixed veneers to their owning cold
 * sets.
 * 4. Dispatch remaining individual bodies; successful nonreturning transitions
 * abandon this frame.
 */
void kernel_syscall_dispatch(void)
{
	/*
	 * The dispatcher is fixed code and the outermost nucleus frame of
	 * the call: each body is reached through its cold set's veneer
	 * (kernel/memory/mk2/cold_call.asm), and a body that left without
	 * returning (an event return, an exit) left its frame behind.
	 */
	/* Phase 1: Discard abandoned cold frames only at fixed outermost dispatcher
	 * entry.
	 */
	kos_cold_reset();
	/* Default: an unassigned number returns KOS_ENOSYS. */
	/* Phase 2: Install default refusal before any family or individual dispatch. */
	syscall_error(KOS_ENOSYS);

	/*
	 * Object and namespace family (06h-0Bh): bind, call,
	 * unbind, ns_enum, chdir, getcwd.
	 */
	/* Phase 3: Select object and XMEM families through fixed veneers to their owning
	 * cold sets.
	 */
	if (kos_syscall_number >= KOS_SYSCALL_BIND &&
	    kos_syscall_number <= KOS_SYSCALL_GETCWD) {
		kos_object_dispatch(kos_syscall_number, kos_syscall_args);
		return;
	}

	/*
	 * Extended-memory family: alloc, free, read, write, info, map,
	 * segment info and segment map (20h-27h, architecture 4.8-6.7); on
	 * Mk2 20h-26h, where 25h is KOS_ENOSYS and 27h unassigned.
	 */
	if (kos_syscall_number >= KOS_SYSCALL_XMEM_ALLOC &&
	    kos_syscall_number <= KOS_SYSCALL_SEG_INFO) {
		kos_xmem_dispatch(kos_syscall_number, kos_syscall_args);
		return;
	}
	/* The view calls (2Eh-2Fh) are the family's too on Mk2. */
	if (kos_syscall_number == KOS_SYSCALL_VIEW_PREPARE ||
	    kos_syscall_number == KOS_SYSCALL_VIEW_RELEASE) {
		kos_xmem_dispatch(kos_syscall_number, kos_syscall_args);
		return;
	}

	/* Phase 4: Dispatch remaining individual bodies; successful nonreturning
	 * transitions abandon this frame.
	 */
	switch (kos_syscall_number) {
	case KOS_SYSCALL_EXIT:
		syscall_exit(kos_syscall_args);
		break;
	case KOS_SYSCALL_GETINFO:
		syscall_getinfo(kos_syscall_args);
		break;
	case KOS_SYSCALL_EXEC:
		syscall_exec(kos_syscall_args);
		break;
	case KOS_SYSCALL_REBOOT:
		syscall_reboot();
		break;
	case KOS_SYSCALL_NOTIFY:
		kos_event_notify(kos_syscall_args);
		break;
	case KOS_SYSCALL_EVENT_RETURN:
		kos_event_return();
		break;
	case KOS_SYSCALL_DIAG_MEM_READ:
		kos_diag_mem_read(kos_syscall_args);
		break;
	case KOS_SYSCALL_DIAG_MEM_WRITE:
		kos_diag_mem_write(kos_syscall_args);
		break;
	case KOS_SYSCALL_DIAG_IO_IN:
		kos_diag_io_in(kos_syscall_args);
		break;
	case KOS_SYSCALL_DIAG_IO_OUT:
		kos_diag_io_out(kos_syscall_args);
		break;
	case KOS_SYSCALL_DIAG_BANK_INFO:
		kos_diag_bank_info();
		break;
	case KOS_SYSCALL_DIAG_SYSTEM_INFO:
		kos_diag_system_info(kos_syscall_args);
		break;
	case KOS_SYSCALL_RT_REGISTER:
		kos_rt_register(kos_syscall_args);
		break;
	case KOS_SYSCALL_RT_RELEASE:
		kos_rt_release();
		break;
	case KOS_SYSCALL_RT_INFO:
		kos_rt_info(kos_syscall_args);
		break;
	case KOS_SYSCALL_PERSONALITY:
		kos_personality_enter(kos_syscall_args);
		break;
	default:
		break;
	}
}
