/**
 * console_io.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

/**
 *  Require readable NUL-terminated text; scan its length before console_write,
 * omitting the terminator.
 * @see user/sdk/include/kos/console.h for caller contract.
 */
int console_puts(const char *text)
{
	const char *scan = text;
	unsigned int len = 0;

	while (*scan != '\0') {
		++scan;
		++len;
	}
	if (len == 0) {
		return 0;
	}
	return console_write(text, len);
}
