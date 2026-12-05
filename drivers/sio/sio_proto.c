/*
 * KonaOS SIO0/B resident driver. The SIO driver as a resident driver image:
 * the SIO0/B channel (115200 8N1, the same physical channel as the early
 * console) behind the serial protocol of abi/kos/protocol.h (class
 * KOS_CLASS_SERIAL, instance 0, version KOS_PROTOCOL_VERSION). Segments: hot
 * this file: the protocol dispatch and the bounded operation bodies; the
 * driver's raw port I/O helpers (sio_io.asm) and private state; boot
 * sio_boot.c: the one 115200 8N1 programming sequence, which runs once through
 * the boot-domain entry and is never needed again (the channel reset leaves
 * the receiver enabled and the transmitter idle, so ordinary operations never
 * reprogram the channel). The driver owns no IRQ: the SIO interrupt mode stays
 * disabled (WR1 = 00h), exactly as the early console leaves it. The exclusive
 * hold (KOS_OP_ACQUIRE; the manifest declares the release notification) gives
 * a program the ports KSIO_OP_INFO lists. While it lasts the driver touches no
 * SIO0/B register for any caller - the console's rescue scan and tee included:
 * GETC answers -KOS_EAGAIN, POLL and READ 0, and PUTC and WRITE are counted in
 * `dropped` and answer as if sent, as the V9958 driver does for a held
 * display. The hold's end (KOS_OP_RELEASE, arg1 != 0) rewrites the setup and
 * drains the FIFO. Data movement: WRITE copies the caller's buffer into this
 * driver's DRIVER_IO staging block in bounded chunks; READ drains the receiver
 * into the same block. Both are descriptor copies (4.9) - the driver never
 * names a caller address.
 */

#include "kos/errno.h"
#include "driver.h"
#include "kos/protocol.h"

#include "hardware.h"

#include "sio.h"

/*
 * Bounded staging block in the driver I/O area (8000h-BFFFh): the one range
 * both the runtime driver domain and the nucleus copy window show, so a
 * copy_in/copy_out over it takes the fast paths.
 */
#define SIO_DRIVER_BATCH 64u

/**
 * Driver-owned borrowed fixed bootstrap API pointer, initialized before
 * dispatch/IRQ use and retained for image lifetime.
 */
static const struct driver_api *sio_api;
/**
 * Driver-owned 64-byte serialized copy staging; contents overwritten each
 * chunk and no pointer escapes dispatch.
 */
static uint8_t sio_batch[SIO_DRIVER_BATCH];
/**
 * Driver-owned runtime logical address of local staging, initialized after
 * relocation. Referenced only during serialized operations; address is not
 * physical-page identity.
 */
static uint16_t sio_batch_address;

/**
 * Copy frame descriptor input in 64-byte chunks, then send serial. Return
 * completed chunks on late copy/timeout failure, otherwise first error or
 * requested count. A partly sent failing chunk is not included in done;
 * external bytes cannot be rolled back.
 */
static int16_t sio_write_buffer(struct kos_ipc_frame *frame)
{
	uint16_t offset = frame->arg0;
	uint16_t length = frame->arg1;
	uint16_t done = 0u;

	while (done < length) {
		uint16_t chunk = (uint16_t)(length - done);
		int16_t result;

		if (chunk > SIO_DRIVER_BATCH) {
			chunk = SIO_DRIVER_BATCH;
		}
		result = sio_api->copy_in(frame->desc,
					  (uint16_t)(offset + done),
					  sio_batch_address, chunk);
		if (result < 0) {
			return done != 0u ? (int16_t)done : result;
		}
		if (sio0b_write(&sio0b_state, (const char *)sio_batch,
				chunk) != (int)chunk) {
			return done != 0u ? (int16_t)done
					  : (int16_t)-KOS_ETIMEDOUT;
		}
		done = (uint16_t)(done + chunk);
	}
	return (int16_t)done;
}

/**
 * Drain up to arg1 currently available bytes into 64-byte staging and copy to
 * OUT descriptor at arg0. Return count,0 empty/zero request, or EINVAL on copy
 * failure. Already consumed input and prior destination writes remain.
 */
static int16_t sio_read_buffer(struct kos_ipc_frame *frame)
{
	uint16_t offset = frame->arg0;
	uint16_t length = frame->arg1;
	uint16_t done = 0u;

	if (length == 0u) {
		return 0;
	}
	while (done < length) {
		uint16_t chunk = 0u;

		while (chunk < SIO_DRIVER_BATCH && done < length) {
			int ch = sio0b_getc(&sio0b_state);

			if (ch < 0) {
				break;
			}
			sio_batch[chunk] = (uint8_t)ch;
			++chunk;
			++done;
		}
		if (chunk == 0u) {
			break;
		}
		if (sio_api->copy_out(frame->desc, (uint16_t)(offset + done -
							      chunk),
				      sio_batch_address, chunk) < 0) {
			return (int16_t)-KOS_EINVAL;
		}
	}
	return (int16_t)done;
}

/**
 * Saturating-add amount to latest exclusive hold dropped-byte counter; no port
 * access or caller result.
 */
static void sio_drop(uint16_t amount)
{
	uint16_t total = (uint16_t)(sio0b_state.dropped + amount);

	if (total < amount) {
		total = 0xFFFFu;
	}
	sio0b_state.dropped = total;
}

/**
 * Route validated ordinary serial op to polled leaf/buffer operation. Unknown
 * values fall to READ; only dispatcher calls with op<=KSIO_OP_READ. No
 * lifecycle ownership change.
 */
static int16_t sio_serve(struct kos_ipc_frame *frame)
{
	switch (frame->op) {
	case KSIO_OP_PUTC:
		return (int16_t)sio0b_putc(&sio0b_state, (char)frame->arg0);
	case KSIO_OP_WRITE:
		return sio_write_buffer(frame);
	case KSIO_OP_POLL:
		return (int16_t)sio0b_poll(&sio0b_state);
	case KSIO_OP_GETC:
		return (int16_t)sio0b_getc(&sio0b_state);
	default:
		return sio_read_buffer(frame);
	}
}

/**
 * Serve visible serial frame. During exclusive hold no ordinary data op
 * touches ports: count dropped output, GETC EAGAIN, POLL/READ 0. INFO fills
 * ports/baud; acquire returns EBUSY or owns hold; exclusive release restores
 * channel/drains FIFO. Unknown op EINVAL; ordinary release is a no-op.
 */
int16_t sio_driver_dispatch(struct kos_ipc_frame *frame)
{
	uint8_t op = frame->op;

	if (op <= KSIO_OP_READ) {
		if (sio0b_state.exclusive == 0u) {
			return sio_serve(frame);
		}
		/*
		 * Held: no port is touched. Nothing is pending for POLL and READ.
		 */
		if (op == KSIO_OP_GETC) {
			return (int16_t)-KOS_EAGAIN;
		}
		if (op == KSIO_OP_PUTC) {
			sio_drop(1u);
		} else if (op == KSIO_OP_WRITE) {
			sio_drop(frame->arg1);
			return (int16_t)frame->arg1;
		}
		return 0;
	}
	if (op == KSIO_OP_INFO) {
		/*
		 * The direct-I/O flag, the data and control ports, and the baud rate
		 * little-endian.
		 */
		uint8_t *info = frame->payload;

		*info++ = KSIO_CAP_DIRECT_IO;
		*info++ = KOS_SIO0B_DATA;
		*info++ = KOS_SIO0B_CTRL;
		*info++ = (uint8_t)(KOS_SIO0B_BAUD & 0xFFu);
		*info++ = (uint8_t)((KOS_SIO0B_BAUD >> 8) & 0xFFu);
		*info++ = (uint8_t)((KOS_SIO0B_BAUD >> 16) & 0xFFu);
		*info = (uint8_t)((KOS_SIO0B_BAUD >> 24) & 0xFFu);
		return 0;
	}
	if (op == KOS_OP_ACQUIRE) {
		/*
		 * One port, one holder.
		 */
		if (sio0b_state.exclusive != 0u) {
			return (int16_t)-KOS_EBUSY;
		}
		sio0b_state.exclusive = 1u;
		sio0b_state.dropped = 0u;
		return 0;
	}
	if (op == KOS_OP_RELEASE) {
		/*
		 * Only the hold's end restores the channel; an ordinary handle going away
		 * changes nothing the driver owns.
		 */
		if (frame->arg1 != 0u) {
			sio0b_state.exclusive = 0u;
			sio0b_restore();
		}
		return 0;
	}
	return (int16_t)-KOS_EINVAL;
}

/**
 * Borrow nonnull boot API and initialize stage address; return 0. Hardware
 * setup belongs to boot segment; no IRQ or allocation.
 */
uint8_t sio_driver_init(const struct driver_boot *boot)
{
	sio_api = boot->api;
	sio_batch_address = (uint16_t)sio_batch;
	return 0u;
}
