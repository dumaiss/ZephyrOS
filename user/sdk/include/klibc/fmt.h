/**
 * fmt.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KLIBC_FMT_H
#define KLIBC_FMT_H

#include "kos/types.h"

/**
 * Format unsigned value using uppercase digits and reverse temporary, then
 * NUL. Base<2 selects10; otherwise require base<=16. Caller supplies
 * destination max(digits,width)+1 and width<=17 for utoa or<=33 for ultoa to
 * fit private temporary; no validation. Padding uses literal pad.
 */
void utoa(char *dst, unsigned int value, unsigned char base,
	      unsigned char width, char pad);
/**
 * Format unsigned value using uppercase digits and reverse temporary, then
 * NUL. Base<2 selects10; otherwise require base<=16. Caller supplies
 * destination max(digits,width)+1 and width<=17 for utoa or<=33 for ultoa to
 * fit private temporary; no validation. Padding uses literal pad.
 */
void ultoa(char *dst, unsigned long value, unsigned char base,
	       unsigned char width, char pad);
/**
 * Format signed magnitude including minimum negative value, uppercase digits
 * and NUL into caller-owned writable dst. Base<2 selects10; otherwise require
 * base<=16. width is minimum, exactly pad == '0' selects zero fill; every
 * other pad produces spaces. Caller provides max(digits+sign,width)+1 bytes;
 * no bound check. Used by printf with its temporary width limit.
 */
void itoa(char *dst, int value, unsigned char base,
	      unsigned char width, char pad);
/**
 * Format signed magnitude including minimum negative value, uppercase digits
 * and NUL into caller-owned writable dst. Base<2 selects10; otherwise require
 * base<=16. width is minimum, exactly pad == '0' selects zero fill; every
 * other pad produces spaces. Caller provides max(digits+sign,width)+1 bytes;
 * no bound check. Used by printf with its temporary width limit.
 */
void ltoa(char *dst, long value, unsigned char base,
	      unsigned char width, char pad);

/**
 * Format %s/%c/%d/%u/%x/%ld/%lu/%lx/%% plus optional0 and decimal width to
 * buffered console. Require matching arguments/readable fmt, total
 * output<65536 and numeric width<=17 for unsigned16,<=33 unsigned32,<=35
 * signed conversions (internal temporary bound). Width parsed modulo256.
 * Return count as signed int (counts >=32768 appear negative, not errno);
 * ignores output errors, unknown specifier emits literal suffix.
 */
int printf(const char *fmt, ...);
/**
 * Format supported conversions into dst, retaining at most size-1 bytes and
 * NUL when size>0; return would-be unsigned16 count as int (>=32768 appears
 * negative, not errno). Require nonnull writable dst for positive size and
 * readable fmt/valid varargs; NULL dst selects console sink even for size0.
 * Count/width bounds follow printf contract; no native error result.
 */
int snprintf(char *dst, unsigned int size, const char *fmt, ...);

#endif /* KLIBC_FMT_H */
