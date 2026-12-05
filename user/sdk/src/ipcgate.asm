; ipcgate.asm: native SDK entry contracts and ordered implementation below.

	.module kos_ipcgate

	.globl _kos_ipc_raw_call
	.globl _exe_runtime_error

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _kos_ipc_raw_call
; Purpose:
;   Distinguish carried structural refusal from signed carry-clear primary
;   status.
; Entry:
;   HL=four-byte raw request; packed block in0100h..1FFFh.
; Exit:
;   DE=signed primary status,error0 on carry-clear, or-errno/error1 on
;   carried rejection.
; Clobbers:
;   AF, DE, HL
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
;   Push address of error flag across RST30, then pop on BOTH paths. IX/IY
;   and BC not locally changed; gate preserves them. No DAT/IFF modification
;   outside gate.
; ----------------------------------------------------------------------
_kos_ipc_raw_call::
	ld	a,(hl)			; syscall number
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	inc	hl			; HL -> error flag
	ld	(hl),#0
	push	hl			; keep &error across the syscall
	ex	de,hl			; HL = argument block
	rst	0x30
	jp	nc,001$
	; Carry set: the request never reached the IPC layer.  Record it and
	; return -errno (the ABI error code is in A).
	pop	hl
	ld	(hl),#1
	jp	_exe_runtime_error
001$:
	pop	de			; discard &error (DE = &error)
	ex	de,hl			; DE = primary result, HL = &error
	ret
