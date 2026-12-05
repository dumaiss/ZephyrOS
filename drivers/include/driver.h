/*
 * Resident-driver bootstrap interface. The loader allocates nucleus-owned
 * physical domain pages and installs endpoints/publications/dependencies
 * before init. Runtime IPC temporarily maps domain entries 3-6; outer calls
 * select the fixed driver stack and nested driver calls reuse it. Boot
 * additionally maps domain page zero with IRQs masked on the common boot
 * stack. Fixed nucleus callbacks stay visible. Drivers import no kernel
 * symbols; the bootstrap table and resolved peer numbers are their only
 * nucleus interface. Table order is ABI-stable and has no version field.
 * Pack/link validation selects matching producers. Descriptor capture belongs
 * to outer syscall/nucleus calls; nested peers consume ancestor descriptors.
 * Fixed global frames, descriptors, bulk span and borrow state require
 * serialized lifetimes. Callback-specific refusals and mapping restrictions
 * are stated at each field below.
 */

#ifndef KONAOS_IPC_H
#define KONAOS_IPC_H

#include "kos/ipc.h"
#include "kos/types.h"

/*
 * Bound of the resolved dependency array the loader installs
 * (MOD_MAX_DEPENDENCIES, formats/include/mod.h).
 */
#define KOS_IPC_DRIVER_MAX_DEPS 8u

/*
 * The logical IRQ sources a resident driver may claim with `irq_claim` (the
 * executive's irq_source_t numbering, kernel/include/irq_types.h). A source id
 * is not a vector byte: the platform wiring is kernel data.
 */
#define KOS_IRQ_CTC0   0u
#define KOS_IRQ_CTC1   1u
#define KOS_IRQ_CTC2   2u
#define KOS_IRQ_CTC3   3u
#define KOS_IRQ_SIO0   4u
#define KOS_IRQ_SIO1   5u
#define KOS_IRQ_VDP_FF 6u

/**
 * Public module callback table, ordered packed 16-bit function pointers and no
 * version field. Nucleus owns immutable fixed-core table; drivers borrow for
 * image lifetime. Field contracts below govern descriptors, mapping and IRQ
 * restrictions; declaration order is ABI-stable.
 */
struct driver_api {

	/**
	 * Synchronously set frame op and invoke dependency_ref using borrowed nonnull
	 * visible frame. Return signed provider result, EINVAL for absent endpoint,
	 * EBUSY for IRQ/span or nonreentrant busy endpoint, ENOSPC nesting limit.
	 * IRQ/span refuses before frame mutation; other early refusal may leave
	 * frame.status unchanged, completed dispatch writes it. Nested driver peers
	 * share domain and ancestor descriptor lifetimes.
	 */
	int16_t (*call)(uint8_t dependency_ref, uint8_t op,
			struct kos_ipc_frame *frame);

	/**
	 * Copy nonempty length from live IN descriptor at offset into borrowed
	 * writable dst. Return length, EBUSY in IRQ/page-zero span, EINVAL for
	 * dead/wrong-direction descriptor, offset/length outside captured range or
	 * invalid driver-side extent. Destination stays visible for private-stack
	 * copy-window helper; outer capture owns descriptor lifetime.
	 */
	int16_t (*copy_in)(uint8_t desc, uint16_t offset, uint16_t dst,
			   uint16_t length);

	/**
	 * Copy nonempty length from borrowed readable src into live OUT descriptor at
	 * offset. Return length, EBUSY in IRQ/page-zero span, EINVAL for
	 * dead/wrong-direction descriptor, offset/length outside captured range or
	 * invalid driver-side extent. Source remains visible throughout private-stack
	 * copy-window operation; no ownership transfer.
	 */
	int16_t (*copy_out)(uint8_t desc, uint16_t offset, uint16_t src,
			    uint16_t length);

	/**
	 * Move nonempty src/dst within the current domain using direct page-copy
	 * semantics; IRQ returns EBUSY, in_driver_window refusal EINVAL. Return
	 * length after copy. The hot-range predicate uses wrapped 16-bit ends and
	 * does not fully validate ranges; caller supplies nonwrapping6000h..DFFFh
	 * extents. A bulk span is not independently refused here.
	 */
	int16_t (*move)(uint16_t src, uint16_t dst, uint16_t length);

	/**
	 * Copy current endpoint-owned bulk offset/length to dst; EBUSY in IRQ/span,
	 * EINVAL for absent/out-of-bulk or in_driver_window refusal, otherwise
	 * length. Caller provides nonwrapping hot destination: in_driver_window alone
	 * does not enforce it. Temporary copy mappings are restored by
	 * kos_driver_copy.
	 */
	int16_t (*bulk_read)(uint16_t offset, uint16_t dst, uint16_t length);

	/**
	 * Copy src into current endpoint-owned bulk offset/length; EBUSY in IRQ/span,
	 * EINVAL for bulk/predicate refusal, otherwise length. Caller supplies
	 * nonwrapping hot source; wrapped-end hot predicate is incomplete. Endpoint
	 * bulk ownership is not transferred.
	 */
	int16_t (*bulk_write)(uint16_t offset, uint16_t src, uint16_t length);

	/**
	 * Attempt one common-resident early-console byte; bounded transmitter timeout
	 * can silently drop it. No result, allocation or descriptor access;
	 * independent of resident console ownership.
	 */
	void (*console_putc)(uint8_t byte);

	/**
	 * Sample SIO0/B RR0 and return 1 when RX data is available, else 0; no byte
	 * is consumed. This directly accesses the early-console channel.
	 */
	int8_t (*console_poll)(void);

	/**
	 * Read SIO0/B data unconditionally and return its byte as int8_t. Caller
	 * polls first; high-bit bytes appear negative in this callback type. No
	 * readiness check.
	 */
	int8_t (*console_getc)(void);

	/**
	 * Claim source with handler in 6000h..DFFFh and arbitrary context. Invalid
	 * source/entry returns EINVAL, occupied source or executive refusal EBUSY.
	 * Publish entry/context before executive claim; failed claim clears entry
	 * only. Caller serializes ownership and keeps code/context resident; no
	 * per-process cleanup.
	 */
	int8_t (*irq_claim)(uint8_t source, uint16_t handler,
			    uint16_t context);

	/**
	 * Release executive source and clear driver entry/context on success. Invalid
	 * source or executive refusal returns ENOENT; no owner identity check is
	 * added here. Handler must not be executing when its storage is repurposed.
	 */
	int8_t (*irq_release)(uint8_t source);

	/**
	 * Post sub through event engine using interrupted/foreground identity. Ignore
	 * foreground posts inside a bulk span; IRQ posts may proceed because that
	 * span belongs to interrupted code. Invalid subscription handling belongs to
	 * event engine; no queue delivery occurs here.
	 */
	void (*event_post)(uint16_t sub);

	/**
	 * Map driver-domain page zero at system entry 0, saving prior page. Return 0
	 * or EBUSY for IRQ, live borrow or already-open span. Caller code/stack stays
	 * in hot/fixed/common storage; caller page-zero frame/buffers unavailable
	 * until bulk_unmap. Restricted call/copy/bulk callbacks refuse while open;
	 * foreground event_post ignored. Close before dispatch return; leaked span is
	 * forced closed/counted.
	 */
	int16_t (*bulk_map)(void);

	/**
	 * If a span is open, restore saved entry 0 before clearing open flag; closed
	 * span is a no-op. Fixed code/common or fixed stack and saved mapping remain
	 * visible through restore. No IRQ state change or failure result.
	 */
	void (*bulk_unmap)(void);

	/**
	 * Copy endpoint-owned bulk offset bulk directly to OUT descriptor id at
	 * offset. Return EBUSY in IRQ/span, EINVAL for unavailable
	 * descriptor/direction/bulk/range, else length and increment copy counter.
	 * Borrowed descriptor/map remain owned by outer capture; private copy stack
	 * restores domain windows.
	 */
	int16_t (*bulk_copy_out)(uint8_t desc, uint16_t offset, uint16_t bulk,
				 uint16_t length);

	/**
	 * Lend nonempty live descriptor slice at offset in dir from caller page zero,
	 * clamped to descriptor/page boundary. Return borrowed address or NULL for
	 * IRQ/span/existing borrow, invalid direction/identity/range or overlap with
	 * argument block including five-byte receiver prefix. len is required
	 * writable pointer, written only on success. No mapping change; release or
	 * taking dispatch return invalidates address. Caller must not use lent bytes
	 * after lifetime ends.
	 */
	uint8_t *(*borrow)(uint8_t desc, uint16_t offset, uint16_t length,
			   uint8_t dir, uint16_t *len);

	/**
	 * Invalidate the single global borrow by clearing its length; no mapping
	 * change, memory copy or owner check. Driver must stop using lent address
	 * before release.
	 */
	void (*borrow_release)(void);

	/**
	 * Return addr when dir and entire addr/length lie within live borrow,
	 * otherwise NULL. Zero length is accepted at its endpoint. Validation does
	 * not extend borrow lifetime or grant ownership.
	 */
	uint8_t *(*borrowed)(uint16_t addr, uint16_t length, uint8_t dir);
};

/*
 * The lowest address a borrow lends: the device receive keeps a packet header
 * in the five bytes below its buffer for the packet's duration
 * (drivers/ioc/ioc_io.asm), and those must be the caller's bytes, never its
 * page-0 entry stubs (0000h-00FFh).
 */
#define KOS_IPC_BORROW_BASE 0x0105u

/**
 * Module-facing packed init bundle with stable field order. Nucleus owns
 * permanent api table and fixed bundle. deps points to mutable manifest-order
 * endpoint numbers, unused tail zero, overwritten for each image init; drivers
 * copy values retained afterward. Neither pointer transfers ownership.
 */
struct driver_boot {
	const struct driver_api *api;
	const uint8_t *deps;
};

/*
 * The container's init entry: `uint8_t init(const struct driver_boot *)`,
 * returning 0 when the driver is initialized. A non-zero status is an explicit
 * boot failure: the loader refuses the image and the nucleus stops on the
 * early console (5.3).
 */
typedef uint8_t (*driver_init_fn)(const struct driver_boot *boot);

/**
 * Copy count bytes forward from borrowed readable src to writable dst. Caller
 * validates visible extents and avoids overlap requiring backward copy. count
 * 0 touches no bytes; no failure/ownership transfer. SDCC helper consumes
 * stack count and clobbers AF/BC/DE/HL, preserving IX/IY as documented in
 * drivers/runtime/sdcc_indirect_calls.asm. No whole-call timing bound is
 * promised.
 */
void kos_block_copy(void *dst, const void *src, uint16_t count);

#endif /* KONAOS_IPC_H */
