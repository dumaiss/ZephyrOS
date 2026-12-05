/* KonaOS extended-memory outcome acceptance.
 *
 * The EXE primary the `xmem-selftest` image boots: an ordinary SDK
 * program that drives the extended-memory family and the mode-10 far
 * aperture through `kos/xmem.h` and prints one line per outcome.  It
 * covers the `xmem` rows (architecture 4.8) and the far-data rows that need
 * no far-code segment:
 *
 *   * sizes and slot rounding (1 / 8191 / 8192 / 8193 bytes), the largest
 *     object, oversized rejection, exhaustion and fragmentation;
 *   * the object table: 32 objects exist system-wide, the 33rd is refused
 *     while memory is still free, every handle above one byte works, and
 *     a freed entry comes back with a new generation;
 *   * stale and foreign handle rejection (the child it execs proves the
 *     foreign half; the child's handle arrives in the command tail);
 *   * no pre-zeroing: a freed object's bytes are what the next object
 *     starts with;
 *   * first/last byte, slot boundary and whole-object transfers, and
 *     range rejection before any copy;
 *   * multiple objects per bank with independent contents;
 *   * the aperture: MAP returns the token and the address, direct reads
 *     and writes through it, and buffer identity - a syscall buffer in
 *     `8000h-BFFFh` names the far bank, so the exec path itself can live
 *     in the aperture;
 *   * exec from far context: the child starts with P = 0, the parent's
 *     latch is restored exactly, and the child's leak is released at exit
 *     (capacity before == capacity after);
 *   * exit releases the process's own objects: the program leaves the two
 *     anchor objects live, and the launcher's `free-banks 6` report
 *     proves the release (their bank is free again);
 *   * far code: it SYS_EXECs /system/xmem_far.exe, whose
 *     two FAR_CODE segments run through the aperture, and its own
 *     capacity check around that exec proves the far program's exit
 *     released its segments, objects and bank slots.
 *
 * Built for Zephyr-80 Mk2 (KOS_BOARD_MK2) the rows that name banks,
 * slots or the latch take the Mk2 model (architecture 2.7.6): an object
 * is any free 8 KiB pages up to 56 KiB, so the pool is counted in pages
 * and the fragmentation rows become an object built from scattered free
 * pages; there is no aperture and no mappable flag, so the aperture rows
 * become views of the anchors in the data zone `win` at 8000h-BFFFh
 * (ZONES=win=4+2: prepare, direct access, buffer identity, an exec from
 * inside the view, replace and close).
 *
 * The far-code program's own outcomes are
 * tests/xmem/xmem_far.c.  The replay asserts the lines below; the final
 * line is the verdict.
 *
 * One tail option, `stage`: the production
 * exerciser runs this program beside the monitor and the runner, so two
 * application banks are held by their live processes and only the others
 * are open to auxiliary placement (4.8).  The pool-wide rows are then
 * stated against the number of banks this process can actually open
 * (measured by filling whole banks), and the far sub-exec stays with the
 * runner: this program already sits at the third level of the four-deep
 * exec chain, and nesting xmem_far's own exec below it would be the
 * fifth.  The boot path - the acceptance image's own rows and the far
 * sub-exec - is unchanged.
 */

#include "kos.h"

#if defined(KOS_BOARD_MK2)
#include "zones.h"
/* No mappable object: the rows that asked for one take a plain one, and
 * the window is a view of an 8 KiB anchor at the zone's base. */
#define MAPPABLE      KOS_XMEM_FLAG_NONE
#define APERTURE_BASE ZONE_WIN_BASE
#define APERTURE_END  (ZONE_WIN_BASE + 0x2000u)
#define APERTURE_MID  0x8800u
#else
#define MAPPABLE KOS_XMEM_FLAG_MAPPABLE

#define APERTURE_BASE 0x8000u
#define APERTURE_END  0xC000u
#define APERTURE_MID  0xA000u
#endif
#define BLK           512u

/* The stage tail. */
#define XMEM_STAGE_TAIL "stage"

/* The system-wide object limit (architecture 4.8). */
#define XMEM_OBJECTS 32u

#define CHILD_PATH   "/system/xmem_child.exe"
#define CHILD_STATUS 42
#define FAR_PATH     "/system/xmem_far.exe"
#define FAR_STATUS   43

#if defined(KOS_BOARD_MK2)
/* The largest object: seven pages. */
#define LARGEST KOS_XMEM_MAX_OBJECT
#else
/* The banking latch (port 00h): mode in D4-D3, bank in D2-D0, page in
 * D7-D5.  The aperture checks read it directly. */
__sfr __at 0x00 latch_port;
/* The largest object: one bank's four plain slots. */
#define LARGEST 32768u
#endif

static unsigned char pattern[BLK];
static unsigned char buf[BLK];
/* One entry per object the allocation loops hold: the object table's
 * size, so a loop always stops at KOS_ENOSPC. */
static unsigned int held[XMEM_OBJECTS];

static unsigned int checks;
static unsigned int failures;
/* 1: the exerciser's stage run: pool rows scale with the open
 * banks and the far sub-exec belongs to the runner. */
static int stage;
/* Whole banks this process can open: 5 in the acceptance image (set in
 * main; EXE v2 has no initialized writable data). */
static unsigned int banks;
#if defined(KOS_BOARD_MK2)
/* Free pages with the anchors live (counted in main). */
static unsigned int pages;
#endif

static void check(const char *label, int ok)
{
	++checks;
	if (!ok) {
		++failures;
		printf("xmem-selftest: FAIL %s\r\n", label);
		return;
	}
	printf("xmem-selftest: %s OK\r\n", label);
}

/* The object byte at offset `o` is (unsigned char)o, written and checked
 * in blocks so a whole 32 KiB object can be compared. */
static int fill_range(unsigned int handle, unsigned int base,
		      unsigned int length)
{
	unsigned int done = 0u;

	while (done < length) {
		unsigned int chunk = length - done;
		unsigned int i;

		if (chunk > BLK) {
			chunk = BLK;
		}
		for (i = 0u; i < chunk; ++i) {
			pattern[i] = (unsigned char)(base + done + i);
		}
		if (xwrite(handle, base + done, pattern, chunk) !=
		    (int)chunk) {
			return 0;
		}
		done += chunk;
	}
	return 1;
}

static int check_range(unsigned int handle, unsigned int base,
		       unsigned int length)
{
	unsigned int done = 0u;

	while (done < length) {
		unsigned int chunk = length - done;
		unsigned int i;

		if (chunk > BLK) {
			chunk = BLK;
		}
		if (xread(handle, base + done, buf, chunk) !=
		    (int)chunk) {
			return 0;
		}
		for (i = 0u; i < chunk; ++i) {
			if (buf[i] != (unsigned char)(base + done + i)) {
				return 0;
			}
		}
		done += chunk;
	}
	return 1;
}

static int fill_byte(unsigned int handle, unsigned int offset,
		     unsigned char value, unsigned int length)
{
	unsigned int i;

	for (i = 0u; i < length; ++i) {
		pattern[i] = value;
	}
	return xwrite(handle, offset, pattern, length) ==
	       (int)length;
}

static int check_byte(unsigned int handle, unsigned int offset,
		      unsigned char value)
{
	return xread(handle, offset, buf, 1u) == 1 &&
	       buf[0] == value;
}

/* Allocate `size`/`flags` until the kernel refuses and return the count.
 * The objects stay held, so the caller can assert the refusal and then
 * release them with release_held(). */
static unsigned int fill_until_full(unsigned int size, unsigned int flags)
{
	unsigned int count = 0u;
	int handle;

	while (count < XMEM_OBJECTS) {
		handle = xalloc(size, flags);
		if (handle < 1) {
			break;
		}
		held[count++] = (unsigned int)handle;
	}
	return count;
}

static void release_held(unsigned int count)
{
	unsigned int i;

	for (i = 0u; i < count; ++i) {
		(void)xfree(held[i]);
	}
}

#if defined(KOS_BOARD_MK2)
/* The free pages: largest objects, then 8 KiB ones, all held until the
 * count is taken. */
static unsigned int count_pages(void)
{
	unsigned int big = 0u;
	unsigned int count = 0u;
	int handle;

	while (count < XMEM_OBJECTS) {
		handle = xalloc(LARGEST, 0u);
		if (handle < 1) {
			break;
		}
		held[count++] = (unsigned int)handle;
		++big;
	}
	while (count < XMEM_OBJECTS) {
		handle = xalloc(8192u, 0u);
		if (handle < 1) {
			break;
		}
		held[count++] = (unsigned int)handle;
	}
	release_held(count);
	return big * (LARGEST / 8192u) + (count - big);
}
#endif

static void fill_aperture(unsigned int base, unsigned int length,
			  unsigned char value)
{
	volatile unsigned char *p = (volatile unsigned char *)base;
	unsigned int i;

	for (i = 0u; i < length; ++i) {
		p[i] = value;
	}
}

static unsigned char read_aperture(unsigned int address)
{
	return *(volatile unsigned char *)address;
}

static void write_aperture_string(unsigned int address, const char *text)
{
	volatile unsigned char *p = (volatile unsigned char *)address;

	while (*text != '\0') {
		*p++ = (unsigned char)*text++;
	}
	*p = 0u;
}

/* Decimal digits of a handle and the far-segment field, for the child's
 * command tail: "<handle> <segment>".  This program declares no segments,
 * so the field is 0. */
static void child_tail(char *out, unsigned int handle)
{
	char digits[6];
	unsigned int count = 0u;

	do {
		digits[count++] = (char)('0' + handle % 10u);
		handle /= 10u;
	} while (handle != 0u);
	while (count != 0u) {
		*out++ = digits[--count];
	}
	*out++ = ' ';
	*out++ = '0';
	*out = '\0';
}

static int same(const char *a, const char *b)
{
	while (*a == *b) {
		if (*a == '\0') {
			return 1;
		}
		++a;
		++b;
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct kos_startup *boot = startup();
	const char *tail = (const char *)0;
	struct kos_xmem_info info;
	unsigned int anchor;
	unsigned int second;
#if !defined(KOS_BOARD_MK2)
	unsigned int token_a;
	unsigned int token_b;
	unsigned int address_a = 0u;
	unsigned int address_b = 0u;
	unsigned int saved;
#endif
	unsigned int count;
	unsigned int i;
	int handle;
	int status;

	/* The stage tail is the only accepted option. */
	if (argc == 1 && argv != (char **)0 && same(argv[0], XMEM_STAGE_TAIL)) {
		stage = 1;
		tail = XMEM_STAGE_TAIL;
	} else if (argc != 0) {
		console_puts("xmem-selftest: FAIL options\r\n");
		return 2;
	}

	console_puts("xmem-selftest: begin\r\n");
	/* Boot contract: version 1 with the empty tail; a stage run proves
	 * the option tail arrived byte-exact instead. */
	check("startup-version",
	      boot != (struct kos_startup *)0 && boot->version == 1u);
	check("startup-tail",
	      boot != (struct kos_startup *)0 &&
	      (tail == (const char *)0
		       ? boot->length == 0u
		       : (boot->length == 5u && same(boot->tail, tail))));
	check("console-write", console_write("=", 1u) == 1);

	/* The pool this run may use: five banks when this image is the whole
	 * machine (the acceptance image), the measured count when the
	 * exerciser runs it beside the monitor and the runner.  A whole-bank
	 * (32 KiB) object needs slots 0-3 of one bank, so the count of them
	 * is the number of open banks. */
	banks = 5u;
	if (stage != 0) {
		banks = fill_until_full(32768u, 0u);
		release_held(banks);
	}

	/* The two anchors are the first objects this image allocates: the
	 * first gets handle 1 and the lower aperture slot, the second the
	 * upper slot.  They stay live until the program exits. */
	handle = xalloc(8192u, MAPPABLE);
	anchor = (unsigned int)handle;
	handle = xalloc(8192u, MAPPABLE);
	second = (unsigned int)handle;
	check("anchor-alloc", anchor >= 1u && second >= 1u);

	info.requested = 0u;
	info.allocated = 0u;
	info.flags = 0u;
	info.type = 0u;
	info.reserved = 0u;
	check("anchor-info",
	      xinfo(anchor, &info) == 0 && info.requested == 8192u &&
	      info.allocated == 8192u && info.flags == MAPPABLE &&
	      info.type == KOS_XMEM_TYPE_RUNTIME);

	/* Sizes and rounding. */
	check("alloc-zero-rejected", xalloc(0u, 0u) == -KOS_EINVAL);
	check("alloc-flags-rejected", xalloc(64u, 0x4000u) == -KOS_EINVAL);
#if defined(KOS_BOARD_MK2)
	/* The Zephyr-80 mappable bit is an unknown flag here. */
	check("alloc-mappable-rejected", xalloc(1u, 1u) == -KOS_EINVAL);
	check("alloc-oversized", xalloc(LARGEST + 1u, 0u) == -KOS_ENOSPC);
#else
	check("alloc-units-rejected",
	      xalloc(1u, KOS_XMEM_FLAG_UNITS) == -KOS_EINVAL);
	check("alloc-oversized", xalloc(LARGEST + 1u, 0u) == -KOS_ENOSPC);
	check("alloc-mappable-oversized",
	      xalloc(16385u, MAPPABLE) == -KOS_EINVAL);
#endif

	handle = xalloc(1u, 0u);
	check("size-1",
	      handle >= 1 &&
	      xinfo((unsigned int)handle, &info) == 0 &&
	      info.requested == 1u && info.allocated == 8192u);
	(void)xfree((unsigned int)handle);
	handle = xalloc(8191u, 0u);
	check("size-8191",
	      handle >= 1 &&
	      xinfo((unsigned int)handle, &info) == 0 &&
	      info.allocated == 8192u);
	(void)xfree((unsigned int)handle);
	handle = xalloc(8192u, 0u);
	check("size-8192",
	      handle >= 1 &&
	      xinfo((unsigned int)handle, &info) == 0 &&
	      info.allocated == 8192u);
	(void)xfree((unsigned int)handle);
	handle = xalloc(8193u, 0u);
	check("size-8193",
	      handle >= 1 &&
	      xinfo((unsigned int)handle, &info) == 0 &&
	      info.requested == 8193u && info.allocated == 16384u);

	/* One object, every boundary: first byte, last byte, the slot
	 * boundary inside it and the whole 16384 bytes. */
	check("boundary-first",
	      fill_byte((unsigned int)handle, 0u, 0x11u, 1u) &&
	      check_byte((unsigned int)handle, 0u, 0x11u));
	check("boundary-last",
	      fill_byte((unsigned int)handle, 16383u, 0x22u, 1u) &&
	      check_byte((unsigned int)handle, 16383u, 0x22u));
	check("boundary-slot",
	      fill_byte((unsigned int)handle, 8192u - 32u, 0x33u, 64u) &&
	      check_byte((unsigned int)handle, 8192u - 32u, 0x33u) &&
	      check_byte((unsigned int)handle, 8192u + 31u, 0x33u));
	check("whole-object",
	      fill_range((unsigned int)handle, 0u, 16384u) &&
	      check_range((unsigned int)handle, 0u, 16384u));
	check("range-read-end",
	      xread((unsigned int)handle, 16384u, buf, 1u) ==
	      -KOS_EINVAL);
	check("range-read-straddle",
	      xread((unsigned int)handle, 16383u, buf, 2u) ==
	      -KOS_EINVAL);
	check("range-write-end",
	      xwrite((unsigned int)handle, 16384u, pattern, 1u) ==
	      -KOS_EINVAL);
	check("range-offset",
	      xread((unsigned int)handle, 0xF000u, buf, 1u) ==
	      -KOS_EINVAL);
	check("range-buffer",
	      xread((unsigned int)handle, 0u, (void *)0xE000u, 1u) ==
	      -KOS_EINVAL);
	{
		unsigned int old = (unsigned int)handle;

		(void)xfree(old);
		check("stale-free", xfree(old) == -KOS_EINVAL);
		handle = xalloc(8193u, 0u);
		check("stale-reused",
		      handle >= 1 && (unsigned int)handle != old);
		check("stale-read-live",
		      xread(old, 0u, buf, 1u) == -KOS_EINVAL);
		check("stale-info-live",
		      xinfo(old, &info) == -KOS_EINVAL);
		(void)xfree((unsigned int)handle);
	}

	/* The largest object (32 KiB; 56 KiB on Mk2) and no pre-zeroing. */
	handle = xalloc(LARGEST, 0u);
	check("largest-alloc",
	      handle >= 1 &&
	      xinfo((unsigned int)handle, &info) == 0 &&
	      info.allocated == LARGEST);
	check("largest-head",
	      fill_byte((unsigned int)handle, 0u, 0x44u, 1u) &&
	      check_byte((unsigned int)handle, 0u, 0x44u));
	check("largest-tail",
	      fill_byte((unsigned int)handle, LARGEST - 1u, 0x55u, 1u) &&
	      check_byte((unsigned int)handle, LARGEST - 1u, 0x55u));
	check("largest-whole",
	      fill_range((unsigned int)handle, 0u, LARGEST) &&
	      check_range((unsigned int)handle, 0u, LARGEST));
	(void)fill_byte((unsigned int)handle, 0u, 0x66u, 1u);
	(void)fill_byte((unsigned int)handle, LARGEST - 1u, 0x67u, 1u);
	(void)xfree((unsigned int)handle);
	handle = xalloc(LARGEST, 0u);
	check("no-zeroing",
	      handle >= 1 &&
	      check_byte((unsigned int)handle, 0u, 0x66u) &&
	      check_byte((unsigned int)handle, LARGEST - 1u, 0x67u));
	(void)xfree((unsigned int)handle);

	/* Multiple objects in one bank, independent contents. */
	{
		unsigned int multi[5];
		int ok = 1;
		int j;

		for (i = 0u; i < 5u; ++i) {
			handle = xalloc(8192u, 0u);
			if (handle < 1) {
				ok = 0;
				handle = 0;
			}
			multi[i] = (unsigned int)handle;
		}
		check("multi-alloc", ok);
		if (ok) {
			for (i = 0u; i < 5u; ++i) {
				(void)fill_byte(multi[i], 0u,
						(unsigned char)(0x70u + i),
						64u);
				(void)fill_byte(multi[i], 8191u,
						(unsigned char)(0x80u + i),
						1u);
			}
			ok = 1;
			for (i = 0u; i < 5u; ++i) {
				if (!check_byte(multi[i], 0u,
						(unsigned char)(0x70u + i)) ||
				    !check_byte(multi[i], 8191u,
						(unsigned char)(0x80u + i))) {
					ok = 0;
				}
			}
			check("multi-contents", ok);
			ok = 1;
			for (i = 0u; i < 5u; ++i) {
				for (j = (int)i + 1; j < 5; ++j) {
					if (multi[i] == multi[j]) {
						ok = 0;
					}
				}
			}
			check("multi-distinct", ok);
			for (i = 0u; i < 5u; ++i) {
				(void)xfree(multi[i]);
			}
		}
	}

#if defined(KOS_BOARD_MK2)
	/* Pages, not banks: every free page serves any object.  The pool is
	 * counted with the anchors live; it is exhausted exactly when its
	 * pages are held. */
	pages = count_pages();
	count = fill_until_full(8192u, 0u);
	check("fill-pages",
	      pages >= 4u &&
	      count == ((pages < XMEM_OBJECTS - 2u) ? pages
						     : XMEM_OBJECTS - 2u));
	check("exhaustion-pages", xalloc(8192u, 0u) == -KOS_ENOSPC);
	/* Every other page back: the free pages are scattered, and one
	 * object of all of them (up to the largest) still works whole. */
	{
		unsigned int freed = 0u;
		unsigned int size;

		for (i = 0u; i < count && freed < LARGEST / 8192u; i += 2u) {
			(void)xfree(held[i]);
			held[i] = 0u;
			++freed;
		}
		size = freed * 8192u;
		handle = xalloc(size, 0u);
		check("scattered-alloc", handle >= 1);
		check("scattered-whole",
		      handle >= 1 &&
		      fill_range((unsigned int)handle, 0u, size) &&
		      check_range((unsigned int)handle, 0u, size));
		if (handle >= 1) {
			(void)xfree((unsigned int)handle);
		}
		for (i = 0u; i < count; ++i) {
			if (held[i] != 0u) {
				(void)xfree(held[i]);
			}
		}
	}

	/* Exhaustion: 16 KiB objects take the pages two by two. */
	count = fill_until_full(16384u, 0u);
	check("exhaustion-16k-count", count == pages / 2u);
	check("exhaustion-16k",
	      xalloc(16384u, 0u) == -KOS_ENOSPC);
	release_held(count);
	handle = xalloc(16384u, 0u);
	check("exhaustion-16k-refill", handle >= 1);
	(void)xfree((unsigned int)handle);
#else
	/* Fragmentation: whole banks held, free slots remain, and no run is
	 * large enough - until one bank is released. */
	{
		unsigned int big[5];
		int ok = 1;

		for (i = 0u; i < banks; ++i) {
			handle = xalloc(32768u, 0u);
			if (handle < 1) {
				ok = 0;
				handle = 0;
			}
			big[i] = (unsigned int)handle;
		}
		check("fill-banks", ok);
		check("fragmentation-32k",
		      xalloc(32768u, 0u) == -KOS_ENOSPC);
		check("fragmentation-16k",
		      xalloc(16384u, 0u) == -KOS_ENOSPC);
		handle = xalloc(8192u, 0u);
		check("fragmentation-hole", handle >= 1);
		(void)xfree(big[banks - 1u]);
		{
			int again = xalloc(32768u, 0u);

			check("fragmentation-refill", again >= 1);
			(void)xfree((unsigned int)again);
		}
		(void)xfree((unsigned int)handle);
		for (i = 0u; i + 1u < banks; ++i) {
			(void)xfree(big[i]);
		}
	}

	/* Exhaustion: 16 KiB objects fill every two-slot run, the kernel
	 * refuses while they are held, and release returns the capacity. */
	count = fill_until_full(16384u, 0u);
	check("exhaustion-16k-count", count == 2u * banks);
	check("exhaustion-16k",
	      xalloc(16384u, 0u) == -KOS_ENOSPC);
	release_held(count);
	handle = xalloc(16384u, 0u);
	check("exhaustion-16k-refill", handle >= 1);
	(void)xfree((unsigned int)handle);
	/* Every aperture slot except the two the anchors hold. */
	count = fill_until_full(8192u, MAPPABLE);
	check("exhaustion-mappable-count", count == 2u * banks - 2u);
	check("exhaustion-mappable",
	      xalloc(8192u, MAPPABLE) == -KOS_ENOSPC);
	release_held(count);
	handle = xalloc(8192u, MAPPABLE);
	check("exhaustion-mappable-refill", handle >= 1);
	(void)xfree((unsigned int)handle);
#endif

	/* The object table.  The pool has 25 plain and 8 more mappable
	 * one-slot runs, so with the two anchors the table fills first: 32
	 * objects live and the 33rd is refused while a mappable run is
	 * free.  Freeing one plain object frees a table entry but no
	 * mappable run, so the mappable allocation that follows succeeds
	 * only through the freed entry: the same index with a new
	 * generation.  Indices 16-31 make handles above one byte.  In a stage
	 * run the open banks bind before the table, so the rows belong to
	 * the boot path.  On Mk2 they run whenever the free pages outnumber
	 * the free table entries, so the table fills first. */
#if defined(KOS_BOARD_MK2)
	if (stage == 0 && pages >= XMEM_OBJECTS - 2u) {
#else
	if (stage == 0) {
#endif
		unsigned int plain = fill_until_full(8192u, 0u);
		unsigned int top = 0u;
		unsigned int old;
		int ok = 1;

		count = plain;
		while (count < XMEM_OBJECTS) {
			handle = xalloc(8192u, MAPPABLE);
			if (handle < 1) {
				break;
			}
			held[count++] = (unsigned int)handle;
		}
		check("objects-32", count + 2u == XMEM_OBJECTS);
		check("objects-33-refused",
		      xalloc(8192u, MAPPABLE) == -KOS_ENOSPC &&
		      xalloc(1u, 0u) == -KOS_ENOSPC);
		for (i = 0u; i < count; ++i) {
			if (xinfo(held[i], &info) != 0 ||
			    info.allocated != 8192u) {
				ok = 0;
			}
			if (held[i] > top) {
				top = held[i];
			}
		}
		check("objects-handles", ok && top > 0xFFu);
		/* The last plain object has an index past 15. */
		old = (plain != 0u) ? held[plain - 1u] : 0u;
		(void)xfree(old);
		handle = xalloc(8192u, MAPPABLE);
		if (plain != 0u) {
			held[plain - 1u] =
				(handle >= 1) ? (unsigned int)handle : 0u;
		}
		check("objects-reuse",
		      old > 0xFFu && handle >= 1 &&
		      ((unsigned int)handle >> 4) == (old >> 4) &&
		      (unsigned int)handle != old);
		/* Stale, and a handle wider than nine bits is no alias. */
		check("objects-stale",
		      xinfo(old, &info) == -KOS_EINVAL &&
		      handle >= 1 &&
		      xinfo((unsigned int)handle + 0x1000u, &info) ==
		      -KOS_EINVAL);
		release_held(count);
	}

#if defined(KOS_BOARD_MK2)
	/* The window: views of the anchors in the zone `win`, direct access,
	 * buffer identity, an exec from inside the view, replace, close. */
	{
		struct kview va;
		struct kview vb;
		struct kview vx;

		va.id = 0u;
		vb.id = 0u;
		check("view-prepare",
		      xview(anchor, 0ul, 8192u, ZONE_WIN, &va) == 0 &&
		      va.ptr == (void *)APERTURE_BASE && va.length == 8192u);
		check("view-second",
		      xview(second, 0ul, 8192u, ZONE_WIN, &vb) == 0 &&
		      vb.id != 0u && vb.id != va.id);
		check("view-past-object",
		      xview(anchor, 8192ul, 1u, ZONE_WIN, &vx) == -KOS_EINVAL);
		check("aperture-open", vopen(&va) == 0);
		fill_aperture(APERTURE_BASE, APERTURE_END - APERTURE_BASE,
			      0x77u);
		check("aperture-direct",
		      read_aperture(APERTURE_BASE) == 0x77u &&
		      read_aperture(0x8F00u) == 0x77u &&
		      read_aperture(APERTURE_MID) == 0x77u &&
		      read_aperture(APERTURE_END - 1u) == 0x77u);
		check("aperture-xmem-read",
		      xread(anchor, 0x0F00ul, buf, BLK) == (int)BLK &&
		      buf[0] == 0x77u && buf[BLK - 1u] == 0x77u);

		/* Buffer identity: a syscall buffer in the open view is the
		 * object, never the program's own memory at that address. */
		fill_aperture(0x9800u, 64u, 0x91u);
		check("identity-write",
		      xwrite(anchor, 0x1000ul, (void *)0x9800u, 64u) == 64 &&
		      xread(anchor, 0x1000ul, buf, 64u) == 64 &&
		      buf[0] == 0x91u && buf[63] == 0x91u);
		check("identity-read",
		      xread(anchor, 0x1000ul, (void *)0x9900u, 64u) == 64 &&
		      read_aperture(0x9900u) == 0x91u &&
		      read_aperture(0x993Fu) == 0x91u &&
		      check_byte(anchor, 0x1900u, 0x91u));

		/* Exec from inside the view: the path lives in it.  The child
		 * starts on its own pages, the view comes back open and the
		 * objects the child leaks are released at its exit. */
		{
			char tail[8];
			unsigned int after;

			child_tail(tail, anchor);
			write_aperture_string(0x8100u, CHILD_PATH);
			count = fill_until_full(8192u, 0u);
			release_held(count);
			status = run((const char *)0x8100u, tail);
			check("exec-status", status == CHILD_STATUS);
			check("exec-view-restored", vopen(&va) == -KOS_EBUSY);
			check("exec-parent-object-intact",
			      read_aperture(APERTURE_BASE) == 0x77u &&
			      read_aperture(0x8F00u) == 0x77u &&
			      read_aperture(APERTURE_MID) == 0x77u &&
			      read_aperture(APERTURE_END - 1u) == 0x77u);
			after = fill_until_full(8192u, 0u);
			check("exec-child-released", after == count);
			release_held(after);
		}

		/* Replace: the second anchor's view takes the first's place
		 * and back, each in one operation. */
		buf[0] = 0x55u;
		(void)xwrite(second, 0ul, buf, 1u);
		check("view-replace",
		      vreplace(&va, &vb) == 0 &&
		      read_aperture(APERTURE_BASE) == 0x55u &&
		      vreplace(&vb, &va) == 0 &&
		      read_aperture(APERTURE_BASE) == 0x77u &&
		      vreplace(&vb, &va) == -KOS_EBUSY);
		check("aperture-close",
		      vclose(&va) == 0 && vclose(&va) == -KOS_EINVAL &&
		      vfree(&va) == 0 && vfree(&vb) == 0);
	}

#else
	/* The aperture: token, address, direct access and buffer identity. */
	handle = xmap(anchor, &address_a);
	token_a = (unsigned int)handle;
	check("map-token", token_a >= 1u);
	check("map-address-low", token_a >= 1u && address_a == APERTURE_BASE);
	handle = xmap(second, &address_b);
	token_b = (unsigned int)handle;
	check("map-address-high",
	      token_b >= 1u && address_b == APERTURE_BASE + 0x2000u);
	/* Tokens exist only for application banks 0-5: the page field is
	 * 7 - bank, so 2..7, and the bank field is the caller's own. */
	check("map-token-page",
	      ((token_a >> 5) & 7u) >= 2u &&
	      (token_a & 7u) == ((unsigned int)latch_port & 7u) &&
	      (token_b & 7u) == ((unsigned int)latch_port & 7u));
	handle = xalloc(64u, 0u);
	check("map-non-mappable",
	      handle >= 1 &&
	      xmap((unsigned int)handle, &address_a) == -KOS_EINVAL);
	(void)xfree((unsigned int)handle);

	saved = (unsigned int)aperture_open((unsigned char)token_a);
	check("aperture-open", (saved & 0xE0u) == 0u);
	fill_aperture(APERTURE_BASE, APERTURE_END - APERTURE_BASE, 0x77u);
	check("aperture-direct",
	      read_aperture(APERTURE_BASE) == 0x77u &&
	      read_aperture(0x8F00u) == 0x77u &&
	      read_aperture(0xA000u) == 0x77u &&
	      read_aperture(APERTURE_END - 1u) == 0x77u);
	check("aperture-xmem-read",
	      xread(anchor, 0x0F00u, buf, BLK) == (int)BLK &&
	      buf[0] == 0x77u && buf[BLK - 1u] == 0x77u);

	/* Buffer identity: a syscall buffer behind the aperture is the far
	 * bank, never the program's own memory at that address. */
	fill_aperture(0x9800u, 64u, 0x91u);
	check("identity-write",
	      xwrite(anchor, 0x1000u, (void *)0x9800u, 64u) == 64 &&
	      xread(anchor, 0x1000u, buf, 64u) == 64 &&
	      buf[0] == 0x91u && buf[63] == 0x91u);
	check("identity-read",
	      xread(anchor, 0x1000u, (void *)0x9900u, 64u) == 64 &&
	      read_aperture(0x9900u) == 0x91u &&
	      read_aperture(0x993Fu) == 0x91u &&
	      check_byte(anchor, 0x1900u, 0x91u));

	/* Exec from far context: the path itself lives in the aperture.
	 * The child must start with P = 0, the parent's latch must come
	 * back exactly, and the objects the child leaks must be released at
	 * its exit (capacity before == capacity after). */
	{
		char tail[8];
		unsigned int after;

		child_tail(tail, anchor);
		write_aperture_string(0x8100u, CHILD_PATH);
		count = fill_until_full(8192u, 0u);
		release_held(count);
		status = run((const char *)0x8100u, tail);
		check("exec-status", status == CHILD_STATUS);
		check("exec-latch-restored",
		      (unsigned int)latch_port == token_a);
		check("exec-parent-object-intact",
		      read_aperture(APERTURE_BASE) == 0x77u &&
		      read_aperture(0x8F00u) == 0x77u &&
		      read_aperture(0xA000u) == 0x77u &&
		      read_aperture(APERTURE_END - 1u) == 0x77u);
		after = fill_until_full(8192u, 0u);
		check("exec-child-released", after == count);
		release_held(after);
	}

	aperture_close((unsigned char)saved);
	check("aperture-close", ((unsigned int)latch_port & 0xE0u) == 0u);
#endif

	/* Far code: /system/xmem_far.exe runs its own
	 * FAR_CODE segments through the aperture - map, plain CALL and
	 * return, far code calling primary code, syscalls with an aperture
	 * buffer, and an exec from far context whose child refuses this
	 * process's handle and segment id.  It exits from far context; this
	 * process's aperture capacity before and after proves the exit
	 * released its segments, objects and bank slots.
	 *
	 * In a stage run the runner invokes the same program itself, one
	 * exec level shallower: this program is already the third of
	 * the four-deep chain, so the far program's own nested exec would be
	 * the fifth and the kernel refuses it before any bank is used.  The
	 * runner checks the far program's exit status and that its exit
	 * returned every bank, so no row of the far program is lost. */
	if (stage == 0) {
		unsigned int before = fill_until_full(8192u, MAPPABLE);

		release_held(before);
		status = run(FAR_PATH, "");
		check("far-program-status", status == FAR_STATUS);
		count = fill_until_full(8192u, MAPPABLE);
		check("far-program-released", count == before);
		release_held(count);
	}

	/* The anchors stay live: exit must release them, which the
	 * launcher's `free-banks 6` report proves. */
	check("hold-anchors",
	      xinfo(anchor, &info) == 0 &&
	      xinfo(second, &info) == 0);

	printf("xmem-selftest: %u checks, %u failures\r\n", checks,
		   failures);
	if (failures == 0u) {
		console_puts("xmem-selftest: PASS\r\n");
	} else {
		console_puts("xmem-selftest: FAIL\r\n");
	}
	return (failures == 0u) ? 0 : 1;
}
