/**
 * kos_internal.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SRC_INTERNAL_H
#define KOS_SRC_INTERNAL_H

#include "kos/event.h"
#include "kos/fs.h"
#include "kos/ipc.h"
#include "kos/syscall.h"
#include "kos/seg.h"
#include "kos/xmem.h"
#include "kos/rt.h"

/**
 * SDK-private typed overlay over runtime.asm16-byte low-data scratch. Every
 * union alternative borrows input/output buffers only during synchronous
 * crossing; wrappers overwrite one another. Event trampoline saves the
 * low-data section only, not arbitrary SDK globals; serialize ordinary use.
 */
union kos_syscall_block {
	struct kfs_path_args    path;
	struct kfs_open_args    open;
	struct kfs_io_args      io;
	struct kfs_seek_args    seek;
	struct kfs_stat_args    stat;
	struct kfs_readdir_args readdir;
	struct kfs_getcwd_args  getcwd;
	struct kfs_rename_args  rename;
	struct kfs_fd_args      fd;
	struct kos_exec_args    exec;
	struct kos_notify_args  notify;
	struct kos_xmem_alloc_args xmem_alloc;
	struct kos_xmem_free_args  xmem_free;
	struct kos_xmem_io_args    xmem_io;
	struct kos_xmem_info_args  xmem_info;
	struct kos_view_prepare_args view_prepare;
	struct kos_view_release_args view_release;
	struct kos_personality_args personality;
	struct kos_seg_info_args   seg_info;
	struct kos_rt_register_args rt_register;
	struct kos_rt_info_args     rt_info;
};

/**
 * runtime.asm-owned16-byte low-window union scratch overwritten by syscall
 * wrappers; arguments/replies live only through serialized call. Event
 * trampoline backs up marshaling section, not all SDK state.
 */
extern union kos_syscall_block kos_scratch;

/**
 * Require accessible four-byte request {number,block,error}; gate block must
 * be low0100h..1FFFh. Clear error, preserve its address on stack, RST30 and
 * return signed primary DE with error0. On carry set store error1 and tail-map
 * A errno to negativeDE. Distinguishes carried structural errors from signed
 * carry-clear provider status.
 */
int kos_ipc_raw_call(struct kos_ipc_call_req *req);

/**
 * Stage syscall number/block in shared raw request, clear error then invoke
 * raw gate. Return signed primary result or negative carried errno; inspect
 * raw_req.error to distinguish structural rejection from carry-clear negative
 * provider status. Serialized wrapper use required.
 */
int kos_ipc_raw(unsigned char number, void *block);

/**
 * Optional process-lifetime stream-exit hook kos_stream_flush:NULL until
 * fopen, then kos_stdio_flush_all. Called after console flush; failures
 * ignored. This row is a function-pointer variable declaration, not a callable
 * void routine.
 */
extern void (*kos_stream_flush)(void);

#endif /* KOS_SRC_INTERNAL_H */
