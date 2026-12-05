/* Zephyr-80 Mk2 processes image: the kernel side (test-only;
 * tests/test_mk2_processes.py).
 *
 * The role of kernel/main.c and kernel/syscall.c for the image: the
 * kernel launcher, a syscall dispatcher for EXIT, EXEC, EVENT_RETURN and
 * the extended-memory family, the dispatcher's result and window
 * helpers, and empty hooks for the subsystems the image does not build
 * (the VFS, IPC, the real-time interrupt).  The process lifecycle, the
 * page loader, the page allocator, the extended-memory bodies and the
 * event syscalls are the kernel's own sources built for Mk2; the tests
 * write a subscription row into the event table themselves (NOTIFY
 * needs a driver).
 *
 * EXEC keeps the ABI block {path, length, args, args_length}; the path is
 * not read.  The image has one program (mk2proc_program, in ROM), which
 * process_prepare_program() loads, unless a test has put an EXE container
 * in the store below: then EXEC runs the container loader,
 * process_prepare(), whose one FILE is that container.  The store is SRAM
 * pages the test fills and reserves; the FILE calls (size, seek, read)
 * stand in for a filesystem driver's FILE (kernel/vfs/vfs.h
 * vfs_ns_file_call: a read lands straight in the caller's page list), and
 * a test can make the n-th call fail or return short, refuse the child's
 * CWD slot, and read back the handles bound and the CWD slots held.  Not
 * modelled: the namespace (any path names the store), ROMFS EXE entries
 * and descriptor staging.
 */

#include "kos/syscall.h"
#include "kos/errno.h"
#include "kos/object.h"
#include "kos/protocol.h"
#include "kos/xmem.h"
#include "kos/seg.h"
#include "process.h"
#include "kernel.h"
#include "kernel/syscall/diag.h"
#include "kernel/syscall/xmem.h"
#include "kernel/memory/mk2/pages.h"
#include "kernel/vfs/vfs.h"
#include "kernel/ipc/ipc.h"
#include "kernel/event/event.h"
#include "romfs.h"

extern const struct process_program mk2proc_program;
extern const uint8_t mk2proc_nucleus[];

/* The dispatcher boundary's state (kernel/syscall/entry.asm). */
uint8_t kos_syscall_number;
uint16_t kos_syscall_args;
uint8_t kos_syscall_result_a;
uint8_t kos_syscall_result_c;
uint16_t kos_syscall_result_hl;

/* The kernel launcher's record: the depth-1 program's exit status. */
uint16_t mk2proc_launcher_status;
uint8_t mk2proc_launcher_error;

void kos_syscall_success(uint16_t result)
{
	kos_syscall_result_hl = result;
	kos_syscall_result_a = 0;
	kos_syscall_result_c = 0;
}

void kos_syscall_error(uint8_t err)
{
	kos_syscall_result_hl = 0;
	kos_syscall_result_a = err;
	kos_syscall_result_c = 1;
}

uint8_t kos_syscall_block_ok(uint16_t addr, uint16_t len)
{
	if (addr < KOS_SYSCALL_WINDOW_BASE ||
	    addr >= KOS_SYSCALL_WINDOW_END) {
		return 0;
	}
	return len <= (uint16_t)(KOS_SYSCALL_WINDOW_END - addr);
}

/* The Mk2 buffer window: 0100h-DFFFh with no wrap.  A buffer is resolved
 * page by page through the caller's mapping, so it may cross a zone's
 * edges. */
uint8_t kos_syscall_buffer_ok(uint16_t addr, uint16_t len)
{
	if (addr < KOS_USER_BUFFER_BASE || addr >= KOS_USER_BUFFER_END) {
		return 0;
	}
	return len <= (uint16_t)(KOS_USER_BUFFER_END - addr);
}

/* The container store and the FILE's fault injection (tests). */
uint8_t mk2proc_store_pages[16];  /* the container's pages, offset >> 13 */
uint32_t mk2proc_store_size;      /* its bytes; 0: EXEC loads the program */
uint8_t mk2proc_calls;            /* FILE calls made, counted from 1      */
uint8_t mk2proc_ops[32];          /* the first calls' KFILE_OP_* values   */
uint8_t mk2proc_fail_at;          /* the call that fails; 0: none         */
int16_t mk2proc_fail_result;      /* what it returns                      */
uint8_t mk2proc_cwd_fail;         /* nonzero: the CWD slot is refused     */
uint8_t mk2proc_cwd_live;         /* one bit per pid holding a CWD slot   */
uint8_t mk2proc_bound;            /* handles bound to the store           */
int16_t mk2proc_exec_result;      /* the last process_prepare() result    */
static uint32_t mk2proc_pos;
static struct vfs_handle_entry mk2proc_file;

void vfs_process_exit(uint8_t pid)
{
	mk2proc_cwd_live &= (uint8_t)~(uint8_t)(1u << pid);
}

/* The EXE container loader's VFS and store calls (kernel/process/exec.c):
 * the image loads its one program with process_prepare_program, so the
 * container path finds no file. */
uint8_t kos_user_copy_staging[KOS_SYSCALL_STAGE_SIZE];

uint8_t vfs_owner_current(void)
{
	return process_current_pid();
}

int vfs_ns_bind(uint8_t pid, const char *norm, uint16_t flags,
		uint8_t *type)
{
	(void)pid;
	(void)norm;
	(void)flags;
	if (mk2proc_store_size == 0u) {
		return -KOS_ENOENT;
	}
	++mk2proc_bound;
	mk2proc_file.type = KOS_TYPE_FILE;
	mk2proc_file.number = 1u;
	mk2proc_file.endpoint = 0x10u; /* a driver's FILE, not ROMFS */
	mk2proc_file.object = 1u;
	mk2proc_pos = 0u;
	*type = KOS_TYPE_FILE;
	return 1;
}

int vfs_ns_unbind(uint8_t pid, uint8_t handle)
{
	(void)pid;
	(void)handle;
	if (mk2proc_bound == 0u) {
		return -KOS_EINVAL;
	}
	--mk2proc_bound;
	return 0;
}

struct vfs_handle_entry *vfs_handle_find(uint8_t pid, uint8_t number)
{
	(void)pid;
	(void)number;
	return (mk2proc_bound != 0u) ? &mk2proc_file
				     : (struct vfs_handle_entry *)0;
}

/* KFILE_OP_META (the size at payload 4-7), _SEEK (payload 1-4) and _READ
 * (up to `length` bytes at the position, straight into `map`/`addr`). */
int16_t vfs_ns_file_call(uint8_t handle, uint8_t object,
			 struct kos_ipc_frame *frame, const uint8_t *map,
			 uint16_t addr, uint16_t length)
{
	uint32_t left;

	(void)handle;
	(void)object;
	if (mk2proc_calls < sizeof(mk2proc_ops)) {
		mk2proc_ops[mk2proc_calls] = frame->op;
	}
	if (++mk2proc_calls == mk2proc_fail_at) {
		return mk2proc_fail_result;
	}
	if (frame->op == KFILE_OP_META) {
		frame->payload[4] = (uint8_t)mk2proc_store_size;
		frame->payload[5] = (uint8_t)(mk2proc_store_size >> 8);
		frame->payload[6] = (uint8_t)(mk2proc_store_size >> 16);
		frame->payload[7] = (uint8_t)(mk2proc_store_size >> 24);
		return 0;
	}
	if (frame->op == KFILE_OP_SEEK) {
		mk2proc_pos = (uint32_t)frame->payload[1] |
			      ((uint32_t)frame->payload[2] << 8) |
			      ((uint32_t)frame->payload[3] << 16) |
			      ((uint32_t)frame->payload[4] << 24);
		return 0;
	}
	if (frame->op != KFILE_OP_READ) {
		return -KOS_EINVAL;
	}
	left = (mk2proc_pos < mk2proc_store_size)
		? mk2proc_store_size - mk2proc_pos : 0u;
	if (length > left) {
		length = (uint16_t)left;
	}
	if (length != 0u) {
		kos_pages_copy(&mk2proc_store_pages[(uint8_t)(mk2proc_pos >> 13)],
			       (uint16_t)mk2proc_pos & 0x1FFFu, map, addr,
			       length);
	}
	mk2proc_pos += length;
	return (int16_t)length;
}

int vfs_process_start(uint8_t pid, uint8_t parent_pid)
{
	(void)parent_pid;
	if (mk2proc_cwd_fail != 0u) {
		return -KOS_ENOSPC;
	}
	mk2proc_cwd_live |= (uint8_t)(1u << pid);
	return 0;
}

int romfs_read_pages(const romfs_file_t *file, uint32_t offset,
		     const uint8_t *dst_map, uint16_t dst, uint16_t length)
{
	(void)file;
	(void)offset;
	(void)dst_map;
	(void)dst;
	(void)length;
	return -KOS_EINVAL;
}

void kos_rt_release_process(uint8_t pid)
{
	(void)pid;
}

/* NOTIFY's resolver and driver call (kernel/event/event_syscall.c): no
 * handle names an endpoint here. */
int vfs_ns_resolve(uint8_t pid, uint8_t handle, uint8_t *endpoint,
		   uint8_t *object)
{
	(void)pid;
	(void)handle;
	(void)endpoint;
	(void)object;
	return -KOS_EINVAL;
}

uint8_t ipc_endpoint_flags(uint8_t number)
{
	(void)number;
	return 0u;
}

int16_t ipc_nucleus_call(uint8_t handle, struct kos_ipc_frame *frame)
{
	(void)handle;
	(void)frame;
	return -KOS_EINVAL;
}

static uint16_t read_le16(uint16_t addr)
{
	const uint8_t *p = (const uint8_t *)addr;

	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

/* SYS_EXEC: kernel/syscall.c's preflight (depth, frame, tail), then the
 * page loader and the launch. */
static void mk2proc_exec(uint16_t block)
{
	struct process_child child;
	uint8_t pid = process_current_pid();
	uint16_t args;
	uint16_t args_length;
	int result;

	if (!kos_syscall_block_ok(block, 8)) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	if (pid >= PROCESS_TABLE_SIZE ||
	    process_active_count() >= KOS_EXEC_MAX_DEPTH ||
	    kos_process_continuation_size() >
		    KOS_EXEC_FRAME_SAVE - KOS_EXEC_FRAME_SLACK) {
		kos_syscall_error(KOS_EBUSY);
		return;
	}
	args = read_le16((uint16_t)(block + 4u));
	args_length = read_le16((uint16_t)(block + 6u));
	if (args_length > KOS_STARTUP_TAIL_MAX ||
	    (args_length != 0u &&
	     !kos_syscall_buffer_ok(args, args_length))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	if (mk2proc_store_size != 0u) {
		result = process_prepare("x", pid, args, args_length, &child);
		mk2proc_exec_result = (int16_t)result;
	} else {
		result = process_prepare_program(&mk2proc_program, pid, args,
						 args_length, &child);
	}
	if (result != 0) {
		kos_syscall_error((uint8_t)(uint16_t)(0u - (uint16_t)result));
		return;
	}
	process_launch(&child);
	kos_syscall_success(process_last_status);
}

void kernel_syscall_dispatch(void)
{
	uint16_t block = kos_syscall_args;

	kos_syscall_error(KOS_ENOSYS);
	if (kos_syscall_number == KOS_SYSCALL_EXIT) {
		if (!kos_syscall_block_ok(block, 2)) {
			process_exit(KOS_EFAULT);
		}
		process_exit(read_le16(block));
	}
	if (kos_syscall_number == KOS_SYSCALL_EXEC) {
		mk2proc_exec(block);
		return;
	}
	if (kos_syscall_number == KOS_SYSCALL_EVENT_RETURN) {
		kos_event_return();
		return;
	}
	if ((kos_syscall_number >= KOS_SYSCALL_XMEM_ALLOC &&
	     kos_syscall_number <= KOS_SYSCALL_SEG_INFO) ||
	    kos_syscall_number == KOS_SYSCALL_VIEW_PREPARE ||
	    kos_syscall_number == KOS_SYSCALL_VIEW_RELEASE) {
		kos_xmem_dispatch(kos_syscall_number, block);
	}
}

/* The kernel launcher (depth 0): the page allocator from the build's
 * nucleus list, then the program at depth 1. */
void mk2proc_main(void)
{
	struct process_child child;
	int result;

	kos_pages_init(mk2proc_nucleus);
	result = process_prepare_program(&mk2proc_program,
					 PROCESS_KERNEL_PARENT, 0u, 0u, &child);
	if (result != 0) {
		mk2proc_launcher_error = (uint8_t)(uint16_t)(0u -
							     (uint16_t)result);
		return;
	}
	process_launch(&child);
	mk2proc_launcher_status = process_last_status;
}
