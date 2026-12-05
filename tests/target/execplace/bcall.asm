; -----------------------------------------------------------------------------
; Placement fixtures: the banked adapter stand-in (test-only;
; tests/test_exeplace.py).  It reads the placer's compiler bank table, as
; the SDK's adapter does.
; -----------------------------------------------------------------------------

	.module	bcall
	.globl	_kos_bank_segments

	.area	_CODE
___sdcc_bcall_ehl::
	ld	a,(_kos_bank_segments)
	ret
