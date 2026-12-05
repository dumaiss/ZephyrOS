/*
 * Diagnostic syscalls validate complete argument blocks before touching
 * state. Memory transfers use kernel/memory/mk2/page_copy.asm and the
 * caller page list; port helpers leave mapping unchanged.
 */

#ifndef KONAOS_KERNEL_SYSCALL_DIAG_H
#define KONAOS_KERNEL_SYSCALL_DIAG_H

#include "kos/diag.h"

/**
 * Return whether addr starts in 0100h..1FFFh and len fits before 2000h
 * without wrap. Zero len still requires an in-window address. This checks
 * arithmetic only; syscall gate supplies caller page zero at system entry 0.
 */
uint8_t kos_syscall_block_ok(uint16_t addr, uint16_t len);
/**
 * Publish HL result, A=0 and carry-clear marker in shared gate result state.
 * Caller owns serialized syscall dispatch; actual CPU registers/flags are
 * installed by assembly return.
 */
void kos_syscall_success(uint16_t result);
/**
 * Publish HL=0, A=err and carry-set marker in shared gate state. err is a
 * positive KOS_E* supplied by caller; no validation or immediate CPU flag
 * change.
 */
void kos_syscall_error(uint8_t err);

/**
 * Capacity of shared syscall staging; callers split larger transfers into at
 * most this many bytes. Copy helpers do not enforce this bound.
 */
#define KOS_SYSCALL_STAGE_SIZE 64u
/**
 * Copy length bytes from validated caller-map user_src into shared staging,
 * returning zero. Caller enforces length <= KOS_SYSCALL_STAGE_SIZE and user
 * range; neither is checked here. Nonreentrant copy windows/staging, no IRQ
 * use; mapping identity includes open zones.
 */
uint8_t kos_syscall_bank_read(uint16_t user_src, uint16_t length);
/**
 * Copy length staging bytes to validated caller-map user_dst, returning zero.
 * Caller bounds length by KOS_SYSCALL_STAGE_SIZE and validates range. Staging
 * must already be filled; shared copy windows forbid reentry/IRQ use.
 */
uint8_t kos_syscall_bank_write(uint16_t user_dst, uint16_t length);
/**
 * Return whether addr starts in 0100h..DFFFh and len fits below E000h without
 * wrap. Zero length still needs valid start; no memory access or page
 * ownership check.
 */
uint8_t kos_syscall_buffer_ok(uint16_t addr, uint16_t len);
/**
 * Ignore addr and return current process page-zero identity for provider
 * buffer ownership. Actual byte translation uses kos_caller_map, including
 * zones; this does not select a mapping.
 */
uint8_t kos_syscall_buffer_bank(uint16_t addr);

/**
 * Validate request, bank=0, reserved=0 and address <= KOS_DIAG_MEM_READ_MAX,
 * then read one byte of caller current mapping. Publish byte or EINVAL; low
 * page-zero inspection is permitted within diagnostic limits. Copy helper
 * does not report runtime failure.
 */
void kos_diag_mem_read(uint16_t block);
/**
 * Validate request, bank=0 and KOS_DIAG_MEM_WRITE_MIN..MAX, then write one
 * caller-map byte. Publish zero or EINVAL; no arbitrary physical-page access
 * is offered.
 */
void kos_diag_mem_write(uint16_t block);
/**
 * Validate caller block and port >=10h before raw I/O read, rejecting mapper
 * aliases 00h..0Fh. Publish sampled byte or EINVAL; reading device status may
 * have hardware side effects. No DAT/IFF change.
 */
void kos_diag_io_in(uint16_t block);
/**
 * Validate caller block and port >=10h before raw device output. Publish zero
 * or EINVAL; allowed ports can reprogram hardware. No local DAT/IFF change or
 * hardware acknowledgment.
 */
void kos_diag_io_out(uint16_t block);
/**
 * Publish bank mask 01h in high result byte and current diagnostic bank zero
 * in low byte. Diagnostic bank zero denotes caller mapping, not physical SRAM
 * page zero.
 */
void kos_diag_bank_info(void);
/**
 * Validate output block then fill fixed size/ABI/common-base fields and
 * atomic IRQ dispatch counters directly in caller page zero. Return record
 * size or EINVAL. Counter snapshot lock belongs to irq_diag_counters; no new
 * mapping is selected.
 */
void kos_diag_system_info(uint16_t block);

/**
 * Two-byte borrowed raw-port request: port then output value. Diagnostics
 * rejects mapper aliases first; assembly reads via stable system pointer. No
 * packed public wire record or ownership transfer.
 */
struct kos_diag_hw_port {
	uint8_t port;
	uint8_t value;
};

/**
 * Read raw eight-bit port from borrowed stable request->port, returning
 * sampled byte in A (sdcccall(1)). Caller rejects 00h..0Fh aliases; helper
 * performs no checks. BC/AF clobbered, HL/DE/IX/IY and alternate registers
 * preserved; no extra stack words, DAT or IFF changes. Device read may have
 * side effects.
 */
uint8_t kos_diag_hw_in(const struct kos_diag_hw_port *port);
/**
 * Write request->value to raw request->port; stable borrowed two-byte request
 * must survive call. Caller rejects mapper aliases. AF/BC/HL clobbered,
 * DE/IX/IY and alternate registers preserved; no extra stack words, DAT/IFF
 * changes or device acknowledgment.
 */
void kos_diag_hw_out(const struct kos_diag_hw_port *port);

#endif /* KONAOS_KERNEL_SYSCALL_DIAG_H */
