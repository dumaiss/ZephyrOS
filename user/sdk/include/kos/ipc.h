/**
 * ipc.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_IPC_H
#define KOS_SDK_IPC_H

#include "kos/types.h"
#include "kos/object.h"
/* The frame and descriptor definitions live in the native ABI header of
 * the same name (the ABI's kos/ipc.h): this SDK header only adds the client
 * wrappers, so it includes it. */
#include "kos/ipc.h"

/**
 * Four-byte SDK-private raw request:number,16-bit low-block
 * pointer,carry-error flag. runtime.asm owns singleton storage; wrapper/gate
 * writes flag, caller inspects it before reply. Not safe for concurrent
 * foreground users. Native SDCC layout is packed without inserted field
 * padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_ipc_call_req {
	unsigned char number;
	void         *block;
	unsigned char error; /* 1 when the syscall returned carry-set (-errno) */
};

/**
 * Caller-owned SDK request combining native frame and one optional borrowed
 * mapped buffer,length,direction. Synchronous call captures descriptor and
 * copies reply only when structural carry flag clears; negative provider
 * result can still copy frame. Early refusals may retain frame.status. Caller
 * controls request lifetime; shared marshal blocks serialize calls.
 */
struct kos_ipc_request {
	struct kos_ipc_frame frame;
	void *buffer;
	unsigned int length;
	unsigned char direction;
};

/**
 * Require nonnull request; marshal frame and optional caller buffer into
 * global44-byte block. Return signed primary result, including carry-clear
 * provider refusal. Only raw carry-set structural error skips frame copy;
 * carry-clear copies frame even on negative result. Completed endpoint writes
 * frame.status at30; separate args.status is42. Early refusal may retain
 * incoming frame.status. length0 ignores buffer; descriptors borrow current
 * mapped bytes until reply. Shared blocks/raw request forbid reentrant
 * foreground use.
 */
int call(unsigned char handle, struct kos_ipc_request *req);

/* --- object and namespace wrappers -------------------------------------
 *
 * The handle `call` names is a *process-owned object handle*
 * produced by
 * `bind`, never an endpoint number: endpoint numbers stay
 * nucleus-internal, and one handle names one bound instance of one
 * provider.  The two standard console handles (KOS_HANDLE_STDOUT,
 * KOS_HANDLE_STDIN) are bound at process start, so a program that only
 * talks to the console never calls `bind`.
 */

/**
 * Validate borrowed path1..127, stage shared BIND block and return handle or
 * negative error. If raw carry flag clears, copy resolved type only when
 * optional type pointer is nonnull. Caller owns resulting handle until
 * unbind/exit.
 */
int bind(const char *path, unsigned int flags, unsigned char *type);

/**
 * Stage8-bit handle in shared low-data block and return raw carried error or0.
 * Provider release errors are not propagated by nucleus teardown; do not
 * equate release attempt with acknowledged hardware restoration.
 */
int unbind(unsigned char handle);

/**
 * Validate path1..127, invoke shared CHDIR block and return0 or negative
 * carried errno. Nucleus/provider resolves canonical CWD; path borrowed only
 * for call.
 */
int chdir(const char *path);
/**
 * Require writable nonnull buffer with length>0; return copied canonical CWD
 * length excluding NUL or negative syscall result. Kernel checks capacity;
 * shared marshaling is serialized.
 */
int getcwd(char *buffer, unsigned int length);

/**
 * Require nonnull cookie/out, max_entries>0 and valid path. Buffer must hold
 * max_entries records and multiplication by record size must fit target
 * unsigned int; wrapper has no overflow check. On raw structural success
 * update cookie and return block count, otherwise return error. Partial output
 * may remain on refusal.
 */
int list(const char *path, unsigned int *cookie,
		struct kos_ns_entry *out, unsigned int max_entries);

#endif /* KOS_SDK_IPC_H */
