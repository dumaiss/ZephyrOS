#include "klibc/string.h"

/**
 *  Scan readable NUL-terminated src completely; copy at most size-1 to
 * nonoverlapping writable dst and NUL if size>0.
 * @see user/sdk/include/klibc/string.h for caller contract.
 */
unsigned int strlcpy(char *dst, const char *src, unsigned int size)
{
	unsigned int i = 0;
	unsigned int srclen = 0;

	while (src[srclen] != '\0') {
		++srclen;
	}
	if (size != 0u) {
		while (i + 1u < size && src[i] != '\0') {
			dst[i] = src[i];
			++i;
		}
		dst[i] = '\0';
	}
	return srclen;
}
