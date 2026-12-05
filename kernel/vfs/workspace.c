/*
 * KonaOS VFS part: the staging buffer.
 */
/*
 * The VFS workspace (fixed core). Owns the single 512-byte VFS workspace and,
 * in debug/acceptance builds, the guard that asserts its two views are never
 * used together. See kernel/vfs/vfs.h for the view layout and the
 * per-operation mapping. One buffer serves every pathname and staging need, so
 * the VFS needs no other buffers. It is kernel state: it holds caller path
 * copies, normalized paths and file-transfer chunks, and is never part of the
 * native ABI.
 */

#include "kernel/vfs/vfs.h"
#include "kernel.h"

/**
 * VFS-owned 512-byte serialized scratch. Four path slots alias the full
 * staging view; borrowed pointers expire when view is reused.
 */
uint8_t vfs_workspace[VFS_WORKSPACE_SIZE];

#if defined(__SDCC)
_Static_assert(VFS_PATH_SLOTS * VFS_PATH_SLOT_SIZE == VFS_WORKSPACE_SIZE,
	       "the VFS workspace views must exactly tile the buffer");
#endif

#if KOS_VFS_WS_GUARD
/**
 * Optional diagnostic view byte:0 free, otherwise PATH/DATA. Same-view entry
 * is allowed; this is not a recursive reference count or lock.
 */
uint8_t vfs_ws_view;

/**
 * Fatal workspace-view overlap diagnostic under KOS_VFS_WS_GUARD; panic never
 * returns. Shared view byte is guard state, not a recursive lock.
 */
void vfs_ws_fault(void)
{
	panic("vfs: workspace view overlap");
}
#endif /* KOS_VFS_WS_GUARD */
