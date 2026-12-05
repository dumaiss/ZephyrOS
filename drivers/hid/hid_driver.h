/*
 * Internal interface of the HID driver implementation (drivers/hid/). hid.c
 * owns the local ring, the fetch-on-doorbell engine, the stuck-doorbell
 * penalty and the resident-driver protocol dispatch (abi/kos/protocol.h). The
 * engine discovers the IOC driver through the bootstrap interface only --
 * never an imported symbol and never a registry lookup by name -- and declares
 * that dependency in its image metadata. The whole driver is hot (no boot
 * segment): its bring-up is dependency discovery, which needs the bootstrap
 * interface. The mouse endpoint (class KOS_CLASS_MOUSE) forwards the
 * controller's report and keeps its own penalty and backoff, apart from the
 * keyboard's. Not a kernel ABI.
 */

#ifndef KONAOS_DRIVERS_HID_DRIVER_H
#define KONAOS_DRIVERS_HID_DRIVER_H

#include "driver.h"
#include "ioc.h"
#include "kos/types.h"

/*
 * Local translated-input ring: power-of-two size so the wraparound is a mask,
 * matching the proven MCU-side queue discipline.
 */
#define KHID_RING_SIZE 16u

/*
 * The stuck-doorbell guard: after a fetch that produced no data, the semantic
 * doorbell is ignored for KHID_STUCK_PENALTY console calls, and the next
 * consecutive failure doubles it, up to KHID_STUCK_PENALTY_MAX. A glitch (a
 * live controller's empty reply) costs about 0.4 s at the paced input wait's
 * 10 polls a second; a dead controller, whose fetch runs to the full reply
 * timeout (about 2.6 s), backs off to one attempt per 128 calls.
 */
#define KHID_STUCK_PENALTY     4u
#define KHID_STUCK_PENALTY_MAX 128u

/*
 * Bounded READ_TEXT staging: the driver I/O block the drained bytes are copied
 * out from (DRIVER_IO, the one fast copy range).
 */
#define KHID_READ_BATCH 24u

/*
 * Manifest dependency order (drivers/hid/hid.json): position 0 is the IOC
 * transport the host resolved and wired.
 */
#define HID_DEP_IOC 0u

/**
 * Driver-private ring/backoff record; head/tail masked by ring size, count
 * tracks committed translated bytes. Staging address initialized at init;
 * layout is internal and mutable, not a wire ABI.
 */
struct khid_state {
	uint8_t ioc_handle; /* the IOC endpoint, 0 = absent/unready  */
	uint8_t head;       /* ring produce index                    */
	uint8_t tail;       /* ring consume index                    */
	uint8_t count;      /* bytes currently buffered              */
	uint8_t penalty;    /* stuck-doorbell countdown              */
	uint8_t backoff;    /* the next penalty, 0 = the first       */
	uint8_t mouse_penalty; /* mouse reads left without a command */
	uint8_t mouse_backoff; /* the next mouse penalty, 0 = first  */
	uint8_t ring[KHID_RING_SIZE];
	uint8_t read_buffer[KHID_READ_BATCH];
	uint16_t read_buffer_address;
};

/**
 * Drain up to max_len bytes into borrowed dst, fetching once when ring empty.
 * NULL state returns ENODEV; NULL dst or zero max_len EINVAL. Return copied
 * count, possibly 0; ring bytes are consumed, no encoding conversion or
 * allocation.
 */
int hid_read_text(void *state, uint8_t *dst, uint16_t max_len);
/**
 * Fetch on semantic doorbell and return 1 if buffered else 0; NULL state
 * ENODEV. Poll may perform bounded IOC I/O/update ring/backoff but consumes no
 * ring byte. Stored handle 0 prevents further attempts.
 */
int hid_poll(void *state);
/**
 * Fetch if empty then consume one translated byte. Return 0..255, ENODEV for
 * NULL state, or EAGAIN if empty. Stored handle 0 blocks retries; no
 * allocation or encoding conversion.
 */
int hid_getc(void *state);

/**
 * Serve READ_TEXT/POLL/GETC/READY on nonnull visible frame; return respective
 * count/byte/readiness or EINVAL unknown op. READY tests stored nonzero IOC
 * dependency, not a fresh link probe; transport failure is empty input through
 * fetch policy.
 */
int16_t hid_driver_dispatch(struct kos_ipc_frame *frame);
/**
 * Serve KMOUSE_OP_READ through hid_mouse_read, otherwise EINVAL. Borrowed
 * frame payload receives report; no descriptor or retained caller pointer.
 */
int16_t hid_mouse_dispatch(struct kos_ipc_frame *frame);
/**
 * Borrow API, copy required dependency and clear ring/backoff/staging state.
 * Missing dependency returns 1. Failed READY probe permanently clears stored
 * handle but returns 0; later keyboard/mouse operations do not reacquire it.
 * No IRQ/allocation; init readiness is distinct from live link recovery.
 */
uint8_t hid_driver_init(const struct driver_boot *boot);

/**
 * Singleton keyboard/mouse state owned by serialized HID dispatch; ring
 * indices/count bound buffered bytes, keyboard/mouse penalties independent.
 * Lifetime is permanent driver image.
 */
extern struct khid_state hid_state;

#endif /* KONAOS_DRIVERS_HID_DRIVER_H */
