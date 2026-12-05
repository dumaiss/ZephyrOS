; int memcmp(const void *a, const void *b, unsigned int n);
; sdcccall(1): HL = a, DE = b, n on the stack (removed by the callee);
; result in DE: the difference of the first unequal bytes, 0 if none.
	.module kos_memcmp
	.globl _memcmp
	.area _CODE
; ----------------------------------------------------------------------
; Routine: _memcmp
; Purpose:
;   Compare bounded byte spans and return signed ordering.
; Entry:
;   HL=a,DE=b,n stacked after return under SDCC callee-cleanup ABI.
; Exit:
;   DE=signed ordering result,0 for equal prefix; stacked n removed.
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
;   Valid readable nonwrapping extents; n0 no dereference. strncmp stops at
;   NUL; memcmp does not. SUB plus carry-derived high byte gives exact signed16 unsigned-byte difference.
; ----------------------------------------------------------------------
_memcmp::
	push	hl
	ld	hl,#4
	add	hl,sp
	ld	c,(hl)
	inc	hl
	ld	b,(hl)			; BC = n
	pop	hl
memcmp_next:
	ld	a,b
	or	c
	jr	z,memcmp_equal
	ld	a,(de)
	cp	(hl)
	jr	nz,memcmp_differ
	inc	hl
	inc	de
	dec	bc
	jr	memcmp_next
memcmp_equal:
	ld	de,#0
	jr	memcmp_return
memcmp_differ:
	ld	c,a			; *b
	ld	a,(hl)			; *a
	sub	c
	ld	e,a
	sbc	a,a
	ld	d,a
memcmp_return:
	pop	hl			; the return address
	pop	bc			; drop n
	jp	(hl)
