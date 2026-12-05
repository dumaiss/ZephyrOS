; -----------------------------------------------------------------------------
; libsnd tick dispatch (user/sdk/snd/src): snd_tick's catch-up bound, the
; engine call and the flush.
;
;   int snd_tick(uint16_t elapsed_ticks);   HL = ticks, DE = 0
;
; The tick advances every active voice program, and an active ZVG, by
; at most SND_TICK_CATCHUP_MAX ticks; the excess counts as an overrun
; (snd_overruns) and is never replayed.  Then one shadow flush.
; -----------------------------------------------------------------------------

	.module snd_tick

	.globl _snd_tick
	.globl _snd_engine
	.globl _snd_zvg_tick
	.globl _snd_zvg_state
	.globl _snd_ztr_tick
	.globl _snd_ztr_state
	.globl _snd_output_flush
	.globl _snd_overruns

SND_TICK_CATCHUP_MAX = 16
SND_ZVG_PLAYING     = 2
SND_ZVG_UNDERRUN    = 3
SND_ZTR_PLAYING     = 3
SND_ZTR_UNDERRUN    = 6

	.area _CODE

; Routine: _snd_tick
; Purpose: Bound elapsed HL to16, add excess to wrapping overrun count, run manual engine then
; active stream and flush. Exit: DE0; AF/BC/HL modified. Caller keeps only one of ZVG/ZTR
; active: opens do not enforce this, and ZVG clobbers L before ZTR gate reloads its count. No
; reader callbacks or allocation; BATCH can invoke provider output.
; Entry: HL = unsigned elapsed ticks; live session descriptors/output state, at most one tick-active stream format.
; Exit: DE0; AF/BC/HL modified.
; Preserves: IX, IY and alternate registers.
; Clobbers: AF, BC, DE, HL.
; Stack: Current caller stack; balanced temporary saves and CALL/RET frames, no SP switch.
; Mapping: No DAT writes. Caller keeps code, referenced arrays and current stack mapped; direct
; ports require live exclusive card.
; Interrupts: No local DI/EI; serialized shared foreground/tick state, no reentrant use.
; Implementation walkthrough:
; 1. Cap caller elapsed and account excess modulo16bits.
; 2. Save bounded HL around manual engine.
; 3. Step ZVG with BC saved; HL is not retained for subsequent ZTR gate.
; 4. Flush desired output and return zero; caller excludes simultaneous stream formats.
_snd_tick::
	; HL = elapsed
; Phase 1: Cap caller elapsed and account excess modulo16bits.
	ld	de, #SND_TICK_CATCHUP_MAX
	push	hl
	or	a
	sbc	hl, de			; elapsed - max, C if elapsed < max
	pop	hl
	jr	c, _tick_bounded
	jr	z, _tick_bounded
	; the excess is never replayed
	push	hl
	ld	de, #SND_TICK_CATCHUP_MAX
	or	a
	sbc	hl, de
	ex	de, hl
	ld	hl, (_snd_overruns)
	add	hl, de
	ld	(_snd_overruns), hl
	pop	hl
	ld	hl, #SND_TICK_CATCHUP_MAX
; Phase 2: Save bounded HL around manual engine.
_tick_bounded:
	push	hl
	call	_snd_engine
	pop	hl			; HL = the bounded count (0..16)
	; an active ZVG advances by the same count: one decoder tick each
	ld	c, l
	ld	a, c
	or	a
	jr	z, _tick_flush
	ld	a, (_snd_zvg_state)
	cp	#SND_ZVG_PLAYING
	jr	z, _tick_zvg
	cp	#SND_ZVG_UNDERRUN
	jr	nz, _tick_ztr_gate
; Phase 3: Step ZVG with BC saved; HL is not retained for subsequent ZTR gate.
_tick_zvg:
	push	bc
	call	_snd_zvg_tick
	pop	bc
	dec	c
	jr	nz, _tick_zvg
_tick_ztr_gate:
	; With no active ZVG, L retains the bounded count for ZTR; the caller
	; excludes simultaneous stream formats because ZVG clobbers HL.
	ld	c, l
	ld	a, c
	or	a
	jr	z, _tick_flush
	ld	a, (_snd_ztr_state)
	cp	#SND_ZTR_PLAYING
	jr	z, _tick_ztr
	cp	#SND_ZTR_UNDERRUN
	jr	nz, _tick_flush
_tick_ztr:
	push	bc
	call	_snd_ztr_tick
	pop	bc
	dec	c
	jr	nz, _tick_ztr
; Phase 4: Flush desired output and return zero; caller excludes simultaneous stream formats.
_tick_flush:
	call	_snd_output_flush
	ld	de, #0
	ret
