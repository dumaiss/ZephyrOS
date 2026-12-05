/**
 * string.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KLIBC_STRING_H
#define KLIBC_STRING_H

#include "kos/types.h"

/**
 * Return16-bit length of readable NUL-terminated s using CPIR; no null/bounds
 * validation, terminator must occur in valid target-addressable storage.
 */
unsigned int strlen(const char *s);
/**
 * Compare unsigned bytes and return the exact signed16 difference of unequal unsigned bytes. strcmp stops at NUL; strncmp also stops
 * at n; memcmp compares exactly n bytes. Caller provides readable extents; n0
 * bounded variants dereference neither input.
 */
int          strcmp(const char *a, const char *b);
/**
 * Compare unsigned bytes and return the exact signed16 difference of unequal unsigned bytes. strcmp stops at NUL; strncmp also stops
 * at n; memcmp compares exactly n bytes. Caller provides readable extents; n0
 * bounded variants dereference neither input.
 */
int          strncmp(const char *a, const char *b, unsigned int n);
/**
 * Return borrowed pointer to first(char)c including terminator, orNULL;
 * require readable NUL-terminated s. No source mutation.
 */
char        *strchr(const char *s, int c);
/**
 * Scan readable NUL-terminated s including terminator, returning borrowed
 * pointer to last byte equal to(char)c orNULL. Does not mutate source; c0
 * finds terminator.
 */
char        *strrchr(const char *s, int c);

/**
 * Copy n bytes forward from readable src to writable dst and return dst.
 * Extents must not overlap or wrap target address space; n0 touches neither.
 * SDCC callee removes stacked n.
 */
void        *memcpy(void *dst, const void *src, unsigned int n);
/**
 * Copy n bytes preserving overlap by choosing descending direction only for
 * dst inside source above it; otherwise ascending. Caller supplies valid
 * nonwrapping extents; return dst, including n0/same pointer. Callee removes
 * stacked n.
 */
void        *memmove(void *dst, const void *src, unsigned int n);
/**
 * Set n writable bytes to low byte of c by seed and LDIR; return dst. n0 does
 * not dereference; nonwrapping extent required. Callee removes stacked n.
 */
void        *memset(void *dst, int c, unsigned int n);
/**
 * Compare unsigned bytes and return the exact signed16 difference of unequal unsigned bytes. strcmp stops at NUL; strncmp also stops
 * at n; memcmp compares exactly n bytes. Caller provides readable extents; n0
 * bounded variants dereference neither input.
 */
int          memcmp(const void *a, const void *b, unsigned int n);

/**
 * Scan readable NUL-terminated src completely; copy at most size-1 to
 * nonoverlapping writable dst and NUL if size>0. Return source length
 * modulo16bits. size0 does not touch dst, but still scans src.
 */
unsigned int strlcpy(char *dst, const char *src, unsigned int size);
/**
 * Scan BOTH dst and src to NUL without bounding dst scan by size. Caller must
 * supply terminated dst even when size0. If dlen>=size leave dst unchanged and
 * return dlen+srclen; otherwise append within size and NUL. Nonoverlap
 * required; result wraps target unsigned16.
 */
unsigned int strlcat(char *dst, const char *src, unsigned int size);

#endif /* KLIBC_STRING_H */
