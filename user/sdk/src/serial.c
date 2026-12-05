/**
 * serial.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "kos/serial.h"
#include "kos/protocol.h"

/**
 * Per-program direct-serial hold cache,0disabled. serial_hold publishes after
 * INFO; release clears before unbind result. Assembly borrows ports only under
 * exclusive live ownership; register selection requires serialization.
 */
uint8_t serial_data_port;
/**
 * Per-program direct-serial hold cache,0disabled. serial_hold publishes after
 * INFO; release clears before unbind result. Assembly borrows ports only under
 * exclusive live ownership; register selection requires serialization.
 */
uint8_t serial_ctrl_port;
/**
 * Per-program direct-serial hold cache,0disabled. serial_hold publishes after
 * INFO; release clears before unbind result. Assembly borrows ports only under
 * exclusive live ownership; register selection requires serialization.
 */
static int serial_handle;

/**
 *  Reject existing local hold, bind exclusive serial endpoint, validate type
 * and DIRECT_IO INFO capability.
 * @see user/sdk/include/kos/serial.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Refuse local duplicate hold before binding.
 * 2. Take exclusive handle and query INFO only for SERIAL type.
 * 3. Publish ports/handle only after DIRECT_IO capability; refused paths
 * attempt unbind.
 */
int serial_hold(void)
{
	struct kos_ipc_request req;
	unsigned char type = 0u;
	int handle;
	int result;

	/* Phase 1 — Refuse local duplicate hold before binding. */
	if (serial_handle != 0) {
		return -KOS_EBUSY;
	}
	/* Phase 2 — Take exclusive handle and query INFO only for SERIAL
	 * type. */
	handle = bind("/dev/serial/0", KOS_BIND_EXCLUSIVE, &type);
	if (handle < 0) {
		return handle;
	}
	result = -KOS_EINVAL;
	if (type == KOS_TYPE_SERIAL) {
		req.frame.op = KSIO_OP_INFO;
		req.frame.flags = 0u;
		req.frame.desc = KOS_IPC_DESC_NONE;
		req.frame.arg0 = 0u;
		req.frame.arg1 = 0u;
		req.buffer = (void *)0;
		req.length = 0u;
		req.direction = KOS_IPC_DESC_IN;
		result = call((unsigned char)handle, &req);
		if (result >= 0) {
			result = -KOS_ENOTSUP;
			if ((req.frame.payload[KSIO_INFO_FLAGS] &
			     KSIO_CAP_DIRECT_IO) != 0u) {
				/* Phase 3 — Publish ports/handle only after
				 * DIRECT_IO capability; refused paths attempt
				 * unbind. */
				serial_data_port =
				    req.frame.payload[KSIO_INFO_DATA];
				serial_ctrl_port =
				    req.frame.payload[KSIO_INFO_CTRL];
				serial_handle = handle;
				return 0;
			}
		}
	}
	(void)unbind((unsigned char)handle);
	return result;
}

/**
 *  Require local held handle; clear handle and port caches BEFORE unbind,
 * returning its result.
 * @see user/sdk/include/kos/serial.h for caller contract.
 */
int serial_release(void)
{
	int handle = serial_handle;

	if (handle == 0) {
		return -KOS_EINVAL;
	}
	serial_handle = 0;
	serial_data_port = 0u;
	serial_ctrl_port = 0u;
	return unbind((unsigned char)handle);
}
