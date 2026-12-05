/*
 * KonaOS Mk2 resident-driver loader and boot manifest reader. The
 * recovery-store manifest orders flat host-built driver plans. The loader
 * checks table and tier bounds, allocates nucleus-owned domain pages, installs
 * low vectors in domain page zero, copies payloads through DAT windows and
 * zeroes BSS. Endpoint/publication tables and dependencies are installed
 * before boot/init run through ipc_driver_run. Logical hot, boot/bulk and
 * mapped tiers retain their host-assigned addresses. A failed required driver
 * prevents normal boot. Acceptance ledgers use KOS_DRIVER_TEST_EVIDENCE;
 * production keeps error reporting.
 */

#include "mod.h"
#include "kos/errno.h"
#include "driver.h"
#include "kernel.h"
#include "process.h"
#include "romfs.h"

#include "kernel/ipc/ipc.h"
#include "kernel/memory/mk2/pages.h"
#include "kernel/syscall/diag.h"
#include "kernel/vfs/vfs.h"

/*
 * The plan and ledger lines are acceptance evidence the replay pins against
 * the packer's report; production links only the error lines . Target images
 * normally inherit the shared KOS_TARGET_TEST_BUILD guard.
 */
#ifndef KOS_TARGET_TEST_BUILD
#define KOS_TARGET_TEST_BUILD 0
#endif
#ifndef KOS_DRIVER_TEST_EVIDENCE
#define KOS_DRIVER_TEST_EVIDENCE KOS_TARGET_TEST_BUILD
#endif

/*
 * Destination tiers: the hot tier 6000h-DFFFh (the io role lives inside
 * 8000h-BFFFh, which the hot-tier bound already contains), the boot/bulk tier
 * 0000h-5FFFh. The host computed each address; these are the ranges the loader
 * checks.
 */
#define DRIVER_HOT_BASE  0x6000u
#define DRIVER_HOT_END   0xE000u
#define DRIVER_BOOT_END  0x6000u
/*
 * The mapped range (5.2): what a bulk-map span shows at 0000h-1FFFh, above the
 * driver domain's reserved page zero.
 */
#define DRIVER_MAPPED_BASE 0x0100u
#define DRIVER_MAPPED_END  0x2000u


/*
 * Manifest entry N's logical offset: 24 = 16 + 8, computed with shifts because
 * the kernel links no multiply runtime (kernel/romfs/romfs.c).
 */
#define DRIVER_MANIFEST_AT(n) \
	((uint16_t)(((uint16_t)(n) << 4) + ((uint16_t)(n) << 3)))

/**
 * Boot loader completion latch; set only after all manifest images succeed.
 * Failed loads retain partial permanent state with latch clear.
 */
static uint8_t driver_loader_ran;
#if KOS_DRIVER_TEST_EVIDENCE
static uint16_t driver_hot_ledger;
static uint16_t driver_boot_ledger;
static uint16_t driver_mapped_ledger;
/* MOD_SEGMENT_* - 1.  The sentinel and not 0 marks an absent role: a
 * boot or bulk segment may legitimately be placed at 0000h. */
#define DRIVER_ROLE_ABSENT 0xFFFFu
static uint16_t driver_role_base[5];
static const uint8_t *driver_report_name;
#endif

/**
 * Attempt borrowed NUL-terminated early-console diagnostic text; delivery
 * timeout can drop bytes silently. No allocation or result.
 */
static void driver_puts(const char *text)
{
	early_console_puts(text);
}

#if KOS_DRIVER_TEST_EVIDENCE
static void driver_put_hex16(uint16_t value)
{
	uint8_t shift;
	static const char digits[] = "0123456789ABCDEF";

	for (shift = 16u; shift != 0u; ) {
		shift = (uint8_t)(shift - 4u);
		early_console_putc(digits[(value >> shift) & 0x0Fu]);
	}
	early_console_putc('h');
}
#endif /* KOS_DRIVER_TEST_EVIDENCE */

#if KOS_DRIVER_TEST_EVIDENCE
/* Decimal without the SDCC division runtime (the kernel links no
 * arithmetic helpers): repeated subtraction of the powers of
 * ten, which for a 16-bit value is at most 50 iterations. */
static void driver_put_dec16(uint16_t value)
{
	static const uint16_t powers[5] = { 10000u, 1000u, 100u, 10u, 1u };
	uint8_t index;
	uint8_t started = 0u;

	for (index = 0u; index < 5u; ++index) {
		uint8_t digit = 0u;

		while (value >= powers[index]) {
			value = (uint16_t)(value - powers[index]);
			++digit;
		}
		if (digit != 0u || started != 0u || index == 4u) {
			started = 1u;
			early_console_putc((char)('0' + (char)digit));
		}
	}
}
#endif /* KOS_DRIVER_TEST_EVIDENCE */

/**
 * Emit one loader error line with optional borrowed name and result-class
 * text. Printing is best effort; result is not changed and no resources are
 * rolled back.
 */
static void driver_fail(const uint8_t *name, int result)
{
	driver_puts("driver loader: ");
	if (name != (const uint8_t *)0) {
		driver_puts((const char *)name);
		driver_puts(": ");
	}
	if (result == MOD_ENOENT) {
		driver_puts("no image");
	} else if (result == MOD_ENOTSUP) {
		driver_puts("copy");
	} else if (result == MOD_ENOSPC) {
		driver_puts("endpoint");
	} else if (result == MOD_EBUSY) {
		driver_puts("publication");
	} else {
		driver_puts("invalid");
	}
	driver_puts("\r\n");
}

/* --- container reads ----------------------------------------------------- */

/**
 * Read size bytes at borrowed file/at into writable record. Return EFORMAT on
 * short/error read, otherwise advance 16-bit at and return MOD_OK. Caller
 * validates table layout and nonwrapping offsets.
 */
static int driver_record(const romfs_file_t *file, uint16_t *at,
			  void *record, uint8_t size)
{
	if (romfs_read(file, *at, record, size) != (int)size) {
		return MOD_EFORMAT;
	}
	*at = (uint16_t)(*at + size);
	return MOD_OK;
}

/* --- the driver domain's pages ------------------------------------------- */

/**
 * The system page-0 image's page, the source of the low entry stubs a domain
 * page 0 carries.
 */
static const uint8_t driver_stub_page[1] = { KOS_SYSTEM_PAGE0 };

/**
 * Ensure nucleus-owned physical page for each nonempty logical extent, sharing
 * already allocated domain pages and installing low stubs when page 0 is
 * allocated. Return ENOTSUP on allocation refusal without freeing earlier
 * pages. Caller supplies tier-bounded nonwrapping extent; domain survives for
 * boot lifetime.
 *
 * Implementation walkthrough:
 * 1. Ignore empty extents; caller already validated tier bounds.
 * 2. Reuse domain pages or allocate nucleus ownership one page at a time.
 * 3. Install page-zero stubs before later driver use; earlier pages persist on
 * allocation failure.
 */
static int driver_domain_pages(uint16_t base, uint16_t length)
{
	uint8_t first = (uint8_t)(base >> KOS_DAT_PAGE_SHIFT);
	uint8_t last = (uint8_t)((uint16_t)(base + length - 1u) >>
				 KOS_DAT_PAGE_SHIFT);

	/*
	 * Phase 1 — Ignore empty extents; caller already validated tier bounds.
	 */
	if (length == 0u) {
		return MOD_OK;
	}
	kos_driver_domain[KOS_DAT_ENTRIES - 1u] = kos_dat_common_page();
	/*
	 * Phase 2 — Reuse domain pages or allocate nucleus ownership one page at a
	 * time.
	 */
	for (; first <= last; ++first) {
		if (kos_driver_domain[first] != 0u) {
			continue;
		}
		if (kos_pages_alloc(KOS_PAGE_PID_NUCLEUS, 1u,
				    &kos_driver_domain[first]) != 0) {
			return MOD_ENOTSUP;
		}
		/*
		 * Phase 3 — Install page-zero stubs before later driver use; earlier pages
		 * persist on allocation failure.
		 */
		if (first == 0u) {
			kos_pages_copy(driver_stub_page, 0u, kos_driver_domain,
				       0u, KOS_PAGE_ZERO_END);
		}
	}
	return MOD_OK;
}

/**
 * Allocate domain pages then copy borrowed file payload at offset into
 * dst/length. Return ENOTSUP for allocation or EFORMAT for short read; partial
 * pages/data remain owned by permanent boot domain.
 */
static int driver_place(const romfs_file_t *file, uint16_t offset,
			 uint16_t dst, uint16_t length)
{
	if (driver_domain_pages(dst, length) != MOD_OK) {
		return MOD_ENOTSUP;
	}
	if (romfs_read_pages(file, offset, kos_driver_domain, dst,
			     length) != (int)length) {
		return MOD_EFORMAT;
	}
	return MOD_OK;
}

/**
 * Allocate domain pages then zero dst/length; return MOD_OK or ENOTSUP. Caller
 * supplies bounded extent; previously acquired pages are retained on refusal.
 */
static int driver_zero(uint16_t dst, uint16_t length)
{
	if (driver_domain_pages(dst, length) != MOD_OK) {
		return MOD_ENOTSUP;
	}
	kos_pages_zero(kos_driver_domain, dst, length);
	return MOD_OK;
}

/**
 * Invoke validated boot entry masked through ipc_driver_run, discard its
 * result and return MOD_OK. Boot callback has no acknowledged failure
 * convention here.
 */
static int driver_run_boot(uint16_t entry)
{
	(void)ipc_driver_run(entry, 0u, 1u);
	return MOD_OK;
}

/**
 * Invoke validated hot init with fixed bootstrap bundle; translate nonzero
 * 8-bit result to MOD_EINVAL, zero to MOD_OK. Boot domain remains installed on
 * failure.
 */
static int driver_run_init(uint16_t entry)
{
	return ipc_driver_run(entry, (uint16_t)driver_boot(), 0u) != 0u
		? MOD_EINVAL : MOD_OK;
}

/*
 * The plan line the acceptance transcript pins: the roles in the order
 * tools/modpack.py's `drivers` command prints them, absent roles left out.
 * Evidence only: production does not link it.
 */
#if KOS_DRIVER_TEST_EVIDENCE
static void driver_report(void)
{
	static const uint8_t order[5] = {
		MOD_SEGMENT_HOT, MOD_SEGMENT_IO,
		MOD_SEGMENT_BOOT, MOD_SEGMENT_BULK, MOD_SEGMENT_MAPPED
	};
	static const char *const names[5] = {
		" hot ", " boot ", " io ", " bulk ", " mapped "
	};
	uint8_t index;

	driver_puts("driver ");
	driver_puts((const char *)driver_report_name);
	driver_puts(":");
	for (index = 0u; index < 5u; ++index) {
		uint8_t role = order[index];
		uint16_t base = driver_role_base[role - 1u];

		if (base != DRIVER_ROLE_ABSENT) {
			driver_puts(names[role - 1u]);
			driver_put_hex16(base);
		}
	}
	driver_puts("\r\n");
}
#endif /* KOS_DRIVER_TEST_EVIDENCE */

/* --- one image's flat plan ------------------------------------------------ */

/**
 * Consume validated nonnull flat file/header plan: place segments/BSS,
 * endpoints, dependencies and publications before boot/init. Return first
 * MOD_* error. Allocated domain pages, installed tables and successful
 * peripheral effects persist on failure; caller treats required image failure
 * as fatal boot refusal. Metadata records are stack copies that survive
 * cold/provider remaps.
 *
 * Implementation walkthrough:
 * 1. Place each validated tier segment and BSS before endpoint installation.
 * 2. Install host endpoints with owning bulk extent; prior pages/rows persist
 * on failure.
 * 3. Resolve dependency array then install publications before executing code.
 * 4. Run boot then init; failure returns without undoing permanent boot state.
 */
static int driver_load_image(const romfs_file_t *file,
			      const struct mod_header *header)
{
	struct mod_segment segment;
	uint16_t at = MOD_HEADER_SIZE;
	uint16_t boot_entry = MOD_NO_ENTRY;
	uint16_t hot_base = 0u;
	uint16_t hot_image = 0u;
	uint8_t number_high = 0u;
	uint8_t index;
	uint8_t count = header->segment_count;
	uint16_t bulk_base = 0u;
	uint16_t bulk_size = 0u;

#if KOS_DRIVER_TEST_EVIDENCE
	for (index = 0u; index < 5u; ++index) {
		driver_role_base[index] = DRIVER_ROLE_ABSENT;
	}
#endif

	/*
	 * Segment pass: place before installing, so a segment that fails its bounds
	 * costs no table state.
	 */
	/*
	 * Phase 1 — Place each validated tier segment and BSS before endpoint
	 * installation.
	 */
	for (index = 0u; index < count; ++index) {
		uint16_t end;
		uint16_t payload_at;

		if (driver_record(file, &at, &segment,
				   MOD_SEGMENT_SIZE) != MOD_OK) {
			return MOD_EFORMAT;
		}
		if (segment.role == 0u || segment.role > MOD_SEGMENT_MAPPED) {
			return MOD_EINVAL;
		}
		/*
		 * The whole allocation must sit in the segment's tier: this is what protects
		 * the fixed driver-bank layout. The sum wrapping (end < base) would put it
		 * outside every tier.
		 */
		end = (uint16_t)(segment.base + segment.image_size +
				 segment.bss_size);
		if (end < segment.base ||
		    end > ((segment.base >= DRIVER_HOT_BASE)
			   ? DRIVER_HOT_END : DRIVER_BOOT_END)) {
			return MOD_EFORMAT;
		}
		if (segment.role == MOD_SEGMENT_MAPPED &&
		    (segment.base < DRIVER_MAPPED_BASE ||
		     end > DRIVER_MAPPED_END)) {
			return MOD_EFORMAT;
		}
		if (segment.role == MOD_SEGMENT_HOT) {
			hot_base = segment.base;
			hot_image = segment.image_size;
		}
		if (segment.role == MOD_SEGMENT_BULK) {
			bulk_base = segment.base;
			bulk_size = (uint16_t)(segment.image_size +
					       segment.bss_size);
		}
		if (segment.entry != MOD_NO_ENTRY) {
			/*
			 * Only the boot role carries this entry. ipc_driver_run maps the domain
			 * page zero and domain entries for the call.
			 */
			if (segment.role != MOD_SEGMENT_BOOT ||
			    segment.entry >= DRIVER_BOOT_END) {
				return MOD_EINVAL;
			}
			boot_entry = segment.entry;
		}
		/*
		 * The copy walks the container with 16-bit offsets: refuse a payload range
		 * that wraps (the reader refuses a range that leaves the file).
		 */
		payload_at = (uint16_t)(header->payload_offset +
					segment.payload_offset);
		if (payload_at < header->payload_offset ||
		    (uint16_t)(payload_at + segment.image_size) < payload_at ||
		    driver_place(file, payload_at, segment.base,
				  segment.image_size) != MOD_OK) {
			return MOD_ENOTSUP;
		}
		if (segment.bss_size != 0u &&
		    driver_zero((uint16_t)(segment.base + segment.image_size),
				segment.bss_size) != MOD_OK) {
			return MOD_ENOTSUP;
		}
#if KOS_DRIVER_TEST_EVIDENCE
		if (segment.role == MOD_SEGMENT_HOT ||
		    segment.role == MOD_SEGMENT_IO) {
			driver_hot_ledger = (uint16_t)(
				driver_hot_ledger + segment.image_size +
				segment.bss_size);
		} else {
			driver_boot_ledger = (uint16_t)(
				driver_boot_ledger + segment.image_size +
				segment.bss_size);
		}
		if (segment.role == MOD_SEGMENT_MAPPED) {
			driver_mapped_ledger = (uint16_t)(
				driver_mapped_ledger + segment.image_size +
				segment.bss_size);
		}
		driver_role_base[segment.role - 1u] = segment.base;
#endif
	}
	if (hot_image == 0u ||
	    (header->init_entry != MOD_NO_ENTRY &&
	     (header->init_entry < hot_base ||
	      header->init_entry >= (uint16_t)(hot_base + hot_image)))) {
		return MOD_EINVAL;
	}

	/*
	 * Endpoint table: ipc_install_endpoint validates the dispatch entry and the
	 * table shape; the loader refuses number 0 (the nucleus reads 0 as "no
	 * endpoint").
	 */
	/*
	 * Phase 2 — Install host endpoints with owning bulk extent; prior pages/rows
	 * persist on failure.
	 */
	for (index = 0u, count = header->endpoint_count; index < count;
	     ++index) {
		struct mod_endpoint endpoint;
		struct ipc_endpoint_record record;

		if (driver_record(file, &at, &endpoint,
				   MOD_ENDPOINT_SIZE) != MOD_OK) {
			return MOD_EFORMAT;
		}
		if (endpoint.number == 0u) {
			return MOD_EINVAL;
		}
		record.class = endpoint.class;
		record.instance = endpoint.instance;
		record.version = endpoint.version;
		record.flags = endpoint.flags;
		record.number = (uint8_t)endpoint.number;
		record.entry = endpoint.dispatch;
		record.bulk_base = bulk_base;
		record.bulk_size = bulk_size;
		if (ipc_install_endpoint(&record) < 0) {
			return MOD_ENOSPC;
		}
		if (endpoint.number > number_high) {
			number_high = (uint8_t)endpoint.number;
		}
	}

	/*
	 * Dependency table: the host resolved each declaration to an endpoint number
	 * the nucleus already has, and zeroed the unused tail so the init always
	 * reads a full array.
	 */
	/*
	 * Phase 3 — Resolve dependency array then install publications before
	 * executing code.
	 */
	for (index = 0u; index < MOD_MAX_DEPENDENCIES; ++index) {
		uint16_t number = 0u;

		if (index < header->dependency_count) {
			struct mod_dependency dependency;

			if (driver_record(file, &at, &dependency,
					   MOD_DEPENDENCY_SIZE) != MOD_OK) {
				return MOD_EFORMAT;
			}
			number = dependency.number;
			if (number > number_high) {
				return MOD_EFORMAT;
			}
		}
		kos_driver_deps[index] = (uint8_t)number;
	}

	/*
	 * Publication table: the DEVICE and FS providers validate the name, the type
	 * and the number; the loader only keeps the provider from scanning past the
	 * record.
	 */
	for (index = 0u, count = header->publication_count; index < count;
	     ++index) {
		struct mod_publication publication;

		if (driver_record(file, &at, &publication,
				   MOD_PUBLICATION_SIZE) != MOD_OK) {
			return MOD_EFORMAT;
		}
		if (publication.name[15] != '\0' ||
		    vfs_ns_install_publication(publication.name,
					       publication.type,
					       publication.number,
					       publication.object) < 0) {
			return MOD_EBUSY;
		}
	}

	/*
	 * Run the boot segment once, then the hot init, with the domain mapped
	 * through ipc_driver_run.
	 */
	/*
	 * Phase 4 — Run boot then init; failure returns without undoing permanent
	 * boot state.
	 */
	if (boot_entry != MOD_NO_ENTRY &&
	    driver_run_boot(boot_entry) != MOD_OK) {
		return MOD_EINVAL;
	}
	if (header->init_entry != MOD_NO_ENTRY &&
	    driver_run_init(header->init_entry) != MOD_OK) {
		return MOD_EINVAL;
	}
#if KOS_DRIVER_TEST_EVIDENCE
	driver_report();
#endif
	return MOD_OK;
}

/* --- the loader ---------------------------------------------------------- */

/**
 * Read header and require file size agreement, bounded segment/dependency
 * counts and payload start. Return MOD_OK/EFORMAT; output may contain invalid
 * metadata on refusal. ROMFS MOD flag/packer establish image identity; no
 * magic/version or endpoint/publication count check here.
 */
static int driver_read_header(const romfs_file_t *file, uint16_t size,
			       struct mod_header *header)
{
	if (size < MOD_HEADER_SIZE ||
	    romfs_read(file, 0u, header,
		       MOD_HEADER_SIZE) != (int)MOD_HEADER_SIZE) {
		return MOD_EFORMAT;
	}
	if (header->segment_count > MOD_MAX_SEGMENTS ||
	    header->dependency_count > MOD_MAX_DEPENDENCIES ||
	    header->total_size != size ||
	    header->payload_offset > size) {
		return MOD_EFORMAT;
	}
	return MOD_OK;
}

/**
 * Load manifest_name once in record order; return MOD_OK after complete boot,
 * or first MOD_* with early-console diagnostic. Once ran, subsequent calls
 * ignore name. Validate DATA manifest length and MOD files, then place/run
 * each plan. Failed boot retains partial permanent state and leaves ran clear;
 * no recovery rollback is implemented here.
 *
 * Implementation walkthrough:
 * 1. Respect completed boot latch; partial failures leave it clear.
 * 2. Validate whole manifest record count before any image plan.
 * 3. Load/execute in manifest order, stop at first error with permanent
 * partial state retained.
 * 4. Publish completion only after every image succeeds.
 */
int driver_load_all(const char *manifest_name)
{
	romfs_file_t manifest;
	romfs_file_t file;
	struct mod_header header;
	uint8_t name[KOS_DRIVER_MANIFEST_ENTRY];
	uint16_t size;
	uint16_t entries;
	uint16_t index;
	int result;

	/*
	 * Phase 1 — Respect completed boot latch; partial failures leave it clear.
	 */
	if (driver_loader_ran) {
		return MOD_OK; /* drivers are permanent: load once */
	}
	if (manifest_name == (const char *)0 ||
	    romfs_lookup_ci(manifest_name, &manifest) != 0) {
		driver_fail((const uint8_t *)0, MOD_EFORMAT);
		return MOD_EFORMAT;
	}
	if (manifest.flags != ROMFS_FLAG_DATA ||
	    manifest.size == 0u ||
	    manifest.size > (uint32_t)(KOS_DRIVER_MANIFEST_ENTRY *
				       MOD_MAX_IMAGES)) {
		driver_fail((const uint8_t *)0, MOD_EFORMAT);
		return MOD_EFORMAT;
	}
	/*
	 * Entry count by repeated subtraction: the kernel links no SDCC division
	 * helpers, so the count is taken from the size and the manifest must be whole
	 * records.
	 */
	/*
	 * Phase 2 — Validate whole manifest record count before any image plan.
	 */
	entries = 0u;
	{
		uint16_t remaining = (uint16_t)manifest.size;

		while (remaining >= KOS_DRIVER_MANIFEST_ENTRY) {
			remaining = (uint16_t)(remaining -
					       KOS_DRIVER_MANIFEST_ENTRY);
			++entries;
		}
		if (remaining != 0u) {
			driver_fail((const uint8_t *)0, MOD_EFORMAT);
			return MOD_EFORMAT;
		}
	}

	/*
	 * Load pass, in manifest order: resolve the name record in the recovery
	 * store, read the image's flat plan, then copy the host-linked segments,
	 * install the host-built tables and run the boot and init entries.
	 */
	/*
	 * Phase 3 — Load/execute in manifest order, stop at first error with
	 * permanent partial state retained.
	 */
	for (index = 0u; index < entries; ++index) {
		if (romfs_read(&manifest, DRIVER_MANIFEST_AT(index), name,
			       KOS_DRIVER_MANIFEST_ENTRY) !=
		    (int)KOS_DRIVER_MANIFEST_ENTRY) {
			driver_fail((const uint8_t *)0, MOD_EFORMAT);
			return MOD_EFORMAT;
		}
		/*
		 * The name field is fixed-width; the ROMFS reader and the packer both
		 * terminate it, so this only keeps the print inside it.
		 */
		name[KOS_DRIVER_MANIFEST_ENTRY - 1u] = '\0';
		if (romfs_lookup_ci((const char *)name, &file) != 0 ||
		    file.flags != ROMFS_FLAG_MOD ||
		    file.size > 0xFFFFu) {
			driver_fail(name, MOD_ENOENT);
			return MOD_ENOENT;
		}
		size = (uint16_t)file.size;
#if KOS_DRIVER_TEST_EVIDENCE
		driver_report_name = name;
#endif
		result = driver_read_header(&file, size, &header);
		if (result == MOD_OK) {
			result = driver_load_image(&file, &header);
		}
		if (result != MOD_OK) {
			driver_fail(name, result);
			return result;
		}
	}

	/*
	 * Phase 4 — Publish completion only after every image succeeds.
	 */
	driver_loader_ran = 1u;
#if KOS_DRIVER_TEST_EVIDENCE
	/* Evidence only: the ledger tail the replay pins against the
	 * packer's report. */
	driver_puts("driver loader: ");
	driver_put_dec16(entries);
	driver_puts(" images in bank 6\r\n");
	driver_puts("driver hot: ");
	driver_put_dec16(driver_hot_ledger);
	driver_puts(" bytes of 32768\r\n");
	driver_puts("driver boot/bulk: ");
	driver_put_dec16(driver_boot_ledger);
	driver_puts(" bytes of 24576\r\n");
	driver_puts("driver mapped: ");
	driver_put_dec16(driver_mapped_ledger);
	driver_puts(" bytes of 7936\r\n");
#endif
	return MOD_OK;
}
