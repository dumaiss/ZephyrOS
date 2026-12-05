/* Native CODE-view SDK demo.
 * fardemo_far.c is CODE segment `far` in zone `exec` (8000h).
 * A banked C call activates its loader-prepared view; the segment prints
 * from its own buffer and calls primary code. The returned first code
 * byte proves which view was active; the primary page is zeroed here.
 */

#include "kos.h"

#define SEGMENT 1u
#define SEED    0x2Au

/* Primary code the far entry calls directly (address < 8000h). */
int fardemo_add(int value);

int fardemo_add(int value)
{
	return value + 1;
}

/* The far entry (fardemo_far.c, linked at 8000h as segment 1):
 * `__banked`, so a plain C call goes through the SDK trampoline, which
 * enters the prepared view for segment 1. */
extern int fardemo_far_main(int seed, int token) __banked;

int main(void)
{
	int token;
	int result;
	unsigned int expected;

	console_puts("fardemo: begin\r\n");

	/* The segment's object holds its code: its first byte is what the
	 * zone shows while the far half runs. */
	{
		struct kos_seg_info info;
		unsigned char first = 0u;

		if (seginfo(SEGMENT, &info) != 0 ||
		    info.kind != KOS_SEG_KIND_CODE ||
		    xread(info.handle, 0ul, &first, 1u) != 1) {
			console_puts("fardemo: FAIL segment\r\n");
			return 1;
		}
		*(volatile unsigned char *)0x8000u = 0u;
		token = first;
		printf("fardemo: view %02x\r\n", (unsigned int)info.view);
	}
	printf("fardemo: token %02x\r\n", (unsigned int)token);

	/* The banked call: a plain C call, mapped by the trampoline from
	 * the id the definition declared.  The far entry prints its line,
	 * calls primary code and returns (token in force << 8) |
	 * (seed + 1). */
	result = fardemo_far_main(SEED, token);
	expected = ((unsigned int)token << 8) | (unsigned int)(SEED + 1);
	if ((unsigned int)result != expected) {
		printf("fardemo: FAIL call %04x\r\n",
			   (unsigned int)result);
		return 1;
	}
	printf("fardemo: far result %04x\r\n", (unsigned int)result);

	/* The trampoline restored the zone to the program's own page. */
	if (*(volatile unsigned char *)0x8000u != 0u) {
		console_puts("fardemo: FAIL restore\r\n");
		return 1;
	}
	console_puts("fardemo: PASS\r\n");
	return 0;
}
