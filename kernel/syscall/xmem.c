/*
 * KonaOS Mk2 extended-memory, segment and view syscalls.
 *
 * Objects are process-owned lists of 8 KiB pages. Allocation counts bytes
 * or KOS_XMEM_FLAG_UNITS; I/O uses 24-bit offsets and copies directly
 * between object pages and the caller's current mapping, including zones.
 * Contents are undefined until written. Handles encode a table index and
 * generation and reject stale or foreign owners before changing state.
 * Loader segments retain their id, kind and zone; each CODE segment has
 * a pinned view. DATA views are prepared against a declared zone and
 * opened/closed through RST 28h. Reserved operations 25h/27h return ENOSYS.
 */


#include "kos/syscall.h"
#include "kos/xmem.h"
#include "kos/seg.h"
#include "kos/errno.h"
#include "process.h"
#include "exe.h"
#include "kernel/memory/mk2/pages.h"
#include "kernel/memory/mk2/view.h"

#include "diag.h"
#include "xmem.h"

/*
 * Pool bounds and handle encoding are private to serialized object state.
 * Generation zero is invalid; handle >> 4 selects one of 32 rows (bits 4..8).
 * Page count is capacity, not requested-byte initialization.
 */
#define XMEM_MAX_OBJECTS 32u
/* Generations 1..7: the object handle is (index << 4) | generation. */
#define XMEM_GENERATIONS 8u
#define XMEM_HANDLE_MAX  ((uint16_t)(XMEM_MAX_OBJECTS * 16u - 1u))
#define XMEM_MAX_PAGES   KOS_XMEM_MAX_UNITS

/* A loader segment's `seg`: its EXE kind and container id. */
#define XMEM_SEG(kind, id) ((uint8_t)(((kind) << 4) | (id)))
#define XMEM_SEG_KIND(seg) ((uint8_t)((seg) >> 4))
#define XMEM_SEG_ID(seg)   ((uint8_t)((seg) & 0x0Fu))

/**
 * Private packed 26-byte cold-set-1 object row. used publishes lifetime; pid
 * owns allocated count pages and gen wraps 1..7. requested is bytes or units
 * per flags; seg packs kind/id and zone distinguishes bound segment. Views
 * reference table index, so views must be invalidated before row/pages reuse;
 * page contents are undefined on allocation.
 */
struct xmem_object {
	uint8_t  used;
	uint8_t  pid;      /* owner */
	uint8_t  gen;      /* handle generation, 1..7 */
	uint8_t  count;    /* pages, 1..XMEM_MAX_PAGES */
	uint8_t  flags;    /* KOS_XMEM_FLAG_* */
	uint8_t  type;     /* KOS_XMEM_TYPE_* */
	uint16_t requested;/* bytes asked for (a segment: image + BSS);
			      units with KOS_XMEM_FLAG_UNITS */
	uint8_t  pages[XMEM_MAX_PAGES]; /* object offset >> 13 -> page */
	uint8_t  seg;      /* SEGMENT: XMEM_SEG(kind, id); 0 otherwise */
	uint8_t  zone;     /* SEGMENT: its row's zone id; 0 unbound    */
};

/**
 * Serialized cold-set-1 object pool, zero-initialized unused. Page allocator
 * owns physical ownership accounting; object row owns handle generation and
 * segment metadata. Raw row pointers cannot survive cold-set eviction.
 */
static struct xmem_object xmem_table[XMEM_MAX_OBJECTS];

#if defined(__SDCC)
_Static_assert(sizeof(struct xmem_object) == 26,
	       "xmem object entry must be 26 packed bytes");
_Static_assert(XMEM_MAX_PAGES == 16u,
	       "an object is at most sixteen pages");
_Static_assert((KOS_XMEM_MAX_OBJECT >> KOS_DAT_PAGE_SHIFT) == 7u,
	       "a byte-sized object is at most seven pages");
_Static_assert(EXE_MAX_SEGMENTS <= 15u && EXE_SEG_KIND_CODE <= 15u &&
	       EXE_SEG_KIND_DATA <= 15u,
	       "a segment's kind and id fit its seg byte");
_Static_assert((EXE_SEG_MAX_BYTES >> KOS_DAT_PAGE_SHIFT) + 1u <=
	       KOS_DAT_ENTRIES,
	       "a segment's pages fit the loader's eight-byte page list");
_Static_assert(EXE_SEG_KIND_CODE == KOS_SEG_KIND_CODE &&
	       EXE_SEG_KIND_DATA == KOS_SEG_KIND_DATA,
	       "segment kinds must match the ABI");
_Static_assert(KOS_VIEW_PAGES == 6u && KOS_ZONES_MAX == EXE_ZONES_MAX,
	       "a view shows at most a whole zone");
#endif

/**
 * Resolve nonzero bounded handle index/generation for pid; return borrowed
 * live row or NULL for free/stale/foreign handle. Generations wrap 1..7, so
 * identifiers are not globally unique forever. Caller stays in object cold
 * set while using row.
 */
static struct xmem_object *xmem_lookup(uint16_t handle, uint8_t pid)
{
	struct xmem_object *obj;

	if (handle == 0u || handle > XMEM_HANDLE_MAX) {
		return (struct xmem_object *)0;
	}
	obj = &xmem_table[(uint8_t)(handle >> 4)];
	if (obj->used == 0u || obj->pid != pid ||
	    (uint8_t)(handle & 0x0Fu) != obj->gen) {
		return (struct xmem_object *)0;
	}
	return obj;
}

/**
 * Return first unused object-table index or XMEM_MAX_OBJECTS sentinel. Does
 * not reserve it; caller serializes lookup and publication.
 */
static uint8_t xmem_free_index(void)
{
	uint8_t index;

	for (index = 0u; index < XMEM_MAX_OBJECTS; ++index) {
		if (xmem_table[index].used == 0u) {
			break;
		}
	}
	return index;
}

/**
 * For free index and supported pid, allocate count pages all-or-none, then
 * advance generation 1..7 and publish used/owner/count/requested with seg=0.
 * Return zero or -ENOSPC; caller sets flags/type/zone before exposure and
 * contents remain undefined. Table/pages share object lifetime; no mapping is
 * opened.
 */
static int xmem_take(uint8_t index, uint8_t pid, uint8_t count,
		     uint16_t requested)
{
	struct xmem_object *obj = &xmem_table[index];

	if (kos_pages_alloc(pid, count, obj->pages) != 0) {
		return -KOS_ENOSPC;
	}
	obj->gen = (uint8_t)(obj->gen + 1u);
	if (obj->gen >= XMEM_GENERATIONS) {
		obj->gen = 1u;
	}
	obj->used = 1u;
	obj->pid = pid;
	obj->count = count;
	obj->requested = requested;
	obj->seg = 0u;
	return 0;
}

/**
 * Release live object index pages then mark unused, preserving generation for
 * reuse. Caller first invalidates its prepared views and ensures no live
 * mapping refers to pages. No owner/index validation or view cleanup is
 * performed here.
 */
static void xmem_drop(uint8_t index)
{
	struct xmem_object *obj = &xmem_table[index];

	kos_pages_free(obj->pid, obj->pages, obj->count);
	obj->used = 0u;
}

/**
 * Validate caller block/pid, nonzero size and units-only flags, then find
 * table row and allocate rounded pages or requested units. Publish owned
 * generation handle; EINVAL covers invalid arguments and ENOSPC covers
 * capacity, oversized request or row exhaustion. Contents are undefined and
 * allocation creates no view/mapping.
 *
 * Implementation walkthrough:
 * 1. Validate pid/block/size/flags before allocator state can change.
 * 2. Derive page count and size limit using requested byte or page-unit
 * interpretation.
 * 3. Reserve pages all-or-none and publish object metadata/handle; no mapping or
 * initialization.
 */
void kos_xmem_alloc(uint16_t block)
{
	struct kos_xmem_alloc_args *args = (struct kos_xmem_alloc_args *)block;
	struct xmem_object *obj;
	uint8_t pid = process_current_pid();
	uint8_t index;
	uint16_t size;
	uint16_t flags;
	uint16_t limit;
	uint8_t count;

	/* Phase 1: Validate pid/block/size/flags before allocator state can change. */
	if (!kos_syscall_block_ok(block, sizeof(*args)) ||
	    pid >= PROCESS_TABLE_SIZE) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	size = args->size;
	flags = args->flags;
	if (size == 0u ||
	    (flags & (uint16_t)~(uint16_t)KOS_XMEM_FLAG_UNITS) != 0u) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	/* Phase 2: Derive page count and size limit using requested byte or page-unit
	 * interpretation.
	 */
	if ((flags & KOS_XMEM_FLAG_UNITS) != 0u) {
		limit = KOS_XMEM_MAX_UNITS;
		count = (uint8_t)size;
	} else {
		limit = KOS_XMEM_MAX_OBJECT;
		count = (uint8_t)((size >> KOS_DAT_PAGE_SHIFT) +
				  ((size & (KOS_DAT_PAGE_SIZE - 1u)) != 0u));
	}
	/* Phase 3: Reserve pages all-or-none and publish object metadata/handle; no
	 * mapping or initialization.
	 */
	index = xmem_free_index();
	if (size > limit || index == XMEM_MAX_OBJECTS ||
	    xmem_take(index, pid, count, size) != 0) {
		kos_syscall_error(KOS_ENOSPC);
		return;
	}
	obj = &xmem_table[index];
	obj->flags = (uint8_t)flags;
	obj->type = KOS_XMEM_TYPE_RUNTIME;
	kos_syscall_success((uint16_t)(((uint16_t)index << 4) | obj->gen));
}

/**
 * Loader-only segment allocation for supported pid/id/kind/zone/nonzero size.
 * Return zero, -EINVAL or -ENOSPC with nothing held on failure; on success
 * copy allocated page ids into writable pages (at least eight bytes,
 * common/stack across cold-set crossing). Store SEGMENT metadata; no
 * duplicate-id or full zone-fit validation here, because loader validates
 * rows. Segment pages live until process teardown.
 *
 * Implementation walkthrough:
 * 1. Validate loader metadata before selecting object slot.
 * 2. Allocate rounded segment pages; refusal holds no object.
 * 3. Publish segment metadata and copy page ids to stable caller stack output.
 */
int kos_xmem_segment_alloc(uint8_t pid, uint8_t id, uint8_t kind,
			   uint8_t zone, uint16_t size, uint8_t *pages)
{
	struct xmem_object *obj;
	uint8_t index;
	uint8_t i;

	/* Phase 1: Validate loader metadata before selecting object slot. */
	if (pid >= PROCESS_TABLE_SIZE || id == 0u || id > EXE_MAX_SEGMENTS ||
	    size == 0u || zone > KOS_ZONES_MAX ||
	    (kind != EXE_SEG_KIND_DATA &&
	     (kind != EXE_SEG_KIND_CODE || zone == 0u))) {
		return -KOS_EINVAL;
	}
	/* Phase 2: Allocate rounded segment pages; refusal holds no object. */
	index = xmem_free_index();
	if (index == XMEM_MAX_OBJECTS ||
	    xmem_take(index, pid,
		      (uint8_t)((size >> KOS_DAT_PAGE_SHIFT) +
				((size & (KOS_DAT_PAGE_SIZE - 1u)) != 0u)),
		      size) != 0) {
		return -KOS_ENOSPC;
	}
	/* Phase 3: Publish segment metadata and copy page ids to stable caller stack
	 * output.
	 */
	obj = &xmem_table[index];
	obj->flags = KOS_XMEM_FLAG_NONE;
	obj->type = KOS_XMEM_TYPE_SEGMENT;
	obj->seg = XMEM_SEG(kind, id);
	obj->zone = zone;
	for (i = 0u; i < obj->count; ++i) {
		pages[i] = obj->pages[i];
	}
	return 0;
}

/**
 * Find first live segment with matching pid/id and write its table index to
 * nonnull index on success. Return borrowed cold row or NULL without touching
 * index. Caller validates pid before indexing process state later.
 */
static struct xmem_object *xmem_segment_find(uint8_t pid, uint8_t id,
					     uint8_t *index)
{
	uint8_t i;

	for (i = 0u; i < XMEM_MAX_OBJECTS; ++i) {
		struct xmem_object *obj = &xmem_table[i];

		if (obj->used != 0u && obj->pid == pid && obj->seg != 0u &&
		    XMEM_SEG_ID(obj->seg) == id) {
			*index = i;
			return obj;
		}
	}
	return (struct xmem_object *)0;
}

/**
 * Return first view whose low live generation is zero, or KOS_VIEW_MAX. No
 * reservation or mapping occurs; serialized caller owns publication.
 */
static uint8_t xmem_view_free(void)
{
	uint8_t index;

	for (index = 0u; index < KOS_VIEW_MAX; ++index) {
		if ((kos_views[index].gen & KOS_VIEW_GEN_MASK) == 0u) {
			break;
		}
	}
	return index;
}

/**
 * Compute next 1..7 generation from free view saved-last bits. Wrap is
 * intentional and not perpetual uniqueness; index is caller-validated.
 */
static uint8_t xmem_view_gen(uint8_t index)
{
	uint8_t gen = (uint8_t)(((kos_views[index].gen >> KOS_VIEW_LAST_SHIFT) &
				 KOS_VIEW_GEN_MASK) + 1u);

	return (gen > KOS_VIEW_GEN_MASK) ? 1u : gen;
}

/**
 * Resolve owned CODE segment, validate declared CODE zone/width and obtain
 * free view. Build zone-width pages from segment followed by home backing;
 * publish pinned OPEN|CODE generation and return view id. Return
 * -EINVAL/-ENOSPC before publication on refusal. This is a persistent
 * descriptor pin, not an active CODE invocation or immediate DAT remap.
 *
 * Implementation walkthrough:
 * 1. Resolve owned CODE segment and validate bound zone before selecting a free
 * view.
 * 2. Refuse table exhaustion before any live descriptor publication.
 * 3. Fill full-zone backing, then publish pinned OPEN|CODE descriptor and
 * generation
 * id.
 */
int kos_xmem_code_view(uint8_t pid, uint8_t id)
{
	struct xmem_object *obj;
	struct kos_view *view;
	const uint8_t *own;
	uint8_t object = 0u;
	uint8_t plan;
	uint8_t first;
	uint8_t width;
	uint8_t index;
	uint8_t gen;
	uint8_t i;

	/* Phase 1: Resolve owned CODE segment and validate bound zone before selecting a
	 * free view.
	 */
	obj = (pid < PROCESS_TABLE_SIZE)
		? xmem_segment_find(pid, id, &object)
		: (struct xmem_object *)0;
	if (obj == (struct xmem_object *)0 ||
	    XMEM_SEG_KIND(obj->seg) != EXE_SEG_KIND_CODE ||
	    obj->zone == 0u || obj->zone > KOS_ZONES_MAX) {
		return -KOS_EINVAL;
	}
	plan = kos_zone_state[pid].plan[obj->zone - 1u];
	first = EXE_ZONE_FIRST(plan);
	width = EXE_ZONE_COUNT(plan);
	if (EXE_ZONE_USE(plan) != EXE_ZONE_USE_CODE || obj->count > width) {
		return -KOS_EINVAL;
	}
	/* Phase 2: Refuse table exhaustion before any live descriptor publication. */
	index = xmem_view_free();
	if (index == KOS_VIEW_MAX) {
		return -KOS_ENOSPC;
	}
	/* Phase 3: Fill full-zone backing, then publish pinned OPEN|CODE descriptor and
	 * generation id.
	 */
	view = &kos_views[index];
	own = &kos_dat_images[pid][first];
	for (i = 0u; i < width; ++i) {
		view->pages[i] = (i < obj->count) ? obj->pages[i] : own[i];
	}
	gen = xmem_view_gen(index);
	view->gen = (uint8_t)(gen | KOS_VIEW_OPEN | KOS_VIEW_CODE);
	view->pid = pid;
	view->zone = obj->zone;
	view->below = 0u;
	view->object = object;
	view->entry = (uint8_t)(KOS_DAT_ENTRIES + first);
	view->count = width;
	return (int)(uint8_t)((uint8_t)(index << 3) | gen);
}

/**
 * Scan live views naming object-table index. release=0 reports 1 at first
 * OPEN pin and otherwise zero without mutation; release!=0 invalidates all
 * matching generations, preserving last bits. Caller ensures object
 * identity/ownership and no open mappings before release mode; no
 * DAT/activation unwind occurs.
 */
static uint8_t xmem_views_drop(uint8_t index, uint8_t release)
{
	struct kos_view *view = kos_views;
	uint8_t i;

	for (i = 0u; i < KOS_VIEW_MAX; ++i, ++view) {
		if ((view->gen & KOS_VIEW_GEN_MASK) == 0u ||
		    view->object != index) {
			continue;
		}
		if (release == 0u) {
			if ((view->gen & KOS_VIEW_OPEN) != 0u) {
				return 1u;
			}
		} else {
			view->gen = (uint8_t)((view->gen & KOS_VIEW_GEN_MASK) <<
					      KOS_VIEW_LAST_SHIFT);
		}
	}
	return 0u;
}

/**
 * Validate current-owner RUNTIME handle; SEGMENT objects are exit-only.
 * Refuse EBUSY if any referring view is OPEN (including pinned CODE
 * semantics), otherwise invalidate prepared views before freeing pages and
 * publish zero. EINVAL covers invalid block/handle/type; caller map is not
 * altered here.
 *
 * Implementation walkthrough:
 * 1. Validate block and current-owner runtime object; loader segment lifetime is
 * exit-only.
 * 2. Probe every referring view first; EBUSY preserves all descriptors and object
 * pages.
 * 3. Invalidate prepared descriptors only after probe succeeds, then free
 * pages/row.
 */
void kos_xmem_free(uint16_t block)
{
	struct kos_xmem_free_args *args = (struct kos_xmem_free_args *)block;
	struct xmem_object *obj;
	uint8_t index;

	/* Phase 1: Validate block and current-owner runtime object; loader segment
	 * lifetime is exit-only.
	 */
	if (!kos_syscall_block_ok(block, sizeof(*args))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	/* A loader segment is released at exit only. */
	obj = xmem_lookup(args->handle, process_current_pid());
	if (obj == (struct xmem_object *)0 ||
	    obj->type != KOS_XMEM_TYPE_RUNTIME) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	index = (uint8_t)(args->handle >> 4);
	/*
	 * An open view of the object keeps it: closing a view below the top
	 * of its zone would break the zone's order and live pointers.
	 */
	/* Phase 2: Probe every referring view first; EBUSY preserves all descriptors and
	 * object pages.
	 */
	if (xmem_views_drop(index, 0u) != 0u) {
		kos_syscall_error(KOS_EBUSY);
		return;
	}
	/* Phase 3: Invalidate prepared descriptors only after probe succeeds, then free
	 * pages/row.
	 */
	(void)xmem_views_drop(index, 1u);
	xmem_drop(index);
	kos_syscall_success(0);
}

/**
 * Validate reserved byte, owned handle, 24-bit offset and nonzero caller-
 * buffer range against rounded page capacity. Zero length permits end-of-
 * object offset and ignores buffer validity. Copy directly via object/caller
 * page lists and publish length; all checked refusals use EINVAL, no partial
 * failure is reported by copy primitive. Contents beyond requested size but
 * within allocated pages are accessible.
 *
 * Implementation walkthrough:
 * 1. Validate request and owned handle, preserving zero-length buffer exception.
 * 2. Derive object page/remainder from 24-bit offset and reject capacity overflow.
 * 3. Copy across stable object/caller page lists, then publish byte count; no
 * recoverable copy error.
 */
static void xmem_transfer(uint16_t block, uint8_t to_caller)
{
	struct kos_xmem_io_args *args = (struct kos_xmem_io_args *)block;
	struct xmem_object *obj;
	uint16_t within;
	uint16_t buffer;
	uint16_t length;
	uint8_t page;
	uint8_t left;

	/* Phase 1: Validate request and owned handle, preserving zero-length buffer
	 * exception.
	 */
	if (!kos_syscall_block_ok(block, sizeof(*args)) ||
	    args->reserved != 0u) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	obj = xmem_lookup(args->handle, process_current_pid());
	length = args->length;
	buffer = args->buffer;
	if (obj == (struct xmem_object *)0 ||
	    (length != 0u && !kos_syscall_buffer_ok(buffer, length)) ||
	    args->offset_high >= 4u) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	/*
	 * offset >> 13 and offset & 1FFFh of the 24-bit offset; a high byte
	 * of 4 or more is past the largest object.
	 */
	/* Phase 2: Derive object page/remainder from 24-bit offset and reject capacity
	 * overflow.
	 */
	page = (uint8_t)((args->offset_high << 3) |
			 (args->offset >> KOS_DAT_PAGE_SHIFT));
	within = args->offset & (KOS_DAT_PAGE_SIZE - 1u);
	if (page > obj->count ||
	    (page == obj->count && (within != 0u || length != 0u))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	left = (uint8_t)(obj->count - page);
	if (left < 8u &&
	    length > (uint16_t)(((uint16_t)left << KOS_DAT_PAGE_SHIFT) -
				within)) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	/* Phase 3: Copy across stable object/caller page lists, then publish byte count;
	 * no recoverable copy error.
	 */
	if (to_caller != 0u) {
		kos_pages_copy(obj->pages + page, within, kos_caller_map(),
			       buffer, length);
	} else {
		kos_pages_copy(kos_caller_map(), buffer, obj->pages + page,
			       within, length);
	}
	kos_syscall_success(length);
}

/**
 * Invoke shared transfer with object as source and caller map as destination.
 * Shared implementation owns validation, copy-window effects and result
 * publication.
 */
void kos_xmem_read(uint16_t block)
{
	xmem_transfer(block, 1u);
}

/**
 * Invoke shared transfer with caller map as source and owned object as
 * destination. Shared implementation owns validation, copy-window effects and
 * result publication.
 */
void kos_xmem_write(uint16_t block)
{
	xmem_transfer(block, 0u);
}

/**
 * Validate block/owned handle/output then copy eight-byte
 * requested/allocated/flags/type record to caller mapping. Allocated is in
 * pages for UNITS, bytes otherwise. Publish zero/EINVAL; record is stable
 * stack storage across page-copy windows, no activation occurs.
 */
void kos_xmem_info(uint16_t block)
{
	struct kos_xmem_info_args *args = (struct kos_xmem_info_args *)block;
	struct xmem_object *obj;
	uint8_t record[8];
	uint16_t allocated;

	if (!kos_syscall_block_ok(block, sizeof(*args)) ||
	    !kos_syscall_buffer_ok(args->buffer,
				   (uint16_t)sizeof(struct kos_xmem_info))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	obj = xmem_lookup(args->handle, process_current_pid());
	if (obj == (struct xmem_object *)0) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	allocated = ((obj->flags & KOS_XMEM_FLAG_UNITS) != 0u)
		? obj->count
		: (uint16_t)((uint16_t)obj->count << KOS_DAT_PAGE_SHIFT);
	record[0] = (uint8_t)obj->requested;
	record[1] = (uint8_t)(obj->requested >> 8);
	record[2] = (uint8_t)allocated;
	record[3] = (uint8_t)(allocated >> 8);
	record[4] = obj->flags;
	record[5] = 0u;
	record[6] = obj->type;
	record[7] = 0u;
	kos_pages_copy((const uint8_t *)0, (uint16_t)record, kos_caller_map(),
		       args->buffer, (uint16_t)sizeof(record));
	kos_syscall_success(0);
}

/**
 * Find current pid segment by container id and serialize size/kind/loaded
 * state/object handle/zone/link base and matching pinned CODE view id.
 * Missing segment or invalid output returns EINVAL; successful record copy
 * publishes zero. Uses process plan for bound base and leaves maps/ownership
 * unchanged.
 *
 * Implementation walkthrough:
 * 1. Validate output/block then resolve owned segment id; refusals write no
 * record.
 * 2. Serialize segment identity, requested segment size and zone-base
 * relationship.
 * 3. Find the segment pinned CODE view without activating it.
 * 4. Copy stable stack record to caller map and publish success.
 */
void kos_seg_info(uint16_t block)
{
	struct kos_seg_info_args *args = (struct kos_seg_info_args *)block;
	struct xmem_object *obj;
	struct kos_view *view = kos_views;
	uint8_t record[sizeof(struct kos_seg_info)];
	uint8_t pid = process_current_pid();
	uint8_t index = 0u;
	uint8_t i;

	/* Phase 1: Validate output/block then resolve owned segment id; refusals write no
	 * record.
	 */
	if (!kos_syscall_block_ok(block, sizeof(*args)) ||
	    !kos_syscall_buffer_ok(args->buffer,
				   (uint16_t)sizeof(struct kos_seg_info))) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	obj = xmem_segment_find(pid, args->segment, &index);
	if (obj == (struct xmem_object *)0) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	/* Phase 2: Serialize segment identity, requested segment size and zone-base
	 * relationship.
	 */
	record[0] = (uint8_t)obj->requested;
	record[1] = (uint8_t)(obj->requested >> 8);
	record[2] = XMEM_SEG_KIND(obj->seg);
	record[3] = KOS_SEG_STATE_LOADED;
	record[4] = (uint8_t)((uint8_t)(index << 4) | obj->gen);
	record[5] = (uint8_t)(index >> 4);
	record[6] = obj->zone;
	record[7] = 0u;
	record[8] = 0u;
	record[9] = (obj->zone != 0u)
		? (uint8_t)(EXE_ZONE_FIRST(kos_zone_state[pid]
						   .plan[obj->zone - 1u]) << 5)
		: 0u;
	record[10] = 0u;
	record[11] = 0u;
	/* Phase 3: Find the segment pinned CODE view without activating it. */
	for (i = 0u; i < KOS_VIEW_MAX; ++i, ++view) {
		if ((view->gen & KOS_VIEW_GEN_MASK) != 0u &&
		    (view->gen & KOS_VIEW_CODE) != 0u && view->pid == pid &&
		    view->object == index) {
			record[7] = (uint8_t)((uint8_t)(i << 3) |
					      (view->gen & KOS_VIEW_GEN_MASK));
		}
	}
	/* Phase 4: Copy stable stack record to caller map and publish success. */
	kos_pages_copy((const uint8_t *)0, (uint16_t)record, kos_caller_map(),
		       args->buffer, (uint16_t)sizeof(record));
	kos_syscall_success(0);
}

/**
 * Validate owned object, DATA zone and nonempty span/offset; reserve a free
 * descriptor without mapping it. Fill full-zone backing from object then home
 * pages, clamp returned span to object/zone remainder, publish
 * id/address/span. EINVAL/ENOSPC return before live generation publication.
 * Prepared descriptor lifetime ends at release/object free/process exit; OPEN
 * state is established separately by RST28.
 *
 * Implementation walkthrough:
 * 1. Validate caller identity/window and resolve object plus declared DATA-zone
 * plan.
 * 2. Check object page and free view availability before mutating descriptor
 * storage.
 * 3. Fill zone-width page references, padding beyond object remainder with home
 * backing.
 * 4. Clamp returned span by zone/object remainder; requested span may be
 * shortened.
 * 5. Publish prepared generation, address/span and result id; DAT remains
 * untouched.
 */
static void kos_view_prepare(uint16_t block)
{
	struct kos_view_prepare_args *args =
		(struct kos_view_prepare_args *)block;
	struct xmem_object *obj;
	struct kos_view *view;
	const uint8_t *own;
	uint8_t pid = process_current_pid();
	uint8_t zone;
	uint8_t plan;
	uint8_t first;
	uint8_t width;
	uint8_t page;
	uint8_t left;
	uint8_t index;
	uint8_t gen;
	uint8_t i;
	uint16_t within;
	uint16_t span;
	uint16_t limit;

	/* Phase 1: Validate caller identity/window and resolve object plus declared
	 * DATA-zone plan.
	 */
	if (!kos_syscall_block_ok(block, sizeof(*args)) ||
	    pid >= PROCESS_TABLE_SIZE) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	zone = (uint8_t)(args->zone - 1u);
	span = args->length;
	within = args->offset;
	obj = xmem_lookup(args->handle, pid);
	plan = (zone < KOS_ZONES_MAX) ? kos_zone_state[pid].plan[zone] : 0u;
	/*
	 * A DATA zone only (a CODE zone shows the loader's views), and an
	 * offset below 128 KiB, the largest object, before it is narrowed to
	 * a page index.
	 */
	if (obj == (struct xmem_object *)0 ||
	    EXE_ZONE_USE(plan) != EXE_ZONE_USE_DATA || span == 0u ||
	    args->offset_high >= 2u) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	/* Phase 2: Check object page and free view availability before mutating
	 * descriptor storage.
	 */
	page = (uint8_t)((args->offset_high << 3) |
			 (within >> KOS_DAT_PAGE_SHIFT));
	if (page >= obj->count) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	index = xmem_view_free();
	if (index == KOS_VIEW_MAX) {
		kos_syscall_error(KOS_ENOSPC);
		return;
	}
	/* Phase 3: Fill zone-width page references, padding beyond object remainder with
	 * home backing.
	 */
	view = &kos_views[index];
	first = EXE_ZONE_FIRST(plan);
	width = EXE_ZONE_COUNT(plan);
	within &= KOS_DAT_PAGE_SIZE - 1u;
	left = (uint8_t)(obj->count - page);
	own = &kos_dat_images[pid][first];
	for (i = 0u; i < width; ++i) {
		view->pages[i] = (i < left) ? obj->pages[page + i] : own[i];
	}
	/* The span: the length, then the zone's end, then the object's. */
	/* Phase 4: Clamp returned span by zone/object remainder; requested span may be
	 * shortened.
	 */
	if (left > width) {
		left = width;
	}
	limit = (uint16_t)(((uint16_t)left << KOS_DAT_PAGE_SHIFT) - within);
	if (span > limit) {
		span = limit;
	}
	/* Phase 5: Publish prepared generation, address/span and result id; DAT remains
	 * untouched.
	 */
	gen = xmem_view_gen(index);
	view->gen = gen;
	view->pid = pid;
	view->zone = (uint8_t)(zone + 1u);
	view->below = 0u;
	view->object = (uint8_t)(args->handle >> 4);
	view->entry = (uint8_t)(KOS_DAT_ENTRIES + first);
	view->count = width;
	args->address = (uint16_t)(((uint16_t)first << KOS_DAT_PAGE_SHIFT) |
				   within);
	args->span = span;
	kos_syscall_success((uint16_t)((uint16_t)(index << 3) | gen));
}

/**
 * Validate view id/generation/current owner and reserved byte. EBUSY refuses
 * OPEN descriptors; otherwise preserve last-generation bits while
 * invalidating id, then publish zero. No DAT operation or page release;
 * EINVAL covers invalid block/id/owner.
 */
static void kos_view_release(uint16_t block)
{
	struct kos_view_release_args *args =
		(struct kos_view_release_args *)block;
	struct kos_view *view;
	uint8_t id;

	if (!kos_syscall_block_ok(block, sizeof(*args)) ||
	    args->reserved != 0u) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	id = args->view;
	view = &kos_views[(id >> 3) & (KOS_VIEW_MAX - 1u)];
	if ((id & KOS_VIEW_GEN_MASK) == 0u || id >= (KOS_VIEW_MAX << 3) ||
	    (view->gen & KOS_VIEW_GEN_MASK) != (id & KOS_VIEW_GEN_MASK) ||
	    view->pid != process_current_pid()) {
		kos_syscall_error(KOS_EINVAL);
		return;
	}
	if ((view->gen & KOS_VIEW_OPEN) != 0u) {
		kos_syscall_error(KOS_EBUSY);
		return;
	}
	view->gen = (uint8_t)((id & KOS_VIEW_GEN_MASK) << KOS_VIEW_LAST_SHIFT);
	kos_syscall_success(0);
}

/**
 * Route view prepare/release and XMEM/segment-info requests to validating
 * bodies. Reserved/unrecognized number publishes ENOSYS, including retired
 * map operations. No local mapping or allocation; each selected body owns
 * result state.
 *
 * Implementation walkthrough:
 * 1. Select descriptor-lifecycle or object/segment operation without acquiring
 * local
 * resources.
 * 2. Delegate raw block to one validating body; prepare is independent of OPEN
 * activation.
 * 3. Keep retired map operations and unassigned numbers refused with ENOSYS.
 */
void kos_xmem_dispatch(uint8_t number, uint16_t block)
{
	/* Phase 1: Select descriptor-lifecycle or object/segment operation without
	 * acquiring local resources.
	 */
	switch (number) {
	/* Phase 2: Delegate raw block to one validating body; prepare is independent of
	 * OPEN activation.
	 */
	case KOS_SYSCALL_VIEW_PREPARE:
		kos_view_prepare(block);
		return;
	case KOS_SYSCALL_VIEW_RELEASE:
		kos_view_release(block);
		return;
	case KOS_SYSCALL_XMEM_ALLOC:
		kos_xmem_alloc(block);
		return;
	case KOS_SYSCALL_XMEM_FREE:
		kos_xmem_free(block);
		return;
	case KOS_SYSCALL_XMEM_READ:
		kos_xmem_read(block);
		return;
	case KOS_SYSCALL_XMEM_WRITE:
		kos_xmem_write(block);
		return;
	case KOS_SYSCALL_XMEM_INFO:
		kos_xmem_info(block);
		return;
	case KOS_SYSCALL_SEG_INFO:
		kos_seg_info(block);
		return;
	/* Phase 3: Keep retired map operations and unassigned numbers refused with
	 * ENOSYS.
	 */
	default:
		kos_syscall_error(KOS_ENOSYS);
		return;
	}
}

/**
 * Drop every live object owned by pid, leaving other pids untouched. Teardown
 * must first invalidate that pid views/activations and arrange that its
 * mapping is abandoned. No live-map restoration or provider/device close is
 * performed.
 */
void kos_xmem_release_process(uint8_t pid)
{
	uint8_t index;

	for (index = 0u; index < XMEM_MAX_OBJECTS; ++index) {
		if (xmem_table[index].used != 0u &&
		    xmem_table[index].pid == pid) {
			xmem_drop(index);
		}
	}
}

/**
 * Invalidate pid activations, then all its live view generations, then clear
 * zone plan/tops. Lifecycle caller arranges mapping abandonment; this is
 * metadata teardown, not a normal close/unwind through live user mappings.
 * Object pages must be released afterwards.
 *
 * Implementation walkthrough:
 * 1. Invalidate pid CODE activation records before discarding view references.
 * 2. Invalidate each owned descriptor while retaining last-generation bits.
 * 3. Clear zone plan/tops after descriptors; lifecycle separately abandons maps
 * and
 * frees objects.
 */
void kos_view_release_process(uint8_t pid)
{
	struct kos_view *view = kos_views;
	uint8_t i;

	/* Phase 1: Invalidate pid CODE activation records before discarding view
	 * references.
	 */
	kos_act_release_process(pid);
	/* Phase 2: Invalidate each owned descriptor while retaining last-generation bits. */
	for (i = 0u; i < KOS_VIEW_MAX; ++i, ++view) {
		if ((view->gen & KOS_VIEW_GEN_MASK) != 0u && view->pid == pid) {
			view->gen = (uint8_t)((view->gen & KOS_VIEW_GEN_MASK) <<
					      KOS_VIEW_LAST_SHIFT);
		}
	}
	/* Phase 3: Clear zone plan/tops after descriptors; lifecycle separately abandons
	 * maps and frees objects.
	 */
	kos_zone_plan_set(pid, (const uint8_t *)0);
}

/**
 * For valid current pid, remove contiguous handler DATA views from each zone
 * top, retaining prepared generations, predecessor views and interrupted CODE
 * activations. Patch saved caller image to predecessor/home backing before
 * retargeting view pointers. Caller is valid event-return scope, serialized
 * with foreground suspended; no object/page release.
 *
 * Implementation walkthrough:
 * 1. Inspect each current-pid zone top while interrupted foreground is suspended.
 * 2. Strip contiguous handler DATA views; stop before foreground view or CODE
 * activation.
 * 3. Leave unaffected zones unchanged; patch affected caller mapping to
 * predecessor/home pages.
 * 4. Retarget home pointers after all zone stack heads and saved mappings agree.
 */
void kos_view_handler_close(uint8_t pid)
{
	uint8_t *top = kos_zone_state[pid].top;
	uint8_t zone;

	/* Phase 1: Inspect each current-pid zone top while interrupted foreground is
	 * suspended.
	 */
	for (zone = 0u; zone < KOS_ZONES_MAX; ++zone) {
		struct kos_view *view = (struct kos_view *)0;
		uint8_t id = top[zone];

		/* Phase 2: Strip contiguous handler DATA views; stop before foreground view or
		 * CODE activation.
		 */
		while (id != 0u && id < KOS_ACT_COOKIE) {
			struct kos_view *open = &kos_views[id >> 3];

			if ((open->gen & KOS_VIEW_HANDLER) == 0u) {
				break;
			}
			open->gen &= KOS_VIEW_GEN_MASK;
			view = open;
			id = open->below;
		}
		/* Phase 3: Leave unaffected zones unchanged; patch affected caller mapping to
		 * predecessor/home pages.
		 */
		if (view == (struct kos_view *)0) {
			continue;
		}
		top[zone] = id;
		kos_caller_patch(view->entry, view->count,
				 (id != 0u) ? kos_views[id >> 3].pages
					    : kos_dat_running + (view->entry -
								 KOS_DAT_ENTRIES));
	}
	/* Phase 4: Retarget home pointers after all zone stack heads and saved mappings
	 * agree.
	 */
	kos_view_home();
}

/**
 * Return physical SRAM page for live owned handle and in-range object page;
 * otherwise zero sentinel. Borrowed value remains valid only while object
 * survives. Used to validate personality list before abandoning object
 * ownership; no DAT write.
 */
uint8_t kos_xmem_page(uint16_t handle, uint8_t page, uint8_t pid)
{
	struct xmem_object *obj = xmem_lookup(handle, pid);

	if (obj == (struct xmem_object *)0 || page >= obj->count) {
		return 0u;
	}
	return obj->pages[page];
}
