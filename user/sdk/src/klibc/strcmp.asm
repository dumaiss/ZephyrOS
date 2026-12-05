; int strcmp(const char *a, const char *b);  HL = a, DE = b, result in DE:
; the difference of the first unequal bytes as unsigned chars, 0 if equal.
	.module kos_strcmp
	.globl _strcmp
	.area _CODE
; ----------------------------------------------------------------------
; Routine: _strcmp
; Purpose:
;   Compare unsigned NUL strings for ordering.
; Entry:
;   HL/DE=readable NUL strings.
; Exit:
;   DE=exact signed16 unsigned-byte difference or0.
; Clobbers:
;   AF, C, DE, HL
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
;   Unsigned byte comparisons; source not modified; no bounds/null checks. No
;   local stack/IFF/mapping change.
; ----------------------------------------------------------------------
_strcmp::
	ld	a,(de)
	cp	(hl)
	jr	nz,strcmp_differ
	or	a
	jr	z,strcmp_equal
	inc	hl
	inc	de
	jr	_strcmp
strcmp_equal:
	ld	d,a
	ld	e,a
	ret
strcmp_differ:
	ld	c,a			; *b
	ld	a,(hl)			; *a
	sub	c
	ld	e,a
	sbc	a,a			; borrow: *a < *b, the high byte is FFh
	ld	d,a
	ret
