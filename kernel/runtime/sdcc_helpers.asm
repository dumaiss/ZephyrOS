; Helper ownership: compiler call sites own argument layout, register ABI and
; the eventual frame epilogue. These helpers allocate no memory and establish
; no timing or complete-call stack bound.

; -----------------------------------------------------------------------------
; Minimal SDCC runtime helpers for the freestanding kernel.
;
; KonaOS is freestanding (no libsdcc is linked).  The canonical
; ___sdcc_call_iy trampoline already lives at the end of _CODE in
; kernel/irq/code_end.asm (the IRQ handler table needs it); this
; file adds the matching ___sdcc_call_hl variant in case the code
; generator selects it for a call pattern, plus the ___sdcc_enter_ix
; frame-setup helper the z80 code generator factors out when compiling
; for size (--opt-code-size) for functions reached through a stack
; argument frame.  All three are one-instruction or fixed sequence
; canonical implementations from the SDCC z80 runtime.
; -----------------------------------------------------------------------------

	.module sdcc_helpers
	.globl ___sdcc_call_hl, ___sdcc_enter_ix

	.area _CODE

; ----------------------------------------------------------------------
; Routine: ___sdcc_call_hl
; Purpose:
;   Freestanding compiler indirect-call tail trampoline.
; Entry:
;   HL=callable target, compiler CALL return already on stack.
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
___sdcc_call_hl::
	jp	(hl)

; ----------------------------------------------------------------------
; Routine: ___sdcc_enter_ix
; Purpose:
;   Compiler frame setup with factored-out prologue.
; Entry:
;   CALL return PC points to function body; IX is caller frame.
; Exit:
;   IX=new frame pointing to saved IX; JP body, old IX word replaces helper
;   return on stack.
; Clobbers:
;   HL, IX, F; other main/alternate registers untouched locally.
; Stack:
;   Pop helper PC, push old IX, set IX=SP and tail-jump; function epilogue
;   owns restoring IX.
; Mapping:
;   Fixed helper, readable/writable caller stack.
; Interrupts:
;   No IFF or DAT change; not a stack reservation/bound proof.
; ----------------------------------------------------------------------
___sdcc_enter_ix::
	pop	hl
	push	ix
	ld	ix, #0
	add	ix, sp
	jp	(hl)
