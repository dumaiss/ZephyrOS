/* Production CTC owner: the logical-source to Zephyr-80 hardware
 * quiesce mapping.
 *
 * platform_irq_quiesce() stops the channel an unclaimed interrupt arrived
 * on.  Channel 2 is the resident timer driver's tick and channel 3 its
 * event timer - an application that subscribed to device events must
 * not leave its event timer armed after handle release; the timer driver
 * stops channel 3 itself, and unclaimed interrupts reach this backstop.
 * Channel 0's
 * start/stop programming is acceptance-only and lives with the suite that
 * needs it (tests/target/ipc/irqx.c); no production image declares it.
 * The ports are the *physical*
 * channels (hardware.h: channel 1 answers 42h, channel 2 answers 41h), so
 * a quiesce writes the channel the interrupt vectors for, not the address
 * that looks like its number.
 *
 * platform_ctc_quiesce_all() is the personality handoff backstop: the CTC
 * is not reset by changing CPU mapping, so channels must be stopped before
 * the new execution environment takes control.  All four physical channels
 * are stopped by their own ports,
 * including channel 1, which no KonaOS image programs - each quiesce writes one
 * reset control word, and a channel left armed by another
 * agent must not interrupt the boot.
 */

#include "hardware.h"

#include "kernel/irq/irq_private.h"

/**
 * Physical CTC channel 0 I/O alias, used by quiesce; port wiring is defined in
 * hardware.h.
 */
static __sfr __at KOS_CTC0_PORT kos_ctc0;
/**
 * Physical CTC channel 1 alias, used by unconditional handoff quiesce.
 */
static __sfr __at KOS_CTC1_PORT kos_ctc1;
/**
 * Physical CTC channel 2 alias, the timer tick source; physical port is 41h.
 */
static __sfr __at KOS_CTC2_PORT kos_ctc2;
/**
 * Physical CTC channel 3 alias, the timer event source.
 */
static __sfr __at KOS_CTC3_PORT kos_ctc3;

/**
 * Reset only unclaimed CTC0/2/3 sources by their physical channel ports. Other
 * sources, including CTC1 and SIO, receive no write. Runs in fixed system
 * context from IRQ dispatch; no CPU IFF change or return status.
 */
void platform_irq_quiesce(irq_source_t source)
{
	if (source == IRQ_CTC0) {
		kos_ctc0 = KOS_CTC_RESET;
	} else if (source == IRQ_CTC2) {
		kos_ctc2 = KOS_CTC_RESET;
	} else if (source == IRQ_CTC3) {
		kos_ctc3 = KOS_CTC_RESET;
	}
}

/**
 * Reset all four physical CTC channels for personality takeover. Caller
 * serializes hardware ownership and masks interrupts as required by handoff;
 * this routine changes no CPU IFF and reports no hardware acknowledgement.
 */
void platform_ctc_quiesce_all(void)
{
	kos_ctc0 = KOS_CTC_RESET;
	kos_ctc1 = KOS_CTC_RESET;
	kos_ctc2 = KOS_CTC_RESET;
	kos_ctc3 = KOS_CTC_RESET;
}
