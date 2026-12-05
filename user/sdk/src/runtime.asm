; runtime.asm: native SDK entry contracts and ordered implementation below.

	.module kos_runtime

	.globl _exe_runtime_error
	.globl _kos_scratch
	.globl kos_scratch
	.globl _kos_ipc_raw_req
	.globl _kos_ipc_call_block

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _exe_runtime_error
; Purpose:
;   Convert positive native errno to signed16 SDK result.
; Entry:
;   A=positive native errno.
; Exit:
;   DE=-errno16-bit; no memory changes.
; Clobbers:
;   AF, DE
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
;   Tail entry uses existing caller return on stack; no SP switch, IRQ or
;   mapping operation; BC/HL/IX/IY and alternate sets untouched.
; ----------------------------------------------------------------------
_exe_runtime_error::
	ld	e,a
	ld	d,#0
	xor	a
	sub	e
	ld	e,a
	ld	a,#0
	sbc	a,d
	ld	d,a
	ret

; Declare ordinary BSS after code even in NO_CRT0 programs.  The linker
; fixes _KOS_SDK_DATA at its independent low address, so it must not alter
; the normal _CODE -> _RCONST -> _DATA placement order.
	.area _RCONST
	.area _DATA

; Program-owned gate-visible singleton state:16byte typed overlay,4byte raw
; request,44byte CALL block. Namespace blocks complete linked93byte section.
; Foreground wrappers serialize staging/reply lifetime; event trampoline saves
; this nonzero section only, with fixed93byte capacity checked by linked layout.
	.area _KOS_SDK_DATA

; Gate-visible state.  The sizes are pinned by the public ABI and by
; tests/test_ipc_selftest.py: scratch 16, raw request 4, call block 44.
; The object and namespace blocks live beside these in nsgate.asm; the
; two areas together are the 93 bytes exe.mk places before executable
; code and are loaded as writable zeroes.
_kos_scratch::
kos_scratch::
	.ds	16
_kos_ipc_raw_req::
	.ds	4
_kos_ipc_call_block::
	.ds	44
