/**
 * stdio_internal.h: native SDK implementation/contracts. Public declarations
 * own caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SRC_STDIO_INTERNAL_H
#define KOS_SRC_STDIO_INTERNAL_H

#include "klibc/stdio.h"

/* Stream modes and state bits (`struct kos_stream.mode` is read or
 * write, never both; the state bits are the sticky flags). */
#define KOS_STREAM_READ  0x01u
#define KOS_STREAM_WRITE 0x02u
#define KOS_STREAM_DIRTY 0x04u
#define KOS_STREAM_EOF   0x08u
#define KOS_STREAM_ERR   0x10u

/* The one descriptor a FILE call carries is at most this many bytes
 * (kos/ipc.h), so a direct read or write is chunked to it. */
#define KOS_STREAM_IO_MAX 4096u

/**
 * SDK-private four-slot pool record:handle0 means free,read/write mode,sticky
 * EOF/ERR,DIRTY write state,count/next,logical pos and512-byte buffer. Reader
 * logical pos trails provider by unread bytes; writer logical pos leads
 * provider by pending bytes. Partial push failure retains original batch
 * despite provider progress. Timer handle borrowed; fopen/fclose own slot
 * lifetime and mutable state, no general reentrancy.
 */
struct kos_stream {
	int handle;
	unsigned char mode;
	unsigned char state;
	unsigned int count;
	unsigned int next;
	long pos;
	int timer;
	uint32_t refill_min;
	uint32_t refill_max;
	uint32_t refill_sum;
	unsigned int refill_count;
	char buf[KOS_STREAM_BUF_SIZE];
};

/**
 * stdio.c-owned four-slot program-lifetime FILE pool,each512-byte buffer;
 * handle0free. fopen reserves/initializes and fclose clears even after error.
 * FILE pointers are borrowed slot references and become invalid for caller use
 * after close/reuse; no recursive/interrupt-safe state guarantee.
 */
extern struct kos_stream kos_streams[KOS_STREAM_MAX];

/**
 * Check only nonnull pointer and nonzero handle; DOES NOT validate pool
 * membership or pointer address. f may be evaluated up to three times, so pass
 * a stable side-effect-free actual FILE pointer.
 */
#define KOS_STREAM_SLOT(f) \
	(((f) != (FILE *)0 && (f)->handle != 0) ? (f) : (FILE *)0)

/**
 * Read512bytes into live stream buffer without advancing logical pos. Set ERR
 * on negative, EOF/count0 on zero, otherwise publish count/next0. Optional
 * timer measures even failed/EOF reads; failed first timestamp may cause end-0
 * sample, sums/counters wrap. Caller consumes old buffer before refill.
 */
int kos_stream_refill(struct kos_stream *s);

/**
 * For DIRTY stream, repeatedly write from local done offset until complete,
 * then clear count/DIRTY. On nonpositive result set ERR and return
 * negative/EIO, retaining ORIGINAL full buffer/count/DIRTY despite prior
 * writes; later retry can resend prefix. Require live stream and stable
 * buffered bytes; no logical pos change.
 */
int kos_stream_push(struct kos_stream *s);

/**
 * Exit hook: attempt push on every live stream, ignoring results. Console is
 * flushed separately by kos_exit_flush; this helper does not close streams or
 * prove delivery.
 */
void kos_stdio_flush_all(void);

#endif /* KOS_SRC_STDIO_INTERNAL_H */
