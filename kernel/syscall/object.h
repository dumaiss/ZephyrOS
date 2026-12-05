/*
 * KonaOS object/namespace syscall dispatcher interface (kernel-private).
 *
 * The stable numbers and packed argument blocks are the public native ABI
 * (abi/kos/object.h); this header is the private seam between the syscall
 * dispatcher (kernel/syscall.c) and the object and namespace bodies
 * (kernel/syscall/object.c).
 */

#ifndef KONAOS_KERNEL_SYSCALL_OBJECT_H
#define KONAOS_KERNEL_SYSCALL_OBJECT_H

#include "kos/types.h"

/**
 * Route six object/namespace numbers to one validating body with unchanged
 * raw block address. Unknown number publishes ENOSYS. The body owns argument
 * checks and cleanup; dispatcher itself acquires no resource or mapping.
 */
void kos_object_dispatch(uint8_t number, uint16_t block);

/**
 * Copy 1..127 non-NUL bytes from validated caller buffer to out, append NUL.
 * out must hold length+1 stable system bytes and survive bank-copy
 * operations. Return zero, -KOS_EINVAL for length/range/embedded NUL or
 * -KOS_EFAULT if copy helper reports failure; partial output may remain on
 * refusal. Shared staging forbids reentry.
 */
int kos_object_copy_path(uint16_t addr, uint16_t length, char *out);

/**
 * With VFS path workspace already held, copy caller path to VFS_WS_IN_A then
 * normalize against current pid CWD into VFS_WS_NORM_A. Return
 * copy/normalizer status unchanged; output is borrowed workspace storage
 * valid only within its held lifetime. No handle allocation.
 */
int object_normalize_path(uint16_t addr, uint16_t length);

#endif /* KONAOS_KERNEL_SYSCALL_OBJECT_H */
