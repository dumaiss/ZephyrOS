; sdcc_arith16.asm: native SDK entry contracts and ordered implementation below.

	.module kos_sdcc_arith16

	.globl __divuint
	.globl __moduint
	.globl _kos_divuint
	.globl _kos_moduint

	.area _CODE

; ----------------------------------------------------------------------
; Routine: kos_divmod16
; Purpose:
;   Divide nonzero unsigned16 operands into quotient and remainder.
; Entry:
;   HL=unsigned dividend, DE=NONZERO unsigned divisor.
; Exit:
;   BC=quotient,HL=remainder;DE=divisor preserved.
; Clobbers:
;   AF, BC, HL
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
;   Sixteen shift/subtract bits; overflow carry handles17-bit partial
;   remainder. Internal helper is distinct from format-conversion
;   _kos_divmod16. No stack switch/IFF/DAT changes.
; ----------------------------------------------------------------------
kos_divmod16:
	ld	b,h
	ld	c,l
	ld	hl,#0
	ld	a,#16
kos_divmod16_step:
	sla	c
	rl	b			; carry = the dividend's next bit
	adc	hl,hl			; remainder * 2 + bit; carry = bit 16
	jr	c,kos_divmod16_over
	sbc	hl,de			; carry is clear here
	jr	nc,kos_divmod16_one
	add	hl,de			; did not fit: restore
	dec	a
	jr	nz,kos_divmod16_step
	ret
kos_divmod16_over:
	or	a			; the remainder passed 16 bits: it fits
	sbc	hl,de
kos_divmod16_one:
	inc	c			; quotient bit
	dec	a
	jr	nz,kos_divmod16_step
	ret

__divuint::
; ----------------------------------------------------------------------
; Routine: _kos_divuint
; Purpose:
;   Return unsigned16 quotient with explicit zero-divisor result.
; Entry:
;   HL=unsigned16 dividend,DE=divisor; exported compiler aliases share
;   address.
; Exit:
;   DE=quotient/remainder,0 for zero divisor.
; Clobbers:
;   AF, BC, DE, HL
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
;   Validate divisor then call shared kos_divmod16; no exception or
;   carry-error result. Normal call/return stack, no mapping/IFF change.
; ----------------------------------------------------------------------
_kos_divuint::
	ld	a,d
	or	e
	jr	z,kos_div16_zero
	call	kos_divmod16
	ld	d,b
	ld	e,c
	ret

__moduint::
; ----------------------------------------------------------------------
; Routine: _kos_moduint
; Purpose:
;   Return unsigned16 remainder with explicit zero-divisor result.
; Entry:
;   HL=unsigned16 dividend,DE=divisor; exported compiler aliases share
;   address.
; Exit:
;   DE=quotient/remainder,0 for zero divisor.
; Clobbers:
;   AF, BC, DE, HL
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
;   Validate divisor then call shared kos_divmod16; no exception or
;   carry-error result. Normal call/return stack, no mapping/IFF change.
; ----------------------------------------------------------------------
_kos_moduint::
	ld	a,d
	or	e
	jr	z,kos_div16_zero
	call	kos_divmod16
	ex	de,hl
	ret

kos_div16_zero:
	ld	de,#0
	ret
