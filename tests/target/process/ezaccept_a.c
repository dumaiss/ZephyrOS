/* ezaccept's CODE segment `ova` (zone exa, 8000h). */

#include "kos.h"
#include "zones.h"
#include "ezaccept.h"

unsigned char a_token(void)
{
	return ez_zone_sum(ZONE_EXA_BASE);
}

unsigned long a_mix(unsigned char x, unsigned int y, unsigned long z)
{
	return z + ((unsigned long)y << 1) + x;
}

/* A -> B -> A ... on one zone: every level finds its own segment shown
 * again when the inner call returns.  Returns 0 on success, else the
 * depth that found the wrong pages. */
unsigned int a_recurse(unsigned int n)
{
	unsigned int inner = 0u;

	if (n != 0u) {
		inner = b_recurse(n - 1u);
	}
	if (inner != 0u) {
		return inner;
	}
	return (ez_zone_sum(ZONE_EXA_BASE) == ez_ta) ? 0u : n + 1u;
}

unsigned int a_sum(const unsigned char *p, unsigned int length)
{
	unsigned int sum = 0u;

	while (length-- != 0u) {
		sum = (unsigned int)((sum << 1) + *p++);
	}
	return sum;
}

/* File I/O from overlay code into a buffer in an open DATA view. */
int a_file_into(void *buffer, unsigned int length)
{
	int fd = open("/fs/EZ.BIN", KFS_O_READ);
	int count;

	if (fd < 0) {
		return fd;
	}
	count = read((unsigned int)fd, buffer, length);
	(void)close((unsigned int)fd);
	return count;
}

/* A child exec from inside this segment with a DATA view open: the path
 * is in permanent memory.  Afterwards the zone shows this segment and the
 * view is still open. */
int a_child(const struct kview *v)
{
	ez_child_status = run("/fs/EZACCEPT.EXE", "child");
	if (ez_zone_sum(ZONE_EXA_BASE) != ez_ta) {
		return -1;
	}
	return vopen(v) == -KOS_EBUSY ? 0 : -2;
}
