/**
 * key_get.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos/key.h"

/**
 *  Loop key_poll with idle_input until a key appears, then reset fast pacing.
 * @see user/sdk/include/kos/key.h for caller contract.
 */
key_code_t key_get(void)
{
	key_code_t key;

	while ((key = key_poll()) == KEY_NONE) {
		idle_input();
	}
	idle_input_ready();
	return key;
}
