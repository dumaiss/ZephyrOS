; segstart.asm: native SDK entry contracts and ordered implementation below.

	.module kos_segstart

	.globl kos_seg_start

	.area _CODE

; ----------------------------------------------------------------------
; Routine: kos_seg_start
; Purpose:
;   Return from startup hook for a program without CODE segments.
; Entry:
;   Permanent code and valid startup stack.
; Exit:
;   Return unchanged, no CODE cache in this unsegmented hook.
; Clobbers:
;   None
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
;   Placer supplies alternative veneer initializer for segmented programs. No
;   stack switch, IFF/mapping change or ownership.
; ----------------------------------------------------------------------
kos_seg_start::
	ret
