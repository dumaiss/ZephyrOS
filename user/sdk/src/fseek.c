/**
 * fseek.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "stdio_internal.h"

/**
 *  Require live stream and SET/CUR/END, else EINVAL.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Validate pointer/origin before touching buffer or provider.
 * 2. Flush pending output first; refusal stops before discarding input.
 * 3. Discard input and clear EOF before seek; no rollback on later refusal.
 * 4. Use logical absolute target for SET/CUR, provider END for file length.
 * 5. On failure preserve old logical pos and mark ERR; on success publish
 * returned position.
 */
int fseek(FILE *stream, long offset, int whence)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);
	long result;

	/* Phase 1 — Validate pointer/origin before touching buffer or
	 * provider. */
	if (s == (struct kos_stream *)0) {
		return -KOS_EINVAL;
	}
	if (whence != SEEK_SET && whence != SEEK_CUR &&
	    whence != SEEK_END) {
		return -KOS_EINVAL;
	}
	/* Phase 2 — Flush pending output first; refusal stops before
	 * discarding input. */
	result = kos_stream_push(s);
	/* Phase 5 — On failure preserve old logical pos and mark ERR; on
	 * success publish returned position. */
	if (result < 0) {
		return (int)result;
	}
	/* Phase 3 — Discard input and clear EOF before seek; no rollback on
	 * later refusal. */
	s->count = 0u;
	s->next = 0u;
	s->state &= (unsigned char)~KOS_STREAM_EOF;
	/* Phase 4 — Use logical absolute target for SET/CUR, provider END for
	 * file length. */
	if (whence != SEEK_END) {

		long target = whence == SEEK_CUR ? s->pos + offset :
						      offset;

		result = seek((unsigned int)s->handle, target, KFS_SEEK_SET);
	} else {
		/* Only the handle knows the file's length. */
		result = seek((unsigned int)s->handle, offset, KFS_SEEK_END);
	}
	if (result < 0) {
		s->state |= KOS_STREAM_ERR;
		return (int)result;
	}
	s->pos = result;
	return 0;
}

/**
 *  Return the live stream logical byte position, accounting for unread or
 * pending bytes, or-1 for NULL/handle0.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
long ftell(FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);

	return s == (struct kos_stream *)0 ? -1L : s->pos;
}

/**
 *  For a live stream, ignore fseek(0,SET) result then clear ERR even on
 * failure.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
void rewind(FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);

	if (s == (struct kos_stream *)0) {
		return;
	}
	(void)fseek(stream, 0L, SEEK_SET);
	s->state &= (unsigned char)~KOS_STREAM_ERR;
}

/**
 *  For nonnull live stream push pending writes, else EINVAL.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Handle one explicit stream through live-pointer macro, rejecting invalid input.
 * 2. For NULL traverse every live stream and retain first negative push, continuing after failures.
 * 3. Always try console after streams; retain first negative result without claiming durable output.
 */
int fflush(FILE *stream)
{
	int result = 0;

	/* Phase 1 — Handle one explicit stream through live-pointer macro, rejecting invalid input. */
	if (stream != (FILE *)0) {
		struct kos_stream *s = KOS_STREAM_SLOT(stream);

		return s == (struct kos_stream *)0 ? -KOS_EINVAL :
						     kos_stream_push(s);
	}
	{
		/* Phase 2 — For NULL traverse every live stream and retain first negative push, continuing after failures. */
		unsigned int i;

		for (i = 0u; i < KOS_STREAM_MAX; ++i) {
			if (kos_streams[i].handle != 0) {
				int pushed = kos_stream_push(&kos_streams[i]);

				if (pushed < 0 && result == 0) {
					result = pushed;
				}
			}
		}
	}
	{
		/* Phase 3 — Always try console after streams; retain first negative result without claiming durable output. */
		int flushed = console_flush();

		if (flushed < 0 && result == 0) {
			result = flushed;
		}
	}
	return result;
}
