/*
 * KonaOS Mk2 diagnostic syscall bodies.
 *
 * Diagnostics validate the complete request before any state change.
 * Bank 0 denotes the caller's current page list; other bank values are
 * rejected. I/O refuses mapper ports. Packed diagnostic records and the
 * public errors are shared with abi/kos/diag.h; IRQ counters are copied
 * atomically through irq_diag_counters.
 */

#include "kernel.h"
#include "process.h"

#include "kernel/memory/mk2/pages.h"
#include "kernel/irq/irq_private.h"

#include "diag.h"

/**
 * Shared 64-byte nucleus-owned staging for serialized syscall copy helpers.
 * Consumers bound chunks, supply validated caller ranges and do not retain
 * bytes across calls. Storage survives caller mapping changes; no
 * reentrant/IRQ use.
 */
extern uint8_t kos_user_copy_staging[];

/**
 * Decode two readable borrowed bytes little-endian; no range check, alignment
 * requirement, ownership transfer or state change.
 */
static uint16_t diag_read_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

/* The one Mk2 bank: the caller's own memory. */
#define DIAG_BANK_MAX 0u
#define DIAG_BANK_MASK 0x01u

/**
 * Copy one caller-map byte to stable system out, ignoring bank after caller
 * validates it as zero. Return 1 unconditionally; caller establishes address
 * limit. Shared copy windows are nonreentrant and no fault recovery is
 * implemented.
 */
static uint8_t diag_bank_read(uint8_t bank, uint16_t address, uint8_t *out)
{
	(void)bank;
	kos_pages_copy(kos_caller_map(), address, (const uint8_t *)0,
		       (uint16_t)out, 1u);
	return 1;
}

/**
 * Copy value from stable local storage to one caller-map byte; bank is
 * ignored after validation as zero. Return 1 unconditionally. Caller
 * validates writable address; no fault recovery or IFF change.
 */
static uint8_t diag_bank_write(uint8_t bank, uint16_t address, uint8_t value)
{
	(void)bank;
	kos_pages_copy((const uint8_t *)0, (uint16_t)&value, kos_caller_map(),
		       address, 1u);
	return 1;
}

/**
 * Read a byte at offset in already validated caller page-zero block; no
 * independent bounds check or copy.
 */
static uint8_t diag_block_byte(uint16_t block, uint8_t offset)
{
	return ((const uint8_t *)block)[offset];
}

/**
 * Read a little-endian word at offset in already validated caller block;
 * caller ensures both bytes remain in page-zero window.
 */
static uint16_t diag_block_word(uint16_t block, uint8_t offset)
{
	return diag_read_le16((const uint8_t *)block + offset);
}

/**
 * Validate request, bank=0, reserved=0 and address <= KOS_DIAG_MEM_READ_MAX,
 * then read one byte of caller current mapping. Publish byte or EINVAL; low
 * page-zero inspection is permitted within diagnostic limits. Copy helper
 * does not report runtime failure.
 */
void kos_diag_mem_read(uint16_t block)
{
	uint8_t bank;
	uint8_t reserved;
	uint16_t address;
	uint8_t value;

	if (!kos_syscall_block_ok(block,
				  (uint16_t)sizeof(struct
						   kos_diag_mem_read_args))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	bank = diag_block_byte(block, 0);
	reserved = diag_block_byte(block, 1);
	address = diag_block_word(block, 2);
	if (bank > DIAG_BANK_MAX || reserved != 0 ||
	    address > KOS_DIAG_MEM_READ_MAX) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	if (!diag_bank_read(bank, address, &value)) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	kos_syscall_success(value);
}

/**
 * Validate request, bank=0 and KOS_DIAG_MEM_WRITE_MIN..MAX, then write one
 * caller-map byte. Publish zero or EINVAL; no arbitrary physical-page access
 * is offered.
 */
void kos_diag_mem_write(uint16_t block)
{
	uint8_t bank;
	uint8_t value;
	uint16_t address;

	if (!kos_syscall_block_ok(block,
				  (uint16_t)sizeof(struct
						   kos_diag_mem_write_args))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	bank = diag_block_byte(block, 0);
	value = diag_block_byte(block, 1);
	address = diag_block_word(block, 2);
	if (bank > DIAG_BANK_MAX ||
	    address < KOS_DIAG_MEM_WRITE_MIN ||
	    address > KOS_DIAG_MEM_WRITE_MAX) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	if (!diag_bank_write(bank, address, value)) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	kos_syscall_success(0);
}

/**
 * Validate caller block and port >=10h before raw I/O read, rejecting mapper
 * aliases 00h..0Fh. Publish sampled byte or EINVAL; reading device status may
 * have hardware side effects. No DAT/IFF change.
 */
void kos_diag_io_in(uint16_t block)
{
	struct kos_diag_hw_port request;
	uint8_t port;

	if (!kos_syscall_block_ok(block,
				  (uint16_t)sizeof(struct
						   kos_diag_io_in_args))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	port = diag_block_byte(block, 0);
	if (port < KOS_DIAG_IO_PORT_MIN) {
		kos_syscall_error(KOS_EINVAL); /* latch alias 00h-0Fh */
		return;
	}
	request.port = port;
	request.value = 0;
	kos_syscall_success(kos_diag_hw_in(&request));
}

/**
 * Validate caller block and port >=10h before raw device output. Publish zero
 * or EINVAL; allowed ports can reprogram hardware. No local DAT/IFF change or
 * hardware acknowledgment.
 */
void kos_diag_io_out(uint16_t block)
{
	struct kos_diag_hw_port request;
	uint8_t port;

	if (!kos_syscall_block_ok(block,
				  (uint16_t)sizeof(struct
						   kos_diag_io_out_args))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	port = diag_block_byte(block, 0);
	if (port < KOS_DIAG_IO_PORT_MIN) {
		kos_syscall_error(KOS_EINVAL); /* latch alias 00h-0Fh */
		return;
	}
	request.port = port;
	request.value = diag_block_byte(block, 1);
	kos_diag_hw_out(&request);
	kos_syscall_success(0);
}

/**
 * Publish bank mask 01h in high result byte and current diagnostic bank zero
 * in low byte. Diagnostic bank zero denotes caller mapping, not physical SRAM
 * page zero.
 */
void kos_diag_bank_info(void)
{
	kos_syscall_success(((uint16_t)DIAG_BANK_MASK << 8) | 0u);
}

/**
 * Validate output block then fill fixed size/ABI/common-base fields and
 * atomic IRQ dispatch counters directly in caller page zero. Return record
 * size or EINVAL. Counter snapshot lock belongs to irq_diag_counters; no new
 * mapping is selected.
 */
void kos_diag_system_info(uint16_t block)
{
	uint8_t *record;

	if (!kos_syscall_block_ok(block, KOS_DIAG_SYSTEM_INFO_SIZE)) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	record = (uint8_t *)block;
	record[0] = (uint8_t)KOS_DIAG_SYSTEM_INFO_SIZE;
	record[1] = (uint8_t)KOS_DIAG_SYSTEM_INFO_ABI;
	record[2] = 0u;
	record[3] = 0u;
	record[4] = (uint8_t)(KOS_COMMON_BASE & 0xFFu);
	record[5] = (uint8_t)(KOS_COMMON_BASE >> 8);
	record[6] = 0u;
	record[7] = 0u;
	/*
	 * The executive's dispatch counters, copied by the fixed-core helper:
	 * this body is cold-half code and the image's cold half is the
	 * loaded region, so only the call belongs here.
	 */
	irq_diag_counters(&record[8]);
	kos_syscall_success(KOS_DIAG_SYSTEM_INFO_SIZE);
}
