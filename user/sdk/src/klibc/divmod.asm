; divmod.asm: native SDK entry contracts and ordered implementation below.

	.module kos_divmod

	.globl _kos_divmod16
	.globl _kos_divmod32

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _kos_divmod16
; Purpose:
;   Replace a two-byte unsigned value by quotient and return small-base
;   remainder.
; Entry:
;   HL=writable little-endian16/32-bit value; DE=base2..255.
; Exit:
;   Value replaced by quotient; DE=remainder.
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
;   Shared byte loop processes most-significant byte first. No zero-base
;   guard here; formatters require base<=16 for digit table. Stack unchanged
;   except caller return.
; ----------------------------------------------------------------------
_kos_divmod16::
	inc	hl			; the most significant byte
	ld	b,#2
	jr	kos_divmod_bytes
; ----------------------------------------------------------------------
; Routine: _kos_divmod32
; Purpose:
;   Replace a four-byte unsigned value by quotient and return small-base
;   remainder.
; Entry:
;   HL=writable little-endian16/32-bit value; DE=base2..255.
; Exit:
;   Value replaced by quotient; DE=remainder.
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
;   Shared byte loop processes most-significant byte first. No zero-base
;   guard here; formatters require base<=16 for digit table. Stack unchanged
;   except caller return.
; ----------------------------------------------------------------------
_kos_divmod32::
	inc	hl
	inc	hl
	inc	hl
	ld	b,#4
kos_divmod_bytes:
	ld	c,e			; C = base
	xor	a			; A = remainder
kos_divmod_byte:
	; A:(HL) / C -> quotient byte in (HL), remainder in A.
	ld	e,(hl)
	ld	d,#8
kos_divmod_bit:
	sla	e
	rla				; remainder * 2 + bit; carry = bit 8
	jr	c,kos_divmod_fit
	cp	c
	jr	c,kos_divmod_next
kos_divmod_fit:
	sub	c
	inc	e			; quotient bit
kos_divmod_next:
	dec	d
	jr	nz,kos_divmod_bit
	ld	(hl),e
	dec	hl
	djnz	kos_divmod_byte
	ld	e,a
	ld	d,#0
	ret
