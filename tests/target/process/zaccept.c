/* Test-only two-zone workload: SDK views over a 96 KiB page-list object.
 * The zones have different widths; the file read goes straight into the
 * object's backing, and a nested view temporarily hides that pointer.
 */
#include "kos.h"
#include "zones.h"

static unsigned char buffer[0x200];
static int failures;

static void check(const char *label, int ok)
{
	if (ok) printf("zaccept: %s OK\r\n", label);
	else { ++failures; printf("zaccept: FAIL %s\r\n", label); }
}

static int filled(const unsigned char *p, unsigned char byte,
		  unsigned int count)
{
	while (count-- != 0u) if (*p++ != byte) return 0;
	return 1;
}

int main(void)
{
	struct kview wide, narrow, nested, tail;
	struct kos_xmem_info info;
	unsigned char *own_wide = (unsigned char *)ZONE_WIDE_BASE;
	unsigned char *own_narrow = (unsigned char *)ZONE_NARROW_BASE;
	unsigned int h, i;
	int handle, fd;

	check("zones", ZONE_WIDE_SIZE == 0x4000u &&
	      ZONE_NARROW_SIZE == 0x2000u);
	memset(own_wide, 0x5A, ZONE_WIDE_SIZE);
	memset(own_narrow, 0x69, ZONE_NARROW_SIZE);
	handle = xalloc(12u, KOS_XMEM_FLAG_UNITS);
	h = (unsigned int)handle;
	check("96k", handle > 0 && xinfo(h, &info) == 0 &&
	      info.requested == 12u && info.allocated == 12u);
	memset(buffer, 0xC3, sizeof(buffer));
	check("object-seed", xwrite(h, 0x10123ul, buffer, sizeof(buffer)) ==
	      sizeof(buffer) &&
	      xwrite(h, 0x14123ul, buffer, sizeof(buffer)) == sizeof(buffer));

	check("prepare-wide", xview(h, 0x10123ul, 0xFFFFu, ZONE_WIDE, &wide) ==
	      0 && wide.ptr == (void *)(ZONE_WIDE_BASE + 0x123u) &&
	      wide.length == 0x3EDDu);
	check("prepare-narrow", xview(h, 0x14123ul, 0xFFFFu, ZONE_NARROW,
				    &narrow) == 0 &&
	      narrow.ptr == (void *)(ZONE_NARROW_BASE + 0x123u) &&
	      narrow.length == 0x1EDDu);
	check("prepare-nested", xview(h, 0x4123ul, 0x100u, ZONE_WIDE,
				    &nested) == 0);
	check("prepare-tail", xview(h, 0x17F00ul, 0x4000u, ZONE_WIDE,
				  &tail) == 0 && tail.length == 0x100u &&
	      tail.ptr == (void *)(ZONE_WIDE_BASE + 0x1F00u));
	check("open-wide", vopen(&wide) == 0 &&
	      filled(wide.ptr, 0xC3, sizeof(buffer)));
	check("open-narrow", vopen(&narrow) == 0 &&
	      filled(narrow.ptr, 0xC3, sizeof(buffer)));
	/* Both pointers stay valid over a syscall and repeated direct access. */
	check("syscall-open", xinfo(h, &info) == 0 && info.allocated == 12u);
	for (i = 0u; i < sizeof(buffer); ++i) {
		((unsigned char *)wide.ptr)[i] = (unsigned char)i;
		((unsigned char *)narrow.ptr)[i] = (unsigned char)(i ^ 0xA5u);
	}
	check("direct-access", ((unsigned char *)wide.ptr)[255] == 255u &&
	      ((unsigned char *)narrow.ptr)[255] == 0x5Au);
	fd = open("/fs/ZDATA.BIN", KFS_O_READ);
	check("file-into-view", fd > 0 &&
	      read((unsigned int)fd, wide.ptr, sizeof(buffer)) == sizeof(buffer));
	(void)close((unsigned int)fd);
	for (i = 0u; i < sizeof(buffer); ++i) buffer[i] = (unsigned char)(i * 7u + 1u);
	check("file-visible", memcmp(wide.ptr, buffer, sizeof(buffer)) == 0);
	check("nested-open", vopen(&nested) == 0);
	memset(nested.ptr, 0xD2, nested.length);
	check("independent", ((unsigned char *)narrow.ptr)[255] == 0x5Au);
	check("lifo", vclose(&wide) == -KOS_EBUSY);
	check("nested-close", vclose(&nested) == 0 &&
	      memcmp(wide.ptr, buffer, sizeof(buffer)) == 0);
	check("tail-open", vopen(&tail) == 0 &&
	      filled(own_wide + 0x2000u, 0x5A, 0x2000u));
	memset(tail.ptr, 0xE1, tail.length);
	check("tail-close", vclose(&tail) == 0 &&
	      memcmp(wide.ptr, buffer, sizeof(buffer)) == 0);
	check("close-wide", vclose(&wide) == 0 &&
	      filled(own_wide, 0x5A, ZONE_WIDE_SIZE) &&
	      ((unsigned char *)narrow.ptr)[255] == 0x5Au);
	check("close-narrow", vclose(&narrow) == 0 &&
	      filled(own_narrow, 0x69, ZONE_NARROW_SIZE));
	check("file-in-object", xread(h, 0x10123ul, own_wide,
				      sizeof(buffer)) == sizeof(buffer) &&
	      memcmp(own_wide, buffer, sizeof(buffer)) == 0);
	check("nested-in-object", xread(h, 0x4123ul, buffer, 0x100u) ==
	      0x100 && filled(buffer, 0xD2, 0x100u));
	check("tail-in-object", xread(h, 0x17F00ul, buffer, 0x100u) ==
	      0x100 && filled(buffer, 0xE1, 0x100u));
	check("reusable", vopen(&wide) == 0 && vclose(&wide) == 0);
	check("release", vfree(&wide) == 0 && vfree(&narrow) == 0 &&
	      vfree(&nested) == 0 && vfree(&tail) == 0 && xfree(h) == 0);
	if (failures == 0) printf("zaccept: PASS\r\n");
	return failures;
}
