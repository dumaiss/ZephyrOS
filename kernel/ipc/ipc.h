/*
 * KonaOS kernel-private IPC interface (kernel/ipc). The substrate itself is
 * fixed-core code: the endpoint table, the call machinery, the descriptor
 * table, the copy resolvers and the IRQ trampoline all execute, and are
 * touched, while the window shows the driver domain. This header declares only
 * what the cold side (the syscall bodies) and the fixed assembly primitives
 * expose. Descriptors retain the syscall gate's saved page-zero identity and
 * the caller's current page list, including its open views. Fixed nucleus
 * state remains visible while domain entries 3-6 are mapped.
 */

#ifndef KONAOS_KERNEL_IPC_IPC_H
#define KONAOS_KERNEL_IPC_IPC_H

#include "kos/ipc.h"
#include "kos/object.h"
#include "kos/types.h"

#include "driver.h"

/**
 * Mk2: the caller's mapping value (its page-0 page), saved by the syscall gate
 * in common state (kernel/memory/mk2/banking.asm).
 */
extern uint8_t kos_gate_saved_latch;
/**
 * Read gate-saved caller page-zero identity; valid during serialized syscall
 * context. This macro does not select a DAT mapping.
 */
#define ipc_gate_latch() (kos_gate_saved_latch)

/**
 * One host-built endpoint record, read from a resident driver container by the
 * loader and installed verbatim. The nucleus validates the entry against the
 * driver window and the number against its table.
 */
struct ipc_endpoint_record {
	uint8_t class;
	uint8_t instance;
	uint8_t version;
	uint8_t flags;
	uint8_t number;    /* host-assigned endpoint number */
	uint16_t entry;    /* absolute driver-domain dispatch address */
	uint16_t bulk_base;
	uint16_t bulk_size;
};

/**
 * Install a borrowed nonnull host record during serialized boot. Copy metadata
 * and bind its bulk extent permanently; reject full/duplicate table with
 * ENOSPC, dispatch outside6000h..DFFFh with EINVAL. Number-zero rejection
 * belongs to the loader, not this function. No allocation or rollback of prior
 * records.
 */
int8_t ipc_install_endpoint(const struct ipc_endpoint_record *record);

/**
 * Return installed flags for number, or zero when absent; zero also describes
 * an installed endpoint with no flags. Loader owns table lifetime.
 */
uint8_t ipc_endpoint_flags(uint8_t number);

/**
 * Loader-owned fixed-core array of resolved endpoint numbers in manifest
 * order, unused tail zero. Overwritten for every image init; driver copies
 * dependencies it retains.
 */
extern uint8_t kos_driver_deps[KOS_IPC_DRIVER_MAX_DEPS];

/**
 * Return borrowed fixed bootstrap bundle; API pointer persists, deps contents
 * are overwritten for each image init. Copy dependency bytes needed after init
 * into driver-owned state.
 */
const struct driver_boot *driver_boot(void);

/**
 * Loader-owned boot-lifetime logical-to-physical domain pages; entry 7 aliases
 * common memory. Allocated pages remain nucleus-owned; IPC maps hot entries
 * temporarily.
 */
extern uint8_t kos_driver_domain[];

/**
 * Run valid entry once on caller common boot stack with domain entries 3..6.
 * boot!=0 additionally captures/masks IRQs and maps domain page 0; restore
 * domain before page 0 and IFF. Return entry A status, without validating
 * address or interpreting failure. arg and code/save storage must survive
 * remaps; init receives bootstrap pointer.
 */
uint8_t ipc_driver_run(uint16_t entry, uint16_t arg, uint8_t boot);

/* --- in-process (nucleus) endpoints ------------------------------------
 *
 * Architecture 4.10: a namespace provider the nucleus serves itself -
 * the ROMFS FILE provider - exports an endpoint like any other; its
 * dispatch entry is a nucleus function address and the call runs in place.
 * The flag bit is nucleus-internal and never comes from a host record. */
#define IPC_EP_NUCLEUS 0x80u

/*
 * The reserved nucleus endpoint range: above every host-assigned driver number
 * (the loader numbers the driver records from 1, bounded by IPC_ENDPOINT_MAX).
 */
#define IPC_EP_NUCLEUS_BASE 0x80u

/**
 * Install nonnull dispatch with reserved nonzero number and only REENTRANT
 * caller flag; any duplicate/capacity/shape failure returns EINVAL. Capture
 * installer cold entries 3..4, so installer and dispatch must share that cold
 * set. Publish stable endpoint and number map only after fields are
 * initialized; no unload.
 */
int8_t ipc_install_nucleus_endpoint(uint8_t number, uint8_t flags,
				    int16_t (*dispatch)(uint8_t handle,
							uint8_t object,
							struct kos_ipc_frame *frame));

/**
 * Set serialized nucleus handle/object identity around one endpoint dispatch
 * and reset both to zero afterward. Return signed status; completed invocation
 * writes frame->status, early refusal need not. Does not save an ancestor
 * identity, capture a descriptor or stage frame; caller owns visible nonnull
 * frame and outermost identity lifetime.
 */
int16_t ipc_call_object(uint8_t endpoint, uint8_t object, uint8_t handle,
			struct kos_ipc_frame *frame);

/**
 * Dispatch prevalidated page-zero args to resolved endpoint/object. Clear
 * descriptors, optionally capture one caller buffer, stamp frame desc and
 * expose argument address for borrow overlap checks. Descriptor refusal writes
 * args->status=EINVAL only. Completed invocation writes frame.status; endpoint
 * early refusal may not. Always write args->status after attempted dispatch,
 * reset object/borrow-argument identity and clear descriptors. Return signed
 * primary status published carry-clear by syscall; both status fields are
 * distinct.
 */
int16_t ipc_syscall_call_object(struct kos_ipc_call_args *args,
				uint8_t endpoint, uint8_t object);

/* --- nucleus-side calls -------------------------------------------------- */

/**
 * Serialized outermost nucleus call: copy nonnull frame through global fixed
 * call_frame and copy reply back. Return EINVAL for NULL, otherwise endpoint
 * status and always set returned frame->status, including dispatch refusal.
 * Incoming desc is retained, not forced to NONE; descriptor-less callers
 * initialize it. No caller descriptor is captured; shared frame is not
 * nested-safe.
 */
int16_t ipc_nucleus_call(uint8_t handle, struct kos_ipc_frame *frame);

/**
 * Use gate-saved caller page-zero identity to capture nonempty addr/length/dir
 * for the serialized outermost staged call. Return descriptor/endpoint status
 * and copy reply per ipc_nucleus_call_desc; no independent ownership transfer.
 */
int16_t ipc_nucleus_call_gate(uint8_t handle, struct kos_ipc_frame *frame,
			      uint16_t addr, uint16_t length, uint8_t dir);

/**
 * Serialized outermost FILE/provider call through borrowed stable page list
 * map (NULL means direct nucleus memory). Reject NULL frame or
 * length>KOS_IPC_DESC_MAX. Nonzero length installs OUT descriptor 0; zero
 * length retains incoming frame desc, so descriptor-less callers set NONE.
 * Stage globally, dispatch object/handle, copy reply/status back and clear
 * descriptors. No concurrent/nested shared-frame lifetime is permitted; caller
 * validates map/address extent.
 */
int16_t ipc_nucleus_call_pages(uint8_t endpoint, uint8_t object,
			       uint8_t handle, struct kos_ipc_frame *frame,
			       const uint8_t *map, uint16_t addr,
			       uint16_t length);

/**
 * Copy length<=KOS_SYSCALL_STAGE_SIZE bytes from nucleus-owned
 * kos_user_copy_staging to live OUT descriptor at offset. Caller prevalidates
 * staging capacity and fills bytes first; api_copy validates
 * descriptor/destination range only. Return length or EBUSY/EINVAL. Shared
 * staging is serialized, not common-resident.
 */
int16_t ipc_nucleus_copy_out(uint8_t desc, uint16_t offset, uint16_t length);

#endif /* KONAOS_KERNEL_IPC_IPC_H */
