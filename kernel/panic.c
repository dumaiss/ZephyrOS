/* KonaOS fatal-error path.
 *
 * Prints the clearest available diagnostic through the early console,
 * disables interrupts, and enters the controlled halt loop.
 *
 * Compiled into the _COMMON code segment: panic and its string literals are
 * resident in the permanent common region, so the path can execute without
 * depending on any banked memory.
 */

#include "kernel.h"

/**
 * Print PANIC and optional message, then DI and halt forever. message is
 * borrowed and must remain readable under the current mapping; NULL prints
 * only the prefix and newline. Common-resident code and its own literals
 * survive DAT crossings, but an arbitrary caller string does not gain that
 * guarantee. No cleanup, quiesce or return; DI masks IRQs, not NMI, and the
 * existing writable stack is required.
 */
void panic(const char *message)
{
	early_console_puts("PANIC: ");
	if (message) {
		early_console_puts(message);
	}
	early_console_puts("\r\n");

	__asm__("di");
	for (;;) {
		__asm__("halt");
	}
}
