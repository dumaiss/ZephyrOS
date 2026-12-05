/* Executable-zone acceptance program (test-only; tests/test_exec_zones.py).
 *
 * ZONES=dat=1+2:exb=3+1/code:exa=4+2/code: a DATA zone at 2000h, a
 * one-page CODE zone at 6000h with the segment `ovc` and a two-page CODE
 * zone at 8000h with the segments `ova` and `ovb`.  Every call into a
 * segment is a placer veneer.  A "token" is the sum of the first 64 bytes
 * a zone shows: each segment's from its object (xread), the program's
 * own pages zeroed there, so a token names what the zone shows.  Rows:
 *
 *   tokens     each CODE segment's object, view and zone (SEG_INFO);
 *   overlay-io overlay code reads a card file into an open DATA view;
 *   zones      a call from exb into exa: both shown while the inner runs;
 *   nested     8/16/32-bit arguments and the result across two zones;
 *   aba        A -> B -> A ... on one zone, each level shown again;
 *   own        every zone shows the program's own pages after the calls;
 *   large      a 96 KiB object: unaligned and tail views past 64 KiB read
 *              by overlay code;
 *   straddle   a card read whose buffer straddles an open view's end;
 *   child      a child exec from overlay code with a view open;
 *   refusals   a CODE zone view, REPLACE of a view not on top, CLOSE out
 *              of order;
 *   events     timer events during veneer calls, the handler leaving a
 *              DATA view open (the event return closes it).
 *
 * The event handler is its own module (ezaccept_ev.c): a module whose
 * code address is taken is permanent with its whole call closure.
 *
 * Tail `child`: print and exit 7 (the child of the `child` row).  Tail
 * `deep`: nested veneer calls past the 16 frames - the fatal exit
 * KOS_EFAULT, nothing left behind.
 */

#include "kos.h"
#include "zones.h"
#include "ezaccept.h"
#include "kos/event.h"
#include "kos/timer.h"

#define EZ_PERIOD 391u         /* timer counts: 10 ms */

unsigned char ez_seen_a;
unsigned char ez_seen_c;
unsigned char ez_ta;
unsigned char ez_tb;
int ez_child_status;

static unsigned char ez_tc;
static unsigned int failures;
static unsigned char buf[0x200];

static void check(const char *label, int ok)
{
	if (ok) {
		printf("ezaccept: %s OK\r\n", label);
	} else {
		++failures;
		printf("ezaccept: FAIL %s\r\n", label);
	}
}

unsigned char ez_zone_sum(unsigned int base)
{
	const volatile unsigned char *p = (const volatile unsigned char *)base;
	unsigned char sum = 0u;
	unsigned char i;

	for (i = 0u; i < 64u; ++i) {
		sum = (unsigned char)(sum + p[i]);
	}
	return sum;
}

static unsigned int segment_token(unsigned int id, unsigned char zone,
				  unsigned int base)
{
	struct kos_seg_info info;
	unsigned char sum = 0u;
	unsigned char i;

	if (seginfo(id, &info) != 0 || info.kind != KOS_SEG_KIND_CODE ||
	    info.zone != zone || info.base != base || info.view == 0u ||
	    xread(info.handle, 0ul, buf, 64u) != 64) {
		return 0x100u;
	}
	for (i = 0u; i < 64u; ++i) {
		sum = (unsigned char)(sum + buf[i]);
	}
	return sum;
}

static unsigned int deep(unsigned int n)
{
	return n == 0u ? 0u : a_recurse(n);
}

static unsigned char pattern(unsigned long offset)
{
	return (unsigned char)((offset >> 8) ^ offset ^ 0x5Au);
}

int main(int argc, char **argv)
{
	struct kview v, w, tail;
	unsigned int t, i;
	int handle, big, fd, timer;
	unsigned long sum;

	if (argc == 1 && strcmp(argv[0], "child") == 0) {
		console_puts("ezaccept: child\r\n");
		return 7;
	}
	memset((void *)ZONE_EXA_BASE, 0, 64u);
	memset((void *)ZONE_EXB_BASE, 0, 64u);
	t = segment_token(SEG_OVA, ZONE_EXA, ZONE_EXA_BASE);
	ez_ta = (unsigned char)t;
	check("tokens-a", t < 0x100u && t != 0u);
	t = segment_token(SEG_OVB, ZONE_EXA, ZONE_EXA_BASE);
	ez_tb = (unsigned char)t;
	check("tokens-b", t < 0x100u && t != 0u && ez_tb != ez_ta);
	t = segment_token(SEG_OVC, ZONE_EXB, ZONE_EXB_BASE);
	ez_tc = (unsigned char)t;
	check("tokens-c", t < 0x100u && t != 0u);
	if (argc == 1 && strcmp(argv[0], "deep") == 0) {
		/* 17 frames: the 17th veneer call is the fatal exit. */
		(void)deep(17u);
		console_puts("ezaccept: FAIL deep returned\r\n");
		return 1;
	}

	/* A DATA view over an 8 KiB object, overlay code reading a card file
	 * into it. */
	handle = xalloc(2u, KOS_XMEM_FLAG_UNITS);
	check("view", handle > 0 &&
	      xview((unsigned int)handle, 0ul, 0x4000u, ZONE_DAT, &v) == 0 &&
	      v.ptr == (void *)ZONE_DAT_BASE && v.length == 0x4000u &&
	      vopen(&v) == 0);
	check("overlay-io",
	      a_file_into((unsigned char *)v.ptr + 0x1F00u, 0x200u) == 0x200 &&
	      xread((unsigned int)handle, 0x1F00ul, buf, 0x200u) == 0x200 &&
	      buf[0] == 0x00u && buf[0x1FF] == 0xFFu &&
	      a_token() == ez_ta);

	/* Two CODE zones, nested calls, arguments and results. */
	ez_seen_a = 0u;
	ez_seen_c = 0u;
	check("nested",
	      c_nested(0x01020304ul) == 0x01020304ul + 0x200ul + 3ul);
	check("zones", ez_seen_a == ez_ta && ez_seen_c == ez_tc &&
	      c_token() == ez_tc && b_token() == ez_tb);
	check("aba", a_recurse(5u) == 0u && b_recurse(4u) == 0u);
	check("own", ez_zone_sum(ZONE_EXA_BASE) == 0u &&
	      ez_zone_sum(ZONE_EXB_BASE) == 0u &&
	      ((unsigned char *)v.ptr)[0x1F00] == 0x00u);

	/* A 96 KiB object: views past 64 KiB, unaligned and at the tail,
	 * read by overlay code while the other zones are unchanged. */
	big = xalloc(12u, KOS_XMEM_FLAG_UNITS);
	sum = 0ul;
	if (big > 0) {
		for (i = 0u; i < 0x200u; ++i) {
			buf[i] = pattern(0x10123ul + i);
		}
		(void)xwrite((unsigned int)big, 0x10123ul, buf, 0x200u);
		sum = a_sum(buf, 0x200u);
		for (i = 0u; i < 0x100u; ++i) {
			buf[i] = pattern(0x17F00ul + i);
		}
		(void)xwrite((unsigned int)big, 0x17F00ul, buf, 0x100u);
	}
	check("large",
	      big > 0 &&
	      xview((unsigned int)big, 0x10123ul, 0x200u, ZONE_DAT, &w) == 0 &&
	      w.ptr == (void *)(ZONE_DAT_BASE + 0x0123u) &&
	      vopen(&w) == 0 && a_sum(w.ptr, 0x200u) == (unsigned int)sum &&
	      xview((unsigned int)big, 0x17F00ul, 0x400u, ZONE_DAT,
		    &tail) == 0 &&
	      tail.length == 0x100u &&
	      vreplace(&w, &tail) == 0 &&
	      ((unsigned char *)tail.ptr)[0xFF] == pattern(0x17FFFul) &&
	      vclose(&tail) == 0 && a_token() == ez_ta);

	/* A card read straddling the open view's end: the first half lands
	 * in the object, the rest in the program's own page at 6000h. */
	memset((void *)ZONE_EXB_BASE, 0, 0x100u);
	fd = open("/fs/EZ.BIN", KFS_O_READ);
	check("straddle",
	      fd >= 0 &&
	      read((unsigned int)fd, (void *)(ZONE_EXB_BASE - 0x80u), 0x100u) ==
	      0x100 &&
	      xread((unsigned int)handle, 0x3F80ul, buf, 0x80u) == 0x80 &&
	      buf[0] == 0x00u && buf[0x7F] == 0x7Fu &&
	      ((unsigned char *)ZONE_EXB_BASE)[0] == 0x80u &&
	      ((unsigned char *)ZONE_EXB_BASE)[0x7F] == 0xFFu);
	if (fd >= 0) {
		(void)close((unsigned int)fd);
	}
	memset((void *)ZONE_EXB_BASE, 0, 64u);

	/* A child exec from overlay code with the view open. */
	ez_child_status = -1;
	check("child", a_child(&v) == 0 && ez_child_status == 7 &&
	      ((unsigned char *)v.ptr)[0x1FFF] == 0xFFu);

	/* Refusals, nothing changed. */
	check("refusals",
	      xview((unsigned int)handle, 0ul, 1u, ZONE_EXA, &w) ==
	      -KOS_EINVAL &&
	      xview((unsigned int)handle, 0ul, 0x100u, ZONE_DAT, &w) == 0 &&
	      vreplace(&w, &v) == -KOS_EBUSY &&
	      vopen(&w) == 0 && vclose(&v) == -KOS_EBUSY &&
	      vclose(&w) == 0 && vfree(&w) == 0 &&
	      ((unsigned char *)v.ptr)[0x1FFF] == 0xFFu);

	/* Timer events during veneer calls; the handler opens a view and
	 * leaves it open. */
	timer = timer_open();
	handler_opened = 0u;
	deliveries = 0u;
	check("events-setup",
	      timer >= 0 && vclose(&v) == 0 &&
	      xview((unsigned int)handle, 0x2000ul, 0x100u, ZONE_DAT,
		    &handler_view) == 0 &&
	      notify(timer, on_timer) == 0 &&
	      timer_event(timer, EZ_PERIOD) == 0);
	for (i = 0u; i < 2000u && handler_opened < 4u; ++i) {
		if (a_mix(1u, 2u, 3ul) != 8ul || c_token() != ez_tc) {
			break;
		}
	}
	(void)timer_event(timer, 0ul);
	(void)notify(timer, (kos_event_handler_t)0);
	check("events",
	      deliveries >= 4u && handler_opened >= 4u &&
	      vopen(&handler_view) == 0 && vclose(&handler_view) == 0 &&
	      a_token() == ez_ta && ez_zone_sum(ZONE_EXA_BASE) == 0u);

	(void)vfree(&v);
	(void)vfree(&handler_view);
	if (failures == 0u) {
		console_puts("ezaccept: PASS\r\n");
		return 0;
	}
	console_puts("ezaccept: FAIL\r\n");
	return 1;
}
