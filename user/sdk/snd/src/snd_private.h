/* libsnd private state and the voice-program format (user/sdk/snd).
 *
 * The tick path and the flush are assembly (snd_tick.asm, snd_voice.asm,
 * snd_out.asm); the C members (snd.c, snd_manual.c) own the setup: the
 * lifecycle, the instrument registry and the note compiler.  Everything
 * the assembly reaches lives in the fixed bytes below, in _DATA.
 */

#ifndef KOS_SND_PRIVATE_H
#define KOS_SND_PRIVATE_H

#include "kos/types.h"
#include "kos/snd.h"

/* The per-voice program buffer and the program opcodes.  A program is a
 * byte sequence the C compiler writes and the assembly engine steps:
 *
 *   SND_P_PERIOD  1, lo, hi    the tone's 10-bit divisor (0-1023)
 *   SND_P_ATTEN   2, level     the linear loudness 0-255; the engine
 *                              maps it through snd_level_table to the
 *                              SN76489 attenuation
 *   SND_P_NOISE   3, control   the noise byte (E0h | rate | mode bit),
 *                              written with the forced-control rule
 *   SND_P_WAIT8   4, n         wait n ticks (1-255)
 *   SND_P_WAIT16  5, lo, hi    wait n ticks (1-65535)
 *
 * A WAIT always ends the voice's current tick: the residual (n minus
 * what this tick already consumed) is waited out, so one envelope
 * WAIT/ATTEN pair advances per tick.
 *   SND_P_END     0            the voice goes idle
 *
 * An envelope ramp is at most one WAIT/ATTEN pair per attenuation
 * level change, so equal-attenuation runs compress, but several envelope phases can
 * revisit levels. The compiler latches ENOSPC when the fixed buffer is insufficient. */
#define SND_P_END     0x00u
#define SND_P_PERIOD  0x01u
#define SND_P_ATTEN   0x02u
#define SND_P_NOISE   0x03u
#define SND_P_WAIT8   0x04u
#define SND_P_WAIT16  0x05u

/* Fixed per-voice capacity. The compiler detects exhaustion; this is not
 * a proof that every possible attack/decay/release envelope fits. */
#define SND_PROGRAM_BYTES 86u

/* snd_tick advances each voice by at most this many ticks per call;
 * the excess counts as an overrun and is never replayed.  Chosen so a
 * 50-60 Hz application that misses a whole window of events still
 * advances at the song's rate while an unbounded coalesced count can
 * never produce an unbounded write burst. */
#define SND_TICK_CATCHUP_MAX 16u

/* snd_tick's write batch (BATCH mode), in {chip, byte} pairs: one tick's
 * worst manual output is 44 writes (four chips of 3 tone pairs, 1 noise,
 * 4 attenuations); a full batch is sent before the next append, so a
 * catch-up ZVG tick never overflows it. */
#define SND_BATCH_MAX 60u

/* --- C-owned state (snd.c, snd_manual.c) ------------------------------- */

/**
 * Library session exclusive SOUND handle or zero, owned by snd_open/close. PCM may borrow it;
 * stream-only PCM keeps a separate owned handle. Close ignores release status before clearing
 * local identity.
 */
extern int snd_handle;                   /* the exclusive /dev/sound */
/**
 * Session-owned output selector: zero direct, one provider batch. Setter requires open session
 * but does not drain existing batch; tick/output consume it. Not an independently synchronized
 * producer flag.
 */
extern uint8_t snd_output_mode;
/**
 * Library-owned unsigned manual tick rate, initialized to50 at open only if zero; set_rate
 * writes even without open and also writes active_rate. Stop of a source restores this value.
 */
extern uint16_t snd_manual_rate;
/**
 * Borrowed readable96-entry divisor pointer; nonnull replacement requires no open session, NULL
 * replacement is allowed while open. Caller keeps selected table resident/valid for compilation;
 * contents are not copied or validated.
 */
extern const uint16_t *snd_custom_table; /* snd_set_note_table, or 0 */
/**
 * Shared session16-bit claim mask: ZVG claims its whole chip, ZTR channels referenced by orders.
 * Open checks overlap, not universal stream-format exclusion or all manual active voices. Caller
 * serializes changes and keeps one stream format active.
 */
extern uint16_t snd_reserved_voices;     /* the ZTR/ZVG claim mask   */

/**
 * Immutable library lookup data:96note divisors for3579545Hz PSG clock and256linear-level-to-
 * attenuation bytes. Voice initialization copies level data to adjacent aligned page. No
 * ownership transfer; custom table affects note compilation only.
 */
extern const uint16_t snd_a440_table[SND_NOTE_COUNT];
/**
 * Immutable library lookup data:96note divisors for3579545Hz PSG clock and256linear-level-to-
 * attenuation bytes. Voice initialization copies level data to adjacent aligned page. No
 * ownership transfer; custom table affects note compilation only.
 */
extern const uint8_t snd_level_table[256];

/**
 * Foreground registry of eight copied instrument records and definition flags. Definitions can
 * outlive sessions; snd_voice_init does not clear this registry. Note compiler reads only
 * entries whose flag is set.
 */
extern struct snd_instrument_simple snd_instruments[SND_INSTRUMENTS];
/**
 * Foreground registry of eight copied instrument records and definition flags. Definitions can
 * outlive sessions; snd_voice_init does not clear this registry. Note compiler reads only
 * entries whose flag is set.
 */
extern uint8_t snd_instrument_defined[SND_INSTRUMENTS];

/* The library-owned program buffers, one per voice, and the active flag
 * (a note is installed) the C members share with the engine. */
/**
 * Library-owned sixteen86-byte byte-program buffers, shared C compiler/ASM engine layout. Clear
 * voice before rewriting; publish complete cursor/active descriptor afterward. No source reads
 * or compilation occur inside tick.
 */
extern uint8_t snd_programs[SND_VOICE_COUNT][SND_PROGRAM_BYTES];
/**
 * Per-voice session/compiler state: active mirrors installed voice, releasing prevents repeated
 * note_off, instrument identifies copied release settings. Foreground validates index and
 * serializes setup with engine; these arrays are not comprehensively cleared by descriptor
 * initialization.
 */
extern uint8_t snd_voice_active[SND_VOICE_COUNT];

/* Assembly owns sixteen 16-byte descriptors in one 256-byte-aligned page
 * (snd_desc_page; voice v's descriptor is page:(v << 4)), walked in voice
 * order with HL, no IX/IY.  The next page is a copy of snd_level_table.
 *
 *   +0 flags (bit 0 active, bit 1 pending silence, bit 2 forced noise
 *      write); 0 means nothing to do
 *   +1..2 wait, +3..4 program cursor
 *   +5 the current linear level (what snd_note_off's release starts from)
 *   +6 desired attenuation, +7 shadow attenuation, +8 attenuation latch
 *   +9 chip port, +10 register latch (80h|sub<<5; E0h for noise), +11 chip
 *   +12..13 desired register pointer, +14..15 shadow register pointer
 *
 * The attenuation write walks +6..+9 with `inc l`; the register pointers
 * address the chip's period pair or noise byte.  RAM: a 768-byte area
 * holding the two aligned pages. */
/**
 * Assembly-owned high byte of aligned256-byte sixteen-descriptor area; each record is16bytes and
 * companion page is level lookup. C/ASM share layout constants; caller keeps descriptors
 * resident through tick closure.
 */
extern uint8_t snd_desc_page;

/* The flush's change flag: every writer of desired state raises it and
 * snd_output_flush returns immediately (before any compare) while it
 * is clear, which is what keeps an unchanged tick within budget. */
/**
 * Output-owned flag requesting full validity work; invalidate sets it and flush clears before
 * rewrite. Ordinary valid write-through changes can output without setting it; not a complete
 * dirty-register bitmap.
 */
extern uint8_t snd_dirty;

/* Assembly entry points the C members use. */
/**
 * @brief Copy four card port bytes from HL info+4 into library storage. Entry: HL readable
 * ksound_info; Exit: ports initialized, HL retained; AF/BC/DE modified. Foreground setup before
 * descriptor initialization.
 */
void snd_load_ports(const void *info);

/* snd_close's call into an open PCM stream (snd_pcm.c sets it at open), so
 * a program that plays no PCM links none of it.  Defined with snd_handle
 * in snd_card.c, which a PCM-only program links without the session. */
/**
 * @brief Borrowed optional PCM cleanup callback owned by session/card member. PCM open installs
 * snd_pcm_close, PCM close clears it; session close calls it before voice/card release. No
 * external callback storage is owned.
 */
extern void (*snd_pcm_closer)(void);
/**
 * @brief Align descriptor/level pages, copy lookup and initialize sixteen descriptors with
 * port/latch/register pointers. Entry: loaded ports and allocated static area. Exit: AF/BC/DE/HL
 * modified; waits idle, work clear. Does not clear the separate C active flags/instrument
 * registry.
 */
void snd_voice_init(void);
/**
 * @brief Clear chip validity, force desired attenuations to15 and noise toE0, clear force flags
 * and mark dirty. Entry: initialized descriptor page; Exit: next flush rewrites entire card.
 * AF/BC/DE/HL modified; no hardware output here.
 */
void snd_shadow_invalidate(void);
/**
 * @brief If dirty, clear dirty and rewrite invalid shadow, then drain pending batch. Entry:
 * initialized shared desired/descriptor state; Exit: no error result, AF/BC/DE/HL may change.
 * Failed batch is discarded and shadow invalidated for later rewrite.
 */
void snd_output_flush(void);
/**
 * @brief Accumulate bounded HL ticks until earliest wait or forced work, then walk descriptors
 * in voice order and execute resident programs. Exit: AF/BC/DE/HL modified,
 * pending/countdown/work updated. Fresh programs use this call's count; period/noise precede
 * attenuation, no source I/O. Valid compiled programs and serialized foreground publication are
 * required.
 */
void snd_engine(uint16_t elapsed);
/**
 * @brief DI, compute compiled program address, publish descriptor active/cursor/wait/level and
 * shared active/work flags, then unconditional EI/RET. Entry: A=validated voice, complete
 * resident program. Exit: AF/BC/DE/HL modified; IX/IY untouched. Does not restore entry IFF; NMI
 * is not masked and must not consume half-published descriptor state.
 */
void snd_voice_install(uint8_t voice);
/**
 * @brief DI, idle descriptor, set pending silence/current level0 and active/work flags, then
 * unconditional EI/RET. Entry: A=validated voice; Exit: AF/BC/DE/HL modified, IX/IY untouched.
 * No immediate OUT, preserves force flag. Does not restore entry IFF or mask NMI.
 */
void snd_voice_clear(uint8_t voice);     /* idle + level 0, silent  */
/**
 * @brief Read descriptor linear level. Entry: A=validated voice0..15; Exit: A=level, HL
 * modified, BC/DE retained. No session or active-state check.
 */
uint8_t snd_voice_level(uint8_t voice); /* the current linear level */
/**
 * @brief Publish desired noise and force/work flags for next engine walk. Entry: A=noise voice,
 * L=control; caller validates index/session/coupling. Exit: shared desired state changed;
 * AF/BC/DE/HL modified.
 */
void snd_noise_apply(uint8_t noise_voice, uint8_t control);

/* Fast internal assembly ABI.  HL is the voice's descriptor base (any
 * field of it: the primitives mask L).  PERIOD takes DE, ATTEN takes A,
 * and NOISE takes A plus a nonzero B to force an equal-valued control
 * write.  Each primitive updates the desired state, compares/updates the
 * shadow and emits DIRECT or appends BATCH; each clobbers A, BC, DE and
 * L (H is kept). */
/* snd_put_period(HL, DE), snd_put_atten(HL, A), snd_put_noise(HL, A, B) */

/* The per-chip desired state, the hardware shadow and the output
 * machinery, owned by snd_out.asm (the C members read the desired
 * noise control for the tone-2 coupling check). */
/**
 * Four chips by three tone divisors in native16-bit layout shared with assembly. Desired values
 * persist independently of shadow validity; invalidation mutes attenuation/noise but does not
 * reset all periods. Foreground/engine serialize writes under exclusive SOUND ownership.
 */
extern uint16_t snd_desired_period[SND_CHIP_COUNT][3];
/**
 * Four shared desiredE0h noise controls; manual coupling checks read them, output invalidation
 * sets all toE0h. Per-chip shadow and forced noise writes live in assembly; caller holds
 * exclusive card.
 */
extern uint8_t snd_desired_noise[SND_CHIP_COUNT];

/* The tick engine's counters. */
/**
 * Assembly tick-owned16-bit catch-up-excess counter; wrapping addition, not missed-time replay.
 * snd_get_info does not expose it; ZTR status copies shared value.
 */
extern unsigned int snd_overruns;

/* The current effective rate: the active ZTR/ZVG's, else the manual
 * rate. */
/**
 * Stored effective rate exposed by tick_rate and info; source open sets its rate, set_rate also
 * overwrites it, source stop restores manual. No clock hardware is programmed by this variable.
 */
extern uint16_t snd_active_rate;

/* --- ZVG state, shared by snd_zvg.c and snd_zvg.asm -------------------- */

/* The producer/consumer ring and its byte indices (each index is one
 * atomic byte).  snd_service publishes the tail only after the bytes
 * are in; the tick consumes complete commands only. */
/**
 * Library-owned aligned256-byte producer/consumer ring with one empty slot. Foreground tail
 * publishes after bytes complete; decoder head advances only after complete command/output
 * accounting. Byte stores are atomic, shared multi-byte counters are not.
 */
extern uint8_t snd_zvg_ring_page;  /* the 256-byte-aligned ring's page */
/**
 * Library-owned aligned256-byte producer/consumer ring with one empty slot. Foreground tail
 * publishes after bytes complete; decoder head advances only after complete command/output
 * accounting. Byte stores are atomic, shared multi-byte counters are not.
 */
extern volatile uint8_t snd_zvg_head;
/**
 * Library-owned aligned256-byte producer/consumer ring with one empty slot. Foreground tail
 * publishes after bytes complete; decoder head advances only after complete command/output
 * accounting. Byte stores are atomic, shared multi-byte counters are not.
 */
extern volatile uint8_t snd_zvg_tail;

/**
 * ZVG singleton control: selected chip/reservation, lifecycle, copied header rate and decoder
 * wait. Reader open publishes PREPARED before explicit prefetch/play; tick modifies state/wait
 * and does not fetch sources.
 */
extern uint8_t snd_zvg_chip;
/**
 * ZVG singleton control: selected chip/reservation, lifecycle, copied header rate and decoder
 * wait. Reader open publishes PREPARED before explicit prefetch/play; tick modifies state/wait
 * and does not fetch sources.
 */
extern uint8_t snd_zvg_state;      /* SND_ZVG_* from kos/snd.h */
/**
 * ZVG singleton control: selected chip/reservation, lifecycle, copied header rate and decoder
 * wait. Reader open publishes PREPARED before explicit prefetch/play; tick modifies state/wait
 * and does not fetch sources.
 */
extern uint16_t snd_zvg_rate;      /* the file's ticks/second   */
/**
 * ZVG singleton control: selected chip/reservation, lifecycle, copied header rate and decoder
 * wait. Reader open publishes PREPARED before explicit prefetch/play; tick modifies state/wait
 * and does not fetch sources.
 */
extern uint16_t snd_zvg_wait;      /* the decoder's wait counter */
/**
 * Foreground producer file state and borrowed reader copy; cursor starts16, remaining is
 * declared stream bytes, EOF marks exhausted production. Negative reads latch error; zero before
 * captured source extent can retry indefinitely. Caller keeps context/resources valid until
 * stop/close.
 */
extern uint32_t snd_zvg_remaining; /* stream bytes not yet produced */
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
extern uint32_t snd_zvg_consumed;  /* stream bytes consumed (header
				    * excluded) */
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
extern uint32_t snd_zvg_ticks;     /* decoder ticks since open */
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
extern uint32_t snd_zvg_writes;    /* stream bytes written */
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
extern uint16_t snd_zvg_underruns; /* incomplete-command ticks */
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
extern int snd_zvg_last_error;     /* the reader error, or 0 */
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
extern uint32_t snd_zvg_error_offset;
/**
 * Shared ZVG progress/error fields. Decoder consumes whole commands, counts output
 * bytes/ticks/underruns modulo field width; producer stores reader error. error_offset is
 * absolute file position including header. No whole-status atomicity or universal four-voice
 * mute guarantee.
 */
extern uint8_t snd_zvg_error_op;   /* the bad opcode, or FFh if none */
/**
 * Foreground producer file state and borrowed reader copy; cursor starts16, remaining is
 * declared stream bytes, EOF marks exhausted production. Negative reads latch error; zero before
 * captured source extent can retry indefinitely. Caller keeps context/resources valid until
 * stop/close.
 */
extern uint32_t snd_zvg_cursor;    /* the reader's next offset */
/**
 * Foreground producer file state and borrowed reader copy; cursor starts16, remaining is
 * declared stream bytes, EOF marks exhausted production. Negative reads latch error; zero before
 * captured source extent can retry indefinitely. Caller keeps context/resources valid until
 * stop/close.
 */
extern uint8_t snd_zvg_eof;        /* the reader delivered its size */
/**
 * Foreground producer file state and borrowed reader copy; cursor starts16, remaining is
 * declared stream bytes, EOF marks exhausted production. Negative reads latch error; zero before
 * captured source extent can retry indefinitely. Caller keeps context/resources valid until
 * stop/close.
 */
extern kos_reader_t snd_zvg_reader; /* the borrowed reader's copy */

/* The ZVG assembly decoder: one playback tick.  The wait counter, then
 * complete commands up to the next wait or the end; WRITE and WRITE
 * RUN bytes go to the chip (DIRECT to its port, BATCH appended to the
 * tick's batch).  The chip bypasses the shadow; the stop/close path
 * invalidates it. */
/**
 * @brief Advance PLAYING/UNDERRUN wait and decode complete ring commands until
 * wait/end/incomplete. Entry: published byte ring and stable selected chip; Exit: AF/BC/DE/HL
 * modified. Account whole commands after output; incomplete command retains head, counts
 * underrun and emits three tone mutes. Bad/truncated input latches error; END sets DONE without
 * mute writes. Loop has no per-tick instruction/write budget for repeated write commands beyond
 * finite resident bytes.
 */
void snd_zvg_tick(void);

/* snd_zvg.c's one bounded ring refill, also snd_service's ZVG arm
 * (snd_service itself lives in snd_service.c). */
/**
 * @brief Read one contiguous ring span of at most 64 bytes and available space, reserving one
 * empty slot. Publish tail only after callback bytes arrive; positive counts must not exceed
 * request. Negative result latches last_error; zero retries later and only marks EOF if cursor
 * reaches reader size.
 */
int snd_zvg_refill(void);

/* --- ZTR state, shared by snd_ztr.c and snd_ztr_dec.asm ---------------- */

/* Resident capacities, sized for both fixture songs (136 orders, 398
 * patterns, 6,612 macro bytes) with headroom; exceeding one is
 * -KOS_ENOSPC at open. */
#define SND_ZTR_MAX_ORDERS   136u
#define SND_ZTR_MAX_PATTERNS 400u
#define SND_ZTR_INSTRUMENTS  16u
#define SND_ZTR_MACRO_BYTES  6640u

/* The order double buffers.  Each holds one order's raw pattern
 * streams, read whole at the offset and length the pattern directory
 * gives (one read per stream), behind a 16-entry cursor table: one
 * start and one end offset per channel (both zero for an FFh
 * selection).  The streams follow the table; the cursor offsets are
 * buffer-relative. */
#define SND_ZTR_ORDER_BYTES  1024u
#define SND_ZTR_ORDER_TABLE  64u    /* 16 channels x 4 bytes        */
/**
 * Whole-order payload capacity excludes64-byte sixteen-channel cursor table from each1024-byte
 * buffer.
 */
#define SND_ZTR_ORDER_STREAM (SND_ZTR_ORDER_BYTES - SND_ZTR_ORDER_TABLE)
#define SND_ZTR_MACRO_SLOTS 5u

/* The ZTR event and modifier bits and the native effects
 * (docs/ZTR-Format.md), shared by the C producer and the engine. */
#define ZTR_EVENT_NOTE       0x80u
#define ZTR_EVENT_INSTRUMENT 0x40u
#define ZTR_EVENT_VOLUME     0x20u
#define ZTR_EVENT_EFFECT     0x10u
#define ZTR_EVENT_OFF        0x08u
#define ZTR_EVENT_RELEASE    0x04u
#define ZTR_EVENT_LEGATO     0x02u
#define ZTR_EVENT_MODIFIERS  0x01u

#define ZTR_MOD_RESET        0x80u
#define ZTR_MOD_ARP_SET      0x40u
#define ZTR_MOD_ARP_CLEAR    0x20u
#define ZTR_MOD_HAIRPIN_SET  0x10u
#define ZTR_MOD_HAIRPIN_CLEAR 0x08u

#define ZTR_EFFECT_ARPEGGIO  1u
#define ZTR_EFFECT_VOL_SLIDE 2u
#define ZTR_EFFECT_LEGATO    3u
#define ZTR_EFFECT_VOL_DEC   4u
#define ZTR_EFFECT_FAST_VOL  5u
#define ZTR_EFFECT_STOP      6u

/**
 * Song singleton state and header timing/geometry. Loader checks fixed capacities, not full
 * structural validity; ASM row/order position compares low bytes. Source must satisfy actual
 * format/range invariants before playback; rate is not programmed by these fields.
 */
extern uint8_t snd_ztr_state;        /* SND_ZTR_* from kos/snd.h    */
/**
 * Song singleton state and header timing/geometry. Loader checks fixed capacities, not full
 * structural validity; ASM row/order position compares low bytes. Source must satisfy actual
 * format/range invariants before playback; rate is not programmed by these fields.
 */
extern uint16_t snd_ztr_rate;        /* the header's tick rate      */
/**
 * Song singleton state and header timing/geometry. Loader checks fixed capacities, not full
 * structural validity; ASM row/order position compares low bytes. Source must satisfy actual
 * format/range invariants before playback; rate is not programmed by these fields.
 */
extern uint8_t snd_ztr_speed;        /* ticks per row               */
/**
 * Song singleton state and header timing/geometry. Loader checks fixed capacities, not full
 * structural validity; ASM row/order position compares low bytes. Source must satisfy actual
 * format/range invariants before playback; rate is not programmed by these fields.
 */
extern uint16_t snd_ztr_pattern_length;
/**
 * Song singleton state and header timing/geometry. Loader checks fixed capacities, not full
 * structural validity; ASM row/order position compares low bytes. Source must satisfy actual
 * format/range invariants before playback; rate is not programmed by these fields.
 */
extern uint16_t snd_ztr_order_count;

/* The order double-buffer handshake: `snd_ztr_published` is the
 * order the back buffer holds, written only after the refill
 * completed; `snd_ztr_consumed` is the order the engine plays,
 * written when the engine (or its resume) takes a published buffer.
 * The back buffer is buffer[(consumed + 1) & 1]; snd_service refills
 * it once published == consumed.  Buffer i starts at
 * snd_ztr_order_base[i]. */
/**
 * Order double-buffer handshake: complete refill publishes one-byte order index last;
 * engine/foreground resume acknowledges consumed. Buffer parity is order&1, not a decoded-row
 * queue. Static base addresses remain resident and are never remapped during tick.
 */
extern uint8_t snd_ztr_published;
/**
 * Order double-buffer handshake: complete refill publishes one-byte order index last;
 * engine/foreground resume acknowledges consumed. Buffer parity is order&1, not a decoded-row
 * queue. Static base addresses remain resident and are never remapped during tick.
 */
extern volatile uint8_t snd_ztr_consumed;
#ifndef HOST_ZTR
/**
 * Order double-buffer handshake: complete refill publishes one-byte order index last;
 * engine/foreground resume acknowledges consumed. Buffer parity is order&1, not a decoded-row
 * queue. Static base addresses remain resident and are never remapped during tick.
 */
extern uint16_t snd_ztr_order_base[2];
#endif

/* The engine's position (assembly-owned): the row to consume next and
 * the row's tick. */
/**
 * Assembly-owned next-row/order and tick position. Final row sets an end-pending latch until its
 * ticks finish; underrun holds muted at missing order. Byte counters require supported
 * representable song geometry.
 */
extern uint8_t snd_ztr_order;
/**
 * Assembly-owned next-row/order and tick position. Final row sets an end-pending latch until its
 * ticks finish; underrun holds muted at missing order. Byte counters require supported
 * representable song geometry.
 */
extern uint8_t snd_ztr_row;
/**
 * Assembly-owned next-row/order and tick position. Final row sets an end-pending latch until its
 * ticks finish; underrun holds muted at missing order. Byte counters require supported
 * representable song geometry.
 */
extern uint8_t snd_ztr_tick_in_row;

/* The voices the orders use (open reserves them in snd_reserved_voices)
 * and the playback counters. */
/**
 * Derived used-channel mask and retained playback diagnostics. Open can leave mask/static data
 * after refusal; only successful open ORs reservation. Foreground refill failures latch
 * last_error while service returns zero; counters wrap.
 */
extern uint16_t snd_ztr_mask;
/**
 * Derived used-channel mask and retained playback diagnostics. Open can leave mask/static data
 * after refusal; only successful open ORs reservation. Foreground refill failures latch
 * last_error while service returns zero; counters wrap.
 */
extern uint16_t snd_ztr_underruns;
/**
 * Derived used-channel mask and retained playback diagnostics. Open can leave mask/static data
 * after refusal; only successful open ORs reservation. Foreground refill failures latch
 * last_error while service returns zero; counters wrap.
 */
extern int snd_ztr_last_error;

/* The resident tables, page-aligned.  The divisor table splits into a
 * lo page and the following hi page (`ld l,note / ld e,(hl) /
 * inc h / ld d,(hl)`); the loudness page holds base<<4|macro ->
 * base*macro/15; the instrument page holds one 16-byte entry per
 * number, its macro offsets remapped into the resident macro area. */
/**
 * Resident ZTR table/page identities assigned by ztr_publish_pages. Target eleven-page area
 * contains core, companion, five macro slots, divisor low/high, loudness and instruments; host
 * branch supplies scratch and zero page identities. Static storage remains library-owned, no
 * view/heap ownership.
 */
extern uint8_t snd_ztr_core_page;    /* 16 x 16-byte channel records */
/**
 * Resident ZTR table/page identities assigned by ztr_publish_pages. Target eleven-page area
 * contains core, companion, five macro slots, divisor low/high, loudness and instruments; host
 * branch supplies scratch and zero page identities. Static storage remains library-owned, no
 * view/heap ownership.
 */
extern uint8_t snd_ztr_core2_page;   /* the effect/notation half     */
/**
 * Resident ZTR table/page identities assigned by ztr_publish_pages. Target eleven-page area
 * contains core, companion, five macro slots, divisor low/high, loudness and instruments; host
 * branch supplies scratch and zero page identities. Static storage remains library-owned, no
 * view/heap ownership.
 */
extern uint8_t snd_ztr_macro_page[SND_ZTR_MACRO_SLOTS];
/**
 * Resident ZTR table/page identities assigned by ztr_publish_pages. Target eleven-page area
 * contains core, companion, five macro slots, divisor low/high, loudness and instruments; host
 * branch supplies scratch and zero page identities. Static storage remains library-owned, no
 * view/heap ownership.
 */
extern uint8_t snd_ztr_div_lo_page;  /* the hi page follows          */
/**
 * Resident ZTR table/page identities assigned by ztr_publish_pages. Target eleven-page area
 * contains core, companion, five macro slots, divisor low/high, loudness and instruments; host
 * branch supplies scratch and zero page identities. Static storage remains library-owned, no
 * view/heap ownership.
 */
extern uint8_t snd_ztr_loud_page;
/**
 * Resident ZTR table/page identities assigned by ztr_publish_pages. Target eleven-page area
 * contains core, companion, five macro slots, divisor low/high, loudness and instruments; host
 * branch supplies scratch and zero page identities. Static storage remains library-owned, no
 * view/heap ownership.
 */
extern uint8_t snd_ztr_instr_page;
/**
 * Resident ZTR table/page identities assigned by ztr_publish_pages. Target eleven-page area
 * contains core, companion, five macro slots, divisor low/high, loudness and instruments; host
 * branch supplies scratch and zero page identities. Static storage remains library-owned, no
 * view/heap ownership.
 */
extern uint16_t snd_ztr_macro_base;  /* the resident macro data     */

/* Assembly entry points the C members use (snd_ztr_dec.asm). */
/**
 * @brief Run only PLAYING; choose direct fast path, take first-tick row, fuse channel
 * effect/macro/render then advance row tick and final DONE latch. Exit: AF/BC/DE/HL modified.
 * UNDERRUN is inert until foreground resume; stream/source structure is trusted.
 */
void snd_ztr_tick(void);             /* one playback tick           */
/**
 * @brief Walk mask low-to-high, emit attenuation15 and update channel cache. Entry: initialized
 * descriptors/core and mask; Exit: AF/BC/DE/HL modified. Output primitive can clobber B before
 * channel cache index is rederived, so caller cannot infer cache correctness from intended loop
 * index alone.
 */
void snd_ztr_mute(void);             /* the mask's voices to atten 15 */
/**
 * @brief Walk selected channels, dirty active full output or inactive volume and render held
 * state. Exit: AF/BC/DE/HL modified; does not restart clock or fetch missing order. Preserves
 * traversal words around render calls.
 */
void snd_ztr_restore(void);          /* re-render from the held state */
/**
 * @brief Clear end latch, two core pages and five macro pages, then initialize per-channel
 * notes/instruments, volumes, dirty fields and caches. Exit: AF/BC/DE/HL modified. Requires
 * published aligned pages and quiescent engine; does not itself clear song reservations.
 */
void snd_ztr_reset_channels(void);   /* clear the engine's channels  */

/* The engine's channel-state layout (snd_ztr_dec.asm owns it; the
 * channel is page:(c << 4), field offsets below).  sndtest's ztrdump
 * mode reads it for the debug export. */
#define SND_ZTR_CHANNELS 16u

#define ZC_WORK        0u /* bit7 dirty-any, bits2-6 the macro slots */
#define ZC_DIRTY       1u
#define ZC_FLAGS       2u /* bit0 active, bit1 released, bit2 legato,
			   * bit3 notation arpeggio                  */
#define ZC_NOTE        3u
#define ZC_INSTRUMENT  4u
#define ZC_BASE_VOL    5u
#define ZC_MACRO_VOL   6u
#define ZC_EFFECT      7u
#define ZC_EFFECT_PARAM 8u
#define ZC_ARP_LO      9u
#define ZC_ARP_FLAGS   10u
#define ZC_PITCH_LO    11u
#define ZC_PITCH_HI    12u
#define ZC_DUTY        13u
#define ZC_PHASE       14u
#define ZC_ARP_HI      15u

/* The effect/notation half (the core2 page). */
#define ZC2_EFFECT_PHASE 0u
#define ZC2_NOT_ARP    1u
#define ZC2_NOT_PHASE  2u
#define ZC2_HAIR_RATE  3u
#define ZC2_HAIR_OFF   4u
#define ZC2_HAIR_CEIL  5u
/* The oracle's register cache, as channel fields (psg.c). */
#define ZC2_LAST_PER_LO 6u
#define ZC2_LAST_PER_HI 7u
#define ZC2_LAST_ATT   8u
#define ZC2_LAST_NOISE 9u

#define ZM_POS_LO      0u /* macro_position, an item index */
#define ZM_POS_HI      1u
#define ZM_TIMER       2u
#define ZM_DELAY       3u
#define ZM_MACRO_LO    4u
#define ZM_MACRO_HI    5u

#endif /* KOS_SND_PRIVATE_H */
