/* libsnd: the foreground service for every source (its own member, so a
 * ZTR-only program can call snd_ztr_service and link no ZVG code). */

#include "kos.h"
#include "kos/snd.h"
#include "snd_private.h"

/**
 * @brief Attempt one ZVG refill while prepared/playing/underrun, discard that result, then
 * return snd_ztr_service's result. Foreground only: borrowed reader callbacks may perform
 * filesystem I/O; ZVG errors remain in status.
 */
int snd_service(void)
{
	/* The ZVG arm: one bounded chunk per call. */
	if (snd_zvg_state == SND_ZVG_PREPARED ||
	    snd_zvg_state == SND_ZVG_PLAYING ||
	    snd_zvg_state == SND_ZVG_UNDERRUN) {
		(void)snd_zvg_refill();
	}
	return snd_ztr_service();
}
