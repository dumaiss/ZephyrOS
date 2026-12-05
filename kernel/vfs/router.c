/*
 * KonaOS VFS part: the root router.
 */
/*
 * The VFS root router and the static namespace providers. Architecture 4.10:
 * the VFS owns `/` and routes a normalized global path, ASCII
 * case-insensitively, by its first component to the three static providers -
 * `/fs`, `/system` and `/dev`. The selected provider owns everything below its
 * root; this module never interprets a provider's internal hierarchy beyond
 * selecting the provider. FS provider nucleus routing: it forwards the
 * remainder below `/fs` to the filesystem driver over IPC, whose endpoint
 * comes from the host-built `/fs` publication (a build with no filesystem
 * driver is KOS_ENODEV). It holds no FAT/FS2 semantics: paths, name operations
 * and enumeration are the driver's. ROMFS provider kernel/vfs/system.c over
 * the one ROMFS reader: binds a FILE instance served in-process, so `/system`
 * works before any resident driver exists. DEVICE provider the host-built
 * publication table below. The packer emits one bindable record per `/dev`
 * object from the selected drivers' metadata and the resident loader installs
 * them; installing a record also adds the grouping rows of its parent paths
 * (`/dev/input`, `/dev/serial`), so the table is exactly the flat publication
 * set plus its containers - no driver registers a string at run time. Path
 * normalization and the caller CWD stay in kernel/vfs/path.c and
 * kernel/vfs/handles.c; the syscall bodies hand this module a canonical
 * absolute path. Candidate objects come from the ROMFS directory
 * (`romfs_entry_at`) and the publication table, both small and static.
 */

#include "kernel/vfs/vfs.h"
#include "kernel/lib/name.h"
#include "kernel/ipc/ipc.h"
#include "kernel/syscall/diag.h"
#include "kernel/memory/mk2/pages.h"

#include "kernel.h"
#include "kos/errno.h"
#include "process.h"
#include "romfs.h"

#include "kos/protocol.h"

/**
 * Validate canonical absolute norm and nonnull type, split provider component
 * and route FS/system/dev. FS root reserves namespace handle, unavailable FS
 * ENODEV; provider errors/handle allocation pass through, unknown root ENOENT.
 * Return owned handle and write type only on success. Borrowed path stays
 * visible across provider remaps; outer caller owns workspace and failure
 * cleanup delegated provider.
 *
 * Implementation walkthrough:
 * 1. Validate canonical path/output and split first component.
 * 2. Route filesystem root versus FILE without changing provider identity.
 * 3. Route ROMFS/device providers; return ENOENT for all other roots.
 */
int vfs_ns_bind(uint8_t pid, const char *norm, uint16_t flags, uint8_t *type)
{
	uint16_t length;
	const char *rest;
	int result;

	/*
	 * Phase 1 — Validate canonical path/output and split first component.
	 */
	if (norm == (const char *)0 || norm[0] != '/' ||
	    type == (uint8_t *)0) {
		return -KOS_EINVAL;
	}
	length = vfs_component_length(norm + 1);
	rest = &norm[1u + length];
	/*
	 * Phase 2 — Route filesystem root versus FILE without changing provider
	 * identity.
	 */
	if (vfs_component_eq(norm + 1, length, "fs")) {
		if (vfs_ns_fs_endpoint == 0u) {
			return -KOS_ENODEV; /* no filesystem driver in this build */
		}
		if (rest[0] == '\0') {
			/*
			 * The filesystem-namespace handle: `fs.h` binds the root and sends its name
			 * operations with the path remainder.
			 */
			result = vfs_fs_alloc(pid, KOS_TYPE_FS, 0u, 0u);
			if (result >= 0) {
				*type = KOS_TYPE_FS;
			}
			return result;
		}
		return vfs_fs_bind_file(pid, rest, flags, type);
	}
	/*
	 * Phase 3 — Route ROMFS/device providers; return ENOENT for all other roots.
	 */
	if (vfs_component_eq(norm + 1, length, "system")) {
		return vfs_ns_file_bind(pid, rest, flags, type);
	}
	if (vfs_component_eq(norm + 1, length, "dev")) {
		return vfs_device_bind(pid, rest, flags, type);
	}
	return -KOS_ENOENT;
}

/**
 * Refuse standard/zero handles or missing pid-owned binding with EINVAL.
 * Notify/release provider and events then clear row, return 0 regardless of
 * ignored provider teardown statuses. Handle lifetime ends locally; serialized
 * caller cannot reuse pointer afterward.
 */
int vfs_ns_unbind(uint8_t pid, uint8_t handle)
{
	struct vfs_handle_entry *entry;

	/*
	 * The standard handles are not a caller's to release: `bind` never returns
	 * their numbers and a program that dropped its console could not report why.
	 * Process teardown is the one caller that releases them (vfs_process_exit).
	 */
	if (handle < KOS_HANDLE_FIRST_BOUND) {
		return -KOS_EINVAL;
	}
	entry = vfs_handle_find(pid, handle);
	if (entry == (struct vfs_handle_entry *)0) {
		return -KOS_EINVAL;
	}
	vfs_ns_release_entry(entry);
	return 0;
}

/**
 * Resolve pid/handle to borrowed row, write nonnull endpoint/object outputs on
 * success 0; invalid/stale/foreign binding EINVAL leaves outputs unchanged. No
 * resource/mapping acquisition.
 */
int vfs_ns_resolve(uint8_t pid, uint8_t handle, uint8_t *endpoint,
		   uint8_t *object)
{
	struct vfs_handle_entry *entry = vfs_handle_find(pid, handle);

	if (entry == (struct vfs_handle_entry *)0) {
		return -KOS_EINVAL;
	}
	*endpoint = entry->endpoint;
	*object = entry->object;
	return 0;
}

/* --- enumeration --------------------------------------------------------- */

/**
 * Build one fixed namespace row from borrowed name/name_length and copy it to
 * caller map at out+slot*entrysize. Return EINVAL for empty/oversized name,
 * otherwise 0; bank is ignored. Caller validates destination extent, owns
 * staging serialization and keeps name visible.
 */
int vfs_emit(uint8_t bank, uint16_t out, uint16_t slot,
		   const char *name, uint16_t name_length, uint8_t type,
		   uint8_t flags)
{
	struct kos_ns_entry entry;
	uint8_t i;

	if (name_length == 0u || name_length + 1u > KOS_NS_NAME_MAX) {
		return -KOS_EINVAL;
	}
	entry.type = type;
	entry.flags = flags;
	entry.name_length = (uint8_t)(name_length + 1u);
	entry.reserved = 0u;
	for (i = 0; i < KOS_NS_NAME_MAX; ++i) {
		entry.name[i] = (i < name_length) ? name[i] : '\0';
	}
	(void)bank;
	kos_pages_copy((const uint8_t *)0, (uint16_t)&entry, kos_caller_map(),
		       (uint16_t)(out + slot * KOS_NS_ENTRY_SIZE),
		       KOS_NS_ENTRY_SIZE);
	return 0;
}

/**
 * Test room for slot+1 fixed-size records using repeated addition. Caller
 * guarantees out_size>=KOS_NS_ENTRY_SIZE and bounded slot; otherwise unsigned
 * subtraction is not a general capacity guard. No state change.
 */
uint8_t vfs_room(uint16_t slot, uint16_t out_size)
{
	uint16_t needed = 0u;
	uint16_t index;

	for (index = 0u; index <= slot; ++index) {
		if (needed > (uint16_t)(out_size - KOS_NS_ENTRY_SIZE)) {
			return 0u;
		}
		needed = (uint16_t)(needed + KOS_NS_ENTRY_SIZE);
	}
	return 1u;
}

/**
 * Emit static fs/system/dev container rows from cookie while caller buffer has
 * room. Update count/cookie after each emitted record; return 0 or EFAULT with
 * earlier output retained. Caller validates buffer/cookie/count and owns
 * serialized copy staging.
 */
static int ns_enum_root(uint8_t bank, uint16_t *cookie, uint16_t out,
			uint16_t out_size, uint16_t *count)
{
	static const char names[3][7] = { "fs", "system", "dev" };
	uint16_t slot = 0;

	while (*cookie < 3u && vfs_room(slot, out_size) != 0u) {
		const char *name = names[*cookie];
		uint16_t length = vfs_component_length(name);

		/*
		 * All three root entries are containers; a root itself is not a bindable
		 * object.
		 */
		if (vfs_emit(bank, out, slot, name, length, 0u,
			    KOS_NS_ENTRY_CONTAINER) != 0) {
			return -KOS_EFAULT;
		}
		++*cookie;
		++slot;
		++*count;
	}
	return 0;
}

/**
 * Validate canonical norm, nonnull cookie/count and capacity>=one row; set
 * count 0 then route root/fs/system/dev. Return 0 with count/cookie, or
 * EINVAL/ENODEV/ENOENT/ENOTDIR/provider error; earlier output may remain.
 * Caller prevalidates output address/map and owns serialized path/staging
 * lifetime, cookie is provider-specific cursor.
 */
int vfs_ns_enum(uint8_t bank, const char *norm, uint16_t *cookie,
		uint16_t out, uint16_t out_size, uint16_t *count)
{
	uint16_t length;
	const char *rest;

	if (norm == (const char *)0 || norm[0] != '/' ||
	    cookie == (uint16_t *)0 || count == (uint16_t *)0 ||
	    out_size < KOS_NS_ENTRY_SIZE) {
		return -KOS_EINVAL;
	}
	*count = 0;
	if (norm[1] == '\0') {
		return ns_enum_root(bank, cookie, out, out_size, count);
	}
	length = vfs_component_length(norm + 1);
	rest = &norm[1u + length];
	if (vfs_component_eq(norm + 1, length, "fs")) {
		if (vfs_ns_fs_endpoint == 0u) {
			return -KOS_ENODEV;
		}
		return vfs_enum_fs(rest, cookie, out, out_size, count);
	}
	if (vfs_component_eq(norm + 1, length, "system")) {
		if (rest[0] == '\0') {
			return vfs_enum_romfs(bank, cookie, out, out_size,
					     count);
		}
		return -KOS_ENOTDIR;
	}
	if (vfs_component_eq(norm + 1, length, "dev")) {
		const struct vfs_ns_publication *pub;

		if (rest[0] == '\0') {
			return vfs_enum_device(bank, "", cookie, out, out_size,
					      count);
		}
		pub = vfs_pub_find(rest);
		if (pub == (const struct vfs_ns_publication *)0) {
			return -KOS_ENOENT;
		}
		if (pub->flags == 0u) {
			return -KOS_ENOTDIR; /* a bindable object */
		}
		return vfs_enum_device(bank, rest, cookie, out, out_size,
				      count);
	}
	return -KOS_ENOENT;
}

/**
 * Initialize borrowed frame op/flags/desc/args then route normalized path.
 * System STAT fills metadata, mutations EROFS; other non-FS ENOENT; missing FS
 * ENODEV; cross-provider rename EXDEV. Borrowed stable workspace pointers
 * encoded for driver call; return signed status and reply. No local descriptor
 * or token acquired.
 */
int vfs_fs_namespace_op(uint8_t op, const char *norm,
			      const char *norm_b, struct kos_ipc_frame *frame)
{
	int result;

	frame->op = op;
	frame->flags = 0u;
	frame->desc = KOS_IPC_DESC_NONE;
	frame->arg0 = 0u;
	frame->arg1 = 0u;
	if (vfs_path_under(norm, "/system")) {
		/*
		 * ROMFS is read-only: only metadata has an answer.
		 */
		if (op == KFS_OP_STAT) {
			frame->payload[0] = norm[7];
			return vfs_ns_file_meta(norm + 7, frame);
		}
		return -KOS_EROFS;
	}
	if (!vfs_path_under(norm, VFS_NS_FS_ROOT)) {
		return -KOS_ENOENT;
	}
	if (vfs_ns_fs_endpoint == 0u) {
		return -KOS_ENODEV;
	}
	vfs_fs_put_path(frame->payload, vfs_fs_rel(norm));
	if (op == KFS_OP_RENAME) {
		if (norm_b == (const char *)0 ||
		    !vfs_path_under(norm_b, VFS_NS_FS_ROOT)) {
			return -KOS_EXDEV;
		}
		vfs_fs_put_path(&frame->payload[2], vfs_fs_rel(norm_b));
	}
	result = ipc_nucleus_call(vfs_ns_fs_endpoint, frame);
	return result;
}

/**
 * Resolve current-owner handle or EINVAL, replace synthetic FS marker with
 * actual endpoint (ENODEV absent) and stamp object into payload. Forward with
 * serialized ipc_nucleus_call_pages, map/addr/length caller-prevalidated;
 * nonzero length OUT descriptor,0 caller sets NONE. Return provider result;
 * local binding not released or changed.
 */
int16_t vfs_ns_file_call(uint8_t handle, uint8_t object,
			 struct kos_ipc_frame *frame, const uint8_t *map,
			 uint16_t addr, uint16_t length)
{
	struct vfs_handle_entry *entry;
	uint8_t endpoint;

	entry = vfs_handle_find(vfs_owner_current(), handle);

	if (entry == (struct vfs_handle_entry *)0) {
		return -KOS_EINVAL;
	}
	endpoint = entry->endpoint;
	if (endpoint == VFS_NS_FS_ENDPOINT) {
		if (vfs_ns_fs_endpoint == 0u) {
			return -KOS_ENODEV;
		}
		endpoint = vfs_ns_fs_endpoint;
		frame->payload[0] = object;
		handle = 0u;
		object = 0u;
	}
	return ipc_nucleus_call_pages(endpoint, object, handle, frame, map,
				      addr, length);
}

/**
 * Set required nonnull ok 0 then validate canonical absolute norm. Root/system
 * root/dev containers set ok 1; FS STAT checks DIR, other paths ENOENT/ENOTDIR
 * or provider error. Return 0 even when valid FS metadata says not directory
 * (ok 0). Borrowed path must stay driver-visible; no persistent handle.
 */
int vfs_ns_dir_check(const char *norm, uint8_t *ok)
{
	struct kos_ipc_frame frame;
	uint16_t length;

	*ok = 0u;
	if (norm == (const char *)0 || norm[0] != '/') {
		return -KOS_EINVAL;
	}
	if (norm[1] == '\0') {
		*ok = 1u; /* the VFS owns `/`; it is traversable */
		return 0;
	}
	length = vfs_component_length(norm + 1);
	if (vfs_component_eq(norm + 1, length, "fs")) {
		int result;

		if (vfs_ns_fs_endpoint == 0u) {
			return -KOS_ENODEV;
		}
		frame.op = KFS_OP_STAT;
		frame.flags = 0u;
		frame.desc = KOS_IPC_DESC_NONE;
		frame.arg0 = 0u;
		frame.arg1 = 0u;
		vfs_fs_put_path(frame.payload, vfs_fs_rel(norm));
		result = ipc_nucleus_call(vfs_ns_fs_endpoint, &frame);
		if (result < 0) {
			return result;
		}
		*ok = (uint8_t)((frame.payload[0] == KFS_TYPE_DIR) ? 1u : 0u);
		return 0;
	}
	if (vfs_component_eq(norm + 1, length, "system")) {
		if (norm[1u + length] == '\0') {
			*ok = 1u;
			return 0;
		}
		return -KOS_ENOTDIR; /* ROMFS is flat */
	}
	if (vfs_component_eq(norm + 1, length, "dev")) {
		const char *rel = &norm[1u + length];

		if (rel[0] == '\0') {
			*ok = 1u;
			return 0;
		}
		{
			const struct vfs_ns_publication *pub = vfs_pub_find(rel);

			if (pub == (const struct vfs_ns_publication *)0) {
				return -KOS_ENOENT;
			}
			if (pub->flags == 0u) {
				return -KOS_ENOTDIR; /* a bindable object */
			}
			*ok = 1u;
		}
		return 0;
	}
	return -KOS_ENOENT;
}

/* --- nucleus setup -------------------------------------------------------- */

/**
 * The VFS bootstrap (kernel/main.c): the ROMFS reader first, so `/system` is
 * usable before any resident driver exists, then the handle/CWD state, the
 * empty provider tables and the in-process FILE endpoint. There is no mount
 * phase: the three providers are static.
 */
static uint8_t vfs_ready;

/**
 * Initialize ROMFS first, then reset handle/CWD and publication state, install
 * in-process FILE endpoint. Return first error or 0; publish ready only on
 * complete success. One-time boot call; partial initialized tables persist on
 * refusal, no rollback/repeat endpoint cleanup.
 *
 * Implementation walkthrough:
 * 1. Validate ROMFS before exposing system namespace.
 * 2. Initialize pools/publications then install FILE endpoint.
 * 3. Publish READY only after all setup, no rollback on earlier refusal.
 */
int vfs_init(void)
{
	/*
	 * Phase 1 — Validate ROMFS before exposing system namespace.
	 */
	int result = romfs_init();

	if (result != 0) {
		return result;
	}
	/*
	 * Phase 2 — Initialize pools/publications then install FILE endpoint.
	 */
	vfs_fs_state_init();
	vfs_ns_reset();
	result = vfs_ns_init();
	if (result != 0) {
		return result;
	}
	/*
	 * Phase 3 — Publish READY only after all setup, no rollback on earlier
	 * refusal.
	 */
	vfs_ready = 1u;
	return 0;
}

/**
 * Return READY only after successful vfs_init publication; otherwise
 * BOOTSTRAP. No initialization work or failure is performed.
 */
uint8_t vfs_phase(void)
{
	return (vfs_ready != 0u) ? VFS_PHASE_READY : VFS_PHASE_BOOTSTRAP;
}

/**
 * Clear publication count and selected filesystem endpoint; stale row bytes
 * remain outside count. Bootstrap-only reset, no driver release or handle
 * teardown.
 */
void vfs_ns_reset(void)
{
	vfs_ns_pub_count = 0;
	vfs_ns_fs_endpoint = 0;
}

/**
 * Install nonreentrant in-process ROMFS FILE endpoint while matching provider
 * cold set selected. Return 0 or ENOSPC for any installer refusal; no
 * duplicate/reinit rollback.
 */
int vfs_ns_init(void)
{
	if (ipc_install_nucleus_endpoint(VFS_NS_FILE_ENDPOINT, 0u,
					 vfs_ns_file_dispatch) < 0) {
		return -KOS_ENOSPC;
	}
	return 0;
}
