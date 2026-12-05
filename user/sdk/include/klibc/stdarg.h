/**
 * stdarg.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KLIBC_STDARG_H
#define KLIBC_STDARG_H

typedef unsigned char *va_list;

/**
 * Point marker just after last named stack argument under SDCC Z80 variadic
 * ABI; marker/last must be valid lvalues, lifetime is active call.
 */
#define va_start(marker, last) { (marker) = (va_list)&(last) + sizeof(last); }
/**
 * Advance byte-pointer marker by sizeof(type) and read preceding argument;
 * caller supplies exact promoted ABI type, no alignment/type/bounds
 * validation.
 */
#define va_arg(marker, type) \
	(*((type *)(((marker) += sizeof(type)) - sizeof(type))))
/**
 * Copy stack cursor to independently advance dest while source argument frame
 * remains alive; dest/src expressions used once.
 */
#define va_copy(dest, src) { (dest) = (src); }
/**
 * Invalidate marker by assigning NULL; releases no allocation and does not
 * alter argument frame.
 */
#define va_end(marker) { (marker) = (va_list)0; }

#endif /* KLIBC_STDARG_H */
