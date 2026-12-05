/**
 * diag.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_DIAG_H
#define KOS_SDK_DIAG_H

#include "kos/types.h"
#include "kos/diag.h"

/**
 * Two-byte recovery snapshot:bank0 and mask01h are returned by Mk2; public
 * legacy max6/mask7F constants do not describe implemented acceptance. Caller
 * owns copy; it is not physical-page free accounting. Native SDCC layout is
 * packed without inserted field padding; multibyte fields are little-endian.
 * Size/offset assertions pin the layout where present. This record owns no
 * allocation.
 */
struct kos_bank_info {
	unsigned char bank; /* Mk2:0,current caller map */
	unsigned char mask; /* Mk2:01h; no physical-page accounting */
};

/**
 * Require readable native request record; copy4bytes to shared low scratch and
 * invoke recovery syscall. Return read byte/write0 or negative errno. Mk2
 * accepts bank0 only, resolving the CURRENT caller map; not arbitrary physical
 * RAM. Caller owns request; no NULL validation in wrapper.
 */
int diag_mem_read(struct kos_diag_mem_read_args *req);
/**
 * Require readable native request record; copy4bytes to shared low scratch and
 * invoke recovery syscall. Return read byte/write0 or negative errno. Mk2
 * accepts bank0 only, resolving the CURRENT caller map; not arbitrary physical
 * RAM. Caller owns request; no NULL validation in wrapper.
 */
int diag_mem_write(struct kos_diag_mem_write_args *req);

/**
 * Require readable native port(/value) request; marshal into shared scratch,
 * then issue recovery I/O. Return byte/0 or negative errno. Ports10h..FFh
 * accepted by nucleus; this range can include sensitive hardware and is not a
 * normal device-ownership API.
 */
int diag_io_in(struct kos_diag_io_in_args *req);
/**
 * Require readable native port(/value) request; marshal into shared scratch,
 * then issue recovery I/O. Return byte/0 or negative errno. Ports10h..FFh
 * accepted by nucleus; this range can include sensitive hardware and is not a
 * normal device-ownership API.
 */
int diag_io_out(struct kos_diag_io_out_args *req);

/**
 * Require writable nonnull two-byte out; query register-only BANK_INFO and
 * copy bank/mask, return2 or negative error. bank is0 and mask01h in the Mk2
 * implementation; header constants6/7F are legacy declared values, not live
 * acceptance limits.
 */
int diag_bank_info(struct kos_bank_info *out);

/**
 * Require writable nonnull13-byte native system-info output. Save caller
 * pointer at scratch+14 beyond returned record0..12, call syscall then copy on
 * success. Return13 or negative errno; SDK does not validate output pointer
 * before direct copy.
 */
int diag_system_info(struct kos_diag_system_info *out);

#endif /* KOS_SDK_DIAG_H */
