/* The low-stack layout (test-only; tests/test_exec_zones.py): 16 KiB
 * permanent with the stack at its top (STACK_TOP=0x4000), a 40 KiB data
 * zone (ZONES=story=2+5), 8 KiB common.  It shows a 40 KiB object through
 * one view, reads a card file into it, takes timer events with the view
 * open, and returns; the replay measures the stack it used. */

#include "kos.h"
#include "kos/event.h"
#include "kos/timer.h"
#include "zones.h"

static unsigned int failures;
static volatile unsigned int deliveries;
static unsigned char buf[0x100];

static void check(const char *label, int ok)
{
	if (ok) {
		printf("ezlow: %s OK\r\n", label);
	} else {
		++failures;
		printf("ezlow: FAIL %s\r\n", label);
	}
}

static void on_timer(unsigned int count, unsigned int missed)
{
	(void)missed;
	deliveries += count;
}

int main(void)
{
	struct kview v;
	unsigned char *story = (unsigned char *)ZONE_STORY_BASE;
	unsigned int i;
	int handle, fd, timer;

	check("layout", (unsigned int)buf < ZONE_STORY_BASE);
	handle = xalloc(5u, KOS_XMEM_FLAG_UNITS);
	check("view", handle > 0 &&
	      xview((unsigned int)handle, 0ul, 0xA000u, ZONE_STORY, &v) == 0 &&
	      v.length == 0xA000u && vopen(&v) == 0);
	fd = open("/fs/EZ.BIN", KFS_O_READ);
	check("read", fd >= 0 &&
	      read((unsigned int)fd, story + 0x9F00u, 0x100u) == 0x100 &&
	      story[0x9F00u] == 0x00u && story[0x9FFFu] == 0xFFu &&
	      xread((unsigned int)handle, 0x9F80ul, buf, 0x80u) == 0x80 &&
	      buf[0] == 0x80u);
	if (fd >= 0) {
		(void)close((unsigned int)fd);
	}
	for (i = 0u; i < 0xA000u; i += 0x1000u) {
		story[i] = (unsigned char)(i >> 12);
	}
	timer = timer_open();
	deliveries = 0u;
	check("events-setup", timer >= 0 && notify(timer, on_timer) == 0 &&
	      timer_event(timer, 391ul) == 0);
	for (i = 0u; i < 60000u && deliveries < 4u; ++i) {
		buf[0] = story[(i & 9u) << 12];
	}
	(void)timer_event(timer, 0ul);
	(void)notify(timer, (kos_event_handler_t)0);
	check("events", deliveries >= 4u && story[0x9000u] == 9u &&
	      vclose(&v) == 0);
	if (failures == 0u) {
		console_puts("ezlow: PASS\r\n");
		return 0;
	}
	console_puts("ezlow: FAIL\r\n");
	return 1;
}
