; unsigned int strlen(const char *s);  HL = s, result in DE.
; CPIR from BC = 0 counts down to the terminator: the length is -BC - 1.
	.module kos_strlen
	.globl _strlen
	.area _CODE
; ----------------------------------------------------------------------
; Routine: _strlen
; Purpose:
;   Count bytes before NUL with CPIR.
; Entry:
;   HL=readable NUL string ending in addressable storage.
; Exit:
;   DE=16-bit length.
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
;   CPIR startsBC0 (up to65536probes); caller guarantees terminator. No local
;   mapping/IFF/stack change.
; ----------------------------------------------------------------------
_strlen::
	xor	a
	ld	b,a
	ld	c,a
	cpir
	ld	a,c
	cpl
	ld	e,a
	ld	a,b
	cpl
	ld	d,a
	ret
