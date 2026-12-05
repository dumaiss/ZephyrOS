/*
 * Driver boot segment. ipc_driver_run masks IRQs and maps driver-domain page
 * zero plus hot entries 3-6 while fixed nucleus entries 1-2 and common stack
 * remain visible. The loader invokes this entry once before hot init; code and
 * data use their host-assigned logical addresses. Peripheral programming is
 * owned by this driver, with no process handle or caller descriptor lifetime.
 */

#include "hardware.h"

#include "sio.h"

extern void sio0b_write_ctrl(uint8_t value);

/**
 * Reset SIO0/B then apply channel setup once under masked boot-domain mapping;
 * no bootstrap API or result. Runtime exclusive release uses restore helper
 * instead. Caller owns physical channel and initialization ordering.
 */
void sio0b_hw_init(void)
{
	/*
	 * Same documented sequence as the early console; idempotent. The setup after
	 * the reset is the hot segment's, which the end of an exclusive hold reruns.
	 */
	sio0b_write_ctrl(KOS_SIO_WR0_CHANNEL_RESET);
	sio0b_setup();
}

/**
 * Boot-only wrapper for SIO0/B channel programming; caller supplies masked
 * boot-domain mapping/common stack. No bootstrap table is used and no status
 * is returned.
 */
void sio_boot_entry(void)
{
	sio0b_hw_init();
}
