/*
 * Internal interface of the SIO0/B driver implementation (drivers/sio/). sio.c
 * owns the bounded polling operations and the private state; sio_boot.c owns
 * the one-time 115200 8N1 programming sequence; sio_proto.c owns the
 * serial-protocol dispatch (abi/kos/protocol.h). The image is packed as the
 * `sio` resident driver. Not a kernel ABI.
 */

#ifndef KONAOS_DRIVERS_SIO_H
#define KONAOS_DRIVERS_SIO_H

#include "driver.h"
#include "kos/types.h"

/**
 * Reset SIO0/B then apply channel setup once under masked boot-domain mapping;
 * no bootstrap API or result. Runtime exclusive release uses restore helper
 * instead. Caller owns physical channel and initialization ordering.
 */
void sio0b_hw_init(void);

/**
 * Hot segment (sio_io.asm): the channel's setup after its reset - WR4, WR3,
 * WR5 with RTS asserted, WR1 - which the boot runs and the end of an exclusive
 * hold rewrites; and that restore, the setup followed by a bounded drain of
 * the receiver.
 */
void sio0b_setup(void);
/**
 * Restore channel setup and bounded-drain RX after exclusive takeover ends. No
 * result/delivery acknowledgment; driver serializes port ownership.
 */
void sio0b_restore(void);

/**
 * Serve visible serial frame. During exclusive hold no ordinary data op
 * touches ports: count dropped output, GETC EAGAIN, POLL/READ 0. INFO fills
 * ports/baud; acquire returns EBUSY or owns hold; exclusive release restores
 * channel/drains FIFO. Unknown op EINVAL; ordinary release is a no-op.
 */
int16_t sio_driver_dispatch(struct kos_ipc_frame *frame);
/**
 * Borrow nonnull boot API and initialize stage address; return 0. Hardware
 * setup belongs to boot segment; no IRQ or allocation.
 */
uint8_t sio_driver_init(const struct driver_boot *boot);

/**
 * Ignore state and send ch through SIO0/B after bounded ready poll. Return 0
 * or ETIMEDOUT; no acknowledgment of external delivery and no exclusive-state
 * check here.
 */
int sio0b_putc(void *state, char ch);
/**
 * Send len borrowed buf bytes sequentially using putc; state is ignored by
 * leaf. Return len, initial ETIMEDOUT, or earlier completed count on timeout.
 * Caller supplies readable buffer; no rollback.
 */
int sio0b_write(void *state, const char *buf, uint16_t len);
/**
 * Ignore state and sample SIO0/B RX status; return 1 available else 0 without
 * consuming input.
 */
int sio0b_poll(void *state);
/**
 * Ignore state, check RX and consume one SIO0/B byte; return 0..255 or EAGAIN.
 * No wait, allocation or exclusive-state check in leaf.
 */
int sio0b_getc(void *state);

/**
 * Driver-owned permanent exclusive-hold flag and saturating dropped-output
 * count. Dispatch changes lifecycle; raw port leaves do not inspect state.
 */
struct sio0b_state {
	uint16_t dropped;
	uint8_t exclusive;
};

/**
 * Driver-owned permanent exclusive-hold flag and saturating dropped-output
 * count. Dispatch changes lifecycle; raw port leaves do not inspect state.
 */
extern struct sio0b_state sio0b_state;

#endif /* KONAOS_DRIVERS_SIO_H */
