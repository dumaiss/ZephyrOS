/*
 * KonaOS HID keyboard and mouse driver implementation (drivers/hid/). The HID
 * driver as a resident driver image: the 16-byte local ring, the
 * fetch-on-doorbell engine, and the stuck-doorbell penalty behind the HID
 * protocol of abi/kos/protocol.h (class KOS_CLASS_HID, instance 0, version
 * KOS_PROTOCOL_VERSION), and the mouse endpoint behind the MOUSE protocol
 * (class KOS_CLASS_MOUSE, instance 0). Input path (the MCU is the authority):
 * - the MCU translates a USB boot keyboard to terminal bytes and keeps its own
 * 128-byte queue; `/CTSB` is asserted while that queue holds anything, and the
 * IOC class maps the level to KIOC_STATUS_HID_PENDING. HID samples that
 * semantic bit only; it never touches SIO1, RR0, CTS or any port. -
 * CMD_HID_INPUT carries one request byte: the maximum number of bytes wanted.
 * The reply DATA is `queued`, `dropped`, then up to 24 translated bytes. The
 * controller DEQUEUES what it sends, so a fetch asks for exactly the free
 * space of the local ring: asking for more would lose bytes that do not fit
 * locally. - every reply is validated (transport success, RSP_HID_INPUT,
 * controller status, 2..26 DATA length, count within both the request and the
 * ring capacity) before a single byte is committed. A malformed reply leaves
 * ring membership unchanged and is treated as an empty fetch. Failure policy
 * -- a broken IOC link must not wedge the console: - an asserted semantic
 * doorbell followed by a failed or empty fetch imposes a penalty during which
 * the doorbell is ignored, so a dead controller cannot put a full IOC timeout
 * on every console poll: KHID_STUCK_PENALTY calls, doubling on each
 * consecutive failure up to KHID_STUCK_PENALTY_MAX. Successful data or a
 * released doorbell clears the penalty and the backoff immediately. -
 * transport failures are reported as "no input" (0 / EAGAIN), never as a poll
 * error, and an init READY failure keeps the endpoint installed with handle 0:
 * later operations remain unavailable without reacquisition. The console is
 * chosen by the build and does not probe KHID_OP_READY, so a down link is a
 * recoverable condition, not a boot decision. Translation is the MCU's: this
 * driver copies bytes verbatim, including NUL, control bytes and multi-byte
 * VT100 key sequences. Mouse path: KMOUSE_OP_READ sends one CMD_HID_MOUSE and
 * forwards the controller's 9-byte report verbatim after validating the reply
 * class, status and length. The controller clears its motion on every read, so
 * a read is never repeated. A controller without the command (an
 * RSP_UNKNOWN_COMMAND) reads as an all-zero report: no mouse. A transport
 * failure reads as an all-zero report too and starts the mouse's own backoff,
 * the keyboard's rule with its own counters: the next KHID_STUCK_PENALTY reads
 * answer zeros without an IOC command, the penalty doubling on each
 * consecutive failure up to KHID_STUCK_PENALTY_MAX, and a reply clears it.
 * Position, clamping and scaling are the client's (the SDK's mouse_track). The
 * whole driver is hot: the engine is reachable after boot and its bring-up is
 * dependency discovery, which needs the bootstrap interface (runtime driver
 * domain) and therefore cannot live in the boot tier. The driver declares its
 * IOC dependency in the image metadata, so a missing IOC image is a loader
 * boot error before any HID byte runs.
 */

#include "kos/errno.h"
#include "driver.h"

#include "kos/protocol.h"

#include "ioc_protocol.h"

#include "hid_driver.h"

/**
 * Singleton keyboard/mouse state owned by serialized HID dispatch; ring
 * indices/count bound buffered bytes, keyboard/mouse penalties independent.
 * Lifetime is permanent driver image.
 */
struct khid_state hid_state;

/**
 * Driver-owned borrowed fixed bootstrap API pointer, initialized before
 * dispatch/IRQ use and retained for image lifetime.
 */
static const struct driver_api *hid_api;

/**
 * Request only free ring space through IOC and validate
 * transport/type/status/length before copying staged bytes. Return received
 * count or 0 on refusal; two wrap-split moves may modify free storage before
 * later failure, but head/count publish only after both succeed. Controller
 * already dequeued bytes, so failed local copy cannot retry the same input.
 * Nonnull state and live API/endpoint required.
 *
 * Implementation walkthrough:
 * 1. Bound request to actual free ring capacity before controller dequeue.
 * 2. Validate transport/type/status/length before local ring copy.
 * 3. Copy possibly wrapped free storage; later failure leaves head/count
 * unpublished.
 * 4. Commit ring membership only after every local copy succeeds.
 */
static uint8_t hid_fetch(struct khid_state *state)
{
	uint8_t free_space = (uint8_t)(KHID_RING_SIZE - state->count);
	uint8_t payload;
	uint16_t insert;
	uint16_t room;
	uint16_t first;
	struct kos_ipc_frame frame;
	int16_t result;

	/*
	 * Phase 1 — Bound request to actual free ring capacity before controller
	 * dequeue.
	 */
	if (free_space == 0u) {
		return 0u;
	}

	/*
	 * Ask for exactly the local free space, never above the protocol's per-reply
	 * maximum.
	 */
	if (free_space > IOC_HID_INPUT_MAX_DATA) {
		free_space = IOC_HID_INPUT_MAX_DATA;
	}
	frame.op = KIOC_OP_COMMAND;
	frame.flags = 0u;
	frame.desc = KOS_IPC_DESC_NONE;
	frame.arg0 = IOC_CMD_HID_INPUT;
	frame.arg1 = 1u;
	frame.payload[0] = free_space;
	/*
	 * Phase 2 — Validate transport/type/status/length before local ring copy.
	 */
	result = hid_api->call(state->ioc_handle, KIOC_OP_COMMAND, &frame);
	if (result != 0) {
		return 0u;
	}
	if (frame.arg0 != IOC_RSP_HID_INPUT) {
		return 0u;
	}
	if (frame.payload[2] != 0u) {
		return 0u;
	}
	/*
	 * DATA = queued, dropped, then the translated bytes.
	 */
	if (frame.arg1 < IOC_HID_INPUT_META_LEN ||
	    frame.arg1 > (uint8_t)(IOC_HID_INPUT_META_LEN +
				   IOC_HID_INPUT_MAX_DATA)) {
		return 0u;
	}
	payload = (uint8_t)(frame.arg1 - IOC_HID_INPUT_META_LEN);

	/*
	 * The MCU dequeued what it sent: anything beyond what was asked for, or
	 * beyond the ring's actual space, cannot be committed.
	 */
	if (payload > free_space) {
		return 0u;
	}
	if (payload > (uint8_t)(KHID_RING_SIZE - state->count)) {
		return 0u;
	}
	/*
	 * The translated bytes follow the two DATA head bytes in the reply frame the
	 * IOC driver staged for this call, so the commit is one same-domain copy per
	 * ring run - no intermediate frame, and no byte-at-a-time index (the
	 * container format rejects the byte-fragmented address form a byte cursor
	 * compiles to).
	 */
	/*
	 * Phase 3 — Copy possibly wrapped free storage; later failure leaves
	 * head/count unpublished.
	 */
	if (payload != 0u) {
		uint8_t *ring = state->ring;
		uint16_t source = (uint16_t)((uint16_t)(frame.payload[0] |
							((uint16_t)
							 frame.payload[1]
							 << 8)) +
					     3u +
					     IOC_HID_INPUT_META_LEN);

		insert = state->head;
		room = (uint16_t)(KHID_RING_SIZE - insert);
		first = payload;
		if (first > room) {
			first = room;
		}
		if (hid_api->move(source, (uint16_t)(ring + insert),
				  first) < 0) {
			return 0u;
		}
		if (first < payload &&
		    hid_api->move((uint16_t)(source + first),
				  (uint16_t)ring,
				  (uint16_t)(payload - first)) < 0) {
			return 0u;
		}
	}
	/*
	 * Phase 4 — Commit ring membership only after every local copy succeeds.
	 */
	state->head = (uint8_t)((state->head + payload) &
				(KHID_RING_SIZE - 1u));
	state->count = (uint8_t)(state->count + payload);
	return payload;
}

/**
 * For nonnull state, return buffered availability or 0 when stored dependency
 * absent. Query semantic doorbell, clear penalty on release, decrement active
 * penalty or fetch and grow bounded backoff. Transport failure appears empty;
 * no descriptor ownership and no dependency reacquisition.
 *
 * Implementation walkthrough:
 * 1. Serve buffered input or stop when stored dependency absent.
 * 2. Read semantic doorbell and reset backoff on release/failure.
 * 3. Honor penalty before fetch; successful data clears backoff.
 * 4. Grow bounded backoff only after asserted doorbell yielded no committed
 * input.
 */
static uint8_t hid_driver(struct khid_state *state)
{
	struct kos_ipc_frame frame;
	int16_t status;

	/*
	 * Phase 1 — Serve buffered input or stop when stored dependency absent.
	 */
	if (state->count != 0u) {
		return 1u;
	}
	if (state->ioc_handle == 0u) {
		return 0u;
	}

	frame.op = KIOC_OP_STATUS;
	frame.flags = 0u;
	frame.desc = KOS_IPC_DESC_NONE;
	frame.arg0 = 0u;
	frame.arg1 = 0u;
	/*
	 * Phase 2 — Read semantic doorbell and reset backoff on release/failure.
	 */
	status = hid_api->call(state->ioc_handle, KIOC_OP_STATUS, &frame);
	if (status < 0 ||
	    ((uint16_t)status & KIOC_STATUS_HID_PENDING) == 0u) {
		/*
		 * A line that can still fall is not stuck: the released doorbell clears the
		 * penalty at no IOC cost.
		 */
		state->penalty = 0u;
		state->backoff = 0u;
		return 0u;
	}
	/*
	 * Phase 3 — Honor penalty before fetch; successful data clears backoff.
	 */
	if (state->penalty != 0u) {
		--state->penalty;
		return 0u;
	}
	if (hid_fetch(state) != 0u) {
		state->penalty = 0u;
		state->backoff = 0u;
		return 1u;
	}

	/*
	 * Asserted doorbell, nothing delivered: transport failure or a controller
	 * stuck with the line asserted. Ignore the doorbell for a bounded number of
	 * calls instead of paying an IOC round trip on every console poll.
	 */
	/*
	 * Phase 4 — Grow bounded backoff only after asserted doorbell yielded no
	 * committed input.
	 */
	if (state->backoff < KHID_STUCK_PENALTY_MAX) {
		state->backoff =
			(uint8_t)((state->backoff << 1) | KHID_STUCK_PENALTY);
	}
	state->penalty = state->backoff;
	return 0u;
}

/**
 * Drain up to max_len bytes into borrowed dst, fetching once when ring empty.
 * NULL state returns ENODEV; NULL dst or zero max_len EINVAL. Return copied
 * count, possibly 0; ring bytes are consumed, no encoding conversion or
 * allocation.
 */
int hid_read_text(void *vstate, uint8_t *dst, uint16_t max_len)
{
	struct khid_state *state = (struct khid_state *)vstate;
	uint16_t done = 0u;

	if (state == (struct khid_state *)0) {
		return (-KOS_ENODEV);
	}
	if (dst == (uint8_t *)0 || max_len == 0u) {
		return (-KOS_EINVAL);
	}
	if (state->count == 0u) {
		(void)hid_driver(state);
	}
	while (done < max_len && state->count != 0u) {
		uint16_t tail = state->tail;

		dst[done] = state->ring[tail];
		state->tail = (uint8_t)((tail + 1u) & (KHID_RING_SIZE - 1u));
		state->count = (uint8_t)(state->count - 1u);
		++done;
	}
	return (int)done;
}

/**
 * Fetch on semantic doorbell and return 1 if buffered else 0; NULL state
 * ENODEV. Poll may perform bounded IOC I/O/update ring/backoff but consumes no
 * ring byte. Stored handle 0 prevents further attempts.
 */
int hid_poll(void *vstate)
{
	struct khid_state *state = (struct khid_state *)vstate;

	if (state == (struct khid_state *)0) {
		return (-KOS_ENODEV);
	}
	return hid_driver(state) != 0u ? 1 : 0;
}

/**
 * Fetch if empty then consume one translated byte. Return 0..255, ENODEV for
 * NULL state, or EAGAIN if empty. Stored handle 0 blocks retries; no
 * allocation or encoding conversion.
 */
int hid_getc(void *vstate)
{
	struct khid_state *state = (struct khid_state *)vstate;
	uint16_t tail;
	uint8_t byte;

	if (state == (struct khid_state *)0) {
		return (-KOS_ENODEV);
	}
	if (state->count == 0u) {
		(void)hid_driver(state);
	}
	if (state->count == 0u) {
		return (-KOS_EAGAIN);
	}
	tail = state->tail;
	byte = state->ring[tail];
	state->tail = (uint8_t)((tail + 1u) & (KHID_RING_SIZE - 1u));
	state->count = (uint8_t)(state->count - 1u);
	return (int)byte;
}

/**
 * Drain requested frame arg1 bytes via bounded ring staging and copy_out at
 * arg0+done. Return transferred count or EINVAL for copy failure; bytes
 * dequeued before a failed copy are not restored. Borrowed frame/descriptor
 * stay valid for dispatch.
 */
static int16_t hid_driver_read(struct kos_ipc_frame *frame)
{
	uint16_t offset = frame->arg0;
	uint16_t length = frame->arg1;
	uint16_t done = 0u;

	while (done < length) {
		uint16_t chunk = (uint16_t)(length - done);
		int result;

		if (chunk > KHID_READ_BATCH) {
			chunk = KHID_READ_BATCH;
		}
		result = hid_read_text(&hid_state, hid_state.read_buffer,
				       chunk);
		if (result < 0) {
			return done != 0u ? (int16_t)done : (int16_t)result;
		}
		if (result == 0) {
			break;
		}
		if (hid_api->copy_out(frame->desc, (uint16_t)(offset + done),
				      hid_state.read_buffer_address,
				      (uint16_t)result) < 0) {
			return (int16_t)-KOS_EINVAL;
		}
		done = (uint16_t)(done + (uint16_t)result);
	}
	return (int16_t)done;
}

/**
 * Serve READ_TEXT/POLL/GETC/READY on nonnull visible frame; return respective
 * count/byte/readiness or EINVAL unknown op. READY tests stored nonzero IOC
 * dependency, not a fresh link probe; transport failure is empty input through
 * fetch policy.
 */
int16_t hid_driver_dispatch(struct kos_ipc_frame *frame)
{
	switch (frame->op) {
	case KHID_OP_READ_TEXT:
		return hid_driver_read(frame);
	case KHID_OP_POLL:
		return (int16_t)hid_poll(&hid_state);
	case KHID_OP_GETC:
		return (int16_t)hid_getc(&hid_state);
	case KHID_OP_READY:
		/*
		 * Stored dependency availability, not a live link probe.
		 */
		return (int16_t)(hid_state.ioc_handle != 0u ? 1 : 0);
	default:
		return (int16_t)-KOS_EINVAL;
	}
}

/**
 * Zero 9-byte reply first. Return 0 zero report when IOC handle absent,
 * penalty active, transport failure or unknown command; transport failure
 * grows mouse backoff, success clears it. Valid reply requires
 * type/status/exact length else EIO; copy borrowed staged DATA to frame
 * payload before another IOC exchange. Controller motion consumed once; no
 * retry of same report.
 */
static int16_t hid_mouse_read(struct kos_ipc_frame *frame)
{
	struct kos_ipc_frame ioc;
	const uint8_t *report;
	uint8_t i;
	uint8_t backoff;

	for (i = 0u; i < IOC_HID_MOUSE_LEN; ++i) {
		frame->payload[i] = 0u;
	}
	if (hid_state.ioc_handle == 0u) {
		return 0;
	}
	if (hid_state.mouse_penalty != 0u) {
		--hid_state.mouse_penalty;
		return 0;
	}
	ioc.op = KIOC_OP_COMMAND;
	ioc.flags = 0u;
	ioc.desc = KOS_IPC_DESC_NONE;
	ioc.arg0 = IOC_CMD_HID_MOUSE;
	ioc.arg1 = 0u;
	if (hid_api->call(hid_state.ioc_handle, KIOC_OP_COMMAND, &ioc) != 0) {
		/*
		 * A dead link must not cost a full IOC timeout on every read: the next reads
		 * answer zeros without a command.
		 */
		backoff = hid_state.mouse_backoff;
		if (backoff == 0u) {
			backoff = KHID_STUCK_PENALTY;
		} else if (backoff < KHID_STUCK_PENALTY_MAX) {
			backoff = (uint8_t)(backoff << 1);
		}
		hid_state.mouse_backoff = backoff;
		hid_state.mouse_penalty = backoff;
		return 0;
	}
	hid_state.mouse_penalty = 0u;
	hid_state.mouse_backoff = 0u;
	if (ioc.arg0 == IOC_RSP_UNKNOWN_CMD) {
		/*
		 * A controller without the command: no mouse.
		 */
		return 0;
	}
	if (ioc.arg0 != IOC_RSP_HID_MOUSE || ioc.payload[2] != 0u ||
	    ioc.arg1 != IOC_HID_MOUSE_LEN) {
		return (int16_t)-KOS_EIO;
	}
	/*
	 * The DATA follows the TYPE, STATUS and LENGTH bytes of the reply frame the
	 * IOC driver staged in the hot tier.
	 */
	report = (const uint8_t *)(uint16_t)((uint16_t)(ioc.payload[0] |
						       ((uint16_t)
							ioc.payload[1]
							<< 8)) +
					     3u);
	for (i = 0u; i < IOC_HID_MOUSE_LEN; ++i) {
		frame->payload[i] = report[i];
	}
	return 0;
}

/**
 * Serve KMOUSE_OP_READ through hid_mouse_read, otherwise EINVAL. Borrowed
 * frame payload receives report; no descriptor or retained caller pointer.
 */
int16_t hid_mouse_dispatch(struct kos_ipc_frame *frame)
{
	if (frame->op == KMOUSE_OP_READ) {
		return hid_mouse_read(frame);
	}
	return (int16_t)-KOS_EINVAL;
}

/**
 * Borrow API, copy required dependency and clear ring/backoff/staging state.
 * Missing dependency returns 1. Failed READY probe permanently clears stored
 * handle but returns 0; later keyboard/mouse operations do not reacquire it.
 * No IRQ/allocation; init readiness is distinct from live link recovery.
 */
uint8_t hid_driver_init(const struct driver_boot *boot)
{
	uint8_t handle;
	struct kos_ipc_frame frame;

	hid_api = boot->api;
	hid_state.read_buffer_address = (uint16_t)hid_state.read_buffer;
	hid_state.head = 0u;
	hid_state.tail = 0u;
	hid_state.count = 0u;
	hid_state.penalty = 0u;
	hid_state.backoff = 0u;
	hid_state.mouse_penalty = 0u;
	hid_state.mouse_backoff = 0u;

	/*
	 * The one dependency (the IOC transport, manifest position 0): the host
	 * resolved it to the endpoint number; the driver never looks a peer up at run
	 * time. The manifest declares it required, so the packer refused a build
	 * without it; a zero here is a malformed bundle and fails the init (the
	 * loader fails the boot, 5.3).
	 */
	handle = boot->deps[HID_DEP_IOC];
	hid_state.ioc_handle = handle;
	if (handle == 0u) {
		return 1u;
	}

	/*
	 * Probe once; failure clears stored handle permanently. KHID_OP_READY reports
	 * this stored availability snapshot.
	 */
	frame.op = KIOC_OP_READY;
	frame.flags = 0u;
	frame.desc = KOS_IPC_DESC_NONE;
	frame.arg0 = 0u;
	frame.arg1 = 0u;
	if (hid_api->call(handle, KIOC_OP_READY, &frame) != 1) {
		hid_state.ioc_handle = 0u;
	}
	return 0u;
}
