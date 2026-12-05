/*
 * KonaOS VFS part: the handle table.
 */
/*
 * Process filesystem state. Owns the single global handle table and the
 * per-process CWD pool that expose the namespace to native programs. Both are
 * `_DATA` state; the provider handles they hold never leave the kernel, and
 * the handle a process names is its own per-process number. The table is
 * global, not per-process: KonaOS is single-tasking, so a suspended parent's
 * handles stay allocated while its child runs. A full table is KOS_EMFILE;
 * every handle-taking operation verifies range, owner and the bound mark and
 * reports KOS_EINVAL on any mismatch. CWD slots are a static pool of
 * KOS_EXEC_MAX_DEPTH canonical paths, allocated at process start and released
 * at exit. The kernel launcher has no slot and its CWD is the constant `/`.
 * These VFS bodies run with their assigned nucleus cold set; no function
 * declares an automatic object larger than 32 bytes (the gate stack is shared
 * and small).
 */

#include "kernel/event/event.h"
#include "kernel/vfs/vfs.h"
#include "process.h"

#include "mod.h"

/**
 * Global owner-tagged pool retained across suspended parents. ownerFFh marks
 * free; reserved owner/number with endpoint 0 is unbound, then nonzero
 * endpoint publishes initialized payload.
 */
struct vfs_handle_entry vfs_handles[VFS_HANDLE_MAX];

/**
 * Lifecycle-owned CWD pool ownership; FFh marks free. Paths are copied at
 * process start and cleared at exit.
 */
static uint8_t vfs_cwd_owner[KOS_EXEC_MAX_DEPTH];
static char vfs_cwd_path[KOS_EXEC_MAX_DEPTH][KOS_PATH_MAX];

/**
 * Copy borrowed NUL-terminated src to dst of KOS_PATH_MAX bytes, truncating to
 * 127 usable bytes and always appending NUL. No error result; callers provide
 * distinct stable buffers.
 */
static void vfs_path_copy(char *dst, const char *src)
{
	uint16_t i = 0;

	while (src[i] != '\0' && i + 1u < KOS_PATH_MAX) {
		dst[i] = src[i];
		++i;
	}
	dst[i] = '\0';
}

/**
 * Clear handle ownership/type/number/endpoint/object/flags and inline ROMFS
 * payload, mark every CWD owner free/empty. Called once before use; memo
 * pointers are revalidated rather than cleared. No provider teardown, so do
 * not reset live objects.
 */
void vfs_fs_state_init(void)
{
	uint8_t i;

	for (i = 0; i < VFS_HANDLE_MAX; ++i) {
		vfs_handles[i].owner = VFS_FD_NONE;
		vfs_handles[i].type = VFS_DESC_FREE;
		vfs_handles[i].number = 0;
		vfs_handles[i].endpoint = 0;
		vfs_handles[i].object = 0;
		vfs_handles[i].flags = 0;
		vfs_handles[i].u.ns.romfs.offset = 0;
		vfs_handles[i].u.ns.romfs.size = 0;
		vfs_handles[i].u.ns.romfs.flags = 0;
		vfs_handles[i].u.ns.offset = 0;
		vfs_handles[i].u.ns.flags = 0;
	}
	for (i = 0; i < KOS_EXEC_MAX_DEPTH; ++i) {
		vfs_cwd_owner[i] = VFS_FD_NONE;
		vfs_cwd_path[i][0] = '\0';
	}
}

/**
 * Make borrowed nonnull entry free by clearing
 * owner/type/number/endpoint/object/flags. Union payload is intentionally
 * retained and must be initialized before a future binding publishes endpoint.
 */
static void vfs_handle_clear(struct vfs_handle_entry *entry)
{
	entry->owner = VFS_FD_NONE;
	entry->type = VFS_DESC_FREE;
	entry->number = 0;
	entry->endpoint = 0;
	entry->object = 0;
	entry->flags = 0;
}

/**
 * Reserve lowest globally free row for pid with lowest unused nonzero
 * number>=first. Return borrowed row with owner/number set or NULL for full
 * pool, first 0 or number-space exhaustion. Endpoint remains 0 until caller
 * fills type/object/flags/union and commits binding. Caller releases
 * reservation on failure; union is not cleared.
 *
 * Implementation walkthrough:
 * 1. Find a free global row before selecting per-owner handle number.
 * 2. Find lowest unused nonzero number without exposing a bound endpoint.
 * 3. Reserve row with owner/number; caller initializes payload and commits
 * endpoint.
 */
struct vfs_handle_entry *vfs_handle_alloc(uint8_t pid, uint8_t first)
{
	struct vfs_handle_entry *entry;
	uint8_t slot;
	uint8_t number;
	uint8_t i;

	/*
	 * Phase 1 — Find a free global row before selecting per-owner handle number.
	 */
	for (slot = 0; slot < VFS_HANDLE_MAX; ++slot) {
		if (vfs_handles[slot].owner == VFS_FD_NONE) {
			break;
		}
	}
	if (slot >= VFS_HANDLE_MAX) {
		return (struct vfs_handle_entry *)0;
	}
	/*
	 * The lowest handle number this process does not already name.
	 */
	/*
	 * Phase 2 — Find lowest unused nonzero number without exposing a bound
	 * endpoint.
	 */
	for (number = first; number != 0u; ++number) {
		uint8_t taken = 0u;

		for (i = 0; i < VFS_HANDLE_MAX; ++i) {
			if (vfs_handles[i].owner == pid &&
			    vfs_handles[i].endpoint != 0u &&
			    vfs_handles[i].number == number) {
				taken = 1u;
				break;
			}
		}
		if (!taken) {
			break;
		}
	}
	if (number == 0u) {
		return (struct vfs_handle_entry *)0;
	}
	/*
	 * Phase 3 — Reserve row with owner/number; caller initializes payload and
	 * commits endpoint.
	 */
	entry = &vfs_handles[slot];
	vfs_handle_clear(entry);
	entry->owner = pid;
	entry->number = number;
	return entry;
}

/**
 * Return running process pid, or VFS_OWNER_KERNEL when none. No table mutation
 * or validation; caller uses this identity consistently for handle resolution.
 */
uint8_t vfs_owner_current(void)
{
	uint8_t pid = process_current_pid();

	return (pid == PROCESS_NO_PROCESS) ? VFS_OWNER_KERNEL : pid;
}

/*
 * The entry the last lookup of each handle number found (by the number's low
 * bits): one call resolves its handle more than once (the router, then the
 * provider path) and a program alternates a few handles, so most lookups are a
 * check of the remembered entry, not a scan. The entry is re-validated on
 * every use, so a release or a reuse of the slot is never trusted.
 */
#define VFS_HANDLE_MEMO 8u
/**
 * Serialized borrowed row pointers indexed by handle low bits; every hit
 * revalidates owner/endpoint/number, so row reuse never grants stale
 * ownership.
 */
static struct vfs_handle_entry *vfs_handle_memo[VFS_HANDLE_MEMO];

/**
 * Find bound row matching nonzero number and owner pid!=FFh. Revalidate
 * memoized pointer owner/endpoint/number before scan; return borrowed row or
 * NULL. Pointer valid until release/reuse, no allocation or provider call.
 */
struct vfs_handle_entry *vfs_handle_find(uint8_t pid, uint8_t number)
{
	struct vfs_handle_entry **memo =
		&vfs_handle_memo[number & (VFS_HANDLE_MEMO - 1u)];
	struct vfs_handle_entry *entry = *memo;
	uint8_t i;

	if (number == 0u || pid == VFS_FD_NONE) {
		return (struct vfs_handle_entry *)0;
	}
	if (entry != (struct vfs_handle_entry *)0 && entry->owner == pid &&
	    entry->endpoint != 0u && entry->number == number) {
		return entry;
	}
	entry = vfs_handles;
	for (i = 0; i < VFS_HANDLE_MAX; ++i, ++entry) {
		if (entry->owner == pid && entry->endpoint != 0u &&
		    entry->number == number) {
			*memo = entry;
			return entry;
		}
	}
	return (struct vfs_handle_entry *)0;
}

/**
 * Clear nonnull nonfree row fields; NULL/already-free no-op. No
 * provider/event/CWD release and union contents retained. Caller performs
 * provider cleanup before invalidating identity; row returns to global pool.
 */
void vfs_handle_release(struct vfs_handle_entry *entry)
{
	if (entry != (struct vfs_handle_entry *)0 &&
	    entry->owner != VFS_FD_NONE) {
		vfs_handle_clear(entry);
	}
}

/**
 * Return borrowed CWD string for pid or constant slash if pid is
 * absent/unowned. Never NULL; pool storage expires on store/exit. No
 * allocation or validation of path contents.
 */
const char *vfs_cwd_for(uint8_t pid)
{
	uint8_t i;

	if (pid != PROCESS_NO_PROCESS) {
		for (i = 0; i < KOS_EXEC_MAX_DEPTH; ++i) {
			if (vfs_cwd_owner[i] == pid) {
				return vfs_cwd_path[i];
			}
		}
	}
	return "/";
}

/**
 * Reserve lowest free CWD slot for pid and return index, or ENOSPC. Path
 * contents are filled by caller before use; lifecycle serializes the pool.
 */
static int vfs_cwd_alloc(uint8_t pid)
{
	uint8_t i;

	for (i = 0; i < KOS_EXEC_MAX_DEPTH; ++i) {
		if (vfs_cwd_owner[i] == VFS_FD_NONE) {
			vfs_cwd_owner[i] = pid;
			return (int)i;
		}
	}
	return -KOS_ENOSPC;
}

/**
 * Require pid<PROCESS_TABLE_SIZE or EINVAL. Repeat owned CWD start returns 0
 * unchanged; otherwise reserve CWD (ENOSPC), clone parent CWD or root, then
 * attempt two standard console handles. The void helper may bind a subset
 * silently; no rollback/error propagation for standard-handle exhaustion.
 * Lifecycle serializes pool and caller owns later exit cleanup.
 */
int vfs_process_start(uint8_t pid, uint8_t parent_pid)
{
	int slot;

	if (pid >= PROCESS_TABLE_SIZE) {
		return -KOS_EINVAL;
	}
	/*
	 * A slot already owned by the pid is a repeat start: keep it.
	 */
	{
		uint8_t i;

		for (i = 0; i < KOS_EXEC_MAX_DEPTH; ++i) {
			if (vfs_cwd_owner[i] == pid) {
				return 0;
			}
		}
	}
	slot = vfs_cwd_alloc(pid);
	if (slot < 0) {
		return slot;
	}
	vfs_path_copy(vfs_cwd_path[slot], vfs_cwd_for(parent_pid));
	/*
	 * Every process starts with the two console handles already bound: the
	 * standard numbers are never returned by `bind` and no program has to
	 * discover the console.
	 */
	vfs_ns_standard_handles(pid);
	return 0;
}

/**
 * Release every pid-owned handle including standard handles, attempting
 * provider close/release and ignoring statuses. Drop event rows after provider
 * notification, then clear CWD ownership/path. Serialized lifecycle call is
 * idempotent; no parent state is released.
 *
 * Implementation walkthrough:
 * 1. Release pid-owned providers/handles while identities remain available.
 * 2. Drop any remaining event rows after provider source shutdown attempt.
 * 3. Release CWD last; ignored provider errors do not stop teardown.
 */
void vfs_process_exit(uint8_t pid)
{
	uint8_t fd;
	uint8_t i;

	/*
	 * Every descriptor the pid owned goes, the standard handles included:
	 * `unbind` refuses those for a live caller, but a dying process must not keep
	 * table slots (the launcher relaunches the boot program, and the table is
	 * only VFS_HANDLE_MAX entries).
	 */
	/*
	 * Phase 1 — Release pid-owned providers/handles while identities remain
	 * available.
	 */
	for (fd = 0; fd < VFS_HANDLE_MAX; ++fd) {
		if (vfs_handles[fd].owner == pid) {
			vfs_ns_release_entry(&vfs_handles[fd]);
		}
	}
	/*
	 * Device-event subscriptions die with their process as well: the per-handle
	 * release above already told the drivers, and this frees any row a
	 * handle-less path could have left and clears the handler-running flag.
	 */
	/*
	 * Phase 2 — Drop any remaining event rows after provider source shutdown
	 * attempt.
	 */
	kos_event_process_exit(pid);
	/*
	 * Phase 3 — Release CWD last; ignored provider errors do not stop teardown.
	 */
	for (i = 0; i < KOS_EXEC_MAX_DEPTH; ++i) {
		if (vfs_cwd_owner[i] == pid) {
			vfs_cwd_owner[i] = VFS_FD_NONE;
			vfs_cwd_path[i][0] = '\0';
		}
	}
}

/**
 * Copy/truncate borrowed canonical norm into current process owned CWD slot
 * and return 0; EINVAL if absent. Caller supplies nonnull readable canonical
 * path and provider directory approval. Serialized lifecycle owns string, no
 * allocation or normalizer validation here.
 */
int vfs_cwd_store(const char *norm)
{
	uint8_t i;

	for (i = 0; i < KOS_EXEC_MAX_DEPTH; ++i) {
		if (vfs_cwd_owner[i] == process_running_pid) {
			vfs_path_copy(vfs_cwd_path[i], norm);
			return 0;
		}
	}
	return -KOS_EINVAL; /* no CWD slot: chdir from an unowned context */
}

/**
 * Release borrowed bound row: synthetic FS marker attempts FILE close, other
 * MOD_EP_RELEASE endpoints get notification with object/exclusive flag. Ignore
 * provider statuses, then release event identity and clear row.
 * Endpoint/owner/number must remain valid until notifications finish; no
 * acknowledged rollback or parent handle effects.
 *
 * Implementation walkthrough:
 * 1. Attempt provider close/notification using still-live endpoint/object.
 * 2. Drop event binding before clearing row identity.
 * 3. Return local row to pool independent of provider acknowledgment.
 */
void vfs_ns_release_entry(struct vfs_handle_entry *entry)
{
	/*
	 * The provider release: a bound ROMFS FILE instance is the entry itself, a
	 * `/fs` FILE instance is the driver's, and a DEVICE handle is a notification
	 * - the driver keeps the object and restores the device the handle took over.
	 * An endpoint only hears about the release when its image declared it
	 * (MOD_EP_RELEASE), so an ordinary device bind costs no call.
	 */
	/*
	 * Phase 1 — Attempt provider close/notification using still-live
	 * endpoint/object.
	 */
	if (entry->endpoint == VFS_NS_FS_ENDPOINT) {
		vfs_ns_fs_release(entry->type, entry->object);
	} else if ((ipc_endpoint_flags(entry->endpoint) &
		    MOD_EP_RELEASE) != 0u) {
		vfs_device_notify_release(
			entry->endpoint, entry->object,
			(uint8_t)((entry->flags & VFS_HANDLE_EXCLUSIVE) != 0u
					  ? 1u : 0u));
	}
	/*
	 * The binding the handle carried is what a device event was subscribed
	 * through: the subscription goes with the handle. The driver was told through
	 * KOS_OP_RELEASE just above (when its image declared MOD_EP_RELEASE), which
	 * is what stops an event source; here the nucleus drops its own row.
	 */
	/*
	 * Phase 2 — Drop event binding before clearing row identity.
	 */
	kos_event_handle_release(entry->owner, entry->number);
	/*
	 * Phase 3 — Return local row to pool independent of provider acknowledgment.
	 */
	vfs_handle_release(entry);
}

/**
 * If console publication exists, reserve stdout then stdin rows and fill
 * console endpoint/type/object. Missing publication or allocation failure
 * silently returns, retaining any earlier standard row. Caller starts a fresh
 * process once; no provider acquire/rollback.
 */
void vfs_ns_standard_handles(uint8_t pid)
{
	const struct vfs_ns_publication *pub = vfs_pub_find("/console");
	uint8_t number;

	if (pub == (const struct vfs_ns_publication *)0) {
		return; /* no console driver in this build */
	}
	for (number = KOS_HANDLE_STDOUT; number <= KOS_HANDLE_STDIN;
	     ++number) {
		struct vfs_handle_entry *entry = vfs_handle_alloc(pid, number);

		if (entry == (struct vfs_handle_entry *)0) {
			return;
		}
		entry->type = KOS_TYPE_CONSOLE;
		entry->endpoint = pub->number;
		entry->object = pub->object;
		entry->flags = 0u;
	}
}
