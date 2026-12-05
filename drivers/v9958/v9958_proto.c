/*
 * KonaOS V9958 resident driver glue. The video protocol of abi/kos/protocol.h
 * (class KOS_CLASS_VIDEO, instance 0, version KOS_PROTOCOL_VERSION) in front
 * of the driver in v9958.c: KVIDEO_OP_SEND the seven native operations; the
 * streaming operations copy the caller's payload into this driver's DRIVER_IO
 * staging block in bounded chunks and stream it; KVIDEO_OP_WRITE terminal
 * bytes, fed through the renderer's private stack wrapper; KVIDEO_OP_PUTC one
 * terminal byte; KVIDEO_OP_DIRECT_INFO the direct-graphics record
 * (abi/kos/kvideo.h), served only while the object is held exclusively;
 * KVIDEO_OP_POINTER the pointer sprite, on any handle; KOS_OP_SUBSCRIBE the
 * vertical-blank event, for the program holding the VDP exclusively (below).
 * The display reset (KVIDEO_RESET, ESC c, RIS) re-runs the whole bring-up
 * chain: this is exactly why the chain is hot. The init entry (runtime driver
 * domain, bootstrap interface visible) builds the renderer's expansion pages
 * in the mapped segment, inside a bulk-map span (v9958_expand_init).
 */

#include "kos/errno.h"
#include "driver.h"
#include "kos/protocol.h"
#include "kos/console_render.h"
#include "kos/kvideo.h"

#include "hardware.h"

#include "v9958_driver.h"

/*
 * Staging block in the DRIVER_IO area (8000h-BFFFh): the fast copy range the
 * streaming operations and the terminal write copy into.
 */
#define V9958_DRIVER_BATCH 64u

/**
 * Driver-owned borrowed fixed bootstrap API pointer, initialized before
 * dispatch/IRQ use and retained for image lifetime.
 */
static const struct driver_api *v9958_driver_api;
/**
 * Driver-owned 64-byte serialized copy staging; contents overwritten each
 * chunk and no pointer escapes dispatch.
 */
static uint8_t v9958_batch[V9958_DRIVER_BATCH];
/**
 * Driver-owned relocated pointer to 64-byte staging used by render parser.
 * Contents borrowed until next copy; initialized before validation.
 */
static uint8_t *v9958_batch_ptr;
/**
 * Driver-owned runtime logical address of local staging, initialized after
 * relocation. Referenced only during serialized operations; address is not
 * physical-page identity.
 */
static uint16_t v9958_batch_address;

/**
 * Copy length descriptor bytes at frame arg0+at into 64-byte driver batch.
 * Caller bounds length<=64 and validated arithmetic; return 0 or EINVAL on
 * callback error. Shared staging is overwritten, no VRAM access.
 */
static int16_t v9958_render_copy(const struct kos_ipc_frame *frame,
				 uint16_t at, uint16_t length)
{
	if (v9958_driver_api->copy_in(frame->desc,
			(uint16_t)((uint16_t)frame->arg0 + at),
			v9958_batch_address, length) < 0) {
		return (int16_t)-KOS_EINVAL;
	}
	return 0;
}

/**
 * Read full borrowed IN descriptor stream without VRAM mutation: validate
 * total/header, every record extent/op/geometry/attribute and final-only
 * STATE. Return 0 or EINVAL on malformed/copy failure, including empty stream.
 * Shared 64-byte batch overwritten. Caller must keep descriptor contents
 * immutable through second pass; validation alone does not guarantee late copy
 * success.
 *
 * Implementation walkthrough:
 * 1. Validate descriptor, total extent and header before record walk.
 * 2. Check each record boundary before decoding its operation-specific
 * geometry.
 * 3. Validate text/invert spans, final STATE placement and SCROLL bounds
 * without VRAM writes.
 * 4. Reject header-only stream; successful validation still requires unchanged
 * data for second pass.
 */
static int16_t v9958_render_validate(const struct kos_ipc_frame *frame)
{
	uint16_t length = frame->arg1;
	uint16_t at = KCONSOLE_RENDER_HEADER_SIZE;

	/*
	 * Phase 1 — Validate descriptor, total extent and header before record walk.
	 */
	if (frame->desc == KOS_IPC_DESC_NONE ||
	    length < KCONSOLE_RENDER_HEADER_SIZE ||
	    length > KOS_IPC_DESC_MAX ||
	    (uint16_t)(frame->arg0 + length) < frame->arg0 ||
	    v9958_render_copy(frame, 0u, KCONSOLE_RENDER_HEADER_SIZE) < 0) {
		return (int16_t)-KOS_EINVAL;
	}
	if (v9958_batch_ptr[0] != KCONSOLE_RENDER_VERSION ||
	    v9958_batch_ptr[1] != 0u ||
	    (uint16_t)(v9958_batch_ptr[2] |
	       ((uint16_t)v9958_batch_ptr[3] << 8)) !=
		length) {
		return (int16_t)-KOS_EINVAL;
	}
	/*
	 * Phase 2 — Check each record boundary before decoding its operation-specific
	 * geometry.
	 */
	while (at < length) {
		uint8_t op;
		uint8_t record_length;

		if ((uint16_t)(length - at) < 2u ||
		    v9958_render_copy(frame, at, 2u) < 0) {
			return (int16_t)-KOS_EINVAL;
		}
		op = v9958_batch_ptr[0];
		record_length = v9958_batch_ptr[1];
		if (record_length < 2u ||
		    (uint16_t)record_length > (uint16_t)(length - at)) {
			return (int16_t)-KOS_EINVAL;
		}
		/*
		 * Phase 3 — Validate text/invert spans, final STATE placement and SCROLL
		 * bounds without VRAM writes.
		 */
		if (op == KCONSOLE_RENDER_TEXT ||
		    op == KCONSOLE_RENDER_INVERT) {
			uint8_t count;

			if (record_length < KCONSOLE_RENDER_SPAN_BASE ||
			    v9958_render_copy(frame, at,
					       KCONSOLE_RENDER_SPAN_BASE) < 0) {
				return (int16_t)-KOS_EINVAL;
			}
			count = v9958_batch_ptr[5];
			if (count == 0u ||
			    record_length !=
				(uint8_t)(KCONSOLE_RENDER_SPAN_BASE + count) ||
			    v9958_batch_ptr[2] >= V9958_COLUMNS ||
			    v9958_batch_ptr[3] >= V9958_ROWS ||
			    (v9958_batch_ptr[4] & (uint8_t)~KCONSOLE_ATTR_REVERSE) != 0u ||
			    count > (uint8_t)(V9958_COLUMNS -
					      v9958_batch_ptr[2])) {
				return (int16_t)-KOS_EINVAL;
			}
		} else if (op == KCONSOLE_RENDER_STATE) {
			if (record_length != KCONSOLE_RENDER_STATE_SIZE ||
			    (uint16_t)(at + record_length) != length ||
			    v9958_render_copy(frame, at,
					       KCONSOLE_RENDER_STATE_SIZE) < 0 ||
			    v9958_batch_ptr[2] >= V9958_COLUMNS ||
			    v9958_batch_ptr[3] >= V9958_ROWS ||
			    (v9958_batch_ptr[4] & (uint8_t)~KCONSOLE_ATTR_REVERSE) != 0u ||
			    v9958_batch_ptr[5] > 1u) {
				return (int16_t)-KOS_EINVAL;
			}
		} else if (op == KCONSOLE_RENDER_SCROLL) {
			if (record_length != KCONSOLE_RENDER_SCROLL_SIZE ||
			    v9958_render_copy(frame, at,
					       KCONSOLE_RENDER_SCROLL_SIZE) < 0 ||
			    v9958_batch_ptr[2] >= V9958_ROWS ||
			    v9958_batch_ptr[3] == 0u ||
			    v9958_batch_ptr[3] >
				(uint8_t)(V9958_ROWS - v9958_batch_ptr[2]) ||
			    v9958_batch_ptr[4] > KCONSOLE_SCROLL_DOWN ||
			    (v9958_batch_ptr[5] &
				(uint8_t)~KCONSOLE_ATTR_REVERSE) != 0u) {
				return (int16_t)-KOS_EINVAL;
			}
		} else {
			return (int16_t)-KOS_EINVAL;
		}
		at = (uint16_t)(at + record_length);
	}
	/*
	 * Phase 4 — Reject header-only stream; successful validation still requires
	 * unchanged data for second pass.
	 */
	return length == KCONSOLE_RENDER_HEADER_SIZE ?
		(int16_t)-KOS_EINVAL : 0;
}

/**
 * Second pass of prevalidated immutable descriptor stream on renderer private
 * stack. Hold counts dropped length; otherwise mark render_active, apply
 * TEXT/INVERT/SCROLL/STATE records and return length. Late copy failure
 * returns EINVAL after partial VRAM/state mutation; assembly wrapper always
 * invokes finish cleanup. Descriptor contents must remain unchanged between
 * passes.
 *
 * Implementation walkthrough:
 * 1. Count/drop during takeover before marking render-active.
 * 2. Enter transaction and walk already validated records on private stack.
 * 3. Copy text in bounded chunks or perform invert/scroll/state; late error
 * leaves partial work.
 * 4. Return processed length; wrapper owns finish/sprite/stack cleanup.
 */
int v9958_driver_render_worker(struct kos_ipc_frame *frame)
{
	uint16_t length = frame->arg1;
	uint16_t at = KCONSOLE_RENDER_HEADER_SIZE;

	/*
	 * Phase 1 — Count/drop during takeover before marking render-active.
	 */
	if (v9958_overtaken(&v9958_state, length) != 0u) {
		return (int)length;
	}
	/*
	 * Phase 2 — Enter transaction and walk already validated records on private
	 * stack.
	 */
	v9958_state.render_active = 1u;
	while (at < length) {
		uint8_t op;
		uint8_t record_length;
		uint8_t x;
		uint8_t y;
		uint8_t attr;
		uint8_t count;

		if (v9958_render_copy(frame, at, KCONSOLE_RENDER_SPAN_BASE) < 0) {
			return -KOS_EINVAL;
		}
		op = v9958_batch_ptr[0];
		record_length = v9958_batch_ptr[1];
		x = v9958_batch_ptr[2];
		y = v9958_batch_ptr[3];
		attr = v9958_batch_ptr[4];
		count = v9958_batch_ptr[5];
		/*
		 * Phase 3 — Copy text in bounded chunks or perform invert/scroll/state; late
		 * error leaves partial work.
		 */
		if (op == KCONSOLE_RENDER_TEXT) {
			uint16_t data_at =
				(uint16_t)(at + KCONSOLE_RENDER_SPAN_BASE);
			uint8_t left = count;

			v9958_out_flush();
			v9958_state.text_col = x;
			v9958_state.text_row = y;
			v9958_state.current_attr = attr;
			while (left != 0u) {
				uint8_t chunk = left;

				if (chunk > V9958_DRIVER_BATCH) {
					chunk = V9958_DRIVER_BATCH;
				}
				if (v9958_render_copy(frame, data_at, chunk) < 0) {
					return -KOS_EINVAL;
				}
				v9958_render_text_data(v9958_batch_ptr, chunk);
				data_at = (uint16_t)(data_at + chunk);
				left = (uint8_t)(left - chunk);
			}
		} else if (op == KCONSOLE_RENDER_INVERT) {
			v9958_render_invert(x, y, count);
		} else if (op == KCONSOLE_RENDER_SCROLL) {
			v9958_render_scroll(x, y, attr, count);
		} else {
			v9958_out_flush();
			v9958_state.text_col = x;
			v9958_state.text_row = y;
			v9958_state.current_attr = attr;
			v9958_state.cursor_visible = count;
		}
		at = (uint16_t)(at + record_length);
	}
	/*
	 * Phase 4 — Return processed length; wrapper owns finish/sprite/stack
	 * cleanup.
	 */
	return (int)length;
}

/* --- the vertical-blank event ------------------------------------------
 *
 * The program holding the VDP exclusively may subscribe (SYS_NOTIFY on its
 * handle) to the V9958's frame interrupt.  The interrupt reaches the CPU
 * on /INT (the configuration latch's D0 = 0, which this driver keeps) as
 * the source IRQ_VDP_FF, since the VDP supplies no IM2 vector.  The hold
 * claims the source (an unclaimed one would not be acknowledged, and a
 * holder may enable the interrupt without subscribing); the subscription
 * selects status register 0, and the handler reads it, which clears the
 * frame flag and releases /INT, and posts the event, delivered when the
 * interrupt returns into the program.  The frame interrupt itself (IE0 in
 * R#1) is the program's to enable, as on a ColecoVision: it writes R#1
 * anyway.  The release runs the display init (IE0 off, status register 2
 * selected) before it drops the claim.
 *
 * Reading status resets the command port's two-byte latch: a program's own
 * register writes must not be split by the interrupt (write them from the
 * event handler, or masked), as under a ColecoVision's VDP NMI. */
extern void v9958_io_select_status0(void);
extern void v9958_io_vblank_ack(void);
/**
 * Shared VDP status-selector mode flag owned by low-level I/O/subscription
 * paths. Nonzero means exclusive status 0 acknowledgment mode; release resets
 * it before display reinitialization.
 */
extern uint8_t v9958_status0;

/**
 * Driver-owned single VDP event subscription;0 absent. Exclusive hold owns IRQ
 * claim; clearing id retains acknowledgment until display reset/release.
 */
static uint8_t v9958_vblank_sub;     /* the subscription id, 0 = none */

/**
 * Masked driver IRQ handler: acknowledge VDP status 0, post subscribed event
 * when nonzero. context ignored; status read clears frame flag and
 * command-port byte latch. Nucleus owns stack/mapping restore and RETI.
 */
static void v9958_vblank_irq(void *context)
{
	(void)context;
	v9958_io_vblank_ack();
	if (v9958_vblank_sub != 0u) {
		v9958_driver_api->event_post(v9958_vblank_sub);
	}
}

/**
 * Accept nonzero subscription only during exclusive hold with no existing
 * subscriber, else EBUSY. Select status 0 if needed; sub 0 clears id while
 * keeping hold acknowledgment. No IRQ claim here and no hardware frame-enable
 * change.
 */
static int16_t v9958_vblank_subscribe(uint8_t sub)
{
	if (sub != 0u) {
		if (v9958_state.exclusive == 0u || v9958_vblank_sub != 0u) {
			return (int16_t)-KOS_EBUSY;
		}
		if (v9958_status0 == 0u) {
			v9958_io_select_status0();
		}
	}
	v9958_vblank_sub = sub; /* 0: the hold keeps the acknowledge */
	return 0;
}

/**
 * For nonzero arg1, copy descriptor bytes from offset 0 in 64-byte batches and
 * send native operation arg0. Zero EINVAL; first copy failure EINVAL, late
 * copy failure earlier count, native failure EINVAL even after prior writes.
 * Borrowed descriptor stays stable; port output cannot be rolled back.
 */
static int16_t v9958_driver_stream(struct kos_ipc_frame *frame)
{
	uint8_t operation = frame->arg0;
	uint16_t offset = frame->arg0;
	uint16_t length = frame->arg1;
	uint16_t done = 0u;

	(void)offset;
	/*
	 * The streaming operations' protocol rule, the same one v9958_send() applies:
	 * a zero-length transfer is refused.
	 */
	if (length == 0u) {
		return (int16_t)-KOS_EINVAL;
	}
	while (done < length) {
		uint16_t chunk = (uint16_t)(length - done);

		if (chunk > V9958_DRIVER_BATCH) {
			chunk = V9958_DRIVER_BATCH;
		}
		if (v9958_driver_api->copy_in(frame->desc, done,
					       v9958_batch_address,
					       chunk) < 0) {
			return done != 0u ? (int16_t)done
					  : (int16_t)-KOS_EINVAL;
		}
		if (v9958_send(&v9958_state, operation, v9958_batch,
			       chunk) != 0) {
			return (int16_t)-KOS_EINVAL;
		}
		done = (uint16_t)(done + chunk);
	}
	return (int16_t)done;
}

/**
 * Stage arg1 descriptor bytes from arg0 in 64-byte chunks and call
 * private-stack terminal writer. Return earlier completed count on late
 * copy/worker failure or first error; no atomic output. Borrowed
 * frame/descriptor expire after dispatch.
 */
static int16_t v9958_driver_write(struct kos_ipc_frame *frame)
{
	uint16_t offset = frame->arg0;
	uint16_t length = frame->arg1;
	uint16_t done = 0u;

	while (done < length) {
		uint16_t chunk = (uint16_t)(length - done);
		int result;

		if (chunk > V9958_DRIVER_BATCH) {
			chunk = V9958_DRIVER_BATCH;
		}
		if (v9958_driver_api->copy_in(frame->desc,
					       (uint16_t)(offset + done),
					       v9958_batch_address,
					       chunk) < 0) {
			return done != 0u ? (int16_t)done
					  : (int16_t)-KOS_EINVAL;
		}
		result = v9958_char_write(&v9958_state,
					  (const char *)v9958_batch, chunk);
		if (result < 0) {
			return done != 0u ? (int16_t)done : (int16_t)result;
		}
		done = (uint16_t)(done + chunk);
	}
	return (int16_t)done;
}

/**
 * Require current exclusive hold or EBUSY; fill 24-byte direct V9958 info with
 * ports/capabilities/VRAM size and zero tail, return 0. No hardware query or
 * per-handle owner validation. Borrowed frame writable, no pointer retained.
 */
static int16_t v9958_direct_info(struct kos_ipc_frame *frame)
{
	uint8_t *dst = frame->payload;
	uint8_t left = KOS_IPC_PAYLOAD_SIZE - 11u;

	if (v9958_state.exclusive == 0u) {
		return (int16_t)-KOS_EBUSY;
	}
	*dst++ = KVIDEO_DIRECT_INFO_VERSION;
	*dst++ = KVIDEO_BACKEND_V9958;
	*dst++ = (uint8_t)(KVIDEO_DIRECT_IO | KVIDEO_HW_WAIT |
			   KVIDEO_PALETTE | KVIDEO_YJK);
	*dst++ = 0u; /* the flags' high byte */
	*dst++ = 128u;
	*dst++ = 0u; /* vram_kib's high byte */
	*dst++ = KOS_V9958_DATA_PORT;
	*dst++ = KOS_V9958_CMD_PORT;
	*dst++ = KOS_V9958_PALETTE_PORT;
	*dst++ = KOS_V9958_INDIRECT_PORT;
	*dst++ = KOS_V9958_CONFIG_PORT;
	do {
		*dst++ = 0u;
	} while (--left != 0u);
	return 0;
}

/**
 * Serve visible VIDEO frame through terminal/native/render/pointer/info paths
 * and exclusive lifecycle. Claim VDP IRQ before publishing hold; release
 * clears software hold/sub/status then resets display before releasing claim
 * (release status ignored). Return helper errors/count, EBUSY duplicate/claim
 * refusal, EINVAL unknown/malformed render. No provider unload or rollback of
 * partial VRAM changes.
 *
 * Implementation walkthrough:
 * 1. Select lifecycle and operation path on visible borrowed frame.
 * 2. On exclusive release reset display before dropping IRQ claim; ignore
 * claim-release result.
 * 3. Validate entire stream before private-stack second pass; output may
 * remain after late copy refusal.
 */
int16_t v9958_driver_dispatch(struct kos_ipc_frame *frame)
{
	/*
	 * Phase 1 — Select lifecycle and operation path on visible borrowed frame.
	 */
	switch (frame->op) {
	case KOS_OP_ACQUIRE:
		/*
		 * One object, one exclusive holder: the console's own handles are ordinary
		 * binds, so the request only ever meets another takeover.
		 */
		if (v9958_state.exclusive != 0u) {
			return (int16_t)-KOS_EBUSY;
		}
		if (v9958_driver_api->irq_claim(KOS_IRQ_VDP_FF,
						(uint16_t)v9958_vblank_irq,
						0u) != 0) {
			return (int16_t)-KOS_EBUSY;
		}
		v9958_state.exclusive = 1u;
		v9958_state.dropped = 0u;
		return 0;
	/*
	 * Phase 2 — On exclusive release reset display before dropping IRQ claim;
	 * ignore claim-release result.
	 */
	case KOS_OP_RELEASE:
		if (frame->arg1 != 0u) {
			/*
			 * The takeover ended: the program may have left the VDP in any state, so
			 * the driver re-runs the whole display init and the console draws again.
			 * The init turns the frame interrupt off and selects status register 2
			 * before the claim is dropped.
			 */
			int16_t result;

			v9958_state.exclusive = 0u;
			v9958_vblank_sub = 0u;
			v9958_status0 = 0u;
			result = (int16_t)v9958_display_reset();
			(void)v9958_driver_api->irq_release(KOS_IRQ_VDP_FF);
			return result;
		}
		return 0;
	case KOS_OP_SUBSCRIBE:
		return v9958_vblank_subscribe(frame->arg0);
	case KVIDEO_OP_SEND:
		if (frame->arg0 == KVIDEO_PRESENT ||
		    frame->arg0 == KVIDEO_RESET) {
			return (int16_t)v9958_send(&v9958_state, frame->arg0,
						   (const void *)0, 0u);
		}
		return v9958_driver_stream(frame);
	case KVIDEO_OP_WRITE:
		return v9958_driver_write(frame);
	case KVIDEO_OP_PUTC:
		return (int16_t)v9958_char_putc(&v9958_state,
						(char)frame->arg0);
	case KVIDEO_OP_RESET:
		return (int16_t)v9958_display_reset();
	case KVIDEO_OP_INFO: {
		/*
		 * The terminal's grid and attributes (KCONSOLE_OP_INFO); the reserved bytes
		 * are zero.
		 */
		uint8_t *info = frame->payload;
		uint8_t left = KCONSOLE_INFO_SIZE - 4u;

		*info++ = V9958_COLUMNS;
		*info++ = V9958_ROWS;
		*info++ = KCONSOLE_ATTR_REVERSE;
		*info++ = KCONSOLE_INFO_RENDER;
		do {
			*info++ = 0u;
		} while (--left != 0u);
		return 0;
	}
	/*
	 * Phase 3 — Validate entire stream before private-stack second pass; output
	 * may remain after late copy refusal.
	 */
	case KVIDEO_OP_RENDER:
		if (v9958_render_validate(frame) < 0) {
			return (int16_t)-KOS_EINVAL;
		}
		return (int16_t)v9958_render_transaction(frame);
	case KVIDEO_OP_DIRECT_INFO:
		return v9958_direct_info(frame);
	case KVIDEO_OP_POINTER:
		return (int16_t)v9958_pointer(frame->arg1, frame->arg0);
	default:
		return (int16_t)-KOS_EINVAL;
	}
}

/**
 * Borrow boot API, initialize relocated batch pointers, build mapped expansion
 * pages and return 0. bulk_map failure is ignored by expansion helper;
 * loader/domain and serialized nonborrow context are required. Display
 * bring-up belongs to boot entry.
 */
uint8_t v9958_driver_init(const struct driver_boot *boot)
{
	const struct driver_api *api = boot->api;

	v9958_driver_api = api;
	v9958_set_api(api);
	v9958_batch_address = (uint16_t)v9958_batch;
	v9958_batch_ptr = v9958_batch;
	v9958_expand_init();
	return 0u;
}
