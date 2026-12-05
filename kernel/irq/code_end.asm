; Must be the final object contributing to _CODE.  irq_claim uses this
; linked boundary when checking that handlers reside in fixed nucleus code.
	.module irq_code_end
	.globl _irq_kernel_code_end, ___sdcc_call_iy
	.area _CODE

; ----------------------------------------------------------------------
; Routine: ___sdcc_call_iy
; Purpose:
;   Freestanding compiler indirect-call tail trampoline.
; Entry:
;   IY=callable target, compiler CALL return already on stack.
; Exit:
;   JP target; target RET returns directly to compiler site.
; Clobbers:
;   No register/flag effects locally; target owns ABI effects.
; Stack:
;   No extra return word or SP switch.
; Mapping:
;   Fixed trampoline/target must be executable in selected mapping.
; Interrupts:
;   No IFF or mapping change.
; ----------------------------------------------------------------------
___sdcc_call_iy::
	jp	(iy)

_irq_kernel_code_end::
