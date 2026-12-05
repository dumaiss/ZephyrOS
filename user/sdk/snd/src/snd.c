/* libsnd owns one exclusive SOUND session. Open queries card ports/capabilities;
 * get_info can query the provider again, DIRECT emits ports and BATCH calls sound_write.
 * Foreground setup and resident tick state are serialized by the application.
 * Close attempts silence and release; ignored provider failures are not cleanup proof. */

#include "kos.h"

#include "kos/sound.h"
#include "snd_private.h"

#define SND_A440_CLOCK_HZ 3579545ul

/**
 * Session-owned output selector: zero direct, one provider batch. Setter requires open session
 * but does not drain existing batch; tick/output consume it. Not an independently synchronized
 * producer flag.
 */
uint8_t snd_output_mode;
/**
 * Library-owned unsigned manual tick rate, initialized to50 at open only if zero; set_rate
 * writes even without open and also writes active_rate. Stop of a source restores this value.
 */
uint16_t snd_manual_rate;
/**
 * Borrowed readable96-entry divisor pointer; nonnull replacement requires no open session, NULL
 * replacement is allowed while open. Caller keeps selected table resident/valid for compilation;
 * contents are not copied or validated.
 */
const uint16_t *snd_custom_table;
/**
 * Shared session16-bit claim mask: ZVG claims its whole chip, ZTR channels referenced by orders.
 * Open checks overlap, not universal stream-format exclusion or all manual active voices. Caller
 * serializes changes and keeps one stream format active.
 */
uint16_t snd_reserved_voices;
/**
 * Stored effective rate exposed by tick_rate and info; source open sets its rate, set_rate also
 * overwrites it, source stop restores manual. No clock hardware is programmed by this variable.
 */
uint16_t snd_active_rate;
/**
 * Assembly tick-owned16-bit catch-up-excess counter; wrapping addition, not missed-time replay.
 * snd_get_info does not expose it; ZTR status copies shared value.
 */
unsigned int snd_overruns;

/**
 * @brief Acquire the exclusive SOUND handle, validate direct PSG capabilities and clock, then
 * initialize descriptors and the muted shadow. EBUSY refuses a live session; bind errors
 * propagate, info failure becomes EIO, type mismatch EINVAL and unsupported card/clock ENOTSUP.
 * Refusal attempts snd_close after acquisition; release errors are ignored. The custom note
 * table remains borrowed.
 * Implementation walkthrough:
 * 1. Refuse a duplicate session before acquisition.
 * 2. Acquire and publish handle for shared cleanup.
 * 3. Validate card and clock before engine state.
 * 4. Initialize ports/descriptors and publish rates only after admission.
 */
int snd_open(void)
{
	struct ksound_info info;
	unsigned char type = 0u;
	int handle;

	/* Phase 1: Refuse a duplicate session before acquisition. */
	if (snd_handle != 0) {
		return -KOS_EBUSY;
	}
	/* Phase 2: Acquire and publish handle for shared cleanup. */
	handle = bind("/dev/sound", KOS_BIND_EXCLUSIVE, &type);
	if (handle < 0) {
		return handle;
	}
	snd_handle = handle;
	if (type != KOS_TYPE_SOUND) {
		snd_close();
		return -KOS_EINVAL;
	}
	if (sound_info(snd_handle, &info) < 0) {
		snd_close();
		return -KOS_EIO;
	}
	/* Phase 3: Validate card and clock before engine state. */
	if (info.version != KSOUND_INFO_VERSION ||
	    info.psg_count < SND_CHIP_COUNT ||
	    (info.flags & KSOUND_CAP_DIRECT_IO) == 0u) {
		snd_close();
		return -KOS_ENOTSUP;
	}
	if (info.psg_clock_hz != SND_A440_CLOCK_HZ &&
	    snd_custom_table == (const uint16_t *)0) {
		snd_close();
		return -KOS_ENOTSUP;
	}
	/* The ports and the clock reach the assembly through the mirrored
	 * bytes from here on. */
	/* Phase 4: Initialize ports/descriptors and publish rates only after admission. */
	snd_load_ports(&info);
	snd_voice_init();
	snd_shadow_invalidate();
	snd_output_mode = SND_OUTPUT_DIRECT;
	snd_reserved_voices = 0u;
	if (snd_manual_rate == 0u) {
		snd_manual_rate = 50u;
	}
	snd_active_rate = snd_manual_rate;
	return 0;
}

/**
 * @brief Close an attached PCM stream, clear all manual voices, consume pending silences and
 * flush before attempting card release. A zero handle is a no-op. sound_close failure is ignored
 * and the local handle is cleared; ZTR/ZVG state is not comprehensively reset here.
 * Implementation walkthrough:
 * 1. Gate no-session close and attached PCM cleanup.
 * 2. Publish per-voice silences before output.
 * 3. Consume silence, flush and attempt release; local handle clears despite release failure.
 */
void snd_close(void)
{
	unsigned char i;

	/* Phase 1: Gate no-session close and attached PCM cleanup. */
	if (snd_handle == 0) {
		return;
	}
	if (snd_pcm_closer != (void (*)(void))0) {
		snd_pcm_closer();
		snd_pcm_closer = (void (*)(void))0;
	}
	/* Silence every voice before the release (the release resets the
	 * card whatever was left, but the silence is the library's own
	 * contract). */
	/* Phase 2: Publish per-voice silences before output. */
	for (i = 0u; i < SND_VOICE_COUNT; ++i) {
		snd_voice_clear(i);
	}
	/* Close has no later application tick: consume the pending per-voice
	 * silences through the same shadowed write-through path here. */
	/* Phase 3: Consume silence, flush and attempt release; local handle clears despite release failure. */
	snd_engine(0u);
	/* A lingering ZVG's state and reservation die with the session
	 * (the card reset mutes it). */
	snd_output_flush();
	(void)sound_close(snd_handle);
	snd_handle = 0;
}

/**
 * @brief Copy card information and current library rates/output mode into nonnull out. EINVAL
 * rejects no session or null output; sound_info failure becomes EIO before output fields are
 * written. This call performs provider IPC.
 */
int snd_get_info(struct snd_info *out)
{
	struct ksound_info card;
	unsigned char i;

	if (snd_handle == 0 || out == (struct snd_info *)0) {
		return -KOS_EINVAL;
	}
	if (sound_info(snd_handle, &card) < 0) {
		return -KOS_EIO;
	}
	out->version = 1u;
	out->psg_count = card.psg_count;
	out->caps = card.flags;
	out->output_mode = snd_output_mode;
	out->tick_rate = snd_active_rate;
	out->manual_rate = snd_manual_rate;
	for (i = 0u; i < SND_CHIP_COUNT; ++i) {
		out->psg_ports[i] = card.psg_ports[i];
	}
	out->dac_port = card.dac_port;
	out->psg_clock_hz = card.psg_clock_hz;
	return 0;
}

/**
 * @brief Select DIRECT or BATCH output for an open session. ENODEV rejects no handle, EINVAL
 * rejects other modes; existing queued output is not explicitly flushed by this setter.
 */
int snd_set_output(uint8_t mode)
{
	if (snd_handle == 0) {
		return -KOS_ENODEV;
	}
	if (mode != SND_OUTPUT_DIRECT && mode != SND_OUTPUT_BATCH) {
		return -KOS_EINVAL;
	}
	snd_output_mode = mode;
	return 0;
}

/**
 * @brief Set both manual and active rates to ticks_per_sec in 1..180, without requiring an open
 * session. EINVAL preserves rates for an invalid value; this also overwrites active rate while a
 * song is open.
 */
int snd_set_rate(uint16_t ticks_per_sec)
{
	if (ticks_per_sec == 0u || ticks_per_sec > SND_MAX_TICK_RATE) {
		return -KOS_EINVAL;
	}
	snd_manual_rate = ticks_per_sec;
	snd_active_rate = ticks_per_sec;
	return 0;
}

/**
 * @brief Return the stored effective rate without requiring a session; zero is possible before
 * rate initialization.
 */
uint16_t snd_tick_rate(void)
{
	return snd_active_rate;
}

/**
 * @brief Write the rounded timer count period for the stored nonzero rate to counts. Null output
 * or zero rate returns EINVAL. Intermediate products narrow to uint16 before division; this is
 * arithmetic guidance, not a measured scheduling deadline.
 */
int snd_timer_period(uint32_t *counts)
{
	uint32_t rate;

	if (counts == (uint32_t *)0) {
		return -KOS_EINVAL;
	}
	rate = snd_tick_rate();
	if (rate == 0u) {
		return -KOS_EINVAL;
	}
	/* round(39,062.5 / rate): (390625 + 5*rate) / (10*rate), kept in
	 * 32-bit arithmetic without a long multiply. */
	{
		uint32_t dividend = 390625ul +
			(uint32_t)(uint16_t)(rate * 5u);
		uint32_t divisor = (uint32_t)(uint16_t)(rate * 10u);

		*counts = dividend / divisor;
	}
	return 0;
}

/**
 * @brief Borrow a readable 96-entry divisor table until replaced; NULL selects the built-in
 * table even during an open session. A nonnull replacement while open returns EBUSY. Values are
 * not validated or copied.
 */
int snd_set_note_table(const uint16_t *divisors)
{
	if (divisors != (const uint16_t *)0 && snd_handle != 0) {
		/* The table is checked at open; a running session keeps the
		 * clock it opened with. */
		return -KOS_EBUSY;
	}
	snd_custom_table = divisors;
	return 0;
}
