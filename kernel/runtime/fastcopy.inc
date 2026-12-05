
; Macro: KOS_FASTCOPY
; Inline forward copy: BC=length, HL=source,DE=destination with visible valid
; spans. Zero copies nothing; exit BC=0, HL/DE advanced. AF/BC/DE/HL
; clobbered; IX/IY/alternates preserved. No CALL/PUSH or SP/IFF/DAT change;
; not overlap-safe memmove. The macro contains29 instructions (literal loop
; bodies); labels9001$..9003$ must be unused in expansion scope. P/V from
; final LDI drives block repeat before any flag-changing instruction.
	.macro	KOS_FASTCOPY
	ld	a,b
	or	c
	jr	z,9003$
	ld	a,c
	and	#0x0F
	jr	z,9002$
9001$:
	ldi
	dec	a
	jr	nz,9001$
	ld	a,b
	or	c
	jr	z,9003$
9002$:
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	jp	pe,9002$
9003$:
	.endm
