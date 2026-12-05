/**
 * console_info.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos/protocol.h"

/**
 *  Require nonnull writable out; send INFO through stdout and copy its payload
 * only after nonnegative result.
 * @see user/sdk/include/kos/console.h for caller contract.
 */
int console_info(struct kconsole_info *out)
{
	struct kos_ipc_request req;
	int result;

	if (out == (struct kconsole_info *)0) {
		return -KOS_EINVAL;
	}
	memset(&req, 0, sizeof(req));
	req.frame.op = KCONSOLE_OP_INFO;
	result = call((unsigned char)KOS_HANDLE_STDOUT, &req);
	if (result < 0) {
		return result;
	}
	memcpy(out, req.frame.payload, sizeof(struct kconsole_info));
	return 0;
}
