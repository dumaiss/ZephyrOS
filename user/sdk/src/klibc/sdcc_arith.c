/**
 * sdcc_arith.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos/types.h"

unsigned long kos_divulong(unsigned long a, unsigned long b);
unsigned long kos_modulong(unsigned long a, unsigned long b);

/**
 * Perform32 shift/subtract iterations without recursive compiler division.
 * Return quotient/remainder of unsigned32 operands, zero for divisor0;
 * arithmetic follows target unsigned wrap. No shared state or error flag.
 */
unsigned long kos_divulong(unsigned long a, unsigned long b)
{
	unsigned long q = 0;
	unsigned long r = 0;
	unsigned char i;

	if (b == 0uL) {
		return 0uL;
	}
	for (i = 0; i < 32u; ++i) {
		r = (unsigned long)((r << 1) | (a >> 31));
		a = (unsigned long)(a << 1);
		q = (unsigned long)(q << 1);
		if (r >= b) {
			r = (unsigned long)(r - b);
			q = (unsigned long)(q | 1uL);
		}
	}
	return q;
}

/**
 * Perform32 shift/subtract iterations without recursive compiler division.
 * Return quotient/remainder of unsigned32 operands, zero for divisor0;
 * arithmetic follows target unsigned wrap. No shared state or error flag.
 */
unsigned long kos_modulong(unsigned long a, unsigned long b)
{
	unsigned long r = 0;
	unsigned char i;

	if (b == 0uL) {
		return 0uL;
	}
	for (i = 0; i < 32u; ++i) {
		r = (unsigned long)((r << 1) | (a >> 31));
		a = (unsigned long)(a << 1);
		if (r >= b) {
			r = (unsigned long)(r - b);
		}
	}
	return r;
}
