/* Executable-zone proof image: the program's permanent scenarios
 * (test-only; tests/test_mk2_transitions.py).  The test calls each one with
 * the program running and reads the results back. */

#include "xp.h"

volatile unsigned char xp_ran;
volatile unsigned char xp_rec_entries;
unsigned int xp_sum_block[3];

unsigned char r8;
unsigned int r16, r16b, r16c;
unsigned long r32, r32b;

/* 8-, 16- and 32-bit results; register, stack, callee- and
 * caller-cleanup arguments, through the ordinary veneer. */
void s_basic(void)
{
	r8 = xv_a8(0x11u, 0x2233u);
	r16 = xv_a16(0x1000u, 0x0234u);
	r32 = xv_a32(0x11223344ul, 0x55u, 0x0101u);
	r16b = xv_astk(1u, 2u, 3u, 0x1000u);
}

/* The same through __banked: three segments, two zones. */
void s_banked(void)
{
	r32b = bk_a32(0x01020304ul, 0x10u);
	r16c = bk_b16(0x1111u, 0x2222u);
	r8 = bk_c8(0x41u);
}

/* A -> B -> A on one zone; A -> A on its own top; A -> C -> A across
 * zones; a syscall from inside an overlay. */
void s_aba(void) { r16 = xv_aba(0x0100u); }
void s_self(void) { r16 = xv_a_self(3u); }
void s_cross(void) { r16 = xv_a_to_c(0x0010u); }
void s_sys(void) { r16 = xv_a_sys(); }

/* Nesting: n + 1 live veneer frames (alternating A and B). */
unsigned char s_depth;
void s_rec(void) { r16 = xv_a_rec(s_depth); }
void s_brec(void) { r16 = bk_reca(s_depth); }

/* Overlay code reading the DATA zone "story" (4000h) and making a
 * syscall while a DATA view shows there. */
void s_data(void) { r16 = xv_a_data(); }

/* __banked definitions in permanent code: ordinal 0, a plain call. */
void pk_nop(void) __banked
{
}

unsigned int pk_add(unsigned int a, unsigned int b) __banked
{
	return a + b;
}

void s_bplain(void) { r16b = pk_add(0x1200u, 0x0034u); }

/* Refusals: a DATA segment id, an id past the table. */
void s_bad_data(void) { r16 = xv_bad_data(1u, 2u); }
void s_bad_id(void) { r16 = xv_bad_id(1u, 2u); }
