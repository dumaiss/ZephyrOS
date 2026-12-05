; char *strchr(const char *s, int c);  HL = s, DE = c, result in DE: the
; first byte equal to (char)c (the terminator when c is 0), else 0.
	.module kos_strchr
	.globl _strchr
	.area _CODE
; ----------------------------------------------------------------------
; Routine: _strchr
; Purpose:
;   Find first byte match including NUL.
; Entry:
;   HL=readable NUL string,DE=character(low byte).
; Exit:
;   DE=first match including NUL or0.
; Clobbers:
;   AF, DE, HL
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
;   Borrowed pointer returned; source unchanged. No null/range validation,
;   local stack/mapping/IFF change.
; ----------------------------------------------------------------------
_strchr::
	ld	a,(hl)
	cp	e
	jr	z,strchr_found
	or	a
	jr	z,strchr_none
	inc	hl
	jr	_strchr
strchr_found:
	ex	de,hl
	ret
strchr_none:
	ld	de,#0
	ret
