/* KonaOS libsnd: the card handle the members share (user/sdk/snd).
 *
 * Its own member, so the PCM player can use a session's card - or find
 * there is none and hold the card itself - without linking the session's
 * PSG engine (snd.c and what it calls).
 */
#include "kos.h"
#include "snd_private.h"

/* The session's exclusive /dev/sound (snd_open), or 0. */
/**
 * Library session exclusive SOUND handle or zero, owned by snd_open/close. PCM may borrow it;
 * stream-only PCM keeps a separate owned handle. Close ignores release status before clearing
 * local identity.
 */
int snd_handle;

/* snd_close's call into an open PCM stream (snd_pcm.c sets it at open). */
/**
 * Session/card-owned optional PCM close function pointer. PCM open installs snd_pcm_close; PCM
 * close clears it before shutdown; session close invokes it before voice/card release. Static
 * process state is serialized, not an external owned callback.
 */
void (*snd_pcm_closer)(void);
