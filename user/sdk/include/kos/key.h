/**
 * key.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_KEY_H
#define KOS_SDK_KEY_H

#include "kos/types.h"

typedef uint16_t key_code_t;

/**
 * Stable uint16 key-code vocabulary:ordinary bytes1..255 and extended
 * navigation/function codes, KEY_NONE0. Decoder owns staged key state; enum
 * constants own no storage.
 */
enum {
	KEY_NONE   = 0x0000,

	KEY_ESC    = 0x001B,

	KEY_UP     = 0x0101,
	KEY_DOWN   = 0x0102,
	KEY_LEFT   = 0x0103,
	KEY_RIGHT  = 0x0104,

	KEY_HOME   = 0x0110,
	KEY_END    = 0x0111,
	KEY_PGUP   = 0x0112,
	KEY_PGDN   = 0x0113,
	KEY_INSERT = 0x0114,
	KEY_DELETE = 0x0115,

	KEY_F1     = 0x0121,
	KEY_F2     = 0x0122,
	KEY_F3     = 0x0123,
	KEY_F4     = 0x0124,
	KEY_F5     = 0x0125,
	KEY_F6     = 0x0126,
	KEY_F7     = 0x0127,
	KEY_F8     = 0x0128,
	KEY_F9     = 0x0129,
	KEY_F10    = 0x012A,
	KEY_F11    = 0x012B,
	KEY_F12    = 0x012C
};

/**
 * Drive shared decoder and return1 if key staged,0 if no complete key, or
 * negative console error. Consumes input into parser/ready storage but leaves
 * staged key unconsumed.
 */
int key_pending(void);

/**
 * Drive shared decoder, return and consume ready key; map no-input and ALL
 * input errors to KEY_NONE. Partial CSI/SS3 state can survive those returns.
 */
key_code_t key_poll(void);

/**
 * Loop key_poll with idle_input until a key appears, then reset fast pacing.
 * Since poll suppresses errors, persistent input failure can wait
 * indefinitely; no negative error result is exposed.
 */
key_code_t key_get(void);

/**
 * Reset only local parser, sequence/replay lengths and ready key; retained
 * array bytes are outside lengths. Does not drain controller/console input.
 */
void key_reset(void);

#endif /* KOS_SDK_KEY_H */
