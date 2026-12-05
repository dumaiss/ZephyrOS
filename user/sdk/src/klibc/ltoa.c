#include "klibc/fmt.h"

/* Divide in place by `base`, return the remainder (divmod.asm). */
unsigned int kos_divmod32(unsigned long *value, unsigned int base);

/**
 *  Format signed magnitude including minimum negative value, uppercase digits
 * and NUL into caller-owned writable dst.
 * @see user/sdk/include/klibc/fmt.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Select decimal fallback, then derive unsigned magnitude without signed
 * minimum negation.
 * 2. Generate reversed digits using in-place quotient/remainder; caller
 * bounds base by digit table.
 * 3. Determine sign-aware padding before output so minus precedes zero
 * fill.
 * 4. Emit sign,zero fill,digits and NUL into caller capacity; no error
 * rollback.
 */
void ltoa(char *dst, long value, unsigned char base,
	      unsigned char width, char pad)
{
	static const char digits[] = "0123456789ABCDEF";
	char tmp[33];
	unsigned char n = 0;
	unsigned long mag;
	unsigned int total;
	unsigned int zeros = 0;
	int neg = value < 0;
	char *o = dst;

	/* Phase 1 — Select decimal fallback, then derive unsigned magnitude
	 * without signed minimum negation. */
	if (base < 2u) {
		base = 10u;
	}
	mag = neg ? (unsigned long)(0uL - (unsigned long)value)
		  : (unsigned long)value;
	/* Phase 2 — Generate reversed digits using in-place
	 * quotient/remainder; caller bounds base by digit table. */
	do {
		tmp[n++] = digits[kos_divmod32(&mag, base)];
	} while (mag != 0u && n < sizeof(tmp));
	/* Phase 3 — Determine sign-aware padding before output so minus
	 * precedes zero fill. */
	total = (unsigned int)n + (neg ? 1u : 0u);
	if (pad != '0' && width > total) {
		unsigned int spaces = (unsigned int)width - total;

		while (spaces-- != 0u) {
			*o++ = ' ';
		}
	} else if (pad == '0' && width > total) {
		zeros = (unsigned int)width - total;
	}
	/* Phase 4 — Emit sign,zero fill,digits and NUL into caller
	 * capacity; no error rollback. */
	if (neg) {
		*o++ = '-';
	}
	while (zeros-- != 0u) {
		*o++ = '0';
	}
	while (n != 0u) {
		*o++ = tmp[--n];
	}
	*o = '\0';
}
