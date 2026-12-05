/* KonaOS libsnd: PCM samples through the DAC (user/sdk/snd).
 *
 * The C half of the PCM path: the KPCM header, the staging reads, a pass's
 * end and last page, and the control and status calls.  The samples reach
 * the DAC from snd_pcm_rt.asm, the real-time handler, which runs in the RT
 * region at the stream's rate; snd_pcm_dec.asm produces the whole pages
 * (codec 1's blocks decode there) and keeps the played count.
 * docs/snd-sdk.md section 12 has the design.
 *
 * Two buffers sit between the source and the DAC.  The caller's staging
 * buffer takes large reads (each read costs a command and a card access,
 * so fewer and larger is cheaper); the ring in the RT region (12 pages of
 * 256 samples) takes one decoded page at a time.  snd_pcm_service does at
 * most one read a call, then fills the ring from staging.
 */
#include "kos.h"
#include "kos/sound.h"
#include "snd_private.h"

/* The RT region's layout (snd_pcm_rt.asm keeps the same). */
#define PCM_RT_AT        ((uint8_t *)0xFC10u)
#define PCM_RT_END       0xFD00u
#define PCM_RD_LO        (*(volatile uint8_t *)0xFC12u)
#define PCM_RD_HI        (*(volatile uint8_t *)0xFC13u)
#define PCM_UNDER        ((volatile uint8_t *)0xFC04u)
#define PCM_DRAIN        ((volatile uint8_t *)0xFC06u)
#define PCM_RING_FIRST   0xF0u
#define PCM_RING_TOP     0xFCu        /* exclusive: the state page    */
#define PCM_STAGE_PAGES  4u           /* the RT-region staging buffer */
/* The ring's end: 12 pages, or 8 with the staging buffer in the RT
 * region above them.  The producer holds one page less. */
#define PCM_RING_END     snd_pcm_ring_end

#define PCM_HEADER_SIZE  512u
#define PCM_NAME_OFFSET  32u
#define PCM_BLOCK_MAX    257u         /* a codec 1 raw block       */
#define PCM_BLOCK_RAW    0u
#define PCM_BLOCK_DPCM4  1u

/**
 * Immutable assembly image/patch-address symbols borrowed by pcm_install for size/offset
 * arithmetic. They are not C object arrays with independent capacities; only installed FC10h
 * copy is mutable/runnable NMI code.
 */
extern const uint8_t snd_pcm_rt_image[];
/**
 * Immutable assembly image/patch-address symbols borrowed by pcm_install for size/offset
 * arithmetic. They are not C object arrays with independent capacities; only installed FC10h
 * copy is mutable/runnable NMI code.
 */
extern const uint8_t snd_pcm_rt_image_end[];
/**
 * Immutable assembly image/patch-address symbols borrowed by pcm_install for size/offset
 * arithmetic. They are not C object arrays with independent capacities; only installed FC10h
 * copy is mutable/runnable NMI code.
 */
extern const uint8_t snd_pcm_rt_rd[];
/**
 * Immutable assembly image/patch-address symbols borrowed by pcm_install for size/offset
 * arithmetic. They are not C object arrays with independent capacities; only installed FC10h
 * copy is mutable/runnable NMI code.
 */
extern const uint8_t snd_pcm_rt_out[];
/**
 * Immutable assembly image/patch-address symbols borrowed by pcm_install for size/offset
 * arithmetic. They are not C object arrays with independent capacities; only installed FC10h
 * copy is mutable/runnable NMI code.
 */
extern const uint8_t snd_pcm_rt_wr[];
/**
 * Immutable assembly image/patch-address symbols borrowed by pcm_install for size/offset
 * arithmetic. They are not C object arrays with independent capacities; only installed FC10h
 * copy is mutable/runnable NMI code.
 */
extern const uint8_t snd_pcm_rt_end[];
/**
 * Decode exactly256 samples from high-nibble-first trusted DPCM4 body. Entry: HL=body, preceding
 * length byte readable, DE=page with E0. Exit: predictor updated, AF/BC/DE/HL modified.
 * Length127 selects escape-free unrolled loop; other lengths decode escapes without validating
 * source extent.
 */
void snd_pcm_dpcm4(const uint8_t *src, uint8_t *page);
/**
 * Fill available common ring pages while staging has complete blocks and at least256 samples
 * remain. Entry: installed handler operands, valid staging codec data. Exit: A=0 only when ring
 * full, A=1 for C fallback/end/read needs; AF/BC/DE/HL modified. Sample bytes and remaining/head
 * state precede atomic write-page publication.
 */
uint8_t snd_pcm_pages(void);
/**
 * Accumulate consumer page movement and widened replay-byte deltas into report. Entry: installed
 * common ring and frequent foreground observations (before full ring/replay counter wrap). Exit:
 * AF/BC/DE/HL modified; counters wrap and live rd bytes are not one atomic16-bit snapshot.
 */
void snd_pcm_count(void);
/**
 * Compact unread staging below its source, compute whole512-byte room capped by payload, then
 * count nonzero request. Entry: valid staging head<=tail<=capacity. Exit: DE=request bytes or0;
 * AF/BC/HL modified. Avoid zero-count LDIR and preserve remaining staged bytes.
 */
uint16_t snd_pcm_want(void);
/**
 * Account a trusted positive reader count. Entry: HL=got<=request and unread extent; Exit:
 * staging tail/cursor advance and unread decreases, AF/DE/HL modified. No bounds validation or
 * buffer copy here.
 */
void snd_pcm_got(uint16_t got);

/* snd_pcm_dec.asm's predictor: the last sample decoded. */
/**
 * Producer-owned last decoded unsigned sample, initialized128 on each payload rewind. Raw/DPCM
 * decode advances it; NMI reads ring samples, never this predictor.
 */
uint8_t snd_pcm_pred;

/**
 * Foreground singleton PCM control: state gates lifecycle, flags persist from play attempt, DAC
 * is provider port, rt_open tracks local acquired route/hold, gap configures next play, pcm_card
 * owns only a stream-exclusive handle, reader is a borrowed copy. Ignored close errors can
 * diverge local state from acknowledged cleanup.
 */
static uint8_t pcm_state;
/**
 * Foreground singleton PCM control: state gates lifecycle, flags persist from play attempt, DAC
 * is provider port, rt_open tracks local acquired route/hold, gap configures next play, pcm_card
 * owns only a stream-exclusive handle, reader is a borrowed copy. Ignored close errors can
 * diverge local state from acknowledged cleanup.
 */
static uint8_t pcm_flags;
/**
 * Foreground singleton PCM control: state gates lifecycle, flags persist from play attempt, DAC
 * is provider port, rt_open tracks local acquired route/hold, gap configures next play, pcm_card
 * owns only a stream-exclusive handle, reader is a borrowed copy. Ignored close errors can
 * diverge local state from acknowledged cleanup.
 */
static uint8_t pcm_dac;
/**
 * Foreground singleton PCM control: state gates lifecycle, flags persist from play attempt, DAC
 * is provider port, rt_open tracks local acquired route/hold, gap configures next play, pcm_card
 * owns only a stream-exclusive handle, reader is a borrowed copy. Ignored close errors can
 * diverge local state from acknowledged cleanup.
 */
static uint8_t pcm_rt_open;
/**
 * Foreground latch set after publishing closing midpoint page; counter redirects replay deltas
 * into drain once set. Not proof that hardware has consumed the closing page.
 */
uint8_t snd_pcm_closed;               /* the closing silence page is in */
/**
 * Foreground singleton PCM control: state gates lifecycle, flags persist from play attempt, DAC
 * is provider port, rt_open tracks local acquired route/hold, gap configures next play, pcm_card
 * owns only a stream-exclusive handle, reader is a borrowed copy. Ignored close errors can
 * diverge local state from acknowledged cleanup.
 */
static int pcm_card;                  /* the card handle PCM holds, or 0 */
/**
 * Foreground singleton PCM control: state gates lifecycle, flags persist from play attempt, DAC
 * is provider port, rt_open tracks local acquired route/hold, gap configures next play, pcm_card
 * owns only a stream-exclusive handle, reader is a borrowed copy. Ignored close errors can
 * diverge local state from acknowledged cleanup.
 */
static kos_reader_t pcm_reader;
/**
 * Foreground singleton PCM control: state gates lifecycle, flags persist from play attempt, DAC
 * is provider port, rt_open tracks local acquired route/hold, gap configures next play, pcm_card
 * owns only a stream-exclusive handle, reader is a borrowed copy. Ignored close errors can
 * diverge local state from acknowledged cleanup.
 */
static uint8_t pcm_gap;               /* 0: SND_PCM_GAP_US */

/* The producer's and the counter's state, which snd_pcm_dec.asm's
 * snd_pcm_pages and snd_pcm_count share (their layout is fixed there:
 * the codec first in snd_pcm_hdr, snd_pcm_report a struct
 * snd_pcm_status).  The header's fields; the name stays in the stream
 * (snd_pcm_get_info reads it back), so it costs the program no memory. */
/**
 * Private parsed KPCM scalar record, shared by exact field order with assembly decoder.
 * codec/rate/samples/payload may change during failed open; name remains in source. Not the
 * serialized512-byte header; foreground owns writes.
 */
struct {
	uint8_t codec;
	uint16_t rate;
	uint32_t samples;
	uint32_t payload;
/**
 * Private native parsed KPCM scalar layout shared with decoder: codec first,
 * rate/samples/payload follow. Header reads can partially update fields before open refusal;
 * name stays in source and is reread. Not serialized as this struct.
 */
} snd_pcm_hdr;
/**
 * Installed common ring geometry: exclusive end pageFC orF8, and pointer to one-byte producer
 * operand in handler. Foreground writes producer only after sample page completion; consumer rd
 * operand is NMI-owned. Query-before-write is not RT acquisition.
 */
uint8_t snd_pcm_ring_end;             /* the ring's exclusive end page  */
/**
 * Installed common ring geometry: exclusive end pageFC orF8, and pointer to one-byte producer
 * operand in handler. Foreground writes producer only after sample page completion; consumer rd
 * operand is NMI-owned. Query-before-write is not RT acquisition.
 */
volatile uint8_t *snd_pcm_wr;         /* the handler's wr operand       */
/**
 * Borrowed external or common RT staging storage; head<=tail<=size delimit unread encoded bytes.
 * Foreground compacts before bounded reads. Caller retains external buffer resident/exclusive
 * until close; default staging needs serialized RT ownership.
 */
uint8_t *snd_pcm_stage;
/**
 * Borrowed external or common RT staging storage; head<=tail<=size delimit unread encoded bytes.
 * Foreground compacts before bounded reads. Caller retains external buffer resident/exclusive
 * until close; default staging needs serialized RT ownership.
 */
uint16_t snd_pcm_stage_size;
/**
 * Borrowed external or common RT staging storage; head<=tail<=size delimit unread encoded bytes.
 * Foreground compacts before bounded reads. Caller retains external buffer resident/exclusive
 * until close; default staging needs serialized RT ownership.
 */
uint16_t snd_pcm_head;                /* staging: next byte to use      */
/**
 * Borrowed external or common RT staging storage; head<=tail<=size delimit unread encoded bytes.
 * Foreground compacts before bounded reads. Caller retains external buffer resident/exclusive
 * until close; default staging needs serialized RT ownership.
 */
uint16_t snd_pcm_tail;                /* staging: end of the data       */
/**
 * Foreground pass debt: remaining decoded samples, next absolute source offset and unread
 * payload bytes. Rewind resets from parsed header; successful trusted reader counts advance
 * cursor/decrease unread. Early zero read discards unread debt and ends stream.
 */
uint32_t snd_pcm_left;                /* samples this pass still owes   */
/**
 * Foreground pass debt: remaining decoded samples, next absolute source offset and unread
 * payload bytes. Rewind resets from parsed header; successful trusted reader counts advance
 * cursor/decrease unread. Early zero read discards unread debt and ends stream.
 */
uint32_t snd_pcm_cursor;              /* the source offset to read next */
/**
 * Foreground pass debt: remaining decoded samples, next absolute source offset and unread
 * payload bytes. Rewind resets from parsed header; successful trusted reader counts advance
 * cursor/decrease unread. Early zero read discards unread debt and ends stream.
 */
uint32_t snd_pcm_unread;              /* payload bytes not yet read     */
/**
 * Foreground counter/report state shared with decoder offsets. Observations must occur before
 * ring/replay wraps to avoid lost deltas; live consumer low/high bytes are not an atomic multi-
 * byte snapshot. Closing replays count drain rather than underruns.
 */
struct snd_pcm_status snd_pcm_report;
/**
 * Foreground counter/report state shared with decoder offsets. Observations must occur before
 * ring/replay wraps to avoid lost deltas; live consumer low/high bytes are not an atomic multi-
 * byte snapshot. Closing replays count drain rather than underruns.
 */
uint8_t snd_pcm_seen_rd;              /* rd's page at the last count    */
/**
 * Foreground counter/report state shared with decoder offsets. Observations must occur before
 * ring/replay wraps to avoid lost deltas; live consumer low/high bytes are not an atomic multi-
 * byte snapshot. Closing replays count drain rather than underruns.
 */
uint16_t snd_pcm_seen_under;
/**
 * Foreground counter/report state shared with decoder offsets. Observations must occur before
 * ring/replay wraps to avoid lost deltas; live consumer low/high bytes are not an atomic multi-
 * byte snapshot. Closing replays count drain rather than underruns.
 */
uint32_t snd_pcm_pages_played;        /* pages the handler moved past   */

/**
 * @brief Decode two readable little-endian bytes; pointer extent is a caller obligation.
 */
static uint16_t pcm_u16(const uint8_t *at)
{
	return (uint16_t)((uint16_t)at[0] | ((uint16_t)at[1] << 8));
}

/**
 * @brief Decode four readable little-endian bytes without alignment requirements; pointer extent
 * is a caller obligation.
 */
static uint32_t pcm_u32(const uint8_t *at)
{
	return (uint32_t)at[0] | ((uint32_t)at[1] << 8) |
	       ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

/* The next ring page is in place: publish it (one byte). */
/**
 * @brief Advance the producer page with ring-end wrap after sample bytes are complete. The
 * single-byte store publishes to the NMI consumer; caller owns free-page admission.
 */
static void pcm_publish(void)
{
	uint8_t wr = (uint8_t)(*snd_pcm_wr + 1u);

	if (wr == PCM_RING_END) {
		wr = PCM_RING_FIRST;
	}
	*snd_pcm_wr = wr;
}

/**
 * @brief Return the common-memory page named by the handler's producer operand. Caller must have
 * installed the image and established a free page.
 */
static uint8_t *pcm_page(void)
{
	return (uint8_t *)((uint16_t)*snd_pcm_wr << 8);
}

/* Restart the payload: the next pass, from its first byte. */
/**
 * @brief Reset payload cursor, remaining samples/bytes, staging indices and predictor for
 * another pass. Does not reset played counters, loop count, ring contents or closing flag.
 */
static void pcm_rewind(void)
{
	snd_pcm_cursor = PCM_HEADER_SIZE;
	snd_pcm_unread = snd_pcm_hdr.payload;
	snd_pcm_left = snd_pcm_hdr.samples;
	snd_pcm_head = 0u;
	snd_pcm_tail = 0u;
	snd_pcm_pred = 0x80u;
}

/* One read into staging: what fits, in whole read units, never past the
 * payload (snd_pcm_want moves staging's rest to its start and sizes it;
 * snd_pcm_got steps the offsets).  1 when it read, 0 when there was
 * nothing to read, or the reader's error. */
/**
 * @brief Request at most the compacted staging capacity from the borrowed reader. Propagate
 * negative errors with partial callback bytes retained; zero marks unread exhausted. Positive
 * counts are trusted to fit the request before snd_pcm_got advances state.
 */
static int pcm_read(void)
{
	uint16_t want = snd_pcm_want();
	int got;

	if (want == 0u) {
		return 0;
	}
	got = pcm_reader.read_at(pcm_reader.context, snd_pcm_cursor,
				 snd_pcm_stage + snd_pcm_tail, want);
	if (got < 0) {
		return got;
	}
	if (got == 0) {
		snd_pcm_unread = 0u;    /* the source ended early */
		return 0;
	}
	snd_pcm_got((uint16_t)got);
	return 1;
}

/* The bytes the next page needs from staging, or 0 when staging holds
 * them already. */
/**
 * @brief Return zero when staging contains a complete next page/block, otherwise its required
 * total bytes. DPCM block length is taken from staging metadata; this is not full codec
 * validation.
 */
static uint16_t pcm_need(void)
{
	uint16_t have = (uint16_t)(snd_pcm_tail - snd_pcm_head);
	uint16_t need;

	if (snd_pcm_hdr.codec == SND_PCM_CODEC_U8) {
		need = snd_pcm_left < 256u ? (uint16_t)snd_pcm_left : 256u;
	} else if (have < 2u) {
		need = 2u;
	} else if (snd_pcm_stage[snd_pcm_head] == PCM_BLOCK_RAW) {
		need = PCM_BLOCK_MAX;
	} else {
		need = (uint16_t)(snd_pcm_stage[snd_pcm_head + 1u] + 3u);
	}
	return have >= need ? 0u : need;
}

/* One page from staging into the ring (pcm_need said it is all there).
 * 0, or -KOS_EIO for a block of no known kind. */
/**
 * @brief Decode/copy one complete staged page, hold the last sample across a short final page,
 * decrement owed samples and publish only after writes. Unknown block kind returns EIO before
 * publication. Caller proves complete, valid codec blocks and a nonzero remaining sample count.
 */
static int pcm_produce(void)
{
	uint8_t *page = pcm_page();
	const uint8_t *at = snd_pcm_stage + snd_pcm_head;
	uint16_t n = snd_pcm_left < 256u ? (uint16_t)snd_pcm_left : 256u;

	if (snd_pcm_hdr.codec == SND_PCM_CODEC_U8) {
		memcpy(page, at, n);
		snd_pcm_head = (uint16_t)(snd_pcm_head + n);
	} else if (at[0] == PCM_BLOCK_RAW) {
		memcpy(page, at + 1, 256u);
		snd_pcm_head = (uint16_t)(snd_pcm_head + PCM_BLOCK_MAX);
	} else if (at[0] == PCM_BLOCK_DPCM4) {
		snd_pcm_dpcm4(at + 2, page);
		snd_pcm_head = (uint16_t)(snd_pcm_head + at[1] + 3u);
	} else {
		return -KOS_EIO;
	}
	if (n < 256u) {
		/* The stream's last page: its final sample holds. */
		memset(page + n, page[n - 1u], (uint16_t)(256u - n));
	}
	if (snd_pcm_hdr.codec != SND_PCM_CODEC_U8) {
		snd_pcm_pred = page[255];
	}
	snd_pcm_left -= n;
	pcm_publish();
	return 0;
}

/* The stream's end: one page of the midpoint, which the handler plays on
 * (the drain) until the clock stops. */
/**
 * @brief Publish a midpoint silence page, update counters and latch closed. Caller already owns
 * a free ring page; the NMI later repeats this page until foreground stops the clock.
 */
static void pcm_close_stream(void)
{
	memset(pcm_page(), 0x80u, 256u);
	pcm_publish();
	snd_pcm_count();
	snd_pcm_closed = 1u;
}

/* Fill the ring: up to `reads` source reads.  0, or an error. */
/**
 * @brief Produce pages while ring space remains, loop or publish closing silence at pass end,
 * and spend at most reads callback attempts. Read/block errors preserve already published pages
 * and staging progress; a truncated payload becomes stream end rather than EIO here.
 * Implementation walkthrough:
 * 1. Drain whole staged pages under free-page admission.
 * 2. At pass end rewind loop or publish drain silence.
 * 3. Spend bounded read attempts or finish truncated payload.
 * 4. Produce remaining short page; retain earlier publication on error.
 */
static int pcm_fill(uint8_t reads)
{
	int result;

	/* snd_pcm_pages produces the whole pages staging holds, and is 0
	 * when the ring is full; the rest of a pass is here. */
	/* Phase 1: Drain whole staged pages under free-page admission. */
	while (snd_pcm_closed == 0u && snd_pcm_pages() != 0u) {
	/* Phase 2: At pass end rewind loop or publish drain silence. */
		if (snd_pcm_left == 0u) {
			if ((pcm_flags & SND_PCM_LOOP) != 0u &&
			    snd_pcm_hdr.samples != 0u) {
				pcm_rewind();
				++snd_pcm_report.loops;
				continue;
			}
			pcm_close_stream();
			break;
		}
	/* Phase 3: Spend bounded read attempts or finish truncated payload. */
		if (pcm_need() != 0u) {
			if (snd_pcm_unread == 0u) {
				/* The source ended inside the stream: what is
				 * there plays, then the end. */
				snd_pcm_left = 0u;
				continue;
			}
			if (reads == 0u) {
				break;
			}
			--reads;
			result = pcm_read();
			if (result < 0) {
				return result;
			}
			continue;
		}
	/* Phase 4: Produce remaining short page; retain earlier publication on error. */
		result = pcm_produce();
		if (result < 0) {
			return result;
		}
	}
	return 0;
}

/**
 * @brief Record error, attempt stop and set ERROR regardless of ignored shutdown status.
 * Published samples and caller buffer changes are not rolled back.
 */
static void pcm_fail(int error)
{
	snd_pcm_report.last_error = error;
	(void)snd_pcm_stop();
	pcm_state = SND_PCM_ERROR;
}

/**
 * @brief Validate KPCM metadata using borrowed source and staging buffer, borrowing the session
 * card or acquiring an exclusive handle. Nonnull buffer needs at least 1024 bytes; NULL uses
 * common RT staging after an ownership query. EBUSY rejects live PCM/foreign RT, bind errors
 * propagate, invalid format EINVAL, unavailable type ENODEV, info failure EIO, unsupported
 * codec/DAC ENOTSUP, reader errors propagate. Refusal attempts release of a PCM-owned card only,
 * ignoring release status; header reads and private parsed fields can already change.
 * Implementation walkthrough:
 * 1. Validate lifecycle/source and select staging layout.
 * 2. Borrow session card or acquire stream-owned card.
 * 3. Read and validate header using borrowed staging.
 * 4. Publish successful stream state after all header checks.
 * 5. Release only stream-owned card best-effort; private/header writes persist.
 */
int snd_pcm_open(const kos_reader_t *source, void *buffer, uint16_t size)
{
	struct ksound_info card;
	uint8_t *raw;
	uint8_t i;
	int handle;
	int result;

	/* Phase 1: Validate lifecycle/source and select staging layout. */
	if (pcm_state != SND_PCM_IDLE) {
		return -KOS_EBUSY;
	}
	if (source == (const kos_reader_t *)0 ||
	    source->read_at == (kos_read_at_fn)0 ||
	    (buffer != (void *)0 && size < SND_PCM_STAGE_MIN)) {
		return -KOS_EINVAL;
	}
	snd_pcm_ring_end = PCM_RING_TOP;
	if (buffer == (void *)0) {
		/* Stage in the RT region, above a smaller ring: the region is
		 * not ours to write while another program holds it. */
		struct kos_rt_info rt;

		if (rt_info(&rt) < 0 || rt.held == KOS_RT_OTHER) {
			return -KOS_EBUSY;
		}
		snd_pcm_ring_end = (uint8_t)(PCM_RING_TOP - PCM_STAGE_PAGES);
		buffer = (void *)((uint16_t)snd_pcm_ring_end << 8);
		size = (uint16_t)PCM_STAGE_PAGES << 8;
	}
	/* The session's card, or the card held for the stream alone. */
	/* Phase 2: Borrow session card or acquire stream-owned card. */
	pcm_card = 0;
	handle = snd_handle;
	if (handle == 0) {
		unsigned char type = 0u;

		handle = bind("/dev/sound", KOS_BIND_EXCLUSIVE, &type);
		if (handle < 0) {
			return handle;
		}
		pcm_card = handle;
		if (type != KOS_TYPE_SOUND) {
			result = -KOS_ENODEV;
			goto refuse;
		}
	}
	if (sound_info(handle, &card) < 0) {
		result = -KOS_EIO;
		goto refuse;
	}
	if ((card.flags & (KSOUND_CAP_DIRECT_IO | KSOUND_CAP_DAC)) !=
	    (KSOUND_CAP_DIRECT_IO | KSOUND_CAP_DAC) || card.dac_port == 0u) {
		result = -KOS_ENOTSUP;
		goto refuse;
	}
	/* The header goes through the staging buffer. */
	/* Phase 3: Read and validate header using borrowed staging. */
	raw = (uint8_t *)buffer;
	result = -KOS_EINVAL;
	if (source->size < PCM_HEADER_SIZE) {
		goto refuse;
	}
	result = kos_reader_read_full(source, 0u, raw, PCM_HEADER_SIZE);
	if (result < 0) {
		goto refuse;
	}
	result = -KOS_EINVAL;
	if (raw[0] != 'K' || raw[1] != 'P' || raw[2] != 'C' ||
	    raw[3] != 'M' || raw[4] != 1u || raw[6] != 1u || raw[7] != 8u) {
		goto refuse;
	}
	if (raw[5] != SND_PCM_CODEC_U8 && raw[5] != SND_PCM_CODEC_DPCM4) {
		result = -KOS_ENOTSUP;
		goto refuse;
	}
	snd_pcm_hdr.codec = raw[5];
	{
		uint32_t rate = pcm_u32(raw + 8);

		if (rate < SND_PCM_RATE_MIN || rate > SND_PCM_RATE_MAX) {
			goto refuse;
		}
		snd_pcm_hdr.rate = (uint16_t)rate;
	}
	snd_pcm_hdr.samples = pcm_u32(raw + 12);
	snd_pcm_hdr.payload = pcm_u32(raw + 16);
	if (pcm_u32(raw + 20) != (uint32_t)PCM_HEADER_SIZE ||
	    pcm_u16(raw + 24) != PCM_HEADER_SIZE ||
	    (snd_pcm_hdr.codec == SND_PCM_CODEC_U8 &&
	     snd_pcm_hdr.payload != snd_pcm_hdr.samples) ||
	    snd_pcm_hdr.payload > source->size - PCM_HEADER_SIZE) {
		goto refuse;
	}
	for (i = 0u; i < SND_PCM_NAME_SIZE; ++i) {
		if (raw[PCM_NAME_OFFSET + i] == 0u) {
			break;
		}
	}
	if (i == SND_PCM_NAME_SIZE) {
		goto refuse;
	}

	/* Phase 4: Publish successful stream state after all header checks. */
	pcm_reader = *source;
	snd_pcm_stage = raw;
	snd_pcm_stage_size = size;
	pcm_dac = card.dac_port;
	pcm_flags = 0u;
	pcm_rt_open = 0u;
	memset(&snd_pcm_report, 0, sizeof(snd_pcm_report));
	pcm_rewind();
	pcm_state = SND_PCM_OPEN;
	snd_pcm_report.state = SND_PCM_OPEN;
	snd_pcm_closer = snd_pcm_close;
	return 0;

	/* Phase 5: Release only stream-owned card best-effort; private/header writes persist. */
refuse:
	if (pcm_card != 0) {
		(void)sound_close(pcm_card);
		pcm_card = 0;
	}
	return result;
}

/**
 * @brief Copy parsed scalar metadata then reread the name into nonnull out. EINVAL rejects
 * IDLE/null; reader failure leaves scalar output and possibly partial name bytes. Successful
 * name output is forced NUL-terminated.
 */
int snd_pcm_get_info(struct snd_pcm_info *out)
{
	int result;

	if (out == (struct snd_pcm_info *)0 || pcm_state == SND_PCM_IDLE) {
		return -KOS_EINVAL;
	}
	out->codec = snd_pcm_hdr.codec;
	out->rate = snd_pcm_hdr.rate;
	out->samples = snd_pcm_hdr.samples;
	out->payload = snd_pcm_hdr.payload;
	result = kos_reader_read_full(&pcm_reader, PCM_NAME_OFFSET, out->name,
				      SND_PCM_NAME_SIZE);
	if (result < 0) {
		return result;
	}
	out->name[SND_PCM_NAME_SIZE - 1u] = '\0';   /* open found its NUL */
	return 0;
}

/* The handler into the RT region and the ring empty, before the first
 * fill.  -KOS_EBUSY while another program holds the RT interrupt (its
 * region is not ours to write). */
/**
 * @brief Check RT ownership and image bounds, copy/patch the handler, initialize
 * consumer/producer pointers and counters. EBUSY includes failed ownership query; EINVAL rejects
 * image mismatch. Query is not an RT reservation: caller must prevent a competing owner before
 * prepare writes common memory.
 * Implementation walkthrough:
 * 1. Check ownership/image before common-memory writes; query does not reserve.
 * 2. Copy and patch executable operands before use.
 * 3. Initialize ring/report observation state with clock quiescent.
 */
static int pcm_install(void)
{
	struct kos_rt_info rt;
	uint16_t size = (uint16_t)(snd_pcm_rt_image_end - snd_pcm_rt_image);

	/* Phase 1: Check ownership/image before common-memory writes; query does not reserve. */
	if (rt_info(&rt) < 0 || rt.held == KOS_RT_OTHER) {
		return -KOS_EBUSY;
	}
	if ((uint16_t)PCM_RT_AT + size > PCM_RT_END ||
	    snd_pcm_rt_rd - snd_pcm_rt_image != 1) {
		return -KOS_EINVAL;
	}
	/* Phase 2: Copy and patch executable operands before use. */
	memcpy(PCM_RT_AT, snd_pcm_rt_image, size);
	PCM_RT_AT[(uint16_t)(snd_pcm_rt_out - snd_pcm_rt_image) + 1u] = pcm_dac;
	snd_pcm_wr = PCM_RT_AT + (uint16_t)(snd_pcm_rt_wr - snd_pcm_rt_image) + 1u;
	PCM_RD_LO = 0u;
	PCM_RD_HI = PCM_RING_FIRST;
	*snd_pcm_wr = PCM_RING_FIRST;
	PCM_RT_AT[(uint16_t)(snd_pcm_rt_end - snd_pcm_rt_image) + 1u] =
		snd_pcm_ring_end;
	memset((void *)PCM_UNDER, 0, 4u);   /* replay byte, foreground high byte and drain word */
	/* Phase 3: Initialize ring/report observation state with clock quiescent. */
	snd_pcm_seen_rd = PCM_RING_FIRST;
	snd_pcm_seen_under = 0u;
	snd_pcm_pages_played = 0u;
	snd_pcm_closed = 0u;
	return 0;
}

/**
 * @brief Return zero if READY, otherwise require OPEN, install handler and fill with a finite
 * 255-read allowance. Errors retain common-memory/staging effects; fill failure records
 * last_error and ERROR without acquiring the RT clock. READY need not mean an entire long source
 * was read.
 * Implementation walkthrough:
 * 1. Gate idempotent READY versus OPEN.
 * 2. Install common handler before producing pages.
 * 3. Fill at most255 reads; errors retain prepared bytes and set ERROR.
 */
int snd_pcm_prepare(void)
{
	int result;

	/* Phase 1: Gate idempotent READY versus OPEN. */
	if (pcm_state == SND_PCM_READY) {
		return 0;
	}
	if (pcm_state != SND_PCM_OPEN) {
		return -KOS_EINVAL;
	}
	/* Phase 2: Install common handler before producing pages. */
	result = pcm_install();
	if (result < 0) {
		return result;
	}
	/* Phase 3: Fill at most255 reads; errors retain prepared bytes and set ERROR. */
	result = pcm_fill(0xFFu);
	if (result < 0) {
		snd_pcm_report.last_error = result;
		pcm_state = SND_PCM_ERROR;
		return result;
	}
	pcm_state = SND_PCM_READY;
	return 0;
}

/**
 * @brief Store flags before preparation, request configured lane gap (ignoring rt_gap result),
 * then acquire/start RT at header rate. Prepare/rt_open errors propagate with prior preparation
 * retained; only successful rt_open publishes PLAYING and pcm_rt_open.
 * Implementation walkthrough:
 * 1. Publish flags before implicit prepare.
 * 2. Attempt gap configuration before acquiring clock.
 * 3. Publish live state only after rt_open succeeds.
 */
int snd_pcm_play(uint8_t flags)
{
	int result;

	/* Phase 1: Publish flags before implicit prepare. */
	pcm_flags = flags;
	result = snd_pcm_prepare();
	if (result < 0) {
		return result;
	}
	/* Phase 2: Attempt gap configuration before acquiring clock. */
	(void)rt_gap(pcm_gap != 0u ? pcm_gap : SND_PCM_GAP_US);
	result = rt_open(PCM_RT_AT, snd_pcm_hdr.rate);
	if (result < 0) {
		return result;
	}
	/* Phase 3: Publish live state only after rt_open succeeds. */
	pcm_rt_open = 1u;
	pcm_state = SND_PCM_PLAYING;
	return 0;
}

/**
 * @brief Store nonzero microseconds for the next play; EINVAL rejects zero. No live clock
 * command or session requirement occurs here.
 */
int snd_pcm_set_gap(uint8_t us)
{
	if (us == 0u) {
		return -KOS_EINVAL;
	}
	pcm_gap = us;
	return 0;
}

/**
 * @brief While PLAYING, sample counters, stop after observed closing-page drain, or fill with at
 * most one source read. Other states return unchanged. Fill error stops and latches ERROR,
 * returning the negative error once; later calls return state.
 */
int snd_pcm_service(void)
{
	int result;

	if (pcm_state != SND_PCM_PLAYING) {
		return pcm_state;
	}
	snd_pcm_count();
	if (snd_pcm_closed != 0u) {
		if (((uint16_t)PCM_DRAIN[0] | ((uint16_t)PCM_DRAIN[1] << 8)) != 0u) {
			(void)snd_pcm_stop();     /* the end has played */
		}
		return pcm_state;
	}
	result = pcm_fill(1u);
	if (result < 0) {
		pcm_fail(result);
		return result;
	}
	return pcm_state;
}

/* Glide the DAC from `from` to the midpoint rather than step to it. */
/* Glide the DAC from `from` to `to` rather than step there: about 250 us a
 * step, so a full half-scale glide (128 steps) is a 30 ms fade, not a
 * click. */
#define PCM_GLIDE_SPIN 64u

/**
 * @brief Step DAC by one unsigned level until to, spinning a fixed volatile loop after each
 * output. Caller owns stopped-clock DAC access; no measured wall-time guarantee or error return
 * is established.
 */
static void pcm_glide(uint8_t from, uint8_t to)
{
	while (from != to) {
		volatile uint8_t spin;

		from = (uint8_t)(from < to ? from + 1u : from - 1u);
		sound_out(pcm_dac, from);
		for (spin = 0u; spin < PCM_GLIDE_SPIN; ++spin) {
		}
	}
}

/* The last sample the DAC took (the clock is stopped). */
/**
 * @brief Read the sample immediately preceding the next consumer pointer, wrapping to the ring's
 * last page. Caller has stopped the RT clock so the two-byte pointer snapshot is stable.
 */
static uint8_t pcm_last(void)
{
	uint8_t lo = PCM_RD_LO;
	uint8_t *at = (uint8_t *)(((uint16_t)PCM_RD_HI << 8) | lo);

	if (lo != 0u) {
		return at[-1];
	}
	return PCM_RD_HI == PCM_RING_FIRST
		? *(uint8_t *)(((uint16_t)PCM_RING_END << 8) - 1u)
		: at[-1];
}

/* Stop the RT interrupt and bring the DAC to its midpoint. */
/**
 * @brief Attempt rt_close, clear local open flag, count final progress and glide the last sample
 * to midpoint. Shutdown result is ignored; this sequence assumes the clock has stopped.
 */
static void pcm_halt(void)
{
	(void)rt_close();
	pcm_rt_open = 0u;
	snd_pcm_count();
	pcm_glide(pcm_last(), 0x80u);
}

/**
 * @brief Require PLAYING, stop the clock with rt_rate(0), then count/glide and publish PAUSED.
 * Rate error preserves PLAYING; RT route/hold stay owned on success and service performs no
 * refills while paused.
 * Implementation walkthrough:
 * 1. Require playing.
 * 2. Stop clock before stable sample observation/glide.
 * 3. Account/glide then publish PAUSED while RT stays held.
 */
int snd_pcm_pause(void)
{
	int result;

	/* Phase 1: Require playing. */
	if (pcm_state != SND_PCM_PLAYING) {
		return -KOS_EINVAL;
	}
	/* The clock stops; the interrupt and its handles stay held, so the
	 * resume needs no free handle. */
	/* Phase 2: Stop clock before stable sample observation/glide. */
	result = rt_rate(0u);
	if (result < 0) {
		return result;
	}
	/* Phase 3: Account/glide then publish PAUSED while RT stays held. */
	snd_pcm_count();
	pcm_glide(pcm_last(), 0x80u);
	pcm_state = SND_PCM_PAUSED;
	return 0;
}

/**
 * @brief Require PAUSED, glide to the next sample before restarting rate. Failed restart glides
 * back and retains PAUSED; success publishes PLAYING. Prior DAC effects survive refusal.
 * Implementation walkthrough:
 * 1. Require held paused state.
 * 2. Raise DAC toward next sample before rate restart.
 * 3. On restart failure glide back without publishing PLAYING.
 */
int snd_pcm_resume(void)
{
	int result;

	/* Phase 1: Require held paused state. */
	if (pcm_state != SND_PCM_PAUSED) {
		return -KOS_EINVAL;
	}
	/* Back up to the next sample from the midpoint, then the clock. */
	/* Phase 2: Raise DAC toward next sample before rate restart. */
	pcm_glide(0x80u, *(uint8_t *)(((uint16_t)PCM_RD_HI << 8) | PCM_RD_LO));
	result = rt_rate(snd_pcm_hdr.rate);
	/* Phase 3: On restart failure glide back without publishing PLAYING. */
	if (result < 0) {
		pcm_glide(*(uint8_t *)(((uint16_t)PCM_RD_HI << 8) | PCM_RD_LO),
			  0x80u);
		return result;
	}
	pcm_state = SND_PCM_PLAYING;
	return 0;
}

/**
 * @brief If locally open, attempt RT halt; convert PLAYING/READY/PAUSED to DONE and return zero.
 * Other states persist. Ignored RT close errors mean return zero is not acknowledged hardware
 * cleanup.
 */
int snd_pcm_stop(void)
{
	if (pcm_rt_open != 0u) {
		pcm_halt();
	}
	if (pcm_state == SND_PCM_PLAYING || pcm_state == SND_PCM_READY ||
	    pcm_state == SND_PCM_PAUSED) {
		pcm_state = SND_PCM_DONE;
	}
	return 0;
}

/**
 * @brief Clear the session closer, attempt stop, set IDLE, release a PCM-owned card best-effort
 * and forget reader/staging pointers. Caller retains reader resources and external buffer;
 * shared session card is not released here.
 * Implementation walkthrough:
 * 1. Remove session callback before cleanup.
 * 2. Attempt clock stop before card release.
 * 3. Forget borrowed pointers after best-effort owned-card cleanup.
 */
void snd_pcm_close(void)
{
	/* Phase 1: Remove session callback before cleanup. */
	snd_pcm_closer = (void (*)(void))0;
	/* Phase 2: Attempt clock stop before card release. */
	(void)snd_pcm_stop();
	pcm_state = SND_PCM_IDLE;
	if (pcm_card != 0) {
		(void)sound_close(pcm_card);   /* the release resets the card */
		pcm_card = 0;
	}
	/* Phase 3: Forget borrowed pointers after best-effort owned-card cleanup. */
	pcm_reader.context = (void *)0;
	pcm_reader.read_at = (kos_read_at_fn)0;
	snd_pcm_stage = (uint8_t *)0;
}

/**
 * @brief Copy current report into nonnull out, sampling counters first if RT is locally open.
 * EINVAL rejects null; snapshot counters can wrap and live multi-byte observations are not an
 * atomic NMI snapshot.
 */
int snd_pcm_get_status(struct snd_pcm_status *out)
{
	if (out == (struct snd_pcm_status *)0) {
		return -KOS_EINVAL;
	}
	if (pcm_rt_open != 0u) {
		snd_pcm_count();
	}
	snd_pcm_report.state = pcm_state;
	*out = snd_pcm_report;
	return 0;
}
