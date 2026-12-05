/* KonaOS native EXE v2 container: format 4, ABI 2, board 1.
 *
 * Packed little-endian 40-byte header, primary payload, segment table,
 * then segment payloads. Header offsets:
 * 00 magic[4] "KEX2"; 04 format; 05 ABI; 06 flags (0); 07 board;
 * 08 header_size; 0A segment_count; 0B total_segment_pages;
 * 0C image_size; 0E bss_size; 10 entry_offset; 12 stack_size;
 * 14 segment_table_offset:u32; 18 primary_payload_offset:u32;
 * 1C file_size:u32; 20 zones[4]; 24 stack_top; 26 reserved (0).
 * Entry is 0100h+entry_offset; stack is [stack_top-stack_size, stack_top).
 *
 * A packed 16-byte row has id at 00, kind at 01, image_size at 02,
 * bss_size at 04, zone at 06, flags (0) at 07, payload_offset:u32 at 08,
 * link_base at 0C and reserved (0) at 0E. CODE uses a CODE zone; DATA
 * uses a DATA zone or zone 0 for an unbound blob. Bound rows link at
 * their zone base; blobs have link_base 0. Row ids ascend from 1.
 *
 * File offsets and total size are 32-bit. The loader checks all geometry
 * before allocation or writes; tools/exepack.py mirrors its validation
 * order and result codes. SDCC assertions pin every record offset.
 */

#ifndef KONAOS_EXE_H
#define KONAOS_EXE_H

#include "kos/types.h"
#include "kos/errno.h"

/* --- format constants ------------------------------------------------- */

#define EXE_MAGIC_0 'K' /* 0x4B */
#define EXE_MAGIC_1 'E' /* 0x45 */
#define EXE_MAGIC_2 'X' /* 0x58 */
#define EXE_MAGIC_3 '2' /* 0x32 */

#define EXE_FLAG_NONE      0u

/* The native board byte; any other value is EXE_EXEC_ERR_BOARD. */
#define EXE_BOARD_MK2 1u /* Zephyr-80 Mk2: the LS612 DAT mapper */

#define EXE_SEGMENT_ENTRY_SIZE 16u

/* Native container version and header size. */
#define EXE_MK2_FORMAT_VERSION 4u
#define EXE_MK2_ABI_VERSION    2u
#define EXE_MK2_HEADER_SIZE    40u

#define EXE_LOAD_BASE   0x0100u /* logical load address           */
#define EXE_STACK_TOP   0xE000u /* initial SP; stack grows down   */
#define EXE_MIN_STACK_SIZE 0x0002u

/* Zones (header offset 20h, Mk2 only; architecture 2.7.6): up to four
 * named runs of consecutive logical pages 1..6 of the program's own
 * mapping.  A DATA zone shows pieces of the program's extended-memory
 * objects; a CODE zone shows the program's CODE segments.  The id (1..4)
 * is the byte's index plus one; the build files name the zone and fix its
 * address, the header carries only the page run.  One byte per zone:
 *
 *   bits 0-2  first logical page, 1..6
 *   bits 3-5  page count, 1..6 (first + count <= 7)
 *   bits 6-7  use: EXE_ZONE_USE_DATA or EXE_ZONE_USE_CODE; 0 only in an
 *             all-zero byte (no zone); 3 is invalid
 *
 * Zones are pairwise disjoint and hold no stack byte and not the entry.
 */
#define EXE_ZONES_MAX      4u
/**
 * Extract low3bits of encoded zone byte as first logical page; pure argument
 * evaluated once, no validation.
 */
#define EXE_ZONE_FIRST(b)  ((uint8_t)((b) & 7u))
/**
 * Extract bits3..5 as logical-page count; pure argument evaluated once, no
 * range validation.
 */
#define EXE_ZONE_COUNT(b)  ((uint8_t)(((b) >> 3) & 7u))
/**
 * Extract top2bits as DATA/CODE use; pure argument evaluated once, reserved
 * encodings validated by loader.
 */
#define EXE_ZONE_USE(b)    ((uint8_t)((b) >> 6))
#define EXE_ZONE_USE_DATA  1u
#define EXE_ZONE_USE_CODE  2u

/* DATA is an unbound blob or a bound DATA-zone object. CODE runs at its
 * CODE-zone base through the loader's prepared view. */
#define EXE_SEG_KIND_DATA     2u
#define EXE_SEG_KIND_CODE     3u

/* Container limits; pages count each segment's whole 8 KiB units. */
#define EXE_MAX_SEGMENTS    8u
#define EXE_SEG_SLOT_SIZE   0x2000u /* one auxiliary slot          */

/* Mk2 limits: a segment's image + BSS is at most 65535 bytes (a bound one
 * at most its zone's width) and the header's page total, the sum of each
 * segment's whole 8 KiB pages, at most 8 * 16. */
#define EXE_SEG_MAX_BYTES      0xFFFFu
#define EXE_MAX_SEGMENT_PAGES  128u

/**
 * Forty-byte immutable format4/ABI2/board1 little-endian on-disk header. File
 * owns metadata; validated primary geometry,zones,stack and segment pages
 * guide later loader allocations. Header describes file bytes, not allocated
 * objects or active mappings. Native SDCC layout is packed without inserted
 * field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct exe_header {
	uint8_t  magic[4];
	uint8_t  format_version;
	uint8_t  abi_version;
	uint8_t  flags;
	uint8_t  board;
	uint16_t header_size;
	uint8_t  segment_count;
	uint8_t  total_segment_pages;
	uint16_t image_size;
	uint16_t bss_size;
	uint16_t entry_offset;
	uint16_t stack_size;
	uint32_t segment_table_offset;
	uint32_t primary_payload_offset;
	uint32_t file_size;
	uint8_t  zones[4];
	uint16_t stack_top;
	uint16_t reserved;
};

/**
 * Sixteen-byte immutable on-disk row:ascending id,kind,image/BSS
 * sizes,zone,flags0,payload offset,link base,reserved0. Bound CODE/DATA rows
 * fit matching zone; unbound DATA has zone/base0. File owns bytes; loader
 * allocates object and separately pins CODE descriptor. Native SDCC layout is
 * packed without inserted field padding; multibyte fields are little-endian.
 * Size/offset assertions pin the layout where present. This record owns no
 * allocation.
 */
struct exe_segment {
	uint8_t  id;
	uint8_t  kind;
	uint16_t image_size;
	uint16_t bss_size;
	uint8_t  zone;
	uint8_t  flags;
	uint32_t payload_offset;
	uint16_t link_base;
	uint16_t reserved;
};

#if defined(__SDCC)
_Static_assert(sizeof(struct exe_header) == EXE_MK2_HEADER_SIZE,
	       "Mk2 EXE header must be 40 bytes");
_Static_assert(__builtin_offsetof(struct exe_header,
				   total_segment_pages) == 0x0B &&
	       __builtin_offsetof(struct exe_header, zones) == 0x20 &&
	       __builtin_offsetof(struct exe_header, stack_top) == 0x24 &&
	       __builtin_offsetof(struct exe_header, reserved) == 0x26,
	       "Mk2 EXE header offsets");
_Static_assert(__builtin_offsetof(struct exe_header, image_size) == 0x0C &&
	       __builtin_offsetof(struct exe_header, stack_size) == 0x12 &&
	       __builtin_offsetof(struct exe_header,
				   segment_table_offset) == 0x14 &&
	       __builtin_offsetof(struct exe_header, file_size) == 0x1C,
	       "Mk2 EXE header keeps the format-3 offsets");
_Static_assert(sizeof(struct exe_segment) == EXE_SEGMENT_ENTRY_SIZE,
	       "Mk2 EXE segment row must be 16 bytes");
_Static_assert(__builtin_offsetof(struct exe_segment, image_size) == 0x02 &&
	       __builtin_offsetof(struct exe_segment, bss_size) == 0x04 &&
	       __builtin_offsetof(struct exe_segment, zone) == 0x06 &&
	       __builtin_offsetof(struct exe_segment, flags) == 0x07 &&
	       __builtin_offsetof(struct exe_segment, payload_offset) == 0x08 &&
	       __builtin_offsetof(struct exe_segment, link_base) == 0x0C &&
	       __builtin_offsetof(struct exe_segment, reserved) == 0x0E,
	       "Mk2 EXE segment row offsets");
#endif

/* --- load result codes ------------------------------------------------ */

/* process_exec() returns EXE_EXEC_OK after the child ran and exited (the
 * child's status is delivered through the out parameter), or one of the
 * negative codes below.  Every format boundary has a distinct code so
 * target acceptance can assert the exact rejection without inspecting
 * console text; the numeric values are internal and mirrored by
 * tools/exepack.py. */
#define EXE_EXEC_OK            0
/**
 * Internal negative executable-loader rejection: invalid API argument. Exact
 * value is shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_ARG       (-0x21) /* invalid API argument         */
/**
 * Internal negative executable-loader rejection: lookup/read failed. Exact
 * value is shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_ROMFS     (-0x22) /* lookup/read failed           */
/**
 * Internal negative executable-loader rejection: entry is not a EXE. Exact
 * value is shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_TYPE      (-0x23) /* entry is not a EXE           */
/**
 * Internal negative executable-loader rejection: no free slot/bank/aux space.
 * Exact value is shared with host packer; not the carry/A native errno
 * namespace.
 */
#define EXE_EXEC_ERR_NOSPACE   (-0x24) /* no free slot/bank/aux space  */
/**
 * Internal negative executable-loader rejection: payload read/copy failed.
 * Exact value is shared with host packer; not the carry/A native errno
 * namespace.
 */
#define EXE_EXEC_ERR_READ      (-0x25) /* payload read/copy failed     */
/**
 * Internal negative executable-loader rejection: magic. Exact value is shared
 * with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_MAGIC     (-0x31)
/**
 * Internal negative executable-loader rejection: format_version field. Exact
 * value is shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_FORMAT    (-0x32) /* format_version field         */
/**
 * Internal negative executable-loader rejection: abi_version field. Exact
 * value is shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_ABI       (-0x33) /* abi_version field            */
/**
 * Internal negative executable-loader rejection: flags field. Exact value is
 * shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_FLAGS     (-0x34) /* flags field                  */
/**
 * Internal negative executable-loader rejection: built for another board.
 * Exact value is shared with host packer; not the carry/A native errno
 * namespace.
 */
#define EXE_EXEC_ERR_BOARD     (-0x35) /* built for another board      */
/**
 * Internal negative executable-loader rejection: header_size field. Exact
 * value is shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_HEADER    (-0x36) /* header_size field            */
/**
 * Internal negative executable-loader rejection: zero image. Exact value is
 * shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_IMAGE     (-0x38) /* zero image                   */
/**
 * Internal negative executable-loader rejection: file_size field mismatch.
 * Exact value is shared with host packer; not the carry/A native errno
 * namespace.
 */
#define EXE_EXEC_ERR_FILESIZE  (-0x39) /* file_size field mismatch     */
/**
 * Internal negative executable-loader rejection: entry outside the image (Mk2:
 * or in a zone). Exact value is shared with host packer; not the carry/A
 * native errno namespace.
 */
#define EXE_EXEC_ERR_ENTRY     (-0x3A) /* entry outside the image (Mk2: or in a zone) */
/**
 * Internal negative executable-loader rejection: stack_size < 2 (Mk2: or
 * stack_top > E000h). Exact value is shared with host packer; not the carry/A
 * native errno namespace.
 */
#define EXE_EXEC_ERR_STACK     (-0x3B) /* stack_size < 2 (Mk2: or stack_top > E000h) */
/**
 * Internal negative executable-loader rejection: image reaches E000h (Mk2: the
 * stack base). Exact value is shared with host packer; not the carry/A native
 * errno namespace.
 */
#define EXE_EXEC_ERR_IMAGE_END (-0x3C) /* image reaches E000h (Mk2: the stack base) */
/**
 * Internal negative executable-loader rejection: BSS reaches E000h (Mk2: the
 * stack base). Exact value is shared with host packer; not the carry/A native
 * errno namespace.
 */
#define EXE_EXEC_ERR_BSS_END   (-0x3D) /* BSS reaches E000h (Mk2: the stack base) */
/**
 * Internal negative executable-loader rejection: BSS/image overlaps the stack
 * (Mk2: stack below 0100h). Exact value is shared with host packer; not the
 * carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_COLLISION (-0x3E) /* BSS/image overlaps the stack (Mk2: stack below 0100h) */
/**
 * Internal negative executable-loader rejection: segment count/slot (Mk2:
 * page) total. Exact value is shared with host packer; not the carry/A native
 * errno namespace.
 */
#define EXE_EXEC_ERR_SEG_SLOTS (-0x3F) /* segment count/slot (Mk2: page) total */
/**
 * Internal negative executable-loader rejection: table outside the file. Exact
 * value is shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_SEG_TABLE (-0x40) /* table outside the file       */
/**
 * Internal negative executable-loader rejection: invalid segment row. Exact
 * value is shared with host packer; not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_SEGMENT   (-0x41) /* invalid segment row          */
/**
 * Internal negative executable-loader rejection: unknown/unsupported kind.
 * Exact value is shared with host packer; not the carry/A native errno
 * namespace.
 */
#define EXE_EXEC_ERR_SEG_KIND  (-0x42) /* unknown/unsupported kind     */
/**
 * Internal negative executable-loader rejection: zone bytes or a row's zone
 * binding, or any zone on Zephyr-80. Exact value is shared with host packer;
 * not the carry/A native errno namespace.
 */
#define EXE_EXEC_ERR_ZONE      (-0x43) /* zone bytes or a row's zone binding, or any zone on Zephyr-80 */

/**
 * Validated primary logical image/BSS/entry/stack bounds output. Caller owns
 * mutable record; it is derived state, not an on-disk serialized table or page
 * allocation. Used only after successful header validation.
 */
struct exe_geometry {
	uint16_t image_size; /* bytes copied to EXE_LOAD_BASE      */
	uint16_t bss_size;   /* zero bytes after the image         */
	uint16_t entry;      /* EXE_LOAD_BASE + entry_offset       */
	uint16_t stack_size;
	uint16_t stack_base; /* stack top - stack_size             */
	uint16_t stack_top;  /* the header's stack_top             */
};

/**
 * Require readable header and writable geometry; validate current
 * format4/ABI2/board1, exact file size, primary/stack/zone/table geometry
 * before allocation. Return0 or exact EXE_EXEC_ERR_*; out is written only
 * after checks. No global state or allocation. Caller supplies full
 * host/target-compatible record.
 */
int exe_validate_header(const struct exe_header *header, uint32_t file_size,
			struct exe_geometry *out);

/**
 * Require previously validated header and readable segment_count rows. Check
 * ids/kinds/extents/payload disjointness/zone binding and rounded page total;
 * return0 or exact segment/kind/zone/slots error. No allocation/state
 * mutation; rows borrow file metadata.
 */
int exe_validate_segments(const struct exe_header *header,
			  const struct exe_segment *rows);

#endif /* KONAOS_EXE_H */
