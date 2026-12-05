; bcall.asm: native SDK entry contracts and ordered implementation below.

	.module kos_bcall

	.globl ___sdcc_bcall_ehl
	.globl kos_vc_target
	.globl kos_vc_banks
	.globl kos_vc_bad_segment
	.globl kos_vc_enter_refused
	.globl kos_vc_leave_refused

OP_ENTER    = 3		; KOS_VIEW_OP_ENTER
OP_LEAVE    = 4		; KOS_VIEW_OP_LEAVE
VC_SEGMENTS = 8

	.area _CODE

; ----------------------------------------------------------------------
; Routine: ___sdcc_bcall_ehl
; Purpose:
;   Adapt compiler banked call using one activation cookie and banked stack
;   shape.
; Entry:
;   E=bank ordinal0..8,HL=target; __banked arguments on permanent caller
;   stack.
; Exit:
;   Target results A/flags/DE/HL preserved across successful LEAVE; fatal raw
;   EXIT on invalid/enter/leave refusal.
; Clobbers:
;   BC and internal scratch; target clobbers per ABI
; Stack:
;   Permanent process stack survives CODE-zone remaps. Software veneer frames
;   retain caller return/cookie; __banked adapter adds exactly three bytes
;   below its argument frame.
; Mapping:
;   RST28 ENTER/LEAVE changes zone mapping and restores vector-entry IFF.
;   Permanent adapter/epilogue and stack remain executable; LEAVE precedes
;   hidden-caller fetch.
; Interrupts:
;   No local normal-path DI/EI. Target owns its own IFF effects. Event
;   handlers and callees stay permanent and never call veneers; shared
;   scratch is not asynchronously reentrant. Fatal unexpected return traps
;   DI/HALT.
; Invariants:
;   Permanent adapter and cache initialized before use. Three extra stack
;   bytes match banked ABI:cookie1+CALL return2; ordinal0 spends same shape
;   without activation. ENTER before target, LEAVE before caller fetch. LEAVE
;   refusal occurs AFTER target effects. Shared entry scratch not
;   event-reentrant.
; Implementation walkthrough:
;   1. Select ordinal0 plain path or validate cached CODE view for
;   ordinal1..8.
;   2. ENTER before target, refusing fatal errors without a target call.
;   3. Place one-byte cookie plus two-byte CALL return below caller
;   arguments.
;   4. Recover cookie, preserve target result, LEAVE before caller code is
;   fetched.
;   5. Plain target uses same three-byte banked stack shape without
;   activation.
; ----------------------------------------------------------------------
___sdcc_bcall_ehl::
	; Phase 1 — Select ordinal0 plain path or validate cached CODE view for
	; ordinal1..8.
	ld	a,e
	or	a
	jr	z,bcall_plain
	ld	(kos_vc_target),hl
	dec	a			; ordinal 1-8 -> its CODE view
	cp	#VC_SEGMENTS
	jp	nc,kos_vc_bad_segment
	add	a,#<kos_vc_banks
	ld	l,a
	adc	a,#>kos_vc_banks
	sub	l
	ld	h,a
	ld	a,(hl)
	or	a
	jp	z,kos_vc_bad_segment
	; Phase 2 — ENTER before target, refusing fatal errors without a target
	; call.
	ld	l,a
	ld	h,#OP_ENTER
	rst	0x28
	jp	c,kos_vc_enter_refused
	; Phase 3 — Place one-byte cookie plus two-byte CALL return below caller
	; arguments.
	ld	a,l
	push	af
	inc	sp			; the one-byte slot: the cookie
	ld	hl,(kos_vc_target)
	call	bcall_jump		; the two-byte slot: this return
	; Phase 4 — Recover cookie, preserve target result, LEAVE before caller
	; code is fetched.
	dec	sp
	pop	bc			; B = the cookie
	push	af			; the result: A, the flags, DE, HL
	push	hl
	push	de
	ld	l,b
	ld	h,#OP_LEAVE
	rst	0x28
	jp	c,kos_vc_leave_refused
	pop	de
	pop	hl
	pop	af
	ret

; Ordinal 0: the same three bytes, a plain call.
	; Phase 5 — Plain target uses same three-byte banked stack shape without
	; activation.
bcall_plain:
	dec	sp
	call	bcall_jump
	inc	sp
	ret

; ----------------------------------------------------------------------
; Routine: bcall_jump
; Purpose:
;   Tail-jump to visible target without altering arguments.
; Entry:
;   HL=target visible in active code map; valid caller/argument stack.
; Exit:
;   Tail JP(HL); target RET returns to adapter.
; Clobbers:
;   Only target ABI clobbers
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI or IM instruction; called target/service may have its own
;   interrupt contract. Alternate registers are not locally touched.
; Invariants:
;   No local state/flags/mapping/IFF/SP change. Internal indirect execution
;   entry reached by CALL from bcall adapter.
; ----------------------------------------------------------------------
bcall_jump:
	jp	(hl)
