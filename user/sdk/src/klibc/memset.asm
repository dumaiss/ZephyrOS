; void *memset(void *dst, int c, unsigned int n);
; sdcccall(1): HL = dst, DE = c, n on the stack (removed by the callee);
; returns dst in DE.  The first byte is stored and spread with LDIR.
	.module kos_memset
	.globl _memset
	.area _CODE
; ----------------------------------------------------------------------
; Routine: _memset
; Purpose:
;   Spread a fill byte across writable destination.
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
_memset::
	push	hl			; dst
	ld	hl,#4
	add	hl,sp
	ld	c,(hl)
	inc	hl
	ld	b,(hl)			; BC = n
	pop	hl
	push	hl
	ld	a,b
	or	c
	jr	z,memset_done
	ld	(hl),e
	dec	bc
	ld	a,b
	or	c
	jr	z,memset_done
	ld	d,h
	ld	e,l
	inc	de
	ldir
memset_done:
	pop	de			; dst
	pop	hl			; the return address
	pop	bc			; drop n
	jp	(hl)
