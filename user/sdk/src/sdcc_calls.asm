; sdcc_calls.asm: native SDK entry contracts and ordered implementation below.

	.module kos_sdcc_calls
	.globl ___sdcc_call_iy, ___sdcc_call_hl, ___sdcc_enter_ix

	.area _CODE

; ----------------------------------------------------------------------
; Routine: ___sdcc_call_iy
; Purpose:
;   Tail-jump through IY retaining caller frame.
; Entry:
;   IY/HL=visible target pointer and arguments in compiler ABI locations.
; Exit:
;   Tail JP into target; existing CALL return remains for target RET.
; Clobbers:
;   Only target ABI clobbers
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
;   Helper does not change registers,flags,stack,mapping or IFF; target owns
;   all effects.
; ----------------------------------------------------------------------
___sdcc_call_iy::
	jp	(iy)

; ----------------------------------------------------------------------
; Routine: ___sdcc_call_hl
; Purpose:
;   Tail-jump through HL retaining caller frame.
; Entry:
;   IY/HL=visible target pointer and arguments in compiler ABI locations.
; Exit:
;   Tail JP into target; existing CALL return remains for target RET.
; Clobbers:
;   Only target ABI clobbers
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
;   Helper does not change registers,flags,stack,mapping or IFF; target owns
;   all effects.
; ----------------------------------------------------------------------
___sdcc_call_hl::
	jp	(hl)

; ----------------------------------------------------------------------
; Routine: ___sdcc_enter_ix
; Purpose:
;   Transform compiler CALL frame into IX-based local frame and resume body.
; Entry:
;   Compiler CALL return above caller stack; IX=prior frame.
; Exit:
;   Pop continuation, push oldIX,IX=SP,tail JP to continuation.
; Clobbers:
;   HL, IX, flags from ADD IX,SP
; Stack:
;   Pop compiler continuation, push oldIX, setIX=SP and tail-jump; compiler
;   epilogue owns restoration. No independent local RET.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI or IM instruction; called target/service may have its own
;   interrupt contract. Alternate registers are not locally touched.
; Invariants:
;   Requires compiler epilogue to restore IX/frame. No mapping/IFF change;
;   stack content transformed without selecting another stack.
; Implementation walkthrough:
;   1. Remove compiler continuation before overwriting stack frame.
;   2. Save prior IX at frame base, then compute IX=SP for compiler locals.
;   3. Tail-enter body; compiler epilogue restores saved frame, no
;   independent RET here.
; ----------------------------------------------------------------------
___sdcc_enter_ix::
	; Phase 1 — Remove compiler continuation before overwriting stack frame.
	pop	hl
	; Phase 2 — Save prior IX at frame base, then compute IX=SP for compiler
	; locals.
	push	ix
	ld	ix, #0
	add	ix, sp
	; Phase 3 — Tail-enter body; compiler epilogue restores saved frame, no
	; independent RET here.
	jp	(hl)
