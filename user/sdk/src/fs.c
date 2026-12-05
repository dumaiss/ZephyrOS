/**
 * fs.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos/protocol.h"
#include "kos_internal.h"

/**
 * Per-program singleton two-path packing buffer, populated by rename then
 * borrowed by one synchronous descriptor. Calls must not overlap; no
 * persistent path ownership.
 */
static char kos_rename_paths[2u * KOS_PATH_MAX];

/**
 * Measure a borrowed readable NUL-terminated path of1..127 bytes. Return FFFFh
 * for NULL, empty or overlong path; no normalization or allocation.
 */
static unsigned int kfs_len(const char *path)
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
 * Initialize one request for a FILE/FS operation with offset0, length in arg1
 * and supplied descriptor direction, then return signed call result. Caller
 * owns buffer for reply lifetime; shared IPC marshaling forbids concurrent
 * wrappers.
 */
static int kfs_call(unsigned char handle, unsigned char op, void *buffer,
		    unsigned int length, unsigned char direction)
{
	struct kos_ipc_request req;

	req.frame.op = op;
	req.frame.flags = 0u;
	req.frame.desc = KOS_IPC_DESC_NONE;
	req.frame.arg0 = 0u;
	req.frame.arg1 = (unsigned int)length;
	req.buffer = buffer;
	req.length = length;
	req.direction = direction;
	return call(handle, &req);
}

/**
 * Require validated nonempty path and writable root capacity. Copy the
 * absolute first component, or get CWD then truncate at its first component;
 * return root length or FFFFh (including collapsed getcwd error). Root output
 * must not alias path.
 */
static unsigned int kfs_root_of(const char *path, char *root,
				      unsigned int root_size)
{
	unsigned int n;
	unsigned int i;

	if (path[0] == '/') {
		n = 1u;
		while (path[n] != '\0' && path[n] != '/') {
			++n;
		}
		if (n + 1u > root_size) {
			return 0xFFFFu;
		}
		for (i = 0u; i < n; ++i) {
			root[i] = path[i];
		}
		root[n] = '\0';
		return n;
	}
	/* A relative operation belongs to whichever provider owns the CWD. */
	if (getcwd(root, root_size) < 0) {
		return 0xFFFFu;
	}
	n = 1u;
	while (root[n] != '\0' && root[n] != '/') {
		++n;
	}
	root[n] = '\0';
	return n;
}

/**
 * Resolve a validated path first component/CWD provider root, bind it and
 * require FS type. Return owned handle or negative error; wrong type attempts
 * unbind ignoring status. Uses stack root only during synchronous bind.
 */
static int kfs_bind_root(const char *path)
{
	char root[KOS_PATH_MAX];
	unsigned int length = kfs_root_of(path, root, sizeof(root));
	unsigned char type = 0u;
	int handle;

	if (length == 0xFFFFu) {
		return -KOS_EINVAL;
	}
	handle = bind(root, 0u, &type);
	if (handle < 0) {
		return handle;
	}
	if (type != KOS_TYPE_FS) {
		(void)unbind((unsigned char)handle);
		return -KOS_EINVAL;
	}
	return handle;
}

/**
 * Validate path, bind its FS root, send an IN path descriptor, then attempt
 * unbind ignoring status. Return operation result; provider mutation can
 * persist despite error and cleanup is not acknowledged.
 */
static int kfs_path_op(const char *path, unsigned char op)
{
	unsigned int length = kfs_len(path);
	int handle;
	int result;

	if (length == 0xFFFFu) {
		return -KOS_EINVAL;
	}
	handle = kfs_bind_root(path);
	if (handle < 0) {
		return handle;
	}
	result = kfs_call((unsigned char)handle, op, (void *)path, length,
			  KOS_IPC_DESC_IN);
	(void)unbind((unsigned char)handle);
	return result;
}

/**
 *  Bind path with supplied FILE flags and check resolved type.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int open(const char *path, unsigned char flags)
{
	unsigned char type = 0u;
	int handle = bind(path, (unsigned int)flags, &type);

	if (handle < 0) {
		return handle;
	}
	if (type != KOS_TYPE_FILE) {
		(void)unbind((unsigned char)handle);
		return -KOS_EINVAL;
	}
	return handle;
}

/**
 *  Reject handle below first ordinary bound number; otherwise narrow to8bits
 * and unbind.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int close(unsigned int handle)
{
	if (handle < KOS_HANDLE_FIRST_BOUND) {
		return -KOS_EINVAL;
	}
	return unbind((unsigned char)handle);
}

/**
 *  Require nonnull buffer and nonzero length, else EINVAL.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int read(unsigned int handle, void *buffer, unsigned int length)
{
	if (buffer == (void *)0 || length == 0u) {
		return -KOS_EINVAL;
	}
	return kfs_call((unsigned char)handle, KFILE_OP_READ, buffer, length,
			KOS_IPC_DESC_OUT);
}

/**
 *  Require nonnull buffer and nonzero length, else EINVAL.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int write(unsigned int handle, const void *buffer, unsigned int length)
{
	if (buffer == (const void *)0 || length == 0u) {
		return -KOS_EINVAL;
	}
	return kfs_call((unsigned char)handle, KFILE_OP_WRITE, (void *)buffer,
			length, KOS_IPC_DESC_IN);
}

/**
 *  Send signed32 offset in payload[1..4] and origin in arg0.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
long seek(unsigned int handle, long offset, unsigned char whence)
{
	struct kos_ipc_request req;
	int result;

	req.frame.op = KFILE_OP_SEEK;
	req.frame.flags = 0u;
	req.frame.desc = KOS_IPC_DESC_NONE;
	req.frame.arg0 = whence;
	req.frame.arg1 = 0u;
	req.frame.payload[1] = (unsigned char)((unsigned long)offset & 0xFFu);
	req.frame.payload[2] = (unsigned char)(((unsigned long)offset >> 8) & 0xFFu);
	req.frame.payload[3] = (unsigned char)(((unsigned long)offset >> 16) & 0xFFu);
	req.frame.payload[4] = (unsigned char)(((unsigned long)offset >> 24) & 0xFFu);
	req.buffer = (void *)0;
	req.length = 0u;
	req.direction = KOS_IPC_DESC_IN;
	result = call((unsigned char)handle, &req);
	if (result < 0) {
		return (long)result;
	}
	return (long)((unsigned long)req.frame.payload[1] |
		      ((unsigned long)req.frame.payload[2] << 8) |
		      ((unsigned long)req.frame.payload[3] << 16) |
		      ((unsigned long)req.frame.payload[4] << 24));
}

/**
 *  Send descriptor-free FILE SYNC and return provider result.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int sync(unsigned int handle)
{
	struct kos_ipc_request req;

	req.frame.op = KFILE_OP_SYNC;
	req.frame.flags = 0u;
	req.frame.desc = KOS_IPC_DESC_NONE;
	req.frame.arg0 = 0u;
	req.frame.arg1 = 0u;
	req.buffer = (void *)0;
	req.length = 0u;
	req.direction = KOS_IPC_DESC_IN;
	return call((unsigned char)handle, &req);
}

/**
 *  Validate nonnull out/path, bind owning FS root, request STAT using path IN
 * descriptor, then attempt unbind ignoring result.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int stat(const char *path, struct kfs_stat *out)
{
	unsigned int length = kfs_len(path);
	struct kos_ipc_request req;
	unsigned char *src;
	unsigned char *dst = (unsigned char *)out;
	unsigned int i;
	int handle;
	int result;

	if (out == (struct kfs_stat *)0) {
		return -KOS_EINVAL;
	}
	if (length == 0xFFFFu) {
		return -KOS_EINVAL;
	}
	handle = kfs_bind_root(path);
	if (handle < 0) {
		return handle;
	}
	req.frame.op = KFS_OP_STAT;
	req.frame.flags = 0u;
	req.frame.desc = KOS_IPC_DESC_NONE;
	req.frame.arg0 = 0u;
	req.frame.arg1 = 0u;
	req.buffer = (void *)path;
	req.length = length;
	req.direction = KOS_IPC_DESC_IN;
	result = call((unsigned char)handle, &req);
	(void)unbind((unsigned char)handle);
	if (result < 0) {
		return result;
	}
	src = (unsigned char *)&req.frame.payload[0];
	for (i = 0u; i < (unsigned int)sizeof(struct kfs_stat); ++i) {
		dst[i] = src[i];
	}
	return 0;
}

/**
 *  Validate the nonempty path and invoke the corresponding FS name operation
 * through a temporary root handle.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int mkdir(const char *path)
{
	return kfs_path_op(path, KFS_OP_MKDIR);
}

/**
 *  Validate the nonempty path and invoke the corresponding FS name operation
 * through a temporary root handle.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int rmdir(const char *path)
{
	return kfs_path_op(path, KFS_OP_RMDIR);
}

/**
 *  Validate the nonempty path and invoke the corresponding FS name operation
 * through a temporary root handle.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int unlink(const char *path)
{
	return kfs_path_op(path, KFS_OP_UNLINK);
}

/**
 *  Validate both paths, pack oldpath NUL newpath into singleton rename storage
 * and call the old path provider root, then attempt unbind.
 * @see user/sdk/include/kos/fs.h for caller contract.
 */
int rename(const char *oldpath, const char *newpath)
{
	unsigned int from_len = kfs_len(oldpath);
	unsigned int to_len = kfs_len(newpath);
	unsigned int i;
	int handle;
	int result;

	if (from_len == 0xFFFFu || to_len == 0xFFFFu) {
		return -KOS_EINVAL;
	}
	for (i = 0u; i < from_len; ++i) {
		kos_rename_paths[i] = oldpath[i];
	}
	for (i = 0u; i < to_len; ++i) {
		kos_rename_paths[from_len + 1u + i] = newpath[i];
	}
	kos_rename_paths[from_len] = '\0';
	handle = kfs_bind_root(oldpath);
	if (handle < 0) {
		return handle;
	}
	result = kfs_call((unsigned char)handle, KFS_OP_RENAME, kos_rename_paths,
			  (unsigned int)(from_len + 1u + to_len),
			  KOS_IPC_DESC_IN);
	(void)unbind((unsigned char)handle);
	return result;
}
