; int strncmp(const char *a, const char *b, unsigned int n);
; sdcccall(1): HL = a, DE = b, n on the stack (removed by the callee);
; result in DE as strcmp, 0 once n bytes compared equal.
	.module kos_strncmp
	.globl _strncmp
	.area _CODE
; ----------------------------------------------------------------------
; Routine: _strncmp
; Purpose:
;   Compare up to n unsigned string bytes, stopping at NUL.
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
_strncmp::
	push	hl
	ld	hl,#4
	add	hl,sp
	ld	c,(hl)
	inc	hl
	ld	b,(hl)			; BC = n
	pop	hl
strncmp_next:
	ld	a,b
	or	c
	jr	z,strncmp_equal
	ld	a,(de)
	cp	(hl)
	jr	nz,strncmp_differ
	or	a
	jr	z,strncmp_equal
	inc	hl
	inc	de
	dec	bc
	jr	strncmp_next
strncmp_equal:
	ld	de,#0
	jr	strncmp_return
strncmp_differ:
	ld	c,a			; *b
	ld	a,(hl)			; *a
	sub	c
	ld	e,a
	sbc	a,a
	ld	d,a
strncmp_return:
	pop	hl			; the return address
	pop	bc			; drop n
	jp	(hl)
