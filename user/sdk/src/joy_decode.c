/**
 * joy_decode.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos/joy.h"

/**
 * Immutable16-entry nibble-to-ASCII keypad map;0entries mean no key. Decoder
 * borrows table for program lifetime; no mutable ownership.
 */
static const char joy_keys[16] = {
	0, '8', '4', '5', 0, '7', '#', '2',
	0, '*', '0', '9', '3', '1', '6', 0
};

/**
 *  Invert and mask the active-low direction/fire bits into active-high JOY_*
 * flags; keypad encodings can share direction bits.
 * @see user/sdk/include/kos/joy.h for caller contract.
 */
uint8_t joy_dirs(uint8_t raw)
{
	return (uint8_t)(~raw & (JOY_UP | JOY_RIGHT | JOY_DOWN | JOY_LEFT |
				 JOY_FIRE));
}

/**
 *  Lookup low nibble in immutable keypad table; return ASCII digit/star/pound
 * or-1 for unmapped codes.
 * @see user/sdk/include/kos/joy.h for caller contract.
 */
int joy_key(uint8_t raw)
{
	char key = joy_keys[raw & JOY_NIBBLE];

	return key != 0 ? (int)key : -1;
}
