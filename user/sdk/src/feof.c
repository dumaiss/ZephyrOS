/**
 * feof.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "stdio_internal.h"

/**
 *  Return whether EOF is set on a nonnull live stream; NULL or handle0 returns
 * false.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
int feof(FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);

	return s != (struct kos_stream *)0 &&
	       (s->state & KOS_STREAM_EOF) != 0u;
}

/**
 *  Return sticky ERR on a nonnull live stream; NULL or handle0 returns false.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
int ferror(FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);

	return s != (struct kos_stream *)0 &&
	       (s->state & KOS_STREAM_ERR) != 0u;
}
