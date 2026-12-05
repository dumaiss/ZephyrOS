/* Executable-zone proof image: overlay B, CODE segment 2 in zone "exec"
 * (test-only). */

#include "xp.h"

unsigned int b_mid(unsigned int x)
{
	xp_ran |= XP_RAN_B;
	return xv_a_leaf(x) + 0x10u;
}

unsigned int b_rec(unsigned char n)
{
	xp_rec_entries++;
	if (n == 0u) {
		return 0u;
	}
	return xv_a_rec((unsigned char)(n - 1u)) + 1u;
}

unsigned int bk_b16(unsigned int a, unsigned int b) __banked
{
	xp_ran |= XP_RAN_BANKED;
	return a + b;
}

unsigned int bk_recb(unsigned char n) __banked
{
	xp_rec_entries++;
	if (n == 0u) {
		return 0u;
	}
	return bk_reca((unsigned char)(n - 1u)) + 1u;
}
