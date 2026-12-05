/* Native CODE segment `far`, linked at its CODE zone base (8000h).
 * A banked call enters its prepared view. It can call permanent primary
 * code and issue syscalls using its own active-view buffers.
 */

#include "kos.h"

/* Primary code, called from the far segment (linked below 8000h). */
extern int fardemo_add(int value);

/* The literal belongs to this CODE segment and its active view. */
static const char far_line[] = "fardemo: hello from the far bank\r\n";

int fardemo_far_main(int seed, int token) __banked
{
	unsigned char now;
	int value;

	/* Read the first byte exposed by this active CODE view. */
	(void)token;
	now = *(volatile const unsigned char *)0x8000u;

	/* A console syscall with a buffer in the active CODE view. */
	(void)console_write(far_line,
				(unsigned int)(sizeof(far_line) - 1u));

	/* A plain call to permanent primary code. */
	value = fardemo_add(seed);

	/* The caller compares this byte with the segment object's first byte. */
	return (int)(((unsigned int)now << 8) |
		     (unsigned int)(value & 0xFF));
}
