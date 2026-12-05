/**
 * mouse.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_MOUSE_H
#define KOS_SDK_MOUSE_H

#include "kos/types.h"
#include "kos/errno.h"

/* `flags`: a second HID interface is mounted, and its reports decode as
 * the mouse.  0 means no mouse. */
#define MOUSE_MOUNTED 0x01u
#define MOUSE_PRESENT 0x02u

/* `buttons` and `pressed`. */
#define MOUSE_LEFT    0x01u
#define MOUSE_RIGHT   0x02u
#define MOUSE_MIDDLE  0x04u

/**
 * Nine-byte packed controller report:flags/buttons/pressed then
 * signed16dx/dy/wheel. Reading consumes controller deltas/edges; caller owns
 * reply copy, high-level tracker is separate state. Native SDCC layout is
 * packed without inserted field padding; multibyte fields are little-endian.
 * Size/offset assertions pin the layout where present. This record owns no
 * allocation.
 */
struct mouse_report {
	uint8_t flags;
	uint8_t buttons;
	uint8_t pressed;
	int16_t dx;
	int16_t dy;
	int16_t wheel;
};

/**
 * Caller-owned mutable mouse tracker borrowing a live handle. x/y remain in
 * positive width/height bounds after valid init/track, pressed accumulates
 * until caller clears, wheel signed total can overflow. Record/handle outlive
 * tracking; no close is performed by helpers.
 */
struct mouse {
	int handle;
	int x;
	int y;
	int width;
	int height;
	int wheel;
	uint8_t buttons;
	uint8_t pressed;
	uint8_t present;
};

/**
 * Bind /dev/input/mouse, validate MOUSE type and return owned
 * handle. Wrong type attempts unbind ignoring result and returns EINVAL;
 * caller releases live handle. No tracker allocation or direct hardware
 * ownership.
 */
int mouse_open(void);

/**
 * Require nonnull writable nine-byte report; issue descriptor-free MOUSE READ
 * and copy payload only on nonnegative result. Return0 or negative error;
 * controller motion/edges are consumed by reading. Zero report can represent
 * absent/unavailable/backoff state, not proof of successful hardware exchange.
 */
int mouse_read(int handle, struct mouse_report *r);

/**
 * Require nonnull mutable tracker and width/height>=1. Store borrowed
 * handle/dimensions, center coordinates, clear wheel/buttons/pressed/present.
 * Does not validate/bind/close handle; caller keeps it alive and clears
 * accumulated pressed when consumed.
 */
void mouse_init(struct mouse *m, int handle, int width, int height);

/**
 * Require valid initialized mutable tracker and live borrowed handle. Read
 * report; on error leave tracker unchanged. Clamp motion, accumulate wheel and
 * pressed, replace buttons/presence and return1 if changed else0. Signed wheel
 * total can overflow; caller bounds accumulation, state is not reentrant.
 */
int mouse_track(struct mouse *m);

/* The pointer: an arrow sprite over the text console (KVIDEO_OP_POINTER),
 * its hot spot at a pixel of the 510 x 208 text area.  It stays at its
 * screen pixel when the console scrolls and stays visible while the
 * console draws; a display reset (the console reset before each start of
 * the boot program, the end of an exclusive hold on `/dev/video`) hides
 * it.  A program hides it before it exits. */
#define POINTER_WIDTH  510
#define POINTER_HEIGHT 208

/**
 * Bind /dev/video, validate VIDEO type and return owned
 * handle. Wrong type attempts unbind ignoring result and returns EINVAL;
 * caller releases live handle. No tracker allocation or direct hardware
 * ownership.
 */
int pointer_open(void);

/**
 * Require x in0..509,y in0..207 and a live VIDEO handle. Negative x/y returns
 * EINVAL locally; nonnegative y narrows to uint8 before provider validation,
 * so values>=256 can wrap into an accepted coordinate. Return provider status
 * (including EBUSY during exclusive hold). Caller hides pointer before exit.
 */
int pointer_move(int video, int x, int y);

/**
 * Send x=FFFFh sentinel to VIDEO POINTER; return provider result, EBUSY while
 * exclusive hold prevents update. Does not close handle.
 */
int pointer_hide(int video);

#endif /* KOS_SDK_MOUSE_H */
