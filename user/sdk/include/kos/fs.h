/**
 * fs.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_FS_H
#define KOS_SDK_FS_H

#include "kos/types.h"
#include "kos/fs.h"
#include "kos/object.h"

/**
 * Bind path with supplied FILE flags and check resolved type. Return owned
 * handle, negative bind error or EINVAL after attempted unbind of a wrong
 * type; cleanup status ignored. Release with close or process teardown.
 */
int open(const char *path, unsigned char flags);
/**
 * Reject handle below first ordinary bound number; otherwise narrow to8bits
 * and unbind. Return unbind result; require a real process-owned FILE handle.
 * It does not call sync explicitly.
 */
int close(unsigned int handle);
/**
 * Require nonnull buffer and nonzero length, else EINVAL. Narrow handle
 * to8bits and send FILE READ(OUT)/WRITE(IN) at descriptor offset0. Return
 * provider signed count/status; caller owns stable buffer extent for the
 * synchronous call and accepts partial effects.
 */
int read(unsigned int handle, void *buffer, unsigned int length);
/**
 * Require nonnull buffer and nonzero length, else EINVAL. Narrow handle
 * to8bits and send FILE READ(OUT)/WRITE(IN) at descriptor offset0. Return
 * provider signed count/status; caller owns stable buffer extent for the
 * synchronous call and accepts partial effects.
 */
int write(unsigned int handle, const void *buffer, unsigned int length);

/**
 * Send signed32 offset in payload[1..4] and origin in arg0. Return negative
 * call result, else reconstruct signed long position from reply; positions
 * above LONG_MAX have negative representation. Handle narrows to8bits;
 * provider validates origin/range.
 */
long seek(unsigned int handle, long offset, unsigned char whence);
/**
 * Send descriptor-free FILE SYNC and return provider result. It does not flush
 * FILE* buffers; call fflush for buffered streams.
 */
int sync(unsigned int handle);
/**
 * Send unsigned32 new length in FILE TRUNCATE payload[1..4], no descriptor.
 * Return provider status; file position/contents effects and read-only refusal
 * belong to provider. Handle narrows8bits.
 */
int  truncate(unsigned int handle, unsigned long length);

/**
 * Validate nonnull out/path, bind owning FS root, request STAT using path IN
 * descriptor, then attempt unbind ignoring result. Copy packed metadata only
 * after nonnegative reply; return0 or negative error. Caller owns writable
 * out.
 */
int stat(const char *path, struct kfs_stat *out);
/**
 * Validate the nonempty path and invoke the corresponding FS name operation
 * through a temporary root handle. Return provider status; unbind cleanup
 * errors are ignored. Paths are borrowed and may be absolute or CWD-relative.
 */
int mkdir(const char *path);
/**
 * Validate the nonempty path and invoke the corresponding FS name operation
 * through a temporary root handle. Return provider status; unbind cleanup
 * errors are ignored. Paths are borrowed and may be absolute or CWD-relative.
 */
int rmdir(const char *path);
/**
 * Validate the nonempty path and invoke the corresponding FS name operation
 * through a temporary root handle. Return provider status; unbind cleanup
 * errors are ignored. Paths are borrowed and may be absolute or CWD-relative.
 */
int unlink(const char *path);
/**
 * Validate both paths, pack oldpath NUL newpath into singleton rename storage
 * and call the old path provider root, then attempt unbind. Return operation
 * result; destination routing/cross-provider refusal is nucleus policy. Shared
 * buffer makes this nonreentrant.
 */
int rename(const char *oldpath, const char *newpath);

#endif /* KOS_SDK_FS_H */
