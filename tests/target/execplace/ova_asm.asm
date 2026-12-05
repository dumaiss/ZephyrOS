; Overlay A, a second module: conditional calls and jumps into overlay B
; and a tail jump into overlay C (test-only fixture).
	.module	ova_asm
	.globl	_b_entry
	.globl	_c_entry
	.area	_CODE
_a_cond::
	or	a
	call	z,_b_entry
	jp	nc,_b_entry
	jp	_c_entry
