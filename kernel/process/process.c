/*
 * KonaOS Mk2 process lifecycle.
 *
 * Owns the fixed seven-entry process table and synchronous exec teardown.
 * Memory is owned through the page allocator; launch.asm saves the exact
 * parent continuation in common state. Failed loads release views, objects
 * and pages through process_slot_release before the slot is reused.
 * At most one process is RUNNING, with KOS_EXEC_MAX_DEPTH nested processes.
 */

#include "kernel/syscall/rt.h"
#include "process.h"
#include "kernel.h"
#include "kernel/vfs/vfs.h"
#include "kernel/syscall/xmem.h"
#include "kernel/memory/mk2/pages.h"
#include "kernel/memory/mk2/view.h"

/* Common-resident gates (kernel/process/launch.asm). */
void kos_process_launch(const struct kos_process_launch_req *req);
void kos_process_resume(const struct kos_process_resume_req *req);

/**
 * Fixed nucleus-owned process rows, zero-initialized FREE by C runtime.
 * Lifecycle serializes mutation; pid 0 is an ordinary allocatable slot.
 * Memory/view ownership is indexed by pid outside these rows.
 */
struct process process_table[PROCESS_TABLE_SIZE];
/**
 * Lifecycle-owned last child exit status; overwritten before teardown,
 * consumed only after parent continuation resumes. Not an independent wait
 * queue.
 */
uint16_t process_last_status;
/**
 * Current pid, initialized to FFh sentinel; lifecycle clears it during
 * teardown and publishes parent/child before rebinding home pointers.
 */
uint8_t process_running_pid = PROCESS_NO_PROCESS;

/* Process memory is owned through kernel/memory/mk2/pages.c. */

/**
 * Reserve the lowest FREE slot, including pid 0, as SUSPENDED. Initialize
 * invalid bank, kernel parent and zero flags; pages/CWD are not allocated
 * here. Return pid 0..6 or -KOS_ENOSPC. Caller serializes process lifecycle
 * and completes loading or releases the slot.
 */
int process_slot_alloc(void)
{
	uint8_t pid;

	for (pid = 0; pid < PROCESS_TABLE_SIZE; ++pid) {
		if (process_table[pid].state == PROCESS_FREE) {
			process_table[pid].state = PROCESS_SUSPENDED;
			process_table[pid].bank = PROCESS_NO_PROCESS;
			process_table[pid].parent = PROCESS_KERNEL_PARENT;
			process_table[pid].flags = 0;
			return (int)pid;
		}
	}
	return -KOS_ENOSPC;
}

/**
 * Roll back a valid prepared slot; out-of-range pid is ignored. Close VFS
 * state, invalidate activations/views before object pages, release RT
 * ownership and remaining pages, then mark FREE with invalid bank. No parent
 * continuation is resumed. Caller must not release the executing process
 * through this helper.
 *
 * Implementation walkthrough:
 * 1. Ignore invalid index before touching owner state.
 * 2. Close VFS, invalidate views/activations, then free objects, RT and remaining
 * pages.
 * 3. Publish reusable slot only after owned resources are released.
 */
void process_slot_release(uint8_t pid)
{
	/* Phase 1: Ignore invalid index before touching owner state. */
	if (pid >= PROCESS_TABLE_SIZE) {
		return;
	}
	/* Phase 2: Close VFS, invalidate views/activations, then free objects, RT and
	 * remaining pages.
	 */
	vfs_process_exit(pid);
	kos_view_release_process(pid);
	kos_xmem_release_process(pid);
	kos_rt_release_process(pid);
	(void)kos_pages_release(pid);
	/* Phase 3: Publish reusable slot only after owned resources are released. */
	process_table[pid].state = PROCESS_FREE;
	process_table[pid].bank = PROCESS_NO_PROCESS;
}

/**
 * Count every non-FREE slot, including partially prepared SUSPENDED children.
 * Caller serializes table mutation; this is the synchronous chain depth only
 * at the lifecycle points that establish that invariant.
 */
uint8_t process_active_count(void)
{
	uint8_t i;
	uint8_t count = 0;

	for (i = 0; i < PROCESS_TABLE_SIZE; ++i) {
		if (process_table[i].state != PROCESS_FREE) {
			++count;
		}
	}
	return count;
}


/**
 * Return the lifecycle-owned RUNNING identity or PROCESS_NO_PROCESS; no table
 * scan or validity check is performed.
 */
uint8_t process_current_pid(void)
{
	return process_running_pid;
}

/**
 * Return the current slot page-zero identity, or FFh when there is no valid
 * current pid. This is a physical page identity, not an aperture or complete
 * mapping.
 */
uint8_t process_current_bank(void)
{
	if (process_running_pid >= PROCESS_TABLE_SIZE) {
		return 0xFF; /* no RUNNING process */
	}
	return process_table[process_running_pid].bank;
}

/**
 * Enter a successfully prepared child synchronously. child is borrowed stable
 * caller-stack storage; caller establishes legal depth and gate-frame
 * preflight. Publish child RUNNING/home pointers before the common gate saves
 * the launcher. Return only when child exit restores that continuation; no
 * fallible loader workspace or provider frame may remain live across
 * suspension.
 *
 * Implementation walkthrough:
 * 1. Select loaded child image; active-count invariant selects saved launcher
 * depth.
 * 2. Suspend valid parent, publish child RUNNING and retarget view home state.
 * 3. Build stable stack request only after loader/provider/workspace lifetimes
 * have
 * ended.
 * 4. Save launcher continuation and enter child; resume returns to this call site.
 */
void process_launch(const struct process_child *child)
{
	struct kos_process_launch_req req;
	uint8_t index = (uint8_t)(process_active_count() - 1u);

	/*
	 * The parent keeps its exact mapping, zones included (the gate keeps
	 * its DAT block per depth); the child runs on its own image with no
	 * zone shown.  The launch gate loads the image unless the bank holds
	 * it.
	 */
	/* Phase 1: Select loaded child image; active-count invariant selects saved
	 * launcher depth.
	 */
	kos_dat_running = kos_dat_images[child->pid];
	/*
	 * The launching process (when any) is suspended at this depth; the
	 * continuation index is its depth.  The kernel launcher runs at
	 * depth 0 on the boot stack and needs no gate frame.
	 */
	/* Phase 2: Suspend valid parent, publish child RUNNING and retarget view home
	 * state.
	 */
	if (process_running_pid < PROCESS_TABLE_SIZE) {
		process_table[process_running_pid].state = PROCESS_SUSPENDED;
	}
	process_table[child->pid].state = PROCESS_RUNNING;
	process_running_pid = child->pid;
	kos_view_home();

	/* Phase 3: Build stable stack request only after loader/provider/workspace
	 * lifetimes have ended.
	 */
	req.bank = child->bank;
	req.entry = child->entry;
	req.index = index;
	req.stack_top = child->stack_top;
	/*
	 * Suspension point.  Everything the launcher can still need is either
	 * its own stack frame on the common gate stack (which the gate saves
	 * per depth) or common state: the child's SYS_EXEC path went through
	 * the common path scratch, process_prepare() returned its loader and
	 * provider state to the callers, the executable source is closed and
	 * no borrowed VFS workspace view outlives the call.  The child is
	 * free to reuse all of it; restoring the saved frame restores only
	 * the launcher's own continuation.
	 */
	/* Phase 4: Save launcher continuation and enter child; resume returns to this
	 * call site.
	 */
	kos_process_launch(&req);
}

/**
 * Kernel-launcher depth-zero composition of process_prepare and
 * process_launch. path is a borrowed NUL-terminated VFS path, absolute or
 * relative to root; path and status must be nonnull, readable/writable in
 * stable system storage. On success write the child exit status after
 * resumption and return EXE_EXEC_OK. Translate native prepare errors to
 * EXE_EXEC_ERR_ROMFS/TYPE/NOSPACE/READ, preserving granular validation codes;
 * failed preparation does not write status.
 *
 * Implementation walkthrough:
 * 1. Validate borrowed path/status pointers then prepare kernel-parent child.
 * 2. Translate preparation refusal without launching or writing status.
 * 3. Run child synchronously and publish exit status after continuation
 * restoration.
 */
int process_exec(const char *path, uint16_t *status)
{
	struct process_child child;
	int result;

	/* Phase 1: Validate borrowed path/status pointers then prepare kernel-parent
	 * child.
	 */
	if (path == (const char *)0 || status == (uint16_t *)0) {
		return EXE_EXEC_ERR_ARG;
	}
	result = process_prepare(path, PROCESS_KERNEL_PARENT, 0, 0, &child);
	/* Phase 2: Translate preparation refusal without launching or writing status. */
	if (result != 0) {
		if (result == -KOS_ENOENT) {
			return EXE_EXEC_ERR_ROMFS;
		}
		if (result == -KOS_EISDIR || result == -KOS_ENOTDIR ||
		    result == -KOS_EINVAL) {
			return EXE_EXEC_ERR_TYPE;
		}
		if (result == -KOS_ENOSPC || result == -KOS_EBUSY) {
			return EXE_EXEC_ERR_NOSPACE;
		}
		if (result <= -0x20) {
			return result; /* granular EXE_EXEC_ERR_* */
		}
		return EXE_EXEC_ERR_READ; /* provider read error */
	}
	/* Phase 3: Run child synchronously and publish exit status after continuation
	 * restoration.
	 */
	process_launch(&child);
	*status = process_last_status;
	return EXE_EXEC_OK;
}

/**
 * End the current process and resume its suspended parent; never return to
 * the child caller. Publish status and FREE/no-current state before closing
 * VFS, views/activations, objects, RT and pages. Drop cached image identity
 * before selecting parent home state. Panic if no current pid; teardown
 * helper return statuses are not propagated. Caller execution stack is
 * abandoned by the resume gate.
 *
 * Implementation walkthrough:
 * 1. Publish status, validate current pid, then detach child from RUNNING state.
 * 2. Close VFS before invalidating view references and freeing objects/RT/pages.
 * 3. Invalidate child image cache before selecting parent home image.
 * 4. Compute continuation index after child removal and republish parent RUNNING
 * identity.
 * 5. Rebind home pointers and abandon child stack through common saved
 * continuation.
 */
void process_exit(uint16_t status)
{
	struct kos_process_resume_req req;
	uint8_t pid = process_running_pid;
	uint8_t parent;

	/* Phase 1: Publish status, validate current pid, then detach child from RUNNING
	 * state.
	 */
	process_last_status = status;
	if (pid >= PROCESS_TABLE_SIZE) {
		panic("process exit without a running process");
	}
	parent = process_table[pid].parent;
	process_table[pid].state = PROCESS_FREE;
	process_running_pid = PROCESS_NO_PROCESS;
	/*
	 * Close every descriptor the pid owned (with close semantics) and
	 * release its CWD slot before the parent resumes; then release its
	 * extended-memory objects (4.10/4.8: exit frees every object
	 * after the handles are unbound).
	 */
	/* Phase 2: Close VFS before invalidating view references and freeing
	 * objects/RT/pages.
	 */
	vfs_process_exit(pid);
	kos_view_release_process(pid);
	kos_xmem_release_process(pid);
	kos_rt_release_process(pid);
	/*
	 * Its pages are free and the working bank's identity is dropped:
	 * the child's image row is reused by the next child, so a cached
	 * copy of it is never trusted.  The parent's image is the running
	 * one again.
	 */
	(void)kos_pages_release(pid);
	/* Phase 3: Invalidate child image cache before selecting parent home image. */
	kos_dat_cache_drop();
	kos_dat_running = (parent < PROCESS_TABLE_SIZE)
		? kos_dat_images[parent] : (uint8_t *)0;
	/* Phase 4: Compute continuation index after child removal and republish parent
	 * RUNNING identity.
	 */
	req.status = status;
	req.index = process_active_count();
	if (parent < PROCESS_TABLE_SIZE) {
		process_table[parent].state = PROCESS_RUNNING;
		process_running_pid = parent;
	}

	/* Phase 5: Rebind home pointers and abandon child stack through common saved
	 * continuation.
	 */
	kos_view_home();

	kos_process_resume(&req);
	for (;;) {
		/* kos_process_resume never returns. */
	}
}

/**
 * Raw entry-return trap target: delegate to process_exit with KOS_EFAULT.
 * This path never returns and owns no independent cleanup algorithm.
 */
void process_abort(void)
{
	process_exit(KOS_EFAULT);
}
