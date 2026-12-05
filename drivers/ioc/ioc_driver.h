/*
 * Internal interface of the IOC driver implementation (drivers/ioc/). ioc.c
 * owns the command state, framing, CRC, and validation; ioc_io.asm owns all
 * SIO1/B port I/O and the timing-critical streaming loops; ioc_boot.c owns the
 * boot segment's one-time lane programming and ioc_proto.c the resident-driver
 * protocol dispatch. Not a kernel ABI.
 */

#ifndef KONAOS_DRIVERS_IOC_DRIVER_H
#define KONAOS_DRIVERS_IOC_DRIVER_H

#include "ioc.h"
#include "driver.h"
#include "kos/types.h"

/**
 * Program command SIO1/B reset/registers and bulk SIO1/A setup once under
 * masked boot-domain entry. Leave command RX disabled, bulk RX enabled without
 * Hunt, IRQ/WAIT off and TX idle. Optional measurement programs owned CTC1. No
 * result/boot API; hot LINK_SYNC handles runtime recovery without
 * reprogramming whole channel.
 */
void ioc_hw_init(void);

/**
 * Bounded LINK_SYNC recovery for singleton ioc_state. Reset both lane sync
 * flags, admission and recover before each attempt, then inner exchange;
 * accept only expected successful sync reply. Return KIOC_OK or ETIMEDOUT and
 * leave recover set on exhaustion. Shared request/reply are local; no IRQ
 * claim or channel-reset initialization.
 */
int ioc_link_bringup(void);

/**
 * One command request as the exchange reads it: the header fields and where
 * its DATA already is (the IPC frame's payload), so the DATA is copied once,
 * into the wire packet.
 */
struct ioc_request {
	uint8_t type;
	uint8_t status;
	uint8_t length;
	const uint8_t *data;
};

/**
 * Validate state/request/reply pointers, payload length and busy before
 * bounded whole-link recovery when recover set, then call inner exchange.
 * Return KIOC_* transport status; reply controller status is separate. Shared
 * exchange/state require serialized use; malformed input causes no I/O.
 */
int ioc_command(void *state, const struct ioc_request *request,
		struct kioc_frame *reply);
/**
 * Require nonnull state/dst,1..KIOC_RUN_MAX exact admitted MCU-to-Z80 length
 * and idle busy guard. Receive run before validating each packet binding, then
 * clear busy/phase. Return KIOC_OK or EINVAL/EBUSY/ETIMEDOUT/EIO/EBADFRAME;
 * failures may already fill destination and mark recover. Caller owns full
 * writable range; no atomic-output guarantee.
 */
int ioc_bulk_read(void *state, void *dst, uint16_t length);
/**
 * Return admitted length only for MCU-to-Z80 phase, otherwise 0. state must be
 * nonnull; no null validation or state mutation.
 */
uint16_t ioc_admitted_read(void *state);
/**
 * Require nonnull state/src,1..512 exact admitted Z80-to-MCU length and not
 * busy. Build READY-bound header before masked stream, clear busy/phase
 * afterward. Failure marks recovery; success returns KIOC_OK and sets
 * DONE_REQUIRED, not persistent-storage acknowledgment. Only matching
 * XFER_STATUS DONE establishes completion.
 */
int ioc_bulk_write(void *state, const void *src, uint16_t length);
/**
 * Sample semantic HID pending bit only for nonnull nonbusy state; otherwise 0.
 * No raw status details escape transport and no input is consumed.
 */
uint16_t ioc_status(void *state);

/**
 * Run one-time command/bulk lane programming under masked boot-domain
 * mapping/common stack. Optional KOS_IOC_PHASES also starts owned CTC1
 * reference; no bootstrap API call or return status.
 */
void ioc_boot_entry(void);

/**
 * Route visible IOC frame to command/reply/bulk/status/readiness/combined
 * read; default invokes RT lifecycle decoder, which refuses unsupported op.
 * Return helper status/count unchanged; transport and controller statuses
 * remain distinct. Caller owns descriptor/frame lifetime.
 */
int16_t ioc_driver_dispatch(struct kos_ipc_frame *frame);
/**
 * Borrow API and initialize stage/optional phase addresses, then attempt
 * bounded LINK_SYNC. Return 0 even when link unavailable; readiness snapshot
 * reflects init probe, not every subsequent recovery. Required malformed
 * dependencies are handled by clients/packer, no IRQ claim.
 */
uint8_t ioc_driver_init(const struct driver_boot *boot);

/**
 * Permanent transport singleton: busy serializes foreground, rx/bulk sync and
 * recover track lane trust, phase owns READY/DONE admission. Assembly offsets
 * are pinned below; no public wire layout.
 */
extern struct ioc_state ioc_state;

#if KOS_IOC_PHASES
/*
 * Read-path phase instrument (drivers/include/ioc_phases.h): the IOC driver's
 * own table and its address, which is published in the KIOC_OP_COMMAND reply's
 * payload[5..6] so the IOC-FAT driver can follow it. The bulk receive's three
 * stamps are inline assembly in ioc_io.asm, and their validity bits are set by
 * ioc.c once a transfer has validated. Nothing here exists outside a
 * measurement build.
 */
#include "kos/protocol.h"
/**
 * Optional IOC-owned read-path stamp table published by address to peer
 * driver; next command/read overwrites it, valid mask controls elapsed
 * entries.
 */
extern struct kfile_phases ioc_phases;
#endif

#endif /* KONAOS_DRIVERS_IOC_DRIVER_H */
