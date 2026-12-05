/*
 * KonaOS IOC-FAT resident filesystem driver. The deployed MCU FatFs FS2 driver
 * behind the file language: this driver implements the FILE protocol
 * (`bind`/`call`/`unbind` on `/fs/...`) and the filesystem-namespace protocol
 * (`stat`, `mkdir`, `rmdir`, `unlink`, `rename`, enumeration) of the `/fs`
 * root. The nucleus FS provider routes and forwards; it holds no FAT/FS2
 * semantics, and this driver owns pathname meaning, file creation, mutation,
 * enumeration and backend state below `/fs`. Placement: the driver is
 * host-linked at its final driver-domain logical addresses and its IOC
 * transport dependency is host-resolved (`depends: [{class: 5, instance:
 * 0}]`), so it never looks a peer up at run time. Every buffer it names in a
 * copy is `DRIVER_IO` (8000h-BFFFh), and the FS2 cache and the transfer
 * staging live there. Driver-to-driver data movement is direct: the IOC
 * driver's staged reply frame and bulk buffer are driver-domain memory, so one
 * same-domain copy reaches them (4.9). Ownership and limits: - two file
 * handles and one directory handle, matching the CAPS v1 slot counts, so
 * provider exhaustion is KOS_EMFILE; - paths are packed into 11-byte
 * upper-case 8.3 FCB names; a component FatFs cannot represent is rejected
 * with KOS_EINVAL before any IOC traffic (the firmware's own name rules are
 * mirrored here); - the resolver is stateless between operations: every
 * operation sends ROOT and then one PUSH per directory component; - the
 * enumeration cookie is the entry index: a batch that stops before the end
 * keeps the directory open for the next batch at its cookie, and any other
 * batch re-opens the directory and skips to it (see the listing memo at the
 * enumeration operation); - FS2 tokens never escape the driver; a bound file's
 * identity is its slot index plus one, which the nucleus records as the
 * handle's object (`payload[0]` of every FILE operation). Nucleus transport
 * (abi/kos/protocol.h): name operations receive their path in a nucleus
 * request buffer named by `payload[0..1]` - the fixed-core VFS workspace,
 * which this driver's window always maps - and enumeration also receives the
 * caller's entry array as the call descriptor. A card that is absent or
 * unreadable does not fail the driver's init (a required driver that cannot
 * initialize is a boot failure, and `/system` must stay usable): every
 * operation then answers (-KOS_ENODEV), the one documented error for "`/fs`
 * has no media" (docs/devices.md) - `bind`, `stat`, `ns_enum`, `chdir` below
 * `/fs` and the FILE protocol alike, whatever status the real IOC returns for
 * a command it can answer from cache (`iocfat_media_readable`, iocfat_init and
 * the root `KFS_OP_STAT`). All protocol constants are private to this file.
 */

#include "kos/errno.h"
#include "driver.h"
#include "ioc.h"

#include "kos/fs.h"
#include "kos/object.h"
#include "kos/protocol.h"

/*
 * The read-path phase instrument: defined only in a KOS_IOC_PHASES build (the
 * measurement image), and the header's own note owns the clock.
 */
#include "ioc_phases.h"

/* --- FS2 protocol (private) ------------------------------------------- */

#define FS2_CMD_CAPS        0x30u
#define FS2_CMD_GENERATION  0x31u
#define FS2_CMD_RESET       0x32u
#define FS2_CMD_ROOT        0x33u
#define FS2_CMD_PUSH        0x34u
#define FS2_CMD_OPEN_RO     0x35u
#define FS2_CMD_READ        0x36u
#define FS2_CMD_CLOSE       0x37u
#define FS2_CMD_OPENDIR     0x38u
#define FS2_CMD_READDIR     0x39u
#define FS2_CMD_CLOSEDIR    0x3Au
#define FS2_CMD_STAT        0x3Bu
#define FS2_CMD_OPEN_RW     0x3Du
#define FS2_CMD_WRITE       0x3Eu
#define FS2_CMD_READ_RUN    0x45u
#define FS2_CMD_SYNC        0x3Fu
#define FS2_CMD_TRUNCATE    0x40u
#define FS2_CMD_UNLINK      0x41u
#define FS2_CMD_RENAME      0x42u
#define FS2_CMD_MKDIR       0x43u
#define FS2_CMD_RMDIR       0x44u
#define FS2_CMD_XFER_STATUS 0x06u

#define FS2_RSP_XFER_STATUS 0x86u

#define FS2_STATUS_OK           0x00u
#define FS2_STATUS_NOT_FOUND    0x40u
#define FS2_STATUS_END          0x41u
#define FS2_STATUS_EXISTS       0x42u
#define FS2_STATUS_BAD_NAME     0x43u
#define FS2_STATUS_READ_ONLY    0x44u
#define FS2_STATUS_NO_SPACE     0x45u
#define FS2_STATUS_NOT_DIR      0x46u
#define FS2_STATUS_IS_DIR       0x47u
#define FS2_STATUS_NO_HANDLE    0x48u
#define FS2_STATUS_STALE        0x49u
#define FS2_STATUS_RANGE        0x4Au
#define FS2_STATUS_NO_MEDIA     0x4Bu
#define FS2_STATUS_IO           0x4Eu

#define FS2_RSP_UNKNOWN_CMD     0xFEu

/*
 * DATA (payload) offsets inside a `struct kioc_frame`. The `IOC_OFF_*` names
 * in the firmware tree are mailbox offsets; the IOC class driver strips the
 * mailbox header, so these are DATA-relative.
 */
#define FS2_OFF_CAP_VERSION        0u
#define FS2_OFF_CAP_STATUS_VERSION 1u
#define FS2_OFF_CAP_FLAGS          2u
#define FS2_OFF_CAP_GENERATION     4u
#define FS2_OFF_CAP_CHUNK_MAX      8u
#define FS2_OFF_CAP_TOKEN_BYTES    13u
#define FS2_CAP_REPLY_LEN          14u
#define FS2_GENERATION_REPLY_LEN   4u

#define FS2_OFF_NAME        0u
#define FS2_OFF_OPEN_MODE   0u
#define FS2_OFF_OPEN_NAME   1u
#define FS2_OFF_TOKEN       0u
#define FS2_OFF_OFFSET      2u
#define FS2_OFF_LENGTH      6u
#define FS2_OFF_TRUNC_SIZE  2u
#define FS2_OFF_RENAME_FROM 0u
#define FS2_OFF_RENAME_TO   11u

#define FS2_OFF_OPEN_TOKEN  0u
#define FS2_OFF_OPEN_SIZE   2u
#define FS2_OPEN_REPLY_LEN  7u
#define FS2_DIR_REPLY_LEN   2u

#define FS2_OFF_DIRENT_NAME 0u
#define FS2_OFF_DIRENT_ATTR 11u
#define FS2_OFF_DIRENT_SIZE 12u
#define FS2_DIRENT_REPLY_LEN 16u
#define FS2_ATTR_DIR        0x10u

#define FS2_OFF_STAT_SIZE   0u
#define FS2_OFF_STAT_ATTR   4u
#define FS2_STAT_REPLY_LEN  5u

#define FS2_READY_LEN       8u
#define FS2_OFF_READY_ID    0u
#define FS2_OFF_READY_DIR   1u
#define FS2_OFF_READY_LEN   2u
#define FS2_OFF_READY_OFF   4u
#define FS2_DIR_MCU_TO_Z80  0x00u
#define FS2_DIR_Z80_TO_MCU  0x01u

#define FS2_OFF_DONE_STATUS 1u
#define FS2_DONE_MIN_DATA   2u

/*
 * CAPS v1 required values.
 */
#define FS2_CAP_VERSION        1u
#define FS2_CAP_STATUS_VERSION 1u
#define FS2_CAP_TOKEN_BYTES    2u
#define FS2_CAP_CHUNK_MIN      512u
#define FS2_CAP_READ_ONLY      0x0001u
#define FS2_CAP_READ_RUN       0x1000u

/* --- instance state --------------------------------------------------- */

#define IOCFAT_NAME_LEN      11u
#define IOCFAT_FILE_HANDLES  2u
#define IOCFAT_DIR_HANDLES   1u
#define IOCFAT_BLOCK_SIZE    512u
#define IOCFAT_PUSH_MAX      16u
#define IOCFAT_COMPONENT_MAX (IOCFAT_PUSH_MAX + 1u)

/*
 * The driver's one dependency: the IOC transport, manifest position 0.
 */
#define IOCFAT_DEP_IOC 0u

/*
 * Bound object identities presented to the nucleus: file slot i is object i +
 * 1; 0 is the filesystem-namespace root (no instance). The directory slot is
 * internal to one enumeration call.
 */
#define IOCFAT_FILE_OBJECT_MAX ((uint8_t)IOCFAT_FILE_HANDLES)

/*
 * Open decision table entry bits (`iocfat_open_table`).
 */
#define FS2_OPENF_RO       0x80u /* OPEN_RO (else OPEN_RW)                */
#define FS2_OPENF_TRUNC    0x40u /* UPDATE then FS2_TRUNCATE to zero      */
#define FS2_OPENF_FALLBACK 0x20u /* UPDATE then CREATE_NEW on NOT_FOUND   */
#define FS2_OPENF_INVALID  0xFFu

#define IOCFAT_H_WRITE 0x01u

/**
 * Private FILE slot: used owns token/generation, flags gate writes,
 * offset/size track logical cursor/extent, key joins read cache or uncached
 * ring and next is sequential hint. Assembly consumes pinned offsets;
 * close/reset ends ownership.
 */
struct iocfat_file {
	uint8_t used;
	uint8_t flags;
	uint16_t token;
	uint32_t generation;
	uint32_t offset; /* the bound instance's position */
	uint32_t size;
	uint8_t key;     /* cache identity: a file record, or uncached      */
	uint32_t next;   /* where the previous read ended (read-ahead cue)  */
};

/*
 * KFILE_OP_TRUNCATE: `payload[1..4]` is the new length. A length at or past
 * the current size is a no-op (FatFs truncation only shrinks); otherwise the
 * FS2 TRUNCATE, then the whole cache drops (the file's cached blocks would
 * otherwise serve bytes past the new end) and the position past the new end
 * clamps to it. The 32-bit work lives in iocfat_trunc.asm so the operation
 * fits the driver hot budget.
 */
extern int16_t iocfat_truncate_op(struct kos_ipc_frame *frame);

/*
 * The extending-write size note (iocfat_trunc.asm): the position becomes the
 * size when a write ends past it, so the truncate no-op rule sees the current
 * size.
 */
extern void iocfat_write_note(struct iocfat_file *handle);

/**
 * Private sole directory slot owning controller token and generation while
 * used. Enumeration may park it across calls; close clears used even on
 * transport failure.
 */
struct iocfat_dir {
	uint8_t used;
	uint16_t token;
	uint32_t generation;
};

/* --- the block cache -------------------------------------------------
 * Blocks of files opened read-only that fit it whole, kept in this
 * driver's bulk extent
 * (iocfat_cache.asm: driver-domain boot/bulk tier, reached only through the
 * nucleus's bulk copies): IOCFAT_CACHE_SLOTS slots of one block,
 * then IOCFAT_CACHE_FILES path records.  A file's identity is its path as
 * opened; the record also keeps the size its last open reported, and a
 * different size at a later open drops its blocks.  Every change made
 * through this driver - an open for writing, a write, an unlink or rename
 * - and every stale-media answer drops the whole cache, so an alias (the
 * same file under another spelling) can never serve old bytes.  A read
 * takes a block the cache holds straight from its slot (bulk_copy_out);
 * other blocks go through the reading handle's ring below, IOCFAT_RING_BLOCKS
 * / 2 consecutive blocks of one file in DRIVER_IO, which the bulk receive
 * fills and copy_out reads.  One ring per handle keeps two files read in
 * turn (a sound stream and a scene) from evicting each other's read-ahead.
 */
#if KOS_IOC_PHASES
/*
 * The measurement build carries its stamps in the same hot tier and reads one
 * block per miss, so its rings are a block each.
 */
#define IOCFAT_RING_BLOCKS    2u
#else
#define IOCFAT_RING_BLOCKS    4u
#endif
#define IOCFAT_CACHE_SLOTS    32u
#define IOCFAT_CACHE_FILES    8u
#define IOCFAT_CACHE_PATH     128u
#define IOCFAT_CACHE_PATHS_AT ((uint16_t)(IOCFAT_CACHE_SLOTS * \
					  IOCFAT_BLOCK_SIZE))
/*
 * Keys: 1..IOCFAT_CACHE_FILES a file record, IOCFAT_KEY_UNCACHED | slot an
 * instance whose blocks stay in the ring only, 0 nothing.
 */
#define IOCFAT_KEY_UNCACHED   0x80u
#define IOCFAT_SLOT_NONE      0xFFu

/**
 * Private cache identity record: canonical path/size and LRU stamp associate
 * nonzero key with retained read-only file. length 0 invalidates membership;
 * cache lifetime can outlive FILE handles.
 */
struct iocfat_cfile {
	uint8_t length; /* the path's length; 0 = free */
	uint16_t hash;
	uint32_t size;
	uint16_t stamp;
};

/**
 * Private bulk-cache slot metadata: nonzero key/block identifies valid
 * 512-byte content and stamp drives replacement. Invalidated before
 * reuse/mutation; array order matches bulk extent offsets.
 */
struct iocfat_cslot {
	uint8_t key;    /* the file record's key; 0 = free */
	uint16_t valid;
	uint32_t block; /* the block's file offset */
	uint16_t stamp;
};

/**
 * Private permanent FS instance: mounted/read_only/generation plus two FILE
 * and one directory slots. Init zeroes entire record; controller media
 * generation invalidates borrowed tokens/caches.
 */
struct iocfat_instance {
	struct iocfat_file files[IOCFAT_FILE_HANDLES];
	struct iocfat_dir dirs[IOCFAT_DIR_HANDLES];
	uint32_t generation;
	uint8_t mounted;
	uint8_t read_only;
};

/**
 * Singleton mutable filesystem state, serialized by nonreentrant endpoint.
 * Controller token ownership is represented in its slots; init and
 * media-generation checks govern lifetime.
 */
struct iocfat_instance iocfat;

/**
 * Driver-owned borrowed fixed bootstrap API pointer, initialized before
 * dispatch/IRQ use and retained for image lifetime.
 */
const struct driver_api *iocfat_api;
/**
 * Copied required IOC dependency number; init returns fatal 1 when 0. All wire
 * requests use bootstrap callbacks through this endpoint.
 */
uint8_t iocfat_ioc;   /* the host-resolved IOC endpoint               */
/**
 * Service admission latch published only after CAPS and actual media read
 * proof;0 causes ENODEV for every dispatch. No automatic remount is
 * implemented.
 */
static uint8_t iocfat_ready; /* CAPS and the root probe succeeded            */
/**
 * Capability flag allowing controller multi-packet READ_RUN; set from CAPS and
 * consumed by read path, optional measurement can force single mode.
 */
uint8_t iocfat_run;   /* CAPS offers FS2_READ_RUN                       */
/**
 * Read-path invalidation marker: ring was repurposed or cache invalidated.
 * Assembly uses it to discard speculative sequential data.
 */
uint8_t iocfat_ring_lost; /* a change dropped the rings since a fill */
/**
 * Shared synchronous IPC envelope for IOC command/transfer handshake,
 * overwritten on each serialized request; no caller pointer ownership.
 */
struct kos_ipc_frame iocfat_frame;
/**
 * Serialized FS2 request scratch with command/status/length/data consumed by
 * assembly exchange; no concurrent operation lifetime.
 */
struct kioc_frame iocfat_request;
/**
 * Serialized controller reply copied from staged IOC buffer; next exchange
 * overwrites type/status/length/data.
 */
struct kioc_frame iocfat_reply;
/**
 * Shared eleven-byte packed 8.3 leaf scratch, overwritten during validated
 * path resolution.
 */
static uint8_t iocfat_name[IOCFAT_NAME_LEN];
/**
 * Second eleven-byte packed leaf for rename; preserved across resolving
 * old/new parent comparison only within serialized call.
 */
static uint8_t iocfat_name2[IOCFAT_NAME_LEN];
/*
 * The read-ahead rings, also the write and enumeration staging, in DRIVER_IO
 * (8000h-BFFFh): one ring per file handle slot, the two halves of iocfat_ring.
 * Their state is iocfat_read.asm's: the current ring (the reading handle's) at
 * fixed addresses, the other kept beside it; the path buffer's address is
 * captured once, as a word.
 */
#define IOCFAT_RING_HALF (IOCFAT_RING_BLOCKS / 2u)
/**
 * Driver-owned two-half sequential read/write staging ring. Read metadata
 * determines valid ranges; namespace/write reuse invalidates it. Initialized
 * runtime addresses are shared with assembly, no caller pointer retained.
 */
static uint8_t iocfat_ring[IOCFAT_RING_BLOCKS * IOCFAT_BLOCK_SIZE];
/**
 * Runtime relocated address of ring half 0; initialized before assembly
 * transfer paths.
 */
extern uint16_t iocfat_ring_address;  /* the current ring's half        */
/**
 * Runtime relocated address of ring half 1 at ring+halfcapacity; shared with
 * assembly ring selection.
 */
extern uint16_t iocfat_ring1_address; /* the other one's                */
/*
 * Both rings forget their blocks; the ring of `key` forgets its blocks.
 */
extern void iocfat_ring_drop(void);
extern void iocfat_ring_forget(uint8_t key);
/**
 * Permanent driver cache-identity storage; runtime iocfat_cfiles pointer
 * avoids fragmented relocations. Initialization invalidates all records.
 */
static struct iocfat_cfile iocfat_cfile_table[IOCFAT_CACHE_FILES];
/**
 * Permanent driver bulk-cache metadata storage; runtime pointer initialized
 * before cache use, key 0 invalid.
 */
static struct iocfat_cslot iocfat_cslot_table[IOCFAT_CACHE_SLOTS];
/**
 * Wrapping 16-bit LRU stamp clock owned by serialized cache routines; age
 * comparisons/rebase are assembly implementation details.
 */
uint16_t iocfat_clock;
/**
 * Permanent canonical-path scratch for cache identity comparisons/copy;
 * runtime pointer initialized after relocation.
 */
static uint8_t iocfat_pathbuf_storage[IOCFAT_CACHE_PATH];
/**
 * Runtime logical address of path scratch supplied to assembly; valid for
 * driver image lifetime.
 */
uint16_t iocfat_pathbuf_address;
/**
 * Runtime relocated pointer to cache identity table; no ownership transfer or
 * separate allocation.
 */
struct iocfat_cfile *iocfat_cfiles;
/**
 * Runtime relocated pointer to bulk-cache metadata table; key 0 marks invalid
 * content.
 */
struct iocfat_cslot *iocfat_cslots;
/**
 * Runtime relocated pointer to canonical-path scratch; overwritten by next
 * serialized cache operation.
 */
uint8_t *iocfat_pathbuf;

#if KOS_IOC_PHASES
/**
 * --- read-path phase instrument (drivers/include/ioc_phases.h) -------- The
 * measurement build's own table - the phases this driver owns (entry, cache
 * answer, staging copy, the copy back to the caller, return) - and the IOC
 * driver's table, whose driver-domain address every command reply carries in
 * `payload[5..6]` beside the staged frame and the bulk buffer. The
 * delimiters are here: this driver knows when a read begins, so it clears
 * both masks then (a cache hit then has no transport phases at all), and
 * KFILE_OP_PHASES merges the peer's stamps into this one. No shipped image
 * compiles a byte of this.
 */
static struct kfile_phases iocfat_phases;
/**
 * Optional borrowed IOC phase-table address published by latest command;0
 * absent. Same driver domain keeps peer visible; generation is
 * measurement-read lifetime, not allocation.
 */
uint16_t iocfat_phase_peer; /* set by iocfat_read.asm's exchange */
/**
 * Optional measurement control forcing single-packet reads; updated by PHASES
 * request, consumed by assembly read selection.
 */
static uint8_t iocfat_phase_single;

/**
 * Optional measurement stamp into IOCFAT-owned table for caller-valid phase
 * id. Serialized read operation owns table; counter pair validity/parity
 * follows ioc_phases_stamp.
 */
static void iocfat_phase_note(uint8_t phase)
{
	ioc_phases_stamp(&iocfat_phases, phase);
}

/**
 * Optional measurement clears local valid/flags/path then clears peer valid
 * mask when address nonzero. Peer is borrowed same-domain IOC table; caller
 * serializes current read and no other exchange may repurpose address. Elapsed
 * bytes behind cleared bits remain stale.
 */
static void iocfat_phase_begin(void)
{
	ioc_phases_clear(&iocfat_phases);
	if (iocfat_phase_peer != 0u) {
		((struct kfile_phases *)iocfat_phase_peer)->valid = 0u;
	}
}

/**
 * Optional measurement stamp into IOCFAT-owned table for caller-valid phase
 * id. Serialized read operation owns table; counter pair validity/parity
 * follows ioc_phases_stamp.
 */
void iocfat_phase_mark(uint8_t phase)
{
	iocfat_phase_note(phase);
}

/**
 * Optional measurement set cache-hit flag from held and stamp CACHE. Shared
 * table belongs to current serialized read; no cache contents or ownership
 * change.
 */
void iocfat_phase_cache(uint8_t held)
{
	iocfat_phases.flags = (uint8_t)
		((held != 0u) ? KFILE_PHASE_FLAG_CACHE_HIT : 0u);
	iocfat_phase_note(KFILE_PHASE_CACHE);
}
#endif

static void iocfat_zero_instance(void);
static int iocfat_leaf_op(const char *path, uint8_t count, uint8_t command);
static int iocfat_dir_open(const char *path, uint8_t count,
			   struct iocfat_dir **out);
static int iocfat_dir_read(struct iocfat_dir *dir, struct kfs_dirent *out);
static int iocfat_dir_close(struct iocfat_dir *dir);
static int iocfat_media_readable(void);
static int iocfat_file_open(const char *path, uint16_t flags, uint8_t *object,
			    uint32_t *size);
static int iocfat_file_close(uint8_t object);
struct iocfat_file *iocfat_file_get(uint8_t object);

/**
 * Decode two borrowed readable bytes little-endian; no bounds/alignment checks
 * or ownership transfer.
 */
static uint16_t iocfat_get16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

/**
 * Decode four borrowed readable bytes little-endian; no alignment, bounds or
 * ownership checks and no state mutation.
 */
static uint32_t iocfat_get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/**
 * Write value little-endian into two writable borrowed bytes; caller validates
 * capacity and mapping lifetime.
 */
static void iocfat_put16(uint8_t *p, uint16_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
}

/**
 * Write value little-endian into four writable borrowed bytes; caller
 * validates capacity and mapping lifetime.
 */
static void iocfat_put32(uint8_t *p, uint32_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

/**
 * Copy n borrowed src bytes to writable dst using driver block-copy primitive.
 * Caller validates nonoverlapping extents/visibility; zero n does nothing and
 * no failure is reported.
 */
static void iocfat_copy(uint8_t *dst, const uint8_t *src, uint16_t n)
{
	kos_block_copy(dst, src, n);
}


static uint16_t iocfat_addr(const uint8_t *payload);
/* --- transport -------------------------------------------------------- */

/**
 * Decode little-endian logical pointer from two readable payload bytes; caller
 * provides visible nucleus workspace spelling and guarantees lifetime through
 * dispatch. No address validation or pointer ownership transfer.
 */
static uint16_t iocfat_addr(const uint8_t *payload)
{
	return (uint16_t)((uint16_t)payload[0] |
			  ((uint16_t)payload[1] << 8));
}

/*
 * One command exchange with the resident IOC driver (iocfat_read.asm): 0 or a
 * negative transport error; the reply is left in `iocfat_reply`.
 */
int iocfat_exchange(uint8_t type, uint8_t length);

/**
 * Immutable contiguous FS2-status to positive errno lookup; special
 * OK/NO_HANDLE and unknown codes handled outside table.
 */
static const uint8_t iocfat_status_table[] = {
	0x05u, /* NOT_FOUND -> ENOENT  */
	0x0Au, /* END       -> EIO    (never mapped here) */
	0x10u, /* EXISTS    -> EEXIST */
	0x02u, /* BAD_NAME  -> EINVAL */
	0x14u, /* READ_ONLY -> EROFS  */
	0x06u, /* NO_SPACE  -> ENOSPC */
	0x11u, /* NOT_DIR   -> ENOTDIR*/
	0x12u, /* IS_DIR    -> EISDIR */
	0x17u, /* NO_HANDLE -> EMFILE (fallback) */
	0x15u, /* STALE     -> ESTALE */
	0x02u, /* RANGE     -> EINVAL */
	0x03u, /* NO_MEDIA  -> ENODEV */
	0x0Au, /* TRANSPORT -> EIO    */
	0x0Au, /* UNKNOWN_WRITE -> EIO */
	0x0Au  /* IO        -> EIO    */
};

/**
 * Translate FS2 status to native negative errno; OK 0, NO_HANDLE maps EMFILE
 * for open allocation or ESTALE otherwise, defined status table maps
 * contiguous errors, unknown EIO. No mutation or transport validation.
 */
int iocfat_map_status(uint8_t status, uint8_t no_handle_emfile)
{
	const uint8_t *table = iocfat_status_table;

	if (status == FS2_STATUS_OK) {
		return 0;
	}
	if (status == FS2_STATUS_NO_HANDLE) {
		return (no_handle_emfile != 0u) ? (-KOS_EMFILE) : (-KOS_ESTALE);
	}
	if (status >= FS2_STATUS_NOT_FOUND && status <= FS2_STATUS_IO) {
		return -(int)table[status - FS2_STATUS_NOT_FOUND];
	}
	return (-KOS_EIO);
}

/* --- cache ------------------------------------------------------------ */

/**
 * Invalidate all cached-file length markers/block keys and both rings, mark
 * ring lost and assign uncached keys to open FILE slots. Positions/tokens stay
 * owned; subsequent reads use rings until reopen. No bulk clearing or
 * controller I/O; serialized singleton mutation.
 */
void iocfat_cache_drop_all(void)
{
	uint8_t i;

	for (i = 0u; i < (uint8_t)IOCFAT_CACHE_FILES; ++i) {
		iocfat_cfiles[i].length = 0u;
	}
	for (i = 0u; i < (uint8_t)IOCFAT_CACHE_SLOTS; ++i) {
		iocfat_cslots[i].key = 0u;
	}
	for (i = 0u; i < (uint8_t)IOCFAT_FILE_HANDLES; ++i) {
		iocfat.files[i].key = (uint8_t)(IOCFAT_KEY_UNCACHED | i);
	}
	iocfat_ring_drop();
	iocfat_ring_lost = 1u;
}

/**
 * Invalidate every bulk-slot metadata key matching key and forget matching
 * ring; cached-file identity remains. No payload zeroing/controller call.
 * Caller serializes metadata lifetime before replacing underlying contents.
 */
void iocfat_cache_drop_key(uint8_t key)
{
	uint8_t i;

	for (i = 0u; i < (uint8_t)IOCFAT_CACHE_SLOTS; ++i) {
		if (iocfat_cslots[i].key == key) {
			iocfat_cslots[i].key = 0u;
		}
	}
	iocfat_ring_forget(key);
}

uint8_t iocfat_cache_file(const char *path, const uint32_t *size);
#if defined(__SDCC)
_Static_assert(sizeof(struct iocfat_cfile) == 9 &&
	       __builtin_offsetof(struct iocfat_cfile, hash) == 1 &&
	       __builtin_offsetof(struct iocfat_cfile, size) == 3 &&
	       __builtin_offsetof(struct iocfat_cfile, stamp) == 7,
	       "iocfat_cfile.asm CF_*");
_Static_assert(IOCFAT_CACHE_FILES == 8u && IOCFAT_CACHE_PATH == 128u &&
	       IOCFAT_CACHE_PATHS_AT == 0x4000u,
	       "iocfat_cfile.asm CF_FILES/CF_PATH/CF_PATHS_AT_HI");
_Static_assert(__builtin_offsetof(struct driver_api, bulk_read) == 8 &&
	       __builtin_offsetof(struct driver_api, bulk_write) == 10,
	       "iocfat_cfile.asm API_BULK_*");
#endif /* __SDCC */

/**
 * Return 1 for permitted printable 8.3 character c,0 for
 * space/control/non-ASCII or DOS reserved punctuation. Dot is parsed
 * separately by packer; no mutation or locale behavior.
 *
 * Implementation walkthrough:
 * 1. Reject nonprintable/space bytes before DOS punctuation classification.
 * 2. Reject reserved punctuation; remaining printable characters are accepted.
 */
static uint8_t iocfat_legal(uint8_t c)
{
	/*
	 * Phase 1 — Reject nonprintable/space bytes before DOS punctuation
	 * classification.
	 */
	if (c < 0x21u || c > 0x7Eu) {
		return 0u;
	}
	/*
	 * Phase 2 — Reject reserved punctuation; remaining printable characters are
	 * accepted.
	 */
	switch (c) {
	case '"': case '*': case '+': case ',': case ':': case ';':
	case '<': case '=': case '>': case '?': case '[': case '\\':
	case ']': case '|': case '~':
		return 0u;
	default:
		return 1u;
	}
}

/**
 * Validate one borrowed path component up to slash/NUL and optionally pack
 * uppercase space-padded 11-byte 8.3 name into out. Return consumed source
 * length or FFFFh for illegal/empty/overlong/double-dot/trailing-dot form.
 * NULL out performs validation only; nonnull output may already be partially
 * filled on refusal. Caller owns readable source and writable 11 bytes.
 *
 * Implementation walkthrough:
 * 1. Optionally seed eleven output bytes with spaces; refusal may leave
 * partial packing.
 * 2. Parse one component with one dot, legal ASCII folding and separate 8/3
 * bounds.
 * 3. Refuse empty base or trailing dot, then return consumed source length.
 */
static uint16_t iocfat_pack(const char *scan, uint8_t *out)
{
	uint16_t base = 0;
	uint16_t ext = 8;
	uint16_t i = 0;
	uint8_t seen_dot = 0;

	/*
	 * Phase 1 — Optionally seed eleven output bytes with spaces; refusal may
	 * leave partial packing.
	 */
	if (out != (uint8_t *)0) {
		uint8_t k;

		for (k = 0u; k < (uint8_t)IOCFAT_NAME_LEN; ++k) {
			out[k] = ' ';
		}
	}
	/*
	 * Phase 2 — Parse one component with one dot, legal ASCII folding and
	 * separate 8/3 bounds.
	 */
	for (;;) {
		uint8_t c = (uint8_t)scan[i];

		if (c == '\0' || c == '/') {
			break;
		}
		if (c == '.') {
			if (seen_dot != 0u || base == 0u) {
				return 0xFFFFu;
			}
			seen_dot = 1u;
			++i;
			continue;
		}
		if (!iocfat_legal(c)) {
			return 0xFFFFu;
		}
		if (c >= 'a' && c <= 'z') {
			c = (uint8_t)(c - ('a' - 'A'));
		}
		if (seen_dot == 0u) {
			if (base >= 8u) {
				return 0xFFFFu;
			}
			if (out != (uint8_t *)0) {
				out[base] = c;
			}
			++base;
		} else {
			if (ext >= IOCFAT_NAME_LEN) {
				return 0xFFFFu;
			}
			if (out != (uint8_t *)0) {
				out[ext] = c;
			}
			++ext;
		}
		++i;
	}
	/*
	 * Phase 3 — Refuse empty base or trailing dot, then return consumed source
	 * length.
	 */
	if (base == 0u || (seen_dot != 0u && ext == 8u)) {
		return 0xFFFFu;
	}
	return i;
}

/**
 * Validate borrowed absolute 8.3 path and depth, optionally pack selected
 * index into 11-byte out. Return 0 or negative EINVAL; write nonnull count
 * only on complete success. out may be NULL for validation and can be
 * partially packed on later failure. Root count 0 accepted, trailing slash
 * rejected; no controller I/O.
 *
 * Implementation walkthrough:
 * 1. Require absolute path before component traversal.
 * 2. Validate each 8.3 component and optional selected output; reject trailing
 * slash/depth excess.
 * 3. Publish count only after complete path validation; negative return
 * carries errors.
 */
static int iocfat_walk(const char *path, uint8_t index, uint8_t *out,
		       uint8_t *count)
{
	const char *scan;
	uint8_t n = 0;

	/*
	 * Phase 1 — Require absolute path before component traversal.
	 */
	if (path == (const char *)0 || path[0] != '/') {
		return (-KOS_EINVAL);
	}
	scan = path + 1;
	/*
	 * Phase 2 — Validate each 8.3 component and optional selected output; reject
	 * trailing slash/depth excess.
	 */
	while (scan[0] != '\0') {
		uint16_t length;

		if (n >= (uint8_t)IOCFAT_COMPONENT_MAX) {
			return (-KOS_EINVAL);
		}
		length = iocfat_pack(scan, (n == index) ? out : (uint8_t *)0);
		if (length == 0xFFFFu) {
			return (-KOS_EINVAL);
		}
		++n;
		scan += length;
		if (scan[0] == '/') {
			if (scan[1] == '\0') {
				return (-KOS_EINVAL); /* no trailing slash */
			}
			++scan;
		} else if (scan[0] != '\0') {
			return (-KOS_EINVAL);
		}
	}
	/*
	 * Phase 3 — Publish count only after complete path validation; negative
	 * return carries errors.
	 */
	*count = n;
	return 0;
}

/**
 * Use already validated path/count to issue ROOT and PUSH each parent,
 * optionally pack leaf into shared name. Return first transport/mapped
 * status,0 complete. count/leaf must agree with path; packer errors ignored
 * under validated precondition. Controller traversal is mutable session state
 * and not persisted across calls.
 */
static int iocfat_resolve(const char *path, uint8_t count, uint8_t leaf)
{
	const char *scan = path + 1;
	uint8_t pack_leaf = (uint8_t)((leaf != 0u && count != 0u) ? 1u : 0u);
	uint8_t pushes = (uint8_t)(count - pack_leaf);
	uint8_t i;
	int result;

	result = iocfat_exchange(FS2_CMD_ROOT, 0u);
	if (result != 0) {
		return result;
	}
	result = iocfat_map_status(iocfat_reply.status, 0u);
	if (result != 0) {
		return result;
	}
	for (i = 0u; i < pushes; ++i) {
		scan += iocfat_pack(scan, iocfat_name) + 1u;
		iocfat_copy(&iocfat_request.data[FS2_OFF_NAME], iocfat_name,
			    IOCFAT_NAME_LEN);
		result = iocfat_exchange(FS2_CMD_PUSH, IOCFAT_NAME_LEN);
		if (result != 0) {
			return result;
		}
		result = iocfat_map_status(iocfat_reply.status, 0u);
		if (result != 0) {
			return result;
		}
	}
	if (pack_leaf != 0u) {
		(void)iocfat_pack(scan, iocfat_name);
	}
	return 0;
}

/* --- handle pools ----------------------------------------------------- */

/**
 * Reserve first unused of two FILE slots and return object 1/2, or 0 full.
 * Caller fills token/generation/flags/position/cache key or clears used on
 * failure; no controller allocation here.
 */
static uint8_t iocfat_file_alloc(void)
{
	if (iocfat.files[0].used == 0u) {
		iocfat.files[0].used = 1u;
		return 1u;
	}
	if (iocfat.files[1].used == 0u) {
		iocfat.files[1].used = 1u;
		return 2u;
	}
	return 0u;
}

/**
 * Return borrowed live FILE slot only for object 1/2 with used set, otherwise
 * NULL. Slot expires on close/reset; generation must be checked separately
 * before controller use.
 */
struct iocfat_file *iocfat_file_get(uint8_t object)
{
	if (object == 1u && iocfat.files[0].used != 0u) {
		return &iocfat.files[0];
	}
	if (object == 2u && iocfat.files[1].used != 0u) {
		return &iocfat.files[1];
	}
	return (struct iocfat_file *)0;
}

/**
 * Reserve sole free directory slot and return pointer, else NULL. Caller fills
 * token/generation or clears used on refusal; no controller allocation here.
 */
static struct iocfat_dir *iocfat_dir_alloc(void)
{
	if (iocfat.dirs[0].used == 0u) {
		iocfat.dirs[0].used = 1u;
		return &iocfat.dirs[0];
	}
	return (struct iocfat_dir *)0;
}

/**
 * Compare nonnull file generation to mounted media generation. Mismatch
 * invalidates all caches and returns ESTALE; matching returns 0. Does not
 * release file slot or controller token.
 */
int iocfat_file_generation(struct iocfat_file *file)
{
	if (file->generation != iocfat.generation) {
		iocfat_cache_drop_all();
		return (-KOS_ESTALE);
	}
	return 0;
}

/* --- bulk transfer ---------------------------------------------------- */

/*
 * One FS2 data transfer (iocfat_read.asm): the FS2_READ/FS2_READ_RUN/
 * FS2_WRITE command, READY validation and the matching bulk phase, straight
 * into or out of `data`. The transferred byte count (0 for an end-of-file
 * read), or a negative error.
 */
int iocfat_transfer(uint8_t command, uint16_t token, uint32_t offset,
		    uint16_t length, uint8_t *data);

/**
 * Immutable 16-entry decision table for masked WRITE/CREATE/EXCL/TRUNC nibble.
 * Encodes read-only/update/create/fallback/truncate or invalid; runtime
 * pointer avoids fragmented relocation.
 */
static const uint8_t iocfat_open_table[16] = {
	FS2_OPENF_RO, 0x00u, FS2_OPENF_INVALID, FS2_OPENF_FALLBACK,
	FS2_OPENF_INVALID, FS2_OPENF_INVALID, FS2_OPENF_INVALID, 0x01u,
	FS2_OPENF_INVALID, FS2_OPENF_TRUNC, FS2_OPENF_INVALID, 0x02u,
	FS2_OPENF_INVALID, FS2_OPENF_INVALID, FS2_OPENF_INVALID, 0x01u
};
/**
 * Runtime relocated pointer to immutable 16-entry open-mode decision table
 * indexed by masked flag nibble.
 */
static const uint8_t *iocfat_open_decisions; /* captured at init */

/**
 * Resolve validated parent/leaf and issue OPEN_RO/RW. Return transport/mapped
 * status or EIO malformed reply; STALE invalidates caches. Optional TRUNC
 * sends shrink 0, attempts CLOSE on refusal ignoring close status. Writable
 * successful open invalidates caches. token_out/size_out are nonnull outputs
 * written only after full success; an invalid successful-open reply can leave
 * controller token unclosed.
 *
 * Implementation walkthrough:
 * 1. Resolve validated parent and send leaf open request.
 * 2. Decode returned token/size before optional truncate.
 * 3. On truncate refusal attempt token close; no acknowledged cleanup
 * guarantee.
 * 4. Publish outputs only after success; writable open invalidates cache.
 */
static int iocfat_open_send(const char *path, uint8_t count, uint8_t entry,
			    uint16_t *token_out, uint32_t *size_out)
{
	uint16_t token;
	uint32_t file_size;
	int result;

	/*
	 * Phase 1 — Resolve validated parent and send leaf open request.
	 */
	result = iocfat_resolve(path, count, 1u); /* leaf in iocfat_name */
	if (result != 0) {
		return result;
	}
	if ((entry & FS2_OPENF_RO) != 0u) {
		iocfat_copy(&iocfat_request.data[FS2_OFF_NAME], iocfat_name,
			    IOCFAT_NAME_LEN);
		result = iocfat_exchange(FS2_CMD_OPEN_RO, IOCFAT_NAME_LEN);
	} else {
		iocfat_request.data[FS2_OFF_OPEN_MODE] = entry & 0x03u;
		iocfat_copy(&iocfat_request.data[FS2_OFF_OPEN_NAME],
			    iocfat_name, IOCFAT_NAME_LEN);
		result = iocfat_exchange(FS2_CMD_OPEN_RW,
					 (uint8_t)(1u + IOCFAT_NAME_LEN));
	}
	if (result != 0) {
		return result;
	}
	if (iocfat_reply.status == FS2_STATUS_STALE) {
		iocfat_cache_drop_all();
		return (-KOS_ESTALE);
	}
	result = iocfat_map_status(iocfat_reply.status, 1u);
	if (result != 0) {
		return result;
	}
	if (iocfat_reply.length != FS2_OPEN_REPLY_LEN) {
		return (-KOS_EIO);
	}
	/*
	 * Phase 2 — Decode returned token/size before optional truncate.
	 */
	token = iocfat_get16(&iocfat_reply.data[FS2_OFF_OPEN_TOKEN]);
	file_size = iocfat_get32(&iocfat_reply.data[FS2_OFF_OPEN_SIZE]);
	/*
	 * Phase 3 — On truncate refusal attempt token close; no acknowledged cleanup
	 * guarantee.
	 */
	if ((entry & FS2_OPENF_TRUNC) != 0u) {
		/*
		 * TRUNC without CREATE: UPDATE, then TRUNCATE to zero.
		 */
		iocfat_put16(&iocfat_request.data[FS2_OFF_TOKEN], token);
		iocfat_put32(&iocfat_request.data[FS2_OFF_TRUNC_SIZE], 0u);
		result = iocfat_exchange(FS2_CMD_TRUNCATE, 6u);
		if (result == 0) {
			result = iocfat_map_status(iocfat_reply.status, 0u);
		}
		if (result != 0) {
			/*
			 * Close the just-opened handle so no slot leaks.
			 */
			iocfat_put16(&iocfat_request.data[FS2_OFF_TOKEN],
				     token);
			(void)iocfat_exchange(FS2_CMD_CLOSE, 2u);
			return result;
		}
		file_size = 0u;
	}
	if ((entry & FS2_OPENF_RO) == 0u) {
		/*
		 * A create/truncate may have changed any cached block.
		 */
		iocfat_cache_drop_all();
	}
	/*
	 * Phase 4 — Publish outputs only after success; writable open invalidates
	 * cache.
	 */
	*token_out = token;
	*size_out = file_size;
	return 0;
}
/* --- files ------------------------------------------------------------ */

/**
 * Validate borrowed path/open-mode table/media permissions, reserve local FILE
 * slot then open controller (optional create fallback). Return 0 or
 * path/EROFS/EMFILE/transport/status error; clear local used on failure. On
 * success publish object/size outputs and token/generation/position, joining
 * whole-file read cache when eligible. Caller owns handle until close; shared
 * path remains visible during calls.
 *
 * Implementation walkthrough:
 * 1. Validate path/open mode and media permissions before reserving local file
 * slot.
 * 2. Reserve slot before controller open; release local used flag on any
 * refusal.
 * 3. Commit token/generation/position and join reusable read-only cache or
 * uncached ring.
 */
static int iocfat_file_open(const char *path, uint16_t flags, uint8_t *object,
			    uint32_t *size)
{
	struct iocfat_file *slot;
	uint8_t entry;
	uint8_t count = 0u;
	uint8_t read_only;
	uint8_t id;
	uint16_t token = 0u;
	uint32_t file_size = 0u;
	int result;

	/*
	 * Phase 1 — Validate path/open mode and media permissions before reserving
	 * local file slot.
	 */
	result = iocfat_walk(path, 0xFFu, (uint8_t *)0, &count);
	if (result != 0) {
		return result;
	}
	if (count == 0u) {
		return (-KOS_EISDIR); /* the root is a directory */
	}
	/*
	 * Own-array bound: the table has 16 entries and the index is masked.
	 */
	{
		entry = iocfat_open_decisions[(uint8_t)((flags >> 1) & 0x0Fu)];
	}
	if (entry == FS2_OPENF_INVALID) {
		return (-KOS_EINVAL);
	}
	read_only = (uint8_t)((entry & FS2_OPENF_RO) != 0u ? 1u : 0u);
	if (read_only == 0u && iocfat.read_only != 0u) {
		return (-KOS_EROFS);
	}
	/*
	 * Phase 2 — Reserve slot before controller open; release local used flag on
	 * any refusal.
	 */
	id = iocfat_file_alloc();
	if (id == 0u) {
		return (-KOS_EMFILE);
	}
	slot = iocfat_file_get(id);
	result = iocfat_open_send(path, count, entry, &token, &file_size);
	if (result == (-KOS_ENOENT) && (entry & FS2_OPENF_FALLBACK) != 0u) {
		result = iocfat_open_send(path, count, 0x01u, &token,
					  &file_size);
	}
	if (result != 0) {
		slot->used = 0u;
		return result;
	}
	/*
	 * Phase 3 — Commit token/generation/position and join reusable read-only
	 * cache or uncached ring.
	 */
	slot->token = token;
	slot->generation = iocfat.generation;
	slot->flags = (read_only != 0u) ? 0u : IOCFAT_H_WRITE;
	slot->offset = 0u;
	slot->size = file_size;
	slot->next = 0u;
	/*
	 * A read-only open of a file the cache can hold whole joins it under its
	 * path. A larger file would only cycle through the slots (a stream is read
	 * once), paying the store and the slot scans on every block for no later hit,
	 * so it reads through the ring alone, as a writable open does - that one has
	 * just dropped the cache (iocfat_open_send).
	 */
	slot->key = (read_only != 0u &&
		     file_size <= (uint32_t)IOCFAT_CACHE_SLOTS *
				  IOCFAT_BLOCK_SIZE)
		? iocfat_cache_file(path, &file_size) : 0u;
	if (slot->key == 0u) {
		slot->key = (uint8_t)(IOCFAT_KEY_UNCACHED | (uint8_t)(id - 1u));
	}
	*object = id;
	*size = file_size;
	return 0;
}

/**
 * Validate object, forget uncached ring, reject stale generation while
 * clearing slot; otherwise attempt SYNC then CLOSE and clear used regardless.
 * SYNC result is overwritten by CLOSE; return only final close
 * transport/status result. Cached file data may outlive read-only handle.
 *
 * Implementation walkthrough:
 * 1. Validate local object before ring/token use.
 * 2. Forget uncached ring and clear stale local slot without controller close.
 * 3. Attempt SYNC then CLOSE; close overwrites sync result.
 * 4. Release local ownership regardless of final controller acknowledgment.
 */
static int iocfat_file_close(uint8_t object)
{
	struct iocfat_file *handle = iocfat_file_get(object);
	int result = 0;

	/*
	 * Phase 1 — Validate local object before ring/token use.
	 */
	if (handle == (struct iocfat_file *)0) {
		return (-KOS_EINVAL);
	}
	/*
	 * A cached file's blocks outlive the instance; an uncached instance's ring
	 * would be read by the next open of its slot.
	 */
	/*
	 * Phase 2 — Forget uncached ring and clear stale local slot without
	 * controller close.
	 */
	if ((handle->key & IOCFAT_KEY_UNCACHED) != 0u) {
		iocfat_ring_forget(handle->key);
	}
	if (iocfat_file_generation(handle) != 0) {
		handle->used = 0u;
		return (-KOS_ESTALE);
	}
	/*
	 * close is SYNC then CLOSE.
	 */
	iocfat_put16(&iocfat_request.data[FS2_OFF_TOKEN], handle->token);
	/*
	 * Phase 3 — Attempt SYNC then CLOSE; close overwrites sync result.
	 */
	result = iocfat_exchange(FS2_CMD_SYNC, 2u);
	iocfat_put16(&iocfat_request.data[FS2_OFF_TOKEN], handle->token);
	result = iocfat_exchange(FS2_CMD_CLOSE, 2u);
	if (result == 0 && iocfat_reply.status != FS2_STATUS_OK) {
		result = iocfat_map_status(iocfat_reply.status, 0u);
	}
	/*
	 * Phase 4 — Release local ownership regardless of final controller
	 * acknowledgment.
	 */
	handle->used = 0u;
	return result;
}

/*
 * The read path (iocfat_read.asm). iocfat_read is KFILE_OP_READ's body: the
 * read's leading whole blocks of an uncached file go straight from the card
 * into the caller's buffer while the nucleus lends it (borrow: page 0 on Mk2)
 * and the handle's ring does not hold them - no ring, no copy - and the rest
 * through iocfat_file_read, which serves the bytes from the handle's ring (one
 * copy_out per run of consecutive blocks) or from a cache slot (one
 * bulk_copy_out per block the ring does not hold) and otherwise refills the
 * ring: the blocks the request needs, or the whole ring when the read
 * continues where the previous one ended (read-ahead). Both advance the
 * position past what was delivered and return the count or a negative error.
 * The read-path measurement build calls iocfat_file_read itself (never lent).
 */
int iocfat_read(struct iocfat_file *handle, uint16_t len, uint8_t desc,
		uint16_t at);
/**
 * The bytes the read delivered so far: iocfat_file_read counts on from them
 * (iocfat_read zeroes it on entry).
 */
extern uint16_t iocfat_read_done;
int iocfat_file_read(struct iocfat_file *handle, uint16_t len,
		     uint8_t desc, uint16_t at);
#if defined(__SDCC)
_Static_assert(sizeof(struct iocfat_file) == 21 &&
	       __builtin_offsetof(struct iocfat_file, token) == 2 &&
	       __builtin_offsetof(struct iocfat_file, offset) == 8 &&
	       __builtin_offsetof(struct iocfat_file, size) == 12 &&
	       __builtin_offsetof(struct iocfat_file, key) == 16 &&
	       __builtin_offsetof(struct iocfat_file, next) == 17 &&
	       __builtin_offsetof(struct iocfat_instance, files) == 0 &&
	       sizeof(struct iocfat_cslot) == 9 &&
	       __builtin_offsetof(struct iocfat_cslot, valid) == 1 &&
	       __builtin_offsetof(struct iocfat_cslot, block) == 3 &&
	       __builtin_offsetof(struct iocfat_cslot, stamp) == 7 &&
	       IOCFAT_CACHE_SLOTS == 32u && IOCFAT_FILE_HANDLES == 2u &&
	       __builtin_offsetof(struct kos_ipc_frame, payload) == 6 &&
	       KIOC_COMMAND_READ_CAPACITY == 20u &&
	       KIOC_COMMAND_READ_BUFFER == 22u &&
	       KIOC_PROTOCOL_REQUEST_MAX == 24u &&
	       KIOC_PROTOCOL_FRAME_DATA == 26u &&
	       __builtin_offsetof(struct driver_api, copy_out) == 4 &&
	       __builtin_offsetof(struct driver_api, bulk_write) == 10 &&
	       __builtin_offsetof(struct driver_api, bulk_copy_out) == 28 &&
	       __builtin_offsetof(struct driver_api, borrow) == 30 &&
	       __builtin_offsetof(struct driver_api, borrow_release) == 32 &&
	       FS2_CMD_READ == 0x36u && FS2_CMD_READ_RUN == 0x45u &&
	       FS2_CMD_WRITE == 0x3Eu && FS2_STATUS_STALE == 0x49u &&
	       FS2_OFF_READY_LEN == 2u && FS2_OFF_READY_OFF == 4u &&
	       IOCFAT_KEY_UNCACHED == 0x80u,
	       "iocfat_read.asm offsets");
#endif

/**
 * Write chunk already staged in ring at nonnull live file position. Reject
 * stale generation or nonwritable media/handle; send transfer then invalidate
 * all cache/rings regardless of write result. On success advance position and
 * extend size, return 0; failure returns status with possible external
 * effects, no position advance here.
 */
static int iocfat_file_write(struct iocfat_file *handle, uint16_t chunk)
{
	int result;

	if (iocfat_file_generation(handle) != 0) {
		return (-KOS_ESTALE);
	}
	if (iocfat.read_only != 0u || (handle->flags & IOCFAT_H_WRITE) == 0u) {
		return (-KOS_EROFS);
	}
	result = iocfat_transfer(FS2_CMD_WRITE, handle->token,
				 handle->offset, chunk, iocfat_ring);
	/*
	 * Write-through, and the staging was the ring: whatever the DONE said, no
	 * cached byte is trusted afterwards.
	 */
	iocfat_cache_drop_all();
	if (result < 0) {
		return result;
	}
	handle->offset += chunk;
	iocfat_write_note(handle); /* an extending write's end is the size */
	return 0;
}

/**
 * Require nonnull current-generation file; stale check invalidates
 * cache/returns ESTALE. Send token SYNC and return transport or mapped
 * controller status. File remains owned regardless of refusal.
 */
static int iocfat_file_sync(struct iocfat_file *handle)
{
	int result;

	if (iocfat_file_generation(handle) != 0) {
		return (-KOS_ESTALE);
	}
	iocfat_put16(&iocfat_request.data[FS2_OFF_TOKEN], handle->token);
	result = iocfat_exchange(FS2_CMD_SYNC, 2u);
	if (result != 0) {
		return result;
	}
	return iocfat_map_status(iocfat_reply.status, 0u);
}

/* --- metadata --------------------------------------------------------- */

/**
 * Number of valid listing memo rows; reset on new listing/non-enum/stat
 * operation. Bounds fixed memo storage in assembly.
 */
extern uint8_t iocfat_memo_count;
void iocfat_memo_add(const struct kfs_dirent *file);
uint8_t iocfat_memo_stat(const char *path, struct kfs_stat *out);
/**
 * Media generation for listing memo; only matching current generation plus
 * path permits metadata hits.
 */
static uint32_t iocfat_memo_generation;

/**
 * Fill nonnull stat for borrowed validated 8.3 path using current listing memo
 * or controller resolution. Root requires media read proof (busy directory
 * EMFILE also proves media). Return 0 or path/transport/controller error;
 * output may be partially filled. Unknown times/attributes are normalized, no
 * token retained.
 */
static int iocfat_stat_path(const char *path, struct kfs_stat *out)
{
	uint8_t count = 0u;
	uint32_t size;
	int result;

	if (iocfat_memo_generation == iocfat.generation &&
	    iocfat_memo_stat(path, out) != 0u) {
		size = out->size;
		goto filled;
	}
	result = iocfat_walk(path, 0xFFu, (uint8_t *)0, &count);
	if (result != 0) {
		return result;
	}
	if (count == 0u) {
		/*
		 * The root is answered from the driver's own knowledge, so prove the medium
		 * first: with no card `stat("/fs")` and `chdir("/fs")` must report the same
		 * documented error as every other operation (-KOS_ENODEV, iocfat_dispatch).
		 * A busy directory slot means an enumeration is reading the medium, which
		 * proves it just as well.
		 */
		result = iocfat_media_readable();
		if (result < 0 && result != -KOS_EMFILE) {
			return result;
		}
	}
	size = 0u;
	out->type = KFS_TYPE_DIR; /* `/` is the filesystem root */
	if (count != 0u) {
		result = iocfat_leaf_op(path, count, FS2_CMD_STAT);
		if (result != 0) {
			return result;
		}
		if (iocfat_reply.length != FS2_STAT_REPLY_LEN) {
			return (-KOS_EIO);
		}
		if ((iocfat_reply.data[FS2_OFF_STAT_ATTR] & FS2_ATTR_DIR) == 0u) {
			out->type = KFS_TYPE_FILE;
			size = iocfat_get32(&iocfat_reply.data[FS2_OFF_STAT_SIZE]);
		}
	}
filled:
	out->attributes = 0u;
	out->reserved = 0u;
	out->size = size;
	out->ctime = KFS_TIME_UNKNOWN;
	out->mtime = KFS_TIME_UNKNOWN;
	return 0;
}

/* --- enumeration ------------------------------------------------------ */

/*
 * The listing memo. A listing pages the directory in batches and stats each
 * file it lists. A batch that stops before the end of the directory keeps it
 * open (parked) with the cookie it ends at, so the next batch for the same
 * path at that cookie reads on instead of re-opening and skipping one READDIR
 * per earlier entry; and the entries of the last batch are remembered (name,
 * type, size from their READDIR reply), so a stat of one of them is answered
 * without the card - once per entry. Any other operation closes the parked
 * directory and forgets the batch (iocfat_dispatch), and so does another
 * generation.
 */
#define IOCFAT_LIST_PATH    64u  /* a longer path gets no continuation */

/**
 * Permanent bounded listing-path storage. A path that does not fit disables
 * continuation/memo reuse by storing empty string; init sets runtime pointer
 * before use.
 */
char iocfat_list_path_storage[IOCFAT_LIST_PATH]; /* read by the memo */
/**
 * Runtime relocated pointer to last resumable listing canonical path;empty
 * disables parking/memo reuse.
 */
static char *iocfat_list_path;           /* captured at init */
/**
 * Borrowed pointer to owned live directory slot parked between full
 * enumeration batches;NULL absent. unpark closes best-effort before reuse.
 */
static struct iocfat_dir *iocfat_parked; /* open between batches, or 0 */
/**
 * Next cookie expected for parked/known-end listing, advanced after completed
 * output rows.
 */
static uint16_t iocfat_parked_next;      /* the cookie it resumes at */
/**
 * Known clean-end marker for matching listing/path/generation/cookie; next
 * continuation returns empty once.
 */
static uint8_t iocfat_list_ended;        /* ...or where the listing ended */

/**
 * Attempt close of parked directory and ignore status, then clear pointer. No
 * other listing memo state is reset.
 */
static void iocfat_unpark(void)
{
	if (iocfat_parked != (struct iocfat_dir *)0) {
		(void)iocfat_dir_close(iocfat_parked);
		iocfat_parked = (struct iocfat_dir *)0;
	}
}

/**
 * Close parked directory best-effort and clear memo count/end marker. Called
 * before non-enum/non-stat operations so listing state cannot cross mutations.
 */
static void iocfat_list_forget(void)
{
	iocfat_unpark();
	iocfat_memo_count = 0u;
	iocfat_list_ended = 0u;
}

/**
 * Return 1 only when borrowed path and stored listing path agree through
 * supplied length and stored path terminates there (or both terminate
 * earlier). Return 0 otherwise. No case folding, bounds validation, mutation
 * or controller I/O; caller supplies bounded length.
 */
static uint8_t iocfat_list_dir_is(const char *path, uint8_t length)
{
	const char *listed = iocfat_list_path;

	while (length != 0u) {
		if (*listed != *path) {
			return 0u;
		}
		if (*listed == '\0') {
			return 1u;
		}
		++listed;
		++path;
		--length;
	}
	return (uint8_t)(*listed == '\0');
}

/**
 * Close parked directory best-effort then reserve sole local slot (EMFILE if
 * unavailable). Resolve validated path/count, issue OPENDIR and validate
 * status/length. Clear used on every refusal, invalidate cache for STALE;
 * successful token/generation and nonnull out committed last. A malformed
 * successful controller reply does not expose token for cleanup.
 *
 * Implementation walkthrough:
 * 1. Close parked listing before reserving sole local directory slot.
 * 2. Resolve/open controller directory; every refusal clears local used flag.
 * 3. Publish token/generation and output pointer after reply shape validation.
 */
static int iocfat_dir_open(const char *path, uint8_t count,
			   struct iocfat_dir **out)
{
	struct iocfat_dir *dir;
	int result;

	/*
	 * Phase 1 — Close parked listing before reserving sole local directory slot.
	 */
	iocfat_unpark();
	dir = iocfat_dir_alloc();

	if (dir == (struct iocfat_dir *)0) {
		return (-KOS_EMFILE);
	}
	/*
	 * Phase 2 — Resolve/open controller directory; every refusal clears local
	 * used flag.
	 */
	result = iocfat_resolve(path, count, 0u);
	if (result != 0) {
		dir->used = 0u;
		return result;
	}
	result = iocfat_exchange(FS2_CMD_OPENDIR, 0u);
	if (result != 0) {
		dir->used = 0u;
		return result;
	}
	if (iocfat_reply.status == FS2_STATUS_STALE) {
		dir->used = 0u;
		iocfat_cache_drop_all();
		return (-KOS_ESTALE);
	}
	result = iocfat_map_status(iocfat_reply.status, 1u);
	if (result != 0) {
		dir->used = 0u;
		return result;
	}
	if (iocfat_reply.length != FS2_DIR_REPLY_LEN) {
		dir->used = 0u;
		return (-KOS_EIO);
	}
	/*
	 * Phase 3 — Publish token/generation and output pointer after reply shape
	 * validation.
	 */
	dir->token = iocfat_get16(&iocfat_reply.data[0]);
	dir->generation = iocfat.generation;
	*out = dir;
	return 0;
}

/**
 * Convert 11-byte space-padded 8.3 name into borrowed out with dot only for
 * nonempty extension and trailing NUL. Caller supplies 13 writable bytes;
 * return bytes including NUL. No validation or case conversion.
 */
static uint16_t iocfat_unpack(const uint8_t *packed, char *out)
{
	uint8_t n = 0;
	uint8_t i;

	for (i = 0u; i < 8u && packed[i] != ' '; ++i) {
		out[n++] = (char)packed[i];
	}
	if (packed[8] != ' ') {
		out[n++] = '.';
		for (i = 8u; i < 11u && packed[i] != ' '; ++i) {
			out[n++] = (char)packed[i];
		}
	}
	out[n] = '\0';
	return (uint16_t)(n + 1u);
}

/**
 * Require nonnull owned dir/out. Generation mismatch invalidates cache/ESTALE;
 * send READDIR then validate status/exact payload/name. Return 1 copied
 * entry,0 END, or transport/mapped/EIO error; output can be partially filled
 * on malformed name. Unknown times normalized; token stays owned, no local
 * close.
 */
static int iocfat_dir_read(struct iocfat_dir *dir, struct kfs_dirent *out)
{
	int result;

	if (dir->generation != iocfat.generation) {
		iocfat_cache_drop_all();
		return (-KOS_ESTALE);
	}
	iocfat_put16(&iocfat_request.data[FS2_OFF_TOKEN], dir->token);
	result = iocfat_exchange(FS2_CMD_READDIR, 2u);
	if (result != 0) {
		return result;
	}
	if (iocfat_reply.status == FS2_STATUS_END) {
		return 0;
	}
	if (iocfat_reply.status == FS2_STATUS_STALE) {
		iocfat_cache_drop_all();
		return (-KOS_ESTALE);
	}
	if (iocfat_reply.status != FS2_STATUS_OK) {
		return iocfat_map_status(iocfat_reply.status, 0u);
	}
	if (iocfat_reply.length != FS2_DIRENT_REPLY_LEN) {
		return (-KOS_EIO);
	}
	out->type = ((iocfat_reply.data[FS2_OFF_DIRENT_ATTR] & FS2_ATTR_DIR)
			     != 0u) ? KFS_TYPE_DIR : KFS_TYPE_FILE;
	out->attributes = 0u;
	out->size = (out->type == KFS_TYPE_DIR)
			    ? 0u
			    : iocfat_get32(&iocfat_reply.data[FS2_OFF_DIRENT_SIZE]);
	out->ctime = KFS_TIME_UNKNOWN;
	out->mtime = KFS_TIME_UNKNOWN;
	out->name_length = iocfat_unpack(
		&iocfat_reply.data[FS2_OFF_DIRENT_NAME], out->name);
	if (out->name_length < 2u) {
		return (-KOS_EIO);
	}
	return 1;
}

/**
 * Open root, read one entry and close best-effort. Return 0 for entry or clean
 * END, otherwise first open/read error; close status ignored. Controller
 * OPENDIR alone does not establish media accessibility. Sole directory
 * slot/lifecycle acquired then released, no persistent local token.
 */
static int iocfat_media_readable(void)
{
	struct iocfat_dir *dir;
	struct kfs_dirent entry;
	int result = iocfat_dir_open("/", 0u, &dir);

	if (result != 0) {
		return result;
	}
	result = iocfat_dir_read(dir, &entry);
	(void)iocfat_dir_close(dir);
	/*
	 * One entry and the end are both proof; only a negative code is a failure
	 * (NO_MEDIA for the absent card).
	 */
	return (result < 0) ? result : 0;
}

/**
 * Attempt CLOSEDIR only for current generation, clear used regardless, return
 * transport/status or 0 for stale generation. Nonnull owned dir required; no
 * token retry/acknowledged cleanup guarantee.
 */
static int iocfat_dir_close(struct iocfat_dir *dir)
{
	int result = 0;

	if (dir->generation == iocfat.generation) {
		iocfat_put16(&iocfat_request.data[FS2_OFF_TOKEN], dir->token);
		result = iocfat_exchange(FS2_CMD_CLOSEDIR, 2u);
		if (result == 0 && iocfat_reply.status != FS2_STATUS_OK) {
			result = iocfat_map_status(iocfat_reply.status, 0u);
		}
	}
	dir->used = 0u;
	return result;
}

/**
 * For previously validated nonroot path/count, resolve parent/packed leaf then
 * send command with 11-byte name. Return transport/mapped status; STALE
 * invalidates all caches. Shared request/name scratch overwritten, no token
 * retained or rollback of namespace side effects.
 */
static int iocfat_leaf_op(const char *path, uint8_t count, uint8_t command)
{
	int result = iocfat_resolve(path, count, 1u);

	if (result != 0) {
		return result;
	}
	iocfat_copy(&iocfat_request.data[FS2_OFF_NAME], iocfat_name,
		    IOCFAT_NAME_LEN);
	result = iocfat_exchange(command, IOCFAT_NAME_LEN);
	if (result != 0) {
		return result;
	}
	if (iocfat_reply.status == FS2_STATUS_STALE) {
		iocfat_cache_drop_all();
		return (-KOS_ESTALE);
	}
	return iocfat_map_status(iocfat_reply.status, 0u);
}

/**
 * Require writable media and valid absolute 8.3 path; root EEXIST. Send
 * resolved leaf MKDIR; return 0 or EROFS/path/transport/controller error. No
 * local directory handle remains.
 */
static int iocfat_mkdir_path(const char *path)
{
	uint8_t count = 0u;
	int result;

	if (iocfat.read_only != 0u) {
		return (-KOS_EROFS);
	}
	result = iocfat_walk(path, 0xFFu, (uint8_t *)0, &count);
	if (result != 0) {
		return result;
	}
	if (count == 0u) {
		return (-KOS_EEXIST);
	}
	return iocfat_leaf_op(path, count, FS2_CMD_MKDIR);
}

/**
 * Require writable media and valid nonroot absolute path (root EBUSY). Send
 * UNLINK, invalidate all caches only on success. Return provider/path error
 * unchanged; controller owns closing tokens on unlink.
 */
static int iocfat_unlink_path(const char *path)
{
	uint8_t count = 0u;
	int result;

	if (iocfat.read_only != 0u) {
		return (-KOS_EROFS);
	}
	result = iocfat_walk(path, 0xFFu, (uint8_t *)0, &count);
	if (result != 0) {
		return result;
	}
	if (count == 0u) {
		return (-KOS_EBUSY);
	}
	result = iocfat_leaf_op(path, count, FS2_CMD_UNLINK);
	if (result == 0) {
		/*
		 * FS2 closes every open handle on unlink; no cached byte can be trusted
		 * afterwards.
		 */
		iocfat_cache_drop_all();
	}
	return result;
}

/**
 * Acquire directory slot for validated path/count, read one entry, attempt
 * close regardless of read status. Return 0 clean END, ENOTEMPTY for entry, or
 * open/read error; close status ignored. Sole slot may return EMFILE; no
 * retained token after local cleanup.
 */
static int iocfat_dir_is_empty(const char *path, uint8_t count)
{
	struct iocfat_dir *dir;
	struct kfs_dirent entry;
	int result = iocfat_dir_open(path, count, &dir);

	if (result != 0) {
		return result;
	}
	result = iocfat_dir_read(dir, &entry);
	(void)iocfat_dir_close(dir);
	if (result < 0) {
		return result;
	}
	return (result == 1) ? (-KOS_ENOTEMPTY) : 0;
}

/**
 * Require writable valid nonroot path within push depth; root EBUSY. Probe
 * emptiness with owned directory slot then close best-effort and re-resolve
 * parent before RMDIR. Return EROFS/EINVAL/ENOTEMPTY or transport/status
 * error; no persistent local slot on normal probe exit.
 */
static int iocfat_rmdir_path(const char *path)
{
	uint8_t count = 0u;
	int result;

	if (iocfat.read_only != 0u) {
		return (-KOS_EROFS);
	}
	result = iocfat_walk(path, 0xFFu, (uint8_t *)0, &count);
	if (result != 0) {
		return result;
	}
	if (count == 0u) {
		return (-KOS_EBUSY);
	}
	if (count > (uint8_t)IOCFAT_PUSH_MAX) {
		return (-KOS_EINVAL);
	}
	result = iocfat_dir_is_empty(path, count);
	if (result != 0) {
		return result;
	}
	/*
	 * Re-resolve the parent: the resolver is not persisted.
	 */
	return iocfat_leaf_op(path, count, FS2_CMD_RMDIR);
}

/**
 * Compare packed parent components of already validated paths a/b with
 * supplied component counts. Return 1 same else 0; walk statuses deliberately
 * ignored under that precondition. Shared name/name2 scratch overwritten; no
 * controller mutation.
 */
static uint8_t iocfat_same_parent(const char *a, uint8_t na,
				  const char *b, uint8_t nb)
{
	uint8_t i;

	if (na != nb) {
		return 0u;
	}
	for (i = 0u; i + 1u < na; ++i) {
		uint8_t k;
		uint8_t unused;

		(void)iocfat_walk(a, i, iocfat_name, &unused);
		(void)iocfat_walk(b, i, iocfat_name2, &unused);
		for (k = 0u; k < (uint8_t)IOCFAT_NAME_LEN; ++k) {
			if (iocfat_name[k] != iocfat_name2[k]) {
				return 0u;
			}
		}
	}
	return 1u;
}

/**
 * Require writable valid nonroot old/new paths and identical packed parents;
 * otherwise EROFS/path error/EBUSY/EXDEV. Resolve old parent, pack both names,
 * send RENAME, invalidate cache after successful exchange even if controller
 * status refuses. Return mapped status; borrowed path bytes remain stable
 * throughout.
 *
 * Implementation walkthrough:
 * 1. Validate writable media and both complete paths before controller
 * mutation.
 * 2. Require matching packed parents before resolving/packing leaves.
 * 3. Send rename then invalidate cache after transport success, even if
 * controller status refuses.
 */
static int iocfat_rename_path(const char *oldpath, const char *newpath)
{
	uint8_t nold = 0u;
	uint8_t nnew = 0u;
	int result;

	/*
	 * Phase 1 — Validate writable media and both complete paths before controller
	 * mutation.
	 */
	if (iocfat.read_only != 0u) {
		return (-KOS_EROFS);
	}
	result = iocfat_walk(oldpath, 0xFFu, (uint8_t *)0, &nold);
	if (result != 0) {
		return result;
	}
	result = iocfat_walk(newpath, 0xFFu, (uint8_t *)0, &nnew);
	if (result != 0) {
		return result;
	}
	if (nold == 0u || nnew == 0u) {
		return (-KOS_EBUSY);
	}
	/*
	 * Phase 2 — Require matching packed parents before resolving/packing leaves.
	 */
	if (!iocfat_same_parent(oldpath, nold, newpath, nnew)) {
		return (-KOS_EXDEV);
	}
	result = iocfat_resolve(oldpath, nold, 1u); /* old leaf in iocfat_name */
	if (result != 0) {
		return result;
	}
	iocfat_copy(&iocfat_request.data[FS2_OFF_RENAME_FROM], iocfat_name,
		    IOCFAT_NAME_LEN);
	(void)iocfat_walk(newpath, (uint8_t)(nnew - 1u), iocfat_name2, &nnew);
	iocfat_copy(&iocfat_request.data[FS2_OFF_RENAME_TO], iocfat_name2,
		    IOCFAT_NAME_LEN);
	/*
	 * Phase 3 — Send rename then invalidate cache after transport success, even
	 * if controller status refuses.
	 */
	result = iocfat_exchange(FS2_CMD_RENAME,
				 (uint8_t)(2u * IOCFAT_NAME_LEN));
	if (result != 0) {
		return result;
	}
	iocfat_cache_drop_all();
	return iocfat_map_status(iocfat_reply.status, 0u);
}

/* --- the driver dispatch ---------------------------------------------- */

/**
 * Resolve payload 0 FILE and require OUT descriptor or EINVAL. Read arg1 at
 * current position into descriptor offset arg0; return completed count
 * (EOF/late-error short) or first error from assembly. Optional measurement
 * clears/stamps table and uses single instrumented reader. File position
 * advances only for delivered bytes; no atomic destination guarantee.
 */
static int16_t iocfat_read_op(struct kos_ipc_frame *frame)
{
	struct iocfat_file *file = iocfat_file_get(frame->payload[0]);
	int result;

#if KOS_IOC_PHASES
	/*
	 * The read begins: this is the delimiter between one block's steps and the
	 * previous operation's (drivers/include/ioc_phases.h).
	 */
	iocfat_phase_begin();
	iocfat_phase_note(KFILE_PHASE_ENTERED);
#endif
	if (file == (struct iocfat_file *)0 ||
	    frame->desc == KOS_IPC_DESC_NONE) {
		return (-KOS_EINVAL);
	}
	/*
	 * A short count is end of file or an error after some bytes.
	 */
#if KOS_IOC_PHASES
	/*
	 * The measurement build times the ring path, one block a read.
	 */
	iocfat_read_done = 0u;
	result = iocfat_file_read(file, frame->arg1, frame->desc,
				  frame->arg0);
#else
	result = iocfat_read(file, frame->arg1, frame->desc, frame->arg0);
#endif
#if KOS_IOC_PHASES
	/*
	 * The call's own end (the success exit; an error return leaves the steps it
	 * reached).
	 */
	if (result >= 0) {
		iocfat_phase_note(KFILE_PHASE_RETURN);
	}
#endif
	return (int16_t)result;
}

/**
 * Write frame arg1 bytes from IN descriptor arg0 through 512-byte ring chunks.
 * Invalid file/descriptor EINVAL; late copy/transfer failure returns earlier
 * completed byte count, first failure its error. Ring invalidated before
 * staging, cache invalidated after write attempt; previous stored
 * data/position changes remain, no atomicity.
 */
static int16_t iocfat_write_op(struct kos_ipc_frame *frame)
{
	struct iocfat_file *file = iocfat_file_get(frame->payload[0]);
	uint16_t length = frame->arg1;
	uint16_t offset = frame->arg0;
	uint16_t done = 0u;

	if (file == (struct iocfat_file *)0 ||
	    frame->desc == KOS_IPC_DESC_NONE) {
		return (-KOS_EINVAL);
	}
	while (done < length) {
		uint16_t chunk = (uint16_t)(length - done);
		int result;

		if (chunk > (uint16_t)IOCFAT_BLOCK_SIZE) {
			chunk = (uint16_t)IOCFAT_BLOCK_SIZE;
		}
		iocfat_ring_drop();
		if (iocfat_api->copy_in(frame->desc,
					(uint16_t)(offset + done),
					(uint16_t)iocfat_ring, chunk) < 0) {
			return (done != 0u) ? (int16_t)done
					    : (int16_t)-KOS_EINVAL;
		}
		result = iocfat_file_write(file, chunk);
		if (result < 0) {
			return (done != 0u) ? (int16_t)done : (int16_t)result;
		}
		done = (uint16_t)(done + chunk);
	}
	return (int16_t)done;
}

/**
 * Resolve FILE object and whence, compute signed 32-bit base plus payload
 * offset, reject negative target with EINVAL then update position/reply. No
 * explicit signed-overflow guard or EOF clamp; caller must stay in
 * representable arithmetic range. Invalid object/whence EINVAL; no controller
 * I/O/generation check.
 */
static int16_t iocfat_seek_op(struct kos_ipc_frame *frame)
{
	struct iocfat_file *file = iocfat_file_get(frame->payload[0]);
	int32_t base;
	int32_t target;

	if (file == (struct iocfat_file *)0) {
		return (-KOS_EINVAL);
	}
	if (frame->arg0 == KFS_SEEK_SET) {
		base = 0;
	} else if (frame->arg0 == KFS_SEEK_CUR) {
		base = (int32_t)file->offset;
	} else if (frame->arg0 == KFS_SEEK_END) {
		base = (int32_t)file->size;
	} else {
		return (-KOS_EINVAL);
	}
	target = base + (int32_t)iocfat_get32(&frame->payload[1]);
	if (target < 0) {
		return (-KOS_EINVAL);
	}
	file->offset = (uint32_t)target;
	iocfat_put32(&frame->payload[1], file->offset);
	return 0;
}

/**
 * Require live local FILE object or EINVAL; copy packed metadata with current
 * local size/type and unknown times to frame payload, return 0. Does not check
 * generation or query medium; borrowed frame writable and local handle may be
 * stale.
 */
static int16_t iocfat_meta_op(struct kos_ipc_frame *frame)
{
	struct iocfat_file *file = iocfat_file_get(frame->payload[0]);
	struct kfs_stat st;

	if (file == (struct iocfat_file *)0) {
		return (-KOS_EINVAL);
	}
	st.type = KFS_TYPE_FILE;
	st.attributes = 0u;
	st.reserved = 0u;
	st.size = file->size;
	st.ctime = KFS_TIME_UNKNOWN;
	st.mtime = KFS_TIME_UNKNOWN;
	kos_block_copy(frame->payload, &st, sizeof(st));
	return 0;
}

/**
 * Resolve local FILE payload 0 or EINVAL, then return generation-aware SYNC
 * result unchanged. No object release or retained frame pointer.
 */
static int16_t iocfat_sync_op(struct kos_ipc_frame *frame)
{
	struct iocfat_file *file = iocfat_file_get(frame->payload[0]);

	if (file == (struct iocfat_file *)0) {
		return (-KOS_EINVAL);
	}
	return (int16_t)iocfat_file_sync(file);
}

#if KOS_IOC_PHASES
/**
 * Optional KOS_IOC_PHASES: merge local/peer last-read valid stamps into frame
 * payload, local copy first then peer overrides its valid phases. COLD control
 * invalidates cache; SINGLE control changes future read mode. Return 0, no
 * validation of other control bits or snapshot atomicity; shared peer
 * address/measurement table serialized.
 */
static int16_t iocfat_phases_op(struct kos_ipc_frame *frame)
{
	/*
	 * The merge runs on the reply payload itself, through pointers: the two bases
	 * arrive as parameters (so SDCC emits word relocations for the global
	 * addresses) and the per-phase accesses go through the payload copy, so SDCC
	 * never computes the global table's address a byte at a time - the form the
	 * container packer rejects.
	 */
	struct kfile_phases *merged = (struct kfile_phases *)frame->payload;
	uint8_t i;

	if ((frame->arg0 & KFILE_PHASE_CTL_COLD) != 0u) {
		iocfat_cache_drop_all();
	}
	iocfat_phase_single = (uint8_t)((frame->arg0 &
					 KFILE_PHASE_CTL_SINGLE) != 0u);
	iocfat_copy(frame->payload, (const uint8_t *)&iocfat_phases,
		    (uint16_t)sizeof(struct kfile_phases));
	if (iocfat_phase_peer != 0u) {
		const struct kfile_phases *peer =
			(const struct kfile_phases *)iocfat_phase_peer;
		uint16_t valid = merged->valid;

		for (i = 0u; i < (uint8_t)KFILE_PHASE_COUNT; ++i) {
			if ((peer->valid & (uint16_t)(1u << i)) != 0u) {
				merged->elapsed_1[i] = peer->elapsed_1[i];
				merged->elapsed_2[i] = peer->elapsed_2[i];
				valid |= (uint16_t)(1u << i);
			}
		}
		merged->valid = valid;
	}
	return 0;
}
#endif

/**
 * Decode stable workspace path address and 16-bit open flags from borrowed
 * frame payload. Call file_open, return error unchanged; on success payload 0
 * receives owned object and return 0. No frame/path pointer retained;
 * controller/local token lifetime ends at close.
 */
static int16_t iocfat_open_op(struct kos_ipc_frame *frame)
{
	const char *path = (const char *)iocfat_addr(frame->payload);
	uint16_t flags = (uint16_t)((uint16_t)frame->payload[2] |
				    ((uint16_t)frame->payload[3] << 8));
	uint8_t object = 0u;
	uint32_t size = 0u;
	int result = iocfat_file_open(path, flags, &object, &size);

	if (result != 0) {
		return (int16_t)result;
	}
	frame->payload[0] = object;
	return 0;
}

/**
 * Close FILE object named by payload 0 and return final close status. Local
 * slot is released even if controller close fails; SYNC status is overwritten
 * per file_close contract. No caller frame retention.
 */
static int16_t iocfat_close_op(struct kos_ipc_frame *frame)
{
	return (int16_t)iocfat_file_close(frame->payload[0]);
}

/**
 * Resolve borrowed stable workspace path and fill local stat; on success copy
 * entire packed record to frame payload and return 0, otherwise propagate
 * error without reply copy. No FILE token retained.
 */
static int16_t iocfat_stat_op(struct kos_ipc_frame *frame)
{
	const char *path = (const char *)iocfat_addr(frame->payload);
	struct kfs_stat st;
	int result = iocfat_stat_path(path, &st);

	if (result != 0) {
		return (int16_t)result;
	}
	kos_block_copy(frame->payload, &st, sizeof(st));
	return 0;
}

/**
 * Enumerate namespace records through required OUT descriptor into
 * capacity>=one row. Continue matching path/generation/cookie from parked dir
 * or open/skip afresh. Return completed-entry count; late READDIR/copy_out
 * errors are suppressed into that count (possibly 0). Skip EOF/error closes
 * and returns empty with cookie 0. Full resumable batch parks dir, other exits
 * close best-effort; prior caller rows/memo remain. Frame cookie updated to
 * completed cursor, no atomic output.
 *
 * Implementation walkthrough:
 * 1. Validate output descriptor/capacity before continuation selection.
 * 2. Resume matching generation/path/cookie or consume known clean end.
 * 3. Otherwise validate/open and skip to requested cookie; skip failure
 * becomes empty batch.
 * 4. Read rows, memoize metadata and copy completed namespace records;
 * failures retain prior rows.
 * 5. Park only resumable full batch; otherwise close, publish next cookie and
 * completed count.
 */
static int16_t iocfat_enum_op(struct kos_ipc_frame *frame)
{
	const char *path = (const char *)iocfat_addr(frame->payload);
	uint16_t cookie = (uint16_t)((uint16_t)frame->payload[2] |
				     ((uint16_t)frame->payload[3] << 8));
	uint16_t out_size = (uint16_t)((uint16_t)frame->payload[4] |
				       ((uint16_t)frame->payload[5] << 8));
	struct iocfat_dir *dir;
	struct kos_ns_entry entry;
	uint16_t slot = 0u;
	uint16_t skip = 0u;
	uint16_t written = 0u;
	uint8_t count = 0u;
	uint8_t more = 0u;   /* the batch filled before the end */
	uint8_t ended = 0u;  /* ...or the stream ended cleanly */
	uint8_t i;
	int result;

	/*
	 * Phase 1 — Validate output descriptor/capacity before continuation
	 * selection.
	 */
	if (frame->desc == KOS_IPC_DESC_NONE ||
	    out_size < KOS_NS_ENTRY_SIZE) {
		return (-KOS_EINVAL);
	}
	/*
	 * Phase 2 — Resume matching generation/path/cookie or consume known clean
	 * end.
	 */
	if (cookie == iocfat_parked_next &&
	    iocfat_memo_generation == iocfat.generation &&
	    iocfat_list_dir_is(path, IOCFAT_LIST_PATH) != 0u) {
		if (iocfat_list_ended != 0u) {
			/*
			 * Paging past the end the last batch reached.
			 */
			iocfat_list_ended = 0u;
			return 0;
		}
		more = 1u; /* the same listing: resume a parked directory */
	}
	iocfat_list_ended = 0u;
	iocfat_memo_count = 0u;
	if (more != 0u && iocfat_parked != (struct iocfat_dir *)0) {
		/*
		 * The listing continues where its last batch stopped.
		 */
		more = 0u;
		dir = iocfat_parked;
		iocfat_parked = (struct iocfat_dir *)0;
		skip = cookie;
		goto read_batch;
	}
	more = 0u;
	/*
	 * Phase 3 — Otherwise validate/open and skip to requested cookie; skip
	 * failure becomes empty batch.
	 */
	result = iocfat_walk(path, 0xFFu, (uint8_t *)0, &count);
	if (result != 0) {
		return (int16_t)result;
	}
	if (count > (uint8_t)IOCFAT_PUSH_MAX) {
		return (-KOS_EINVAL);
	}
	result = iocfat_dir_open(path, count, &dir);
	if (result != 0) {
		return (int16_t)result;
	}
	/*
	 * The listed path, for the continuation and the memo (a path that does not
	 * fit gets neither).
	 */
	for (i = 0u; i < (uint8_t)(IOCFAT_LIST_PATH - 1u) && path[i] != '\0';
	     ++i) {
		iocfat_list_path[i] = path[i];
	}
	iocfat_list_path[(path[i] == '\0') ? i : 0u] = '\0';
	/*
	 * Skip what the caller has: the cookie is an entry index.
	 */
	while (skip < cookie) {
		struct kfs_dirent seen;
		int read = iocfat_dir_read(dir, &seen);

		if (read <= 0) {
			cookie = 0u;
			(void)iocfat_dir_close(dir);
			frame->payload[2] = 0u;
			frame->payload[3] = 0u;
			return 0;
		}
		++skip;
	}
/*
 * Phase 4 — Read rows, memoize metadata and copy completed namespace records;
 * failures retain prior rows.
 */
read_batch:
	iocfat_memo_generation = iocfat.generation;
	for (;;) {
		struct kfs_dirent file;

		if ((uint16_t)(slot + KOS_NS_ENTRY_SIZE) > out_size) {
			more = 1u;
			break;
		}
		result = iocfat_dir_read(dir, &file);
		if (result <= 0) {
			ended = (uint8_t)(result == 0); /* end of stream */
			break;
		}
		iocfat_memo_add(&file);
		entry.type = (file.type == KFS_TYPE_DIR) ? 0u
							 : KOS_TYPE_FILE;
		entry.flags = (file.type == KFS_TYPE_DIR)
				      ? KOS_NS_ENTRY_CONTAINER : 0u;
		entry.name_length = (uint8_t)file.name_length;
		entry.reserved = 0u;
		for (i = 0u; i < (uint8_t)KOS_NS_NAME_MAX; ++i) {
			entry.name[i] = (i < (uint8_t)file.name_length)
						? file.name[i] : '\0';
		}
		iocfat_ring_drop();
		iocfat_copy(iocfat_ring, (const uint8_t *)&entry,
			    (uint16_t)KOS_NS_ENTRY_SIZE);
		if (iocfat_api->copy_out(frame->desc, slot,
					 (uint16_t)iocfat_ring,
					 (uint16_t)KOS_NS_ENTRY_SIZE) < 0) {
			break;
		}
		slot = (uint16_t)(slot + KOS_NS_ENTRY_SIZE);
		++written;
		++skip;
		++cookie;
	}
	/*
	 * Phase 5 — Park only resumable full batch; otherwise close, publish next
	 * cookie and completed count.
	 */
	if (more != 0u && iocfat_list_path[0] != '\0') {
		iocfat_parked = dir;
	} else {
		(void)iocfat_dir_close(dir);
		/*
		 * A clean end of the stream: the next page is known empty.
		 */
		iocfat_list_ended = (uint8_t)(ended != 0u &&
					      iocfat_list_path[0] != '\0');
	}
	iocfat_parked_next = cookie;
	frame->payload[2] = (uint8_t)cookie;
	frame->payload[3] = (uint8_t)(cookie >> 8);
	return (int16_t)written;
}

/**
 * Refuse unready service ENODEV and nonzero flags EINVAL. Keep listing only
 * across ENUM/STAT, otherwise close parked/memo state before routing FILE/FS2
 * operations. Return helper signed status/count unchanged, EINVAL unknown.
 * Payload path pointers are stable nucleus workspace, frame/descriptor
 * borrowed for call.
 *
 * Implementation walkthrough:
 * 1. Reject unavailable media/flags before mutating listing state.
 * 2. Expire listing on operations that cannot reuse its metadata.
 * 3. Dispatch FILE and namespace protocols; helper statuses/counts pass
 * through.
 */
int16_t iocfat_dispatch(struct kos_ipc_frame *frame)
{
	/*
	 * Phase 1 — Reject unavailable media/flags before mutating listing state.
	 */
	if (iocfat_ready == 0u) {
		return (-KOS_ENODEV); /* absent or unreadable card */
	}
	if (frame->flags != 0u) {
		return (-KOS_EINVAL); /* the operations define no flags */
	}
	/*
	 * Phase 2 — Expire listing on operations that cannot reuse its metadata.
	 */
	if (frame->op != KFS_OP_ENUM && frame->op != KFS_OP_STAT) {
		iocfat_list_forget();
	}
	/*
	 * Phase 3 — Dispatch FILE and namespace protocols; helper statuses/counts
	 * pass through.
	 */
	switch (frame->op) {
	case KFILE_OP_READ:
		return iocfat_read_op(frame);
	case KFILE_OP_WRITE:
		return iocfat_write_op(frame);
	case KFILE_OP_SEEK:
		return iocfat_seek_op(frame);
	case KFILE_OP_META:
		return iocfat_meta_op(frame);
	case KFILE_OP_SYNC:
		return iocfat_sync_op(frame);
	case KFILE_OP_TRUNCATE:
		return iocfat_truncate_op(frame);
#if KOS_IOC_PHASES
	case KFILE_OP_PHASES:
		return iocfat_phases_op(frame);
#endif
	case KFS_OP_OPEN:
		return iocfat_open_op(frame);
	case KFS_OP_CLOSE:
		return iocfat_close_op(frame);
	case KFS_OP_STAT:
		return iocfat_stat_op(frame);
	case KFS_OP_MKDIR:
		return (int16_t)iocfat_mkdir_path(
			(const char *)iocfat_addr(frame->payload));
	case KFS_OP_RMDIR:
		return (int16_t)iocfat_rmdir_path(
			(const char *)iocfat_addr(frame->payload));
	case KFS_OP_UNLINK:
		return (int16_t)iocfat_unlink_path(
			(const char *)iocfat_addr(frame->payload));
	case KFS_OP_RENAME:
		return (int16_t)iocfat_rename_path(
			(const char *)iocfat_addr(frame->payload),
			(const char *)iocfat_addr(&frame->payload[2]));
	case KFS_OP_ENUM:
		return iocfat_enum_op(frame);
	default:
		return (-KOS_EINVAL);
	}
}

/**
 * Zero serialized IOCFAT instance bytes before initialization; separate
 * staging/cache globals are initialized by their owners. No controller I/O or
 * result.
 */
static void iocfat_zero_instance(void)
{
	uint8_t *p = (uint8_t *)&iocfat;
	uint16_t i;

	for (i = 0u; i < (uint16_t)sizeof(struct iocfat_instance); ++i) {
		p[i] = 0u;
	}
}

/**
 * Initialize API/dependency and relocated buffer/table pointers, clear
 * lifecycle/cache/list state, attempt controller reset then CAPS/media proof.
 * Missing required IOC returns 1 (fatal boot); unavailable/incompatible
 * FS/media returns 0 with ready clear (recoverable ENODEV service). Reset
 * status ignored; publish mounted/ready only after successful read proof. No
 * automatic hot remount here.
 *
 * Implementation walkthrough:
 * 1. Initialize relocated addresses and all local lifecycle/cache/list state
 * before dependency use.
 * 2. Missing required dependency fails boot; absent controller/media keeps
 * installed service unready.
 * 3. Attempt session reset, then validate capability layout before
 * interpreting feature bits.
 * 4. Prove actual media read before publishing mounted/ready.
 */
uint8_t iocfat_init(const struct driver_boot *boot)
{
	uint16_t chunk_max;
	uint16_t flags;
	int result;

	/*
	 * Phase 1 — Initialize relocated addresses and all local lifecycle/cache/list
	 * state before dependency use.
	 */
	iocfat_api = boot->api;
	iocfat_ioc = boot->deps[IOCFAT_DEP_IOC];
	iocfat_ring_address = (uint16_t)iocfat_ring;
	iocfat_ring1_address = (uint16_t)(iocfat_ring_address +
					  IOCFAT_RING_HALF * IOCFAT_BLOCK_SIZE);
	iocfat_cfiles = iocfat_cfile_table;
	iocfat_cslots = iocfat_cslot_table;
	iocfat_pathbuf = iocfat_pathbuf_storage;
	iocfat_pathbuf_address = (uint16_t)iocfat_pathbuf_storage;
	iocfat_list_path = iocfat_list_path_storage;
	iocfat_open_decisions = iocfat_open_table;
	iocfat_list_path[0] = '\0';
	iocfat_memo_count = 0u;
	iocfat_list_ended = 0u;
	iocfat_parked = (struct iocfat_dir *)0;
	iocfat_ready = 0u;
#if KOS_IOC_PHASES
	iocfat_phase_peer = 0u;
#endif
	iocfat_zero_instance();
	iocfat_cache_drop_all();
	/*
	 * Phase 2 — Missing required dependency fails boot; absent controller/media
	 * keeps installed service unready.
	 */
	if (iocfat_ioc == 0u) {
		/*
		 * A malformed bundle: the required IOC dependency is missing, so the driver
		 * cannot serve even an absent card (the loader fails the boot, 5.3).
		 */
		return 1u;
	}

	/*
	 * Drop whatever the controller kept from the previous session: an open file
	 * slot outlives a Z80 restart, and a slot this driver never closes would make
	 * the card look full after a reboot. The reset is the same command a media
	 * change answers, so the driver starts from the state CAPS then describes.
	 */
	/*
	 * Phase 3 — Attempt session reset, then validate capability layout before
	 * interpreting feature bits.
	 */
	(void)iocfat_exchange(FS2_CMD_RESET, 0u);

	/*
	 * CAPS v1: version, 2-byte tokens and a 512-byte chunk.
	 */
	result = iocfat_exchange(FS2_CMD_CAPS, 0u);
	if (result != 0 || iocfat_reply.status != FS2_STATUS_OK ||
	    iocfat_reply.length < FS2_CAP_REPLY_LEN) {
		return 0u;
	}
	if (iocfat_reply.data[FS2_OFF_CAP_VERSION] != FS2_CAP_VERSION ||
	    iocfat_reply.data[FS2_OFF_CAP_STATUS_VERSION] !=
		    FS2_CAP_STATUS_VERSION ||
	    iocfat_reply.data[FS2_OFF_CAP_TOKEN_BYTES] !=
		    FS2_CAP_TOKEN_BYTES) {
		return 0u;
	}
	chunk_max = iocfat_get16(&iocfat_reply.data[FS2_OFF_CAP_CHUNK_MAX]);
	if (chunk_max < FS2_CAP_CHUNK_MIN ||
	    chunk_max > (uint16_t)IOCFAT_BLOCK_SIZE) {
		return 0u;
	}
	flags = iocfat_get16(&iocfat_reply.data[FS2_OFF_CAP_FLAGS]);
	iocfat.read_only =
		(uint8_t)((flags & FS2_CAP_READ_ONLY) != 0u ? 1u : 0u);
	iocfat_run = (uint8_t)((flags & FS2_CAP_READ_RUN) != 0u ? 1u : 0u);
	iocfat.generation =
		iocfat_get32(&iocfat_reply.data[FS2_OFF_CAP_GENERATION]);

	/*
	 * Probe the media with the read that proves it (iocfat_media_readable). A
	 * card that is absent or was pulled still answers OPENDIR for the root, so
	 * without the read "no media" would mean different things on the bench and in
	 * the simulator. Every operation then reports the one documented error,
	 * -KOS_ENODEV (iocfat_dispatch), while `/system` and the console stay usable.
	 */
	/*
	 * Phase 4 — Prove actual media read before publishing mounted/ready.
	 */
	if (iocfat_media_readable() != 0) {
		return 0u;
	}
	iocfat.mounted = 1u;
	iocfat_ready = 1u;
	return 0u;
}
