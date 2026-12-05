/* KonaOS per-process zone state on the Zephyr-80 Mk2 board (kernel-private).
 *
 * Architecture 2.7.6: a program declares up to four data zones, runs of
 * consecutive logical pages 1..6 of its own mapping (formats/include/exe.h,
 * docs/exe-format.md).  The loader copies the EXE's zone bytes into the
 * program's row here; the row lives in the fixed region (system entries 1-2)
 * because the code that reads it runs with no cold set mapped.
 *
 * Every zone page's default backing is the page the process owns at that
 * entry (_kos_dat_images[pid][page]): the seven-page preallocation already
 * reserves it, so a declared zone allocates nothing.
 *
 * A view (SYS_VIEW_PREPARE, kernel/syscall/xmem.c) is a record of the
 * pages one DATA zone shows for a range of an object, checked once; the
 * program opens and closes it through RST 28h (kos_map_op, view_ops.asm),
 * which writes exactly the zone's working entries.  The loader prepares
 * one view of each CODE segment in its CODE zone (kos_xmem_code_view):
 * the record is marked KOS_VIEW_CODE and KOS_VIEW_OPEN from preparation
 * until the process is released, so no data operation opens, closes or
 * releases it and its object cannot be freed; RST 28h EXEC ENTER and
 * LEAVE run it as activations (struct kos_act below).  The open views of
 * a DATA zone and the activations of a CODE zone stack: top[] names the
 * last one opened or entered, each record the one below it.  The records
 * are one pool for every process (kos_views, view_ops.asm).
 */

#ifndef KONAOS_KERNEL_MEMORY_MK2_VIEW_H
#define KONAOS_KERNEL_MEMORY_MK2_VIEW_H

#include "kos/types.h"
#include "process.h"

/* Zone ids 1..4: index id - 1 in both arrays. */
#define KOS_ZONES_MAX 4u

/**
 * Kernel-private packed zone row: plan[4] followed by top[4], size pinned by
 * view.c. Plan bytes come from validated EXE metadata; tops are DATA view ids
 * or CODE activation cookies, zero for home pages. Lifecycle owns
 * initialization/release; fixed storage supports RST28 operations with any
 * cold set selected.
 */
struct kos_zone_state {
	uint8_t plan[KOS_ZONES_MAX]; /* the EXE's zone bytes; 0: no zone      */
	uint8_t top[KOS_ZONES_MAX];  /* the view showing in the zone; 0: the
				      * default backing                       */
};

/**
 * Fixed kernel-owned per-pid zone rows, lifetime of process slots. Loader sets
 * validated plans, RST28 mutates tops while masked, teardown clears after
 * releasing views/activations. All callers use a valid pid; no independent
 * allocation.
 */
extern struct kos_zone_state kos_zone_state[PROCESS_TABLE_SIZE];

/* The view pool; a view id is (index << 3) | generation, never 0. */
#define KOS_VIEW_MAX       16u
#define KOS_VIEW_GEN_MASK  0x07u /* gen: the live generation 1-7, 0 free */
#define KOS_VIEW_LAST_SHIFT 3u   /* gen bits 3-5 of a free record: the last
				  * generation, so the next one differs   */
#define KOS_VIEW_CODE      0x08u /* a CODE segment's view (live records
				  * only: a free one keeps its last
				  * generation in bits 3-5); pinned open
				  * until the process is released        */
#define KOS_VIEW_HANDLER   0x40u /* opened inside an event handler       */
#define KOS_VIEW_OPEN      0x80u /* on its zone's stack                  */
#define KOS_VIEW_PAGES     6u    /* a zone is at most six pages          */

/**
 * Kernel-private 13-byte prepared-view record shared with assembly offsets
 * asserted in view.c. Pool slot/generation forms its id; pid owns it, object
 * references borrowed physical pages, entry/count delimit one validated
 * working zone. below is live only on its zone stack. CODE views are pinned
 * OPEN until process teardown; DATA opens/closes alter flags and top, not
 * object ownership.
 */
struct kos_view {
	uint8_t gen;                  /* generation and flags (above)      */
	uint8_t pid;                  /* the owner                         */
	uint8_t zone;                 /* zone id 1-4                       */
	uint8_t below;                /* the view under it while open; 0:
				       * the program's own pages          */
	uint8_t object;               /* the object's table index          */
	uint8_t entry;                /* the zone's first working entry    */
	uint8_t count;                /* the zone's pages                  */
	uint8_t pages[KOS_VIEW_PAGES];/* the pages entry.. shows           */
};

/**
 * Global fixed-data pool shared by all processes. Preparation/release own slot
 * lifetime, RST28 mutates DATA flags/below. Live generation low bits prevent
 * immediate stale-id reuse; no indefinite uniqueness guarantee after wrap.
 */
extern struct kos_view kos_views[KOS_VIEW_MAX];

/* One invocation of a CODE view (RST 28h EXEC ENTER, view_ops.asm), a record
 * of one pool for every process.  A CODE zone's top names the last one
 * entered by its cookie, KOS_ACT_COOKIE | slot << 3 | generation, never
 * a view id (those are below 80h); each record names the one below it. */
#define KOS_ACT_MAX    16u
#define KOS_ACT_COOKIE 0x80u

/**
 * Kernel-private four-byte activation row {gen,pid,view,below}, pinned by
 * view.c assertions. Each CODE invocation owns one slot until LIFO
 * LEAVE/teardown; cookie combines slot/generation and 80h. below links a
 * cookie or home pages. A freed row retains last generation; it does not own
 * the CODE view/pages.
 */
struct kos_act {
	uint8_t gen;   /* the live generation 1-7; free: 0, with the last
			* generation in bits 3-5                         */
	uint8_t pid;   /* the owner                                     */
	uint8_t view;  /* the CODE view entered                         */
	uint8_t below; /* the zone's top under it: a cookie, or 0 (the
			* zone's own pages)                              */
};

/**
 * Fixed global activation pool; RST28 ENTER/LEAVE owns live slots, process
 * teardown frees only that pid. Event handlers cannot own activations;
 * suspended parent records remain live.
 */
extern struct kos_act kos_acts[KOS_ACT_MAX];

/**
 * Borrowed pointer to running pid's fixed zone tops. Lifecycle refreshes
 * through kos_view_home before program mapping operations; no allocation or
 * independent lifetime.
 */
extern uint8_t *kos_view_tops;
/**
 * Borrowed pointer to running pid's common in-handler byte. Refreshed with
 * kos_view_tops; RST28 uses it to enforce handler ownership and forbid CODE
 * activation.
 */
extern uint8_t *kos_view_handler;

/**
 * Set validated pid's four plan bytes from borrowed zones, NULL for zero plan,
 * and clear all tops. Caller resolves old views/activations first; this
 * changes no DAT hardware. Serialized lifecycle call in cold set1; zones
 * cannot be hidden in its window.
 */
void kos_zone_plan_set(uint8_t pid, const uint8_t *zones);

/**
 * Bind mapping pointers to process_running_pid after lifecycle changes it.
 * Out-of-range pid leaves previous pointers intact. System-context serialized
 * call; no errors, allocation, DAT write or IRQ-state change.
 */
void kos_view_home(void);

/**
 * Patch count caller working entries starting at entry during an open syscall
 * crossing. Caller validates entry=8..15, count=1..8, entry+count<=16 and
 * borrowed pages[count]. Fixed code copies the exact saved map, edits it,
 * canonicalizes identity to home only if all eight bytes equal and invalidates
 * working cache. Gate reloads on return; no immediate hardware mapping. System
 * context, serialized gate ownership, no validation/status.
 */
void kos_caller_patch(uint8_t entry, uint8_t count, const uint8_t *pages);

/**
 * Release pid activations, then view records and clear zone plan/tops during
 * rollback or exit. Implemented in kernel/syscall/xmem.c, cold set1; requires
 * valid pid and serialized lifecycle with references no longer executing.
 * Other process rows survive; no failure return.
 */
void kos_view_release_process(uint8_t pid);

/**
 * Invalidate live activation cookies owned by pid while retaining last
 * generations; other processes remain live. Caller separately clears zone tops
 * and releases views/pages. System-context serialized teardown, no hardware
 * remap or IRQ-state change.
 */
void kos_act_release_process(uint8_t pid);

/**
 * During valid EVENT_RETURN with IRQs masked, close handler-owned DATA tops
 * last-opened-first per zone and patch the saved caller map to each
 * predecessor/home. Requires active gate, valid pid and coherent view chains;
 * interrupted pre-handler views remain. No status return; implemented in cold
 * set1 xmem.c.
 */
void kos_view_handler_close(uint8_t pid);

#endif
