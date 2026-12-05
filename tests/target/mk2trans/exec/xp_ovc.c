/* Executable-zone proof image: overlay C, CODE segment 3 in zone "aux"
 * (test-only). */

#include "xp.h"

unsigned int c_back(unsigned int x)
{
	xp_ran |= XP_RAN_C;
	return xv_a_leaf(x) + 0x100u;
}

unsigned char bk_c8(unsigned char a) __banked
{
	xp_ran |= XP_RAN_BANKED;
	return (unsigned char)(a + 1u);
}
