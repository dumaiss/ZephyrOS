; mul.asm: native SDK entry contracts and ordered implementation below.

	.module kos_mul

	.globl __mulint
	.globl __mulschar
	.globl __mulsuchar
	.globl __muluschar

	.area _CODE

; ----------------------------------------------------------------------
; Routine: __mulint
; Purpose:
;   Compute low sixteen product bits by shift/add.
; Entry:
;   HL=multiplier,DE=multiplicand.
; Exit:
;   DE=low16product.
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
;   Shift-add8 or16iterations based on multiplier high byte; no
;   validation/overflow flag contract. IX/IY and alternates untouched.
; ----------------------------------------------------------------------
__mulint::
	ld	b,h
	ld	c,l			; BC = multiplier, DE = multiplicand
; BC x DE -> DE (low 16 bits).  Clobbers AF, BC, HL.
kos_mul16:
	ld	hl,#0
	ld	a,b
	or	a
	jr	z,kos_mul_byte
	ld	a,#16
kos_mul_word:
	add	hl,hl
	sla	c
	rl	b
	jr	nc,kos_mul_word_skip
	add	hl,de
kos_mul_word_skip:
	dec	a
	jr	nz,kos_mul_word
	ex	de,hl
	ret
kos_mul_byte:
	ld	b,#8
kos_mul_byte_step:
	add	hl,hl
	sla	c
	jr	nc,kos_mul_byte_skip
	add	hl,de
kos_mul_byte_skip:
	djnz	kos_mul_byte_step
	ex	de,hl
	ret

; ----------------------------------------------------------------------
; Routine: __mulschar
; Purpose:
;   Sign-extend both byte operands before shared multiply.
; Entry:
;   A/L=8-bit operands: signed/signed, unsigned/signed, signed/unsigned
;   respectively.
; Exit:
;   DE=16-bit product.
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
;   Sign/zero extend before shared shift-add core. No shared memory, mapping
;   or IRQ changes.
; ----------------------------------------------------------------------
__mulschar::
	ld	c,a			; BC = A, sign-extended
	rla
	sbc	a,a
	ld	b,a
	ld	e,l			; DE = L, sign-extended
	ld	a,l
	rla
	sbc	a,a
	ld	d,a
	jr	kos_mul16

; ----------------------------------------------------------------------
; Routine: __mulsuchar
; Purpose:
;   Zero-extend A and sign-extend L before shared multiply.
; Entry:
;   A/L=8-bit operands: signed/signed, unsigned/signed, signed/unsigned
;   respectively.
; Exit:
;   DE=16-bit product.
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
;   Sign/zero extend before shared shift-add core. No shared memory, mapping
;   or IRQ changes.
; ----------------------------------------------------------------------
__mulsuchar::
	ld	c,a			; BC = A, zero-extended
	ld	b,#0
	ld	e,l			; DE = L, sign-extended
	ld	a,l
	rla
	sbc	a,a
	ld	d,a
	jr	kos_mul16

; ----------------------------------------------------------------------
; Routine: __muluschar
; Purpose:
;   Sign-extend A and zero-extend L before shared multiply.
; Entry:
;   A/L=8-bit operands: signed/signed, unsigned/signed, signed/unsigned
;   respectively.
; Exit:
;   DE=16-bit product.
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
;   Sign/zero extend before shared shift-add core. No shared memory, mapping
;   or IRQ changes.
; ----------------------------------------------------------------------
__muluschar::
	ld	e,a			; DE = A, sign-extended
	rla
	sbc	a,a
	ld	d,a
	ld	c,l			; BC = L, zero-extended
	ld	b,#0
	jr	kos_mul16
