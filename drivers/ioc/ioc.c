/*
 * KonaOS IOC command + bulk transport driver implementation (drivers/ioc/).
 * The class surface lives in drivers/include/ioc.h. This file owns the command
 * exchange's state (the busy guard, the rolling sequence, the lane sync flags)
 * and the READY/DONE bulk admission state. The wire work - the exact common
 * packet and its CRC, the send, the reply's capture and validation, every SIO1
 * port access and the timing-critical streaming loops - lives in ioc_io.asm;
 * the endpoint dispatch and init live in ioc_proto.c. Wire discipline
 * (deployed host contract level 08h, never re-negotiated): A5 5A LEN_LO LEN_HI
 * TYPE SEQ STATUS DATA... CRC_HI CRC_LO Both lanes use it. LEN counts TYPE +
 * SEQ + STATUS + DATA (3..29 on the command lane, 4..515 on the bulk lane);
 * the CRC is CRC-16-CCITT (1021h, preset 0, MSB-first, no final XOR) over
 * LEN_LO through the final DATA byte. The deployed pair runs the bulk lane
 * with DATA CRC bypassed on both ends: this driver still consumes the two
 * trailer bytes and never compares them, but marker, header, and admission
 * validation are never bypassed. Lane discipline: - The command-lane receiver
 * boundary is established once by the LINK_SYNC bring-up reply and then left
 * alone: an ordinary command never issues a channel reset or Enter Hunt. - The
 * bulk lane is armed per transfer; Enter Hunt is used only until the first
 * verified bulk packet. A READY reply binds the following bulk packet to its
 * transfer id, direction, length, and TYPE/SEQ. - A write is not complete
 * until a matching CMD_XFER_STATUS DONE record reports the same id and
 * success; until then only that query is accepted, and a failed DONE is never
 * reported as success. - Any bulk-lane failure clears the admission state and
 * marks the link for whole-link recovery: the next command performs the
 * bounded LINK_SYNC sequence before normal traffic. Every wait is bounded and
 * every exit restores the exact entry interrupt state. This source is compiled
 * into the IOC driver image; the state below lives in its DRIVER_IO area. The
 * driver reaches the nucleus only through the driver bootstrap interface.
 */

#include "ioc.h"

#include "hardware.h"

#include "ioc_driver.h"
#include "ioc_proto.h"

/*
 * The read-path phase instrument: everything below is compiled only in a
 * KOS_IOC_PHASES build (the measurement image), and the header's own doc note
 * owns what it does and when the counting runs.
 */
#include "ioc_phases.h"

/*
 * The deployed pair bypasses bulk DATA CRC on both sides. Fail the build if
 * the paired platform headers ever disagree with this driver's mode instead of
 * silently growing a one-sided check.
 */
#if KOS_IOC_BULK_CRC_BYPASS != 1
#error "IOC bulk driver expects the deployed pair's CRC bypass mode"
#endif

/*
 * Command exchange outcomes reported by ioc_io.asm (ioc_io_exchange).
 */
#define IOC_X_OK            0u
#define IOC_X_BAD_FRAME     4u
#define IOC_X_BAD_CRC       5u
#define IOC_X_BAD_SEQ       6u

/*
 * Bulk-lane outcomes reported by ioc_io.asm.
 */
#define IOC_BULK_OK         0u
#define IOC_BULK_TIMEOUT    1u
#define IOC_BULK_BAD_FRAME  3u
#define IOC_BULK_HW_ERROR   4u

/*
 * Foreground admission phase of the bulk lifecycle.
 */
#define IOC_PHASE_IDLE          0u
#define IOC_PHASE_ADMITTED      1u
#define IOC_PHASE_DONE_REQUIRED 2u

/**
 * The command exchange's block (offsets pinned by the comment in ioc_io.asm).
 */
struct ioc_exchange {
	uint8_t type;
	uint8_t status;
	uint8_t length;
	const uint8_t *data;
	struct kioc_frame *reply;
	uint8_t seq;
	uint8_t hunt;
	uint8_t unknown;
};

/**
 * Shared block for the assembly bulk-lane routines (offsets pinned by the
 * comments in ioc_io.asm). A read captures the header bytes; a write has them
 * built here before the lane is entered.
 */
struct ioc_bulk_block {
	uint8_t *buf;      /* payload source/destination           */
	uint16_t len;      /* payload byte count, 1..512           */
	uint8_t hunt;      /* read: 1 = Enter Hunt before the scan */
	uint8_t header[5]; /* LEN_LO LEN_HI TYPE SEQ STATUS        */
};

extern void ioc_io_ctrl_write(uint8_t value);
extern uint8_t ioc_io_exchange(struct ioc_exchange *x);
extern void ioc_io_bulk_init(void);
extern uint8_t ioc_io_bulk_read(struct ioc_bulk_block *io);
extern uint8_t ioc_io_bulk_write(struct ioc_bulk_block *io);
extern uint8_t ioc_io_status_sample(void);
extern uint8_t ioc_io_irq_save_disable(void);
extern void ioc_io_irq_restore(uint8_t token);

/**
 * Permanent transport singleton: busy serializes foreground, rx/bulk sync and
 * recover track lane trust, phase owns READY/DONE admission. Assembly offsets
 * are pinned below; no public wire layout.
 */
struct ioc_state {
	uint8_t busy;        /* foreground bus/serialization guard        */
	uint8_t rx_synced;   /* command-lane character boundary proven    */
	uint8_t bulk_synced; /* bulk-lane character boundary proven       */
	uint8_t seq;         /* rolling transaction sequence              */
	uint8_t phase;       /* IDLE / ADMITTED / DONE_REQUIRED           */
	uint8_t admit_dir;   /* READY direction while admitted            */
	uint8_t admit_id;    /* READY transfer id                         */
	uint16_t admit_len;  /* READY DATA length                         */
	uint8_t admit_tx_type; /* write: command TYPE the MCU armed       */
	uint8_t admit_rx_type; /* read: response TYPE the MCU armed       */
	uint8_t admit_seq;   /* exchange sequence the packet is bound to  */
	uint8_t recover;     /* whole-link recovery required before use   */
	struct ioc_bulk_block bulk;
};

/**
 * Permanent transport singleton: busy serializes foreground, rx/bulk sync and
 * recover track lane trust, phase owns READY/DONE admission. Assembly offsets
 * are pinned below; no public wire layout.
 */
struct ioc_state ioc_state;

/*
 * ioc_io_run_read (ioc_io.asm) reads these fields by offset.
 */
extern uint8_t ioc_io_run_read(struct ioc_state *state);
#if defined(__SDCC)
_Static_assert(__builtin_offsetof(struct ioc_state, bulk_synced) == 2,
	       "ioc_io.asm IOC_ST_BULK_SYNCED");
_Static_assert(__builtin_offsetof(struct ioc_state, admit_rx_type) == 10,
	       "ioc_io.asm IOC_ST_RX_TYPE");
_Static_assert(__builtin_offsetof(struct ioc_state, admit_seq) == 11,
	       "ioc_io.asm IOC_ST_ADMIT_SEQ");
_Static_assert(__builtin_offsetof(struct ioc_state, phase) == 4 &&
	       __builtin_offsetof(struct ioc_state, recover) == 12 &&
	       IOC_PHASE_IDLE == 0u,
	       "ioc_io.asm IOC_ST_PHASE/IOC_ST_RECOVER");
_Static_assert(__builtin_offsetof(struct ioc_state, bulk) == 13,
	       "ioc_io.asm IOC_ST_BULK");
_Static_assert(__builtin_offsetof(struct ioc_bulk_block, len) == 2 &&
	       __builtin_offsetof(struct ioc_bulk_block, hunt) == 4 &&
	       __builtin_offsetof(struct ioc_bulk_block, header) == 5,
	       "ioc_io.asm IOC_ST_LEN/HUNT/HEADER");
_Static_assert(KIOC_BULK_MAX == 512u && IOC_BULK_BAD_FRAME == 3u,
	       "ioc_io.asm IOC_RUN_PACKET/IOC_RUN_BAD_FRAME");
#endif /* __SDCC */

#if KOS_IOC_PHASES
/**
 * Optional IOC-owned read-path stamp table published by address to peer
 * driver; next command/read overwrites it, valid mask controls elapsed
 * entries.
 */
struct kfile_phases ioc_phases;

/**
 * Optional measurement marks ADMIT/FIRST/LAST valid only after bulk header
 * validation. Raw inline counter pairs may still be torn; consumer checks
 * parity. Shared current-read table is serialized; no new counter reads,
 * mapping changes or error result.
 */
static void ioc_phases_bulk_done(void)
{
	ioc_phases.valid |= (uint16_t)((1u << KFILE_PHASE_ADMIT) |
				       (1u << KFILE_PHASE_FIRST) |
				       (1u << KFILE_PHASE_LAST));
}
#endif

/**
 * Serialized command-exchange scratch shared with ioc_io.asm. Borrowed
 * request/reply pointers live only through exchange; next command overwrites
 * it.
 */
static struct ioc_exchange ioc_x;


/**
 * Is `type` a request class the pinned firmware can use to arm the bulk lane?
 * READY has no independent tag on the wire, and immutable successful non-bulk
 * replies are also eight bytes long (an HID fetch whose `queued`/`dropped`
 * header looks like id/direction/length, or a PROFILE bulk-tx page). Without
 * this gate an ordinary success would strand the phase as ADMITTED and reject
 * real commands as busy.
 *
 * Implementation walkthrough:
 * 1. Recognize only deployed bulk-arming command classes before interpreting
 * READY shape.
 * 2. Ordinary replies never acquire bulk admission merely by matching
 * eight-byte payload shape.
 */
static uint8_t ioc_bulk_arming_request(uint8_t type)
{
	/*
	 * Phase 1 — Recognize only deployed bulk-arming command classes before
	 * interpreting READY shape.
	 */
	switch (type) {
	case IOC_CMD_BULK_TEST:
	case IOC_CMD_SD_READ_BULK:
	case IOC_CMD_SD_WRITE_BULK:
	case IOC_CMD_SD_READ_REC:
	case IOC_CMD_SD_WRITE_REC:
	case IOC_CMD_SD_READ_BLOCK:
	case IOC_CMD_FS_READ:
	case IOC_CMD_FS_WRITE:
	case IOC_CMD_FS2_READ:
	case IOC_CMD_FS2_WRITE:
	case IOC_CMD_FS2_READ_RUN:
		return 1u;
	/*
	 * Phase 2 — Ordinary replies never acquire bulk admission merely by matching
	 * eight-byte payload shape.
	 */
	default:
		return 0u;
	}
}

/**
 * For validated command reply/type/sequence, require nonzero id, known
 * direction and 1..512 length (READ_RUN permits larger bounded run). Return 0
 * without state mutation on bad shape; otherwise publish
 * phase/id/direction/length/sequence and TX/RX type, return 1. Nonnull
 * borrowed request/reply/state; no I/O or ownership allocation.
 *
 * Implementation walkthrough:
 * 1. Validate transfer shape and run-versus-packet capacity before modifying
 * phase.
 * 2. Commit transfer id/direction/length/sequence and bind transmitted class.
 */
static uint8_t ioc_ready_admit(struct ioc_state *state,
			       const struct ioc_request *request,
			       const struct kioc_frame *reply)
{
	uint8_t id = reply->data[IOC_OFF_READY_XFER_ID];
	uint8_t dir = reply->data[IOC_OFF_READY_DIRECTION];
	uint16_t len = (uint16_t)reply->data[IOC_OFF_READY_LEN_LO] |
		       ((uint16_t)reply->data[IOC_OFF_READY_LEN_HI] << 8);

	/*
	 * Nonzero transfer id, known direction, 1..512 bytes (a run: up to
	 * KIOC_RUN_MAX, in 512-byte packets). Anything else is an ordinary successful
	 * reply that happens to be 8 bytes long.
	 */
	/*
	 * Phase 1 — Validate transfer shape and run-versus-packet capacity before
	 * modifying phase.
	 */
	if (id == 0u || dir > IOC_BULK_DIR_Z80_TO_MCU || len == 0u ||
	    len > ((request->type == IOC_CMD_FS2_READ_RUN) ? KIOC_RUN_MAX
							  : KIOC_BULK_MAX)) {
		return 0u;
	}

	/*
	 * Phase 2 — Commit transfer id/direction/length/sequence and bind transmitted
	 * class.
	 */
	state->phase = IOC_PHASE_ADMITTED;
	state->admit_id = id;
	state->admit_dir = dir;
	state->admit_len = len;
	state->admit_seq = state->seq;
	if (dir == IOC_BULK_DIR_Z80_TO_MCU) {
		/*
		 * The MCU armed its receiver with the request class.
		 */
		state->admit_tx_type = request->type;
	} else {
		/*
		 * The MCU sends the response class it armed with.
		 */
		state->admit_rx_type = reply->type;
	}
	return 1u;
}

/**
 * Perform one serialized command exchange on nonnull state/request/reply, with
 * caller-established recovery policy. Reject excessive payload or incompatible
 * busy/ADMITTED/DONE_REQUIRED phase with EINVAL/EBUSY before I/O. Hold busy
 * through rolling-sequence wire exchange, clear it on return; mark recover for
 * framing/CRC/sequence/timeout failures. KIOC_OK means transport verified, not
 * controller status 0. Matching DONE additionally verifies id/status; exact
 * arming-class READY shape may publish admission. Shared exchange
 * scratch/borrowed DATA survive call.
 *
 * Implementation walkthrough:
 * 1. Reject malformed or incompatible phase before marking foreground busy.
 * 2. Acquire transport guard and build rolling-sequence exchange state.
 * 3. Execute bounded wire exchange, release busy and mark recovery on
 * transport failure.
 * 4. Commit verified command boundary before handling matching DONE or exact
 * READY admission.
 */
static int ioc_command_inner(struct ioc_state *state,
			     const struct ioc_request *request,
			     struct kioc_frame *reply)
{
	uint8_t result;

	/*
	 * Phase 1 — Reject malformed or incompatible phase before marking foreground
	 * busy.
	 */
	if (request->length > KIOC_MAX_DATA) {
		return KIOC_EINVAL;
	}
	if (state->busy != 0u) {
		return KIOC_EBUSY;
	}
	/*
	 * A READY admits exactly one bulk phase; no command may displace it. A write
	 * awaiting its DONE record accepts only that query.
	 */
	if (state->phase == IOC_PHASE_ADMITTED) {
		return KIOC_EBUSY;
	}
	if (state->phase == IOC_PHASE_DONE_REQUIRED &&
	    request->type != IOC_CMD_XFER_STATUS) {
		return KIOC_EBUSY;
	}
	/*
	 * Phase 2 — Acquire transport guard and build rolling-sequence exchange
	 * state.
	 */
	state->busy = 1u;

	/*
	 * Rolling sequence: the transport owns it; zero is not special.
	 */
	state->seq = (uint8_t)(state->seq + 1u);
#if KOS_IOC_PHASES
	/*
	 * Stamped before the exchange, which builds the request, waits for the ready
	 * line and sends it masked: the pre-mask stamp stays outside the window that
	 * loses ticks.
	 */
	ioc_phases_stamp(&ioc_phases, KFILE_PHASE_SENT);
#endif

	/*
	 * The whole wire exchange is ioc_io_exchange: build, COMMAND_READY, the
	 * masked send, the reply and its validation (length, CRC, sequence, type
	 * binding), delivered into `reply`.
	 */
	ioc_x.type = request->type;
	ioc_x.status = request->status;
	ioc_x.length = request->length;
	ioc_x.data = request->data;
	ioc_x.reply = reply;
	ioc_x.seq = state->seq;
	ioc_x.hunt = (state->rx_synced == 0u) ? 1u : 0u;
	ioc_x.unknown = IOC_RSP_UNKNOWN_CMD;
	/*
	 * Phase 3 — Execute bounded wire exchange, release busy and mark recovery on
	 * transport failure.
	 */
	result = ioc_io_exchange(&ioc_x);
	state->busy = 0u;
	if (result != IOC_X_OK) {
		state->recover = 1u;
	}
	if (result == IOC_X_BAD_FRAME) {
		return KIOC_EBADFRAME;
	}
	if (result == IOC_X_BAD_CRC) {
		return KIOC_EBADCRC;
	}
	if (result == IOC_X_BAD_SEQ) {
		return KIOC_EBADSEQ;
	}
	if (result != IOC_X_OK) {
		return KIOC_ETIMEDOUT;
	}

#if KOS_IOC_PHASES
	/*
	 * The reply is received and validated (length, CRC, sequence and type): the
	 * last step the instrument stamps on this lane.
	 */
	ioc_phases_stamp(&ioc_phases, KFILE_PHASE_REPLY);
#endif

	/*
	 * A CRC-verified reply is the proof that the persistent character boundary is
	 * established: no Enter Hunt from here on.
	 */
	/*
	 * Phase 4 — Commit verified command boundary before handling matching DONE or
	 * exact READY admission.
	 */
	state->rx_synced = 1u;

	/*
	 * DONE interlock: a completed write is complete only when the matching DONE
	 * record reports the same transfer id and success. A mismatch is an
	 * error/recovery state and never success.
	 */
	if (state->phase == IOC_PHASE_DONE_REQUIRED) {
		state->phase = IOC_PHASE_IDLE;
		if (reply->type != IOC_RSP_XFER_STATUS ||
		    reply->length < IOC_DONE_MIN_DATA) {
			state->recover = 1u;
			return KIOC_EBADFRAME;
		}
		if (reply->data[IOC_OFF_DONE_XFER_ID] != state->admit_id) {
			state->recover = 1u;
			return KIOC_EBADFRAME;
		}
		if (reply->data[IOC_OFF_DONE_STATUS] != IOC_STATUS_OK) {
			state->recover = 1u;
			return KIOC_EIO;
		}
		return KIOC_OK;
	}

	/*
	 * Exact READY shape from a request class that can arm the bulk lane? Then the
	 * bulk phase is admitted. The class gate is what keeps every ordinary
	 * eight-byte success (HID fetch, PROFILE page) from ever changing the bulk
	 * phase.
	 */
	if (ioc_bulk_arming_request(request->type) != 0u &&
	    reply->status == 0u && reply->length == IOC_READY_PAYLOAD_LEN) {
		(void)ioc_ready_admit(state, request, reply);
	}
	return KIOC_OK;
}

/**
 * Validate state/request/reply pointers, payload length and busy before
 * bounded whole-link recovery when recover set, then call inner exchange.
 * Return KIOC_* transport status; reply controller status is separate. Shared
 * exchange/state require serialized use; malformed input causes no I/O.
 */
int ioc_command(void *vstate, const struct ioc_request *request,
		struct kioc_frame *reply)
{
	struct ioc_state *state = (struct ioc_state *)vstate;

	if (state == (struct ioc_state *)0 ||
	    request == (const struct ioc_request *)0 ||
	    reply == (struct kioc_frame *)0) {
		return KIOC_EINVAL;
	}
	if (request->length > KIOC_MAX_DATA) {
		return KIOC_EINVAL;
	}
	if (state->busy != 0u) {
		return KIOC_EBUSY;
	}

	/*
	 * A failed bulk phase leaves the bulk lane untrusted; the next operation
	 * re-establishes both lanes together before any normal traffic. Malformed
	 * arguments never trigger I/O.
	 */
	if (state->recover != 0u) {
		if (ioc_link_bringup() != KIOC_OK) {
			return KIOC_ETIMEDOUT;
		}
	}
	return ioc_command_inner(state, request, reply);
}

/**
 * Require nonnull state/dst,1..KIOC_RUN_MAX exact admitted MCU-to-Z80 length
 * and idle busy guard. Receive run before validating each packet binding, then
 * clear busy/phase. Return KIOC_OK or EINVAL/EBUSY/ETIMEDOUT/EIO/EBADFRAME;
 * failures may already fill destination and mark recover. Caller owns full
 * writable range; no atomic-output guarantee.
 *
 * Implementation walkthrough:
 * 1. Validate memory and exact admitted direction/length before touching lane.
 * 2. Hold foreground guard while receiving and validating packets; partial RAM
 * is possible.
 * 3. Clear admission then classify failure/recovery or publish measurement
 * validity.
 */
int ioc_bulk_read(void *vstate, void *dst, uint16_t length)
{
	struct ioc_state *state = (struct ioc_state *)vstate;
	uint8_t result;

	/*
	 * Phase 1 — Validate memory and exact admitted direction/length before
	 * touching lane.
	 */
	if (state == (struct ioc_state *)0 || dst == (void *)0) {
		return KIOC_EINVAL;
	}
	if (length == 0u || length > KIOC_RUN_MAX) {
		return KIOC_EINVAL;
	}
	if (state->busy != 0u) {
		return KIOC_EBUSY;
	}
	/*
	 * Invalid sequencing fails before any lane I/O: a bulk phase must have been
	 * admitted by a READY, with the same direction and the exact length (only a
	 * run's READY admits more than one packet).
	 */
	if (state->phase != IOC_PHASE_ADMITTED ||
	    state->admit_dir != IOC_BULK_DIR_MCU_TO_Z80 ||
	    state->admit_len != length) {
		return KIOC_EBUSY;
	}
	/*
	 * Phase 2 — Hold foreground guard while receiving and validating packets;
	 * partial RAM is possible.
	 */
	state->busy = 1u;

	/*
	 * The packets, each header validated against the READY after its stream is
	 * safely in RAM (ioc_io_run_read).
	 */
	state->bulk.buf = (uint8_t *)dst;
	state->bulk.len = length;
	result = ioc_io_run_read(state);

	/*
	 * Phase 3 — Clear admission then classify failure/recovery or publish
	 * measurement validity.
	 */
	state->busy = 0u;
	state->phase = IOC_PHASE_IDLE;

	if (result != IOC_BULK_OK) {
		state->recover = 1u;
		if (result == IOC_BULK_TIMEOUT) {
			return KIOC_ETIMEDOUT;
		}
		if (result == IOC_BULK_HW_ERROR) {
			return KIOC_EIO;
		}
		return KIOC_EBADFRAME;
	}
#if KOS_IOC_PHASES
	ioc_phases_bulk_done();
#endif
	return KIOC_OK;
}

/**
 * Require nonnull state/src,1..512 exact admitted Z80-to-MCU length and not
 * busy. Build READY-bound header before masked stream, clear busy/phase
 * afterward. Failure marks recovery; success returns KIOC_OK and sets
 * DONE_REQUIRED, not persistent-storage acknowledgment. Only matching
 * XFER_STATUS DONE establishes completion.
 *
 * Implementation walkthrough:
 * 1. Validate source and exact admitted write before acquiring guard.
 * 2. Build full bound header before timing-sensitive streaming.
 * 3. Stream and release busy/old admission; failures require whole-link
 * recovery.
 * 4. Successful bytes only enter DONE_REQUIRED; matching status query still
 * owns completion.
 */
int ioc_bulk_write(void *vstate, const void *src, uint16_t length)
{
	struct ioc_state *state = (struct ioc_state *)vstate;
	struct ioc_bulk_block *bulk;
	uint16_t wire_len;
	uint8_t result;

	/*
	 * Phase 1 — Validate source and exact admitted write before acquiring guard.
	 */
	if (state == (struct ioc_state *)0 || src == (const void *)0) {
		return KIOC_EINVAL;
	}
	if (length == 0u || length > KIOC_BULK_MAX) {
		return KIOC_EINVAL;
	}
	if (state->busy != 0u) {
		return KIOC_EBUSY;
	}
	if (state->phase != IOC_PHASE_ADMITTED ||
	    state->admit_dir != IOC_BULK_DIR_Z80_TO_MCU ||
	    state->admit_len != length) {
		return KIOC_EBUSY;
	}
	/*
	 * Phase 2 — Build full bound header before timing-sensitive streaming.
	 */
	state->busy = 1u;

	/*
	 * The header is built before the lane is entered: the OUTI-shaped stream
	 * cannot afford arithmetic between bytes, and the packet is bound to the
	 * READY's TYPE and sequence.
	 */
	bulk = &state->bulk;
	bulk->buf = (uint8_t *)src;
	bulk->len = length;
	bulk->hunt = 0u;
	wire_len = (uint16_t)(length + KOS_IOC_PACKET_FIXED_LEN);
	bulk->header[0] = (uint8_t)wire_len;
	bulk->header[1] = (uint8_t)(wire_len >> 8);
	bulk->header[2] = state->admit_tx_type;
	bulk->header[3] = state->admit_seq;
	bulk->header[4] = 0u;

	/*
	 * Phase 3 — Stream and release busy/old admission; failures require
	 * whole-link recovery.
	 */
	result = ioc_io_bulk_write(bulk);

	state->busy = 0u;
	state->phase = IOC_PHASE_IDLE;

	if (result != IOC_BULK_OK) {
		state->recover = 1u;
		if (result == IOC_BULK_TIMEOUT) {
			return KIOC_ETIMEDOUT;
		}
		return KIOC_EIO;
	}

	/*
	 * The lane carried the bytes, but bytes reaching the controller is not proof
	 * they were stored: only the matching DONE record can report the write
	 * complete, and until it arrives only the DONE query is accepted.
	 */
	/*
	 * Phase 4 — Successful bytes only enter DONE_REQUIRED; matching status query
	 * still owns completion.
	 */
	state->phase = IOC_PHASE_DONE_REQUIRED;
	return KIOC_OK;
}

/**
 * Return admitted length only for MCU-to-Z80 phase, otherwise 0. state must be
 * nonnull; no null validation or state mutation.
 */
uint16_t ioc_admitted_read(void *vstate)
{
	struct ioc_state *state = (struct ioc_state *)vstate;

	if (state->phase != IOC_PHASE_ADMITTED ||
	    state->admit_dir != IOC_BULK_DIR_MCU_TO_Z80) {
		return 0u;
	}
	return state->admit_len;
}

/**
 * Sample semantic HID pending bit only for nonnull nonbusy state; otherwise 0.
 * No raw status details escape transport and no input is consumed.
 */
uint16_t ioc_status(void *vstate)
{
	struct ioc_state *state = (struct ioc_state *)vstate;

	/*
	 * Sampling the doorbell while the lane is mid-transaction would report a
	 * level the current exchange owns; the guard makes it "no pending input"
	 * instead.
	 */
	if (state == (struct ioc_state *)0 || state->busy != 0u) {
		return 0u;
	}
	if (ioc_io_status_sample() == 0u) {
		return 0u;
	}
	return KIOC_STATUS_HID_PENDING;
}

/**
 * Bounded LINK_SYNC recovery for singleton ioc_state. Reset both lane sync
 * flags, admission and recover before each attempt, then inner exchange;
 * accept only expected successful sync reply. Return KIOC_OK or ETIMEDOUT and
 * leave recover set on exhaustion. Shared request/reply are local; no IRQ
 * claim or channel-reset initialization.
 *
 * Implementation walkthrough:
 * 1. Construct descriptor-less LINK_SYNC recovery request.
 * 2. For each bounded attempt invalidate both lane boundaries before exchange.
 * 3. Accept only verified matching reply, otherwise leave recovery required.
 */
int ioc_link_bringup(void)
{
	struct ioc_request request;
	struct kioc_frame reply;
	uint8_t tries = KOS_IOC_LINK_BRINGUP_TRIES;
	int result;

	/*
	 * Phase 1 — Construct descriptor-less LINK_SYNC recovery request.
	 */
	request.type = KOS_IOC_CMD_LINK_SYNC;
	request.status = 0u;
	request.length = 0u;
	request.data = (const uint8_t *)0;

	/*
	 * Phase 2 — For each bounded attempt invalidate both lane boundaries before
	 * exchange.
	 */
	while (tries != 0u) {
		--tries;
		/*
		 * Re-arm BOTH lanes for every attempt: the MCU's LINK_SYNC handler
		 * resynchronises command and bulk together, so the two ends must agree on
		 * which boundaries are valid. A reply the host never completed must not
		 * leave us believing otherwise.
		 */
		ioc_state.rx_synced = 0u;
		ioc_state.bulk_synced = 0u;
		ioc_state.phase = IOC_PHASE_IDLE;
		ioc_state.recover = 0u;
		/*
		 * The recovery exchange itself must bypass the recovery gate: call the inner
		 * exchange, not ioc_command().
		 */
		result = ioc_command_inner(&ioc_state, &request, &reply);
		/*
		 * Phase 3 — Accept only verified matching reply, otherwise leave recovery
		 * required.
		 */
		if (result == KIOC_OK &&
		    reply.type == KOS_IOC_RSP_LINK_SYNC) {
			return KIOC_OK;
		}
	}
	ioc_state.rx_synced = 0u;
	ioc_state.bulk_synced = 0u;
	ioc_state.phase = IOC_PHASE_IDLE;
	ioc_state.recover = 1u;
	return KIOC_ETIMEDOUT;
}
