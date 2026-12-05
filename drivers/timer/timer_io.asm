; -----------------------------------------------------------------------------
; TIMER driver interrupt tokens (drivers/timer, MOD module).
;
; The clock's reading (`timer_counts_now` in timer.c) has to run with
; interrupts open: the CTC counts whether or not the CPU listens, so a
; masked reading can pair a stale tick count with a counter that has
; already rolled over, and the retry loop cannot see a tick that never
; interrupts.  Since the syscall gate hands a driver body the *caller's*
; interrupt state, the reading must not assume either
; state: it saves what it found, opens for the read, and puts the saved
; state back - never forcing the caller's state on the way out.
;
; Standard Z80 pattern: LD A,I exposes IFF2 in P/V.
;
; Return values (sdcccall(1): 8-bit result in A):
;   timer_irq_save_enable   the previous IFF2 state (1 = enabled)
;   timer_irq_save_disable  the same, with interrupts masked: the event
;                           timer's arm/stop sequence must not be split by
;                           a chunk expiry that reads a half-written
;                           deadline
; -----------------------------------------------------------------------------

	.module timer_io
	.include "hardware.inc"

	.globl _timer_irq_save_enable
	.globl _timer_irq_save_disable
	.globl _timer_irq_restore

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _timer_irq_save_enable
; Purpose:
;   Capture caller IFF2 token and enable maskable interrupts.
; Entry:
;   Ordinary CALL on current mapped driver stack; no arguments. Foreground
;   caller owns token lifetime.
; Exit:
;   A=L=1 for sampled enabled state,0 otherwise. IFF is enabled on return.
; Preserves:
;   BC, DE, H, IX, IY; alternate register sets untouched.
; Clobbers:
;   A, L, flags. Sampled P/V controls branch before INC L changes flags.
; Stack:
;   No SP switch; normal CALL/RET frame.
; Mapping:
;   No DAT operation; code and caller stack remain mapped.
; Interrupts:
;   Retry LD A,I up to three samples before DI/EI. EI precedes LD L so IRQ
;   may be accepted before final RET; enabled reader explicitly permits
;   this. Token is a sampled IFF2 state, not an atomic IRQ history.
;
; Implementation walkthrough:
;   1. Sample IFF2 up to three times before deciding saved token.
;   2. Change IFF only after sample, then materialize token without
;   altering sampled P/V.
; ----------------------------------------------------------------------
	; Phase 1 — Sample IFF2 up to three times before deciding saved token.
_timer_irq_save_enable::
	; IFF2 is read up to three times: on the board an interrupt
	; accepted right after LD A,I makes that read report 0 (the
	; documented LD A,I behaviour), and the interrupt's own EI/RETI
	; makes the next read true.
	ld	a,i
	jp	pe,timer_io_iff1
	ld	a,i
	jp	pe,timer_io_iff1
	ld	a,i
	; Phase 2 — Change IFF only after sample, then materialize token without
	; altering sampled P/V.
timer_io_iff1:
	ei
	ld	l,#0
	jp	po,timer_irq_was_off
	inc	l
timer_irq_was_off:
	ld	a,l
	ret

; ----------------------------------------------------------------------
; Routine: _timer_irq_save_disable
; Purpose:
;   Capture caller IFF2 token and disable maskable interrupts.
; Entry:
;   Ordinary CALL on current mapped driver stack; no arguments. Foreground
;   caller owns token lifetime.
; Exit:
;   A=L=1 for sampled enabled state,0 otherwise. IFF is disabled on
;   return.
; Preserves:
;   BC, DE, H, IX, IY; alternate register sets untouched.
; Clobbers:
;   A, L, flags. Sampled P/V controls branch before INC L changes flags.
; Stack:
;   No SP switch; normal CALL/RET frame.
; Mapping:
;   No DAT operation; code and caller stack remain mapped.
; Interrupts:
;   Retry LD A,I up to three samples before DI/EI. EI precedes LD L so IRQ
;   may be accepted before final RET; enabled reader explicitly permits
;   this. Token is a sampled IFF2 state, not an atomic IRQ history.
;
; Implementation walkthrough:
;   1. Sample IFF2 up to three times before deciding saved token.
;   2. Change IFF only after sample, then materialize token without
;   altering sampled P/V.
; ----------------------------------------------------------------------
	; Phase 1 — Sample IFF2 up to three times before deciding saved token.
_timer_irq_save_disable::
	; IFF2 is read up to three times: on the board an interrupt
	; accepted right after LD A,I makes that read report 0 (the
	; documented LD A,I behaviour), and the interrupt's own EI/RETI
	; makes the next read true.
	ld	a,i
	jp	pe,timer_io_iff2
	ld	a,i
	jp	pe,timer_io_iff2
	ld	a,i
	; Phase 2 — Change IFF only after sample, then materialize token without
	; altering sampled P/V.
timer_io_iff2:
	di
	ld	l,#0
	jp	po,timer_irq_save_disable_was_off
	inc	l
timer_irq_save_disable_was_off:
	ld	a,l
	ret

; ----------------------------------------------------------------------
; Routine: _timer_irq_restore
; Purpose:
;   Restore caller interrupt policy from token.
; Entry:
;   A=token; ordinary driver CALL frame.
; Exit:
;   Any nonzero token enables, zero disables maskable IRQs; no result.
; Preserves:
;   BC, DE, HL, IX, IY and alternate registers.
; Clobbers:
;   Flags from OR A; A retained.
; Stack:
;   Normal CALL/RET, no switch.
; Mapping:
;   No DAT change.
; Interrupts:
;   Zero path DI/RET; nonzero EI/RET, so EI delay covers RET. No
;   unchanged-state branch.
;
; Implementation walkthrough:
;   1. Test caller token before selecting unchanged/masked/enabled return.
;   2. Complete return with EI delay where selected; token restoration
;   owns no DAT state.
; ----------------------------------------------------------------------
	; Phase 1 — Test caller token before selecting unchanged/masked/enabled
	; return.
_timer_irq_restore::
	or	a
	jp	nz,timer_irq_enable
	di
	; Phase 2 — Complete return with EI delay where selected; token
	; restoration owns no DAT state.
	ret
timer_irq_enable:
	ei
	ret
