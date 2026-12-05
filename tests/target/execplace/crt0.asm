; -----------------------------------------------------------------------------
; Placement fixtures: the runtime stand-in (test-only; tests/test_exeplace.py).
;
; The shape the placer expects of the SDK runtime: the 93-byte gate area
; at 0100h holding the syscall scratch, the entry first in _CODE, and the
; veneer trampoline kos_vcall with its startup kos_vcall_init (stand-ins:
; these programs are linked and packed, not run).  The banked adapter is
; bcall.asm, linked only by the programs that make banked calls, as the
; SDK's archive member is.
; -----------------------------------------------------------------------------

	.module	crt0
	.globl	_main

	.area	_KOS_SDK_DATA
kos_scratch::
	.ds	16
	.ds	0x5D - 16

	.area	_CODE
kos_entry::
	call	_main
	ret
kos_vcall::
_kos_vcall_init::
	ret
