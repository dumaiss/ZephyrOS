/**
 * fread.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "stdio_internal.h"

/**
 * Consume buffered runs first, direct-read descriptor-sized chunks for
 * requests>=512, then refill for a smaller tail. Advance logical pos only by
 * delivered bytes. Return delivered count on EOF/error; set sticky EOF/ERR and
 * retain partial destination. Caller supplies live readable stream and
 * writable extent.
 *
 * Implementation walkthrough:
 * 1. Serve unread buffer runs first; logical pos advances only by copied
 * bytes.
 * 2. Read larger remaining spans directly in descriptor-sized chunks;
 * preserve partial output on refusal.
 * 3. Refill only the small tail; zero/error stops and caller reports
 * complete-item prefix.
 */
static unsigned int fread_span(struct kos_stream *s, unsigned char *dst,
			       unsigned int size)
{
	unsigned int got = 0u;

	/* Phase 1 — Serve unread buffer runs first; logical pos advances
	 * only by copied bytes. */
	while (got < size) {
		unsigned int remaining = size - got;

		if (s->next < s->count) {
			unsigned int available = s->count - s->next;
			unsigned int take = remaining < available ?
					    remaining : available;

			memcpy(dst + got, s->buf + s->next, take);
			s->next += take;
			s->pos += (long)take;
			got += take;
			continue;
		}
		/* Phase 2 — Read larger remaining spans directly in
		 * descriptor-sized chunks; preserve partial output on refusal. */
		if (remaining >= KOS_STREAM_BUF_SIZE) {
			unsigned int chunk = remaining > KOS_STREAM_IO_MAX ?
					     KOS_STREAM_IO_MAX : remaining;
			int result = read((unsigned int)s->handle, dst + got,
					  chunk);

			if (result < 0) {
				s->state |= KOS_STREAM_ERR;
				break;
			}
			if (result == 0) {
				s->state |= KOS_STREAM_EOF;
				break;
			}
			got += (unsigned int)result;
			s->pos += (long)result;
			continue;
		}
		/* Phase 3 — Refill only the small tail; zero/error stops and caller
		 * reports complete-item prefix. */
		if (kos_stream_refill(s) <= 0) {
			break;
		}
	}
	return got;
}

/**
 *  Return whole items read; size0 or nmemb0 returns0 before validation.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Handle zero and invalid requests before destination writes.
 * 2. Use byte/single-item/small-product fast paths with identical partial-
 * item semantics.
 * 3. Group whole items within16-bit byte count; stop on short span but retain
 * partial final-item bytes.
 */
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);
	unsigned char *at = (unsigned char *)ptr;
	unsigned int limit, group, bytes, got, items = 0u;

	/* Phase 1 — Handle zero and invalid requests before destination
	 * writes. */
	if (size == 0u || nmemb == 0u) {
		return 0u;
	}
	if (s == (struct kos_stream *)0 || (s->mode & KOS_STREAM_READ) == 0u ||
	    ptr == (void *)0) {
		if (s != (struct kos_stream *)0) {
			s->state |= KOS_STREAM_ERR;
		}
		return 0u;
	}
	/* Phase 2 — Use byte/single-item/small-product fast paths with
	 * identical partial-item semantics. */
	if (size == 1u) {
		return (size_t)fread_span(s, at, nmemb);
	}
	if (nmemb == 1u) {
		return fread_span(s, at, size) == size ? 1u : 0u;
	}
	if ((size | nmemb) <= 0xFFu) {
		bytes = nmemb * size;
		got = fread_span(s, at, bytes);
		return (size_t)(got == bytes ? nmemb : got / size);
	}
	/* Phase 3 — Group whole items within16-bit byte count; stop on short
	 * span but retain partial final-item bytes. */
	limit = 0xFFFFu / size;
	while (nmemb != 0u) {
		group = nmemb < limit ? nmemb : limit;
		bytes = group * size;
		got = fread_span(s, at, bytes);
		if (got != bytes) {
			items += got / size;
			break;
		}
		items += group;
		at += bytes;
		nmemb -= group;
	}
	return (size_t)items;
}

/**
 *  Read one buffered unsigned byte and advance logical pos, refilling when
 * exhausted.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
int fgetc(FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);

	if (s == (struct kos_stream *)0 || (s->mode & KOS_STREAM_READ) == 0u) {
		if (s != (struct kos_stream *)0) {
			s->state |= KOS_STREAM_ERR;
		}
		return EOF;
	}
	if (s->next >= s->count && kos_stream_refill(s) <= 0) {
		return EOF;
	}
	++s->pos;
	return (int)(unsigned char)s->buf[s->next++];
}

/**
 *  Read one buffered unsigned byte and advance logical pos, refilling when
 * exhausted.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
int getc(FILE *stream)
{
	return fgetc(stream);
}

/**
 *  Read at most size-1 bytes through fgetc, retaining newline.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 */
char *fgets(char *dst, int size, FILE *stream)
{
	int i = 0;

	if (dst == (char *)0 || size <= 0) {
		return (char *)0;
	}
	while (i + 1 < size) {
		int ch = fgetc(stream);

		if (ch < 0) {
			break;
		}
		dst[i] = (char)ch;
		++i;
		if ((char)ch == '\n') {
			break;
		}
	}
	if (i == 0) {
		return (char *)0;
	}
	dst[i] = '\0';
	return dst;
}
