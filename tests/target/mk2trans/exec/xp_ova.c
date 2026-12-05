/* Executable-zone proof image: overlay A, CODE segment 1 in zone "exec"
 * (test-only).  No writable data of its own. */

#include "xp.h"

void a_nop(void)
{
}

unsigned char a8(unsigned char a, unsigned int b)
{
	xp_ran |= XP_RAN_A;
	return (unsigned char)(a + (unsigned char)b + (unsigned char)(b >> 8));
}

unsigned int a16(unsigned int a, unsigned int b)
{
	xp_ran |= XP_RAN_A;
	return a + b;
}

unsigned long a32(unsigned long a, unsigned char b, unsigned int c)
{
	xp_ran |= XP_RAN_A;
	return a + b + c;
}

unsigned int astk(unsigned char a, unsigned char b, unsigned char c,
		  unsigned int d)
{
	xp_ran |= XP_RAN_A;
	return (unsigned int)(a + b + c) + d;
}

unsigned int a_leaf(unsigned int x)
{
	xp_ran |= XP_RAN_A;
	return x + 1u;
}

unsigned int a_aba(unsigned int x)
{
	return xv_b_mid(x) + 0x1000u;
}

unsigned int a_self(unsigned char n)
{
	if (n == 0u) {
		return 0x40u;
	}
	return xv_a_self((unsigned char)(n - 1u)) + 1u;
}

unsigned int a_to_c(unsigned int x)
{
	return xv_c_back(x) + 0x2000u;
}

unsigned int a_sys(void)
{
	xp_sum_block[0] = 0x0123u;
	xp_sum_block[1] = 0x0456u;
	return xp_sum(xp_sum_block) + a_leaf(0u);
}

unsigned int a_data(void)
{
	xp_ran |= XP_RAN_A;
	xp_sum_block[0] = *(volatile unsigned char *)0x4000u;
	xp_sum_block[1] = 0x0100u;
	return xp_sum(xp_sum_block);
}

unsigned int a_rec(unsigned char n)
{
	xp_rec_entries++;
	if (n == 0u) {
		return 0u;
	}
	return xv_b_rec((unsigned char)(n - 1u)) + 1u;
}

void bk_nop(void) __banked
{
}

unsigned long bk_a32(unsigned long a, unsigned char b) __banked
{
	xp_ran |= XP_RAN_BANKED;
	return a + b;
}

unsigned int bk_reca(unsigned char n) __banked
{
	xp_rec_entries++;
	if (n == 0u) {
		return 0u;
	}
	return bk_recb((unsigned char)(n - 1u)) + 1u;
}
