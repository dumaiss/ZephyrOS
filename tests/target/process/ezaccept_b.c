/* ezaccept's CODE segment `ovb` (zone exa, 8000h, beside `ova`). */

#include "kos.h"
#include "zones.h"
#include "ezaccept.h"

unsigned char b_token(void)
{
	return ez_zone_sum(ZONE_EXA_BASE);
}

unsigned int b_recurse(unsigned int n)
{
	unsigned int inner = 0u;

	if (n != 0u) {
		inner = a_recurse(n - 1u);
	}
	if (inner != 0u) {
		return inner;
	}
	return (ez_zone_sum(ZONE_EXA_BASE) == ez_tb) ? 0u : 0x100u + n;
}
