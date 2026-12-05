/*
 * KonaOS Mk2 format-4 validation and process loading.
 *
 * process_prepare binds the executable as a FILE and validates the header
 * and segment table before allocating its slot, CWD and seven primary
 * pages. It installs page-zero vectors and startup data, loads the image
 * and BSS, then segment objects and CODE views. ROMFS payloads copy from
 * ROM pages directly; other FILE reads use page-list descriptors bounded
 * by KOS_IPC_DESC_MAX, seeking only between nonconsecutive reads.
 * Normal load failures release views, objects and pages and attempt source
 * unbind; the unexpected missing-handle branch has no explicit unbind. The child
 * becomes RUNNING only through the common launch gate.
 * Loader metadata stays in its cold set; cross-set inputs use stack copies.
 */

#include "kernel/syscall/rt.h"
#include "process.h"
#include "kos/errno.h"
#include "kos/syscall.h"
#include "kos/object.h"
#include "kos/protocol.h"
#include "romfs.h"
#include "kernel/ipc/ipc.h"
#include "kernel/syscall/diag.h"
#include "kernel/syscall/xmem.h"
#include "kernel.h"
#include "kernel/vfs/vfs.h"
#include "kernel/memory/mk2/pages.h"
#include "kernel/memory/mk2/view.h"
#define EXEC_BOARD EXE_BOARD_MK2
/*
 * exec_ns_call borrows the live FILE and frame for one synchronous
 * metadata/seek call; dir is evaluated but ignored, no descriptor is
 * supplied. Reads go through
 * exec_payload.
 */
#define exec_ns_call(file, frame, length, dir) \
	((void)(dir), vfs_ns_file_call((file)->number, (file)->object, \
				       (frame), (const uint8_t *)0, 0u, \
				       (length)))

/**
 * Serialized loader cold-set-0 header scratch, stable for the whole load.
 * Never pass its pointer to a callee that evicts this cold set; copy cross-
 * set inputs to stack first.
 */
static struct exe_header exe_pending_header;

/**
 * Serialized loader cold-set-0 segment rows, bounded by EXE_MAX_SEGMENTS and
 * retained through validation/load. exe_clash consults this exact storage;
 * rows are not reentrant or independent caller state.
 */
static struct exe_segment exe_pending_segments[EXE_MAX_SEGMENTS];

#if defined(__SDCC)
_Static_assert(sizeof(exe_pending_segments) <= 256u,
	       "the segment table must stay small enough for loader data");
#endif

/* --- format validation ------------------------------------------------ */

/**
 * Validate four borrowed zone bytes and return their occupied logical-page
 * bitmap. Bit 0 signals invalid use/count/bounds or overlap; valid zones
 * cover only pages 1..6. No state change; zones must be nonnull and readable.
 */
static uint8_t exe_zone_pages(const uint8_t *zones)
{
	uint8_t used = 0u;
	uint8_t i;

	for (i = 0u; i < EXE_ZONES_MAX; ++i) {
		uint8_t byte = zones[i];
		uint8_t first = EXE_ZONE_FIRST(byte);
		uint8_t count = EXE_ZONE_COUNT(byte);
		uint8_t use = EXE_ZONE_USE(byte);
		uint8_t bits = 0u;

		if (byte == 0u) {
			continue;
		}
		if ((use != EXE_ZONE_USE_DATA && use != EXE_ZONE_USE_CODE) ||
		    first == 0u || count == 0u || (uint8_t)(first + count) > 7u) {
			return 1u;
		}
		while (count-- != 0u) {
			bits = (uint8_t)((bits << 1) | 1u);
		}
		bits = (uint8_t)(bits << first);
		if ((used & bits) != 0u) {
			return 1u;
		}
		used = (uint8_t)(used | bits);
	}
	return used;
}

/**
 * Test one already bounded file extent against header, primary payload, table
 * and first rows segment payloads. Identity of the offset field suppresses
 * self-comparison; zero-sized extents do not clash. exe_pending_segments must
 * contain the rows being validated; no allocation or mutation.
 */
static uint8_t exe_clash(const struct exe_header *header, const uint32_t *at,
			 uint16_t size, uint8_t rows)
{
	static const uint32_t header_at = 0u;
	const uint32_t *other;
	uint16_t other_size;
	uint8_t i;

	for (i = 0u; i < (uint8_t)(rows + 3u); ++i) {
		if (i == 0u) {
			other = &header_at;
			other_size = EXE_MK2_HEADER_SIZE;
		} else if (i == 1u) {
			other = &header->primary_payload_offset;
			other_size = header->image_size;
		} else if (i == 2u) {
			other = &header->segment_table_offset;
			other_size = (uint16_t)((uint16_t)header->segment_count *
						EXE_SEGMENT_ENTRY_SIZE);
		} else {
			other = &exe_pending_segments[i - 3u].payload_offset;
			other_size = exe_pending_segments[i - 3u].image_size;
		}
		if (other != at && size != 0u && other_size != 0u &&
		    *at < *other + other_size && *other < *at + size) {
			return 1u;
		}
	}
	return 0u;
}

/**
 * Validate format-4/ABI-2/Mk2 metadata before any child allocation. Return
 * the first EXE_EXEC_ERR_* refusal; null header yields ARG, out may be null.
 * On success optionally publish geometry, without changing the header. Input
 * and pending segment scratch belong to the serialized loader; no mapping or
 * IFF transition occurs locally.
 *
 * Implementation walkthrough:
 * 1. Validate identity, versions, board and scalar header limits before deriving
 * extents.
 * 2. Check table/payload extents and overlap in 32 bits before geometry
 * arithmetic.
 * 3. Derive stack/image/BSS fit below common, rejecting subtraction underflow
 * first.
 * 4. Reject malformed zones and stack/entry collisions so permanent execution
 * remains
 * visible.
 * 5. Publish optional geometry only after every check; refusal leaves output
 * untouched.
 */
int exe_validate_header(const struct exe_header *header, uint32_t file_size,
			struct exe_geometry *out)
{
	uint32_t end;
	uint16_t stack_base;
	uint16_t room;
	uint8_t pages;
	uint8_t page;

	/* Phase 1: Validate identity, versions, board and scalar header limits before
	 * deriving extents.
	 */
	if (header == (const struct exe_header *)0) {
		return EXE_EXEC_ERR_ARG;
	}
	if (header->magic[0] != EXE_MAGIC_0 ||
	    header->magic[1] != EXE_MAGIC_1 ||
	    header->magic[2] != EXE_MAGIC_2 ||
	    header->magic[3] != EXE_MAGIC_3) {
		return EXE_EXEC_ERR_MAGIC;
	}
	if (header->format_version != EXE_MK2_FORMAT_VERSION) {
		return EXE_EXEC_ERR_FORMAT;
	}
	if (header->abi_version != EXE_MK2_ABI_VERSION) {
		return EXE_EXEC_ERR_ABI;
	}
	if (header->flags != EXE_FLAG_NONE) {
		return EXE_EXEC_ERR_FLAGS;
	}
	if (header->board != EXEC_BOARD) {
		return EXE_EXEC_ERR_BOARD;
	}
	if (header->header_size != EXE_MK2_HEADER_SIZE ||
	    header->reserved != 0u) {
		return EXE_EXEC_ERR_HEADER;
	}
	if (header->image_size == 0) {
		return EXE_EXEC_ERR_IMAGE;
	}
	if (file_size != header->file_size) {
		return EXE_EXEC_ERR_FILESIZE;
	}
	if (header->entry_offset >= header->image_size) {
		return EXE_EXEC_ERR_ENTRY;
	}
	if (header->stack_size < EXE_MIN_STACK_SIZE) {
		return EXE_EXEC_ERR_STACK;
	}
	if (header->segment_count > EXE_MAX_SEGMENTS ||
	    header->total_segment_pages > EXE_MAX_SEGMENT_PAGES) {
		return EXE_EXEC_ERR_SEG_SLOTS;
	}

	/* Phase 2: Check table/payload extents and overlap in 32 bits before geometry
	 * arithmetic.
	 */
	end = header->segment_table_offset +
	      (uint16_t)((uint16_t)header->segment_count *
			 EXE_SEGMENT_ENTRY_SIZE);
	if (end < header->segment_table_offset || end > file_size) {
		return EXE_EXEC_ERR_SEG_TABLE;
	}
	end = header->primary_payload_offset + header->image_size;
	if (end < header->primary_payload_offset || end > file_size ||
	    header->primary_payload_offset < EXE_MK2_HEADER_SIZE) {
		return EXE_EXEC_ERR_FILESIZE;
	}
	if (exe_clash(header, &header->segment_table_offset,
		      (uint16_t)((uint16_t)header->segment_count *
				 EXE_SEGMENT_ENTRY_SIZE), 0u) != 0u) {
		return EXE_EXEC_ERR_SEG_TABLE;
	}
	/*
	 * Stack is [stack_top-stack_size, stack_top), above 0100h;
	 * image and BSS occupy the lower permanent range.
	 */
	/* Phase 3: Derive stack/image/BSS fit below common, rejecting subtraction
	 * underflow first.
	 */
	if (header->stack_top > EXE_STACK_TOP) {
		return EXE_EXEC_ERR_STACK;
	}
	if (header->stack_size > header->stack_top ||
	    (uint16_t)(header->stack_top - header->stack_size) <
		    EXE_LOAD_BASE) {
		return EXE_EXEC_ERR_COLLISION;
	}
	stack_base = (uint16_t)(header->stack_top - header->stack_size);
	room = (uint16_t)(stack_base - EXE_LOAD_BASE);
	if (header->image_size > room) {
		return EXE_EXEC_ERR_IMAGE_END;
	}
	if (header->bss_size > (uint16_t)(room - header->image_size)) {
		return EXE_EXEC_ERR_BSS_END;
	}

	/* Phase 4: Reject malformed zones and stack/entry collisions so permanent
	 * execution remains visible.
	 */
	pages = exe_zone_pages(header->zones);
	if ((pages & 1u) != 0u) {
		return EXE_EXEC_ERR_ZONE;
	}
	for (page = (uint8_t)(stack_base >> 13);
	     page <= (uint8_t)((uint16_t)(header->stack_top - 1u) >> 13);
	     ++page) {
		if ((pages & (uint8_t)(1u << page)) != 0u) {
			return EXE_EXEC_ERR_ZONE;
		}
	}
	if ((pages & (uint8_t)(1u << (uint8_t)((EXE_LOAD_BASE +
						 header->entry_offset) >>
						13))) != 0u) {
		return EXE_EXEC_ERR_ENTRY;
	}

	/* Phase 5: Publish optional geometry only after every check; refusal leaves
	 * output untouched.
	 */
	if (out != (struct exe_geometry *)0) {
		out->image_size = header->image_size;
		out->bss_size = header->bss_size;
		out->entry = (uint16_t)(EXE_LOAD_BASE + header->entry_offset);
		out->stack_size = header->stack_size;
		out->stack_base = stack_base;
		out->stack_top = header->stack_top;
	}
	return EXE_EXEC_OK;
}

/**
 * Validate sequential ids, kinds, payload bounds/disjointness and zone/link
 * placement, then reconcile total rounded page demand. header must have
 * passed header validation; rows must be readable for segment_count and agree
 * with exe_pending_segments used by exe_clash. Return first granular
 * EXE_EXEC_ERR_* or OK. No output mutation or allocation.
 *
 * Implementation walkthrough:
 * 1. Validate each sequential segment identity/kind before interpreting its
 * payload
 * and zone.
 * 2. Reject malformed or overlapping extents using already loaded prior table
 * rows.
 * 3. Separate unbound DATA blobs from zone-bound rows with matching
 * kind/base/capacity.
 * 4. Accumulate rounded page demand, then compare declared total after the last
 * row.
 */
int exe_validate_segments(const struct exe_header *header,
			  const struct exe_segment *rows)
{
	const struct exe_segment *row = rows;
	uint32_t end;
	uint16_t size;
	uint8_t total = 0u;
	uint8_t byte;
	uint8_t i;

	/* Phase 1: Validate each sequential segment identity/kind before interpreting its
	 * payload and zone.
	 */
	for (i = 0u; i < header->segment_count; ++i, ++row) {
		if (row->id != (uint8_t)(i + 1u)) {
			return EXE_EXEC_ERR_SEGMENT;
		}
		if (row->kind != EXE_SEG_KIND_CODE &&
		    row->kind != EXE_SEG_KIND_DATA) {
			return EXE_EXEC_ERR_SEG_KIND;
		}

		/* Phase 2: Reject malformed or overlapping extents using already loaded prior
		 * table rows.
		 */
		end = row->payload_offset + row->image_size;
		if (row->image_size == 0u || row->flags != 0u ||
		    row->reserved != 0u ||
		    row->bss_size > (uint16_t)(EXE_SEG_MAX_BYTES -
					       row->image_size) ||
		    end < row->payload_offset || end > header->file_size ||
		    exe_clash(header, &row->payload_offset, row->image_size,
			      i) != 0u) {
			return EXE_EXEC_ERR_SEGMENT;
		}
		size = (uint16_t)(row->image_size + row->bss_size);

		/* Phase 3: Separate unbound DATA blobs from zone-bound rows with matching
		 * kind/base/capacity.
		 */
		if (row->zone == 0u) {
			if (row->kind != EXE_SEG_KIND_DATA ||
			    row->link_base != 0u) {
				return EXE_EXEC_ERR_SEGMENT;
			}
		} else {
			if (row->zone > EXE_ZONES_MAX) {
				return EXE_EXEC_ERR_ZONE;
			}
			byte = header->zones[row->zone - 1u];
			if (EXE_ZONE_USE(byte) !=
			    ((row->kind == EXE_SEG_KIND_CODE)
			     ? EXE_ZONE_USE_CODE : EXE_ZONE_USE_DATA)) {
				return EXE_EXEC_ERR_ZONE;
			}
			if (row->link_base !=
				    (uint16_t)((uint16_t)EXE_ZONE_FIRST(byte)
					       << 13) ||
			    size > (uint16_t)((uint16_t)EXE_ZONE_COUNT(byte)
					      << 13)) {
				return EXE_EXEC_ERR_SEGMENT;
			}
		}
		/* Phase 4: Accumulate rounded page demand, then compare declared total after the
		 * last row.
		 */
		total = (uint8_t)(total + (uint8_t)(size >> 13) +
				  (uint8_t)((size & 0x1FFFu) != 0u));
	}
	return (total == header->total_segment_pages) ? EXE_EXEC_OK
						     : EXE_EXEC_ERR_SEG_SLOTS;
}


/**
 * Build one descriptor-less synchronous metadata/seek FILE request from a
 * live borrowed handle. Return provider status and optionally copy its reply
 * to reply, even on error. file and reply must survive provider remapping; no
 * handle ownership transfers.
 */
static int exec_file_call(const struct vfs_handle_entry *file, uint8_t op,
			  uint8_t arg0, uint16_t arg1, uint16_t length,
			  uint8_t dir, struct kos_ipc_frame *reply)
{
	struct kos_ipc_frame frame;
	int result;

	frame.op = op;
	frame.flags = 0u;
	frame.desc = KOS_IPC_DESC_NONE;
	frame.arg0 = arg0;
	frame.arg1 = arg1;
	frame.payload[0] = file->object;
	result = exec_ns_call(file, &frame, length, dir);
	if (reply != (struct kos_ipc_frame *)0) {
		*reply = frame;
	}
	return result;
}

/**
 * Read live FILE metadata and decode its little-endian 32-bit size into
 * nonnull size only after nonnegative provider status. Negative status is
 * passed through; metadata reply length is trusted.
 */
static int exec_file_size(const struct vfs_handle_entry *file,
			  uint32_t *size)
{
	struct kos_ipc_frame frame;
	int result;

	result = exec_file_call(file, KFILE_OP_META, 0u, 0u, 0u,
				KOS_IPC_DESC_NONE, &frame);
	if (result < 0) {
		return result;
	}
	*size = (uint32_t)frame.payload[4] |
		((uint32_t)frame.payload[5] << 8) |
		((uint32_t)frame.payload[6] << 16) |
		((uint32_t)frame.payload[7] << 24);
	return 0;
}

/**
 * Seek a live bound FILE to absolute 32-bit offset with no descriptor. Return
 * provider status unchanged; payload bytes carry offset little-endian. Does
 * not itself update exec_pos.
 */
static int exec_seek(const struct vfs_handle_entry *file, uint32_t offset)
{
	struct kos_ipc_frame frame;
	int result;

	frame.op = KFILE_OP_SEEK;
	frame.flags = 0u;
	frame.desc = KOS_IPC_DESC_NONE;
	frame.arg0 = KFS_SEEK_SET;
	frame.arg1 = 0u;
	frame.payload[0] = file->object;
	frame.payload[1] = (uint8_t)offset;
	frame.payload[2] = (uint8_t)(offset >> 8);
	frame.payload[3] = (uint8_t)(offset >> 16);
	frame.payload[4] = (uint8_t)(offset >> 24);
	result = exec_ns_call(file, &frame, 0u, KOS_IPC_DESC_NONE);
	return result;
}

/*
 * The bound executable's FILE position after the last read: a read that
 * continues there takes no seek.  Unknown until the header is read.
 */
#define EXEC_POS_UNKNOWN 0xFFFFFFFFul
/**
 * Serialized bound FILE stream position after last requested read;
 * EXEC_POS_UNKNOWN forces initial seek. Failed read aborts load despite
 * optimistic cursor advance, and next header read resets it.
 */
static uint32_t exec_pos;

static int exec_payload(const struct vfs_handle_entry *file,
			uint32_t offset, const uint8_t *map, uint16_t addr,
			uint16_t length);

/**
 * Reset serialized exec_pos to unknown, then read the fixed header into cold
 * loader-owned scratch. Convert payload READ refusal to FILESIZE; propagate
 * other results. No allocation, and no scratch pointer escapes this cold set.
 */
static int exec_read_header(const struct vfs_handle_entry *file)
{
	int result;

	exec_pos = EXEC_POS_UNKNOWN;
	result = exec_payload(file, 0u, (const uint8_t *)0,
			      (uint16_t)&exe_pending_header,
			      EXE_MK2_HEADER_SIZE);
	return (result == EXE_EXEC_ERR_READ) ? EXE_EXEC_ERR_FILESIZE : result;
}

/*
 * The loader reads forward from a fixed offset and never needs the reply
 * position, so no KFILE_OP_SEEK/CUR/END use exists.
 */

/**
 * Attempt unbind of file->number for pid; release/close status is
 * intentionally ignored. The borrowed handle entry must remain valid until
 * its number is read. No guaranteed provider acknowledgment.
 */
static void exec_close(const struct vfs_handle_entry *file, uint8_t pid)
{
	(void)vfs_ns_unbind(pid, file->number);
}


/* `length` bytes at `offset` into the loader's own `dst`. */
#define exec_stream(file, offset, dst, length) \
	exec_payload((file), (offset), (const uint8_t *)0, (uint16_t)(dst), \
		     (length))

/**
 * Read the declared segment table into serialized cold loader scratch when
 * nonempty, then validate all rows. Header has passed validation; return read
 * or row error unchanged. No process resources are acquired.
 */
static int exec_read_segments(const struct vfs_handle_entry *file,
			      const struct exe_header *header)
{
	int result;

	if (header->segment_count != 0u) {
		result = exec_stream(file, header->segment_table_offset,
				     (uint8_t *)exe_pending_segments,
				     (uint16_t)((uint16_t)header->segment_count *
						EXE_SEGMENT_ENTRY_SIZE));
		if (result != EXE_EXEC_OK) {
			return result;
		}
	}
	return exe_validate_segments(header, exe_pending_segments);
}


/**
 * Common three-byte JP syscall gate template copied to child 0030h; borrowed
 * immutable linked bytes, not executed by loader.
 */
extern const uint8_t kos_process_page_zero_vector[];
/**
 * Common three-byte view RST28 template copied to child page zero. The view
 * gate owns subsequent mapping/activation behavior.
 */
extern const uint8_t kos_view_vector[];
/**
 * Immutable loader-local JP KOS_RT_VECTOR template copied to child 0066h. The
 * common RT vector target is independent mutable routing state.
 */
static const uint8_t exec_nmi_entry[3] = {
	0xC3u, (uint8_t)KOS_RT_VECTOR, (uint8_t)(KOS_RT_VECTOR >> 8)
};

/**
 * Reserve slot, optional inherited CWD and seven primary pages, then
 * construct zone plan, page zero and startup tail. zones must point to four
 * readable bytes; NULL is not accepted. Tail window/length is prevalidated by
 * caller. Copy zones to stack before crossing to cold set 1, which evicts
 * loader metadata. Return pid or negative error; allocation refusals release
 * the slot/resources. Page copies cannot report failure after allocation.
 *
 * Implementation walkthrough:
 * 1. Reserve slot before optional inherited CWD; refusal leaves no pages held.
 * 2. Invalidate cached image before allocating seven pages and publishing child
 * identity.
 * 3. Copy four required zone bytes to stack before cold-set crossing evicts header
 * storage.
 * 4. Initialize page zero/vectors before copying startup metadata and caller tail.
 */
static int exec_child_pages(uint8_t parent_pid, uint16_t args,
			    uint16_t args_length, uint8_t with_cwd,
			    const uint8_t *zones)
{
	uint8_t head[2];
	uint8_t *image;
	uint8_t pid;
	int result;

	/* Phase 1: Reserve slot before optional inherited CWD; refusal leaves no pages
	 * held.
	 */
	result = process_slot_alloc();
	if (result < 0) {
		return result;
	}
	pid = (uint8_t)result;
	/*
	 * The child's CWD slot before any page is taken: a full pool fails
	 * the launch cleanly.  The child inherits the parent's CWD (or `/`
	 * for the kernel launcher).
	 */
	if (with_cwd != 0u) {
		result = vfs_process_start(pid, parent_pid);
		if (result != 0) {
			process_slot_release(pid);
			return result;
		}
	}
	/* Phase 2: Invalidate cached image before allocating seven pages and publishing
	 * child identity.
	 */
	image = kos_dat_images[pid];
	/*
	 * The row is about to change: the working bank may hold its last
	 * process's copy.
	 */
	kos_dat_cache_drop();
	if (kos_pages_alloc(pid, (uint8_t)(KOS_DAT_ENTRIES - 1u), image) !=
	    0) {
		process_slot_release(pid);
		return -KOS_ENOSPC;
	}
	image[KOS_DAT_ENTRIES - 1u] = kos_dat_common_page();
	process_table[pid].bank = image[0];
	process_table[pid].parent = parent_pid;
	process_table[pid].flags = (parent_pid == PROCESS_KERNEL_PARENT)
		? PROCESS_FLAG_KERNEL_PARENT : 0;
	/*
	 * Every zone page's default backing is the page the child owns at
	 * that entry: no other allocation.  The plan crosses to cold set 1
	 * as a copy on the stack: `zones` is the header in this set's
	 * window, which the crossing evicts.
	 */
	/* Phase 3: Copy four required zone bytes to stack before cold-set crossing evicts
	 * header storage.
	 */
	{
		uint8_t plan[KOS_ZONES_MAX];

		plan[0] = zones[0];
		plan[1] = zones[1];
		plan[2] = zones[2];
		plan[3] = zones[3];
		kos_zone_plan_set(pid, plan);
	}

	/* Phase 4: Initialize page zero/vectors before copying startup metadata and
	 * caller tail.
	 */
	kos_pages_zero(image, 0u, KOS_PAGE_ZERO_END);
	kos_pages_copy((const uint8_t *)0,
		       (uint16_t)kos_process_page_zero_vector, image, 0x0030u,
		       3u);
	kos_pages_copy((const uint8_t *)0, (uint16_t)kos_view_vector, image,
		       KOS_VIEW_VECTOR, 3u);
	kos_pages_copy((const uint8_t *)0, (uint16_t)exec_nmi_entry, image,
		       KOS_NMI_ENTRY, 3u);
	head[0] = KOS_STARTUP_VERSION;
	head[1] = (uint8_t)args_length;
	kos_pages_copy((const uint8_t *)0, (uint16_t)head, image,
		       KOS_STARTUP_BASE, 2u);
	/*
	 * The caller's raw tail, byte-exact, through its current mapping;
	 * the NUL after it is page zero's.
	 */
	if (args_length != 0u) {
		kos_pages_copy(kos_caller_map(), args, image,
			       (uint16_t)(KOS_STARTUP_BASE + 2u), args_length);
	}
	return (int)pid;
}

#if KOS_TARGET_TEST_BUILD
/* TEST-ONLY HOOK: raw-ROM input for the process acceptance image. */
int process_prepare_program(const struct process_program *program,
			    uint8_t parent_pid, uint16_t args,
			    uint16_t args_length, struct process_child *child)
{
	uint8_t rom[KOS_DAT_ENTRIES];
	uint8_t *image;
	uint8_t pid;
	uint8_t i;
	int result;

	if (program == (const struct process_program *)0 ||
	    child == (struct process_child *)0 ||
	    args_length > KOS_STARTUP_TAIL_MAX ||
	    (uint32_t)EXE_LOAD_BASE + program->size + program->bss >
		    (uint32_t)EXE_STACK_TOP - EXE_MIN_STACK_SIZE) {
		return -KOS_EINVAL;
	}
	result = exec_child_pages(parent_pid, args, args_length, 1u,
				 (const uint8_t *)0);
	if (result < 0) {
		return result;
	}
	pid = (uint8_t)result;
	image = kos_dat_images[pid];
	for (i = 0u; i < KOS_DAT_ENTRIES; ++i) {
		rom[i] = (uint8_t)(program->page + i);
	}
	kos_pages_copy(rom, program->offset, image, EXE_LOAD_BASE,
		       program->size);
	kos_pages_zero(image, (uint16_t)(EXE_LOAD_BASE + program->size),
		       program->bss);

	child->pid = pid;
	child->bank = image[0];
	child->entry = program->entry;
	child->stack_top = EXE_STACK_TOP;
	return 0;
}

#endif /* KOS_TARGET_TEST_BUILD */

/**
 * Stack-owned snapshot of eight system DAT page ids, used to describe loader
 * destination across provider remaps. Logical addr indexes these pages; no
 * packed public ABI or lifetime beyond exec_payload.
 */
struct exec_dat {
	uint8_t page[KOS_DAT_ENTRIES];
};

/**
 * Read length bytes from a live FILE at 32-bit offset into map/addr; NULL map
 * means loader system memory. Caller supplies valid page lists, extents and
 * writable destination. ROMFS uses direct page copy; other providers receive
 * bounded page-list descriptors and seek only on discontinuity. Return native
 * negative provider status or EXE_EXEC_ERR_READ on short read. Partial writes
 * remain for caller rollback; shared exec_pos permits one load only.
 *
 * Implementation walkthrough:
 * 1. Use ROMFS direct-page path when available; short read refuses immediately.
 * 2. Snapshot destination system page ids on stack before provider can evict
 * loader
 * cold data.
 * 3. Stream descriptor-bounded chunks, seeking only when requested offset differs
 * from cursor.
 * 4. Advance optimistic cursor before provider call; any failed/short read aborts
 * load.
 * 5. Commit completed chunk progress; partial destination bytes remain for outer
 * rollback.
 */
static int exec_payload(const struct vfs_handle_entry *file,
			uint32_t offset, const uint8_t *map, uint16_t addr,
			uint16_t length)
{
	struct kos_ipc_frame frame;
	struct exec_dat here;
	int result;

	/* Phase 1: Use ROMFS direct-page path when available; short read refuses
	 * immediately.
	 */
	if (file->endpoint == VFS_NS_FILE_ENDPOINT) {
		if (romfs_read_pages(&file->u.ns.romfs, offset, map, addr,
				     length) != (int)length) {
			return EXE_EXEC_ERR_READ;
		}
		return EXE_EXEC_OK;
	}
	/* Phase 2: Snapshot destination system page ids on stack before provider can
	 * evict loader cold data.
	 */
	if (map == (const uint8_t *)0) {
		here = *(volatile const struct exec_dat *)KOS_DAT_SYSTEM;
		map = here.page;
	}
	/* Phase 3: Stream descriptor-bounded chunks, seeking only when requested offset
	 * differs from cursor.
	 */
	while (length != 0u) {
		uint16_t chunk = (length > KOS_IPC_DESC_MAX)
			? (uint16_t)KOS_IPC_DESC_MAX : length;

		if (offset != exec_pos) {
			result = exec_seek(file, offset);
			if (result != 0) {
				return result;
			}
		}

		/* Phase 4: Advance optimistic cursor before provider call; any failed/short read
		 * aborts load.
		 */
		exec_pos = offset + chunk;
		frame.op = KFILE_OP_READ;
		frame.flags = 0u;
		frame.desc = KOS_IPC_DESC_NONE;
		frame.arg0 = 0u;
		frame.arg1 = chunk;
		frame.payload[0] = file->object;
		result = vfs_ns_file_call(file->number, file->object, &frame,
					  map, addr, chunk);
		if (result < 0) {
			return result;
		}
		if (result != (int)chunk) {
			return EXE_EXEC_ERR_READ;
		}
		/* Phase 5: Commit completed chunk progress; partial destination bytes remain for
		 * outer rollback.
		 */
		offset = exec_pos;
		addr = (uint16_t)(addr + chunk);
		length = (uint16_t)(length - chunk);
	}
	return EXE_EXEC_OK;
}

/**
 * Load primary payload/BSS, allocate and fill each segment object, then pin
 * CODE views only after all segment bytes are ready. Header/table are
 * validated cold-set-0 scratch; only pid/id and stack page lists cross to
 * cold set 1. Return first failure without local rollback; process_prepare
 * owns source unbind and process_slot_release for all partial allocations.
 *
 * Implementation walkthrough:
 * 1. Load primary bytes before zeroing exactly its declared BSS.
 * 2. Allocate each segment, transfer payload and zero BSS; outer owner rolls back
 * failures.
 * 3. After segment loading, publish pinned CODE views; no unresolved provider
 * state
 * crosses launch.
 */
static int exec_load_child(const struct vfs_handle_entry *file,
			   const struct exe_header *header, uint8_t pid,
			   uint8_t *image)
{
	const struct exe_segment *segment;
	uint8_t i;
	int result;

	/* Phase 1: Load primary bytes before zeroing exactly its declared BSS. */
	result = exec_payload(file, header->primary_payload_offset, image,
			      EXE_LOAD_BASE, header->image_size);
	if (result != EXE_EXEC_OK) {
		return result;
	}
	kos_pages_zero(image, (uint16_t)(EXE_LOAD_BASE + header->image_size),
		       header->bss_size);
	/* Phase 2: Allocate each segment, transfer payload and zero BSS; outer owner
	 * rolls back failures.
	 */
	segment = exe_pending_segments;
	for (i = 0u; i < header->segment_count; ++i, ++segment) {
		uint8_t pages[KOS_DAT_ENTRIES]; /* the gate stack: common */

		if (kos_xmem_segment_alloc(pid, segment->id, segment->kind,
					   segment->zone,
					   (uint16_t)(segment->image_size +
						      segment->bss_size),
					   pages) != 0) {
			return EXE_EXEC_ERR_NOSPACE;
		}
		result = exec_payload(file, segment->payload_offset, pages, 0u,
				      segment->image_size);
		if (result != EXE_EXEC_OK) {
			return result;
		}
		kos_pages_zero(pages, segment->image_size, segment->bss_size);
	}
	/* Phase 3: After segment loading, publish pinned CODE views; no unresolved
	 * provider state crosses launch.
	 */
	segment = exe_pending_segments;
	for (i = 0u; i < header->segment_count; ++i, ++segment) {
		if (segment->kind == EXE_SEG_KIND_CODE) {
			result = kos_xmem_code_view(pid, segment->id);
			if (result < 0) {
				return result;
			}
		}
	}
	return EXE_EXEC_OK;
}

/**
 * Prepare a SUSPENDED child from a borrowed NUL-terminated VFS path. Validate
 * tail length/null outputs, bind and inspect FILE metadata before reserving
 * child resources. parent_pid is a valid process id or PROCESS_KERNEL_PARENT.
 * args_length is 0..KOS_STARTUP_TAIL_MAX; args is ignored at zero, otherwise
 * a caller-prevalidated current-map buffer. Copy the tail verbatim and append
 * NUL in child startup block at 0080h. Loader scratch stays in cold storage
 * rather than placing buffers larger than 32 bytes on the SYS_EXEC common
 * gate stack; preparation fully returns before launch. Return native negative
 * provider/allocation error or granular EXE_EXEC_ERR_*; child is written only
 * on complete success. Normal failure paths unbind source and roll back
 * allocated slot; an unexpected missing handle after bind returns EINVAL
 * without explicit unbind. No RUNNING publication occurs here.
 *
 * Implementation walkthrough:
 * 1. Validate local arguments before holding path workspace and binding a source
 * FILE.
 * 2. Reject non-FILE source and inspect bound entry; missing entry has no explicit
 * unbind.
 * 3. Validate metadata/header/table before child slot or pages are acquired.
 * 4. Reserve child resources only after metadata succeeds; close source on
 * refusal.
 * 5. Load all payloads/views, close source, then roll back partial child on error.
 * 6. Publish prepared value only after source lifetime and all fallible steps end.
 */
int process_prepare(const char *path, uint8_t parent_pid, uint16_t args,
		    uint16_t args_length, struct process_child *child)
{
	struct vfs_handle_entry *file;
	struct exe_geometry geo;
	uint8_t type = 0u;
	uint8_t pid;
	uint32_t file_size = 0u;
	int result;

	/* Phase 1: Validate local arguments before holding path workspace and binding a
	 * source FILE.
	 */
	if (path == (const char *)0 || child == (struct process_child *)0 ||
	    args_length > KOS_STARTUP_TAIL_MAX) {
		return -KOS_EINVAL;
	}
	vfs_ws_enter(VFS_WS_VIEW_PATH);
	result = vfs_ns_bind(vfs_owner_current(), path,
			     (uint16_t)KFS_O_READ, &type);
	vfs_ws_leave(VFS_WS_VIEW_PATH);
	if (result < 0) {
		return result;
	}
	/* Phase 2: Reject non-FILE source and inspect bound entry; missing entry has no
	 * explicit unbind.
	 */
	if (type != KOS_TYPE_FILE) {
		(void)vfs_ns_unbind(vfs_owner_current(), (uint8_t)result);
		return -KOS_EISDIR;
	}
	file = vfs_handle_find(vfs_owner_current(), (uint8_t)result);
	if (file == (struct vfs_handle_entry *)0) {
		return -KOS_EINVAL;
	}
	if (file->endpoint == VFS_NS_FILE_ENDPOINT &&
	    file->u.ns.romfs.flags != ROMFS_FLAG_EXE) {
		exec_close(file, vfs_owner_current());
		return EXE_EXEC_ERR_TYPE;
	}
	/* Phase 3: Validate metadata/header/table before child slot or pages are
	 * acquired.
	 */
	result = exec_file_size(file, &file_size);
	if (result == 0) {
		result = exec_read_header(file);
	}
	if (result == 0) {
		result = exe_validate_header(&exe_pending_header, file_size,
					     &geo);
	}
	if (result == 0) {
		result = exec_read_segments(file, &exe_pending_header);
	}
	if (result != 0) {
		exec_close(file, vfs_owner_current());
		return result;
	}
	/* Phase 4: Reserve child resources only after metadata succeeds; close source on
	 * refusal.
	 */
	result = exec_child_pages(parent_pid, args, args_length, 1u,
				  exe_pending_header.zones);
	if (result < 0) {
		exec_close(file, vfs_owner_current());
		return result;
	}
	pid = (uint8_t)result;
	/* Phase 5: Load all payloads/views, close source, then roll back partial child on
	 * error.
	 */
	result = exec_load_child(file, &exe_pending_header, pid,
				 kos_dat_images[pid]);
	exec_close(file, vfs_owner_current());
	if (result != EXE_EXEC_OK) {
		process_slot_release(pid);
		return result;
	}

	/* Phase 6: Publish prepared value only after source lifetime and all fallible
	 * steps end.
	 */
	child->pid = pid;
	child->bank = kos_dat_images[pid][0];
	child->entry = geo.entry;
	child->stack_top = geo.stack_top;
	return 0;
}
