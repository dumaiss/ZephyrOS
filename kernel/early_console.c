/* KonaOS early serial console (Z80 SIO channel B).
 *
 * This is the permanent low-level diagnostic path.  It is compiled into the
 * _COMMON code segment so the whole
 * path (code and string literals) is resident in the permanently mapped
 * common region (E000h-FFFFh) and remains usable during mode/bank
 * transitions and kernel failures.
 *
 * Programming sequence (115200 8N1, polled, interrupts disabled):
 *   WR0 = 18h  channel reset
 *   WR4 = 44h  x16 clock, 1 stop bit, no parity
 *   WR3 = C1h  8-bit RX, RX enabled, Auto Enables off
 *   WR5 = EAh  TX enabled, 8-bit TX, DTR asserted, RTS asserted
 *   WR1 = 00h  interrupts disabled
 *
 * Transmit polls RR0 until TX-empty (04h) is set, with a finite timeout so
 * a missing terminal cannot hang the kernel forever; the console is never
 * gated by the FT230X modem-handshake crossover (CTS/RTS).
 * No printf(), no input API, no drivers, no interrupts.
 */

#include "kernel.h"

/**
 * SIO B control/status port, owned exclusively by the polled diagnostic path
 * during initialization and panic; register-select writes are not reentrant.
 */
static __sfr __at KOS_SIO0B_CTRL kos_sio_b_ctrl;
/**
 * SIO B transmit port. Writes are admitted by early_console_putc after TX-
 * empty; no buffering or ownership transfer.
 */
static __sfr __at KOS_SIO0B_DATA kos_sio_b_data;

/**
 * Program SIO B for polled 115200 8N1. The caller owns the device and
 * serializes its register-select sequence; hardware interrupts on this channel
 * are disabled, CPU IFF is not changed. Common-resident code needs a writable
 * stack.
 */
void early_console_init(void)
{
	kos_sio_b_ctrl = KOS_SIO_WR0_CHANNEL_RESET;

	kos_sio_b_ctrl = KOS_SIO_WR_SELECT_WR4;
	kos_sio_b_ctrl = KOS_SIO_WR4_X16_1STOP_NOPARITY;

	kos_sio_b_ctrl = KOS_SIO_WR_SELECT_WR3;
	kos_sio_b_ctrl = KOS_SIO_WR3_RX8_NO_AUTO_ENABLES;

	kos_sio_b_ctrl = KOS_SIO_WR_SELECT_WR5;
	kos_sio_b_ctrl = KOS_SIO_WR5_TX8_DTR_RTS_ASSERT;

	kos_sio_b_ctrl = KOS_SIO_WR_SELECT_WR1;
	kos_sio_b_ctrl = KOS_SIO_WR1_INT_DISABLED;
}

/**
 * Poll TX-empty for at most KOS_SIO_TX_TIMEOUT iterations, then write ch or
 * silently drop it. Common-resident, with no buffering or returned status;
 * caller serializes access to the SIO. This iteration bound is not a wall-
 * clock or interrupt-latency guarantee.
 */
void early_console_putc(char ch)
{
	uint16_t timeout = KOS_SIO_TX_TIMEOUT;

	while (timeout--) {
		uint8_t status = kos_sio_b_ctrl;

		if ((status & KOS_SIO_TX_READY) == KOS_SIO_TX_READY) {
			kos_sio_b_data = ch;
			return;
		}
	}

	/* Timeout: drop the character rather than hang the kernel. */
}

/**
 * Send a readable NUL-terminated string through early_console_putc. The caller
 * retains s and keeps its mapping valid through the call; each character may
 * be dropped independently on timeout. No CPU interrupt-state change or
 * allocation.
 */
void early_console_puts(const char *s)
{
	while (*s) {
		early_console_putc(*s++);
	}
}
