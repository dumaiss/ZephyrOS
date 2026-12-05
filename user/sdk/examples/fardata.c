/* Native bound-DATA and CODE-view SDK demo.
 * levels.c is the DATA segment `levels` in zone `lv` (4000h), and
 * fardata_far.c is CODE segment `far` in zone `exec` (8000h).
 * A prepared view exposes the table through ordinary pointers while a
 * banked call independently enters its CODE view.
 */

#include "kos.h"
#include "zones.h"

extern const unsigned char levels[];
extern unsigned char history[];

/* The FAR1 entry (fardata_far.c): `__banked`, so a plain C call goes
 * through the SDK trampoline. */
extern int fardata_far_sum(int a, int b) __banked;

int main(void)
{
	struct kos_seg_info info;
	struct kview v;
	unsigned int i;

	console_puts("fardata: begin\r\n");
	if (seginfo(SEG_LEVELS, &info) != 0 || info.kind != KOS_SEG_KIND_DATA ||
	    info.zone != ZONE_LV ||
	    xview(info.handle, 0ul, info.size, ZONE_LV, &v) != 0 ||
	    vopen(&v) != 0) {
		console_puts("fardata: FAIL view\r\n");
		return 1;
	}
	printf("fardata: window %04x\r\n", (unsigned int)v.ptr);

	/* The 4 KiB table, read through the open view. */
	if (levels[0] != 0x10u || levels[3u * 512u] != 0x40u ||
	    levels[7u * 512u] != 0x80u) {
		console_puts("fardata: FAIL table\r\n");
		return 1;
	}

	/* The 2 KiB zeroed half: zeroes before the first write, then ours. */
	if (history[0] != 0u || history[2047] != 0u) {
		console_puts("fardata: FAIL zeroes\r\n");
		return 1;
	}
	for (i = 0u; i < 2048u; ++i) {
		history[i] = (unsigned char)i;
	}
	if (history[0] != 0u || history[1000] != (unsigned char)1000u ||
	    history[2047] != (unsigned char)2047u) {
		console_puts("fardata: FAIL write\r\n");
		return 1;
	}
	console_puts("fardata: table and history OK\r\n");

	/* The banked call runs in the CODE zone while the view stays open
	 * in the data zone. */
	printf("fardata: far sum %04x\r\n",
	       (unsigned int)fardata_far_sum(levels[0], levels[512]));
	if (vclose(&v) != 0) {
		console_puts("fardata: FAIL close\r\n");
		return 1;
	}
	console_puts("fardata: done\r\n");
	return 0;
}
