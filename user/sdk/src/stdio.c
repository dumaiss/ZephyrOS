/**
 * stdio.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos/timer.h"

#include "kos_internal.h"
#include "stdio_internal.h"

/**
 * stdio.c-owned four-slot program-lifetime FILE pool,each512-byte buffer;
 * handle0free. fopen reserves/initializes and fclose clears even after error.
 * FILE pointers are borrowed slot references and become invalid for caller use
 * after close/reuse; no recursive/interrupt-safe state guarantee.
 */
struct kos_stream kos_streams[KOS_STREAM_MAX];

/**
 * Require nonempty readable mode and writable direction; accept r/w/a followed
 * by any number of b bytes and NUL. Set read/write direction and flags,
 * return0 for malformed suffix (including+). Does not open or allocate.
 */
static unsigned int stdio_mode(const char *mode, unsigned char *direction)
{
	unsigned int i = 1u;
	unsigned int flags;

	switch (mode[0]) {
	case 'r':
		flags = KFS_O_READ;
		*direction = KOS_STREAM_READ;
		break;
	case 'w':
		flags = KFS_O_WRITE | KFS_O_CREATE | KFS_O_TRUNC;
		*direction = KOS_STREAM_WRITE;
		break;
	case 'a':
		flags = KFS_O_WRITE | KFS_O_CREATE;
		*direction = KOS_STREAM_WRITE;
		break;
	default:
		return 0u;
	}
	/* A 'b' is accepted and ignored: the streams are byte streams. */
	while (mode[i] == 'b') {
		++i;
	}
	return mode[i] == '\0' ? flags : 0u;
}

/**
 * Read512bytes into live stream buffer without advancing logical pos. Set ERR
 * on negative, EOF/count0 on zero, otherwise publish count/next0. Optional
 * timer measures even failed/EOF reads; failed first timestamp may cause end-0
 * sample, sums/counters wrap. Caller consumes old buffer before refill.
 *
 * Implementation walkthrough:
 * 1. Attempt starting timestamp; failed sample substitutes0, not disabled
 * measurement.
 * 2. Fill buffer then optionally record elapsed even for EOF/error;
 * wrapping counters are observations.
 * 3. Publish ERR or EOF/count0, otherwise valid count and next0; logical
 * pos remains caller-owned.
 */
int kos_stream_refill(struct kos_stream *s)
{
	uint32_t start = 0u;
	uint32_t end = 0u;
	int result;

	/* Phase 1 — Attempt starting timestamp; failed sample substitutes0,
	 * not disabled measurement. */
	if (s->timer != 0) {
		if (timer_now(s->timer, &start) < 0) {
			start = 0u;
		}
	}
	/* Phase 2 — Fill buffer then optionally record elapsed even for
	 * EOF/error; wrapping counters are observations. */
	result = read((unsigned int)s->handle, s->buf, KOS_STREAM_BUF_SIZE);
	if (s->timer != 0 && timer_now(s->timer, &end) == 0) {
		uint32_t counts = end - start;

		if (s->refill_count == 0u || counts < s->refill_min) {
			s->refill_min = counts;
		}
		if (counts > s->refill_max) {
			s->refill_max = counts;
		}
		s->refill_sum += counts;
		++s->refill_count;
	}
	/* Phase 3 — Publish ERR or EOF/count0, otherwise valid count and
	 * next0; logical pos remains caller-owned. */
	if (result < 0) {
		s->state |= KOS_STREAM_ERR;
		return result;
	}
	if (result == 0) {
		s->state |= KOS_STREAM_EOF;
		s->count = 0u;
		s->next = 0u;
		return 0;
	}
	s->count = (unsigned int)result;
	s->next = 0u;
	return result;
}

/**
 * For DIRTY stream, repeatedly write from local done offset until complete,
 * then clear count/DIRTY. On nonpositive result set ERR and return
 * negative/EIO, retaining ORIGINAL full buffer/count/DIRTY despite prior
 * writes; later retry can resend prefix. Require live stream and stable
 * buffered bytes; no logical pos change.
 */
int kos_stream_push(struct kos_stream *s)
{
	unsigned int done = 0u;

	if ((s->state & KOS_STREAM_DIRTY) == 0u) {
		/* Nothing was written: the bytes a read stream holds in
		 * its buffer are not ours to send. */
		return 0;
	}
	while (done < s->count) {
		int result = write((unsigned int)s->handle, s->buf + done,
				   s->count - done);

		if (result <= 0) {
			s->state |= KOS_STREAM_ERR;
			return result < 0 ? result : -KOS_EIO;
		}
		done += (unsigned int)result;
	}
	s->count = 0u;
	s->state &= (unsigned char)~KOS_STREAM_DIRTY;
	return 0;
}

/**
 *  Validate path/mode, accept r/w/a with repeated b suffix, find one
 * of4free512-byte slots and open FILE.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Validate mode/path and select free slot before provider open.
 * 2. Acquire provider handle and initialize slot only after successful bind.
 * 3. For append seek END once; failed seek attempts close and frees local
 * slot.
 * 4. Publish exit hook only after successful preparation; caller receives live
 * slot.
 */
FILE *fopen(const char *path, const char *mode)
{
	unsigned char direction = 0u;
	unsigned int flags;
	unsigned int i;
	struct kos_stream *s = (struct kos_stream *)0;

	/* Phase 1 — Validate mode/path and select free slot before provider
	 * open. */
	if (path == (const char *)0 || mode == (const char *)0 ||
	    mode[0] == '\0') {
		return (FILE *)0;
	}
	flags = stdio_mode(mode, &direction);
	if (flags == 0u) {
		return (FILE *)0;
	}
	for (i = 0u; i < KOS_STREAM_MAX; ++i) {
		if (kos_streams[i].handle == 0) {
			s = &kos_streams[i];
			break;
		}
	}
	if (s == (struct kos_stream *)0) {
		return (FILE *)0;   /* the pool is exhausted */
	}

	/* Phase 2 — Acquire provider handle and initialize slot only after
	 * successful bind. */
	s->handle = open(path, (unsigned char)flags);
	if (s->handle < 0) {
		s->handle = 0;
		return (FILE *)0;
	}
	s->mode = direction;
	s->state = 0u;
	s->count = 0u;
	s->next = 0u;
	s->pos = 0L;
	s->timer = 0;
	s->refill_count = 0u;
	s->refill_min = 0u;
	s->refill_max = 0u;
	s->refill_sum = 0u;
	/* Phase 3 — For append seek END once; failed seek attempts close and
	 * frees local slot. */
	if (mode[0] == 'a') {
		/* The write position is the end of the file. */
		long end = seek((unsigned int)s->handle, 0L, KFS_SEEK_END);

		if (end < 0) {
			(void)close((unsigned int)s->handle);
			s->handle = 0;
			return (FILE *)0;
		}
		s->pos = end;
	}
	/* Phase 4 — Publish exit hook only after successful preparation;
	 * caller receives live slot. */
	kos_stream_flush = kos_stdio_flush_all;
	return (FILE *)s;
}

/**
 *  Require live accessible stream else EINVAL.
 * @see user/sdk/include/klibc/stdio.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Validate live pointer before flushing.
 * 2. Attempt output, then close regardless of output error; preserve first
 * push error.
 * 3. Release local slot even when remote flush/close fails; reset borrowed
 * state.
 */
int fclose(FILE *stream)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);
	int result;

	/* Phase 1 — Validate live pointer before flushing. */
	if (s == (struct kos_stream *)0) {
		return -KOS_EINVAL;
	}
	/* Phase 2 — Attempt output, then close regardless of output error;
	 * preserve first push error. */
	result = kos_stream_push(s);
	{
		int closed = close((unsigned int)s->handle);

		if (result >= 0) {
			result = closed;
		}
	}
	/* Phase 3 — Release local slot even when remote flush/close fails;
	 * reset borrowed state. */
	s->handle = 0;
	s->mode = 0u;
	s->state = 0u;
	s->count = 0u;
	s->next = 0u;
	s->pos = 0L;
	s->timer = 0;
	s->refill_count = 0u;
	return result;
}

/**
 * Exit hook: attempt push on every live stream, ignoring results. Console is
 * flushed separately by kos_exit_flush; this helper does not close streams or
 * prove delivery.
 */
void kos_stdio_flush_all(void)
{
	unsigned int i;

	for (i = 0u; i < KOS_STREAM_MAX; ++i) {
		if (kos_streams[i].handle != 0) {
			(void)kos_stream_push(&kos_streams[i]);
		}
	}
}
