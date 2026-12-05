/*
 * KonaOS Mk2 ROMFS kernel reader. romfs_init validates the entire
 * recovery-store header and directory before publication. Reads resolve 8 KiB
 * ROM pages through the nucleus copy windows directly to the destination.
 * Offset arithmetic is checked before narrowing; repeated subtraction avoids
 * 32-bit division helpers. rom_access_copy fills bounded nucleus staging for
 * boot diagnostics and directory parsing. The DATA-only resource wrappers
 * retain their name-resolution, 16-bit size and bounds contract.
 */

#include "kernel/syscall/rt.h"
#include "romfs.h"

#include "kernel/lib/name.h"
#include "kernel/memory/mk2/pages.h"

/**
 * Serialized ROMFS-owned staging bytes, overwritten by next
 * directory/diagnostic access; pointers must not escape across another reader
 * call.
 */
uint8_t rom_access_staging[ROMFS_STAGING_SIZE];

/**
 * Copy borrowed nonnull req from one configured recovery ROM page to
 * serialized rom_access_staging. Require 1..ROMFS_STAGING_SIZE bytes wholly
 * inside 8-KiB page and legal page id; return uint8 positive KOS_EINVAL on
 * refusal,0 success. Page-copy primitive owns temporary windows/restoration;
 * no runtime copy failure is exposed. Request/storage survive call and next
 * access overwrites staging.
 */
uint8_t rom_access_copy(const struct rom_access_req *req)
{
	struct kos_page_copy_req copy;

	if (req == (const struct rom_access_req *)0 || req->length == 0u ||
	    req->length > ROMFS_STAGING_SIZE ||
	    req->page < KOS_ROMFS_FIRST_PAGE ||
	    req->page >= KOS_ROMFS_FIRST_PAGE + KOS_ROMFS_PAGE_COUNT ||
	    req->offset >= KOS_ROMFS_WINDOW_SIZE ||
	    req->length > (uint16_t)(KOS_ROMFS_WINDOW_SIZE - req->offset)) {
		return (uint8_t)KOS_EINVAL;
	}
	copy.src_page = req->page;
	copy.dst_page = KOS_PAGE_DIRECT;
	copy.src = req->offset;
	copy.dst = (uint16_t)rom_access_staging;
	copy.length = req->length;
	kos_page_copy(&copy);
	return 0u;
}

/**
 * Reader-owned readiness published only after complete directory validation;
 * failed reinit leaves it clear.
 */
static uint8_t romfs_ready;
/**
 * Validated directory count meaningful only while romfs_ready is set.
 */
static uint16_t romfs_file_count;
/**
 * Reader-owned declared image extent used during validation and reads;
 * nonready value is not published filesystem state.
 */
static uint32_t romfs_image_size;

/**
 * Decode two borrowed readable bytes little-endian; no bounds/alignment checks
 * or ownership transfer.
 */
static uint16_t romfs_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

/**
 * Decode four borrowed readable bytes little-endian; no alignment, bounds or
 * ownership checks and no state mutation.
 */
static uint32_t romfs_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/**
 * Split logical recovery-stream offset into physical 8-KiB page and
 * within-page offset using subtraction. Return EIO outside configured ROM
 * pages; write nonnull outputs only on success. No actual DAT change.
 */
static int romfs_window(uint32_t logical, uint8_t *page, uint16_t *offset)
{
	uint32_t window = 0;

	while (logical >= KOS_ROMFS_WINDOW_SIZE) {
		logical -= KOS_ROMFS_WINDOW_SIZE;
		++window;
	}
	if (window >= KOS_ROMFS_PAGE_COUNT) {
		return -KOS_EIO;
	}
	*page = (uint8_t)(KOS_ROMFS_FIRST_PAGE + window);
	*offset = (uint16_t)logical;
	return 0;
}

/**
 * Copy nonempty logical recovery stream in page-bounded chunks into
 * caller-prevalidated dst/map (NULL direct nucleus). Reject source
 * wrap/capacity with EIO; zero length succeeds. No destination extent
 * validation here; partial output survives late failure. Copy windows/stack
 * belong to kos_pages_copy; reader is serialized.
 */
static int romfs_copy_pages(uint32_t logical, const uint8_t *dst_map,
			    uint16_t dst, uint16_t length)
{
	while (length > 0) {
		uint8_t page[1];
		uint16_t chunk = length;
		uint32_t logical_end = logical + chunk;
		uint16_t offset;
		int result;

		if (logical_end < logical || logical_end > KOS_ROMFS_CAPACITY) {
			return -KOS_EIO;
		}
		result = romfs_window(logical, &page[0], &offset);
		if (result != 0) {
			return result;
		}
		if (chunk > (uint16_t)(KOS_ROMFS_WINDOW_SIZE - offset)) {
			chunk = (uint16_t)(KOS_ROMFS_WINDOW_SIZE - offset);
		}
		kos_pages_copy(page, offset, dst_map, dst, chunk);
		dst += chunk;
		logical += chunk;
		length -= chunk;
	}
	return 0;
}

/**
 * Copy logical ROM stream to borrowed nucleus dst via romfs_copy_pages. Caller
 * owns writable extent and serialized staging lifetime; return 0 or reader
 * EIO.
 */
static int romfs_copy_logical(uint32_t logical, uint8_t *dst, uint16_t length)
{
	return romfs_copy_pages(logical, (const uint8_t *)0, (uint16_t)dst,
				length);
}

/**
 * Validate one readable 24-byte stored name: nonempty printable ASCII, NUL
 * terminated, all remaining bytes zero. Return 1 valid else 0; no mutation.
 */
static uint8_t romfs_name_valid(const uint8_t *name)
{
	uint8_t i;

	for (i = 0; i < ROMFS_NAME_SIZE; ++i) {
		uint8_t c = name[i];

		if (c == 0) {
			break;
		}
		if (c < 0x20 || c > 0x7E) {
			return 0;
		}
	}
	if (i == 0 || i >= ROMFS_NAME_SIZE) {
		return 0; /* empty or unterminated */
	}
	for (; i < ROMFS_NAME_SIZE; ++i) {
		if (name[i] != 0) {
			return 0; /* padding must be zero */
		}
	}
	return 1;
}

/**
 * Validate readable 36-byte entry against staged image_size and payload_start:
 * name, exact type flag, reserved word and nonwrapping payload extent. Return
 * 0 or EIO; no overlap/duplicate-name comparison with other entries.
 */
static int romfs_check_entry(const uint8_t *entry, uint32_t payload_start)
{
	uint32_t offset;
	uint32_t size;

	if (!romfs_name_valid(entry)) {
		return -KOS_EIO;
	}
	if (romfs_le16(entry + 32) != ROMFS_FLAG_MOD &&
	    romfs_le16(entry + 32) != ROMFS_FLAG_EXE &&
	    romfs_le16(entry + 32) != ROMFS_FLAG_DATA) {
		return -KOS_EIO;
	}
	if (romfs_le16(entry + 34) != 0) {
		return -KOS_EIO;
	}
	offset = romfs_le32(entry + 24);
	size = romfs_le32(entry + 28);
	if (offset < payload_start) {
		return -KOS_EIO; /* table/payload overlap */
	}
	if (offset > romfs_image_size) {
		return -KOS_EIO;
	}
	if (size > (romfs_image_size - offset)) {
		return -KOS_EIO; /* leaves the image or wraps 32 bits */
	}
	return 0;
}

/**
 * Withdraw readiness, validate recovery header and every directory entry, then
 * publish count/ready. Return 0, EIO for malformed structure/read extent, or
 * ENOSPC for declared image outside configured capacity. No duplicate-name or
 * pairwise payload-overlap check. Serialized ROMFS staging is overwritten; no
 * partially validated filesystem is published.
 *
 * Implementation walkthrough:
 * 1. Withdraw published state before reading header.
 * 2. Validate magic/version/entry shape and declared image geometry.
 * 3. Validate all directory rows before publishing any filesystem readiness.
 * 4. Commit directory count and readiness only after complete validation.
 */
int romfs_init(void)
{
	uint8_t header[ROMFS_HEADER_SIZE];
	uint32_t directory_size;
	uint32_t expected_directory;
	uint32_t payload_start;
	uint16_t count;
	uint16_t i;
	int result;

	/*
	 * Phase 1 — Withdraw published state before reading header.
	 */
	romfs_ready = 0;
	romfs_file_count = 0;
	romfs_image_size = 0;

	result = romfs_copy_logical(0, header, ROMFS_HEADER_SIZE);
	if (result != 0) {
		return result; /* Propagate page-stream reader refusal. */
	}
	/*
	 * Phase 2 — Validate magic/version/entry shape and declared image geometry.
	 */
	if (header[0] != ROMFS_MAGIC_0 || header[1] != ROMFS_MAGIC_1 ||
	    header[2] != ROMFS_MAGIC_2 || header[3] != ROMFS_MAGIC_3) {
		return -KOS_EIO;
	}
	if (header[4] != ROMFS_VERSION) {
		return -KOS_EIO;
	}
	if (header[5] != ROMFS_ENTRY_SIZE) {
		return -KOS_EIO;
	}
	if (romfs_le16(header + 10) != 0) {
		return -KOS_EIO; /* reserved field */
	}
	count = romfs_le16(header + 6);
	directory_size = romfs_le16(header + 8);
	romfs_image_size = romfs_le32(header + 12);

	/*
	 * count * 36 computed with shifts (no 32-bit multiply runtime).
	 */
	expected_directory = ((uint32_t)count << 5) + ((uint32_t)count << 2);
	if (directory_size != expected_directory) {
		return -KOS_EIO;
	}
	if (romfs_image_size < ROMFS_HEADER_SIZE ||
	    romfs_image_size > KOS_ROMFS_CAPACITY) {
		return -KOS_ENOSPC;
	}
	payload_start = ROMFS_HEADER_SIZE + directory_size;
	if (payload_start > romfs_image_size) {
		return -KOS_EIO;
	}

	/*
	 * Validate the entire directory before publishing the filesystem: every entry
	 * must be well-formed and inside the declared payload area. A corrupt image
	 * is never partially accepted.
	 */
	/*
	 * Phase 3 — Validate all directory rows before publishing any filesystem
	 * readiness.
	 */
	for (i = 0; i < count; ++i) {
		uint32_t at = ROMFS_HEADER_SIZE +
			      ((uint32_t)i << 5) + ((uint32_t)i << 2);

		if (at > romfs_image_size ||
		    (uint32_t)ROMFS_ENTRY_SIZE > (romfs_image_size - at)) {
			return -KOS_EIO;
		}
		result = romfs_copy_logical(at, rom_access_staging,
					    ROMFS_ENTRY_SIZE);
		if (result != 0) {
			return result;
		}
		result = romfs_check_entry(rom_access_staging, payload_start);
		if (result != 0) {
			return result;
		}
	}

	/*
	 * Phase 4 — Commit directory count and readiness only after complete
	 * validation.
	 */
	romfs_file_count = count;
	romfs_ready = 1;
	return 0;
}

/**
 * Find nonnull NUL-terminated name with ASCII folding in validated ROMFS and
 * write nonnull out only on match. Return 0, EINVAL when nonready/null, reader
 * error, or ENOENT. Serialized directory staging is overwritten; metadata
 * output is copied, not a borrowed staging pointer.
 */
int romfs_lookup_ci(const char *name, romfs_file_t *out)
{
	uint16_t i;

	if (romfs_ready == 0 || name == (const char *)0 ||
	    out == (romfs_file_t *)0) {
		return -KOS_EINVAL;
	}
	for (i = 0; i < romfs_file_count; ++i) {
		uint32_t at = ROMFS_HEADER_SIZE +
			      ((uint32_t)i << 5) + ((uint32_t)i << 2);
		int result = romfs_copy_logical(at, rom_access_staging,
						ROMFS_ENTRY_SIZE);

		if (result != 0) {
			return result;
		}
		/*
		 * The one and only ROMFS name comparison: ASCII case-folded and bounded to
		 * the 24-byte entry name field (architecture sections 4.10 and 4.6). VFS,
		 * the provider and the module resource imports all arrive here.
		 */
		if (kos_ascii_equal((const char *)rom_access_staging, name,
				   ROMFS_NAME_SIZE, 1u)) {
			out->offset = romfs_le32(rom_access_staging + 24);
			out->size = romfs_le32(rom_access_staging + 28);
			out->flags = romfs_le16(rom_access_staging + 32);
			return 0;
		}
	}
	return -KOS_ENOENT;
}

/**
 * Read validated directory index into nonnull out and optional name buffer.
 * Return ENOENT when nonready/null out/past end, reader error otherwise,0
 * success. Nonnull name with name_size>0 is silently truncated to size-1 and
 * NUL-terminated; NULL/zero size skips it. Metadata output precedes name copy.
 * Serialized staging overwritten; outputs are caller-owned copies.
 */
int romfs_entry_at(uint16_t index, romfs_file_t *out, char *name,
		   uint16_t name_size)
{
	uint32_t at;
	int result;

	if (romfs_ready == 0 || out == (romfs_file_t *)0 ||
	    index >= romfs_file_count) {
		return -KOS_ENOENT;
	}
	at = ROMFS_HEADER_SIZE + ((uint32_t)index << 5) +
	     ((uint32_t)index << 2);
	result = romfs_copy_logical(at, rom_access_staging, ROMFS_ENTRY_SIZE);
	if (result != 0) {
		return result;
	}
	out->offset = romfs_le32(rom_access_staging + 24);
	out->size = romfs_le32(rom_access_staging + 28);
	out->flags = romfs_le16(rom_access_staging + 32);
	if (name != (char *)0 && name_size > 0) {
		uint16_t i = 0;

		while (i + 1 < name_size &&
		       rom_access_staging[i] != 0 &&
		       i < ROMFS_NAME_SIZE) {
			name[i] = (char)rom_access_staging[i];
			++i;
		}
		name[i] = '\0';
	}
	return 0;
}
/**
 * Read exact length at offset inside borrowed file metadata to
 * caller-prevalidated dst/map (NULL direct nucleus). Return length, EINVAL for
 * nonready/null file, null direct destination with nonzero length or extent
 * past EOF, or reader error. Zero length at EOF succeeds. File metadata is
 * trusted; no destination bounds validation or rollback of partial copy.
 */
int romfs_read_pages(const romfs_file_t *file, uint32_t offset,
		     const uint8_t *dst_map, uint16_t dst, uint16_t length)
{
	int result;

	if (romfs_ready == 0 || file == (const romfs_file_t *)0) {
		return -KOS_EINVAL;
	}
	if (dst_map == (const uint8_t *)0 && dst == 0u && length != 0) {
		return -KOS_EINVAL;
	}
	if (offset > file->size) {
		return -KOS_EINVAL;
	}
	if ((uint32_t)length > (file->size - offset)) {
		return -KOS_EINVAL; /* bounded: never read past EOF */
	}
	if (length == 0) {
		return 0; /* clean EOF read */
	}
	result = romfs_copy_pages(file->offset + offset, dst_map, dst, length);
	if (result != 0) {
		return result;
	}
	return (int)length;
}

/**
 * Read exact bounded file range to borrowed direct nucleus dst using
 * romfs_read_pages. Return length or its negative error; zero length permits
 * NULL dst and exact EOF. Destination remains caller-owned.
 */
int romfs_read(const romfs_file_t *file, uint32_t offset, void *dst,
	       uint16_t length)
{
	return romfs_read_pages(file, offset, (const uint8_t *)0,
				(uint16_t)dst, length);
}

/**
 * Resolve nonnull DATA-only resource by case-insensitive ROMFS name into
 * nonnull file. Return lookup error or EINVAL for wrong flags; output metadata
 * may already be written before flag refusal.
 */
static int romfs_resource_lookup(const char *name, romfs_file_t *file)
{
	int result;

	if (name == (const char *)0) {
		return -KOS_EINVAL;
	}
	result = romfs_lookup_ci(name, file);
	if (result != 0) {
		return result;
	}
	if (file->flags != ROMFS_FLAG_DATA) {
		return -KOS_EINVAL; /* only data resources are importable */
	}
	return 0;
}

/**
 * Resolve nonnull DATA resource and write nonnull out_size only on success.
 * Return 0, lookup error, EINVAL for wrong flags/null output, or ENOSPC above
 * 65535 bytes. No resource handle is retained.
 */
int romfs_resource_size(const char *name, uint16_t *out_size)
{
	romfs_file_t file;
	int result;

	if (out_size == (uint16_t *)0) {
		return -KOS_EINVAL;
	}
	result = romfs_resource_lookup(name, &file);
	if (result != 0) {
		return result;
	}
	if (file.size > 0xFFFFu) {
		return -KOS_ENOSPC; /* import sizes are 16-bit bounded */
	}
	*out_size = (uint16_t)file.size;
	return 0;
}

/**
 * Resolve DATA resource and read exact 16-bit offset/length into borrowed dst.
 * Return bytes or lookup/reader error; EINVAL for null nonempty
 * destination/wrong type/out-of-file range. Zero length at valid EOF returns
 * 0. Shared staging remains serialized.
 */
int romfs_resource_read(const char *name, uint16_t offset, void *dst,
			uint16_t length)
{
	romfs_file_t file;
	int result;

	if (dst == (void *)0 && length != 0) {
		return -KOS_EINVAL;
	}
	result = romfs_resource_lookup(name, &file);
	if (result != 0) {
		return result;
	}
	if ((uint32_t)offset > file.size) {
		return -KOS_EINVAL;
	}
	if ((uint32_t)length > (file.size - (uint32_t)offset)) {
		return -KOS_EINVAL; /* bounded: never read past the resource */
	}
	if (length == 0) {
		return 0;
	}
	return romfs_read(&file, (uint32_t)offset, dst, length);
}
