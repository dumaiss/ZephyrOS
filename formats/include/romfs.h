/* KonaOS ROMFS read-only recovery filesystem.
 *
 * ROMFS v1 is the tiny, allocation-free boot/recovery store placed in the
 * platform's recovery ROM pages (platform/zephyr80mk2/private/memory.h).  The image
 * is built by tools/romfspack.py from the store manifest
 * tools/systemgen.py generates for the image's system file
 * (systems/<name>.json); the kernel reader here only looks up and reads
 * complete, validated files.
 *
 * On-disk format (little-endian, see docs/romfs-format.md):
 *   16-byte header   magic[4]="KRFS", version:u8=1, entry_size:u8=36,
 *                    file_count:u16, directory_size:u16, reserved:u16=0,
 *                    image_size:u32
 *   36-byte entries  name[24] (NUL-terminated, zero-padded),
 *                    logical_offset:u32, size:u32, flags:u16, reserved:u16=0
 *   payloads         packed in manifest order without alignment gaps
 *
 * `logical_offset` spans the configured 8 KiB recovery ROM pages. Reads
 * resolve those pages through DAT copy windows while fixed nucleus code
 * and stacks remain visible.
 *
 * The API is deliberately small and is not the native filesystem ABI.
 * There is exactly one lookup (`romfs_lookup_ci`, ASCII case-folded) and
 * one bounded read; the /system provider (kernel/vfs/system.c) is the
 * only caller that enumerates.
 */

#ifndef KONAOS_ROMFS_H
#define KONAOS_ROMFS_H

#include "platform.h"
#include "kos/errno.h"

/* ROMFS v1 format constants. */
#define ROMFS_MAGIC_0 'K'
#define ROMFS_MAGIC_1 'R'
#define ROMFS_MAGIC_2 'F'
#define ROMFS_MAGIC_3 'S'
#define ROMFS_VERSION    1u
#define ROMFS_HEADER_SIZE 16u
#define ROMFS_ENTRY_SIZE  36u
#define ROMFS_NAME_SIZE   24u

/* Entry flags / media types. */
#define ROMFS_FLAG_MOD 1u
#define ROMFS_FLAG_EXE  2u
#define ROMFS_FLAG_DATA 3u

/* Bounded nucleus staging filled through the DAT source copy window.
 * Its size is the platform reservation KOS_ROMFS_STAGING_SIZE. */
#define ROMFS_STAGING_SIZE KOS_ROMFS_STAGING_SIZE

/**
 * Immutable validated entry metadata {logical ROM offset,size,flags}; caller
 * owns copied record, recovery ROM owns bytes. It is not an open handle and
 * has no close lifetime; reads borrow singleton staging/windows. Native SDCC
 * layout is packed without inserted field padding; multibyte fields are
 * little-endian. Size/offset assertions pin the layout where present. This
 * record owns no allocation.
 */
typedef struct romfs_file {
	uint32_t offset; /* logical offset of the payload        */
	uint32_t size;   /* payload bytes (32-bit bounded)       */
	uint16_t flags;  /* ROMFS_FLAG_*                         */
} romfs_file_t;

/**
 * Validate ROMFS metadata and publish ready state only after full directory
 * checks. Return0 or negative native error; shared staging/window state
 * requires serialized nucleus use. No dynamic ownership acquired by caller.
 */
int romfs_init(void);

/**
 * Require valid name/output, ready ROMFS and ASCII case-folded lookup; return0
 * copying immutable entry metadata or negative native error/ENOENT. No file
 * handle allocation; output can be partially affected by underlying reader
 * failure.
 */
int romfs_lookup_ci(const char *name, romfs_file_t *out);

/**
 * Read a validated file-relative bounded extent; reject out-of-range instead
 * of clamping. Return length or negative native error; zero length at exact
 * end accepted. Page reader resolves dst_map (NULL for nucleus) per
 * logical8KiB page. Serialized copy windows/staging may remain remapped; late
 * error can leave partial output.
 */
int romfs_read(const romfs_file_t *file, uint32_t offset, void *dst,
	       uint16_t length);

/**
 * Read a validated file-relative bounded extent; reject out-of-range instead
 * of clamping. Return length or negative native error; zero length at exact
 * end accepted. Page reader resolves dst_map (NULL for nucleus) per
 * logical8KiB page. Serialized copy windows/staging may remain remapped; late
 * error can leave partial output.
 */
int romfs_read_pages(const romfs_file_t *file, uint32_t offset,
		     const uint8_t *dst_map, uint16_t dst, uint16_t length);

/**
 * Require ready ROMFS/nonnull out else ENOENT; return ENOENT past directory or
 * reader error. Copy metadata and optionally a silently truncated NUL name
 * when buffer/size permit. Caller owns output; partial outputs on late read
 * failure are not rolled back.
 */
int romfs_entry_at(uint16_t index, romfs_file_t *out, char *name,
		   uint16_t name_size);

/* --- module-facing resource imports (driver ABI v3) --------------------
 * The only filesystem-like drivers a loaded module receives.  Both
 * accept a name and operate on entries carrying exactly ROMFS_FLAG_DATA;
 * MOD/EXE entries are rejected with -KOS_EINVAL.  `romfs_file_t` and the
 * mutable filesystem state stay kernel-private; a resource larger than
 * 16 bits is rejected with -KOS_ENOSPC.  The functions validate the
 * complete ROMFS image at init, so a lookup can never be driven by
 * unvalidated metadata. */

/**
 * Lookup DATA-only named resource and write required nonnull size output on
 * success; reject >65535 with ENOSPC, wrong kind/invalid with EINVAL, missing
 * with ENOENT. Borrowed metadata/staging only; no handle.
 */
int romfs_resource_size(const char *name, uint16_t *out_size);

/**
 * Lookup DATA-only resource and copy bounded requested extent; return count or
 * negative error. Reject nonDATA/outside range; caller supplies writable
 * target-addressable dst. Serialized shared staging and partial-output failure
 * rules match romfs_read.
 */
int romfs_resource_read(const char *name, uint16_t offset, void *dst,
			uint16_t length);

/**
 * Five-byte internal request for recovery ROM page,in-page offset,positive
 * length<=staging reservation. Caller owns record; copy fills singleton
 * staging and can leave DAT window changed. Native SDCC layout is packed
 * without inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct rom_access_req {
	uint8_t page;    /* recovery ROM page (KOS_ROMFS_FIRST_PAGE..) */
	uint16_t offset; /* byte offset within an 8 KiB ROM page  */
	uint16_t length; /* bytes to stage, 1..ROMFS_STAGING_SIZE      */
};

#if defined(__SDCC)
/* The assembly primitive consumes this struct field by field; pin the
 * packed layout (z80 SDCC does not insert padding for these fields). */
_Static_assert(sizeof(struct rom_access_req) == 5,
	       "rom_access_req must be 5 packed bytes");
_Static_assert(__builtin_offsetof(struct rom_access_req, offset) == 1,
	       "rom_access_req offset field");
_Static_assert(__builtin_offsetof(struct rom_access_req, length) == 3,
	       "rom_access_req length field");
#endif

/**
 * Require nonnull recovery-page request, in-page nonzero length<=staging
 * capacity; validate before copying to singleton staging via DAT window.
 * Return0 or POSITIVE native errno, not signed byte count. Caller serializes
 * staging lifetime; copy helper leaves its window mapping changed.
 */
uint8_t rom_access_copy(const struct rom_access_req *req);

/**
 * Nucleus-owned platform-sized singleton staging, filled by rom_access_copy.
 * Consumers borrow only until next ROM access; DAT windows/staging require
 * serialized use.
 */
extern uint8_t rom_access_staging[];

#endif /* KONAOS_ROMFS_H */
