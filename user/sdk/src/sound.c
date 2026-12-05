/**
 * sound.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "kos/sound.h"

/**
 * Populate SOUND op/length and IN descriptor in supplied writable request,
 * then return call result. Source bytes remain stable until reply; length0
 * means no descriptor. Handle narrows to8bits.
 */
static int sound_call(int handle, uint8_t op, const void *buffer,
		      uint16_t length, struct kos_ipc_request *req)
{
	req->frame.op = op;
	req->frame.flags = 0u;
	req->frame.desc = KOS_IPC_DESC_NONE;
	req->frame.arg0 = 0u;
	req->frame.arg1 = length;
	req->buffer = (void *)buffer;
	req->length = length;
	req->direction = KOS_IPC_DESC_IN;
	return call((unsigned char)handle, req);
}

/**
 *  Bind SOUND with optional exclusive flag, validate type and return owned
 * handle.
 * @see user/sdk/include/kos/sound.h for caller contract.
 */
int sound_open(unsigned char exclusive)
{
	unsigned char type = 0u;
	int handle = bind("/dev/sound",
			  exclusive != 0u ? KOS_BIND_EXCLUSIVE : 0u, &type);

	if (handle < 0) {
		return handle;
	}
	if (type != KOS_TYPE_SOUND) {
		(void)unbind((unsigned char)handle);
		return -KOS_EINVAL;
	}
	return handle;
}

/**
 *  Unbind narrowed handle and return result; exclusive driver release attempts
 * reset.
 * @see user/sdk/include/kos/sound.h for caller contract.
 */
int sound_close(int handle)
{
	return unbind((unsigned char)handle);
}

/**
 *  Reject null info; send descriptor-free INFO, copy full packed payload only
 * on nonnegative reply, return0 or negative result.
 * @see user/sdk/include/kos/sound.h for caller contract.
 */
int sound_info(int handle, struct ksound_info *info)
{
	struct kos_ipc_request req;
	int result;

	if (info == (struct ksound_info *)0) {
		return -KOS_EINVAL;
	}
	result = sound_call(handle, KSOUND_OP_INFO, (const void *)0, 0u, &req);
	if (result < 0) {
		return result;
	}
	memcpy(info, req.frame.payload, sizeof(struct ksound_info));
	return 0;
}

/**
 *  Require readable count write-pairs (NULL accepted when count0); split into
 * descriptors<=4096bytes.
 * @see user/sdk/include/kos/sound.h for caller contract.
 */
int sound_write(int handle, const struct ksound_write *writes,
		unsigned int count)
{
	struct kos_ipc_request req;
	const uint8_t *at = (const uint8_t *)writes;
	unsigned int left = count;
	unsigned int done = 0u;

	if (writes == (const struct ksound_write *)0 && count != 0u) {
		return -KOS_EINVAL;
	}
	while (left != 0u) {
		unsigned int chunk = left;
		int result;

		if (chunk > KOS_IPC_DESC_MAX / sizeof(struct ksound_write)) {
			chunk = KOS_IPC_DESC_MAX / sizeof(struct ksound_write);
		}
		result = sound_call(handle, KSOUND_OP_WRITE, at,
				    (uint16_t)(chunk * 2u), &req);
		if (result < 0) {
			return done != 0u ? (int)done : result;
		}
		at += chunk * 2u;
		done += chunk;
		left -= chunk;
	}
	return (int)done;
}

/**
 *  Send descriptor-free SOUND RESET and return provider result.
 * @see user/sdk/include/kos/sound.h for caller contract.
 */
int sound_reset(int handle)
{
	struct kos_ipc_request req;

	return sound_call(handle, KSOUND_OP_RESET, (const void *)0, 0u, &req);
}
