/*
 * KonaOS kernel VFS internal interface (kernel-private). This header is never
 * visible to drivers or applications. It owns: - the global owner-tagged
 * handle table: a bound object records its owner, its 8-bit protocol type, the
 * endpoint that serves it, the provider-private object identity, the bind
 * flags and the per-process handle number. The two standard handles sit at the
 * fixed numbers 1 and 2 of every process; - the per-process CWD pool: one
 * canonical path per active process; - the nucleus workspace the syscall
 * bodies use for pathname scratch and result staging; - the one path
 * normalizer. The root router (kernel/vfs/router.c) routes to three static
 * providers, and the providers answer with handles. Gate-stack discipline:
 * syscall paths run on the shared common gate stack, so no function here
 * declares an automatic object larger than 32 bytes. Pathname scratch space is
 * the static fixed-core workspace owned by kernel/vfs.
 */

#ifndef KONAOS_KERNEL_VFS_H
#define KONAOS_KERNEL_VFS_H

#include "kos/types.h"
#include "kos/fs.h"
#include "kos/object.h"
#include "romfs.h"
#include "driver.h"
#include "kernel/ipc/ipc.h"

/* --- lifecycle -------------------------------------------------------- */

#define VFS_PHASE_BOOTSTRAP 0u /* vfs_init() still running             */
#define VFS_PHASE_READY     1u /* the providers are live               */

/**
 * Initialize ROMFS first, then reset handle/CWD and publication state, install
 * in-process FILE endpoint. Return first error or 0; publish ready only on
 * complete success. One-time boot call; partial initialized tables persist on
 * refusal, no rollback/repeat endpoint cleanup.
 */
int vfs_init(void);
/**
 * Return READY only after successful vfs_init publication; otherwise
 * BOOTSTRAP. No initialization work or failure is performed.
 */
uint8_t vfs_phase(void);

/* --- nucleus VFS workspace ---------------------------------------------
 *
 * One 512-byte static workspace, owned by kernel/vfs/ and kernel-private
 * (never visible to modules or applications).  It has two mutually
 * exclusive views:
 *
 *   path view      four 128-byte slots, in this order:
 *                    slot 0  copy-in A     caller path (NUL-terminated)
 *                    slot 1  normalized A  canonical path
 *                    slot 2  copy-in B     rename target only
 *                    slot 3  normalized B  rename target only
 *   staging view   all 512 bytes; result assembly for the gate.
 *
 * Which operation uses which view:
 *   BIND NS_ENUM CHDIR CALL(ns op)   path view (0 -> 1, 2 -> 3)
 *   GETCWD                           path view (slot 1), then staging
 *   a CALL carrying file data        the descriptor copies (no view)
 *
 * Execution is single-tasking, the gate is not re-entrant and no ISR
 * touches VFS, so the two views are never live at once. */
#define VFS_WORKSPACE_SIZE 512u
#define VFS_PATH_SLOT_SIZE 128u
#define VFS_PATH_SLOTS     4u

/**
 * VFS-owned 512-byte serialized scratch. Four path slots alias the full
 * staging view; borrowed pointers expire when view is reused.
 */
extern uint8_t vfs_workspace[VFS_WORKSPACE_SIZE];

/**
 * Full shared 512-byte staging view; aliases every path slot. Caller
 * serializes view lifetime and does not retain path pointers across reuse.
 */
#define VFS_WS_STAGING ((uint8_t *)vfs_workspace)
/**
 * Borrow 128-byte path slot n from shared workspace; caller provides 0..3 and
 * owns PATH view. No index check; aliases staging.
 */
#define VFS_WS_SLOT(n) ((char *)&vfs_workspace[(n) * VFS_PATH_SLOT_SIZE])
#define VFS_WS_IN_A    VFS_WS_SLOT(0u)
#define VFS_WS_NORM_A  VFS_WS_SLOT(1u)
#define VFS_WS_IN_B    VFS_WS_SLOT(2u)
#define VFS_WS_NORM_B  VFS_WS_SLOT(3u)

#if defined(__SDCC)
_Static_assert(VFS_PATH_SLOTS * VFS_PATH_SLOT_SIZE == VFS_WORKSPACE_SIZE,
	       "the VFS workspace views must exactly tile the buffer");
#endif

/*
 * View guard: the debug/acceptance builds (KOS_VFS_WS_GUARD=1) fault on a
 * path-view / staging-view overlap; production compiles it out.
 */
#ifndef KOS_VFS_WS_GUARD
#define KOS_VFS_WS_GUARD 0
#endif

#define VFS_WS_VIEW_PATH 1u
#define VFS_WS_VIEW_DATA 2u

#if KOS_VFS_WS_GUARD
/**
 * Optional diagnostic view byte:0 free, otherwise PATH/DATA. Same-view entry
 * is allowed; this is not a recursive reference count or lock.
 */
extern uint8_t vfs_ws_view; /* 0 free, else the active view */
/**
 * Fatal workspace-view overlap diagnostic under KOS_VFS_WS_GUARD; panic never
 * returns. Shared view byte is guard state, not a recursive lock.
 */
void vfs_ws_fault(void);    /* never returns */

/**
 * Optional workspace diagnostic: fault only when a different nonzero view owns
 * storage, then publish view. Disabled form evaluates view and has no state
 * effect; same-view entries are not counted. Supply a side-effect-free view
 * expression; enabled expansion can evaluate it repeatedly. A nested same-view
 * leave clears owner, so callers must serialize the whole live pointer
 * lifetime.
 */
#define vfs_ws_enter(view) \
	do { \
		if (vfs_ws_view != 0u && vfs_ws_view != (view)) { \
			vfs_ws_fault(); \
		} \
		vfs_ws_view = (view); \
	} while (0)
/**
 * Optional workspace diagnostic: clear ownership only if current view equals
 * supplied view. Disabled form evaluates view only. Caller must not retain
 * borrowed workspace data after release.
 */
#define vfs_ws_leave(view) \
	do { \
		if (vfs_ws_view == (view)) { \
			vfs_ws_view = 0u; \
		} \
	} while (0)
#else
/**
 * Optional workspace diagnostic: fault only when a different nonzero view owns
 * storage, then publish view. Disabled form evaluates view and has no state
 * effect; same-view entries are not counted. Supply a side-effect-free view
 * expression; enabled expansion can evaluate it repeatedly. A nested same-view
 * leave clears owner, so callers must serialize the whole live pointer
 * lifetime.
 */
#define vfs_ws_enter(view) ((void)(view))
/**
 * Optional workspace diagnostic: clear ownership only if current view equals
 * supplied view. Disabled form evaluates view only. Caller must not retain
 * borrowed workspace data after release.
 */
#define vfs_ws_leave(view) ((void)(view))
#endif

/* --- path normalizer --------------------------------------------------- */

/**
 * Normalize borrowed NUL-terminated path against absolute canonical base into
 * distinct writable out. Preserve case, collapse separators/dot, clamp parent
 * at root. Return 0 or EINVAL for tested null/base/path/component/capacity
 * refusals; partial output remains. out must not overlap base or path. Caller
 * provides capacity for separator and NUL: component guard counts one byte
 * although nonroot append uses two, so it does not reject every one-byte-short
 * buffer. Serialized caller workspace owns lifetime; no allocation.
 */
int vfs_path_normalize_at(const char *base, const char *path, char *out,
			  uint16_t out_size);

/* --- the global handle table ------------------------------------------
 *
 * One global fixed-core pool of VFS_HANDLE_MAX entries; every entry is owner
 * tagged, and the handle a process names is the per-process number `bind`
 * handed out (1 and 2 are the standard console handles).  A suspended
 * parent keeps its handles while a child runs (single-tasking), so the
 * pool is never per-process.  A full pool reports KOS_EMFILE; a
 * stale/foreign/mistyped handle reports KOS_EINVAL.
 *
 * A bound FILE instance keeps its immutable metadata (the file size the
 * provider's bind reported, and - for the in-process ROMFS provider - the
 * source metadata and the read position) inline in the entry. */
#define VFS_HANDLE_MAX 12u
#define VFS_FD_NONE 0xFFu

/*
 * The owner id nucleus-internal instances belong to (the boot launcher's
 * executable handle, and anything else the kernel binds on a process's behalf
 * before one runs). It is distinct from VFS_FD_NONE, which marks a free slot,
 * and from every real pid.
 */
#define VFS_OWNER_KERNEL 0xFEu

#define VFS_DESC_FREE 0u

/**
 * Kernel-private inline ROMFS FILE state owned by handle row. Immutable copied
 * source metadata, mutable position and bind flags persist until row release;
 * packed assertions below pin native compiler layout.
 */
struct vfs_ns_file {
	romfs_file_t romfs; /* the in-process ROMFS provider's source */
	uint32_t offset;    /* its read position                      */
	uint8_t flags;      /* KFS_O_* subset of the bind flags       */
};

/**
 * Kernel-private global pool row. owner and number reserve it, endpoint!=0
 * publishes binding. Type determines union interpretation; provider object and
 * flags remain valid through release notification, then row becomes free.
 * Packed assertions pin compiler layout, not a public wire record.
 */
struct vfs_handle_entry {
	uint8_t owner;    /* pid, or VFS_FD_NONE when FREE       */
	uint8_t type;     /* KOS_TYPE_*, 0 when FREE             */
	uint8_t number;   /* per-process handle number           */
	uint8_t endpoint; /* serving endpoint (provider marker)  */
	uint8_t object;   /* provider-private instance identity  */
	uint8_t flags;    /* DEVICE: VFS_HANDLE_*; FILE: KFS_O_* */
	union {
		struct vfs_ns_file ns;
	} u;
};

/*
 * The one handle-entry flag a DEVICE bind records: the caller asked for the
 * object exclusively (KOS_BIND_EXCLUSIVE), so the release notification tells
 * the driver it may restore the device. A FILE handle carries the provider's
 * own KFS_O_* bits instead.
 */
#define VFS_HANDLE_EXCLUSIVE 0x80u

/**
 * Global owner-tagged pool retained across suspended parents. ownerFFh marks
 * free; reserved owner/number with endpoint 0 is unbound, then nonzero
 * endpoint publishes initialized payload.
 */
extern struct vfs_handle_entry vfs_handles[VFS_HANDLE_MAX];

#if defined(__SDCC)
_Static_assert(sizeof(struct vfs_ns_file) == 15,
	       "vfs_ns_file must be 15 packed bytes");
_Static_assert(sizeof(struct vfs_handle_entry) == 21,
	       "vfs_handle_entry must be 21 packed bytes");
_Static_assert(__builtin_offsetof(struct vfs_handle_entry, endpoint) == 3,
	       "vfs_handle_entry endpoint offset");
_Static_assert(__builtin_offsetof(struct vfs_handle_entry, u) == 6,
	       "vfs_handle_entry union offset");
#endif

/**
 * Clear handle ownership/type/number/endpoint/object/flags and inline ROMFS
 * payload, mark every CWD owner free/empty. Called once before use; memo
 * pointers are revalidated rather than cleared. No provider teardown, so do
 * not reset live objects.
 */
void vfs_fs_state_init(void);

/**
 * Reserve lowest globally free row for pid with lowest unused nonzero
 * number>=first. Return borrowed row with owner/number set or NULL for full
 * pool, first 0 or number-space exhaustion. Endpoint remains 0 until caller
 * fills type/object/flags/union and commits binding. Caller releases
 * reservation on failure; union is not cleared.
 */
struct vfs_handle_entry *vfs_handle_alloc(uint8_t pid, uint8_t first);

/**
 * Find bound row matching nonzero number and owner pid!=FFh. Revalidate
 * memoized pointer owner/endpoint/number before scan; return borrowed row or
 * NULL. Pointer valid until release/reuse, no allocation or provider call.
 */
struct vfs_handle_entry *vfs_handle_find(uint8_t pid, uint8_t number);

/**
 * Return running process pid, or VFS_OWNER_KERNEL when none. No table mutation
 * or validation; caller uses this identity consistently for handle resolution.
 */
uint8_t vfs_owner_current(void);

/**
 * Clear nonnull nonfree row fields; NULL/already-free no-op. No
 * provider/event/CWD release and union contents retained. Caller performs
 * provider cleanup before invalidating identity; row returns to global pool.
 */
void vfs_handle_release(struct vfs_handle_entry *entry);

/**
 * Require pid<PROCESS_TABLE_SIZE or EINVAL. Repeat owned CWD start returns 0
 * unchanged; otherwise reserve CWD (ENOSPC), clone parent CWD or root, then
 * attempt two standard console handles. The void helper may bind a subset
 * silently; no rollback/error propagation for standard-handle exhaustion.
 * Lifecycle serializes pool and caller owns later exit cleanup.
 */
int vfs_process_start(uint8_t pid, uint8_t parent_pid);
/**
 * Release every pid-owned handle including standard handles, attempting
 * provider close/release and ignoring statuses. Drop event rows after provider
 * notification, then clear CWD ownership/path. Serialized lifecycle call is
 * idempotent; no parent state is released.
 */
void vfs_process_exit(uint8_t pid);
/**
 * Return borrowed CWD string for pid or constant slash if pid is
 * absent/unowned. Never NULL; pool storage expires on store/exit. No
 * allocation or validation of path contents.
 */
const char *vfs_cwd_for(uint8_t pid);

/**
 * Copy/truncate borrowed canonical norm into current process owned CWD slot
 * and return 0; EINVAL if absent. Caller supplies nonnull readable canonical
 * path and provider directory approval. Serialized lifecycle owns string, no
 * allocation or normalizer validation here.
 */
int vfs_cwd_store(const char *norm);

/*
 * The VFS root router and the static namespace providers (kernel-private).
 * Architecture 4.9 and 4.10: the VFS owns the global root `/` and routes a
 * normalized global path, ASCII case-insensitively, by its first component to
 * exactly three static providers: /fs -> the FS provider: nucleus routing code
 * that forwards the remainder to the build's filesystem driver over IPC (the
 * driver's endpoint comes from the host-built `/fs` publication; a build with
 * no filesystem driver is ENODEV) /system -> the ROMFS provider over
 * kernel/romfs (available before any resident driver) /dev -> the DEVICE
 * provider over the host-built publication table the resident loader installs
 * There is no mount table, no provider registration and no root merge; a
 * provider owns everything below its root. The handle side lives in
 * kernel/vfs/handles.c; this module resolves names to objects and fills or
 * releases the pool entries. Two objects are nucleus-served:
 * `vfs_ns_file_dispatch()` is the in-process FILE endpoint the ROMFS provider
 * binds (installed as a nucleus endpoint, reached through the same handle-call
 * path as a driver-domain endpoint), and the FS provider's own operations are
 * C entry points the SYS_CALL/SYS_UNBIND/SYS_NS_ENUM bodies call at the
 * outermost call level (`vfs_ns_fs_call`, `vfs_ns_release`, `vfs_ns_enum`), so
 * a driver they forward to runs on the driver stack.
 */

/*
 * Publication table capacity: the production build declares eight roles
 * (console, input/keyboard, input/mouse, video, serial/0, ioc, timer, sound),
 * which expand to ten rows with the grouping entries (/input, /serial).
 * Sixteen leaves room for the game controllers' three rows (/input/joy,
 * /input/joy/0, /input/joy/1) and an acceptance set's synthetic names. The
 * loader refuses a set that overflows the table; tools/modpack.py
 * NS_TABLE_ROWS is the packer's copy.
 */
#define VFS_NS_PUB_MAX 16u

/*
 * Publication name field: "/input/keyboard" is the longest role above, so the
 * table stores the flat provider-relative names in 16 bytes.
 */
#define VFS_NS_NAME_MAX 16u

/**
 * The in-process FILE endpoint's number: nucleus endpoints live above the
 * host-assigned driver numbers (1..N), which the packer bounds by the nucleus
 * table size. Endpoint numbers stay nucleus-internal.
 */
#define VFS_NS_FILE_ENDPOINT ((uint8_t)(IPC_EP_NUCLEUS_BASE + 1u))

/**
 * The FS provider's marker: a bound `/fs` object (the filesystem-namespace
 * handle and every `/fs` FILE instance) records it as its endpoint, and the
 * syscall bodies route such calls into this module instead of the IPC endpoint
 * table. It is never an installed endpoint.
 */
#define VFS_NS_FS_ENDPOINT   ((uint8_t)(IPC_EP_NUCLEUS_BASE + 2u))

/*
 * The `/fs` provider root and its length.
 */
#define VFS_NS_FS_ROOT "/fs"

/**
 * Kernel-private boot-lifetime publication row: bounded copied path, protocol
 * type, endpoint/object and container flag. Containers have zero
 * type/endpoint/object; count bounds initialized rows. No application ABI
 * ownership.
 */
struct vfs_ns_publication {
	char    name[VFS_NS_NAME_MAX]; /* provider-relative, e.g. "/console" */
	uint8_t type;                  /* KOS_TYPE_*, 0 on a container       */
	uint8_t number;                /* endpoint number, 0 on a container  */
	uint8_t object;                /* provider object identity           */
	uint8_t flags;                 /* KOS_NS_ENTRY_CONTAINER on a grouping row */
};

/**
 * Install nonreentrant in-process ROMFS FILE endpoint while matching provider
 * cold set selected. Return 0 or ENOSPC for any installer refusal; no
 * duplicate/reinit rollback.
 */
int vfs_ns_init(void);

/**
 * Clear publication count and selected filesystem endpoint; stale row bytes
 * remain outside count. Bootstrap-only reset, no driver release or handle
 * teardown.
 */
void vfs_ns_reset(void);

/**
 * Validate printable absolute bounded name/type/nonzero number. Special exact
 * FS /fs object 0 selects filesystem endpoint (duplicate EEXIST); other names
 * synthesize missing parent containers then append leaf. Return 0, EINVAL,
 * EEXIST or ENOSPC; prior synthesized rows persist on later refusal. Boot owns
 * permanent copied rows; no endpoint existence or canonical-component
 * validation.
 */
int vfs_ns_install_publication(const char *name, uint8_t type, uint8_t number,
			       uint8_t object);

/**
 * Return noncontainer published endpoint for borrowed rel,0 absent/container.
 * Input lifetime only call; no provider lookup or ownership transfer.
 */
uint8_t vfs_ns_publication_endpoint(const char *rel);

/**
 * Validate canonical absolute norm and nonnull type, split provider component
 * and route FS/system/dev. FS root reserves namespace handle, unavailable FS
 * ENODEV; provider errors/handle allocation pass through, unknown root ENOENT.
 * Return owned handle and write type only on success. Borrowed path stays
 * visible across provider remaps; outer caller owns workspace and failure
 * cleanup delegated provider.
 */
int vfs_ns_bind(uint8_t pid, const char *norm, uint16_t flags, uint8_t *type);

/**
 * Refuse standard/zero handles or missing pid-owned binding with EINVAL.
 * Notify/release provider and events then clear row, return 0 regardless of
 * ignored provider teardown statuses. Handle lifetime ends locally; serialized
 * caller cannot reuse pointer afterward.
 */
int vfs_ns_unbind(uint8_t pid, uint8_t handle);

/**
 * Release borrowed bound row: synthetic FS marker attempts FILE close, other
 * MOD_EP_RELEASE endpoints get notification with object/exclusive flag. Ignore
 * provider statuses, then release event identity and clear row.
 * Endpoint/owner/number must remain valid until notifications finish; no
 * acknowledged rollback or parent handle effects.
 */
void vfs_ns_release_entry(struct vfs_handle_entry *entry);

/**
 * Resolve pid/handle to borrowed row, write nonnull endpoint/object outputs on
 * success 0; invalid/stale/foreign binding EINVAL leaves outputs unchanged. No
 * resource/mapping acquisition.
 */
int vfs_ns_resolve(uint8_t pid, uint8_t handle, uint8_t *endpoint,
		   uint8_t *object);

/**
 * If console publication exists, reserve stdout then stdin rows and fill
 * console endpoint/type/object. Missing publication or allocation failure
 * silently returns, retaining any earlier standard row. Caller starts a fresh
 * process once; no provider acquire/rollback.
 */
void vfs_ns_standard_handles(uint8_t pid);

/**
 * Validate canonical norm, nonnull cookie/count and capacity>=one row; set
 * count 0 then route root/fs/system/dev. Return 0 with count/cookie, or
 * EINVAL/ENODEV/ENOENT/ENOTDIR/provider error; earlier output may remain.
 * Caller prevalidates output address/map and owns serialized path/staging
 * lifetime, cookie is provider-specific cursor.
 */
int vfs_ns_enum(uint8_t bank, const char *norm, uint16_t *cookie,
		uint16_t out, uint16_t out_size, uint16_t *count);

/* --- the FS provider's dispatch (kernel/vfs/fs.c) --------------------- */

/**
 * Require handle bound to synthetic FS marker or EINVAL. Route FILE ops using
 * object payload into in-place IPC, or acquire path workspace for namespace
 * operations, split RENAME, normalize each path and stage helper frame.
 * Release workspace on every namespace exit. Return signed result; early
 * refusals need not update frame.status/args.status, successful namespace
 * attempt copies both reply and args.status. Caller provides prevalidated
 * page-zero args and serialized outermost context.
 */
int16_t vfs_ns_fs_call(uint8_t handle, uint8_t object,
		       struct kos_ipc_call_args *args);

/**
 * For FILE type/nonzero object and available filesystem endpoint, attempt
 * CLOSE ignoring status. Other cases no-op. Local handle release proceeds
 * independently; no provider acknowledgment or mapping lifetime is retained.
 */
void vfs_ns_fs_release(uint8_t type, uint8_t object);

/**
 * Set required nonnull ok 0 then validate canonical absolute norm. Root/system
 * root/dev containers set ok 1; FS STAT checks DIR, other paths ENOENT/ENOTDIR
 * or provider error. Return 0 even when valid FS metadata says not directory
 * (ok 0). Borrowed path must stay driver-visible; no persistent handle.
 */
int vfs_ns_dir_check(const char *norm, uint8_t *ok);

/**
 * Resolve current-owner handle or EINVAL, replace synthetic FS marker with
 * actual endpoint (ENODEV absent) and stamp object into payload. Forward with
 * serialized ipc_nucleus_call_pages, map/addr/length caller-prevalidated;
 * nonzero length OUT descriptor,0 caller sets NONE. Return provider result;
 * local binding not released or changed.
 */
int16_t vfs_ns_file_call(uint8_t handle, uint8_t object,
			 struct kos_ipc_frame *frame, const uint8_t *map,
			 uint16_t addr, uint16_t length);

/* --- the ROMFS FILE provider (kernel/vfs/system.c) ------------------- */

/**
 * Validate borrowed provider-relative name/non-null type and legal open flags.
 * Mutating modes EROFS; empty name reserves synthetic namespace handle. Other
 * name requires slash then ROMFS lookup; ENOENT mapping except retained EBUSY
 * branch, EMFILE pool full. On success copy inline metadata/position/flags and
 * write type. No persistent controller token or partial allocated row on
 * lookup refusal.
 */
int vfs_ns_file_bind(uint8_t pid, const char *name, uint16_t flags,
		     uint8_t *type);

/**
 * Fill packed stat for flat /system relative path: empty is directory, named
 * file via ROMFS lookup. Return 0 or lookup/shape error; input and frame
 * nonnull caller-owned. Reply copies on successful metadata construction; no
 * bound handle allocated.
 */
int vfs_ns_file_meta(const char *rel, struct kos_ipc_frame *frame);

/**
 * Resolve current-owner FILE handle for installed ROMFS endpoint, object
 * unused. Refuse invalid/mistyped row EINVAL; route READ/SEEK/META, WRITE
 * EROFS, SYNC 0 and unsupported op EINVAL. Borrowed frame/descriptor valid
 * through call, inline offset changes per read/seek; no pointer retained.
 */
int16_t vfs_ns_file_dispatch(uint8_t handle, uint8_t object,
			     struct kos_ipc_frame *frame);

/*
 * Cross-file VFS helpers. Declarations share the definition owner's contract;
 * provider-specific lifetimes remain explicit below.
 */

/**
 * Fold ASCII lowercase byte to uppercase, preserving all other byte values; no
 * locale or state.
 */
uint8_t vfs_fold(uint8_t c);
/**
 * Compare length-byte borrowed span p to exactly length bytes of
 * NUL-terminated word with ASCII case folding. Return 1 equal else 0;
 * word[length] must be readable.
 */
uint8_t vfs_component_eq(const char *p, uint16_t length, const char *word);
/**
 * Return length to first slash or NUL in borrowed readable path fragment; no
 * bound is imposed here.
 */
uint16_t vfs_component_length(const char *p);
/**
 * Return whether borrowed normalized norm equals root case-insensitively or
 * has slash immediately after it. Inputs are canonical NUL-terminated paths;
 * no ownership/mapping change.
 */
uint8_t vfs_path_under(const char *norm, const char *root);

/**
 * Return borrowed permanent publication row matching NUL-terminated rel with
 * ASCII folding, or NULL. Serialized table count bounds scan; caller supplies
 * nonnull readable name. No provider/mapping mutation.
 */
const struct vfs_ns_publication *vfs_pub_find(const char *rel);
/**
 * Bind provider-relative rel for pid with only EXCLUSIVE flag. Return handle
 * and set nonnull type on success; EINVAL bad flags, EISDIR root/container,
 * ENOENT missing, ENOTSUP unsupported hold, EMFILE pool full, or acquisition
 * status. Reserve row before acquire and release it on refusal; successful
 * handle owns release notification.
 */
int vfs_device_bind(uint8_t pid, const char *rel, uint16_t flags,
		    uint8_t *type);
/**
 * Attempt descriptor-less KOS_OP_RELEASE naming endpoint/object and exclusive
 * flag; ignore status. Caller checks MOD_EP_RELEASE before calling when
 * required; this function itself does not enforce declaration. No guaranteed
 * acknowledgment; frame local, provider identity remains caller-owned until
 * row cleanup.
 */
void vfs_device_notify_release(uint8_t endpoint, uint8_t object,
			       uint8_t exclusive);
/**
 * Enumerate immediate publication children of borrowed rel into caller map.
 * cookie/count are nonnull in/out; caller bounds output and initializes count.
 * Return 0 or EFAULT; completed records/count/cookie persist on failure.
 * Cookie is publication cursor and may repeat a scan of trailing nonchildren.
 */
int vfs_enum_device(uint8_t bank, const char *rel, uint16_t *cookie,
		    uint16_t out, uint16_t out_size, uint16_t *count);
/**
 * VFS-owned publication count reset at bootstrap and advanced on append; prior
 * rows remain on later installation failure.
 */
extern uint8_t vfs_ns_pub_count;

/**
 * Boot publication-selected filesystem driver endpoint;0 means unavailable.
 * Distinct from synthetic VFS_NS_FS_ENDPOINT handle marker.
 */
extern uint8_t vfs_ns_fs_endpoint;
/**
 * Reserve pid handle for filesystem marker/type/object/flags. Return number or
 * EMFILE; no provider call. Caller owns object rollback on refusal; low 8 flag
 * bits are stored.
 */
int vfs_fs_alloc(uint8_t pid, uint8_t type, uint8_t object, uint16_t flags);
/**
 * Open borrowed stable workspace rel through filesystem driver then reserve
 * pid FILE row. Reject undefined flags with EINVAL; propagate provider status
 * or EMFILE. On allocation failure attempt CLOSE ignoring its result. Write
 * nonnull type only after binding; path storage survives provider mapping.
 */
int vfs_fs_bind_file(uint8_t pid, const char *rel, uint16_t flags,
		     uint8_t *type);
/**
 * Encode borrowed stable path address little-endian into writable
 * payload[0..1]. No copy or validation: path must remain visible in fixed
 * workspace while driver runs.
 */
void vfs_fs_put_path(uint8_t *payload, const char *path);
/**
 * Return borrowed norm+3 remainder for normalized /fs child, or slash in spare
 * workspace slot for /fs root. Caller holds PATH view and supplies valid /fs
 * spelling; next workspace reuse invalidates result.
 */
const char *vfs_fs_rel(const char *norm);
/**
 * Copy 1..127 caller-map bytes named by args to shared IN_A and append NUL;
 * embedded NUL is retained for rename splitting. Return 0, EINVAL invalid
 * length/window, or EFAULT from copy helper; partial scratch remains on
 * refusal. Caller holds path view and serialized staging.
 */
int vfs_fs_read_path(const struct kos_ipc_call_args *args);
/**
 * Forward borrowed stable rel and in/out cookie to filesystem driver using
 * captured OUT buffer. Return 0 and update cookie/count only on nonnegative
 * provider result; otherwise return status with possible partial caller
 * output. Caller holds path workspace and validates output extent.
 */
int vfs_enum_fs(const char *rel, uint16_t *cookie, uint16_t out,
		uint16_t out_size, uint16_t *count);

/**
 * Enumerate flat ROMFS directory into caller map using shared staging/path
 * scratch. cookie/count nonnull; caller validates output extent and count
 * initialization. Return 0 or reader/emit error, update count/cookie after
 * completed rows; copied output persists on later refusal. No FILE token
 * retained.
 */
int vfs_enum_romfs(uint8_t bank, uint16_t *cookie, uint16_t out,
		   uint16_t out_size, uint16_t *count);

/**
 * Initialize borrowed frame op/flags/desc/args then route normalized path.
 * System STAT fills metadata, mutations EROFS; other non-FS ENOENT; missing FS
 * ENODEV; cross-provider rename EXDEV. Borrowed stable workspace pointers
 * encoded for driver call; return signed status and reply. No local descriptor
 * or token acquired.
 */
int vfs_fs_namespace_op(uint8_t op, const char *norm, const char *norm_b,
			struct kos_ipc_frame *frame);
/**
 * Test room for slot+1 fixed-size records using repeated addition. Caller
 * guarantees out_size>=KOS_NS_ENTRY_SIZE and bounded slot; otherwise unsigned
 * subtraction is not a general capacity guard. No state change.
 */
uint8_t vfs_room(uint16_t slot, uint16_t out_size);
/**
 * Build one fixed namespace row from borrowed name/name_length and copy it to
 * caller map at out+slot*entrysize. Return EINVAL for empty/oversized name,
 * otherwise 0; bank is ignored. Caller validates destination extent, owns
 * staging serialization and keeps name visible.
 */
int vfs_emit(uint8_t bank, uint16_t out, uint16_t slot, const char *name,
	     uint16_t name_length, uint8_t type, uint8_t flags);

#endif /* KONAOS_KERNEL_VFS_H */
