/* KonaOS placed data-zone probe (test only, Zephyr-80 Mk2).
 *
 * A placed program (Makefile: zview_home.c pinned to the home zone) with
 * one data zone, ZONES=buf=2+1 (4000h-5FFFh), and more code than fits
 * below it (zview_bulk.asm): the placer keeps its resident zone below
 * 4000h (the test reads the map).  Through the SDK
 * view API it prepares a view of a two-page object, opens it, reads and
 * writes the object through the zone from resident code and from the
 * home zone (8000h), closes it and finds its own page again, then
 * releases it.  Prints one `zview: <label> OK` or `zview: FAIL <label>`
 * line per check, then `zview: PASS` and exits 0 when none failed
 * (tests/test_mk2_programs.py). */

#include "kos.h"
#include "zones.h"
#include "zview.h"

#define OBJECT 0x4000u

static unsigned char buf[0x100];
static int failures;

static void check(const char *label, int ok)
{
	if (ok) {
		printf("zview: %s OK\r\n", label);
	} else {
		++failures;
		printf("zview: FAIL %s\r\n", label);
	}
}

int main(void)
{
	struct kview v;
	struct kview edge;
	unsigned int i;
	int handle;
	unsigned char *own = (unsigned char *)ZONE_BUF_BASE;

	check("zone-constants", ZONE_BUF == 1u && ZONE_BUF_BASE == 0x4000u &&
	      ZONE_BUF_SIZE == 0x2000u);
	check("bulk", bulk_mark() == 0x5A5Au);

	handle = xalloc(OBJECT, 0u);
	for (i = 0u; i < sizeof(buf); ++i) {
		buf[i] = (unsigned char)(i + 3u);
	}
	check("object", handle >= 1 &&
	      xwrite((unsigned int)handle, 0x2100ul, buf, sizeof(buf)) ==
	      (int)sizeof(buf));
	memset(own, 0x5A, ZONE_BUF_SIZE);

	check("xview", xview((unsigned int)handle, 0x2100ul, 0x100u, ZONE_BUF,
			     &v) == 0 && v.id != 0u && v.zone == ZONE_BUF &&
	      v.ptr == (void *)(ZONE_BUF_BASE + 0x100u) && v.length == 0x100u);
	check("xview-clipped", xview((unsigned int)handle, 0x1F00ul, 0x4000u,
				     ZONE_BUF, &edge) == 0 &&
	      edge.ptr == (void *)(ZONE_BUF_BASE + 0x1F00u) &&
	      edge.length == 0x100u && vfree(&edge) == 0 && edge.id == 0u);
	check("xview-refusals",
	      xview((unsigned int)handle, 0x4000ul, 1u, ZONE_BUF, &edge) ==
	      -KOS_EINVAL &&
	      xview((unsigned int)handle, 0ul, 1u, 2u, &edge) == -KOS_EINVAL &&
	      xview((unsigned int)handle, 0ul, 0u, ZONE_BUF, &edge) ==
	      -KOS_EINVAL &&
	      xview((unsigned int)handle, 0x1000000ul, 1u, ZONE_BUF, &edge) ==
	      -KOS_EINVAL);

	check("vopen", vopen(&v) == 0);
	check("vopen-again", vopen(&v) == -KOS_EBUSY);
	check("resident-reads", memcmp(v.ptr, buf, sizeof(buf)) == 0);
	check("home-reads", home_sum(v.ptr, v.length) == home_sum(buf,
								sizeof(buf)));
	home_fill(v.ptr, 0xC3u, 0x10u);
	check("vclose", vclose(&v) == 0);
	check("vclose-again", vclose(&v) == -KOS_EINVAL);
	check("own-page", own[0] == 0x5Au && own[0x100] == 0x5Au &&
	      own[0x1FFF] == 0x5Au);
	memset(buf, 0, sizeof(buf));
	check("written", xread((unsigned int)handle, 0x2100ul, buf, 0x20u) ==
	      0x20 && buf[0] == 0xC3u && buf[0x0F] == 0xC3u &&
	      buf[0x10] == 0x13u);

	check("reopen", vopen(&v) == 0 && ((unsigned char *)v.ptr)[0] == 0xC3u &&
	      vfree(&v) == -KOS_EBUSY && vclose(&v) == 0);
	check("vfree", vfree(&v) == 0 && v.id == 0u && vopen(&v) == -KOS_EINVAL);
	(void)xfree((unsigned int)handle);

	if (failures == 0) {
		printf("zview: PASS\r\n");
	}
	return failures;
}
