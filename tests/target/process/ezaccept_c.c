/* ezaccept's CODE segment `ovc` (zone exb, 6000h): calls into the other
 * CODE zone, both shown while the inner call runs. */

#include "kos.h"
#include "zones.h"
#include "ezaccept.h"

unsigned char c_token(void)
{
	return ez_zone_sum(ZONE_EXB_BASE);
}

unsigned long c_nested(unsigned long z)
{
	unsigned long r = a_mix(3u, 0x100u, z);

	ez_seen_a = a_token();
	ez_seen_c = ez_zone_sum(ZONE_EXB_BASE);
	return r;
}
