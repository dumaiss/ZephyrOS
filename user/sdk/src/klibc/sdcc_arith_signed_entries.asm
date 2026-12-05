; sdcc_arith_signed_entries.asm: native SDK entry contracts and ordered implementation below.

	.module kos_sdcc_arith_signed_entries

	.globl __divsint
	.globl __modsint
	.globl __divslong
	.globl __modslong
	.globl _kos_divsint
	.globl _kos_modsint
	.globl _kos_divslong
	.globl _kos_modslong

	.area _CODE

; ----------------------------------------------------------------------
; Routine: __divsint
; Purpose:
;   Tail-alias signed16 quotient helper.
; Entry:
;   HL/DE=signed16 operands under SDCC ABI.
; Exit:
;   DE=signed quotient/remainder,zero divisor0.
; Clobbers:
;   AF, BC, DE, HL per C helper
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
;   Single JP into signed C helper, exact caller frame retained; no local
;   state or mapping/IFF transition.
; ----------------------------------------------------------------------
__divsint::
	jp	_kos_divsint
; ----------------------------------------------------------------------
; Routine: __modsint
; Purpose:
;   Tail-alias signed16 remainder helper.
; Entry:
;   HL/DE=signed16 operands under SDCC ABI.
; Exit:
;   DE=signed quotient/remainder,zero divisor0.
; Clobbers:
;   AF, BC, DE, HL per C helper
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
;   Single JP into signed C helper, exact caller frame retained; no local
;   state or mapping/IFF transition.
; ----------------------------------------------------------------------
__modsint::
	jp	_kos_modsint
; ----------------------------------------------------------------------
; Routine: __divslong
; Purpose:
;   Tail-alias signed32 quotient helper.
; Entry:
;   SDCC32-bit arithmetic ABI arguments (first DEHL, second stacked); tail
;   jump keeps exact caller frame.
; Exit:
;   Target C helper32-bit DEHL quotient/remainder; zero divisor0.
; Clobbers:
;   AF, BC, DE, HL per C helper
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
;   Single JP alias, no new frame, resource, mapping or IFF transition;
;   signed/unsigned body owns arithmetic contract.
; ----------------------------------------------------------------------
__divslong::
	jp	_kos_divslong
; ----------------------------------------------------------------------
; Routine: __modslong
; Purpose:
;   Tail-alias signed32 remainder helper.
; Entry:
;   SDCC32-bit arithmetic ABI arguments (first DEHL, second stacked); tail
;   jump keeps exact caller frame.
; Exit:
;   Target C helper32-bit DEHL quotient/remainder; zero divisor0.
; Clobbers:
;   AF, BC, DE, HL per C helper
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
;   Single JP alias, no new frame, resource, mapping or IFF transition;
;   signed/unsigned body owns arithmetic contract.
; ----------------------------------------------------------------------
__modslong::
	jp	_kos_modslong
