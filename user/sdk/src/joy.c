/**
 * joy.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "kos/joy.h"
#include "kos/protocol.h"

/* A handle number is below JOY_HANDLE_SLOTS (the handle table holds 12
 * entries); joy_read.asm indexes with the number's low four bits.  A
 * port of 0 marks a handle joy_open did not return. */
#define JOY_HANDLE_SLOTS 16u

/* The name of pad 0; the last character is the pad's digit. */
#define JOY_PATH "/dev/input/joy/0"

/**
 * Per-program16slot JOY cache indexed by actual handle/low4bits. Open
 * publishes pad/port after INFO, close clears port before unbind. Port0 means
 * unavailable; arbitrary integer aliases are not validated.
 */
uint8_t joy_port[JOY_HANDLE_SLOTS];
/**
 * Per-program16slot JOY cache indexed by actual handle/low4bits. Open
 * publishes pad/port after INFO, close clears port before unbind. Port0 means
 * unavailable; arbitrary integer aliases are not validated.
 */
static uint8_t joy_pad[JOY_HANDLE_SLOTS];

/**
 * Populate descriptor-free JOY request with pad in arg0 and operation,
 * returning call result. Caller supplies writable request for reply; handle
 * narrows to8bits.
 */
static int joy_call(int joy, uint8_t op, uint8_t pad,
		    struct kos_ipc_request *req)
{
	req->frame.op = op;
	req->frame.flags = 0u;
	req->frame.desc = KOS_IPC_DESC_NONE;
	req->frame.arg0 = pad;
	req->frame.arg1 = 0u;
	req->buffer = (void *)0;
	req->length = 0u;
	req->direction = KOS_IPC_DESC_IN;
	return call((unsigned char)joy, req);
}

/**
 *  Accept one-digit pad0..9, bind its namespace name, validate JOY type/table
 * range and INFO pad count, then cache port/pad and return owned handle.
 * @see user/sdk/include/kos/joy.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Reject unnameable pad before bind.
 * 2. Bind and check type/table extent before reading INFO.
 * 3. Publish cached port/pad only after INFO confirms pad; all other paths
 * attempt unbind.
 */
int joy_open(uint8_t pad)
{
	char path[sizeof(JOY_PATH)];
	struct kos_ipc_request req;
	unsigned char type = 0u;
	int joy;
	int result;

	/* Phase 1 — Reject unnameable pad before bind. */
	if (pad > 9u) {
		return -KOS_ENOENT;
	}
	memcpy(path, JOY_PATH, sizeof(path));
	path[sizeof(path) - 2u] = (char)('0' + pad);
	/* Phase 2 — Bind and check type/table extent before reading INFO. */
	joy = bind(path, 0u, &type);
	if (joy < 0) {
		return joy;
	}
	result = -KOS_EINVAL;
	if (type == KOS_TYPE_JOY && (unsigned int)joy < JOY_HANDLE_SLOTS) {
		result = joy_call(joy, KJOY_OP_INFO, 0u, &req);
		if (result >= 0) {
			result = -KOS_EINVAL;
			/* Phase 3 — Publish cached port/pad only after INFO
			 * confirms pad; all other paths attempt unbind. */
			if (pad < req.frame.payload[KJOY_INFO_COUNT]) {
				joy_port[joy] =
				    req.frame.payload[KJOY_INFO_PORTS + pad];
				joy_pad[joy] = pad;
				return joy;
			}
		}
	}
	(void)unbind((unsigned char)joy);
	return result;
}

/**
 *  Clear cached port at joy&15 BEFORE unbind and return unbind result.
 * @see user/sdk/include/kos/joy.h for caller contract.
 */
int joy_close(int joy)
{
	joy_port[joy & (int)(JOY_HANDLE_SLOTS - 1u)] = 0u;
	return unbind((unsigned char)joy);
}

/**
 *  Reject null raw, otherwise send cached joy_pad[joy&15] to READ and write
 * raw only after nonnegative result.
 * @see user/sdk/include/kos/joy.h for caller contract.
 */
int joy_read_call(int joy, uint8_t *raw)
{
	struct kos_ipc_request req;
	int result;

	if (raw == (uint8_t *)0) {
		return -KOS_EINVAL;
	}
	result = joy_call(joy, KJOY_OP_READ,
			  joy_pad[joy & (int)(JOY_HANDLE_SLOTS - 1u)], &req);
	if (result < 0) {
		return result;
	}
	*raw = req.frame.payload[0];
	return 0;
}
