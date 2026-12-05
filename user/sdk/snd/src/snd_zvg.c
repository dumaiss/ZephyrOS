/* KonaOS libsnd: the ZVG pre-rendered stream (user/sdk/snd).
 *
 * The C half of the ZVG path: open/validate, the foreground prefetch
 * (snd_zvg_prepare and the ZVG arm of snd_service) and the control and
 * status calls.  The tick half is snd_zvg_dec.asm: one wait tick, then
 * complete commands from the ring up to the next wait or the end, the
 * bytes to the chosen PSG.  No C runs on the tick.
 *
 * The format is ZVGC v1/v2 (docs/snd-sdk.md 4.5): a 16-byte header,
 * then END, WRITE b, WAIT16 n, short waits 40h-7Fh and write runs
 * 80h-8Fh.  The bytes are one SN76489's; `chip` (0-3) selects the PSG
 * and reserves its four voices.
 */

#include "kos.h"

#include "snd_private.h"

#define ZVG_HEADER_BYTES    16u
#define ZVG_VERSION_V1      1u
#define ZVG_VERSION_V2      2u

/* snd_service reads at most this many bytes per call. */
/* snd_service lives in its own archive member; ZTR-only clients can omit it. */
#define ZVG_SERVICE_CHUNK   64u

/**
 * Module-private borrowed-reader header scratch, overwritten by open before all checks finish.
 * It is not a live hardware mapping or externally owned record; open refusal need not restore
 * its bytes.
 */
static uint8_t header[ZVG_HEADER_BYTES];

/* The ring is 256-byte aligned inside its area: the decoder forms a
 * command byte's address as page:index and steps with an 8-bit
 * increment, which wraps at the ring's end for free. */
/**
 * Library-owned aligned256-byte producer/consumer ring with one empty slot. Foreground tail
 * publishes after bytes complete; decoder head advances only after complete command/output
 * accounting. Byte stores are atomic, shared multi-byte counters are not.
 */
static uint8_t snd_zvg_ring_area[2u * SND_ZVG_RING];
/**
 * Library-owned aligned256-byte producer/consumer ring with one empty slot. Foreground tail
 * publishes after bytes complete; decoder head advances only after complete command/output
 * accounting. Byte stores are atomic, shared multi-byte counters are not.
 */
uint8_t snd_zvg_ring_page;
#define ZVG_RING ((uint8_t *)((uint16_t)snd_zvg_ring_page << 8))
/**
 * Library-owned aligned256-byte producer/consumer ring with one empty slot. Foreground tail
 * publishes after bytes complete; decoder head advances only after complete command/output
 * accounting. Byte stores are atomic, shared multi-byte counters are not.
 */
volatile uint8_t snd_zvg_head;
/**
 * Library-owned aligned256-byte producer/consumer ring with one empty slot. Foreground tail
 * publishes after bytes complete; decoder head advances only after complete command/output
 * accounting. Byte stores are atomic, shared multi-byte counters are not.
 */
volatile uint8_t snd_zvg_tail;
/**
 * ZVG singleton control: selected chip/reservation, lifecycle, copied header rate and decoder
 * wait. Reader open publishes PREPARED before explicit prefetch/play; tick modifies state/wait
 * and does not fetch sources.
 */
uint8_t snd_zvg_chip;
/**
 * ZVG singleton control: selected chip/reservation, lifecycle, copied header rate and decoder
 * wait. Reader open publishes PREPARED before explicit prefetch/play; tick modifies state/wait
 * and does not fetch sources.
 */
uint8_t snd_zvg_state;
/**
 * ZVG singleton control: selected chip/reservation, lifecycle, copied header rate and decoder
 * wait. Reader open publishes PREPARED before explicit prefetch/play; tick modifies state/wait
 * and does not fetch sources.
 */
uint16_t snd_zvg_rate;
/**
 * ZVG singleton control: selected chip/reservation, lifecycle, copied header rate and decoder
 * wait. Reader open publishes PREPARED before explicit prefetch/play; tick modifies state/wait
 * and does not fetch sources.
 */
uint16_t snd_zvg_wait;
/**
 * Foreground producer file state and borrowed reader copy; cursor starts16, remaining is
 * declared stream bytes, EOF marks exhausted production. Negative reads latch error; zero before
 * captured source extent can retry indefinitely. Caller keeps context/resources valid until
 * stop/close.
 */
uint32_t snd_zvg_remaining;
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
uint32_t snd_zvg_consumed;
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
uint32_t snd_zvg_ticks;
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
uint32_t snd_zvg_writes;
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
uint16_t snd_zvg_underruns;
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
int snd_zvg_last_error;
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
uint32_t snd_zvg_error_offset;
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
uint8_t snd_zvg_error_op;
/**
 * Foreground producer file state and borrowed reader copy; cursor starts16, remaining is
 * declared stream bytes, EOF marks exhausted production. Negative reads latch error; zero before
 * captured source extent can retry indefinitely. Caller keeps context/resources valid until
 * stop/close.
 */
uint32_t snd_zvg_cursor;
/**
 * Foreground producer file state and borrowed reader copy; cursor starts16, remaining is
 * declared stream bytes, EOF marks exhausted production. Negative reads latch error; zero before
 * captured source extent can retry indefinitely. Caller keeps context/resources valid until
 * stop/close.
 */
uint8_t snd_zvg_eof;
/**
 * Foreground producer file state and borrowed reader copy; cursor starts16, remaining is
 * declared stream bytes, EOF marks exhausted production. Negative reads latch error; zero before
 * captured source extent can retry indefinitely. Caller keeps context/resources valid until
 * stop/close.
 */
kos_reader_t snd_zvg_reader;

/**
 * @brief Read four little-endian header bytes; the caller provides readable extent.
 */
static uint32_t get_le32(const uint8_t *data)
{
	return (uint32_t)data[0] |
	       ((uint32_t)data[1] << 8) |
	       ((uint32_t)data[2] << 16) |
	       ((uint32_t)data[3] << 24);
}

/**
 * @brief Clear ring indices, progress/error fields and borrowed reader, setting next cursor
 * after the header. Does not reset rate, remaining length, chip or state; caller owns their
 * lifecycle.
 */
static void zvg_reset_state(void)
{
	snd_zvg_head = 0u;
	snd_zvg_tail = 0u;
	snd_zvg_wait = 0u;
	snd_zvg_consumed = 0u;
	snd_zvg_ticks = 0u;
	snd_zvg_writes = 0u;
	snd_zvg_underruns = 0u;
	snd_zvg_last_error = 0;
	snd_zvg_error_offset = 0u;
	snd_zvg_error_op = 0u;
	snd_zvg_cursor = ZVG_HEADER_BYTES;
	snd_zvg_reader.context = (void *)0;
	snd_zvg_reader.read_at = (kos_read_at_fn)0;
	snd_zvg_reader.size = 0u;
	snd_zvg_eof = 0u;
}

/**
 * @brief Validate source/header and free chip voices, then copy the borrowed reader, align ring
 * storage, reserve four voices and publish PREPARED/rate. EINVAL rejects
 * session/pointer/chip/header fields, EBUSY rejects live stream/voice claims, EIO rejects
 * size/declared extent, ENOTSUP rejects version; reader errors propagate. Scratch header can
 * change on refusal; no source resource is acquired or closed.
 * Implementation walkthrough:
 * 1. Validate source/lifecycle and header fields.
 * 2. Check every selected chip voice before reservation.
 * 3. Copy reader and initialize aligned ring before PREPARED/rate publication.
 */
int snd_zvg_open(const kos_reader_t *source, uint8_t chip)
{
	uint32_t declared_length;
	uint8_t voice;
	int result;

	/* Phase 1: Validate source/lifecycle and header fields. */
	if (source == (const kos_reader_t *)0 ||
	    source->read_at == (kos_read_at_fn)0 ||
	    snd_handle == 0) {
		return -KOS_EINVAL;
	}
	if (snd_zvg_state != SND_ZVG_IDLE) {
		return -KOS_EBUSY;
	}
	if (chip >= SND_CHIP_COUNT) {
		return -KOS_EINVAL;
	}
	/* The header checks, exactly the reference's. */
	if (source->size < ZVG_HEADER_BYTES) {
		return -KOS_EIO;
	}
	result = kos_reader_read_full(source, 0u, header, ZVG_HEADER_BYTES);
	if (result < 0) {
		return result;
	}
	if (header[0] != 'Z' || header[1] != 'V' ||
	    header[2] != 'G' || header[3] != 'C') {
		return -KOS_EINVAL;
	}
	if (header[4] != ZVG_VERSION_V1 && header[4] != ZVG_VERSION_V2) {
		return -KOS_ENOTSUP;
	}
	if (header[5] == 0u || header[5] > SND_MAX_TICK_RATE ||
	    header[7] != ZVG_HEADER_BYTES) {
		return -KOS_EINVAL;
	}
	declared_length = get_le32(&header[8]);
	if (declared_length == 0u ||
	    declared_length > source->size - ZVG_HEADER_BYTES) {
		return -KOS_EIO;
	}
	/* The chip's four voices must be free: no manual voice active and
	 * no ZTR/ZVG reservation. */
	/* Phase 2: Check every selected chip voice before reservation. */
	for (voice = 0u; voice < 4u; ++voice) {
		uint8_t index = (uint8_t)((chip << 2) + voice);

		if (snd_voice_active[index] != 0u ||
		    (snd_reserved_voices &
		     (uint16_t)(1u << index)) != 0u) {
			return -KOS_EBUSY;
		}
	}
	/* Commit: the borrowed reader's copy, the reservation and the
	 * rate.  Nothing else changes until prepare/play. */
	/* Phase 3: Copy reader and initialize aligned ring before PREPARED/rate publication. */
	snd_zvg_reader = *source;
	snd_zvg_chip = chip;
	snd_zvg_rate = header[5];
	snd_zvg_remaining = declared_length;
	snd_zvg_consumed = 0u;
	snd_zvg_wait = 0u;
	snd_zvg_writes = 0u;
	snd_zvg_underruns = 0u;
	snd_zvg_last_error = 0;
	snd_zvg_error_offset = 0u;
	snd_zvg_error_op = 0u;
	snd_zvg_cursor = ZVG_HEADER_BYTES;
	snd_zvg_ring_page = (uint8_t)
		(((uint16_t)snd_zvg_ring_area + (SND_ZVG_RING - 1u)) >> 8);
	snd_zvg_head = 0u;
	snd_zvg_tail = 0u;
	snd_zvg_eof = 0u;
	snd_reserved_voices |=
		(uint16_t)(0x000Fu << (chip << 2));
	snd_zvg_state = SND_ZVG_PREPARED;
	snd_active_rate = snd_zvg_rate;
	return 0;
}

/* One bounded read into the ring; the tail is published only after the
 * bytes are in.  Returns 0 when there is nothing more to produce, a
 * negative error, or the bytes moved. */
/**
 * @brief Read one contiguous ring span of at most 64 bytes and available space, reserving one
 * empty slot. Publish tail only after callback bytes arrive; positive counts must not exceed
 * request. Negative result latches last_error; zero retries later and only marks EOF if cursor
 * reaches reader size.
 * Implementation walkthrough:
 * 1. Gate free ring capacity and remaining payload.
 * 2. Clip read to one contiguous span and64bytes.
 * 3. Publish tail after read bytes, then advance file counters.
 */
int snd_zvg_refill(void)
{
	uint8_t tail = snd_zvg_tail;
	uint8_t head = snd_zvg_head;
	unsigned int space = (unsigned int)(uint8_t)(head - tail - 1u);
	uint32_t wanted;
	int result;

	/* Phase 1: Gate free ring capacity and remaining payload. */
	if (space == 0u) {
		return 0;
	}
	if (snd_zvg_remaining == 0u) {
		return 0;
	}
	wanted = snd_zvg_remaining;
	if (wanted > (uint32_t)space) {
		wanted = (uint32_t)space;
	}
	if (wanted > ZVG_SERVICE_CHUNK) {
		wanted = ZVG_SERVICE_CHUNK;
	}
	/* One contiguous copy up to the ring's end. */
	{
	/* Phase 2: Clip read to one contiguous span and64bytes. */
		unsigned int fit = SND_ZVG_RING - (unsigned int)tail;

		if ((uint32_t)fit > wanted) {
			fit = (unsigned int)wanted;
		}
		result = snd_zvg_reader.read_at(
			snd_zvg_reader.context, snd_zvg_cursor,
			&ZVG_RING[tail], (uint16_t)fit);
		if (result < 0) {
			snd_zvg_last_error = result;
			return result;
		}
		if (result == 0) {
			/* Nothing this time: a stalled source, or the reader's
			 * own end.  The decoder underruns; the next service
			 * retries here. */
			if (snd_zvg_cursor >= snd_zvg_reader.size) {
				snd_zvg_eof = 1u;
			}
			return 0;
		}
	/* Phase 3: Publish tail after read bytes, then advance file counters. */
		tail = (uint8_t)(tail + (uint8_t)result);
		snd_zvg_tail = tail;	/* publish */
		snd_zvg_cursor += (uint32_t)result;
		snd_zvg_remaining -= (uint32_t)result;
		if (snd_zvg_remaining == 0u ||
		    snd_zvg_cursor >= snd_zvg_reader.size) {
			snd_zvg_eof = 1u; /* everything we'll produce is out */
		}
		return result;
	}
}

/**
 * @brief Require PREPARED or UNDERRUN and refill until no progress/space or exhaustion. Reader
 * error propagates after earlier published bytes; zero progress also returns success, so a full
 * ring is not guaranteed.
 */
int snd_zvg_prepare(void)
{
	if (snd_zvg_state != SND_ZVG_PREPARED &&
	    snd_zvg_state != SND_ZVG_UNDERRUN) {
		return -KOS_EINVAL;
	}
	while (snd_zvg_remaining != 0u) {
		int result = snd_zvg_refill();

		if (result < 0) {
			return result;
		}
		if (result == 0) {
			break; /* the ring is full */
		}
	}
	return 0;
}

/**
 * @brief Require PREPARED, flush pending shadow state before decoder output and publish PLAYING.
 * Does not implicitly prefetch or prove a complete first command is resident.
 */
int snd_zvg_play(void)
{
	if (snd_zvg_state != SND_ZVG_PREPARED) {
		return -KOS_EINVAL;
	}
	/* A pending shadow rewrite (the card's state after open or a
	 * stop) goes out now, before the decoder's first writes, so it
	 * never silences the stream's opening commands. */
	snd_dirty = 1u;
	snd_output_flush();
	snd_zvg_state = SND_ZVG_PLAYING;
	return 0;
}

/**
 * @brief For any non-IDLE stream forget the reader, release its four-voice reservation and
 * restore manual rate. Invalidate/flush the entire card shadow, muting desired attenuations
 * beyond this chip too; no source close occurs.
 * Implementation walkthrough:
 * 1. Gate already idle.
 * 2. Forget borrowed stream before releasing claim/rate.
 * 3. Invalidate and flush whole-card desired mute state.
 */
int snd_zvg_stop(void)
{
	uint8_t chip;

	/* Phase 1: Gate already idle. */
	if (snd_zvg_state == SND_ZVG_IDLE) {
		return 0;
	}
	chip = snd_zvg_chip;
	/* The chip's real registers are unknown to the shadow: the next
	 * flush rewrites it, muted. */
	/* Phase 2: Forget borrowed stream before releasing claim/rate. */
	zvg_reset_state();
	snd_zvg_state = SND_ZVG_IDLE;
	snd_reserved_voices &=
		(uint16_t)~(uint16_t)(0x000Fu << (chip << 2));
	snd_active_rate = snd_manual_rate;
	/* The invalidate mutes every desired attenuation and rewrites the
	 * whole card on the next flush. */
	/* Phase 3: Invalidate and flush whole-card desired mute state. */
	snd_shadow_invalidate();
	snd_output_flush();
	return 0;
}

/**
 * @brief Perform snd_zvg_stop; borrowed source resources remain caller-owned.
 */
void snd_zvg_close(void)
{
	(void)snd_zvg_stop();
}

/**
 * @brief Copy decoder counters/error snapshot to nonnull out, otherwise EINVAL. No session
 * requirement or atomic multi-field snapshot is provided.
 */
int snd_zvg_get_status(struct snd_zvg_status *out)
{
	if (out == (struct snd_zvg_status *)0) {
		return -KOS_EINVAL;
	}
	out->state = snd_zvg_state;
	out->ticks = snd_zvg_ticks;
	out->bytes = snd_zvg_consumed;
	out->writes = snd_zvg_writes;
	out->underruns = snd_zvg_underruns;
	out->last_error = snd_zvg_last_error;
	out->error_offset = snd_zvg_error_offset;
	return 0;
}
