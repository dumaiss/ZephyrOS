/**
 * Native driver MOD load-plan format. Little-endian packed tables describe
 * host-linked logical role bases, absolute hot init/dispatch, resolved
 * endpoint dependencies/publications and payloads. Mk2 loader allocates
 * persistent physical driver-domain pages; hot resident code/data, boot, I/O,
 * bulk and mapped roles use their source-defined domain geometry, not a fixed
 * bank6. Fixed/common bootstrap callbacks remain executable during remaps.
 * Loader validates protective extents and brings images up in manifest order;
 * partial failure may retain pages/endpoints/publications and is fatal boot
 * failure, not full rollback. Driver API callbacks are defined in
 * drivers/include/driver.h; tools/modpack.py owns host planning. Flat manifest
 * rows are ROMFS_NAME_SIZE NUL-padded names.
 */

#ifndef KONAOS_DRIVER_H
#define KONAOS_DRIVER_H

#include "driver.h"
#include "romfs.h"
#include "kos/types.h"

/* --- the flat container ------------------------------------------------ */

#define MOD_MAGIC_0 0x4Bu /* 'K' */
#define MOD_MAGIC_1 0x4Du /* 'M' */
#define MOD_MAGIC_2 0x4Fu /* 'O' */
#define MOD_MAGIC_3 0x44u /* 'D' */

#define MOD_HEADER_SIZE      16u
#define MOD_SEGMENT_SIZE     12u
#define MOD_ENDPOINT_SIZE    8u
#define MOD_DEPENDENCY_SIZE  4u
#define MOD_PUBLICATION_SIZE 20u

#define MOD_NO_ENTRY 0xFFFFu

/* Format maxima (the loader's tables and the packer agree). */
#define MOD_MAX_SEGMENTS     4u
#define MOD_MAX_ENDPOINTS    8u
#define MOD_MAX_DEPENDENCIES 8u
/* Publications per image; the nucleus publication table holds the whole
 * set's rows, grouping rows included (VFS_NS_PUB_MAX), and the loader
 * refuses a set that overflows it. */
#define MOD_MAX_PUBLICATIONS 12u

/* Boot manifest bound: the loader's per-image loop.  It is the nucleus
 * endpoint table's size (12): a larger set could not give every image an
 * endpoint.  It sizes no buffer; the loader reads the manifest one
 * record at a time. */
#define MOD_MAX_IMAGES       12u

/* Segment roles.  At most one segment per role; `hot` is required. */
#define MOD_SEGMENT_HOT  1u
#define MOD_SEGMENT_BOOT 2u
#define MOD_SEGMENT_IO   3u
#define MOD_SEGMENT_BULK 4u

#define MOD_SEGMENT_MAPPED 5u

/* Endpoint flags: bit 0 is the re-entrancy declaration, the same bit the
 * endpoint table keeps (KOS_IPC_EP_REENTRANT, abi/kos/ipc.h); bit 1 asks
 * the nucleus to tell the endpoint when a handle on one of its objects is
 * released (KOS_OP_RELEASE), so a driver that owns restoreable hardware
 * state can take the device back; bit 2 declares device events (the
 * manifest's `"events": true`): SYS_NOTIFY may subscribe to the endpoint's
 * events, which arrive as KOS_OP_SUBSCRIBE, and the driver posts them with
 * the bootstrap interface's event_post (architecture 4.5/4.10). */
#define MOD_EP_REENTRANT KOS_IPC_EP_REENTRANT
#define MOD_EP_RELEASE   0x02u
#define MOD_EP_EVENTS    0x04u

/**
 * Sixteen-byte driver container header with magic/counts,absolute hot init
 * entry,table/payload offset,total size,reserved0. File owns immutable load
 * plan; loader validates ranges and publishes persistent driver state without
 * full failure rollback. Native SDCC layout is packed without inserted field
 * padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct mod_header {
	uint8_t  magic[4];
	uint8_t  segment_count;
	uint8_t  endpoint_count;
	uint8_t  dependency_count;
	uint8_t  publication_count;
	uint16_t init_entry;      /* absolute hot-segment init; FFFFh = none */
	uint16_t payload_offset;
	uint16_t total_size;
	uint16_t reserved;        /* 0 */
};

/**
 * Twelve-byte driver role row with logical linked base,image/BSS,optional boot
 * entry and payload-relative offset. Role placement resolves in allocated
 * driver-domain pages, not a monolithic bank6. File owns bytes; loader owns
 * pages for system lifetime. Native SDCC layout is packed without inserted
 * field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct mod_segment {
	uint8_t  role;            /* MOD_SEGMENT_*                    */
	uint8_t  reserved;        /* 0                                 */
	uint16_t base;
	uint16_t image_size;
	uint16_t bss_size;
	uint16_t entry;
	uint16_t payload_offset;  /* relative to the container payload */
};

/**
 * Eight-byte endpoint export row:class/instance/version/flags,host-assigned
 * number,absolute hot dispatch. Driver domain owns persistent code; nucleus
 * copies dispatch metadata, number is not table index or process handle.
 * Native SDCC layout is packed without inserted field padding; multibyte
 * fields are little-endian. Size/offset assertions pin the layout where
 * present. This record owns no allocation.
 */
struct mod_endpoint {
	uint8_t  class;
	uint8_t  instance;
	uint8_t  version;
	uint8_t  flags;           /* MOD_EP_*                         */
	uint16_t number;
	uint16_t dispatch;
};

/**
 * Four-byte resolved class/instance/endpoint number;0 denotes absent optional
 * dependency. File owns row, loader passes reused mutable resolved array to
 * init; retained dependencies must be copied. Native SDCC layout is packed
 * without inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct mod_dependency {
	uint8_t  class;
	uint8_t  instance;
	uint16_t number;
};

/**
 * Twenty-byte provider-relative NUL-padded name plus type,endpoint
 * number,object and flags0. Nucleus copies publications/derives grouping
 * parents; partial load/publication errors can leave prior parents/state.
 * Native SDCC layout is packed without inserted field padding; multibyte
 * fields are little-endian. Size/offset assertions pin the layout where
 * present. This record owns no allocation.
 */
struct mod_publication {
	char     name[16];        /* "/console", NUL-terminated */
	uint8_t  type;            /* KOS_TYPE_*                */
	uint8_t  number;          /* serving endpoint number   */
	uint8_t  object;          /* provider object identity  */
	uint8_t  flags;           /* 0                         */
};

#if defined(__SDCC)
_Static_assert(sizeof(struct mod_header) == MOD_HEADER_SIZE,
	       "mod header must be 16 bytes");
_Static_assert(__builtin_offsetof(struct mod_header, segment_count) == 4,
	       "mod header segment_count offset");
_Static_assert(__builtin_offsetof(struct mod_header, init_entry) == 8,
	       "mod header init_entry offset");
_Static_assert(__builtin_offsetof(struct mod_header, payload_offset) == 10,
	       "mod header payload_offset offset");
_Static_assert(sizeof(struct mod_segment) == MOD_SEGMENT_SIZE,
	       "mod segment must be 12 bytes");
_Static_assert(__builtin_offsetof(struct mod_segment, base) == 2,
	       "mod segment base offset");
_Static_assert(__builtin_offsetof(struct mod_segment, entry) == 8,
	       "mod segment entry offset");
_Static_assert(sizeof(struct mod_endpoint) == MOD_ENDPOINT_SIZE,
	       "mod endpoint must be 8 bytes");
_Static_assert(__builtin_offsetof(struct mod_endpoint, number) == 4,
	       "mod endpoint number offset");
_Static_assert(__builtin_offsetof(struct mod_endpoint, dispatch) == 6,
	       "mod endpoint dispatch offset");
_Static_assert(sizeof(struct mod_dependency) == MOD_DEPENDENCY_SIZE,
	       "mod dependency must be 4 bytes");
_Static_assert(sizeof(struct mod_publication) == MOD_PUBLICATION_SIZE,
	       "mod publication must be 20 bytes");
#endif /* __SDCC */

/* Loader error codes (0 = success, negative = failure). */
#define MOD_OK       0
/**
 * Driver-loader negative native error alias: invalid argument/field value.
 * Used for boot/load failure; partial loader ownership may remain.
 */
#define MOD_EINVAL   (-KOS_EINVAL)  /* invalid argument/field value       */
/**
 * Driver-loader negative native error alias: corrupt/truncated/overlapping
 * data. Used for boot/load failure; partial loader ownership may remain.
 */
#define MOD_EFORMAT  (-KOS_EIO)     /* corrupt/truncated/overlapping data */
/**
 * Driver-loader negative native error alias: unsupported version/type/reloc.
 * Used for boot/load failure; partial loader ownership may remain.
 */
#define MOD_ENOTSUP  (-KOS_ENOTSUP) /* unsupported version/type/reloc     */
/**
 * Driver-loader negative native error alias: table or publication exhaustion.
 * Used for boot/load failure; partial loader ownership may remain.
 */
#define MOD_ENOSPC   (-KOS_ENOSPC)  /* table or publication exhaustion    */
/**
 * Driver-loader negative native error alias: no such manifest/file. Used for
 * boot/load failure; partial loader ownership may remain.
 */
#define MOD_ENOENT   (-KOS_ENOENT)  /* no such manifest/file              */
/**
 * Driver-loader negative native error alias: nucleus table refused the record.
 * Used for boot/load failure; partial loader ownership may remain.
 */
#define MOD_EBUSY    (-KOS_EBUSY)   /* nucleus table refused the record   */

/* The flat ROMFS name of the boot manifest.  The bootstrap reader
 * (kernel/romfs) resolves it like any other flat name, without path
 * syntax; every read is staged through common memory. */
#define KOS_DRIVER_MANIFEST_NAME "drivers.man"

/* Manifest record: exactly the ROMFS name field, NUL-terminated and
 * zero-padded.  The manifest file's size is a multiple of this. */
#define KOS_DRIVER_MANIFEST_ENTRY ROMFS_NAME_SIZE

/**
 * Read flat manifest and load drivers in order once. Return0 or negative
 * MOD/KOS error; failure is fatal boot failure and may leave
 * pages/endpoints/publications from partial progress. Drivers persist for
 * system lifetime; no unload/transaction rollback. Singleton loader/workspaces
 * and fixed-cold transitions require boot serialization.
 */
int driver_load_all(const char *manifest_name);

#endif /* KONAOS_DRIVER_H */
