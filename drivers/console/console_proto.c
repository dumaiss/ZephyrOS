/*
 * KonaOS CONSOLE drivers. One source, two build-selected CONSOLE
 * implementations: console-v9958-hid input HID, output VIDEO (the production
 * build) console-serial input and output SERIAL (-DKOS_CONSOLE_SERIAL=1) The
 * host packer selects the implementation by packing the matching manifest
 * (drivers/console/console-v9958-hid.json or console-serial.json) into the
 * store and by resolving that manifest's required dependencies (the order
 * below). There is no runtime probing and no fallback: the driver forwards
 * each console operation to the endpoint its build selected, and a missing
 * required number fails its init (the loader then fails the boot on the early
 * console, 5.3). The production console also owns a serial rescue path: three
 * 1Bh bytes from the serial line toggle input ownership between HID and SERIAL
 * and arm a tee that mirrors WRITE and PUTC to SERIAL (VIDEO first). The
 * rescue state is three bytes in the driver I/O area, read and written only by
 * the dispatch paths. Every operation is one forwarded call: the caller's
 * descriptor travels down the chain (4.9), so a WRITE moves the whole transfer
 * through the console and its output driver without a staging copy here; the
 * tee is two such calls. The console owns no buffer beyond the one-byte serial
 * staging byte, and no IRQ.
 */

#include "kos/errno.h"
#include "driver.h"
#include "kos/protocol.h"
#include "kos/console_render.h"

/*
 * Manifest dependency order, one entry per build.
 */
#if defined(KOS_CONSOLE_SERIAL)
/*
 * console-serial.json: the SERIAL driver serves both directions.
 */
#define CONSOLE_IN_DEP    0u
#define CONSOLE_OUT_DEP   0u
#define CONSOLE_IN_READ   KSIO_OP_READ
#define CONSOLE_IN_GETC   KSIO_OP_GETC
#define CONSOLE_IN_POLL   KSIO_OP_POLL
#define CONSOLE_OUT_WRITE KSIO_OP_WRITE
#define CONSOLE_OUT_PUTC  KSIO_OP_PUTC
/*
 * The grid the serial console's programs draw: the V9958 console's, so a
 * program looks the same on either.
 */
#define CONSOLE_SERIAL_COLS 85u
#define CONSOLE_SERIAL_ROWS 26u
#else
/*
 * console-v9958-hid.json: HID input, VIDEO output, SERIAL as the rescue path
 * (dependency position 2).
 */
#define CONSOLE_IN_DEP       0u
#define CONSOLE_OUT_DEP      1u
#define CONSOLE_SERIAL_DEP   2u
#define CONSOLE_IN_READ      KHID_OP_READ_TEXT
#define CONSOLE_IN_GETC      KHID_OP_GETC
#define CONSOLE_IN_POLL      KHID_OP_POLL
#define CONSOLE_OUT_WRITE    KVIDEO_OP_WRITE
#define CONSOLE_OUT_PUTC     KVIDEO_OP_PUTC
#define CONSOLE_OUT_RENDER   KVIDEO_OP_RENDER
#define CONSOLE_SERIAL_GETC  KSIO_OP_GETC
#define CONSOLE_SERIAL_WRITE KSIO_OP_WRITE
#define CONSOLE_SERIAL_PUTC  KSIO_OP_PUTC
#endif

/**
 * Driver-owned borrowed fixed bootstrap API pointer, initialized before
 * dispatch/IRQ use and retained for image lifetime.
 */
static const struct driver_api *console_api;
/**
 * Driver-owned copied dependency endpoint number from manifest order;0 is
 * unavailable and init validates required entries.
 */
static uint8_t console_in;
/**
 * Driver-owned copied dependency endpoint number from manifest order;0 is
 * unavailable and init validates required entries.
 */
static uint8_t console_out;
#if !defined(KOS_CONSOLE_SERIAL)
/**
 * Driver-owned copied dependency endpoint number from manifest order;0 is
 * unavailable and init validates required entries.
 */
static uint8_t console_serial;

/**
 * Permanent serialized rescue state: HID/SERIAL input owner, tee flag and
 * consecutive ESC count. Reset retains ownership/tee; init relies on driver
 * BSS zeroing.
 */
struct console_rescue {
	uint8_t input_owner; /* 0: HID owns input; 1: SERIAL owns it */
	uint8_t tee_armed;   /* WRITE and PUTC are mirrored to SERIAL */
	uint8_t esc_count;   /* consecutive 1Bh bytes seen on SERIAL */
};
/**
 * Permanent serialized rescue state: HID/SERIAL input owner, tee flag and
 * consecutive ESC count. Reset retains ownership/tee; init relies on driver
 * BSS zeroing.
 */
static struct console_rescue console_rescue;

/**
 * The one-byte serial staging buffer: the drain holds the input byte a call
 * serves here, and READ copies it out of here.
 */
static uint8_t console_serial_byte;
/**
 * Validity flag for one held serial byte; READ clears before copy_out so
 * failure loses the byte. Reset discards held input.
 */
static uint8_t console_serial_ready;

#define CONSOLE_ESC         0x1Bu
#define CONSOLE_ESC_TRIGGER 3u
#endif

/*
 * Input already dequeued from the controller sits in the input driver's local
 * ring. The reset drains it so nothing typed for the program that is going
 * away is read by the program that starts; the bound covers the controller's
 * own queue plus the ring, and the first empty answer ends the drain earlier.
 */
#define CONSOLE_RESET_DRAIN 160u

/**
 * Drain selected input with at most 160 GETC calls until first negative
 * status. Discard bytes without descriptor; driver owns local frame. No
 * failure is propagated and no infinite input stream blocks reset.
 */
static void console_flush_input(void)
{
	struct kos_ipc_frame frame;
	uint16_t guard = CONSOLE_RESET_DRAIN;

	if (console_in == 0u) {
		return;
	}
	frame.flags = 0u;
	frame.desc = KOS_IPC_DESC_NONE;
	frame.arg0 = 0u;
	frame.arg1 = 0u;
	do {
		frame.op = CONSOLE_IN_GETC;
		if (console_api->call(console_in, CONSOLE_IN_GETC,
				      &frame) < 0) {
			break;
		}
	} while (--guard != 0u);
}

/**
 * Copy borrowed frame to local inner, set op and synchronously call handle.
 * Return ENODEV for handle 0 or provider status. Reply mutations stay in
 * inner; original frame is unchanged and descriptors remain ancestor-owned.
 */
static int16_t console_forward(uint8_t handle, uint8_t op,
			       const struct kos_ipc_frame *frame)
{
	struct kos_ipc_frame inner = *frame;

	if (handle == 0u) {
		return (int16_t)-KOS_ENODEV;
	}
	inner.op = op;
	return console_api->call(handle, op, &inner);
}

#if !defined(KOS_CONSOLE_SERIAL)
/**
 * Drain SERIAL through copied GETC frames until error, a held byte or end of
 * input; no explicit loop bound. Track consecutive ESC: third toggles input
 * owner/arms tee and is consumed; partial ESC bytes are data while SERIAL owns
 * input. drop discards input while continuing gesture recognition. Existing
 * held byte prevents scanning; non-ESC while HID owns input discarded. No
 * result or caller frame mutation.
 *
 * Implementation walkthrough:
 * 1. Skip absent/held input before reading serial peer.
 * 2. Consume until error/held byte while tracking three-ESC ownership gesture;
 * no explicit bound.
 * 3. Publish one retained byte only for SERIAL owner and nondrop path.
 */
static void console_scan_serial(const struct kos_ipc_frame *frame,
				uint8_t drop)
{
	int16_t byte;

	/*
	 * Phase 1 — Skip absent/held input before reading serial peer.
	 */
	if (console_serial == 0u || console_serial_ready != 0u) {
		return;
	}
	/*
	 * Phase 2 — Consume until error/held byte while tracking three-ESC ownership
	 * gesture; no explicit bound.
	 */
	for (;;) {
		byte = console_forward(console_serial, CONSOLE_SERIAL_GETC,
				       frame);
		if (byte < 0) {
			break;
		}
		if ((uint8_t)byte == CONSOLE_ESC) {
			++console_rescue.esc_count;
			if (console_rescue.esc_count >=
			    CONSOLE_ESC_TRIGGER) {
				/*
				 * The third ESC: toggle input ownership and arm the tee. Arming on
				 * takeover rescues a dark screen in one gesture.
				 */
				console_rescue.esc_count = 0u;
				console_rescue.input_owner ^= 1u;
				console_rescue.tee_armed = 1u;
				continue;
			}
			/*
			 * The partial match's ESC is input, not the gesture.
			 */
		} else {
			/*
			 * Any other byte breaks a partial match.
			 */
			console_rescue.esc_count = 0u;
		}
		/*
		 * Phase 3 — Publish one retained byte only for SERIAL owner and nondrop
		 * path.
		 */
		if (drop == 0u && console_rescue.input_owner != 0u) {
			console_serial_byte = (uint8_t)byte;
			console_serial_ready = 1u;
			break;
		}
	}
}

/**
 * Drain serial rescue scan first, then route HID or serve held SERIAL byte.
 * GETC EAGAIN when absent; READ 0 absent/zero request,1 copied, EINVAL on
 * failed copy. READ clears ready before copy_out so held byte is lost on
 * failure. POLL reports held byte; scan has no explicit iteration bound.
 */
static int16_t console_input_op(struct kos_ipc_frame *frame, uint8_t hid_op)
{
	console_scan_serial(frame, 0u);
	if (console_rescue.input_owner == 0u) {
		return console_forward(console_in, hid_op, frame);
	}
	switch (hid_op) {
	case KHID_OP_GETC:
		if (console_serial_ready == 0u) {
			return (int16_t)-KOS_EAGAIN;
		}
		console_serial_ready = 0u;
		return (int16_t)console_serial_byte;
	case KHID_OP_READ_TEXT:
		if (console_serial_ready == 0u || frame->arg1 == 0u) {
			return 0;
		}
		console_serial_ready = 0u;
		/*
		 * One byte per call: the byte is inspected for the gesture before delivery,
		 * through the one-byte DRIVER_IO staging buffer.
		 */
		if (console_api->copy_out(frame->desc, frame->arg0,
					  (uint16_t)&console_serial_byte,
					  1u) < 0) {
			return (int16_t)-KOS_EINVAL;
		}
		return 1;
	default:
		return (int16_t)console_serial_ready;
	}
}

#endif

/**
 * Fill serial-build grid/attribute payload and return 0, or call VIDEO
 * directly on caller frame and restore CONSOLE op afterward. Production tee
 * withdraws RENDER bit even when provider status negative. Return VIDEO status
 * unchanged; frame must be writable/visible, no descriptor allocation.
 */
static int16_t console_info(struct kos_ipc_frame *frame)
{
#if defined(KOS_CONSOLE_SERIAL)
	uint8_t *info = frame->payload;
	uint8_t left = KCONSOLE_INFO_SIZE - 3u;

	*info++ = CONSOLE_SERIAL_COLS;
	*info++ = CONSOLE_SERIAL_ROWS;
	*info++ = KCONSOLE_ATTR_REVERSE;
	do {
		*info++ = 0u;
	} while (--left != 0u);
	return 0;
#else
	int16_t result = console_api->call(console_out, KVIDEO_OP_INFO, frame);

	frame->op = KCONSOLE_OP_INFO;
	if (console_rescue.tee_armed != 0u) {
		frame->payload[3] &= (uint8_t)~KCONSOLE_INFO_RENDER;
	}
	return result;
#endif
}

/**
 * Serve borrowed visible CONSOLE frame after init. Route build-selected peers;
 * production rescue toggles input/tee, VIDEO result wins over ignored SERIAL
 * tee errors. RESET drains input but retains rescue ownership/tee. INFO may
 * mutate payload; serial/tee RENDER returns ENOTSUP; unknown op EINVAL. No
 * IRQ, frame ownership or descriptor capture.
 *
 * Implementation walkthrough:
 * 1. Select build protocol; each branch returns its provider result.
 * 2. Drain queued input before output reset, retaining rescue ownership/tee.
 * 3. Answer capabilities and refuse render when output cannot reach both
 * screens.
 */
int16_t console_driver_dispatch(struct kos_ipc_frame *frame)
{
	/*
	 * Phase 1 — Select build protocol; each branch returns its provider result.
	 */
	switch (frame->op) {
	case KCONSOLE_OP_WRITE:
#if !defined(KOS_CONSOLE_SERIAL)
		if (console_rescue.tee_armed != 0u) {
			int16_t result;

			/*
			 * VIDEO first; a SERIAL failure does not fail the call.
			 */
			result = console_forward(console_out,
						 CONSOLE_OUT_WRITE, frame);
			(void)console_forward(console_serial,
					      CONSOLE_SERIAL_WRITE, frame);
			return result;
		}
#endif
		return console_forward(console_out, CONSOLE_OUT_WRITE, frame);
	case KCONSOLE_OP_READ:
#if !defined(KOS_CONSOLE_SERIAL)
		return console_input_op(frame, KHID_OP_READ_TEXT);
#else
		return console_forward(console_in, CONSOLE_IN_READ, frame);
#endif
	case KCONSOLE_OP_GETC:
#if !defined(KOS_CONSOLE_SERIAL)
		return console_input_op(frame, KHID_OP_GETC);
#else
		return console_forward(console_in, CONSOLE_IN_GETC, frame);
#endif
	case KCONSOLE_OP_POLL:
#if !defined(KOS_CONSOLE_SERIAL)
		return console_input_op(frame, KHID_OP_POLL);
#else
		return console_forward(console_in, CONSOLE_IN_POLL, frame);
#endif
	case KCONSOLE_OP_PUTC:
#if !defined(KOS_CONSOLE_SERIAL)
		if (console_rescue.tee_armed != 0u) {
			int16_t result;

			result = console_forward(console_out,
						 CONSOLE_OUT_PUTC, frame);
			(void)console_forward(console_serial,
					      CONSOLE_SERIAL_PUTC, frame);
			return result;
		}
#endif
		return console_forward(console_out, CONSOLE_OUT_PUTC, frame);
	/*
	 * Phase 2 — Drain queued input before output reset, retaining rescue
	 * ownership/tee.
	 */
	case KCONSOLE_OP_RESET:
		/*
		 * Input the program that is going away never read must not reach the program
		 * that starts.
		 */
#if !defined(KOS_CONSOLE_SERIAL)
		/*
		 * The serial queue and the held byte are drained too, with the gesture still
		 * detected on the way. While SERIAL owns input the HID queue is left alone:
		 * keyboard bytes typed meanwhile are delivered once ownership returns. The
		 * ownership and the tee survive the reset, so the rescue persists across the
		 * launcher's reset before every boot program.
		 */
		console_serial_ready = 0u;
		console_scan_serial(frame, 1u);
		if (console_rescue.input_owner == 0u) {
			console_flush_input();
		}
		return console_forward(console_out, KVIDEO_OP_RESET, frame);
#else
		console_flush_input();
		/*
		 * This build has no video dependency and keeps no terminal state of its own:
		 * the attributes, the escape parser and the cursor belong to the video
		 * driver, which is not here.
		 */
		return 0;
#endif
	/*
	 * Phase 3 — Answer capabilities and refuse render when output cannot reach
	 * both screens.
	 */
	case KCONSOLE_OP_INFO:
		return console_info(frame);
	case KCONSOLE_OP_RENDER:
#if defined(KOS_CONSOLE_SERIAL)
		return (int16_t)-KOS_ENOTSUP;
#else
		/*
		 * While the tee is armed, refuse the render stream: a client that falls back
		 * to ANSI text reaches both screens, and one that renders reaches the V9958
		 * only.
		 */
		if (console_rescue.tee_armed != 0u) {
			return (int16_t)-KOS_ENOTSUP;
		}
		return console_forward(console_out, CONSOLE_OUT_RENDER, frame);
#endif
	default:
		return (int16_t)-KOS_EINVAL;
	}
}

/**
 * Borrow API and copy manifest dependency bytes into permanent console state;
 * nonnull boot/deps required. Return 1 if any build-required endpoint is 0,
 * else 0. No runtime discovery/fallback or resource rollback.
 */
uint8_t console_driver_init(const struct driver_boot *boot)
{
	console_api = boot->api;
	console_in = boot->deps[CONSOLE_IN_DEP];
	console_out = boot->deps[CONSOLE_OUT_DEP];
#if !defined(KOS_CONSOLE_SERIAL)
	console_serial = boot->deps[CONSOLE_SERIAL_DEP];
#endif
	if (console_in == 0u || console_out == 0u
#if !defined(KOS_CONSOLE_SERIAL)
	    || console_serial == 0u
#endif
	   ) {
		return 1u;
	}
	return 0u;
}
