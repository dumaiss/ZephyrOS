/**
 * serial.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_SERIAL_H
#define KOS_SDK_SERIAL_H

#include "kos/types.h"
#include "kos/errno.h"

/* serial_getc_wait's timeout unit: one tick is 10 ms of polling at
 * 10 MHz (interrupt service taken meanwhile lengthens it). */
#define SERIAL_TICKS_PER_SECOND 100u

/**
 * Reject existing local hold, bind exclusive serial endpoint, validate type
 * and DIRECT_IO INFO capability. Publish data/control ports and handle only on
 * success; otherwise attempt unbind ignoring result. Direct routines require
 * this live hold and serialized ownership.
 */
int serial_hold(void);

/**
 * Require local held handle; clear handle and port caches BEFORE unbind,
 * returning its result. Failed release still disables local direct routines;
 * caller cannot retry via cached handle.
 */
int serial_release(void);

/**
 * For live cached control port, select WR5 and write RTS-on/off while
 * retaining TX/DTR bits. Port0 does nothing; caller owns exclusive port,
 * serialized register selection. No IRQ masking or flow-control
 * acknowledgement.
 */
void serial_rts(unsigned char on);

/**
 * Return received byte0..255, or-1 on no hold/timeout. ticks0 polls once;
 * otherwise2041polls per tick plus initial check. Interrupt service extends
 * elapsed time; requires live exclusive serial hold and readable hardware. No
 * syscall.
 */
int serial_getc_wait(unsigned int ticks);

/**
 * Poll TX-empty via serial_tx and send one byte; return0 or-1 if not
 * held/timeout. Caller owns exclusive cached serial ports; interrupt time adds
 * to poll wait.
 */
int serial_putc(unsigned char ch);

/**
 * Read stable buffer bytes until length sent or serial_tx refuses; return sent
 * count as16-bit int bit pattern. length0 does not dereference. Caller
 * supplies readable nonwrapping extent and exclusive live serial hold.
 */
int serial_write(const void *buffer, unsigned int length);

#endif /* KOS_SDK_SERIAL_H */
