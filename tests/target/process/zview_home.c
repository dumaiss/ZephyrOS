/* The placed data-zone probe's home zone (zview.c): code at 8000h that
 * reads and writes an open view in the zone below it. */

#include "zview.h"

unsigned int home_sum(const unsigned char *p, unsigned int length)
{
	unsigned int sum = 0u;

	while (length-- != 0u) {
		sum = (unsigned int)(sum * 3u + *p++);
	}
	return sum;
}

void home_fill(unsigned char *p, unsigned char value, unsigned int length)
{
	while (length-- != 0u) {
		*p++ = value;
	}
}
