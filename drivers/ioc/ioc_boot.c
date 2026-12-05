/*
 * Driver boot segment. ipc_driver_run masks IRQs and maps driver-domain page
 * zero plus hot entries 3-6 while fixed nucleus entries 1-2 and common stack
 * remain visible. The loader invokes this entry once before hot init; code and
 * data use their host-assigned logical addresses. Peripheral programming is
 * owned by this driver, with no process handle or caller descriptor lifetime.
 */

#include "hardware.h"

#include "ioc_driver.h"

/*
 * The read-path instrument's second clock channel: only this build has
 * anything to program here, and the boot segment wants the clock alone
 * (drivers/include/ioc_phases_clock.h).
 */
#include "ioc_phases_clock.h"

extern uint8_t ioc_io_status_sample(void);
extern void ioc_io_ctrl_write(uint8_t value);
extern void ioc_io_bulk_init(void);
extern uint8_t ioc_io_irq_save_disable(void);
extern void ioc_io_irq_restore(uint8_t token);

/**
 * Program command SIO1/B reset/registers and bulk SIO1/A setup once under
 * masked boot-domain entry. Leave command RX disabled, bulk RX enabled without
 * Hunt, IRQ/WAIT off and TX idle. Optional measurement programs owned CTC1. No
 * result/boot API; hot LINK_SYNC handles runtime recovery without
 * reprogramming whole channel.
 */
void ioc_hw_init(void)
{
	/*
	 * The command lane's one and only channel reset: after this, ordinary
	 * transactions never touch synchronisation state.
	 */
	ioc_io_ctrl_write(KOS_IOC_WR0_RESET_CHANNEL);

	/*
	 * WR1: no interrupts, no WAIT/DMA.
	 */
	ioc_io_ctrl_write(KOS_SIO_WR_SELECT_WR1);
	ioc_io_ctrl_write(KOS_IOC_WR1_INT_WAIT_OFF);

	/*
	 * WR4: External Sync, x1 clock.
	 */
	ioc_io_ctrl_write(KOS_SIO_WR_SELECT_WR4);
	ioc_io_ctrl_write(KOS_IOC_WR4_EXTSYNC_X1);

	/*
	 * WR7: FFh underrun fill (never the A5 packet marker).
	 */
	ioc_io_ctrl_write(KOS_IOC_WR_SELECT_WR7);
	ioc_io_ctrl_write(KOS_IOC_WR7_UNDERRUN_FILL);

	/*
	 * WR3: receiver disabled; no character boundary exists yet.
	 */
	ioc_io_ctrl_write(KOS_SIO_WR_SELECT_WR3);
	ioc_io_ctrl_write(KOS_IOC_WR3_RX_OFF);

	/*
	 * WR5: 8-bit TX enabled, RTS inactive.
	 */
	ioc_io_ctrl_write(KOS_SIO_WR_SELECT_WR5);
	ioc_io_ctrl_write(KOS_IOC_WR5_TX_RTS_OFF);

	/*
	 * The bulk lane is programmed once here too, in module-owned assembly:
	 * channel reset, External Sync x1, AAh fill, receiver left enabled without
	 * Hunt, transmitter idle. The first verified bulk read enters Hunt exactly
	 * once; after that the boundary is never disturbed.
	 */
	ioc_io_bulk_init();

#if KOS_IOC_PHASES
	/*
	 * The read-path instrument's free-running reference channel. It belongs in a
	 * boot segment: the channel is the instrument's own (no shipped image
	 * programs channel 1) and a warm reboot stops every channel, and then re-runs
	 * this programming.
	 */
	ioc_phases_ctc1_init();
#endif
}

/**
 * Run one-time command/bulk lane programming under masked boot-domain
 * mapping/common stack. Optional KOS_IOC_PHASES also starts owned CTC1
 * reference; no bootstrap API call or return status.
 */
void ioc_boot_entry(void)
{
	ioc_hw_init();
}
