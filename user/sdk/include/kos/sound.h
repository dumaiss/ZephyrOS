/**
 * sound.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_SOUND_H
#define KOS_SDK_SOUND_H

#include "kos/types.h"
#include "kos/errno.h"
#include "kos/ksound.h"

/**
 * Bind SOUND with optional exclusive flag, validate type and return owned
 * handle. Wrong type attempts unbind ignoring result then EINVAL. Exclusive
 * release/reset policy belongs to driver; no direct port access before hold.
 */
int sound_open(unsigned char exclusive);

/**
 * Unbind narrowed handle and return result; exclusive driver release attempts
 * reset. Does not independently verify silence/hardware completion.
 */
int sound_close(int handle);

/**
 * Reject null info; send descriptor-free INFO, copy full packed payload only
 * on nonnegative reply, return0 or negative result. Caller owns writable info
 * record.
 */
int sound_info(int handle, struct ksound_info *info);

/**
 * Require readable count write-pairs (NULL accepted when count0); split into
 * descriptors<=4096bytes. Count whole requested chunks after nonnegative call.
 * On failure return earlier pair count when nonzero, else negative status;
 * failed chunk may already have hardware effects from late recopy failure. No
 * retry or rollback; source stable across validation/output.
 */
int sound_write(int handle, const struct ksound_write *writes,
		unsigned int count);

/**
 * Send descriptor-free SOUND RESET and return provider result. Card reset
 * effects are provider/hardware behavior, no additional local state.
 */
int sound_reset(int handle);

/**
 * Direct OUT of value to supplied port; caller owns exclusive sound handle and
 * uses INFO-reported port. No validation, delay, mapping or interrupt masking.
 */
void sound_out(unsigned char port, unsigned char value);

#endif /* KOS_SDK_SOUND_H */
