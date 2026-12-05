/* KonaOS page ownership on the Zephyr-80 Mk2 board (kernel-private).
 *
 * Architecture 2.7.6: the nucleus owns the 8 KiB SRAM pages one by one.
 * Every page has one owner - free, the nucleus, or a process - and a
 * process's memory is a set of pages: its primary pages (one DAT image,
 * _kos_dat_images[pid]) and the pages of its extended-memory objects.
 * ROM pages are never allocated; the nucleus's pages (the common page, the
 * page-0 images, its code and data) are reserved at init from a list the
 * build provides.
 *
 * Bytes move between pages through the system copy windows
 * (kernel/memory/mk2/page_copy.asm): a "map" is a page list indexed by
 * address >> 13 - a DAT image for a logical address, an object's pages for
 * an object offset - so one copy can cross page boundaries on both sides.
 */

#ifndef KONAOS_KERNEL_MEMORY_MK2_PAGES_H
#define KONAOS_KERNEL_MEMORY_MK2_PAGES_H

#include "kos/types.h"
#include "hardware.h"
#include "memory.h"

/* --- the allocator (pages.c) --------------------------------------------- */

/* One owner byte per SRAM page: KOS_PAGE_OWNER_FREE, KOS_PAGE_OWNER_NUCLEUS
 * or pid + 1. */
#define KOS_PAGE_OWNER_FREE    0x00u
#define KOS_PAGE_OWNER_NUCLEUS 0x80u

/**
 * Allocator pid encoding whose pid+1 is KOS_PAGE_OWNER_NUCLEUS. Reserved for
 * nucleus/driver-domain allocations, not a process-table slot.
 */
#define KOS_PAGE_PID_NUCLEUS   (KOS_PAGE_OWNER_NUCLEUS - 1u)

/**
 * Allocator-owned byte per SRAM physical page, indexed by page-
 * KOS_DAT_SRAM_FIRST. FREE=0, NUCLEUS=80h, otherwise pid+1. Readable for
 * accounting; only allocator mutations keep its private free count coherent.
 * Kernel lifetime, system context, serialized non-IRQ access.
 */
extern uint8_t kos_page_owner[KOS_DAT_SRAM_PAGES];

/**
 * Initialize all SRAM ownership, then reserve valid distinct pages in borrowed
 * zero-terminated nucleus. ROM/invalid entries are ignored. Startup-only
 * system-context call; no allocation, IRQ use or failure return.
 */
void kos_pages_init(const uint8_t *nucleus);

/**
 * Allocate count>0 pages lowest-free-first for pid, writing count bytes to
 * borrowed pages. Returns 0, -KOS_EINVAL for zero count or encoded
 * owner>NUCLEUS, -KOS_ENOSPC for capacity; checked errors leave state/output
 * unchanged. Caller validates pid (pid+1 wraps at 255), supplies storage and
 * serializes allocator use outside IRQs. Success transfers ownership until
 * free/release; neither maps nor zeroes pages.
 */
int kos_pages_alloc(uint8_t pid, uint8_t count, uint8_t *pages);

/**
 * Release count entries of borrowed pages only when valid SRAM pages owned by
 * pid+1; other/duplicate entries are ignored. Caller first removes all
 * mappings/objects referring to them and supplies a valid owner pid.
 * Serialized system-context lifecycle call, no IRQ use or status.
 */
void kos_pages_free(uint8_t pid, const uint8_t *pages, uint8_t count);

/**
 * Release every SRAM page encoded pid+1 and return the count. Caller supplies
 * valid pid and invalidates all views/maps first; serialized system-context
 * teardown only, without driver notification or DAT changes.
 */
uint8_t kos_pages_release(uint8_t pid);

/* --- moving bytes (page_copy.asm) ---------------------------------------- */

#define KOS_PAGE_ZEROES 0x80u /* page_copy.asm: zero-fill the chunk     */
#define KOS_PAGE_DIRECT 0xFFu

/**
 * Kernel-owned borrowed 8-byte packed request consumed synchronously by
 * assembly; SDCC size assertion pins layout. src_page/dst_page select physical
 * pages or DIRECT; src may be ZEROES. src/dst are offsets for pages, full
 * nucleus addresses for DIRECT. length is 1..2000h within both physical pages;
 * direct addresses/request/stack stay outside both copy windows. No overlap-
 * safe memmove guarantee.
 */
struct kos_page_copy_req {
	uint8_t  src_page;
	uint8_t  dst_page;
	uint16_t src;
	uint16_t dst;
	uint16_t length;
};

#if defined(__SDCC)
_Static_assert(sizeof(struct kos_page_copy_req) == 8,
	       "the page copy request must be 8 packed bytes");
#endif

/**
 * Move or zero one validated nonzero chunk described by borrowed req. System
 * context; req, code and stack remain visible outside entries 5/6. No
 * range/page validation or returned error. Remaps copy windows as needed and
 * leaves them changed; caller owns their serialized use. Runs under caller
 * IFF; not IRQ/reentrant. ZEROES with length=0 is invalid even though ordinary
 * fast copy checks zero.
 */
void kos_page_copy(const struct kos_page_copy_req *req);

/**
 * Copy length bytes between page-list addresses, splitting at either page
 * boundary; length=0 is a no-op. NULL map means direct nucleus address outside
 * copy windows. Borrowed maps and direct buffers remain readable/writable in
 * system context; caller validates lengths, capacities and overlap
 * requirements. Shared scratch/windows forbid reentrancy and IRQ use. Leaves
 * copy windows changed; preserves caller IFF, removes stack arguments.
 */
void kos_pages_copy(const uint8_t *src_map, uint16_t src,
		    const uint8_t *dst_map, uint16_t dst, uint16_t length);

/**
 * Zero length bytes at dst through borrowed dst_map, NULL for a direct nucleus
 * address; zero length is a no-op. Same validation, fixed scratch/window
 * exclusivity, stack/mapping and IFF requirements as kos_pages_copy. No
 * returned status or page ownership change.
 */
void kos_pages_zero(const uint8_t *dst_map, uint16_t dst, uint16_t length);

/**
 * Page-list copy with the same validated range and zero-length rules as
 * kos_pages_copy. Consumes stack arguments before saving caller SP, switches
 * to private fixed stack, saves/restores both copy windows mirror-first, then
 * restores caller SP. Allows a driver stack in the windows, but request
 * maps/direct buffers must survive remaps. Serialized, non-IRQ, nonreentrant;
 * caller IFF retained.
 */
void kos_driver_copy(const uint8_t *src_map, uint16_t src,
		     const uint8_t *dst_map, uint16_t dst, uint16_t length);

/* --- system entries (dat_map.asm, cold_call.asm; fixed) ----------------- */

/**
 * Encode first system entry in low byte and count in high byte. Caller
 * guarantees count 1..8 and first+count<=8; no runtime validation.
 * Save/restore does not own the underlying pages.
 */
#define KOS_DAT_SPAN(first, count) \
	((uint16_t)((uint16_t)(first) | ((uint16_t)(count) << 8)))
/**
 * Required save-buffer bytes: first, count, then count mirror page values.
 * Caller retains this storage until matching restoration.
 */
#define KOS_DAT_SAVE_SIZE(count) (2u + (count))

/**
 * Borrow want[count] and write KOS_DAT_SAVE_SIZE(count) bytes to save, then
 * install span only when mirrors differ; returns 1 when written, 0 if already
 * equal. Caller validates span/pages and keeps code, stack, lists and save
 * outside remapped entries. System context, serialized ownership; caller IFF
 * unchanged, NMI must not remap. Saves before any write and always uses
 * mirror-before-OUT.
 */
uint8_t kos_dat_span_enter(const uint8_t *want, uint16_t span, uint8_t *save);
/**
 * Same storage, mapping and ownership contract as kos_dat_span_enter; always
 * writes and returns 1 even when mirrors compare equal. Use when interrupted
 * between a mirror write and OUT, because equality then does not prove
 * hardware state. No range validation or IRQ-state change.
 */
uint8_t kos_dat_span_force(const uint8_t *want, uint16_t span, uint8_t *save);

/**
 * Restore every page recorded in borrowed save, including when mirrors already
 * match. Caller supplies valid saved span and keeps code/stack/save outside
 * it. System context; caller IFF unchanged, no validation or recoverable
 * errors. Each mirror precedes its OUT.
 */
void kos_dat_span_restore(const uint8_t *save);

/**
 * One-way SYS_PERSONALITY takeover with borrowed eight-page list and entry.
 * Requires IRQ/NMI sources stopped and IRQs masked, validated mapping and
 * writable entry-2 bytes outside this routine. Installs running pages in copy
 * windows, loads working DAT, sets IM1, writes OUT at entry-2 and jumps there;
 * next fetch is entry in personality mapping. Pops its saved words before the
 * final select; does not return or initialize a personality stack.
 */
void kos_personality_switch(const uint8_t *pages, uint16_t entry);
/**
 * Exclusive linked address marker for validating the two bytes overwritten by
 * personality handoff. Not an object to dereference or callable code.
 */
extern uint8_t kos_personality_switch_end[];

/**
 * Empty cold veneer depth/stack only where no returning cold call is live,
 * normally syscall-dispatch entry and boot. System-context fixed state; no
 * mapping change or allocation, not reentrant/IRQ-callable.
 */
void kos_cold_reset(void);

/* --- DAT images (banking.asm; common) ------------------------------------ */

/* One image per process, indexed by pid (PROCESS_TABLE_SIZE rows). */
extern uint8_t kos_dat_images[][KOS_DAT_ENTRIES];

/**
 * Kernel-owned pointer to the running pid's eight-byte DAT image; NULL when no
 * program runs. System-memory pointer updated by lifecycle. Zone mappings may
 * differ from this home image; mutations require cache invalidation.
 */
extern uint8_t *kos_dat_running;

/**
 * Borrowed image identity held for the active syscall crossing: exact working
 * mirror at entry, including zones/activations. Gate owns its copy when
 * needed; valid only until crossing closes, with suspended crossings shadowed
 * per exec depth. Caller address translation uses this, not the home image.
 */
extern const uint8_t *kos_gate_saved_image;
/**
 * Read the active gate's saved caller map, with the lifetime and mapping
 * requirements of kos_gate_saved_image; does not copy or map pages.
 */
#define kos_caller_map() (kos_gate_saved_image)

/**
 * Invalidate cached working-image identity by clearing its high byte before
 * changing an image it may name. Volatile common store; no hardware mapping or
 * IRQ-state change. Caller serializes image edits and reloads before entry.
 */
#define kos_dat_cache_drop() \
	(*(volatile uint8_t *)(KOS_DAT_CACHED + 1u) = 0u)

/**
 * Read system entry 7's volatile mirror, the physical common-page identity.
 * Requires initialized DAT mirrors; this is not a hardware register read.
 */
#define kos_dat_common_page() \
	(((volatile const uint8_t *)KOS_DAT_SYSTEM)[KOS_DAT_ENTRIES - 1u])

#endif /* KONAOS_KERNEL_MEMORY_MK2_PAGES_H */
