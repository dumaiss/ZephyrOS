/* KonaOS libsnd: the userland musical playback SDK (docs/snd-sdk.md).
 *
 * One process-local sound session above `/dev/sound` (kos/sound.h):
 * exclusive card ownership, a per-chip register shadow, a bounded
 * assembly tick engine, and three musical sources - manual notes and
 * instruments in C, pre-rendered ZVGC streams (snd_zvg_*) and ZTR songs
 * (snd_ztr_*).
 *
 * Rendering is assembly: everything that runs per tick - `snd_tick`,
 * the voice programs, the ZVG and ZTR engines, the register shadow and
 * the port writes - is Z80 code.  Setup is C: open/close, validation,
 * note and phrase compilation and the foreground prefetch
 * (`snd_service`).  The tick decodes resident byte programs/raw events but never compiles,
 * allocates or calls a source reader.
 *
 * Return convention: 0 or a non-negative result, or the negated native
 * error code.  Voice numbering: logical physical voice 0..15; 0-2,
 * 4-6, 8-10 and 12-14 are the four chips' tone voices, 3, 7, 11 and 15
 * their noise voices.
 */

#ifndef KOS_SND_H
#define KOS_SND_H

#include "kos/types.h"
#include "kos/reader.h"

#define SND_VOICE_COUNT   16u
#define SND_CHIP_COUNT    4u
#define SND_NOTE_COUNT    96u
#define SND_INSTRUMENTS   8u
#define SND_MAX_TICK_RATE 180u

/* snd_set_output modes. */
#define SND_OUTPUT_DIRECT 0u /* sound_out to the reported port     */
#define SND_OUTPUT_BATCH  1u /* one sound_write per tick           */

/* snd_ztr_prepare's positive code while the start window is not yet
 * resident: the caller repeats it (or snd_service) until 0. */
#define SND_NEED_MORE 1u

/* snd_note_t values: index n sounds 440 * 2^((n - 48) / 12) Hz, so
 * 0 = A0, 39 = C4, 48 = A4 and 95 = GS8 (S is a sharp).  The 10-bit
 * divisor cannot reach below 109 Hz: indices 0-23 (A0-GS2) all play
 * divisor 1023.  A table passed to snd_set_note_table is indexed the
 * same way. */
#define SND_A0 0u
#define SND_AS0 1u
#define SND_B0 2u
#define SND_C1 3u
#define SND_CS1 4u
#define SND_D1 5u
#define SND_DS1 6u
#define SND_E1 7u
#define SND_F1 8u
#define SND_FS1 9u
#define SND_G1 10u
#define SND_GS1 11u
#define SND_A1 12u
#define SND_AS1 13u
#define SND_B1 14u
#define SND_C2 15u
#define SND_CS2 16u
#define SND_D2 17u
#define SND_DS2 18u
#define SND_E2 19u
#define SND_F2 20u
#define SND_FS2 21u
#define SND_G2 22u
#define SND_GS2 23u
#define SND_A2 24u
#define SND_AS2 25u
#define SND_B2 26u
#define SND_C3 27u
#define SND_CS3 28u
#define SND_D3 29u
#define SND_DS3 30u
#define SND_E3 31u
#define SND_F3 32u
#define SND_FS3 33u
#define SND_G3 34u
#define SND_GS3 35u
#define SND_A3 36u
#define SND_AS3 37u
#define SND_B3 38u
#define SND_C4 39u
#define SND_CS4 40u
#define SND_D4 41u
#define SND_DS4 42u
#define SND_E4 43u
#define SND_F4 44u
#define SND_FS4 45u
#define SND_G4 46u
#define SND_GS4 47u
#define SND_A4 48u
#define SND_AS4 49u
#define SND_B4 50u
#define SND_C5 51u
#define SND_CS5 52u
#define SND_D5 53u
#define SND_DS5 54u
#define SND_E5 55u
#define SND_F5 56u
#define SND_FS5 57u
#define SND_G5 58u
#define SND_GS5 59u
#define SND_A5 60u
#define SND_AS5 61u
#define SND_B5 62u
#define SND_C6 63u
#define SND_CS6 64u
#define SND_D6 65u
#define SND_DS6 66u
#define SND_E6 67u
#define SND_F6 68u
#define SND_FS6 69u
#define SND_G6 70u
#define SND_GS6 71u
#define SND_A6 72u
#define SND_AS6 73u
#define SND_B6 74u
#define SND_C7 75u
#define SND_CS7 76u
#define SND_D7 77u
#define SND_DS7 78u
#define SND_E7 79u
#define SND_F7 80u
#define SND_FS7 81u
#define SND_G7 82u
#define SND_GS7 83u
#define SND_A7 84u
#define SND_AS7 85u
#define SND_B7 86u
#define SND_C8 87u
#define SND_CS8 88u
#define SND_D8 89u
#define SND_DS8 90u
#define SND_E8 91u
#define SND_F8 92u
#define SND_FS8 93u
#define SND_G8 94u
#define SND_GS8 95u

/* Instrument kinds. */
#define SND_INSTR_TONE  0u
#define SND_INSTR_NOISE 1u

/* Noise modes (snd_instrument_simple_t.noise_mode / snd_set_noise). */
#define SND_NOISE_PERIODIC 0u
#define SND_NOISE_WHITE    1u

typedef uint8_t snd_voice_t;
typedef uint8_t snd_note_t;

/**
 * Caller-owned instrument value copied into registry by snd_define_instrument. Byte/tick fields
 * use native SDK layout, not an on-disk record. sustain_level<=peak_level; noise fields are
 * validated, but note_start accepts tone instruments only. Caller storage can expire after
 * definition.
 */
typedef struct snd_instrument_simple {
	uint8_t kind;            /* SND_INSTR_TONE or SND_INSTR_NOISE */
	uint8_t peak_level;      /* linear loudness 0..255             */
	uint16_t gate_ticks;     /* the default duration              */
	uint8_t attack_ticks;
	uint8_t decay_ticks;
	uint8_t sustain_level;   /* linear loudness 0..255            */
	uint8_t release_ticks;
	uint8_t noise_mode;      /* SND_NOISE_PERIODIC or _WHITE      */
	uint8_t noise_rate;      /* 0..3; 3 couples the chip's tone 2 */
} snd_instrument_simple_t;

/* snd_get_info's record: the card and the current session. */
/**
 * Caller-owned snapshot filled by snd_get_info only after provider info succeeds. Native SDK
 * layout holds card ports/capabilities and local rates; it owns no handle, table or allocation.
 */
struct snd_info {
	uint8_t version;             /* 1                              */
	uint8_t psg_count;           /* the card's PSGs                */
	uint8_t caps;                /* KSOUND_CAP_* the card answers  */
	uint8_t output_mode;         /* the current SND_OUTPUT_*       */
	uint16_t tick_rate;          /* the active ZTR/ZVG rate, else
				      * the manual rate                */
	uint16_t manual_rate;        /* snd_set_rate's value           */
	uint8_t psg_ports[SND_CHIP_COUNT];
	uint8_t dac_port;            /* the DAC's port, or 0            */
	uint32_t psg_clock_hz;
};

/* --- lifecycle and time ------------------------------------------------ */

/**
 * @brief Acquire the exclusive SOUND handle, validate direct PSG capabilities and clock, then
 * initialize descriptors and the muted shadow. EBUSY refuses a live session; bind errors
 * propagate, info failure becomes EIO, type mismatch EINVAL and unsupported card/clock ENOTSUP.
 * Refusal attempts snd_close after acquisition; release errors are ignored. The custom note
 * table remains borrowed.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_open(void);

/**
 * @brief Close an attached PCM stream, clear all manual voices, consume pending silences and
 * flush before attempting card release. A zero handle is a no-op. sound_close failure is ignored
 * and the local handle is cleared; ZTR/ZVG state is not comprehensively reset here.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
void snd_close(void);

/**
 * @brief Copy card information and current library rates/output mode into nonnull out. EINVAL
 * rejects no session or null output; sound_info failure becomes EIO before output fields are
 * written. This call performs provider IPC.
 * @param[out] out Writable result record/scalar; fields and partial-failure behavior are
 * described above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_get_info(struct snd_info *out);

/**
 * @brief Select DIRECT or BATCH output for an open session. ENODEV rejects no handle, EINVAL
 * rejects other modes; existing queued output is not explicitly flushed by this setter.
 * @param[in] mode Output/noise selector; accepted modes and admission checks are described
 * above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_set_output(uint8_t mode);

/**
 * @brief Set both manual and active rates to ticks_per_sec in 1..180, without requiring an open
 * session. EINVAL preserves rates for an invalid value; this also overwrites active rate while a
 * song is open.
 * @param[in] ticks_per_sec Manual ticks per second in1..180.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_set_rate(uint16_t ticks_per_sec);
/**
 * @brief Return the stored effective rate without requiring a session; zero is possible before
 * rate initialization.
 * @return Stored scalar value as described above; no initialization error channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
uint16_t snd_tick_rate(void);

/**
 * @brief Write the rounded timer count period for the stored nonzero rate to counts. Null output
 * or zero rate returns EINVAL. Intermediate products narrow to uint16 before division; this is
 * arithmetic guidance, not a measured scheduling deadline.
 * @param[out] counts Writable timer period in25.6us counts; written only for a valid nonzero
 * stored rate.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_timer_period(uint32_t *counts);

/**
 * @brief Advance elapsed ticks with catch-up cap16 and wrapping excess count, then flush output.
 * Caller keeps only one of ZVG/ZTR active: opens admit disjoint claims, but ZVG clobbers L
 * before ZTR count reload, violating cap if both are active. Returns zero; output failures are
 * not propagated. Keep tick closure/data resident and serialize foreground mutation; no source
 * I/O/allocation/compilation. BATCH output can call sound provider.
 * @param[in] elapsed_ticks Unsigned elapsed music ticks; excess above16 is counted and discarded
 * under the single-stream invariant.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_tick(uint16_t elapsed_ticks);

/**
 * @brief Attempt one ZVG refill while prepared/playing/underrun, discard that result, then
 * return snd_ztr_service's result. Foreground only: borrowed reader callbacks may perform
 * filesystem I/O; ZVG errors remain in status.
 * @return Always zero; refill failures are retained in source status and are not propagated.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_service(void);

/**
 * @brief Advance ZTR-only playback by at most16 elapsed ticks, count excess and flush, returning
 * zero even if output fails. No manual/ZVG engine or reader is linked through this entry. Caller
 * keeps tick closure/data resident and avoids reentrant setup; zero elapsed still flushes.
 * @param[in] elapsed_ticks Unsigned elapsed music ticks; excess above16 is counted and discarded
 * under the single-stream invariant.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_tick_ztr(uint16_t elapsed_ticks);
/**
 * @brief In READY/PLAYING/UNDERRUN, attempt at most one next-order refill after consumption;
 * publish only on success. Errors are latched but return remains zero. On a later call, a due
 * published order resumes an underrun through restore/flush; no reader call runs on the tick.
 * @return Always zero; refill failures are retained in source status and are not propagated.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_service(void);

/**
 * @brief Borrow a readable 96-entry divisor table until replaced; NULL selects the built-in
 * table even during an open session. A nonnull replacement while open returns EBUSY. Values are
 * not validated or copied.
 * @param[in] divisors NULL or borrowed readable96-entry10-bit divisor table, resident/stable for
 * later note compilation.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_set_note_table(const uint16_t *divisors);

/**
 * @brief Copy instrument into registry id 0..7 after kind/noise/sustain validation. EINVAL
 * rejects null, bad id or invalid fields; no session is required. Later mutation of caller
 * storage has no effect.
 * @param[in] id Instrument registry id0..7.
 * @param[in] instrument Readable instrument record copied on success; caller may release it
 * after return.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_define_instrument(uint8_t id,
			  const snd_instrument_simple_t *instrument);
/**
 * @brief Start a tone note using the copied instrument's gate_ticks; reject undefined/out-of-
 * range instrument before voice admission. Other results and partial effects follow note_start.
 * @param[in] voice Logical tone voice0..15 excluding noise indices3,7,11,15, except silence
 * accepts every voice.
 * @param[in] note Divisor-table note index0..95.
 * @param[in] instrument Instrument id or readable record as declared; definition copies a
 * record, note calls borrow copied registry state.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_note_on(snd_voice_t voice, snd_note_t note, uint8_t instrument);
/**
 * @brief Start a tone note with the explicit unsigned gate duration; admission and failure state
 * follow note_start. Zero gate is accepted.
 * @param[in] voice Logical tone voice0..15 excluding noise indices3,7,11,15, except silence
 * accepts every voice.
 * @param[in] note Divisor-table note index0..95.
 * @param[in] duration_ticks Unsigned gate duration in library ticks, including zero.
 * @param[in] instrument Instrument id or readable record as declared; definition copies a
 * record, note calls borrow copied registry state.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_note_for(snd_voice_t voice, snd_note_t note,
		 uint16_t duration_ticks, uint8_t instrument);
/**
 * @brief Sample the current level, clear the active nonreleasing tone voice, compile its
 * instrument release, then install. Invalid voice/state returns admission error or EINVAL;
 * compilation failure leaves the voice idle rather than restoring its old program.
 * @param[in] voice Logical tone voice0..15 excluding noise indices3,7,11,15, except silence
 * accepts every voice.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_note_off(snd_voice_t voice);    /**
 * @brief Clear one voice and its release flag after index/session checks. EINVAL rejects index,
 * ENODEV rejects no session; reservations are not checked. Hardware silence is consumed by the
 * engine/flush path.
 * @param[in] voice Logical tone voice0..15 excluding noise indices3,7,11,15, except silence
 * accepts every voice.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_voice_silence(snd_voice_t voice);
/**
 * @brief Apply noise mode/rate to a noise voice after session, index, reservation and tone-2
 * coupling checks. Return ENODEV, EINVAL or EBUSY; rate 3 refuses an active or reserved paired
 * tone-2 voice.
 * @param[in] noise_voice Logical noise voice3,7,11 or15.
 * @param[in] mode Output/noise selector; accepted modes and admission checks are described
 * above.
 * @param[in] rate Noise clock selector0..3;3 couples this chip tone2.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_set_noise(snd_voice_t noise_voice, uint8_t mode, uint8_t rate);

/* --- ZVG pre-rendered streams ------------------------------------------ */

/* The prefetch ring: 256 bytes, a power of two, so the producer and
 * consumer indices are single atomic bytes. */
#define SND_ZVG_RING 256u

/* snd_zvg_get_status states. */
#define SND_ZVG_IDLE     0u /* no stream (also after stop/close)     */
#define SND_ZVG_PREPARED 1u /* open validated, the ring filling      */
#define SND_ZVG_PLAYING  2u /* the tick decoder is consuming         */
#define SND_ZVG_UNDERRUN 3u /* a command was incomplete; resumable   */
#define SND_ZVG_ERROR    4u /* malformed/truncated command; tone mute attempted */
#define SND_ZVG_DONE     5u /* END consumed; no automatic mute writes */

/**
 * Caller-owned native snapshot of stream state, wrapping counters and latched errors; bytes
 * exclude the16-byte header while error_offset includes it. Copy is not atomic against an event
 * tick; it owns no reader.
 */
struct snd_zvg_status {
	uint8_t state;
	uint32_t ticks;         /* decoder ticks since open            */
	uint32_t bytes;         /* stream bytes consumed (header excl.) */
	uint32_t writes;        /* stream bytes written to the chip     */
	uint16_t underruns;     /* incomplete-command ticks             */
	int last_error;         /* the reader error, or 0               */
	uint32_t error_offset;  /* stream offset of the bad opcode      */
};

/**
 * @brief Validate source/header and free chip voices, then copy the borrowed reader, align ring
 * storage, reserve four voices and publish PREPARED/rate. EINVAL rejects
 * session/pointer/chip/header fields, EBUSY rejects live stream/voice claims, EIO rejects
 * size/declared extent, ENOTSUP rejects version; reader errors propagate. Scratch header can
 * change on refusal; no source resource is acquired or closed.
 * @param[in] source Borrowed readable reader descriptor copied on successful open; its
 * callback/context/backing resource stay valid and stable until stop/close. No backing close/dup
 * is performed.
 * @param[in] chip PSG index0..3; open claims its four voices.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_zvg_open(const kos_reader_t *source, uint8_t chip);

/**
 * @brief Require PREPARED or UNDERRUN and refill until no progress/space or exhaustion. Reader
 * error propagates after earlier published bytes; zero progress also returns success, so a full
 * ring is not guaranteed.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_zvg_prepare(void);

/**
 * @brief Require PREPARED, flush pending shadow state before decoder output and publish PLAYING.
 * Does not implicitly prefetch or prove a complete first command is resident.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_zvg_play(void);

/**
 * @brief For any non-IDLE stream forget the reader, release its four-voice reservation and
 * restore manual rate. Invalidate/flush the entire card shadow, muting desired attenuations
 * beyond this chip too; no source close occurs.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_zvg_stop(void);

/**
 * @brief Perform snd_zvg_stop; borrowed source resources remain caller-owned.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
void snd_zvg_close(void);

/**
 * @brief Copy decoder counters/error snapshot to nonnull out, otherwise EINVAL. No session
 * requirement or atomic multi-field snapshot is provided.
 * @param[out] out Writable result record/scalar; fields and partial-failure behavior are
 * described above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_zvg_get_status(struct snd_zvg_status *out);

/* --- ZTR songs ---------------------------------------------------------- */

/* snd_ztr_get_status states. */
#define SND_ZTR_EMPTY     0u /* no song (also after stop/close)     */
#define SND_ZTR_PREPARING 1u /* open validated; order0 not yet published */
#define SND_ZTR_READY     2u /* the start window is resident        */
#define SND_ZTR_PLAYING   3u /* the tick engine is consuming        */
#define SND_ZTR_PAUSED    4u /* muted, the musical state held       */
#define SND_ZTR_DONE      5u /* the stop effect or the song's end   */
#define SND_ZTR_UNDERRUN  6u /* next order missing; mute attempted */
#define SND_ZTR_ERROR     7u /* defined constant; open failures report EMPTY + last_error */

/**
 * Caller-owned native playback snapshot. order/row name next decoded position, reserved_voices
 * is the shared session mask, counters wrap. No resource or reservation ownership transfers with
 * this record.
 */
struct snd_ztr_status {
	uint8_t state;
	uint8_t order;           /* the row the engine will consume next */
	uint8_t row;
	uint8_t tick_in_row;
	uint16_t rate;           /* the header's tick rate               */
	uint16_t reserved_voices;
	int last_error;          /* the last reader error, or 0          */
	uint16_t overruns;       /* snd_tick catch-up excess             */
	uint16_t underruns;      /* rows that were not resident          */
};

/**
 * @brief Borrow a stable source of 64..65535 bytes, check header/capacities and optional content
 * CRC, load tables and reserve selected voices. Reader errors, EINVAL, ENOSPC and reservation
 * EBUSY propagate. Failure resets playback, forgets reader and latches last_error but leaves
 * partial static tables/mask; manual active voices are not checked by reservation admission.
 * @param[in] source Borrowed readable reader descriptor copied on successful open; its
 * callback/context/backing resource stay valid and stable until stop/close. No backing close/dup
 * is performed.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_open(const kos_reader_t *source);

/**
 * @brief In PREPARING, copy order zero into buffer zero before publishing READY. Reader error
 * retains partial buffer and PREPARING. PLAYING/UNDERRUN are accepted but return SND_NEED_MORE
 * without filling; other states, including already READY, return EINVAL.
 * @return Zero after order0 publication, SND_NEED_MORE for accepted PLAYING/UNDERRUN, or
 * negative admission/reader error; READY itself is refused.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_prepare(void);

/**
 * @brief Require READY, invalidate shadow, reset selected tone periods/noise and flush before
 * setting PLAYING. Target-only cache attenuation reset follows hardware mute. Whole-card
 * invalidation can affect other desired voices; no implicit prepare occurs.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_play(void);

/**
 * @brief Require PLAYING/UNDERRUN, mute selected voices and flush before publishing PAUSED.
 * Holds song tables, reservation and musical state; output failures are not returned.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_pause(void);

/**
 * @brief Require PAUSED, restore channel output and flush before PLAYING. Does not check whether
 * a previously missing order is published; output has no propagated failure.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_resume(void);

/**
 * @brief Mute/reset channels, reset playback, forget borrowed reader, clear song mask from
 * reservations, restore manual rate and flush. EMPTY is a no-op; source resources remain caller-
 * owned and table bytes persist.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_stop(void);

/**
 * @brief Perform snd_ztr_stop; no backing reader resource is closed.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
void snd_ztr_close(void);

/**
 * @brief Copy playback fields and shared reserved mask/overrun count into nonnull out; EINVAL
 * rejects null. Does not validate open state or provide atomic multi-byte observation against
 * ticks.
 * @param[out] out Writable result record/scalar; fields and partial-failure behavior are
 * described above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_get_status(struct snd_ztr_status *out);

/* The loaded song's resident tables, for a client that shows the song
 * without keeping its own copy: the orders (order_count x 16 pattern
 * numbers, FFh where a channel is unused) and the pattern directory
 * (pattern_count entries of SND_ZTR_DIR_BYTES: channel, number, then the
 * stream's file offset and length, little-endian), in file order.  Valid
 * from snd_ztr_open until snd_ztr_stop or snd_ztr_close; -KOS_EINVAL
 * without a song. */
#define SND_ZTR_DIR_BYTES 6u
/**
 * Caller-owned descriptor containing borrowed immutable order/pattern pointers into static song
 * storage. Orders are count x16 selections, FF unused; six-byte pattern rows retain file order
 * and little-endian offsets/lengths. Contents valid until stop/close/reopen, not independently
 * owned.
 */
struct snd_ztr_tables {
	const uint8_t *orders;
	const uint8_t *patterns;
	uint16_t order_count;
	uint16_t pattern_count;
};
/**
 * @brief Return borrowed read-only resident orders/patterns and counts while a nonempty/nonerror
 * song exists. EINVAL rejects null/empty/error; pointers remain physically allocated but their
 * song contents are valid only until stop/close or another open.
 * @param[out] out Writable result record/scalar; fields and partial-failure behavior are
 * described above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_ztr_tables(struct snd_ztr_tables *out);

/* PCM uses a common-memory NMI consumer and foreground ring producer.
 * Open/prepare ownership queries do not reserve RT; callers serialize all
 * common RT access until play acquires it. External staging and reader context
 * remain borrowed until close. Buffering deadlines depend on rate and ring
 * choice; no universal duration or physical timing acceptance is implied. */

#define SND_PCM_CODEC_U8     0u
#define SND_PCM_CODEC_DPCM4  1u

/* Rates the player accepts, Hz. */
#define SND_PCM_RATE_MIN     4000u
#define SND_PCM_RATE_MAX     24000u

/* The lane gap snd_pcm_play asks for (rt_gap): the handler's longest path,
 * a page's end, with the NMI's latency, on the board. */
#define SND_PCM_GAP_US       16u

/* The staging buffer's smallest size, bytes. */
#define SND_PCM_STAGE_MIN    1024u

/* snd_pcm_play flags. */
#define SND_PCM_LOOP         0x01u /* restart at the end, forever */

/* snd_pcm_get_status states. */
#define SND_PCM_IDLE      0u /* no stream (also after close)            */
#define SND_PCM_OPEN      1u /* header validated; nothing read yet      */
#define SND_PCM_READY     2u /* pages prepared; clock not started */
#define SND_PCM_PLAYING   3u /* the RT interrupt is consuming           */
#define SND_PCM_DONE      4u /* played to the end (or stopped)          */
#define SND_PCM_ERROR     5u /* a read failed; the stream is stopped    */
#define SND_PCM_PAUSED    6u /* clock stopped; route/hold retained */

#define SND_PCM_NAME_SIZE 64u

/**
 * Caller-owned parsed KPCM metadata and reread NUL name. Scalar fields can be written before a
 * name-read failure; this native SDK record is not the512-byte file header and owns no source.
 */
struct snd_pcm_info {
	uint8_t codec;          /* SND_PCM_CODEC_*                       */
	uint16_t rate;          /* Hz                                    */
	uint32_t samples;       /* samples in the stream                 */
	uint32_t payload;       /* stored bytes                          */
	char name[SND_PCM_NAME_SIZE]; /* NUL-terminated, CP850           */
};

/**
 * Caller-owned native counter snapshot, shared layout with snd_pcm_dec.asm field constants.
 * played is consumer progress including page accounting, underruns count replayed samples before
 * drain, reads count nonzero read requests (even failures); fields wrap. No atomic whole-record
 * guarantee.
 */
struct snd_pcm_status {
	uint8_t state;          /* SND_PCM_*                             */
	uint32_t played;        /* samples the DAC has played            */
	uint32_t underruns;     /* ticks replayed from an empty ring     */
	uint16_t loops;         /* restarts (SND_PCM_LOOP)               */
	uint16_t reads;         /* source reads since open               */
	int last_error;         /* the read error, or 0                  */
};

/**
 * @brief Validate KPCM metadata using borrowed source and staging buffer, borrowing the session
 * card or acquiring an exclusive handle. Nonnull buffer needs at least 1024 bytes; NULL uses
 * common RT staging after an ownership query. EBUSY rejects live PCM/foreign RT, bind errors
 * propagate, invalid format EINVAL, unavailable type ENODEV, info failure EIO, unsupported
 * codec/DAC ENOTSUP, reader errors propagate. Refusal attempts release of a PCM-owned card only,
 * ignoring release status; header reads and private parsed fields can already change.
 * @param[in] source Borrowed reader descriptor copied on success; callback/context/backing
 * resource remain valid until snd_pcm_close, including DONE after stop. No close/dup is
 * performed.
 * @param[in,out] buffer NULL or writable external staging extent of size bytes, borrowed
 * exclusively until snd_pcm_close; header reads overwrite it even on later refusal.
 * @param[in] size External PCM staging capacity in bytes, at least1024 when buffer nonnull;
 * ignored when buffer is NULL.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_open(const kos_reader_t *source, void *buffer, uint16_t size);

/**
 * @brief Copy parsed scalar metadata then reread the name into nonnull out. EINVAL rejects
 * IDLE/null; reader failure leaves scalar output and possibly partial name bytes. Successful
 * name output is forced NUL-terminated.
 * @param[out] out Writable result record/scalar; fields and partial-failure behavior are
 * described above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_get_info(struct snd_pcm_info *out);

/**
 * @brief Return zero if READY, otherwise require OPEN, install handler and fill with a finite
 * 255-read allowance. Errors retain common-memory/staging effects; fill failure records
 * last_error and ERROR without acquiring the RT clock. READY need not mean an entire long source
 * was read.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_prepare(void);

/**
 * @brief Store nonzero microseconds for the next play; EINVAL rejects zero. No live clock
 * command or session requirement occurs here.
 * @param[in] us Nonzero requested lane gap in microseconds for next play.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_set_gap(uint8_t us);

/**
 * @brief Store flags before preparation, request configured lane gap (ignoring rt_gap result),
 * then acquire/start RT at header rate. Prepare/rt_open errors propagate with prior preparation
 * retained; only successful rt_open publishes PLAYING and pcm_rt_open.
 * @param[in] flags Playback/mouse bits described above; unknown bits are not rejected by these
 * setters.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_play(uint8_t flags);

/**
 * @brief While PLAYING, sample counters, stop after observed closing-page drain, or fill with at
 * most one source read. Other states return unchanged. Fill error stops and latches ERROR,
 * returning the negative error once; later calls return state.
 * @return Current SND_PCM state or the negative fill error, with transition behavior above.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_service(void);

/**
 * @brief Require PLAYING, stop the clock with rt_rate(0), then count/glide and publish PAUSED.
 * Rate error preserves PLAYING; RT route/hold stay owned on success and service performs no
 * refills while paused.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_pause(void);

/**
 * @brief Require PAUSED, glide to the next sample before restarting rate. Failed restart glides
 * back and retains PAUSED; success publishes PLAYING. Prior DAC effects survive refusal.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_resume(void);

/**
 * @brief If locally open, attempt RT halt; convert PLAYING/READY/PAUSED to DONE and return zero.
 * Other states persist. Ignored RT close errors mean return zero is not acknowledged hardware
 * cleanup.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_stop(void);

/**
 * @brief Clear the session closer, attempt stop, set IDLE, release a PCM-owned card best-effort
 * and forget reader/staging pointers. Caller retains reader resources and external buffer;
 * shared session card is not released here.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
void snd_pcm_close(void);

/**
 * @brief Copy current report into nonnull out, sampling counters first if RT is locally open.
 * EINVAL rejects null; snapshot counters can wrap and live multi-byte observations are not an
 * atomic NMI snapshot.
 * @param[out] out Writable result record/scalar; fields and partial-failure behavior are
 * described above.
 * @return Zero on success, or result/error described above; ignored cleanup/output failures have
 * no separate return channel.
 * @note Shared library state is serialized foreground state except explicitly resident tick/NMI
 * entries; callbacks must not reenter it.
 */
int snd_pcm_get_status(struct snd_pcm_status *out);

#endif /* KOS_SND_H */
