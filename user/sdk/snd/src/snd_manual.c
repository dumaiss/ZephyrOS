/* KonaOS libsnd: manual notes and instruments (user/sdk/snd).
 *
 * The C compiler half: every snd_note_on / snd_note_for / snd_note_off
 * call compiles the note and its instrument's envelope into the voice's
 * program buffer - a byte program the assembly engine steps - and hands
 * it over atomically.  No interpretation happens on the tick; equal attenuation runs compress;
 * the fixed86-byte compiler detects overflow across envelope phases.
 *
 * Levels are linear loudness 0..255 and map to the SN76489 attenuation
 * through snd_level_table (255 loudest -> attenuation 0).  The engine
 * keeps each voice's current level, which is what a release starts
 * from.
 */

#include "kos.h"

#include "snd_private.h"

/**
 * Foreground registry of eight copied instrument records and definition flags. Definitions can
 * outlive sessions; snd_voice_init does not clear this registry. Note compiler reads only
 * entries whose flag is set.
 */
struct snd_instrument_simple snd_instruments[SND_INSTRUMENTS];
/**
 * Foreground registry of eight copied instrument records and definition flags. Definitions can
 * outlive sessions; snd_voice_init does not clear this registry. Note compiler reads only
 * entries whose flag is set.
 */
uint8_t snd_instrument_defined[SND_INSTRUMENTS];
/**
 * Library-owned sixteen86-byte byte-program buffers, shared C compiler/ASM engine layout. Clear
 * voice before rewriting; publish complete cursor/active descriptor afterward. No source reads
 * or compilation occur inside tick.
 */
uint8_t snd_programs[SND_VOICE_COUNT][SND_PROGRAM_BYTES];
/**
 * Per-voice session/compiler state: active mirrors installed voice, releasing prevents repeated
 * note_off, instrument identifies copied release settings. Foreground validates index and
 * serializes setup with engine; these arrays are not comprehensively cleared by descriptor
 * initialization.
 */
uint8_t snd_voice_active[SND_VOICE_COUNT];
/**
 * Per-voice session/compiler state: active mirrors installed voice, releasing prevents repeated
 * note_off, instrument identifies copied release settings. Foreground validates index and
 * serializes setup with engine; these arrays are not comprehensively cleared by descriptor
 * initialization.
 */
uint8_t snd_releasing[SND_VOICE_COUNT];
/**
 * Per-voice session/compiler state: active mirrors installed voice, releasing prevents repeated
 * note_off, instrument identifies copied release settings. Foreground validates index and
 * serializes setup with engine; these arrays are not comprehensively cleared by descriptor
 * initialization.
 */
uint8_t snd_voice_instrument[SND_VOICE_COUNT];

/* --- the compiler ------------------------------------------------------ */

/**
 * Foreground-local byte-program writer borrowing one fixed voice buffer. cursor never advances
 * past limit; full latches capacity refusal. run is pending unsigned tick count at last
 * attenuation and may wrap; voice is idle until caller installs completed program.
 */
struct compiler {
	uint8_t *cursor;
	uint8_t *limit;
	uint8_t last_atten;
	unsigned int run;       /* ticks at last_atten, not yet emitted */
	unsigned char full;
};

/**
 * @brief Append one byte to the caller-owned compiler buffer if capacity remains; otherwise
 * latch full without advancing cursor. Subsequent emits remain bounded by limit.
 */
static void emit(struct compiler *compiler, uint8_t byte)
{
	if (compiler->cursor >= compiler->limit) {
		compiler->full = 1u;
		return;
	}
	*compiler->cursor++ = byte;
}

/**
 * @brief Encode a nonzero tick run as WAIT8 or little-endian WAIT16 through emit; zero emits
 * nothing. Capacity failure is latched in compiler rather than returned here.
 */
static void wait(struct compiler *compiler, unsigned int ticks)
{
	if (ticks == 0u) {
		return;
	}
	if (ticks <= 255u) {
		emit(compiler, SND_P_WAIT8);
		emit(compiler, (uint8_t)ticks);
	} else {
		emit(compiler, SND_P_WAIT16);
		emit(compiler, (uint8_t)ticks);
		emit(compiler, (uint8_t)(ticks >> 8));
	}
}

/* One envelope tick at linear `level`: emits WAIT/ATTEN only when the
 * mapped attenuation changes (at most one pair per level change). */
/**
 * @brief Accumulate one envelope tick, emitting the prior wait and a level command only when
 * mapped hardware attenuation changes. The compiler owns the pending run and last_atten; callers
 * bound tick accumulation.
 */
static void step(struct compiler *compiler, uint8_t level)
{
	uint8_t atten = snd_level_table[level];

	if (atten != compiler->last_atten) {
		wait(compiler, compiler->run);
		emit(compiler, SND_P_ATTEN);
		emit(compiler, level);
		compiler->last_atten = atten;
		compiler->run = 0u;
	}
	++compiler->run;
}

/**
 * @brief Interpolate a linear level from start to end at step_no/steps with unsigned arithmetic.
 * Caller supplies nonzero steps and bounded products; no division or range refusal occurs here.
 */
static uint8_t ramp(uint16_t start, uint16_t end, uint16_t step_no,
		    uint16_t steps)
{
	unsigned int span;
	unsigned int delta;

	if (start >= end) {
		span = (unsigned int)(start - end);
		delta = (span * (unsigned int)step_no) /
			(unsigned int)steps;
		return (uint8_t)(start - delta);
	}
	span = (unsigned int)(end - start);
	delta = (span * (unsigned int)step_no) / (unsigned int)steps;
	return (uint8_t)(start + delta);
}

/* The envelope the sndtest adsr reference reproduces:
 *   attack: 0 -> peak over attack_ticks (0 ticks: peak at once);
 *   decay:  peak -> sustain over decay_ticks;
 *   gate:   held for gate_ticks;
 *   release: sustain -> 0 over release_ticks (0 ticks: silent at once).
 * The final attenuation-15 step always ends the program. */
/**
 * @brief Compile period, attack, decay, gate and release into this voice's fixed program, ending
 * in silence and END. Caller has idled the voice and validated note/instrument. ENOSPC reports
 * truncated program bytes without installing them; run arithmetic is unsigned and can wrap.
 * Implementation walkthrough:
 * 1. Initialize bounded program writer.
 * 2. Emit divisor before envelope phases.
 * 3. Accumulate gate then release; unsigned tick sums may wrap.
 * 4. Append final silence and END; report capacity latch without installation.
 */
static int compile_note(uint8_t voice, snd_note_t note,
			uint16_t gate_ticks,
			const struct snd_instrument_simple *instrument)
{
	const uint16_t *table = snd_custom_table != (const uint16_t *)0 ?
		snd_custom_table : snd_a440_table;
	struct compiler compiler;
	uint8_t *program = snd_programs[voice];
	unsigned int i;

	/* Phase 1: Initialize bounded program writer. */
	compiler.cursor = program;
	compiler.limit = program + SND_PROGRAM_BYTES;
	compiler.last_atten = 0xFFu;
	compiler.run = 0u;
	compiler.full = 0u;

	/* Phase 2: Emit divisor before envelope phases. */
	emit(&compiler, SND_P_PERIOD);
	emit(&compiler, (uint8_t)table[note]);
	emit(&compiler, (uint8_t)(table[note] >> 8));
	for (i = 0u; i < instrument->attack_ticks; ++i) {
		step(&compiler, ramp(0u, instrument->peak_level,
				     (uint16_t)(i + 1u),
				     instrument->attack_ticks));
	}
	if (instrument->attack_ticks == 0u) {
		step(&compiler, instrument->peak_level);
	}
	for (i = 0u; i < instrument->decay_ticks; ++i) {
		step(&compiler, ramp(instrument->peak_level,
				     instrument->sustain_level,
				     (uint16_t)(i + 1u),
				     instrument->decay_ticks));
	}
	/* Phase 3: Accumulate gate then release; unsigned tick sums may wrap. */
	compiler.run += gate_ticks;
	for (i = 0u; i < instrument->release_ticks; ++i) {
		step(&compiler, ramp(instrument->sustain_level, 0u,
				     (uint16_t)(i + 1u),
				     instrument->release_ticks));
	}
	/* Phase 4: Append final silence and END; report capacity latch without installation. */
	step(&compiler, 0u);      /* the guaranteed final silence      */
	emit(&compiler, SND_P_END);
	return compiler.full != 0u ? -KOS_ENOSPC : 0;
}

/**
 * @brief Compile a release ramp from the sampled linear level into an idle voice's program.
 * Appends final silence and END; ENOSPC leaves partial program storage, never a newly installed
 * voice.
 * Implementation walkthrough:
 * 1. Initialize writer while voice is idle.
 * 2. Compile release from previously sampled level.
 * 3. Terminate with silence and return capacity status.
 */
static int compile_release(uint8_t voice, uint8_t from_level,
			   uint8_t release_ticks)
{
	struct compiler compiler;
	uint8_t *program = snd_programs[voice];
	unsigned int i;

	/* Phase 1: Initialize writer while voice is idle. */
	compiler.cursor = program;
	compiler.limit = program + SND_PROGRAM_BYTES;
	compiler.last_atten = 0xFFu;
	compiler.run = 0u;
	compiler.full = 0u;
	/* Phase 2: Compile release from previously sampled level. */
	for (i = 0u; i < release_ticks; ++i) {
		step(&compiler, ramp(from_level, 0u, (uint16_t)(i + 1u),
				     release_ticks));
	}
	/* Phase 3: Terminate with silence and return capacity status. */
	step(&compiler, 0u);
	emit(&compiler, SND_P_END);
	return compiler.full != 0u ? -KOS_ENOSPC : 0;
}

/* --- the manual API ---------------------------------------------------- */

/**
 * @brief Validate an open tone voice, its reservation and tone-2/noise-rate-3 coupling. Return
 * ENODEV, EINVAL or EBUSY without changing state; this helper does not validate note/instrument.
 */
static int tone_voice_usable(snd_voice_t voice)
{
	uint8_t chip;

	if (snd_handle == 0) {
		return -KOS_ENODEV;
	}
	if (voice >= SND_VOICE_COUNT || (voice & 3u) == 3u) {
		return -KOS_EINVAL;
	}
	if ((snd_reserved_voices & (uint16_t)(1u << voice)) != 0u) {
		return -KOS_EBUSY;
	}
	/* Noise rate 3 couples the chip's tone 2: a tone-2 note while
	 * that noise is configured is refused (and the reverse). */
	if ((voice & 3u) == 2u) {
		chip = voice >> 2;
		if ((snd_desired_noise[chip] & 3u) == 3u) {
			return -KOS_EBUSY;
		}
	}
	return 0;
}

/**
 * @brief Copy instrument into registry id 0..7 after kind/noise/sustain validation. EINVAL
 * rejects null, bad id or invalid fields; no session is required. Later mutation of caller
 * storage has no effect.
 */
int snd_define_instrument(uint8_t id,
			  const struct snd_instrument_simple *instrument)
{
	if (id >= SND_INSTRUMENTS || instrument ==
	    (const struct snd_instrument_simple *)0) {
		return -KOS_EINVAL;
	}
	if ((instrument->kind != SND_INSTR_TONE &&
	     instrument->kind != SND_INSTR_NOISE) ||
	    instrument->noise_rate > 3u ||
	    instrument->noise_mode > SND_NOISE_WHITE ||
	    instrument->sustain_level > instrument->peak_level) {
		return -KOS_EINVAL;
	}
	snd_instruments[id] = *instrument;
	snd_instrument_defined[id] = 1u;
	return 0;
}

/**
 * @brief Validate tone voice, note and defined tone instrument; idle the voice before rewriting
 * its program and publish only after successful compilation. Compiler failure leaves the old
 * voice cleared and partial program bytes, with no rollback to its former note.
 * Implementation walkthrough:
 * 1. Validate voice and copied instrument before modifying voice.
 * 2. Idle before overwriting program bytes.
 * 3. Publish metadata/install only after complete compile; failed compile leaves silence.
 */
static int note_start(snd_voice_t voice, snd_note_t note,
		      uint16_t gate_ticks, uint8_t instrument)
{
	const struct snd_instrument_simple *definition;
	int result;

	/* Phase 1: Validate voice and copied instrument before modifying voice. */
	result = tone_voice_usable(voice);
	if (result < 0) {
		return result;
	}
	if (note >= SND_NOTE_COUNT || instrument >= SND_INSTRUMENTS ||
	    snd_instrument_defined[instrument] == 0u) {
		return -KOS_EINVAL;
	}
	definition = &snd_instruments[instrument];
	if (definition->kind != SND_INSTR_TONE) {
		return -KOS_EINVAL;
	}
	/* Idle the voice during the compile so the engine never reads a
	 * half-written program. */
	/* Phase 2: Idle before overwriting program bytes. */
	snd_voice_clear(voice);
	result = compile_note(voice, note, gate_ticks, definition);
	if (result < 0) {
		return result;
	}
	/* Phase 3: Publish metadata/install only after complete compile; failed compile leaves silence. */
	snd_releasing[voice] = 0u;
	snd_voice_instrument[voice] = instrument;
	snd_voice_install(voice);
	return 0;
}

/**
 * @brief Start a tone note using the copied instrument's gate_ticks; reject undefined/out-of-
 * range instrument before voice admission. Other results and partial effects follow note_start.
 */
int snd_note_on(snd_voice_t voice, snd_note_t note, uint8_t instrument)
{
	if (instrument >= SND_INSTRUMENTS ||
	    snd_instrument_defined[instrument] == 0u) {
		return -KOS_EINVAL;
	}
	return note_start(voice, note, snd_instruments[instrument].gate_ticks,
			  instrument);
}

/**
 * @brief Start a tone note with the explicit unsigned gate duration; admission and failure state
 * follow note_start. Zero gate is accepted.
 */
int snd_note_for(snd_voice_t voice, snd_note_t note,
		 uint16_t duration_ticks, uint8_t instrument)
{
	return note_start(voice, note, duration_ticks, instrument);
}

/**
 * @brief Sample the current level, clear the active nonreleasing tone voice, compile its
 * instrument release, then install. Invalid voice/state returns admission error or EINVAL;
 * compilation failure leaves the voice idle rather than restoring its old program.
 * Implementation walkthrough:
 * 1. Validate active nonreleasing voice.
 * 2. Sample old level before idling/compiler writes.
 * 3. Publish release state only after successful compile.
 */
int snd_note_off(snd_voice_t voice)
{
	uint8_t level;
	uint8_t instrument;
	int result;

	/* Phase 1: Validate active nonreleasing voice. */
	result = tone_voice_usable(voice);
	if (result < 0) {
		return result;
	}
	if (snd_voice_active[voice] == 0u || snd_releasing[voice] != 0u) {
		return -KOS_EINVAL;
	}
	/* Phase 2: Sample old level before idling/compiler writes. */
	level = snd_voice_level(voice);
	instrument = snd_voice_instrument[voice];
	/* Idle the voice during the compile, exactly as note_start does;
	 * the level was read first. */
	snd_voice_clear(voice);
	result = compile_release(voice, level,
				 snd_instruments[instrument].release_ticks);
	if (result < 0) {
		return result;
	}
	/* Phase 3: Publish release state only after successful compile. */
	snd_releasing[voice] = 1u;
	snd_voice_install(voice);
	return 0;
}

/**
 * @brief Clear one voice and its release flag after index/session checks. EINVAL rejects index,
 * ENODEV rejects no session; reservations are not checked. Hardware silence is consumed by the
 * engine/flush path.
 */
int snd_voice_silence(snd_voice_t voice)
{
	if (voice >= SND_VOICE_COUNT) {
		return -KOS_EINVAL;
	}
	if (snd_handle == 0) {
		return -KOS_ENODEV;
	}
	snd_releasing[voice] = 0u;
	snd_voice_clear(voice);
	return 0;
}

/**
 * @brief Apply noise mode/rate to a noise voice after session, index, reservation and tone-2
 * coupling checks. Return ENODEV, EINVAL or EBUSY; rate 3 refuses an active or reserved paired
 * tone-2 voice.
 */
int snd_set_noise(snd_voice_t noise_voice, uint8_t mode, uint8_t rate)
{
	uint8_t chip;
	uint8_t tone2;

	if (snd_handle == 0) {
		return -KOS_ENODEV;
	}
	if ((noise_voice & 3u) != 3u || noise_voice >= SND_VOICE_COUNT ||
	    mode > SND_NOISE_WHITE || rate > 3u) {
		return -KOS_EINVAL;
	}
	if ((snd_reserved_voices & (uint16_t)(1u << noise_voice)) != 0u) {
		return -KOS_EBUSY;
	}
	chip = noise_voice >> 2;
	tone2 = (uint8_t)(chip << 2) + 2u;
	if (rate == 3u &&
	    (snd_voice_active[tone2] != 0u ||
	     (snd_reserved_voices & (uint16_t)(1u << tone2)) != 0u)) {
		return -KOS_EBUSY;
	}
	snd_noise_apply(noise_voice, (uint8_t)((rate & 3u) |
					       (mode != 0u ? 4u : 0u)));
	return 0;
}
