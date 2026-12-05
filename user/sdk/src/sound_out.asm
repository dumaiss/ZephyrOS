; sound_out.asm: native SDK entry contracts and ordered implementation below.

	.module sound_out
	.globl _sound_out

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _sound_out
; Purpose:
;   Issue one caller-authorized direct sound-port write.
; Entry:
;   A=port,L=value; exclusive sound ownership and INFO port.
; Exit:
;   One OUT, no validation/result.
; Clobbers:
;   C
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
;   No local SP/IFF/mapping changes, AF/DE/HL/IX/IY/alternates untouched;
;   hardware side effects belong to caller.
; ----------------------------------------------------------------------
_sound_out::
	ld	c,a
	out	(c),l
	ret
