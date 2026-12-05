/*
 * Driver boot segment. ipc_driver_run masks IRQs and maps driver-domain page
 * zero plus hot entries 3-6 while fixed nucleus entries 1-2 and common stack
 * remain visible. The loader invokes this entry once before hot init; code and
 * data use their host-assigned logical addresses. Peripheral programming is
 * owned by this driver, with no process handle or caller descriptor lifetime.
 */

#include "hardware.h"

/**
 * The vector register (shared, reached through channel 0's port) and the
 * timer's own channel, physical channel 2 at port 41h.
 */
static __sfr __at KOS_CTC0_PORT timer_ctc0_port;
/**
 * CTC channel port binding; timer owns programming/status under its boot and
 * masked event paths. Physical crossed channel wiring is defined by
 * hardware.h.
 */
static __sfr __at KOS_CTC2_PORT timer_ctc2_port;
/**
 * CTC channel port binding; timer owns programming/status under its boot and
 * masked event paths. Physical crossed channel wiring is defined by
 * hardware.h.
 */
static __sfr __at KOS_CTC3_PORT timer_ctc3_port;

/**
 * Program boot-owned CTC2 tick and reset CTC3 event channel once with masked
 * boot mapping. No IRQ claim occurs here; hot init installs handlers later.
 */
void timer_boot_entry(void)
{
	timer_ctc3_port = KOS_CTC_RESET;
	timer_ctc2_port = KOS_CTC_RESET;
	timer_ctc0_port = KOS_CTC0_VECTOR_BASE;
	timer_ctc2_port = KOS_CTC2_CONTROL_TIMER;
	timer_ctc2_port = KOS_CTC2_TIME_CONSTANT;
}
