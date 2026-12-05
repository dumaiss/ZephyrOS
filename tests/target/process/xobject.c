/* KonaOS large extended-memory object probe (test only, Zephyr-80 Mk2).
 *
 * Allocates 8 KiB-unit objects and prints one `xobject: <label> OK` or
 * `xobject: FAIL <label>` line per check, then `xobject: PASS` and exits
 * 0 when none failed:
 *
 *   - a 12-unit (96 KiB) object reports units in INFO, is filled and read
 *     back whole through a 4 KiB buffer at 24-bit offsets, and
 *     transfers at the 64 KiB line, across page edges and up to its last
 *     byte;
 *   - every request that leaves the object is refused with -KOS_EINVAL
 *     before a byte moves (the object and the caller's buffer are
 *     compared afterwards);
 *   - the unit limits (16 units, 0 units) and the flags (an unknown bit,
 *     the Zephyr-80 mappable bit, with and without units);
 *   - the byte-counted form keeps its limit (56 KiB objects).
 *
 * tests/test_mk2_programs.py checks the transcript.
 */

#include "kos.h"

#define BLOCK   4096u
#define UNITS12 12u
#define SIZE12  (12ul * 8192ul)

static unsigned char buf[BLOCK];
static unsigned char probe[64];
static int failures;

static void check(const char *label, int ok)
{
	if (ok) {
		printf("xobject: %s OK\r\n", label);
	} else {
		++failures;
		printf("xobject: FAIL %s\r\n", label);
	}
}

/* The byte at object offset `o`: every 256-byte, 8 KiB and 64 KiB step
 * changes it, so a transfer that lands one page or one 64 KiB away is
 * seen. */
static unsigned char byte_at(unsigned long o)
{
	unsigned char lo = (unsigned char)o;
	unsigned char mid = (unsigned char)(o >> 8);
	unsigned char page = (unsigned char)(o >> 13);
	unsigned char top = (unsigned char)(o >> 16);

	return (unsigned char)(lo + mid + (mid << 1) + (page << 4) +
			       (top << 5) + top);
}

static void make(unsigned long base, unsigned int length)
{
	unsigned int i;

	for (i = 0u; i < length; ++i) {
		buf[i] = byte_at(base + i);
	}
}

static int same(unsigned long base, unsigned int length)
{
	unsigned int i;

	for (i = 0u; i < length; ++i) {
		if (buf[i] != byte_at(base + i)) {
			return 0;
		}
	}
	return 1;
}

/* Write byte_at() over [base, base + length). */
static int fill(int handle, unsigned long base, unsigned long length)
{
	unsigned long done;

	for (done = 0ul; done < length; done += BLOCK) {
		unsigned int chunk = (length - done > BLOCK)
			? BLOCK : (unsigned int)(length - done);

		make(base + done, chunk);
		if (xwrite((unsigned int)handle, base + done, buf, chunk) !=
		    (int)chunk) {
			return 0;
		}
	}
	return 1;
}

static int verify(int handle, unsigned long base, unsigned long length)
{
	unsigned long done;

	for (done = 0ul; done < length; done += BLOCK) {
		unsigned int chunk = (length - done > BLOCK)
			? BLOCK : (unsigned int)(length - done);

		memset(buf, 0xA5, chunk);
		if (xread((unsigned int)handle, base + done, buf, chunk) !=
		    (int)chunk || !same(base + done, chunk)) {
			return 0;
		}
	}
	return 1;
}

/* A read of `length` at `offset` that must be refused leaves the buffer
 * as it was; a refused write is checked by the caller reading the object
 * back. */
static int refused(int handle, unsigned long offset, unsigned int length)
{
	unsigned int i;

	for (i = 0u; i < length; ++i) {
		probe[i] = 0xEEu;
	}
	if (xread((unsigned int)handle, offset, probe, length) !=
	    -KOS_EINVAL) {
		return 0;
	}
	for (i = 0u; i < length; ++i) {
		if (probe[i] != 0xEEu) {
			return 0;
		}
	}
	return xwrite((unsigned int)handle, offset, probe, length) ==
	       -KOS_EINVAL;
}

int main(void)
{
	struct kos_xmem_info info;
	unsigned int h;
	int handle;

	handle = xalloc(UNITS12, KOS_XMEM_FLAG_UNITS);
	check("units-alloc", handle >= 1);
	h = (unsigned int)handle;
	check("units-info",
	      xinfo(h, &info) == 0 && info.requested == UNITS12 &&
	      info.allocated == UNITS12 &&
	      info.flags == KOS_XMEM_FLAG_UNITS &&
	      info.type == KOS_XMEM_TYPE_RUNTIME);

	check("whole-fill", fill(handle, 0ul, SIZE12));
	check("whole-verify", verify(handle, 0ul, SIZE12));

	/* Rewrite three spans, each on its own side of an edge, with a
	 * different pattern base, and read them back at the same offsets. */
	make(0x10000ul, 300u);
	check("at-64k",
	      xwrite(h, 0x10000ul, buf, 300u) == 300 &&
	      (memset(buf, 0, 300u), xread(h, 0x10000ul, buf, 300u)) == 300 &&
	      same(0x10000ul, 300u));
	make(0xFF80ul, 256u);
	check("across-64k",
	      xwrite(h, 0xFF80ul, buf, 256u) == 256 &&
	      (memset(buf, 0, 256u), xread(h, 0xFF80ul, buf, 256u)) == 256 &&
	      same(0xFF80ul, 256u));
	make(0x1FF0ul, 40u);
	check("across-page",
	      xwrite(h, 0x1FF0ul, buf, 40u) == 40 &&
	      (memset(buf, 0, 40u), xread(h, 0x1FF0ul, buf, 40u)) == 40 &&
	      same(0x1FF0ul, 40u));
	make(0x16000ul - 16ul, 4096u);
	check("across-pages",
	      xwrite(h, 0x16000ul - 16ul, buf, 4096u) == 4096 &&
	      (memset(buf, 0, 4096u),
	       xread(h, 0x16000ul - 16ul, buf, 4096u)) == 4096 &&
	      same(0x16000ul - 16ul, 4096u));
	make(SIZE12 - 64ul, 64u);
	check("to-the-end",
	      xwrite(h, SIZE12 - 64ul, buf, 64u) == 64 &&
	      (memset(buf, 0, 64u), xread(h, SIZE12 - 64ul, buf, 64u)) == 64 &&
	      same(SIZE12 - 64ul, 64u));
	check("whole-again", fill(handle, 0ul, SIZE12) &&
	      verify(handle, 0ul, SIZE12));

	check("empty-at-end", xread(h, SIZE12, buf, 0u) == 0);
	check("past-end-one", refused(handle, SIZE12, 1u));
	check("straddle-end", refused(handle, SIZE12 - 1ul, 2u));
	check("straddle-end-wide", refused(handle, SIZE12 - 30ul, 31u));
	check("far-past-end", refused(handle, 0x20000ul, 1u));
	check("empty-past-end", xread(h, SIZE12 + 1ul, buf, 0u) ==
	      -KOS_EINVAL);
	check("offset-high-byte", refused(handle, 0xFF0000ul, 1u));
	check("offset-over-24-bits", refused(handle, 0x1000000ul, 1u));
	check("untouched", verify(handle, SIZE12 - 4096ul, 4096ul) &&
	      verify(handle, 0ul, 4096ul));

	check("units-info-after",
	      xinfo(h, &info) == 0 && info.requested == UNITS12 &&
	      info.allocated == UNITS12);
	check("units-free", xfree(h) == 0);
	check("units-stale", xread(h, 0ul, buf, 1u) == -KOS_EINVAL);

	/* The unit limits. */
	handle = xalloc(KOS_XMEM_MAX_UNITS, KOS_XMEM_FLAG_UNITS);
	check("units-16", handle >= 1 &&
	      xinfo((unsigned int)handle, &info) == 0 &&
	      info.allocated == KOS_XMEM_MAX_UNITS);
	check("units-16-last-byte",
	      handle >= 1 && fill(handle, 0x1FFC0ul, 64ul) &&
	      verify(handle, 0x1FFC0ul, 64ul));
	check("units-16-past-end",
	      handle >= 1 && refused(handle, 0x20000ul, 1u));
	check("units-17", xalloc(KOS_XMEM_MAX_UNITS + 1u,
				 KOS_XMEM_FLAG_UNITS) == -KOS_ENOSPC);
	check("units-0", xalloc(0u, KOS_XMEM_FLAG_UNITS) == -KOS_EINVAL);
	check("flag-unknown", xalloc(1u, 0x0004u) == -KOS_EINVAL &&
	      xalloc(1u, 0x0001u) == -KOS_EINVAL &&
	      xalloc(1u, KOS_XMEM_FLAG_UNITS | 0x0001u) == -KOS_EINVAL);
	if (handle >= 1) {
		(void)xfree((unsigned int)handle);
	}

	/* A 1-unit object is one page, in units. */
	handle = xalloc(1u, KOS_XMEM_FLAG_UNITS);
	check("units-1", handle >= 1 &&
	      xinfo((unsigned int)handle, &info) == 0 &&
	      info.requested == 1u && info.allocated == 1u &&
	      refused(handle, 0x2000ul, 1u));
	if (handle >= 1) {
		(void)xfree((unsigned int)handle);
	}

	/* The byte-counted forms keep their limits. */
	handle = xalloc(0xE000u, KOS_XMEM_FLAG_NONE);
	check("bytes-56k", handle >= 1 &&
	      xinfo((unsigned int)handle, &info) == 0 &&
	      info.requested == 0xE000u && info.allocated == 0xE000u &&
	      info.flags == 0u &&
	      fill(handle, 0ul, 0xE000ul) && verify(handle, 0ul, 0xE000ul));
	check("bytes-56k-end", handle >= 1 && refused(handle, 0xE000ul, 1u));
	if (handle >= 1) {
		(void)xfree((unsigned int)handle);
	}
	check("bytes-over-56k",
	      xalloc(0xE001u, KOS_XMEM_FLAG_NONE) == -KOS_ENOSPC);

	if (failures != 0) {
		return 1;
	}
	console_puts("xobject: PASS\r\n");
	return 0;
}
