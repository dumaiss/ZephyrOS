/*
 * KonaOS Mk2 fixed-core IPC substrate. Endpoint/bootstrap tables, descriptors
 * and callback state remain visible while system entries 3-6 show the resident
 * driver domain. Nested driver calls stay in that domain; nucleus endpoints
 * restore their own cold set. Descriptor and bulk copies resolve both page
 * lists through the copy windows using kos_driver_copy on its own stack, then
 * restore the domain. Page-zero bulk spans and caller borrowing preserve their
 * ownership, overlap and lifetime checks. The IRQ trampoline saves and
 * restores the interrupted domain entries while the nucleus owns vectoring and
 * stacks. The cold driver loader allocates domain pages and invokes boot/init
 * through ipc_driver_run. Calls are serialized by the syscall/IRQ gates.
 */

#include "kos/ipc.h"
#include "kos/syscall.h"
#include "kos/errno.h"
#include "irq_types.h"
#include "kernel.h"
#include "platform.h"
#include "process.h"

#include "kernel/event/event.h"
#include "kernel/ipc/ipc.h"

#include "kernel/irq/irq_private.h"
#include "kernel/syscall/diag.h"

extern int16_t ipc_invoke(uint16_t entry, struct kos_ipc_frame *frame);
extern int16_t ipc_invoke_here(uint16_t entry, struct kos_ipc_frame *frame);
#include "kernel/memory/mk2/pages.h"

/**
 * Loader-owned boot-lifetime logical-to-physical domain pages; entry 7 aliases
 * common memory. Allocated pages remain nucleus-owned; IPC maps hot entries
 * temporarily.
 */
uint8_t kos_driver_domain[KOS_DAT_ENTRIES];

/*
 * The hot tier the domain maps at entries 3-6.
 */
#define IPC_DRIVER_HOT_BASE 0x6000u
#define IPC_DRIVER_HOT_END  0xE000u

/**
 * The bulk-map span: 0 closed, 1 open; the page-0 entry it replaced; the spans
 * the endpoint return path had to close (a driver fault).
 */
static uint8_t ipc_bulk_open;
static uint8_t ipc_bulk_saved[KOS_DAT_SAVE_SIZE(1u)];
/**
 * Fixed-core count of dispatch returns that forced a leaked bulk span closed;
 * wraps at 16 bits.
 */
uint16_t ipc_bulk_faults;
int16_t ipc_bulk_map(void);
void ipc_bulk_unmap(void);
/**
 * The staging buffer (kernel/syscall.c).
 */
extern uint8_t kos_user_copy_staging[];


/*
 * Frames and descriptors are bounded tables in fixed data. The endpoint table
 * holds one record per endpoint of the image's whole boot set plus the nucleus
 * FILE provider: production declares eight drivers with nine endpoints (hid
 * serves the keyboard and the mouse) and the IPC acceptance image eight
 * drivers with eight, so the capacity keeps headroom over the largest set an
 * image builds.
 */
#define IPC_ENDPOINT_MAX 12u
#define IPC_DESC_MAX 4u

/**
 * Private permanent dispatch record, copied from host metadata or synthesized
 * nucleus endpoint. busy is transient; cold pair is meaningful only for
 * IPC_EP_NUCLEUS. No wire ABI or caller ownership.
 */
struct ipc_endpoint {
	uint16_t dispatch; /* driver dispatch entry in the owner's domain */
	uint8_t class;
	uint8_t instance;
	uint8_t flags;
	uint8_t version;
	uint8_t number;    /* host-assigned endpoint number (1..N) */
	uint8_t busy;
	uint16_t bulk_base; /* the owner's bulk extent in the driver domain (5.2) */
	uint16_t bulk_size;
	uint8_t cold[2];    /* an in-process endpoint's cold set (3-4) */
};

/**
 * Boot-installed permanent endpoint metadata. busy changes around synchronous
 * dispatch; number maps refer to row+1, not endpoint number order.
 */
static struct ipc_endpoint endpoints[IPC_ENDPOINT_MAX];
/**
 * Loader/installer-owned count of initialized endpoint rows; never
 * decremented.
 */
static uint8_t endpoint_count;
/*
 * Each endpoint's table slot by number (index + 1; 0 = none): host numbers
 * 1..IPC_ENDPOINT_MAX, in-process numbers from IPC_EP_NUCLEUS_BASE. The two
 * kinds are installed in any order, so the slot is not the number; without the
 * map every lookup would scan.
 */
#define IPC_NUCLEUS_SLOTS 4u
/**
 * Boot-owned host endpoint-number to row+1 map;0 denotes no direct-map answer.
 */
static uint8_t host_slot[IPC_ENDPOINT_MAX + 1u];
/**
 * Boot-owned reserved nucleus-number to row+1 map;0 denotes no direct-map
 * answer.
 */
static uint8_t nucleus_slot[IPC_NUCLEUS_SLOTS];

/**
 * Publish supplied one-based slot for a host or reserved nucleus endpoint
 * number; unsupported number ranges have no direct-map entry and use
 * endpoint_for scanning. Loader serializes table mutation.
 */
static void endpoint_map(uint8_t number, uint8_t slot)
{
	if (number <= (uint8_t)IPC_ENDPOINT_MAX) {
		host_slot[number] = slot;
	} else if ((uint8_t)(number - IPC_EP_NUCLEUS_BASE) <
		   (uint8_t)IPC_NUCLEUS_SLOTS) {
		nucleus_slot[(uint8_t)(number - IPC_EP_NUCLEUS_BASE)] = slot;
	}
}

/**
 * Loader-owned fixed-core array of resolved endpoint numbers in manifest
 * order, unused tail zero. Overwritten for every image init; driver copies
 * dependencies it retains.
 */
uint8_t kos_driver_deps[KOS_IPC_DRIVER_MAX_DEPS];

/**
 * The endpoint being dispatched at each call level: api_bulk_read resolves the
 * calling driver from the innermost entry (drivers register one bulk extent
 * each).
 */
static const struct ipc_endpoint *call_owner[KOS_IPC_MAX_NESTING];

/**
 * Private captured buffer record: direction, capture depth, caller page-zero
 * identity, address/length and borrowed page list. desc_live controls
 * validity; no pointer survives outer release.
 */
struct ipc_desc {
	uint8_t dir;    /* KOS_IPC_DESC_IN / _OUT */
	uint8_t depth;  /* call level the descriptor belongs to */
	uint8_t latch;  /* caller execution latch (bank and page) */
	uint16_t addr;
	uint16_t length;
	const uint8_t *map; /* the pages the address resolves through, or 0
			     * for a nucleus address (fixed or common) */
};

/**
 * Fixed four-row captured descriptor pool; desc_live owns membership, depth
 * owns visibility, map is borrowed until outer call release.
 */
static struct ipc_desc descs[IPC_DESC_MAX];

/**
 * Serialized bitset of captured descriptors. Outer staged/syscall helpers
 * clear all bits; nested drivers only consume ancestor captures.
 */
static uint8_t desc_live;
/**
 * Immutable one-bit masks for four descriptor slots; index validated before
 * lookup.
 */
static const uint8_t desc_bit[IPC_DESC_MAX] = { 1u, 2u, 4u, 8u };

/**
 * Single fixed-core boundary frame for outermost nucleus calls. Its contents
 * are overwritten on every staged call; no nested shared-frame lifetime is
 * supported.
 */
static struct kos_ipc_frame call_frame;

/**
 * Serialized fixed-core dispatch depth; call_owner indices below depth
 * identify active bulk owners. Increment before invocation and decrement after
 * return.
 */
static uint8_t call_depth;

/**
 * Free-running 16-bit count incremented after completed descriptor or
 * bulk-to-descriptor copy. Current copy resolver has one page-window path; no
 * timing measurement is implied.
 */
uint16_t ipc_copy_window;
/**
 * Fixed-core 16-bit diagnostic counter reserved for slow copy outcomes;
 * current copy_move only increments ipc_copy_window.
 */
uint16_t ipc_copy_slow;

/**
 * IRQ ownership state: one driver handler per source, the granularity the
 * bootstrap interface documents (`irq_claim` claims *a* source). The timer
 * driver owns two channels - its tick and its event timer - and each needs its
 * own in-image handler. Every handler runs in the driver domain, so the window
 * selection is one constant for all of them.
 */
uint16_t irq_handler_entry[IRQ_SOURCE_COUNT];
/**
 * Driver claim-owned opaque context per IRQ source, consumed by trampoline
 * only for nonzero handler entry; cleared on release.
 */
uint16_t irq_handler_context[IRQ_SOURCE_COUNT];
/**
 * Fixed-core trampoline-owned flag set while driver handler executes, cleared
 * after exact DAT restore. Restricted callbacks use it to refuse foreground
 * operations.
 */
uint8_t ipc_irq_active;

/**
 * The one live borrow (api_borrow): the caller bytes lent as plain memory, its
 * direction and the call level that took it; borrow_len 0 is none. call_args
 * is the syscall's argument block, which lies in the caller's page 0 too, for
 * the overlap refusal.
 */
static uint16_t borrow_at;
/**
 * Single borrow validity and clamped byte length;0 means absent.
 * Release/owning dispatch invalidates it.
 */
static uint16_t borrow_len;
/**
 * Direction of currently valid borrow; stale when borrow_len is zero.
 */
static uint8_t borrow_dir;
/**
 * Taking dispatch depth used to preserve ancestor borrow across nested calls;
 * meaningful only with live borrow.
 */
static uint8_t borrow_depth;
/**
 * Serialized syscall argument-block address used for borrow overlap
 * exclusion;0 outside syscall object dispatch.
 */
static uint16_t call_args;

/* --- copy path helpers -------------------------------------------------- */

/**
 * Test nonzero length, addr >=6000h and the 16-bit wrapped end <=E000h. This
 * predicate does not reject wraparound or starts above E000h; callers must
 * supply genuinely bounded hot-domain ranges. It is not a complete
 * memory-safety check.
 */
static uint8_t in_driver_window(uint16_t addr, uint16_t length)
{
	return (uint8_t)(length != 0u && addr >= IPC_DRIVER_HOT_BASE &&
			 (uint16_t)(addr + length) <= IPC_DRIVER_HOT_END);
}

/**
 * Resolve nonempty driver-side range to the domain page list or NULL for
 * fixed/common nucleus memory. Reject wrapped nonzero ends; exact 10000h end
 * is accepted only for common memory. map is nonnull output, written only on
 * success. No mapping changes.
 */
static uint8_t driver_side(uint16_t addr, uint16_t length,
			   const uint8_t **map)
{
	uint16_t end = (uint16_t)(addr + length);

	if (length == 0u || (end != 0u && end < addr)) {
		return 0u;
	}
	if (addr >= IPC_DRIVER_HOT_BASE && end != 0u &&
	    end <= IPC_DRIVER_HOT_END) {
		*map = kos_driver_domain;
		return 1u;
	}
	if ((addr >= KOS_NUCLEUS_BASE && end != 0u &&
	     end <= KOS_DRIVER_STACK_BASE) || addr >= KOS_COMMON_BASE) {
		*map = (const uint8_t *)0;
		return 1u;
	}
	return 0u;
}

/**
 * Copy a nonempty subrange of borrowed captured desc in dir between caller
 * pages and driver_addr. Return length or EINVAL for extent/resolver refusal;
 * direction has already been checked by api_copy. kos_driver_copy owns its
 * temporary stack and copy-window restoration. Increment window counter only
 * after copying; no partial-copy failure is exposed.
 */
static int16_t copy_move(const struct ipc_desc *desc, uint16_t driver_addr,
			 uint16_t offset, uint16_t length, uint8_t dir)
{
	const uint8_t *driver_map;
	uint16_t caller_addr;

	if (length == 0u || offset > desc->length ||
	    length > (uint16_t)(desc->length - offset) ||
	    !driver_side(driver_addr, length, &driver_map)) {
		return -KOS_EINVAL;
	}
	caller_addr = (uint16_t)(desc->addr + offset);
	if (dir == KOS_IPC_DESC_IN) {
		kos_driver_copy(desc->map, caller_addr, driver_map,
				driver_addr, length);
	} else {
		kos_driver_copy(driver_map, driver_addr, desc->map,
				caller_addr, length);
	}
	++ipc_copy_window;
	return (int16_t)length;
}

/* --- descriptor capture and lookup -------------------------------------- */

#define desc_release_all() (desc_live = 0u)

/**
 * Reserve one of four fixed descriptor slots at current call_depth for
 * addr/length/dir and latch. Capture caller map when latch is nonzero, NULL
 * for nucleus direct memory. Return slot or -1 for invalid
 * extent/direction/capacity. Capturing outer call owns release; no bytes are
 * copied or lent.
 */
static int8_t desc_capture(uint8_t latch, uint16_t addr, uint16_t length,
			   uint8_t dir)
{
	uint8_t index;

	if (length == 0u || length > KOS_IPC_DESC_MAX || dir > 1u) {
		return (int8_t)-1;
	}
	if (addr < KOS_USER_BUFFER_BASE ||
	    (uint32_t)addr + length > 0x10000u) {
		return (int8_t)-1;
	}
	for (index = 0u; index < IPC_DESC_MAX; ++index) {
		if ((desc_live & desc_bit[index]) == 0u) {
			desc_live |= desc_bit[index];
			descs[index].dir = dir;
			descs[index].depth = call_depth;
			descs[index].latch = latch;
			descs[index].addr = addr;
			descs[index].length = length;
			descs[index].map = (latch != 0u)
				? kos_caller_map() : (const uint8_t *)0;
			return (int8_t)index;
		}
	}
	return (int8_t)-1;
}

/**
 * Return borrowed live descriptor only when id is in range and capture depth
 * is strictly below current call_depth; otherwise NULL. Its pointer expires
 * when the outer capturing call clears desc_live.
 */
static struct ipc_desc *desc_lookup(uint8_t id)
{
	if (id >= IPC_DESC_MAX) {
		return (struct ipc_desc *)0;
	}
	if ((desc_live & desc_bit[id]) == 0u || descs[id].depth >= call_depth) {
		return (struct ipc_desc *)0;
	}
	return &descs[id];
}

/* --- endpoint registration, lookup and dispatch -------------------------- */

/**
 * Resolve nonzero endpoint number through host/nucleus slot maps with
 * stored-number confirmation, then scan unsupported or missed ranges. Return
 * stable table row or NULL. Slots need not follow endpoint number order; no
 * table mutation.
 */
static struct ipc_endpoint *endpoint_for(uint8_t handle)
{
	/*
	 * The slot maps answer, confirmed by the stored number; a number outside both
	 * ranges falls back to a scan. Every call resolves an endpoint.
	 */
	struct ipc_endpoint *ep;
	uint8_t slot = 0u;
	uint8_t left;

	if (handle == 0u) {
		return (struct ipc_endpoint *)0;
	}
	if (handle <= (uint8_t)IPC_ENDPOINT_MAX) {
		slot = host_slot[handle];
	} else if ((uint8_t)(handle - IPC_EP_NUCLEUS_BASE) <
		   (uint8_t)IPC_NUCLEUS_SLOTS) {
		slot = nucleus_slot[(uint8_t)(handle - IPC_EP_NUCLEUS_BASE)];
	}
	if (slot != 0u) {
		ep = &endpoints[(uint8_t)(slot - 1u)];
		if (ep->number == handle) {
			return ep;
		}
	}
	ep = endpoints;
	for (left = endpoint_count; left != 0u; --left) {
		if (ep->number == handle) {
			return ep;
		}
		++ep;
	}
	return (struct ipc_endpoint *)0;
}

/**
 * Return installed flags for number, or zero when absent; zero also describes
 * an installed endpoint with no flags. Loader owns table lifetime.
 */
uint8_t ipc_endpoint_flags(uint8_t number)
{
	const struct ipc_endpoint *ep = endpoint_for(number);

	return (ep != (const struct ipc_endpoint *)0) ? ep->flags : 0u;
}

/**
 * Install a borrowed nonnull host record during serialized boot. Copy metadata
 * and bind its bulk extent permanently; reject full/duplicate table with
 * ENOSPC, dispatch outside6000h..DFFFh with EINVAL. Number-zero rejection
 * belongs to the loader, not this function. No allocation or rollback of prior
 * records.
 */
int8_t ipc_install_endpoint(const struct ipc_endpoint_record *record)
{
	struct ipc_endpoint *ep;

	/*
	 * The loader already checked the record against the container; the checks
	 * here protect the nucleus table (capacity, uniqueness) and the call
	 * machinery (a dispatch entry inside the driver window). The table also holds
	 * the in-process provider endpoints, which are installed above the host
	 * range, so uniqueness - not "slot == number - 1" - is the invariant.
	 */
	if (endpoint_count >= IPC_ENDPOINT_MAX ||
	    endpoint_for(record->number) != (struct ipc_endpoint *)0) {
		return (int8_t)(-KOS_ENOSPC);
	}
	if (record->entry < IPC_DRIVER_HOT_BASE ||
	    record->entry >= IPC_DRIVER_HOT_END) {
		return (int8_t)(-KOS_EINVAL);
	}
	ep = &endpoints[endpoint_count];
	ep->dispatch = record->entry;
	ep->class = record->class;
	ep->instance = record->instance;
	ep->flags = record->flags;
	ep->version = record->version;
	ep->number = record->number;
	ep->busy = 0u;
	ep->bulk_base = record->bulk_base;
	ep->bulk_size = record->bulk_size;
	++endpoint_count;
	endpoint_map(record->number, endpoint_count);
	return 0;
}

/**
 * The bound instance the dispatch that is running was entered for (see the
 * in-process endpoint block below).
 */
static uint8_t nucleus_call_handle;
/**
 * Serialized provider object identity published immediately around object
 * dispatch; reset to 0, not an ancestor identity stack.
 */
static uint8_t nucleus_call_object;

static int16_t ipc_call_endpoint(uint8_t number, struct kos_ipc_frame *frame);
static int16_t api_copy(uint8_t id, uint16_t offset, uint16_t driver_addr,
			uint16_t length, uint8_t dir);

/**
 * Close a leaked page-zero bulk span before restoring the driver domain and
 * increment ipc_bulk_faults. Clear borrow when its taking depth is this
 * dispatch or deeper; an ancestor borrow survives nested return. Runs while
 * call_depth still includes the returning dispatch.
 */
static void ipc_span_close(void)
{
	if (ipc_bulk_open != 0u) {
		ipc_bulk_unmap();
		++ipc_bulk_faults;
	}
	/*
	 * Nor does a borrow outlive the dispatch that took it.
	 */
	if (borrow_depth >= call_depth) {
		borrow_len = 0u;
	}
}

/*
 * The driver domain's hot tier at system entries 3-6, unless they show it
 * already (a driver-to-driver call). `saved` records what they showed, and
 * domain_leave puts it back.
 */
#define IPC_DOMAIN_SAVE KOS_DAT_SAVE_SIZE(KOS_DRIVER_DOMAIN_ENTRIES)
#define IPC_DOMAIN_SPAN KOS_DAT_SPAN(KOS_DRIVER_DOMAIN_FIRST_ENTRY, \
				     KOS_DRIVER_DOMAIN_ENTRIES)
#define domain_enter(saved) \
	kos_dat_span_enter(&kos_driver_domain[KOS_DRIVER_DOMAIN_FIRST_ENTRY], \
			   IPC_DOMAIN_SPAN, (saved))
#define domain_leave(saved) kos_dat_span_restore(saved)

/**
 * Invoke borrowed endpoint/frame while call_depth includes this level. Nucleus
 * entries map their captured cold pair and run on current stack; resident
 * outer calls use the fixed driver stack, nested calls reuse it. Code and save
 * arrays must survive remaps. Close resident span/borrow before restoring
 * saved domain; return signed dispatch result. Nucleus branch does not invoke
 * ipc_span_close.
 *
 * Implementation walkthrough:
 * 1. Select captured nucleus cold pair or resident-domain path; caller stack
 * and frame survive either mapping.
 * 2. Save domain entries before choosing outer private stack versus nested
 * reuse.
 * 3. Close owned span/borrow before returning to prior domain mapping.
 */
static int16_t invoke_endpoint(const struct ipc_endpoint *ep,
			       struct kos_ipc_frame *frame)
{
	uint8_t saved[IPC_DOMAIN_SAVE];
	uint8_t mapped;
	int16_t result;

	/*
	 * Phase 1 — Select captured nucleus cold pair or resident-domain path; caller
	 * stack and frame survive either mapping.
	 */
	if ((ep->flags & IPC_EP_NUCLEUS) != 0u) {
		int16_t (*dispatch)(uint8_t, uint8_t,
				    struct kos_ipc_frame *);

		mapped = kos_dat_span_enter(ep->cold,
					    KOS_DAT_SPAN(KOS_COLD_FIRST_ENTRY,
							 2u), saved);
		dispatch = (int16_t (*)(uint8_t, uint8_t,
					struct kos_ipc_frame *))ep->dispatch;
		result = dispatch(nucleus_call_handle, nucleus_call_object,
				  frame);
		if (mapped) {
			kos_dat_span_restore(saved);
		}
		return result;
	}
	/*
	 * Phase 2 — Save domain entries before choosing outer private stack versus
	 * nested reuse.
	 */
	mapped = domain_enter(saved);
	if (call_depth != 1u) {
		result = ipc_invoke_here(ep->dispatch, frame);
	} else {
		result = ipc_invoke(ep->dispatch, frame);
	}
	/*
	 * Phase 3 — Close owned span/borrow before returning to prior domain mapping.
	 */
	ipc_span_close();
	if (mapped) {
		domain_leave(saved);
	}
	return result;
}

/**
 * Validate endpoint presence, nonreentrant busy flag and nesting capacity
 * before publishing ownership. Return EINVAL, EBUSY or ENOSPC on refusal
 * without writing frame status. During successful invocation increment depth,
 * then decrement it, clear busy and write frame->status (signed result). frame
 * is borrowed nonnull visible storage; this function does not capture
 * descriptors or stage it.
 *
 * Implementation walkthrough:
 * 1. Publish busy/owner before incrementing depth and entering dispatch.
 * 2. Remove active depth before clearing busy and writing signed reply status.
 */
static int16_t ipc_call_endpoint(uint8_t handle, struct kos_ipc_frame *frame)
{
	struct ipc_endpoint *ep = endpoint_for(handle);
	int16_t result;

	if (ep == (struct ipc_endpoint *)0) {
		return -KOS_EINVAL;
	}
	if (ep->busy && (ep->flags & KOS_IPC_EP_REENTRANT) == 0u) {
		return -KOS_EBUSY;
	}
	if (call_depth >= KOS_IPC_MAX_NESTING) {
		return -KOS_ENOSPC;
	}
	/*
	 * Phase 1 — Publish busy/owner before incrementing depth and entering
	 * dispatch.
	 */
	ep->busy = 1u;
	call_owner[call_depth] = ep;
	++call_depth;
	result = invoke_endpoint(ep, frame);
	/*
	 * Phase 2 — Remove active depth before clearing busy and writing signed reply
	 * status.
	 */
	--call_depth;
	ep->busy = 0u;
	frame->status = result;
	return result;
}

/* --- in-process (nucleus) endpoints ------------------------------------- */

/*
 * ipc_call_object() writes the nucleus identity statics immediately before the
 * dispatch and invoke_endpoint()'s nucleus branch reads them; every other
 * entry (a driver calling a dependency, nucleus code calling a class) leaves
 * them zero, because neither has a handle table entry.
 */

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
							struct kos_ipc_frame *frame))
{
	struct ipc_endpoint *ep;

	if (endpoint_count >= IPC_ENDPOINT_MAX || number == 0u ||
	    number < IPC_EP_NUCLEUS_BASE || dispatch == (void *)0 ||
	    endpoint_for(number) != (struct ipc_endpoint *)0 ||
	    (flags & (uint8_t)~KOS_IPC_EP_REENTRANT) != 0u) {
		return (int8_t)(-KOS_EINVAL);
	}
	ep = &endpoints[endpoint_count];
	ep->dispatch = (uint16_t)dispatch;
	ep->class = 0u;
	ep->instance = 0u;
	ep->flags = (uint8_t)(flags | IPC_EP_NUCLEUS);
	ep->version = 0u;
	ep->number = number;
	ep->busy = 0u;
	ep->bulk_base = 0u;
	ep->bulk_size = 0u;
	/*
	 * The installer runs in the dispatch's cold set (config/ residency-mk2.json
	 * keeps the provider with its installer).
	 */
	ep->cold[0] = ((volatile uint8_t *)KOS_DAT_SYSTEM)
		[KOS_COLD_FIRST_ENTRY];
	ep->cold[1] = ((volatile uint8_t *)KOS_DAT_SYSTEM)
		[KOS_COLD_FIRST_ENTRY + 1u];
	++endpoint_count;
	endpoint_map(number, endpoint_count);
	return 0;
}

/**
 * Set serialized nucleus handle/object identity around one endpoint dispatch
 * and reset both to zero afterward. Return signed status; completed invocation
 * writes frame->status, early refusal need not. Does not save an ancestor
 * identity, capture a descriptor or stage frame; caller owns visible nonnull
 * frame and outermost identity lifetime.
 */
int16_t ipc_call_object(uint8_t endpoint, uint8_t object, uint8_t handle,
			struct kos_ipc_frame *frame)
{
	int16_t result;

	nucleus_call_handle = handle;
	nucleus_call_object = object;
	result = ipc_call_endpoint(endpoint, frame);
	nucleus_call_handle = 0u;
	nucleus_call_object = 0u;
	return result;
}

/**
 * Copy length<=KOS_SYSCALL_STAGE_SIZE bytes from nucleus-owned
 * kos_user_copy_staging to live OUT descriptor at offset. Caller prevalidates
 * staging capacity and fills bytes first; api_copy validates
 * descriptor/destination range only. Return length or EBUSY/EINVAL. Shared
 * staging is serialized, not common-resident.
 */
int16_t ipc_nucleus_copy_out(uint8_t desc, uint16_t offset, uint16_t length)
{
	return api_copy(desc, offset, (uint16_t)kos_user_copy_staging, length,
			KOS_IPC_DESC_OUT);
}

/* --- nucleus-side calls -------------------------------------------------- */

/**
 * Serialized outermost nucleus call: copy nonnull frame through global fixed
 * call_frame and copy reply back. Return EINVAL for NULL, otherwise endpoint
 * status and always set returned frame->status, including dispatch refusal.
 * Incoming desc is retained, not forced to NONE; descriptor-less callers
 * initialize it. No caller descriptor is captured; shared frame is not
 * nested-safe.
 */
int16_t ipc_nucleus_call(uint8_t handle, struct kos_ipc_frame *frame)
{
	int16_t result;

	if (frame == (struct kos_ipc_frame *)0) {
		return -KOS_EINVAL;
	}
	call_frame = *frame;
	result = ipc_call_endpoint(handle, &call_frame);
	*frame = call_frame;
	frame->status = result;
	return result;
}

/**
 * Serialized outermost descriptor call. Clear global descriptor set, capture
 * addr/length/dir through latch, stage nonnull frame in fixed call_frame,
 * dispatch and copy result/status back, then clear descriptors. NULL/capture
 * refusal returns EINVAL before reply mutation. No live ancestor
 * descriptors/shared-frame calls may span this helper.
 *
 * Implementation walkthrough:
 * 1. Start serialized outer capture with no ancestor descriptors.
 * 2. Stage visible frame and publish captured id only after successful
 * capture.
 * 3. Clear all borrowed descriptor lifetimes after reply copy.
 */
static int16_t ipc_nucleus_call_desc(uint8_t handle, struct kos_ipc_frame *frame,
				     uint8_t latch, uint16_t addr,
				     uint16_t length, uint8_t dir)
{
	int8_t id;
	int16_t result;

	if (frame == (struct kos_ipc_frame *)0) {
		return -KOS_EINVAL;
	}
	/*
	 * Phase 1 — Start serialized outer capture with no ancestor descriptors.
	 */
	desc_release_all();
	id = desc_capture(latch, addr, length, dir);
	if (id < 0) {
		return -KOS_EINVAL;
	}
	/*
	 * Phase 2 — Stage visible frame and publish captured id only after successful
	 * capture.
	 */
	call_frame = *frame;
	call_frame.desc = (uint8_t)id;
	result = ipc_call_endpoint(handle, &call_frame);
	*frame = call_frame;
	frame->status = result;
	/*
	 * Phase 3 — Clear all borrowed descriptor lifetimes after reply copy.
	 */
	desc_release_all();
	return result;
}

/**
 * Serialized outermost FILE/provider call through borrowed stable page list
 * map (NULL means direct nucleus memory). Reject NULL frame or
 * length>KOS_IPC_DESC_MAX. Nonzero length installs OUT descriptor 0; zero
 * length retains incoming frame desc, so descriptor-less callers set NONE.
 * Stage globally, dispatch object/handle, copy reply/status back and clear
 * descriptors. No concurrent/nested shared-frame lifetime is permitted; caller
 * validates map/address extent.
 *
 * Implementation walkthrough:
 * 1. Replace global descriptor set in serialized outer context.
 * 2. Capture borrowed map only for nonempty output, retaining incoming desc at
 * zero length.
 * 3. Dispatch visible frame then copy reply before descriptor release.
 */
int16_t ipc_nucleus_call_pages(uint8_t endpoint, uint8_t object,
			       uint8_t handle, struct kos_ipc_frame *frame,
			       const uint8_t *map, uint16_t addr,
			       uint16_t length)
{
	int16_t result;

	if (frame == (struct kos_ipc_frame *)0 || length > KOS_IPC_DESC_MAX) {
		return -KOS_EINVAL;
	}
	/*
	 * Phase 1 — Replace global descriptor set in serialized outer context.
	 */
	desc_release_all();
	call_frame = *frame;
	/*
	 * Phase 2 — Capture borrowed map only for nonempty output, retaining incoming
	 * desc at zero length.
	 */
	if (length != 0u) {
		descs[0].dir = KOS_IPC_DESC_OUT;
		descs[0].depth = call_depth;
		descs[0].latch = 0u;
		descs[0].addr = addr;
		descs[0].length = length;
		descs[0].map = map;
		desc_live = desc_bit[0];
		call_frame.desc = 0u;
	}
	/*
	 * Phase 3 — Dispatch visible frame then copy reply before descriptor release.
	 */
	result = ipc_call_object(endpoint, object, handle, &call_frame);
	*frame = call_frame;
	frame->status = result;
	desc_release_all();
	return result;
}

/**
 * Use gate-saved caller page-zero identity to capture nonempty addr/length/dir
 * for the serialized outermost staged call. Return descriptor/endpoint status
 * and copy reply per ipc_nucleus_call_desc; no independent ownership transfer.
 */
int16_t ipc_nucleus_call_gate(uint8_t handle, struct kos_ipc_frame *frame,
			      uint16_t addr, uint16_t length, uint8_t dir)
{
	return ipc_nucleus_call_desc(handle, frame, ipc_gate_latch(), addr,
				     length, dir);
}


/* --- the driver bootstrap interface ------------------------------------ */

/*
 * Exported api_* callbacks must remain fixed/common while the resident domain
 * occupies entries 3-6; tools/mapcheck.py enforces their residency.
 */

/*
 * Exported api_* callbacks must remain fixed/common while the resident domain
 * occupies entries 3-6; tools/mapcheck.py enforces their residency.
 */

/**
 * Refuse IRQ/bulk span with EBUSY, absent/wrong-direction live descriptor with
 * EINVAL; otherwise copy requested offset/length through copy_move. Captured
 * outer owner retains descriptor lifetime; driver address stays readable for
 * the copy.
 */
static int16_t api_copy(uint8_t id, uint16_t offset, uint16_t driver_addr,
			uint16_t length, uint8_t dir)
{
	struct ipc_desc *desc;

	if (ipc_irq_active | ipc_bulk_open) {
		return -KOS_EBUSY;
	}
	desc = desc_lookup(id);
	if (desc == (struct ipc_desc *)0 || desc->dir != dir) {
		return -KOS_EINVAL;
	}
	return copy_move(desc, driver_addr, offset, length, dir);
}

/**
 * Synchronous dependency call using borrowed visible frame; set frame op
 * before endpoint routing. IRQ/bulk span returns EBUSY before mutation.
 * Endpoint refusal may leave frame status unchanged; completed dispatch writes
 * it. Peer calls share driver-domain mapping and descriptor lifetimes.
 */
int16_t api_call(uint8_t dependency_ref, uint8_t op,
			struct kos_ipc_frame *frame)
{
	if (ipc_irq_active | ipc_bulk_open) {
		return -KOS_EBUSY;
	}
	frame->op = op;
	return ipc_call_endpoint(dependency_ref, frame);
}

/**
 * Copy length bytes from live IN descriptor at offset to dst; return length or
 * EBUSY/EINVAL from api_copy. dst must be visible driver-side memory, with no
 * ownership transfer.
 */
int16_t api_copy_in(uint8_t desc, uint16_t offset, uint16_t dst,
			   uint16_t length)
{
	return api_copy(desc, offset, dst, length, KOS_IPC_DESC_IN);
}

/**
 * Copy length bytes from src to live OUT descriptor at offset; return length
 * or EBUSY/EINVAL from api_copy. src remains borrowed throughout the copy.
 */
int16_t api_copy_out(uint8_t desc, uint16_t offset, uint16_t src,
			    uint16_t length)
{
	return api_copy(desc, offset, src, length, KOS_IPC_DESC_OUT);
}

/**
 * Move nonempty src/dst within the current domain using direct page-copy
 * semantics; IRQ returns EBUSY, in_driver_window refusal EINVAL. Return length
 * after copy. The hot-range predicate uses wrapped 16-bit ends and does not
 * fully validate ranges; caller supplies nonwrapping6000h..DFFFh extents. A
 * bulk span is not independently refused here.
 */
int16_t api_move(uint16_t src, uint16_t dst, uint16_t length)
{
	if (ipc_irq_active) {
		return -KOS_EBUSY;
	}
	if (!in_driver_window(src, length) || !in_driver_window(dst, length)) {
		return -KOS_EINVAL;
	}
	/*
	 * Both ends are mapped (the domain): one LDIR.
	 */
	kos_pages_copy((const uint8_t *)0, src, (const uint8_t *)0, dst,
		       length);
	return (int16_t)length;
}

/*
 * A driver's bulk data uses the logical boot/bulk tier 0000h-5FFFh.
 * kos_driver_copy resolves domain pages on both sides, uses its own stack and
 * restores the driver's copy-window mappings before returning.
 */
/**
 * Copy length bytes between two logical driver-domain addresses through
 * kos_driver_copy and return length. Caller validates both extents; copy
 * primitive owns private stack/window restoration and exposes no failure
 * result.
 */
static int16_t bulk_transfer(uint16_t src, uint16_t dst, uint16_t length)
{
	kos_driver_copy(kos_driver_domain, src, kos_driver_domain, dst,
			length);
	return (int16_t)length;
}

/*
 * The calling driver's bulk range: `length` bytes at `offset` of the extent
 * registered with the endpoint being dispatched, as its driver-domain address,
 * or IPC_BULK_NONE when the range is not wholly inside it (or no driver call
 * is running). The range ends at or below the hot tier, so the address is
 * never IPC_BULK_NONE itself.
 */
#define IPC_BULK_NONE 0xFFFFu

/**
 * Resolve nonempty offset/length inside current call owner bulk extent below
 * 6000h. Return logical address or FFFFh for no call/out-of-extent; owner
 * metadata is installed at boot. No mapping change or borrowing.
 */
static uint16_t bulk_source(uint16_t offset, uint16_t length)
{
	const struct ipc_endpoint *owner;
	uint16_t at;

	if (call_depth == 0u) {
		return IPC_BULK_NONE;
	}
	owner = call_owner[call_depth - 1u];
	if (owner->bulk_size == 0u || length == 0u ||
	    offset > owner->bulk_size ||
	    length > (uint16_t)(owner->bulk_size - offset)) {
		return IPC_BULK_NONE;
	}
	at = (uint16_t)(owner->bulk_base + offset);
	if ((uint32_t)at + length > IPC_DRIVER_HOT_BASE) {
		return IPC_BULK_NONE;
	}
	return at;
}

/**
 * Copy current endpoint-owned bulk offset/length to dst; EBUSY in IRQ/span,
 * EINVAL for absent/out-of-bulk or in_driver_window refusal, otherwise length.
 * Caller provides nonwrapping hot destination: in_driver_window alone does not
 * enforce it. Temporary copy mappings are restored by kos_driver_copy.
 */
int16_t api_bulk_read(uint16_t offset, uint16_t dst, uint16_t length)
{
	uint16_t src;

	if (ipc_irq_active | ipc_bulk_open) {
		return -KOS_EBUSY;
	}
	src = bulk_source(offset, length);
	if (src == IPC_BULK_NONE || !in_driver_window(dst, length)) {
		return -KOS_EINVAL;
	}
	return bulk_transfer(src, dst, length);
}

/**
 * Copy src into current endpoint-owned bulk offset/length; EBUSY in IRQ/span,
 * EINVAL for bulk/predicate refusal, otherwise length. Caller supplies
 * nonwrapping hot source; wrapped-end hot predicate is incomplete. Endpoint
 * bulk ownership is not transferred.
 */
int16_t api_bulk_write(uint16_t offset, uint16_t src, uint16_t length)
{
	uint16_t dst;

	if (ipc_irq_active | ipc_bulk_open) {
		return -KOS_EBUSY;
	}
	dst = bulk_source(offset, length);
	if (dst == IPC_BULK_NONE || !in_driver_window(src, length)) {
		return -KOS_EINVAL;
	}
	return bulk_transfer(src, dst, length);
}


/**
 * Copy endpoint-owned bulk offset bulk directly to OUT descriptor id at
 * offset. Return EBUSY in IRQ/span, EINVAL for unavailable
 * descriptor/direction/bulk/range, else length and increment copy counter.
 * Borrowed descriptor/map remain owned by outer capture; private copy stack
 * restores domain windows.
 */
int16_t api_bulk_copy_out(uint8_t id, uint16_t offset, uint16_t bulk,
			  uint16_t length)
{
	const struct ipc_desc *desc;
	uint16_t src;
	uint16_t caller_addr;

	if (ipc_irq_active | ipc_bulk_open) {
		return -KOS_EBUSY;
	}
	desc = desc_lookup(id);
	src = bulk_source(bulk, length);
	if (desc == (struct ipc_desc *)0 || desc->dir != KOS_IPC_DESC_OUT ||
	    src == IPC_BULK_NONE || offset > desc->length ||
	    length > (uint16_t)(desc->length - offset)) {
		return -KOS_EINVAL;
	}
	caller_addr = (uint16_t)(desc->addr + offset);
	kos_driver_copy(kos_driver_domain, src, desc->map, caller_addr,
			length);
	++ipc_copy_window;
	return (int16_t)length;
}

/**
 * Early-console SIO0/B control/status port binding; direct reads inspect
 * receive readiness.
 */
static __sfr __at KOS_SIO0B_CTRL ipc_sio_ctrl;
/**
 * Early-console SIO0/B data port binding; direct reads consume a byte.
 */
static __sfr __at KOS_SIO0B_DATA ipc_sio_data;

/**
 * Attempt one common-resident early-console byte; bounded transmitter timeout
 * can silently drop it. No result, allocation or descriptor access;
 * independent of resident console ownership.
 */
void api_console_putc(uint8_t byte)
{
	/*
	 * The early console path stays nucleus-owned and common-resident.
	 */
	early_console_putc((char)byte);
}

/**
 * Sample SIO0/B RR0 and return 1 when RX data is available, else 0; no byte is
 * consumed. This directly accesses the early-console channel.
 */
int8_t api_console_poll(void)
{
	return (int8_t)((ipc_sio_ctrl & KOS_SIO_RR0_RX_AVAILABLE) != 0u
			? 1 : 0);
}

/**
 * Read SIO0/B data unconditionally and return its byte as int8_t. Caller polls
 * first; high-bit bytes appear negative in this callback type. No readiness
 * check.
 */
int8_t api_console_getc(void)
{
	return (int8_t)ipc_sio_data;
}

/* --- IRQ ownership: nucleus vectoring, driver handler ------------------- */

/*
 * The trampoline is assembly (ipc_asm.asm), which reads the three tables
 * above: its path is the interrupt latency of every driver handler.
 */
extern void ipc_irq_trampoline(void *context);

/**
 * Claim source with handler in 6000h..DFFFh and arbitrary context. Invalid
 * source/entry returns EINVAL, occupied source or executive refusal EBUSY.
 * Publish entry/context before executive claim; failed claim clears entry
 * only. Caller serializes ownership and keeps code/context resident; no
 * per-process cleanup.
 */
int8_t api_irq_claim(uint8_t source, uint16_t handler,
			    uint16_t context)
{
	if (source >= IRQ_SOURCE_COUNT ||
	    handler < IPC_DRIVER_HOT_BASE ||
	    handler >= IPC_DRIVER_HOT_END) {
		return (int8_t)(-KOS_EINVAL);
	}
	if (irq_handler_entry[source] != 0u) {
		return (int8_t)(-KOS_EBUSY);
	}
	irq_handler_entry[source] = handler;
	irq_handler_context[source] = context;
	if (irq_claim((irq_source_t)source, ipc_irq_trampoline,
		      (void *)(uint16_t)source) != IRQ_OK) {
		irq_handler_entry[source] = 0u;
		return (int8_t)(-KOS_EBUSY);
	}
	return 0;
}

/**
 * Release executive source and clear driver entry/context on success. Invalid
 * source or executive refusal returns ENOENT; no owner identity check is added
 * here. Handler must not be executing when its storage is repurposed.
 */
int8_t api_irq_release(uint8_t source)
{
	if (source >= IRQ_SOURCE_COUNT ||
	    irq_release((irq_source_t)source) != IRQ_OK) {
		return (int8_t)(-KOS_ENOENT);
	}
	irq_handler_entry[source] = 0u;
	irq_handler_context[source] = 0u;
	return 0;
}

/**
 * Post sub through event engine using interrupted/foreground identity. Ignore
 * foreground posts inside a bulk span; IRQ posts may proceed because that span
 * belongs to interrupted code. Invalid subscription handling belongs to event
 * engine; no queue delivery occurs here.
 */
void api_event_post(uint16_t sub)
{
	uint8_t bank;

	/*
	 * The span's own driver may not post; a handler that interrupted a span posts
	 * as from anywhere else (the span is not its state).
	 */
	if (ipc_bulk_open != 0u && ipc_irq_active == 0u) {
		return;
	}
	bank = kos_event_post_bank((uint8_t)(ipc_irq_active ? 1u : 0u));

	kos_event_post(sub, bank);
}

/**
 * Open one page-zero span or return EBUSY if already open. Publish open flag
 * before forcing domain page 0 at system entry 0 and saving prior mapping.
 * Internal caller owns IRQ/borrow exclusion and code/stack visibility; no
 * allocation or status from mapping primitive.
 *
 * Implementation walkthrough:
 * 1. Reject nested span before publishing any mapping state.
 * 2. Publish ownership before replacing page zero; fixed execution remains
 * visible.
 */
int16_t ipc_bulk_map(void)
{
	/*
	 * Phase 1 — Reject nested span before publishing any mapping state.
	 */
	if (ipc_bulk_open != 0u) {
		return -KOS_EBUSY;
	}
	/*
	 * Phase 2 — Publish ownership before replacing page zero; fixed execution
	 * remains visible.
	 */
	ipc_bulk_open = 1u;
	(void)kos_dat_span_force(kos_driver_domain, KOS_DAT_SPAN(0u, 1u),
				 ipc_bulk_saved);
	return 0;
}

/**
 * If a span is open, restore saved entry 0 before clearing open flag; closed
 * span is a no-op. Fixed code/common or fixed stack and saved mapping remain
 * visible through restore. No IRQ state change or failure result.
 *
 * Implementation walkthrough:
 * 1. Leave closed spans untouched.
 * 2. Restore saved page zero before clearing ownership.
 */
void ipc_bulk_unmap(void)
{
	/*
	 * Phase 1 — Leave closed spans untouched.
	 */
	if (ipc_bulk_open == 0u) {
		return;
	}
	/*
	 * Phase 2 — Restore saved page zero before clearing ownership.
	 */
	kos_dat_span_restore(ipc_bulk_saved);
	ipc_bulk_open = 0u;
}

/**
 * Refuse IRQ or live borrow with EBUSY, then open page-zero bulk span. Caller
 * must end span before return; dispatch closes leaks and counts them. While
 * open caller frame/page-zero buffers are unavailable and restricted callbacks
 * refuse.
 */
int16_t api_bulk_map(void)
{
	if (ipc_irq_active) {
		return -KOS_EBUSY;
	}
	/*
	 * A span replaces system entry 0, the alias a borrow lends.
	 */
	if (borrow_len != 0u) {
		return -KOS_EBUSY;
	}
	return ipc_bulk_map();
}

/**
 * Lend nonzero descriptor subrange only from captured caller page 0 still
 * aliased at system entry 0. Reject IRQ/span/existing borrow, wrong
 * direction/identity/range and overlap of five-byte receiver prefix or data
 * with call argument block. Clamp to descriptor/page boundary, publish single
 * borrow and write nonnull len only on success; return address or NULL. Borrow
 * lasts until release or taking dispatch returns; does not allocate/remap.
 *
 * Implementation walkthrough:
 * 1. Exclude incompatible lifetimes and validate descriptor
 * identity/direction.
 * 2. Clamp the lent run to descriptor and caller page zero.
 * 3. Protect argument block including the receiver prefix before publishing
 * borrow.
 * 4. Commit one borrow only after every refusal check; release belongs to
 * dispatch.
 */
uint8_t *api_borrow(uint8_t id, uint16_t offset, uint16_t length,
		    uint8_t dir, uint16_t *len)
{
	const struct ipc_desc *desc;
	uint16_t at;

	/*
	 * Phase 1 — Exclude incompatible lifetimes and validate descriptor
	 * identity/direction.
	 */
	if (ipc_irq_active | ipc_bulk_open || borrow_len != 0u) {
		return (uint8_t *)0;
	}
	desc = desc_lookup(id);
	if (desc == (const struct ipc_desc *)0 || desc->dir != dir ||
	    desc->latch == 0u || length == 0u || offset >= desc->length ||
	    desc->latch != ((volatile const uint8_t *)KOS_DAT_SYSTEM)[0]) {
		return (uint8_t *)0;
	}
	/*
	 * Phase 2 — Clamp the lent run to descriptor and caller page zero.
	 */
	if (length > (uint16_t)(desc->length - offset)) {
		length = (uint16_t)(desc->length - offset);
	}
	at = (uint16_t)(desc->addr + offset);
	if (at < KOS_IPC_BORROW_BASE || at >= KOS_DAT_PAGE_SIZE) {
		return (uint8_t *)0;
	}
	if (length > (uint16_t)(KOS_DAT_PAGE_SIZE - at)) {
		length = (uint16_t)(KOS_DAT_PAGE_SIZE - at);
	}
	/*
	 * Phase 3 — Protect argument block including the receiver prefix before
	 * publishing borrow.
	 */
	if (call_args != 0u &&
	    (uint16_t)(at - 5u) <
		    (uint16_t)(call_args + sizeof(struct kos_ipc_call_args)) &&
	    call_args < (uint16_t)(at + length)) {
		return (uint8_t *)0;
	}
	/*
	 * Phase 4 — Commit one borrow only after every refusal check; release belongs
	 * to dispatch.
	 */
	borrow_at = at;
	borrow_len = length;
	borrow_dir = dir;
	borrow_depth = call_depth;
	*len = length;
	return (uint8_t *)at;
}

/**
 * Invalidate the single global borrow by clearing its length; no mapping
 * change, memory copy or owner check. Driver must stop using lent address
 * before release.
 */
void api_borrow_release(void)
{
	borrow_len = 0u;
}

/**
 * Return addr when dir and entire addr/length lie within live borrow,
 * otherwise NULL. Zero length is accepted at its endpoint. Validation does not
 * extend borrow lifetime or grant ownership.
 */
uint8_t *api_borrowed(uint16_t addr, uint16_t length, uint8_t dir)
{
	if (borrow_len != 0u && dir == borrow_dir && addr >= borrow_at &&
	    length <= borrow_len &&
	    (uint16_t)(addr - borrow_at) <= (uint16_t)(borrow_len - length)) {
		return (uint8_t *)addr;
	}
	return (uint8_t *)0;
}

/**
 * Immutable fixed-core callback table in driver_api field order. Boot bundle
 * borrows it for driver lifetime; no dynamic replacement or version
 * negotiation.
 */
static const struct driver_api ipc_api = {
	api_call,
	api_copy_in,
	api_copy_out,
	api_move,
	api_bulk_read,
	api_bulk_write,
	api_console_putc,
	api_console_poll,
	api_console_getc,
	api_irq_claim,
	api_irq_release,
	api_event_post,
	api_bulk_map,
	ipc_bulk_unmap,
	api_bulk_copy_out,
	api_borrow,
	api_borrow_release,
	api_borrowed,
};

/**
 * The bootstrap bundle lives in fixed nucleus data and stays visible while the
 * driver domain is mapped.
 */
static struct driver_boot driver_boot_bundle = {
	&ipc_api,
	kos_driver_deps,
};

/**
 * Return borrowed fixed bootstrap bundle; API pointer persists, deps contents
 * are overwritten for each image init. Copy dependency bytes needed after init
 * into driver-owned state.
 */
const struct driver_boot *driver_boot(void)
{
	return &driver_boot_bundle;
}

/**
 * Run valid entry once on caller common boot stack with domain entries 3..6.
 * boot!=0 additionally captures/masks IRQs and maps domain page 0; restore
 * domain before page 0 and IFF. Return entry A status, without validating
 * address or interpreting failure. arg and code/save storage must survive
 * remaps; init receives bootstrap pointer.
 *
 * Implementation walkthrough:
 * 1. For boot, mask IRQs before replacing page zero.
 * 2. Map domain hot pages and invoke entry on stable common boot stack.
 * 3. Restore hot pages, then boot page zero and original IFF.
 */
uint8_t ipc_driver_run(uint16_t entry, uint16_t arg, uint8_t boot)
{
	uint8_t saved[IPC_DOMAIN_SAVE];
	uint8_t page0[KOS_DAT_SAVE_SIZE(1u)];
	uint8_t mapped;
	uint8_t token = 0u;
	uint8_t status;

	/*
	 * Phase 1 — For boot, mask IRQs before replacing page zero.
	 */
	if (boot) {
		token = irq_arch_lock();
		(void)kos_dat_span_force(kos_driver_domain,
					 KOS_DAT_SPAN(0u, 1u), page0);
	}
	/*
	 * Phase 2 — Map domain hot pages and invoke entry on stable common boot
	 * stack.
	 */
	mapped = domain_enter(saved);
	status = ((uint8_t (*)(uint16_t))entry)(arg);
	/*
	 * Phase 3 — Restore hot pages, then boot page zero and original IFF.
	 */
	if (mapped) {
		domain_leave(saved);
	}
	if (boot) {
		kos_dat_span_restore(page0);
		irq_arch_unlock(token);
	}
	return status;
}

/* --- syscall entry ------------------------------------------------------- */

/**
 * Dispatch prevalidated page-zero args to resolved endpoint/object. Clear
 * descriptors, optionally capture one caller buffer, stamp frame desc and
 * expose argument address for borrow overlap checks. Descriptor refusal writes
 * args->status=EINVAL only. Completed invocation writes frame.status; endpoint
 * early refusal may not. Always write args->status after attempted dispatch,
 * reset object/borrow-argument identity and clear descriptors. Return signed
 * primary status published carry-clear by syscall; both status fields are
 * distinct.
 *
 * Implementation walkthrough:
 * 1. Discard old captures before validating optional caller buffer.
 * 2. Publish descriptor and object/argument identity before synchronous
 * dispatch.
 * 3. Clear exposed identity, write separate status and end descriptor
 * lifetime.
 */
int16_t ipc_syscall_call_object(struct kos_ipc_call_args *args,
				uint8_t endpoint, uint8_t object)
{
	uint8_t id = KOS_IPC_DESC_NONE;
	int16_t result;

	/*
	 * Phase 1 — Discard old captures before validating optional caller buffer.
	 */
	desc_release_all();
	if (args->length != 0u) {
		int8_t got = desc_capture(ipc_gate_latch(), args->buffer,
					  args->length, args->direction);

		if (got < 0) {
			args->status = -KOS_EINVAL;
			return -KOS_EINVAL;
		}
		id = (uint8_t)got;
	}
	/*
	 * The block is in the caller window (the syscall body checked it), which the
	 * driver mapping shows too, so the frame is passed in place: the reply lands
	 * where the caller reads it, with no frame copy in either direction. The
	 * bound instance rides along as in ipc_call_object.
	 */
	/*
	 * Phase 2 — Publish descriptor and object/argument identity before
	 * synchronous dispatch.
	 */
	args->frame.desc = id;
	nucleus_call_handle = args->handle;
	nucleus_call_object = object;
	call_args = (uint16_t)args;
	result = ipc_call_endpoint(endpoint, &args->frame);
	/*
	 * Phase 3 — Clear exposed identity, write separate status and end descriptor
	 * lifetime.
	 */
	call_args = 0u;
	nucleus_call_handle = 0u;
	nucleus_call_object = 0u;
	args->status = result;
	desc_release_all();
	return result;
}
