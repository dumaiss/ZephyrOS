; gate.asm: native SDK entry contracts and ordered implementation below.

	.module kos_gate

	.globl _exit
	.globl _getinfo
	.globl _reboot
	.globl _exe_runtime_error
	.globl _kos_exit_flush
	.globl _kos_scratch

SYS_EXIT    = 0x00
SYS_GETINFO = 0x04
SYS_REBOOT  = 0x0C

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _exit
; Purpose:
;   Attempt buffered output then terminate the current process with its
;   staged status.
; Entry:
;   HL=status; shared low scratch and permanent exit code/stack.
; Exit:
;   No return; flush failures ignored, raw EXIT; unexpected return traps
;   DI/HALT.
; Clobbers:
;   AF, BC, DE, HL via flush/syscall
; Stack:
;   Uses permanent caller stack until nonreturning kernel transition; no
;   local SP switch.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   RST30 gate owns normal mapping/IFF restoration. Unexpected carry-clear
;   nonreturning operation traps DI/HALT.
; Invariants:
;   Status staged BEFORE flush; low-data backup protects it from
;   event-handler marshaling. No local stack switch, accepted process
;   teardown abandons caller context.
; Implementation walkthrough:
;   1. Stage status before callbacks; event backup preserves low-data
;   section.
;   2. Attempt console/stream output, ignoring all failures.
;   3. Transfer to process teardown; no ordinary return, DI/HALT traps broken
;   contract.
; ----------------------------------------------------------------------
_exit::
	; Phase 1 — Stage status before callbacks; event backup preserves low-data
	; section.
	ld	(_kos_scratch),hl
	; Phase 2 — Attempt console/stream output, ignoring all failures.
	call	_kos_exit_flush
	; Phase 3 — Transfer to process teardown; no ordinary return, DI/HALT traps
	; broken contract.
	ld	a,#SYS_EXIT
	ld	hl,#_kos_scratch
	rst	0x30
	; SYS_EXIT never returns; trap a kernel contract violation.
	di
001$:
	halt
	jr	001$

; ----------------------------------------------------------------------
; Routine: _reboot
; Purpose:
;   Request controller reset and return only a carried refusal.
; Entry:
;   Shared low scratch and valid caller stack.
; Exit:
;   DE=-errno on carried refusal; successful controller reset does not
;   return.
; Clobbers:
;   AF, HL, DE
; Stack:
;   Uses permanent caller stack until nonreturning kernel transition; no
;   local SP switch.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   RST30 gate owns normal mapping/IFF restoration. Unexpected carry-clear
;   nonreturning operation traps DI/HALT.
; Invariants:
;   Returning nucleus reports ENODEV/EBUSY/EIO. Unexpected carry-clear return
;   traps DI/HALT; no direct ROM jump or local hardware quiesce.
; Implementation walkthrough:
;   1. Issue reset request through nucleus, not a local ROM jump.
;   2. Only carried refusal returns; unexpected accepted return traps.
;   3. Convert carried errno to signed16 DE for caller.
; ----------------------------------------------------------------------
_reboot::
	; Phase 1 — Issue reset request through nucleus, not a local ROM jump.
	ld	hl,#_kos_scratch
	ld	a,#SYS_REBOOT
	rst	0x30
	; Phase 2 — Only carried refusal returns; unexpected accepted return traps.
	jr	c,002$
	; SYS_REBOOT accepted never returns; trap a kernel contract violation.
	di
001$:
	halt
	jr	001$
002$:
	; Phase 3 — Convert carried errno to signed16 DE for caller.
	ld	e,a
	xor	a
	sub	e
	ld	e,a
	sbc	a,a
	ld	d,a
	ret

; ----------------------------------------------------------------------
; Routine: _getinfo
; Purpose:
;   Copy six-byte process metadata from shared scratch to caller output.
; Entry:
;   HL=writable six-byte record; direct output pointer validity is caller
;   precondition.
; Exit:
;   DE=6 after scratch-to-output copy, or negative carried errno.
; Clobbers:
;   AF, BC, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI; RST30 restores caller saved map/IFF. Shared low-data
;   scratch/requests require serialized wrapper use.
; Invariants:
;   Save output pointer at scratch+8 outside six-byte record. Shared scratch
;   serialized; no local IFF or DAT change beyond syscall restoration.
; ----------------------------------------------------------------------
_getinfo::
	ld	(_kos_scratch+8),hl
	ld	a,#SYS_GETINFO
	ld	hl,#_kos_scratch
	rst	0x30
	jp	c,_exe_runtime_error
	ld	de,(_kos_scratch+8)
	ld	hl,#_kos_scratch
	ld	bc,#6
	ldir
	ld	de,#6
	ret
