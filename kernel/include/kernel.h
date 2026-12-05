/*
 * KonaOS kernel interface.
 *
 * Declares the kernel entry, the fatal-error path, and the early serial
 * console.  These are internal implementation details of the KonaOS
 * bring-up; they are not a stable KonaOS ABI.
 */

#ifndef KONAOS_KERNEL_H
#define KONAOS_KERNEL_H

#include "platform.h"

/**
 * Enter once from bootstrap with system DAT, initialized C data, common boot
 * stack and IRQs masked. Initialize ownership and event/RT state before IRQ
 * enable, then load drivers and run the synchronous boot launcher forever.
 * Fatal initialization failures halt; no return or hardware acceptance is
 * implied.
 */
void kernel_main(void);

/**
 * Print a diagnostic through the permanent early console when possible, then
 * DI/HALT forever. message is borrowed and may be null. Output precedes
 * interrupt masking; peripherals and NMI are not all stopped by this routine.
 */
void panic(const char *message);

/**
 * Initialize the resident polled SIO0/B console at 115200 8N1. Caller
 * serializes device initialization; no allocation or mapping change occurs.
 */
void early_console_init(void);
/**
 * Attempt one polled serial character. Caller serializes the SIO path;
 * bounded readiness timeout silently drops the character. No result or
 * delivery acknowledgment is returned.
 */
void early_console_putc(char ch);
/**
 * Attempt each byte of borrowed NUL-terminated s through early_console_putc;
 * null s is ignored. Individual characters may be dropped on readiness
 * timeout. Storage must remain visible for the call.
 */
void early_console_puts(const char *s);

#endif /* KONAOS_KERNEL_H */
