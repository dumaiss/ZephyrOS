/* KRES rebuild compaction. Construct a temporary container, rename original
 * to recovery, promote temporary and remove recovery. Checked failures
 * attempt cleanup with ignored secondary errors. Iterator errors suppressed
 * by helpers and unexpected short payload reads are implementation
 * limitations; this protocol is not an unconditional crash-safety or
 * source-completeness guarantee. Provider rename/sync semantics govern
 * physical durability.
 */

#include "kres_internal.h"

/* The temporary and recovery spellings: the path with one suffix
 * character appended (the host edition has no 8.3 limit; the KonaOS
 * adapter maps these to on-card names). */
#define KRES_TEMP_SUFFIX '~'
#define KRES_RECOVERY_SUFFIX '#'

/**
 * Append one suffix and NUL while checking out_size. A refusal can leave an
 * unterminated copied prefix; path must be terminated and out independently
 * writable.
 */
static int make_swap_name(char *out, unsigned int out_size,
			  const char *path, char suffix)
{
	uint16_t length = 0u;

	while (path[length] != '\0') {
		if ((unsigned int)length + 2u >= out_size) {
			return -KOS_EINVAL;
		}
		out[length] = path[length];
		++length;
	}
	out[length] = suffix;
	out[length + 1u] = '\0';
	return 0;
}

/* The swap and recovery spellings (static: two path buffers on the
 * stack would sit inside the copy loops). */
/**
 * Process-local bounded temporary compaction pathname; nonreentrant with
 * another compaction.
 */
static char kres_swap_path[KRES_PATH_MAX];
/**
 * Process-local recovery compaction pathname; adapter mapping may
 * truncate/collide names.
 */
static char kres_recovery_path[KRES_PATH_MAX];

/**
 * Read each live source chunk through shared staging and write it at the
 * matching target offset. Fail on nonexact reads; prior output persists.
 * Remaining byte counts narrow to uint 16 before the clamp, so large-range
 * representability needs caller review.
 */
static int copy_bytes(kres_resource *in, kres_resource *out)
{
	uint32_t at = 0u;

	while (at < in->used_bytes) {
		uint16_t chunk = (uint16_t)(in->used_bytes - at);
		int result;

		if (chunk > KRES_RECORD_SIZE) {
			chunk = KRES_RECORD_SIZE;
		}
		if (kres_seek(in, at) < 0) {
			return -KOS_EIO;
		}
		result = kres_read(in, kres_shared, chunk);
		if (result < 0) {
			return result;
		}
		if (result != (int)chunk) {
			return -KOS_EIO;
		}
		if (kres_seek(out, at) < 0) {
			return -KOS_EIO;
		}
		result = kres_write(out, kres_shared, chunk);
		if (result < 0) {
			return result;
		}
		at = (uint32_t)(at + chunk);
	}
	return 0;
}

/**
 * Iterate source names and create target reservations under the
 * tight/default policy before copying bytes. Logical descriptors are closed
 * on checked paths; a negative iterator result terminates the loop without
 * propagation, a separate implementation limitation.
 */
static int copy_resources(kres_container *src, kres_container *dst,
			  unsigned int flags)
{
	struct kres_iter it;
	struct kres_info info;
	int result;

	result = kres_iter_begin(src, &it);
	if (result < 0) {
		return result;
	}
	while (kres_iter_next(&it, &info) > 0) {
		uint16_t capacity = (flags & KRES_TIGHT) != 0u
					    ? (uint16_t)((info.used_bytes +
							  KRES_RECORD_SIZE - 1u) /
							 KRES_RECORD_SIZE)
					    : (uint16_t)info.allocated_records;
		kres_resource in;
		kres_resource out;

		if (capacity == 0u) {
			capacity = 1u;
		}
		/* The entry the iterator just returned. */
		result = resource_fill(src, (uint16_t)(it.index - 1u), &in);
		if (result < 0) {
			return result;
		}
		result = kres_create(dst, (const char *)info.name, capacity,
				     &out);
		if (result < 0) {
			(void)kres_rclose(&in);
			return result;
		}
		result = copy_bytes(&in, &out);
		if (result == 0) {
			(void)kres_rclose(&out);
		}
		(void)kres_rclose(&in);
		if (result < 0) {
			return result;
		}
	}
	return 0;
}

/**
 * Build a sealed target from source names and payloads, aborting the
 * builder on checked errors. Negative iterator termination is not
 * propagated; a nonnegative short payload read reaches fail with that
 * nonnegative result. These limitations preclude an unconditional
 * completeness guarantee.
 *
 * Implementation walkthrough:
 * 1. Create the temporary sealed builder before enumerating source entries.
 * 2. Copy each named resource; negative iterator termination is not
 * propagated.
 * 3. Read and write live bytes; a nonexact read takes fail with its
 * original result.
 * 4. Finalize the built output, or abort on a checked failure without
 * removing it.
 */
static int seal_copy(kres_container *src, const char *temp)
{
	struct kres_iter it;
	struct kres_info info;
	int result;

	/* Phase 1 — Create the temporary sealed builder before enumerating source entries. */
	result = kres_build_begin(temp);
	if (result < 0) {
		return result;
	}
	result = kres_iter_begin(src, &it);
	if (result < 0) {
		goto fail;
	}
	/* Phase 2 — Copy each named resource; negative iterator termination is not propagated. */
	while (kres_iter_next(&it, &info) > 0) {
		kres_resource in;
		uint32_t at = 0u;

		result = resource_fill(src, (uint16_t)(it.index - 1u), &in);
		if (result < 0) {
			goto fail;
		}
		result = kres_build_add((const char *)info.name);
		if (result < 0) {
			(void)kres_rclose(&in);
			goto fail;
		}
	/* Phase 3 — Read and write live bytes; a nonexact read takes fail with its original result. */
		while (at < in.used_bytes) {
			uint16_t chunk = (uint16_t)(in.used_bytes - at);

			if (chunk > KRES_RECORD_SIZE) {
				chunk = KRES_RECORD_SIZE;
			}
			result = kres_seek(&in, at);
			if (result < 0) {
				(void)kres_rclose(&in);
				goto fail;
			}
			result = kres_read(&in, kres_shared, chunk);
			if (result != (int)chunk) {
				(void)kres_rclose(&in);
				goto fail;
			}
			result = kres_build_write(kres_shared, chunk);
			if (result < 0) {
				(void)kres_rclose(&in);
				goto fail;
			}
			at = (uint32_t)(at + chunk);
		}
		(void)kres_rclose(&in);
	}
	/* Phase 4 — Finalize the built output, or abort on a checked failure without removing it. */
	return kres_build_end();
fail:
	(void)kres_build_abort();
	return result;
}

/**
 * Build a temporary mutable/sealed container before swapping original to
 * recovery and temporary to original. Checked failures attempt
 * unlink/rename cleanup with ignored statuses; provider atomicity and
 * helper error limitations prevent an unconditional recovery guarantee.
 *
 * Implementation walkthrough:
 * 1. Validate policy and construct the bounded temporary path.
 * 2. Build the requested temporary representation before any rename.
 * 3. Prepare the recovery name only after temporary construction succeeds.
 * 4. Rename original to recovery before promoting the temporary.
 * 5. Promote output; attempt recovery rename on refusal and unlink recovery
 * after success.
 */
int kres_compact(const char *path, unsigned int flags)
{
	kres_container src;
	int result;

	/* Phase 1 — Validate policy and construct the bounded temporary path. */
	if (kres_io == (const struct kres_io *)0 || path == (const char *)0 ||
	    (flags & ~(KRES_TIGHT | KRES_SEAL)) != 0u) {
		return -KOS_EINVAL;
	}
	result = make_swap_name(kres_swap_path, KRES_PATH_MAX, path,
				KRES_TEMP_SUFFIX);
	if (result < 0) {
		return result;
	}
	/* Phase 2 — Build the requested temporary representation before any rename. */
	if ((flags & KRES_SEAL) != 0u) {
		result = kres_open(&src, path, KRES_OPEN_READ);
		if (result < 0) {
			return result;
		}
		result = seal_copy(&src, kres_swap_path);
		if (result != 0) {
			(void)kres_close(&src);
			(void)kres_io->unlink(kres_ctx, kres_swap_path);
			return result;
		}
		(void)kres_close(&src);
	} else {
		kres_container dst;
		uint16_t fill;

		result = kres_open(&src, path, KRES_OPEN_READ);
		if (result < 0) {
			return result;
		}
		/* Both catalog areas sized for the live entries, so the
		 * rebuilt container's first flush relocates nothing. */
		fill = kres_catalog_fill(src.resource_count);
		result = kres_create_sized(kres_swap_path,
					   fill != 0u ? fill : 1u);
		if (result < 0) {
			(void)kres_close(&src);
			return result;
		}
		result = kres_open(&dst, kres_swap_path, KRES_OPEN_READ |
						    KRES_OPEN_WRITE);
		if (result < 0) {
			(void)kres_close(&src);
			(void)kres_io->unlink(kres_ctx, kres_swap_path);
			return result;
		}
		result = copy_resources(&src, &dst, flags);
		if (result == 0) {
			result = kres_close(&dst);
		} else {
			(void)kres_close(&dst);
		}
		(void)kres_close(&src);
		if (result < 0) {
			(void)kres_io->unlink(kres_ctx, kres_swap_path);
			return result;
		}
	}
	/* The swap: original to the recovery name, the temp into place,
	 * then the recovery file away. */
	/* Phase 3 — Prepare the recovery name only after temporary construction succeeds. */
	result = make_swap_name(kres_recovery_path, KRES_PATH_MAX, path,
				KRES_RECOVERY_SUFFIX);
	if (result < 0) {
		(void)kres_io->unlink(kres_ctx, kres_swap_path);
		return result;
	}
	/* Phase 4 — Rename original to recovery before promoting the temporary. */
	result = kres_io->rename(kres_ctx, path, kres_recovery_path);
	if (result < 0) {
		(void)kres_io->unlink(kres_ctx, kres_swap_path);
		return result;
	}
	/* Phase 5 — Promote output; attempt recovery rename on refusal and unlink recovery after success. */
	result = kres_io->rename(kres_ctx, kres_swap_path, path);
	if (result < 0) {
		/* The recovery copy still holds the original. */
		(void)kres_io->rename(kres_ctx, kres_recovery_path, path);
		return result;
	}
	return kres_io->unlink(kres_ctx, kres_recovery_path);
}
