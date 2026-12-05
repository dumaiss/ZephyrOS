; sdcc_arith_entries.asm: native SDK entry contracts and ordered implementation below.

	.module kos_sdcc_arith_entries

	.globl __divulong
	.globl __modulong
	.globl _kos_divulong
	.globl _kos_modulong

	.area _CODE

; ----------------------------------------------------------------------
; Routine: __divulong
; Purpose:
;   Tail-alias unsigned32 quotient helper.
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
__divulong::
	jp	_kos_divulong
; ----------------------------------------------------------------------
; Routine: __modulong
; Purpose:
;   Tail-alias unsigned32 remainder helper.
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
__modulong::
	jp	_kos_modulong
