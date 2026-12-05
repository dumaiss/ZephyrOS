/**
 * reader.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_READER_H
#define KOS_READER_H

#include "kos/types.h"

/**
 * Forward tag naming a borrowed live backing resource for reader constructors.
 * No object definition/storage here; owning implementation defines lifetime
 * and mutable state.
 */
struct kos_stream;
/**
 * Forward tag naming a borrowed live backing resource for reader constructors.
 * No object definition/storage here; owning implementation defines lifetime
 * and mutable state.
 */
struct kres_resource;

/* Absolute read from byte `offset`: 0..requested, 0 at the end, or a
 * negative error.  The source is borrowed; the adapter never closes
 * it. */
typedef int (*kos_read_at_fn)(void *context, uint32_t offset,
			      void *dst, uint16_t requested);

/**
 * Caller-owned read-at interface borrowing context and callback with captured
 * logical size. Callback returns0..requested or negative error, caller
 * enforces output extent; positive counts must never exceed request.
 * Positive count must fit target signed int (at most32767).
 * Constructor does not own/close backing resources. Source/record mutation
 * must preserve captured extent consistency.
 */
typedef struct kos_reader {
	void *context;	       /* the borrowed backing object */
	kos_read_at_fn read_at;
	uint32_t size;	       /* the exact logical byte length */
} kos_reader_t;

/**
 * Caller-owned descriptor borrowing live FILE-protocol handle. Record AND
 * handle outlive reader; absolute seeks/reads change shared position.
 * Constructor captures size by END seek and does not restore cursor or close
 * handle.
 */
typedef struct kos_handle_source {
	unsigned int handle;
} kos_handle_source_t;

/**
 * Caller-owned descriptor borrowing readable target-addressable data extent
 * and32-bit logical size. Record AND bytes outlive reader; size0 permits NULL
 * at construction but callback rejects NULL data. uint32 size does not extend
 * target pointer addressing.
 */
typedef struct kos_memory_source {
	const void *data;
	uint32_t size;
} kos_memory_source_t;

/**
 * Require nonnull out/source. Seek borrowed handle to END and leave cursor
 * there; negative result returns without changing out. On success capture
 * signed-long size and borrow source record/handle; no close/dup. Both outlive
 * reader and offsets must fit signed long.
 */
int kos_reader_from_handle(kos_reader_t *out, kos_handle_source_t *source);
/**
 * Require nonnull out/stream, seek stream END then ftell; propagate failure,
 * leaving source position/flags possibly changed and out untouched. On success
 * capture size, borrow stream and install callback. No close/dup; stream
 * outlives reader, offsets fit signed long.
 */
int kos_reader_from_stdio(kos_reader_t *out, struct kos_stream *stream);
/**
 * Construct a borrowed KRES read-at adapter over a live resource; require
 * nonnull out/resource and source lifetime exceeding reader. Return0 or
 * -KOS_EINVAL for NULL arguments; no resource close/dup. Direct form writes into
 * resident/common caller buffer. Definition and full library error/position
 * review belong with KRES implementation contracts.
 */
int kos_reader_from_kres(kos_reader_t *out, struct kres_resource *resource);

/**
 * Construct a borrowed KRES read-at adapter over a live resource; require
 * nonnull out/resource and source lifetime exceeding reader. Return0 or
 * -KOS_EINVAL for NULL arguments; no resource close/dup. Direct form writes into
 * resident/common caller buffer. Definition and full library error/position
 * review belong with KRES implementation contracts.
 */
int kos_reader_from_kres_direct(kos_reader_t *out,
				struct kres_resource *resource);
/**
 * Require nonnull out/source and data unless size0; on success borrow BOTH
 * record and bytes, install callback and captured size, return0. On EINVAL
 * leave out unchanged. NULL data,size0 construction succeeds but direct
 * callback rejects NULL data even at EOF. Source record/bytes must outlive
 * reader and remain consistent.
 */
int kos_reader_from_memory(kos_reader_t *out, kos_memory_source_t *source);

/**
 * Require nonnull reader/dst even length0; validate offset/length against
 * captured size, returning EIO if outside. Repeatedly call valid
 * read_at/context until length done; propagate negative error, convert early0
 * to EIO, preserve partial destination. Callback must return
 * positive<=requested; no defensive bound check. Return length as target int
 * (caller limits positive representability).
 */
int kos_reader_read_full(const kos_reader_t *reader, uint32_t offset,
			 void *dst, uint16_t length);

#endif /* KOS_READER_H */
