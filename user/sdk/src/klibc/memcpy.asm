; void *memcpy(void *dst, const void *src, unsigned int n);
; sdcccall(1): HL = dst, DE = src, n on the stack (removed by the callee);
; returns dst in DE.  An unrolled LDI run: 16.6 T-states a byte.
	.module kos_memcpy
	.globl _memcpy
	.area _CODE
; ----------------------------------------------------------------------
; Routine: _memcpy
; Purpose:
;   Copy nonoverlapping bytes with unrolled LDI runs.
; Entry:
;   HL=dst,DE=src or fill int,n stacked after return.
; Exit:
;   DE=original dst; stacked n removed.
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
;   Valid nonwrapping extents. memcpy nonoverlap, memmove overlap-safe
;   direction, memset low fill byte. n0 no memory access. IX/IY and alternate
;   sets untouched; no mapping/IFF changes.
; ----------------------------------------------------------------------
_memcpy::
	push	hl			; dst, for the return value
	ld	hl,#4
	add	hl,sp
	ld	c,(hl)
	inc	hl
	ld	b,(hl)			; BC = n
	pop	hl
	push	hl
	ex	de,hl			; HL = src, DE = dst
	ld	a,b
	or	c
	jr	z,memcpy_done
	ld	a,c
	and	#0x0F
	jr	z,memcpy_16
memcpy_1:
	ldi
	dec	a
	jr	nz,memcpy_1
	ld	a,b
	or	c
	jr	z,memcpy_done
memcpy_16:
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
	jp	pe,memcpy_16
memcpy_done:
	pop	de			; dst
	pop	hl			; the return address
	pop	bc			; drop n
	jp	(hl)
