/*
 * KonaOS SIO0/B driver implementation (drivers/sio/). Wraps the same physical
 * channel as the early console (data 22h, control 23h, 115200 8N1) as a
 * resident-driver operation set with bounded polling operations. It is
 * polling-only: no interrupts are used and the SIO interrupt mode stays
 * disabled (WR1 = 00h), which also keeps it independent of the IRQ executive.
 * The early console and panic paths keep their direct common-resident access
 * to the hardware and do not depend on this driver. This source is compiled
 * into the `sio` driver image (hot segment); the driver-private state below
 * lives in the driver's DRIVER_IO data and is relocated with the image. The
 * driver entry points live in sio_proto.c (hot) and sio_boot.c (boot).
 */

#include "kos/errno.h"

#include "hardware.h"

#include "sio.h"

extern uint8_t sio0b_status(void);
extern void sio0b_write_ctrl(uint8_t value);
extern uint8_t sio0b_read_data(void);
extern void sio0b_write_data(uint8_t value);

/**
 * Driver-owned permanent exclusive-hold flag and saturating dropped-output
 * count. Dispatch changes lifecycle; raw port leaves do not inspect state.
 */
struct sio0b_state sio0b_state;

/**
 * Poll TX readiness up to KOS_SIO_TX_TIMEOUT iterations. Return 1 ready,0
 * timeout; no byte sent or IRQ manipulation.
 */
static uint8_t sio0b_wait_tx_ready(void)
{
	uint16_t timeout = KOS_SIO_TX_TIMEOUT;

	while (timeout != 0) {
		if ((sio0b_status() & KOS_SIO_TX_READY) ==
		    KOS_SIO_TX_READY) {
			return 1;
		}
		--timeout;
	}
	return 0;
}

/**
 * Ignore state and send ch through SIO0/B after bounded ready poll. Return 0
 * or ETIMEDOUT; no acknowledgment of external delivery and no exclusive-state
 * check here.
 */
int sio0b_putc(void *state, char ch)
{
	(void)state;
	if (!sio0b_wait_tx_ready()) {
		return (-KOS_ETIMEDOUT);
	}
	sio0b_write_data((uint8_t)ch);
	return 0;
}

/**
 * Send len borrowed buf bytes sequentially using putc; state is ignored by
 * leaf. Return len, initial ETIMEDOUT, or earlier completed count on timeout.
 * Caller supplies readable buffer; no rollback.
 */
int sio0b_write(void *state, const char *buf, uint16_t len)
{
	uint16_t n;

	for (n = 0; n < len; ++n) {
		if (sio0b_putc(state, buf[n]) != 0) {
			return n == 0 ? (-KOS_ETIMEDOUT) : (int)n;
		}
	}
	return (int)len;
}

/**
 * Ignore state and sample SIO0/B RX status; return 1 available else 0 without
 * consuming input.
 */
int sio0b_poll(void *state)
{
	(void)state;
	return (sio0b_status() & KOS_SIO_RR0_RX_AVAILABLE) != 0 ? 1 : 0;
}

/**
 * Ignore state, check RX and consume one SIO0/B byte; return 0..255 or EAGAIN.
 * No wait, allocation or exclusive-state check in leaf.
 */
int sio0b_getc(void *state)
{
	(void)state;
	if ((sio0b_status() & KOS_SIO_RR0_RX_AVAILABLE) == 0) {
		return (-KOS_EAGAIN);
	}
	return (int)sio0b_read_data();
}
