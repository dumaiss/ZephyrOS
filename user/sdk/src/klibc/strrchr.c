#include "klibc/string.h"

/**
 *  Scan readable NUL-terminated s including terminator, returning borrowed
 * pointer to last byte equal to(char)c orNULL.
 * @see user/sdk/include/klibc/string.h for caller contract.
 */
char *strrchr(const char *s, int c)
{
	char ch = (char)c;
	char *last = (char *)0;

	for (;;) {
		if (*s == ch) {
			last = (char *)s;
		}
		if (*s == '\0') {
			return last;
		}
		++s;
	}
}
