; -----------------------------------------------------------------------------
; libsnd: the PCM page producer and the DPCM4 block decoder
; (docs/snd-sdk.md section 12).
;
; uint8_t snd_pcm_pages(void);
;   Produces ring pages while the ring has room, the pass owes at least 256
;   samples and staging holds the next block whole: a u8 page or a raw
;   block copied, a DPCM4 block decoded; then snd_pcm_head steps past it,
;   snd_pcm_left drops by 256 and the page is published.  0 when the ring
;   is full, 1 when it stopped for anything else (the pass's last page,
;   the pass's end, a read, a block of no known kind), which snd_pcm.c's
;   fill loop handles.  About 620 T-states a page besides the copy or the
;   decode.  Clobbers AF, BC, DE, HL.
;
; void snd_pcm_count(void);
;   The played pages, from rd's moves since the last count (the ring holds
;   12 pages, and service runs far more often than 12 pages play), and the
;   handler's underrun count into snd_pcm_report's 32-bit totals.  A
;   replayed page does not move rd.  Clobbers AF, BC, DE, HL.
;
; uint16_t snd_pcm_want(void);
;   A read's setup: 0 when the payload is all read; else staging's rest
;   moves to its start (snd_pcm_head to 0) and the result is the room
;   behind it in whole 512-byte units, never past the payload (0 when no
;   unit fits).  A nonzero result counts the read in snd_pcm_report.
;   Clobbers AF, BC, DE, HL.
;
; void snd_pcm_got(uint16_t got);
;   HL = the bytes a read took: snd_pcm_tail and snd_pcm_cursor step
;   forward by them, snd_pcm_unread back.  Clobbers AF, DE, HL.
;
; void snd_pcm_dpcm4(const uint8_t *src, uint8_t *page);
;   HL = the block's nibble body, DE = a ring page (E = 0).  Decodes the
;   block's 256 samples into the page, starting from the predictor in
;   _snd_pcm_pred and leaving the last sample there.
;
; The body is a nibble stream, high nibble first.  A nibble n other than 8
; adds the delta (n XOR 8) - 8 (-7..+7) to the predictor; 8 is an escape:
; the next two nibbles, high then low, are the sample itself.  The decoder
; stops after 256 samples, so a body's padding nibble is never read.  A
; body of 128 bytes (its length byte, just before it, 127) holds 256
; nibbles and so no escape: it takes the unrolled loop, about 59 T-states
; a sample; any other body the escape-testing loop, about 90.
; Registers: C the predictor, B the current byte; clobbers AF, BC, DE, HL.
; -----------------------------------------------------------------------------

	.module snd_pcm_dec

	.globl _snd_pcm_dpcm4, _snd_pcm_pages, _snd_pcm_count
	.globl _snd_pcm_want, _snd_pcm_got
	.globl _snd_pcm_stage_size, _snd_pcm_cursor, _snd_pcm_unread
	.globl _snd_pcm_pred, _snd_pcm_hdr, _snd_pcm_ring_end, _snd_pcm_wr
	.globl _snd_pcm_stage, _snd_pcm_head, _snd_pcm_tail, _snd_pcm_left
	.globl _snd_pcm_report, _snd_pcm_seen_rd, _snd_pcm_seen_under
	.globl _snd_pcm_closed
	.globl _snd_pcm_pages_played

; The RT region (snd_pcm_rt.asm): rd's low and high bytes, the underruns.
PCM_RD_LO	= 0xFC12
PCM_RD_HI	= 0xFC13
PCM_UNDER	= 0xFC04
PCM_DRAIN	= 0xFC06
PCM_RING_FIRST	= 0xF0
; struct snd_pcm_status: state, played, underruns, ...
REP_PLAYED	= 1
REP_UNDER	= 5
REP_READS	= 11

	.area _CODE

; Routine: _snd_pcm_pages
; Purpose: Fill available common ring pages while staging has complete blocks and at least256
; samples remain. Entry: installed handler operands, valid staging codec data. Exit: A=0 only
; when ring full, A=1 for C fallback/end/read needs; AF/BC/DE/HL modified. Sample bytes and
; remaining/head state precede atomic write-page publication.
; Entry: installed handler operands, valid staging codec data.
; Exit: A=0 only when ring full, A=1 for C fallback/end/read needs; AF/BC/DE/HL modified.
; Preserves: IX, IY and alternate registers.
; Clobbers: AF, BC, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
; Implementation walkthrough:
; 1. Admit one free page, leaving an empty page between producer and consumer.
; 2. Require whole256-sample debt and complete staged block.
; 3. Account staging and decode/copy into unconsumed page.
; 4. Decrement sample debt before atomic producer-page publication; repeat.
_snd_pcm_pages::
; Phase 1: Admit one free page, leaving an empty page between producer and consumer.
pg_next:
	; The ring has room while the page after wr is not rd's.
	ld	hl,(_snd_pcm_wr)
	ld	a,(_snd_pcm_ring_end)
	ld	c,a
	ld	a,(hl)
	ld	b,a			; B = wr, the page to fill
	inc	a
	cp	c
	jr	nz,pg_room
	ld	a,#PCM_RING_FIRST
pg_room:
	ld	c,a			; C = wr once published
	ld	a,(PCM_RD_HI)
	cp	c
	jp	z,pg_full
	push	bc
	; The pass owes 256 samples or more.
; Phase 2: Require whole256-sample debt and complete staged block.
	ld	hl,#_snd_pcm_left+1
	ld	a,(hl)
	inc	hl
	or	(hl)
	inc	hl
	or	(hl)
	jp	z,pg_stop
	; DE = staging's bytes, HL = the block.
	ld	hl,(_snd_pcm_tail)
	ld	de,(_snd_pcm_head)
	or	a
	sbc	hl,de
	ex	de,hl
	ld	bc,(_snd_pcm_stage)
	add	hl,bc
	ld	bc,#256
	ld	a,(_snd_pcm_hdr)	; the codec: u8 pages take 256 bytes
	or	a
	jr	z,pg_have
	ld	a,d
	or	a
	jr	nz,pg_kind
	ld	a,e
	cp	#2
	jp	c,pg_stop
pg_kind:
	ld	a,(hl)
	inc	hl
	inc	c			; a raw block: 257 bytes
	or	a
	jr	z,pg_have
	dec	a
	jp	nz,pg_stop		; no known kind: snd_pcm.c reports it
	ld	c,(hl)			; DPCM4: the body's length less one, + 3
	inc	hl
	ld	b,a
	inc	bc
	inc	bc
	inc	bc
	inc	a			; A = 1: decode
; Phase 3: Account staging and decode/copy into unconsumed page.
pg_have:
	; BC = the bytes the page takes, A = 0 to copy, 1 to decode.
	ex	de,hl
	or	a
	sbc	hl,bc
	jp	c,pg_stop
	ld	hl,(_snd_pcm_head)
	add	hl,bc
	ld	(_snd_pcm_head),hl
	pop	bc
	push	bc
	ex	de,hl			; HL = the source
	ld	d,b
	ld	e,#0			; DE = the page
	or	a
	jr	nz,pg_dpcm4
	ld	bc,#256
	ldir
	dec	hl			; the predictor carries a raw block's
	ld	a,(hl)			; last sample (a u8 stream never
	ld	(_snd_pcm_pred),a	; reads it)
	jr	pg_made
pg_dpcm4:
	call	_snd_pcm_dpcm4
pg_made:
	ld	hl,#_snd_pcm_left+1
	ld	a,(hl)
	sub	#1
	ld	(hl),a
	jr	nc,pg_publish
	inc	hl
	ld	a,(hl)
	sub	#1
	ld	(hl),a
	jr	nc,pg_publish
	inc	hl
	dec	(hl)
; Phase 4: Decrement sample debt before atomic producer-page publication; repeat.
pg_publish:
	pop	bc
	ld	hl,(_snd_pcm_wr)
	ld	(hl),c
	jp	pg_next
pg_stop:
	pop	bc
	ld	a,#1
	ret
pg_full:
	xor	a
	ret

; Routine: _snd_pcm_count
; Purpose: Accumulate consumer page movement and widened replay-byte deltas into report. Entry:
; installed common ring and frequent foreground observations (before full ring/replay counter
; wrap). Exit: AF/BC/DE/HL modified; counters wrap and live rd bytes are not one atomic16-bit
; snapshot.
; Entry: installed common ring and frequent foreground observations (before full ring/replay
; counter wrap).
; Exit: AF/BC/DE/HL modified; counters wrap and live rd bytes are not one atomic16-bit snapshot.
; Preserves: IX, IY and alternate registers.
; Clobbers: AF, BC, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
_snd_pcm_count::
	ld	a,(PCM_RD_HI)
	ld	b,a
	ld	hl,#_snd_pcm_seen_rd
	sub	(hl)
	jr	nc,ct_moved
	ld	c,a
	ld	a,(_snd_pcm_ring_end)
	sub	#PCM_RING_FIRST
	add	a,c
ct_moved:
	ld	(hl),b
	ld	hl,#_snd_pcm_pages_played
	add	a,(hl)
	ld	(hl),a
	inc	hl
	ld	a,(hl)
	adc	a,#0
	ld	(hl),a
	inc	hl
	ld	a,(hl)
	adc	a,#0
	ld	(hl),a
	inc	hl
	ld	a,(hl)
	adc	a,#0
	ld	(hl),a
	; One atomic byte snapshot, widened by the foreground on wrap.
	; Service must observe it at least once per 256 replayed pages.
	ld	a,(PCM_UNDER)
	ld	e,a
	ld	hl,#_snd_pcm_seen_under
	cp	(hl)
	ld	a,(PCM_UNDER+1)
	adc	a,#0
	ld	(PCM_UNDER+1),a
	ld	d,a
	ld	hl,(_snd_pcm_seen_under)
	ex	de,hl
	ld	(_snd_pcm_seen_under),hl
	or	a
	sbc	hl,de
	ex	de,hl			; DE = replayed pages since the last count
	ld	a,(_snd_pcm_closed)
	or	a
	jr	z,ct_underrun
	ld	hl,(PCM_DRAIN)
	add	hl,de
	ld	(PCM_DRAIN),hl
	jr	ct_played
ct_underrun:
	ld	hl,#_snd_pcm_report+REP_UNDER+1
	ld	a,(hl)
	add	a,e
	ld	(hl),a
	inc	hl
	ld	a,(hl)
	adc	a,d
	ld	(hl),a
	inc	hl
	ld	a,(hl)
	adc	a,#0
	ld	(hl),a
ct_played:
	; played = the pages * 256 + rd's offset in its page.
	ld	hl,(_snd_pcm_pages_played)
	ld	(_snd_pcm_report+REP_PLAYED+1),hl
	ld	a,(_snd_pcm_pages_played+2)
	ld	(_snd_pcm_report+REP_PLAYED+3),a
	ld	a,(PCM_RD_LO)
	ld	(_snd_pcm_report+REP_PLAYED),a
	ret

; Routine: _snd_pcm_want
; Purpose: Compact unread staging below its source, compute whole512-byte room capped by
; payload, then count nonzero request. Entry: valid staging head<=tail<=capacity. Exit:
; DE=request bytes or0; AF/BC/HL modified. Avoid zero-count LDIR and preserve remaining staged
; bytes.
; Entry: valid staging head<=tail<=capacity.
; Exit: DE=request bytes or0; AF/BC/HL modified.
; Preserves: IX, IY and alternate registers.
; Clobbers: AF, BC, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
; Implementation walkthrough:
; 1. Return zero when payload exhausted.
; 2. Compact retained bytes downward and avoid zero-count LDIR.
; 3. Round free capacity to512-byte units and cap at remaining payload.
; 4. Count request before reader invocation, including later failed/EOF attempts.
_snd_pcm_want::
; Phase 1: Return zero when payload exhausted.
	ld	hl,#_snd_pcm_unread
	ld	a,(hl)
	inc	hl
	or	(hl)
	inc	hl
	or	(hl)
	inc	hl
	or	(hl)
	jr	z,rw_none
	; Staging's rest to its start (dest below the source: LDIR is safe).
; Phase 2: Compact retained bytes downward and avoid zero-count LDIR.
	ld	de,(_snd_pcm_head)
	ld	a,d
	or	e
	jr	z,rw_room
	ld	hl,(_snd_pcm_tail)
	or	a
	sbc	hl,de
	ld	(_snd_pcm_tail),hl
	ld	b,h
	ld	c,l			; BC = the bytes kept
	ld	hl,(_snd_pcm_stage)
	add	hl,de
	ld	de,(_snd_pcm_stage)
	ld	a,b
	or	c
	jr	z,rw_moved
	ldir
rw_moved:
	ld	hl,#0
	ld	(_snd_pcm_head),hl
; Phase 3: Round free capacity to512-byte units and cap at remaining payload.
rw_room:
	; DE = the room behind the tail, in whole 512-byte units.
	ld	hl,(_snd_pcm_stage_size)
	ld	de,(_snd_pcm_tail)
	or	a
	sbc	hl,de
	ld	a,h
	and	#0xFE
	ld	d,a
	ld	e,#0
	ret	z
	; Never past the payload.
	ld	hl,(_snd_pcm_unread+2)
	ld	a,h
	or	l
	jr	nz,rw_count
	ld	hl,(_snd_pcm_unread)
	sbc	hl,de			; carry clear (OR above)
	jr	nc,rw_count
	ld	de,(_snd_pcm_unread)
; Phase 4: Count request before reader invocation, including later failed/EOF attempts.
rw_count:
	ld	hl,(_snd_pcm_report+REP_READS)
	inc	hl
	ld	(_snd_pcm_report+REP_READS),hl
	ret
rw_none:
	ld	d,a			; A = 0
	ld	e,a
	ret

; Routine: _snd_pcm_got
; Purpose: Account a trusted positive reader count. Entry: HL=got<=request and unread extent;
; Exit: staging tail/cursor advance and unread decreases, AF/DE/HL modified. No bounds
; validation or buffer copy here.
; Entry: HL=got<=request and unread extent; Exit: staging tail/cursor advance and unread
; decreases, AF/DE/HL modified.
; Exit: staging tail/cursor advance and unread decreases, AF/DE/HL modified.
; Preserves: BC, IX, IY and alternate registers.
; Clobbers: AF, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
_snd_pcm_got::
	ex	de,hl
	ld	hl,(_snd_pcm_tail)
	add	hl,de
	ld	(_snd_pcm_tail),hl
	ld	hl,(_snd_pcm_cursor)
	add	hl,de
	ld	(_snd_pcm_cursor),hl
	jr	nc,rg_cursor
	ld	hl,(_snd_pcm_cursor+2)
	inc	hl
	ld	(_snd_pcm_cursor+2),hl
rg_cursor:
	ld	hl,(_snd_pcm_unread)
	or	a
	sbc	hl,de
	ld	(_snd_pcm_unread),hl
	ret	nc
	ld	hl,(_snd_pcm_unread+2)
	dec	hl
	ld	(_snd_pcm_unread+2),hl
	ret

; Routine: _snd_pcm_dpcm4
; Purpose: Decode exactly256 samples from high-nibble-first trusted DPCM4 body. Entry: HL=body,
; preceding length byte readable, DE=page with E0. Exit: predictor updated, AF/BC/DE/HL
; modified. Length127 selects escape-free unrolled loop; other lengths decode escapes without
; validating source extent.
; Entry: HL=body, preceding length byte readable, DE=page with E0.
; Exit: predictor updated, AF/BC/DE/HL modified.
; Preserves: IX, IY and alternate registers.
; Clobbers: AF, BC, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
; Implementation walkthrough:
; 1. Load predictor and select length127 escape-free path.
; 2. Unrolled deltas write256 samples by destination low-byte wrap.
; 3. General loop tests high/low escape nibbles and reconstructs absolute samples.
; 4. Publish final predictor; source validity was caller-proved.
_snd_pcm_dpcm4::
; Phase 1: Load predictor and select length127 escape-free path.
	ld	a,(_snd_pcm_pred)
	ld	c,a
	dec	hl
	ld	a,(hl)
	inc	hl
	cp	#127
	jr	nz,dp_byte
; The escape-free body: two bytes (four samples) a pass.
; Phase 2: Unrolled deltas write256 samples by destination low-byte wrap.
dp_fast:
	ld	a,(hl)
	inc	hl
	ld	b,a
	sra	a
	sra	a
	sra	a
	sra	a
	add	a,c
	ld	(de),a
	inc	e
	ld	c,a
	ld	a,b
	and	#0x0F
	xor	#8
	sub	#8
	add	a,c
	ld	(de),a
	inc	e
	ld	c,a
	ld	a,(hl)
	inc	hl
	ld	b,a
	sra	a
	sra	a
	sra	a
	sra	a
	add	a,c
	ld	(de),a
	inc	e
	ld	c,a
	ld	a,b
	and	#0x0F
	xor	#8
	sub	#8
	add	a,c
	ld	(de),a
	ld	c,a
	inc	e
	jr	nz,dp_fast
	ld	(_snd_pcm_pred),a
	ret

; Phase 3: General loop tests high/low escape nibbles and reconstructs absolute samples.
dp_byte:
	ld	b,(hl)
	inc	hl
	ld	a,b
	rrca
	rrca
	rrca
	rrca
	and	#0x0F
	cp	#8
	jr	z,dp_esc_hi
	xor	#8
	sub	#8
	add	a,c
	ld	c,a
	ld	(de),a
	inc	e
	jr	z,dp_done
dp_low:
	ld	a,b
	and	#0x0F
	cp	#8
	jr	z,dp_esc_lo
	xor	#8
	sub	#8
	add	a,c
	ld	c,a
	ld	(de),a
	inc	e
	jr	nz,dp_byte
; Phase 4: Publish final predictor; source validity was caller-proved.
dp_done:
	ld	a,c
	ld	(_snd_pcm_pred),a
	ret

; An escape in the high nibble: the sample's high half is this byte's low
; nibble and its low half the next byte's high nibble; that byte's low
; nibble is the next code.
dp_esc_hi:
	ld	a,b
	rlca
	rlca
	rlca
	rlca
	and	#0xF0
	ld	c,a
	ld	b,(hl)
	inc	hl
	ld	a,b
	rrca
	rrca
	rrca
	rrca
	and	#0x0F
	or	c
	ld	c,a
	ld	(de),a
	inc	e
	jr	z,dp_done
	jr	dp_low

; An escape in the low nibble: the sample is the next byte, whole, and the
; stream is byte-aligned again.
dp_esc_lo:
	ld	a,(hl)
	inc	hl
	ld	c,a
	ld	(de),a
	inc	e
	jr	nz,dp_byte
	jr	dp_done
