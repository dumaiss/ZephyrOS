/**
 * ipc.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "kos_internal.h"

/**
 * SDK runtime/nsgate-owned low0100h..1FFFh singleton marshaling storage. C
 * wrappers stage request and read reply around raw gate; foreground use is
 * serialized. Event trampoline temporarily saves this section only; pointers
 * inside borrow caller storage.
 */
extern struct kos_ipc_call_req kos_ipc_raw_req;
/**
 * SDK runtime/nsgate-owned low0100h..1FFFh singleton marshaling storage. C
 * wrappers stage request and read reply around raw gate; foreground use is
 * serialized. Event trampoline temporarily saves this section only; pointers
 * inside borrow caller storage.
 */
extern struct kos_ipc_call_args kos_ipc_call_block;
/**
 * SDK runtime/nsgate-owned low0100h..1FFFh singleton marshaling storage. C
 * wrappers stage request and read reply around raw gate; foreground use is
 * serialized. Event trampoline temporarily saves this section only; pointers
 * inside borrow caller storage.
 */
extern struct kos_bind_args kos_bind_block;
/**
 * SDK runtime/nsgate-owned low0100h..1FFFh singleton marshaling storage. C
 * wrappers stage request and read reply around raw gate; foreground use is
 * serialized. Event trampoline temporarily saves this section only; pointers
 * inside borrow caller storage.
 */
extern struct kos_unbind_args kos_unbind_block;
/**
 * SDK runtime/nsgate-owned low0100h..1FFFh singleton marshaling storage. C
 * wrappers stage request and read reply around raw gate; foreground use is
 * serialized. Event trampoline temporarily saves this section only; pointers
 * inside borrow caller storage.
 */
extern struct kos_ns_enum_args kos_ns_enum_block;
/**
 * SDK runtime/nsgate-owned low0100h..1FFFh singleton marshaling storage. C
 * wrappers stage request and read reply around raw gate; foreground use is
 * serialized. Event trampoline temporarily saves this section only; pointers
 * inside borrow caller storage.
 */
extern struct kos_chdir_args kos_chdir_block;
/**
 * SDK runtime/nsgate-owned low0100h..1FFFh singleton marshaling storage. C
 * wrappers stage request and read reply around raw gate; foreground use is
 * serialized. Event trampoline temporarily saves this section only; pointers
 * inside borrow caller storage.
 */
extern struct kos_getcwd_args kos_getcwd_block;

/**
 * Stage syscall number/block in shared raw request, clear error then invoke
 * raw gate. Return signed primary result or negative carried errno; inspect
 * raw_req.error to distinguish structural rejection from carry-clear negative
 * provider status. Serialized wrapper use required.
 */
int kos_ipc_raw(unsigned char number, void *block)
{
	kos_ipc_raw_req.number = number;
	kos_ipc_raw_req.block = block;
	kos_ipc_raw_req.error = 0u;
	return kos_ipc_raw_call(&kos_ipc_raw_req);
}

/**
 * Measure a borrowed readable NUL-terminated path of1..127 bytes. Return FFFFh
 * for NULL, empty or overlong path; no normalization or allocation.
 */
static unsigned int src_path_len(const char *path)
{
	unsigned int n = 0;

	if (path == (const char *)0) {
		return 0xFFFFu;
	}
	while (path[n] != '\0') {
		if (n >= (unsigned int)(KOS_PATH_MAX - 1u)) {
			return 0xFFFFu;
		}
		++n;
	}
	if (n == 0u) {
		return 0xFFFFu;
	}
	return n;
}

/**
 *  Validate borrowed path1..127, stage shared BIND block and return handle or
 * negative error.
 * @see user/sdk/include/kos/ipc.h for caller contract.
 */
int bind(const char *path, unsigned int flags, unsigned char *type)
{
	unsigned int length = src_path_len(path);
	int result;

	if (length == 0xFFFFu) {
		return -KOS_EINVAL;
	}
	kos_bind_block.path = (unsigned int)path;
	kos_bind_block.length = length;
	kos_bind_block.flags = flags;
	kos_bind_block.type = 0u;
	kos_bind_block.reserved = 0u;
	result = kos_ipc_raw(KOS_SYSCALL_BIND, &kos_bind_block);
	if (kos_ipc_raw_req.error != 0u) {
		return result;
	}
	if (type != (unsigned char *)0) {
		*type = kos_bind_block.type;
	}
	return result;
}

/**
 *  Stage8-bit handle in shared low-data block and return raw carried error
 * or0.
 * @see user/sdk/include/kos/ipc.h for caller contract.
 */
int unbind(unsigned char handle)
{
	int result;

	kos_unbind_block.handle = handle;
	result = kos_ipc_raw(KOS_SYSCALL_UNBIND, &kos_unbind_block);
	if (kos_ipc_raw_req.error != 0u) {
		return result;
	}
	return 0;
}

/**
 *  Require nonnull cookie/out, max_entries>0 and valid path.
 * @see user/sdk/include/kos/ipc.h for caller contract.
 */
int list(const char *path, unsigned int *cookie,
		struct kos_ns_entry *out, unsigned int max_entries)
{
	unsigned int length = src_path_len(path);
	unsigned int out_size;
	int result;

	if (length == 0xFFFFu || cookie == (unsigned int *)0 ||
	    out == (struct kos_ns_entry *)0 || max_entries == 0u) {
		return -KOS_EINVAL;
	}
	out_size = max_entries * (unsigned int)sizeof(struct kos_ns_entry);
	kos_ns_enum_block.path = (unsigned int)path;
	kos_ns_enum_block.length = length;
	kos_ns_enum_block.cookie = *cookie;
	kos_ns_enum_block.out = (unsigned int)out;
	kos_ns_enum_block.out_size = out_size;
	kos_ns_enum_block.count = 0u;
	result = kos_ipc_raw(KOS_SYSCALL_NS_ENUM, &kos_ns_enum_block);
	if (kos_ipc_raw_req.error != 0u) {
		return result;
	}
	*cookie = kos_ns_enum_block.cookie;
	return (int)kos_ns_enum_block.count;
}

/**
 *  Validate path1..127, invoke shared CHDIR block and return0 or negative
 * carried errno.
 * @see user/sdk/include/kos/ipc.h for caller contract.
 */
int chdir(const char *path)
{
	unsigned int length = src_path_len(path);
	int result;

	if (length == 0xFFFFu) {
		return -KOS_EINVAL;
	}
	kos_chdir_block.path = (unsigned int)path;
	kos_chdir_block.length = length;
	result = kos_ipc_raw(KOS_SYSCALL_CHDIR, &kos_chdir_block);
	if (kos_ipc_raw_req.error != 0u) {
		return result;
	}
	return 0;
}

/**
 *  Require writable nonnull buffer with length>0; return copied canonical CWD
 * length excluding NUL or negative syscall result.
 * @see user/sdk/include/kos/ipc.h for caller contract.
 */
int getcwd(char *buffer, unsigned int length)
{
	int result;

	if (buffer == (char *)0 || length == 0u) {
		return -KOS_EINVAL;
	}
	kos_getcwd_block.buffer = (unsigned int)buffer;
	kos_getcwd_block.length = (unsigned int)length;
	result = kos_ipc_raw(KOS_SYSCALL_GETCWD, &kos_getcwd_block);
	if (kos_ipc_raw_req.error != 0u) {
		return result;
	}
	return result;
}

/**
 *  Require nonnull request; marshal frame and optional caller buffer into
 * global44-byte block.
 * @see user/sdk/include/kos/ipc.h for caller contract.
 */
int call(unsigned char handle, struct kos_ipc_request *req)
{
	int result;

	if (req == (struct kos_ipc_request *)0) {
		return -KOS_EINVAL;
	}
	kos_ipc_call_block.handle = handle;
	kos_ipc_call_block.op = req->frame.op;
	kos_ipc_call_block.flags = req->frame.flags;
	kos_ipc_call_block.frame_length = KOS_IPC_FRAME_SIZE;
	kos_ipc_call_block.buffer = (unsigned int)req->buffer;
	kos_ipc_call_block.length = req->length;
	kos_ipc_call_block.direction = req->direction;
	kos_ipc_call_block.reserved = 0u;
	kos_ipc_call_block.frame = req->frame;
	kos_ipc_call_block.status = 0;
	result = kos_ipc_raw(KOS_SYSCALL_CALL, &kos_ipc_call_block);
	if (kos_ipc_raw_req.error != 0u) {
		/* Structural refusal: the frame and status were not touched. */
		return result;
	}
	req->frame = kos_ipc_call_block.frame;

	return result;
}
