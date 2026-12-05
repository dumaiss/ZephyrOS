/**
 * joy.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_JOY_H
#define KOS_SDK_JOY_H

#include "kos/types.h"

/* The latch byte's bits (active low: 0 is pressed). */
#define JOY_UP    0x01u
#define JOY_RIGHT 0x02u
#define JOY_DOWN  0x04u
#define JOY_LEFT  0x08u
#define JOY_FIRE  0x40u
#define JOY_NIBBLE 0x0Fu /* D3:D0: the directions, or a keypad code */
#define JOY_IDLE   0x7Fu /* nothing pressed, or no pad              */

/* The keypad reading: the code in D3:D0 and the second fire in D6. */
#define JOY_KEY_FIRE  0x40u
#define JOY_KEY_0     0x0Au
#define JOY_KEY_1     0x0Du /* also the pad's X     */
#define JOY_KEY_2     0x07u /* also the pad's Y     */
#define JOY_KEY_3     0x0Cu
#define JOY_KEY_4     0x02u
#define JOY_KEY_5     0x03u
#define JOY_KEY_6     0x0Eu
#define JOY_KEY_7     0x05u
#define JOY_KEY_8     0x01u
#define JOY_KEY_9     0x0Bu
#define JOY_KEY_STAR  0x09u /* also the pad's Back  */
#define JOY_KEY_POUND 0x06u /* also the pad's Start */
#define JOY_KEY_NONE  0x0Fu

/**
 * Accept one-digit pad0..9, bind its namespace name, validate JOY type/table
 * range and INFO pad count, then cache port/pad and return owned handle. On
 * any post-bind refusal attempt unbind, ignoring cleanup result. No cache
 * publication before validated INFO.
 */
int joy_open(uint8_t pad);

/**
 * Clear cached port at joy&15 BEFORE unbind and return unbind result. Caller
 * must use the actual joy_open handle; arbitrary aliases can clear another
 * cached slot.
 */
int joy_close(int joy);

/**
 * Use handle low4bits to select cached port; port0 returns JOY_IDLE, else one
 * IN. Caller must use a live joy_open handle; other integers can alias a
 * cached pad. No provider call or presence proof.
 */
uint8_t joy_read(int joy);

/**
 * Reject null raw, otherwise send cached joy_pad[joy&15] to READ and write raw
 * only after nonnegative result. Return0 or negative error. Actual live handle
 * required; masking is not handle validation.
 */
int joy_read_call(int joy, uint8_t *raw);

/**
 * Invert and mask the active-low direction/fire bits into active-high JOY_*
 * flags; keypad encodings can share direction bits.
 */
uint8_t joy_dirs(uint8_t raw);

/**
 * Lookup low nibble in immutable keypad table; return ASCII digit/star/pound
 * or-1 for unmapped codes. Ignores fire and presence.
 */
int joy_key(uint8_t raw);

#endif /* KOS_SDK_JOY_H */
