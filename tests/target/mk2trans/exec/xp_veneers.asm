; -----------------------------------------------------------------------------
; Executable-zone proof image: the veneers and the compiler bank table, in
; the shape the placer generates (tools/exeplace.py placed_link_mk2;
; test-only, tests/test_mk2_transitions.py).
;
; Segments: 1 = overlay A and 2 = overlay B in CODE zone 1 ("exec",
; 8000h-BFFFh), 3 = overlay C in CODE zone 2 ("aux", 6000h-7FFFh),
; 4 = a DATA segment (no CODE view), 9 = no segment.
; -----------------------------------------------------------------------------

	.module	xp_veneers
	.globl	kos_vcall

	.macro	VENEER name, segment, target
	.globl	target
name::
	call	kos_vcall
	.db	segment
	.dw	target
	.endm

	.area	_CODE

	VENEER	_xv_anop, 1, _a_nop
	VENEER	_xv_a8, 1, _a8
	VENEER	_xv_a16, 1, _a16
	VENEER	_xv_a32, 1, _a32
	VENEER	_xv_astk, 1, _astk
	VENEER	_xv_aba, 1, _a_aba
	VENEER	_xv_a_leaf, 1, _a_leaf
	VENEER	_xv_a_self, 1, _a_self
	VENEER	_xv_a_to_c, 1, _a_to_c
	VENEER	_xv_a_sys, 1, _a_sys
	VENEER	_xv_a_rec, 1, _a_rec
	VENEER	_xv_a_data, 1, _a_data
	VENEER	_xv_b_mid, 2, _b_mid
	VENEER	_xv_b_rec, 2, _b_rec
	VENEER	_xv_c_back, 3, _c_back
	VENEER	_xv_bad_data, 4, _a16
	VENEER	_xv_bad_id, 9, _a16

; The compiler bank table: SDCC bank ordinal n (b_<fn> = n) -> segment id.
_kos_bank_segments::
	.db	1, 2, 3, 0, 0, 0, 0, 0
