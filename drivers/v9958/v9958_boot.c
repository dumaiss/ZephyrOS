/*
 * Driver boot segment. ipc_driver_run masks IRQs and maps driver-domain page
 * zero plus hot entries 3-6 while fixed nucleus entries 1-2 and common stack
 * remain visible. The loader invokes this entry once before hot init; code and
 * data use their host-assigned logical addresses. Peripheral programming is
 * owned by this driver, with no process handle or caller descriptor lifetime.
 */

#include "kos/protocol.h"

#include "v9958_driver.h"

/**
 * Boot-segment diagnostic marker set to 1 on entry. Driver image owns
 * lifetime; no hardware acceptance or reset-completion guarantee.
 */
volatile uint8_t v9958_boot_runs;

/**
 * Set boot marker to 1 and invoke initial display bring-up, ignoring its
 * result. Caller supplies masked boot-domain mapping/common stack and
 * initialized image/BSS; no bootstrap API or retained caller pointer.
 */
void v9958_boot_entry(void)
{
	v9958_boot_runs = 1u;
	(void)v9958_display_bringup();
}
