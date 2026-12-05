; -----------------------------------------------------------------------------
; libsnd ZVG decoder (user/sdk/snd/src): the assembly half of the ZVG tick.
;
;   void snd_zvg_tick(void);
;
; One playback tick: the wait counter, then complete commands from the
; ring up to the next wait or the end.  WRITE and WRITE RUN bytes go to
; the chip - DIRECT straight to its port, BATCH appended to the tick's
; batch - so the chip bypasses the shadow (the stop path invalidates
; it).  An incomplete command at the head is an underrun: mute, count,
; resume when snd_service refills; never a partial command.  A
; malformed opcode (or missing END) sets ERROR and attempts tone-only mute.
; END sets DONE without emitting mute bytes; already sounding state persists.
;
; The ring indices and the publication contract are bytes, so the
; producer/consumer pair needs no masking, and the ring is 256-byte
; aligned: a command's bytes are page:index, stepped with `inc l`, so a
; command that straddles the ring's end wraps to its start.
; -----------------------------------------------------------------------------

	.module snd_zvg_dec

	.globl _snd_zvg_tick
	.globl _snd_zvg_ring_page
	.globl _snd_zvg_head
	.globl _snd_zvg_tail
	.globl _snd_zvg_chip
	.globl _snd_zvg_state
	.globl _snd_zvg_wait
	.globl _snd_zvg_consumed
	.globl _snd_zvg_ticks
	.globl _snd_zvg_writes
	.globl _snd_zvg_underruns
	.globl _snd_zvg_error_offset
	.globl _snd_zvg_error_op
	.globl _snd_zvg_eof
	.globl _snd_output_mode
	.globl _snd_ports
	.globl _snd_batch
	.globl _snd_batch_count
	.globl snd_batch_send

SND_ZVG_RING      = 256
SND_BATCH_MAX     = 60
SND_ZVG_HEADER    = 16
SND_ZVG_PLAYING   = 2
SND_ZVG_UNDERRUN  = 3
SND_ZVG_ERROR     = 4
SND_ZVG_DONE      = 5

SND_P_END         = 0x00
SND_P_WRITE       = 0x01
SND_P_WAIT16      = 0x02
SND_WAIT_SHORT_LO = 0x40
SND_WAIT_SHORT_HI = 0x80
SND_RUN_LO        = 0x80
SND_RUN_HI        = 0x90

	.area _DATA

; The shared ZVG state lives in snd_zvg.c (the .globl block above makes
; this module's references resolve there); only the decoder's per-tick
; working bytes are module-local.
_zvg_opcode::
	.ds 1
_zvg_port::
	.ds 1			; the chip's port, loaded once per command tick

	.area _CODE

; ---------------------------------------------------------------------------
; One byte to the ZVG chip, off the run loop (WRITE and the mute):
; A = value.  DIRECT: OUT to the tick's port; BATCH: _zvg_append.
; ---------------------------------------------------------------------------
; Routine: _zvg_write
; Purpose: Emit A to cached ZVG port or append via _zvg_append. Entry: live exclusive card and
; port selected for command tick; Exit: AF/BC and via batch DE/HL modified. BATCH failure is not
; returned.
; Entry: live exclusive card and port selected for command tick; Exit: AF/BC and via batch DE/HL
; modified.
; Exit: AF/BC and via batch DE/HL modified.
; Preserves: IX, IY and alternate registers.
; Clobbers: AF, BC, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
_zvg_write:
	ld	b, a
	ld	a, (_snd_output_mode)
	or	a
	jr	nz, _zvg_append
	ld	a, (_zvg_port)
	ld	c, a
	out	(c), b
	ret

; B = value: append {chip, value} to the tick's batch; a full batch goes
; out first (catch-up can run 16 ticks at once).  Clobbers A, DE, HL.
; Routine: _zvg_append
; Purpose: Append B as selected chip/value, sending full batch first. Exit: BC retained around
; send, AF/DE/HL modified. Count publishes before pair bytes but serialized tick/output owns
; this queue; not a reentrant producer.
; Entry: B = output byte; snd_zvg_chip selects valid chip, snd_batch/count and output mode belong to serialized tick.
; Exit: BC retained around send, AF/DE/HL modified.
; Preserves: BC, IX, IY and alternate registers.
; Clobbers: AF, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
_zvg_append:
	ld	a, (_snd_batch_count)
	cp	#SND_BATCH_MAX
	jr	c, 1$
	push	bc
	call	snd_batch_send
	pop	bc
	ld	a, (_snd_batch_count)
1$:
	ld	e, a
	inc	a
	ld	(_snd_batch_count), a
	ld	d, #0
	ld	hl, #_snd_batch
	add	hl, de
	add	hl, de
	ld	a, (_snd_zvg_chip)
	ld	(hl), a
	inc	hl
	ld	(hl), b
	ret

; (HL) += A, 32-bit.  Clobbers A, HL.
; Routine: _add32
; Purpose: Add unsigned A to little-endian32-bit counter at HL, propagating carry until clear.
; Exit: AF/HL modified, BC/DE retained; overflow wraps.
; Entry: A = unsigned addend; HL = writable four-byte little-endian counter; caller proves extent.
; Exit: AF/HL modified, BC/DE retained; overflow wraps.
; Preserves: BC, DE, IX, IY and alternate registers.
; Clobbers: AF, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
_add32:
	add	a, (hl)
	ld	(hl), a
	ret	nc
	inc	hl
	inc	(hl)
	ret	nz
	inc	hl
	inc	(hl)
	ret	nz
	inc	hl
	inc	(hl)
	ret

; One command's bookkeeping: B = its head, A = its bytes, E = the bytes
; it wrote.  head, consumed and writes move once per command.  Keeps BC.
; Routine: _zvg_account
; Purpose: Advance byte head and consumed count once per complete command, adding E emitted
; bytes to writes. Entry: B=old head, A=consumed bytes, E=writes. Exit: BC retained, AF/DE/HL
; modified; tail remains producer-owned.
; Entry: B=old head, A=consumed bytes, E=writes.
; Exit: BC retained, AF/DE/HL modified; tail remains producer-owned.
; Preserves: BC, IX, IY and alternate registers.
; Clobbers: AF, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
_zvg_account:
	ld	d, a
	add	a, b
	ld	(_snd_zvg_head), a
	ld	a, d
	ld	hl, #_snd_zvg_consumed
	call	_add32
	ld	a, e
	or	a
	ret	z
	ld	hl, #_snd_zvg_writes
	jp	_add32

; error_offset = consumed + the header, 32-bit.
; Routine: _zvg_error_at_head
; Purpose: Store consumed+16 as32-bit absolute error offset. Exit: AF/DE/HL modified, BC
; retained; does not change state, opcode or source ownership.
; Entry: No register arguments; snd_zvg_consumed is current stream byte count, writable error_offset stores count plus header16.
; Exit: AF/DE/HL modified, BC retained; does not change state, opcode or source ownership.
; Preserves: BC, IX, IY and alternate registers.
; Clobbers: AF, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
_zvg_error_at_head:
	ld	hl, (_snd_zvg_consumed)
	ld	de, #SND_ZVG_HEADER
	add	hl, de
	ld	(_snd_zvg_error_offset), hl
	ld	hl, (_snd_zvg_consumed + 2)
	ld	de, #0
	adc	hl, de
	ld	(_snd_zvg_error_offset + 2), hl
	ret

; Three tone attenuator writes. No FF noise-attenuation write occurs here;
; independent noise output is not universally silenced.
; Routine: _zvg_mute
; Purpose: Emit9F/BF/DF via selected output path. Entry: cached chip port valid. Exit:
; AF/BC/DE/HL may change. These three tone attenuation writes do not explicitly send FF for
; independent noise attenuation; no universal four-voice silence guarantee.
; Entry: cached chip port valid.
; Exit: AF/BC/DE/HL may change.
; Preserves: IX, IY and alternate registers.
; Clobbers: AF, BC, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
_zvg_mute:
	ld	a, #0x9F
	call	_zvg_write
	ld	a, #0xBF
	call	_zvg_write
	ld	a, #0xDF
	jp	_zvg_write

; ---------------------------------------------------------------------------
; void snd_zvg_tick(void);
; ---------------------------------------------------------------------------
; Routine: _snd_zvg_tick
; Purpose: Advance PLAYING/UNDERRUN wait and decode complete ring commands until
; wait/end/incomplete. Entry: published byte ring and stable selected chip; Exit: AF/BC/DE/HL
; modified. Account whole commands after output; incomplete command retains head, counts
; underrun and emits three tone mutes. Bad/truncated input latches error; END sets DONE without
; mute writes. Loop has no per-tick instruction/write budget for repeated write commands beyond
; finite resident bytes.
; Entry: published byte ring and stable selected chip; Exit: AF/BC/DE/HL modified.
; Exit: AF/BC/DE/HL modified.
; Preserves: IX, IY and alternate registers.
; Clobbers: AF, BC, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
; Implementation walkthrough:
; 1. Gate state and advance wrapping tick/wait counters.
; 2. Snapshot available bytes and validate complete command admission.
; 3. Output/account whole WRITE or RUN, looping until wait/end.
; 4. Keep incomplete command head; underrun or truncate/error with tone-only mute.
; 5. Account END and set DONE without issuing mute bytes.
_snd_zvg_tick::
; Phase 1: Gate state and advance wrapping tick/wait counters.
	ld	a, (_snd_zvg_state)
	cp	#SND_ZVG_PLAYING
	jr	z, _zvg_run
	cp	#SND_ZVG_UNDERRUN
	ret	nz
_zvg_run:
	ld	hl, #_snd_zvg_ticks
	inc	(hl)
	jr	nz, 1$
	inc	hl
	inc	(hl)
	jr	nz, 1$
	inc	hl
	inc	(hl)
	jr	nz, 1$
	inc	hl
	inc	(hl)
1$:
	ld	hl, (_snd_zvg_wait)
	ld	a, h
	or	l
	jr	z, _zvg_first
	dec	hl
	ld	(_snd_zvg_wait), hl
	ld	a, h
	or	l
	ret	nz
_zvg_first:				; the wait elapsed: continue this tick
	ld	a, (_snd_zvg_chip)
	ld	e, a
	ld	d, #0
	ld	hl, #_snd_ports
	add	hl, de
	ld	a, (hl)
	ld	(_zvg_port), a

; The command loop: B = head, C = available, HL = &ring[head].
; Phase 2: Snapshot available bytes and validate complete command admission.
_zvg_cmd:
	ld	a, (_snd_zvg_head)
	ld	b, a
	ld	a, (_snd_zvg_tail)
	sub	b			; available, mod 256
	jr	nz, _zvg_decode
	; the ring is empty: a truncated stream if the reader is done,
	; otherwise an underrun the next refill repairs
	ld	a, (_snd_zvg_eof)
	or	a
	jr	nz, _zvg_truncated
	jp	_zvg_underrun
_zvg_decode:
	ld	c, a			; C = available
	ld	a, (_snd_zvg_ring_page)
	ld	h, a
	ld	l, b			; HL = &ring[head]
	ld	a, (hl)
	ld	(_zvg_opcode), a
	or	a
	jp	z, _zvg_end_op
	cp	#SND_P_WRITE
	jp	z, _zvg_write_op
	cp	#SND_P_WAIT16
	jp	z, _zvg_wait16_op
	cp	#SND_WAIT_SHORT_LO
	jp	c, _zvg_bad
	cp	#SND_WAIT_SHORT_HI
	jp	c, _zvg_wait_short
	cp	#SND_RUN_HI
	jp	c, _zvg_run_op
	jp	_zvg_bad

; --- the incomplete-command paths ----------------------------------------
; Phase 4: Keep incomplete command head; underrun or truncate/error with tone-only mute.
_zvg_incomplete:
	ld	a, (_snd_zvg_eof)
	or	a
	jr	nz, _zvg_truncated
	jp	_zvg_underrun

_zvg_truncated:
	; the declared stream ended without completing the command at the
	; head: report the head opcode, or FFh when the ring is empty
	call	_zvg_error_at_head
	ld	a, #0xFF
	ld	(_snd_zvg_error_op), a
	ld	a, (_snd_zvg_head)
	ld	l, a
	ld	a, (_snd_zvg_tail)
	sub	l
	jr	z, _zvg_truncated_mute
	ld	a, (_snd_zvg_ring_page)
	ld	h, a			; HL = &ring[head] (L = head)
	ld	a, (hl)
	ld	(_snd_zvg_error_op), a
_zvg_truncated_mute:
	ld	a, #SND_ZVG_ERROR
	ld	(_snd_zvg_state), a
	jp	_zvg_mute

_zvg_underrun:
	ld	hl, (_snd_zvg_underruns)
	inc	hl
	ld	(_snd_zvg_underruns), hl
	ld	a, #SND_ZVG_UNDERRUN
	ld	(_snd_zvg_state), a
	jp	_zvg_mute

_zvg_bad:
	call	_zvg_error_at_head
	ld	a, (_zvg_opcode)
	ld	(_snd_zvg_error_op), a
	ld	a, #SND_ZVG_ERROR
	ld	(_snd_zvg_state), a
	jp	_zvg_mute

; --- END: done, like the reference (no writes on the END tick) ------------
; Phase 5: Account END and set DONE without issuing mute bytes.
_zvg_end_op:
	ld	a, #1
	ld	e, #0
	call	_zvg_account
	ld	a, #SND_ZVG_DONE
	ld	(_snd_zvg_state), a
	ret

; --- WRITE b --------------------------------------------------------------
; Phase 3: Output/account whole WRITE or RUN, looping until wait/end.
_zvg_write_op:
	ld	a, c
	cp	#2
	jr	c, _zvg_incomplete
	inc	l
	ld	a, (hl)			; the byte
	push	bc
	call	_zvg_write
	pop	bc
	ld	a, #2
	ld	e, #1
	call	_zvg_account
	jp	_zvg_cmd

; --- WAIT16 lo hi ---------------------------------------------------------
_zvg_wait16_op:
	ld	a, c
	cp	#3
	jp	c, _zvg_incomplete
	inc	l
	ld	e, (hl)
	inc	l
	ld	d, (hl)
	ld	a, d
	or	e
	jr	z, _zvg_bad		; a zero wait is malformed
	ld	(_snd_zvg_wait), de
	ld	a, #3
	ld	e, #0
	jp	_zvg_account

; --- WAIT n (40h-7Fh) -----------------------------------------------------
_zvg_wait_short:
	and	#0x3F
	inc	a
	ld	l, a
	ld	h, #0
	ld	(_snd_zvg_wait), hl
	ld	a, #1
	ld	e, #0
	jp	_zvg_account

; --- WRITE RUN (80h-8Fh): the bytes straight from the ring ----------------
_zvg_run_op:
	and	#0x0F
	inc	a
	ld	d, a			; D = the write count
	inc	a			; needed = writes + 1
	ld	e, a
	ld	a, c
	cp	e
	jp	c, _zvg_incomplete
	inc	l			; the first byte
	push	bc
	ld	a, (_snd_output_mode)
	or	a
	jr	nz, _zvg_run_batch
	ld	a, (_zvg_port)
	ld	c, a
	ld	b, d
1$:
	ld	a, (hl)
	inc	l
	out	(c), a
	djnz	1$
	jr	_zvg_run_done
_zvg_run_batch:
	ld	b, (hl)
	push	hl
	push	de
	call	_zvg_append
	pop	de
	pop	hl
	inc	l
	dec	d
	jr	nz, _zvg_run_batch
_zvg_run_done:
	pop	bc
	ld	a, (_zvg_opcode)
	and	#0x0F
	inc	a
	ld	e, a			; written
	inc	a			; with the opcode: consumed
	call	_zvg_account
	jp	_zvg_cmd
