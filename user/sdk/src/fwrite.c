/**
 * fwrite.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "stdio_internal.h"

/**
 * Flush pending output before direct chunks>=512; buffer smaller pieces,
 * advancing pos/count as accepted. Return accepted bytes on error and set ERR
 * via write/push. A full returned count can coexist with flush failure and
 * pending bytes. Caller supplies stable source and live write stream; no
 * durable-write guarantee.
 *
 * Implementation walkthrough:
 * 1. For large spans flush pending bytes before direct descriptor-sized
 * writes.
 * 2. Accept smaller tail into buffer and advance logical position/count
 * before flush.
 * 3. Push a newly full batch; failure may still return all accepted bytes
 * with DIRTY/ERR retained.
 */
static unsigned int fwrite_span(struct kos_stream *s,
				const unsigned char *src, unsigned int size)
{
	unsigned int done = 0u;

	/* Phase 1 — For large spans flush pending bytes before direct
	 * descriptor-sized writes. */
	while (done < size) {
		unsigned int remaining = size - done;
		unsigned int room, take;

		if (remaining >= KOS_STREAM_BUF_SIZE) {
			unsigned int chunk = remaining > KOS_STREAM_IO_MAX ?
					     KOS_STREAM_IO_MAX : remaining;
			int result;

			if (kos_stream_push(s) < 0) {
				break;
			}
			result = write((unsigned int)s->handle, src + done,
				       chunk);
			if (result <= 0) {
				s->state |= KOS_STREAM_ERR;
				break;
			}
			done += (unsigned int)result;
			s->pos += (long)result;
			continue;
		}
		/* Phase 2 — Accept smaller tail into buffer and advance logical
		 * position/count before flush. */
		room = KOS_STREAM_BUF_SIZE - s->count;
		take = remaining < room ? remaining : room;
		memcpy(s->buf + s->count, src + done, take);
		s->count += take;
		done += take;
		s->pos += (long)take;
		s->state |= KOS_STREAM_DIRTY;
		/* Phase 3 — Push a newly full batch; failure may still return all
		 * accepted bytes with DIRTY/ERR retained. */
		if (s->count == KOS_STREAM_BUF_SIZE &&
		    kos_stream_push(s) < 0) {
			break;
		}
	}
	return done;
}

/**
 *  Return whole items accepted; zero size/count returns0.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Handle zero/invalid requests before source reads or stream acceptance.
 * 2. Use byte/single-item/small-product paths; buffered acceptance can precede
 * flush error.
 * 3. Group whole items without intermediate16-bit wrap; partial final item
 * stays accepted.
 */
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);
	const unsigned char *at = (const unsigned char *)ptr;
	unsigned int limit, group, bytes, done, items = 0u;

	/* Phase 1 — Handle zero/invalid requests before source reads or
	 * stream acceptance. */
	if (size == 0u || nmemb == 0u) {
		return 0u;
	}
	if (s == (struct kos_stream *)0 ||
	    (s->mode & KOS_STREAM_WRITE) == 0u || ptr == (const void *)0) {
		if (s != (struct kos_stream *)0) {
			s->state |= KOS_STREAM_ERR;
		}
		return 0u;
	}
	/* Phase 2 — Use byte/single-item/small-product paths; buffered
	 * acceptance can precede flush error. */
	if (size == 1u) {
		return (size_t)fwrite_span(s, at, nmemb);
	}
	if (nmemb == 1u) {
		return fwrite_span(s, at, size) == size ? 1u : 0u;
	}
	if ((size | nmemb) <= 0xFFu) {
		bytes = nmemb * size;
		done = fwrite_span(s, at, bytes);
		return (size_t)(done == bytes ? nmemb : done / size);
	}
	/* Phase 3 — Group whole items without intermediate16-bit wrap;
	 * partial final item stays accepted. */
	limit = 0xFFFFu / size;
	while (nmemb != 0u) {
		group = nmemb < limit ? nmemb : limit;
		bytes = group * size;
		done = fwrite_span(s, at, bytes);
		if (done != bytes) {
			items += done / size;
			break;
		}
		items += group;
		at += bytes;
		nmemb -= group;
	}
	return (size_t)items;
}

/**
 *  Append the low byte to a live write stream, flushing a previously full
 * buffer first.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
int fputc(int c, FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);

	if (s == (struct kos_stream *)0 ||
	    (s->mode & KOS_STREAM_WRITE) == 0u) {
		if (s != (struct kos_stream *)0) {
			s->state |= KOS_STREAM_ERR;
		}
		return EOF;
	}
	if (s->count == (unsigned int)KOS_STREAM_BUF_SIZE &&
	    kos_stream_push(s) < 0) {
		return EOF;
	}
	s->buf[s->count] = (char)(unsigned char)c;
	++s->count;
	s->state |= KOS_STREAM_DIRTY;
	++s->pos;
	return (int)(unsigned char)c;
}

/**
 *  Append the low byte to a live write stream, flushing a previously full
 * buffer first.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
int putc(int c, FILE *stream)
{
	return fputc(c, stream);
}

/**
 *  Require readable nonnull NUL-terminated src: strlen runs before stream
 * validation.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
int fputs(const char *src, FILE *stream)
{
	unsigned int length = strlen(src);

	return fwrite(src, 1u, length, stream) == length ? 0 : EOF;
}
