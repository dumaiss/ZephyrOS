/*
 * KonaOS extended-memory syscall drivers (kernel-private interface).
 *
 * The stable numbers and packed argument blocks are the public native ABI
 * (abi/kos/xmem.h, abi/kos/seg.h); this header is the private seam between
 * the syscall dispatcher (kernel/syscall.c), the driver bodies
 * (kernel/syscall/xmem.c) and the process teardown that releases a pid's
 * objects (kernel/process/process.c).
 */

#ifndef KONAOS_KERNEL_SYSCALL_XMEM_H
#define KONAOS_KERNEL_SYSCALL_XMEM_H

#include "kos/types.h"
#include "kos/xmem.h"

/**
 * Route view prepare/release and XMEM/segment-info requests to validating
 * bodies. Reserved/unrecognized number publishes ENOSYS, including retired
 * map operations. No local mapping or allocation; each selected body owns
 * result state.
 */
void kos_xmem_dispatch(uint8_t number, uint16_t block);

/*
 * Create a loader-owned segment object for the selected process. The
 * page-list contract and failure codes are specified below.
 */
/**
 * Loader-only segment allocation for supported pid/id/kind/zone/nonzero size.
 * Return zero, -EINVAL or -ENOSPC with nothing held on failure; on success
 * copy allocated page ids into writable pages (at least eight bytes,
 * common/stack across cold-set crossing). Store SEGMENT metadata; no
 * duplicate-id or full zone-fit validation here, because loader validates
 * rows. Segment pages live until process teardown.
 */
int kos_xmem_segment_alloc(uint8_t pid, uint8_t id, uint8_t kind,
			   uint8_t zone, uint16_t size, uint8_t *pages);

/**
 * Resolve owned CODE segment, validate declared CODE zone/width and obtain
 * free view. Build zone-width pages from segment followed by home backing;
 * publish pinned OPEN|CODE generation and return view id. Return
 * -EINVAL/-ENOSPC before publication on refusal. This is a persistent
 * descriptor pin, not an active CODE invocation or immediate DAT remap.
 */
int kos_xmem_code_view(uint8_t pid, uint8_t id);

/**
 * Return physical SRAM page for live owned handle and in-range object page;
 * otherwise zero sentinel. Borrowed value remains valid only while object
 * survives. Used to validate personality list before abandoning object
 * ownership; no DAT write.
 */
uint8_t kos_xmem_page(uint16_t handle, uint8_t page, uint8_t pid);

/**
 * Validate eight page records and resolve caller-owned SRAM pages before
 * irreversible takeover. Invalid block/list/count/reserved/handle/page or
 * entry push overlap with fixed switch returns EINVAL. After DI, reset RT
 * routing, attempt IOC RT release and sound reset without checking IPC
 * statuses, stop all CTC channels and call fixed switch. Accepted handoff
 * abandons process/object/driver state in place and never returns; no
 * rollback or returning-personality bridge exists.
 */
void kos_personality_enter(uint16_t block);

/**
 * Drop every live object owned by pid, leaving other pids untouched. Teardown
 * must first invalidate that pid views/activations and arrange that its
 * mapping is abandoned. No live-map restoration or provider/device close is
 * performed.
 */
void kos_xmem_release_process(uint8_t pid);

#endif /* KONAOS_KERNEL_SYSCALL_XMEM_H */
