; viewgate.asm: native SDK entry contracts and ordered implementation below.

	.module kos_viewgate

	.globl _vopen
	.globl _vclose
	.globl _vreplace
	.globl _exe_runtime_error

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _vopen
; Purpose:
;   Open prepared DATA descriptor as zone top.
; Entry:
;   HL=nonnull accessible kview whose first byte is prepared DATA id.
; Exit:
;   DE=0 or negative carried errno; map changes only on success.
; Clobbers:
;   AF, BC, DE, HL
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
;   Permanent code/stack remain visible across zone change. RST28 preserves
;   caller IFF; no allocation, descriptor free or CODE activation. IX/IY not
;   locally modified.
; ----------------------------------------------------------------------
_vopen::
	ld	l,(hl)
	ld	h,#0x01			; KOS_VIEW_OP_OPEN
	jr	view_op

; ----------------------------------------------------------------------
; Routine: _vreplace
; Purpose:
;   Replace DATA zone top without separate close/open.
; Entry:
;   HL=top descriptor,DE=replacement descriptor, both nonnull/readable.
; Exit:
;   DE=0 or negative carried errno; old top closed and replacement shown on
;   success.
; Clobbers:
;   AF, BC, DE, HL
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
;   Pass E=oldid,L=newid,H=REPLACE. Code/stack must survive zone map; vector
;   restores caller IFF. No object or descriptor ownership transfer.
; ----------------------------------------------------------------------
_vreplace::
	ld	a,(hl)			; E = the replaced view
	ex	de,hl
	ld	e,a
	ld	l,(hl)			; L = the view shown in its place
	ld	h,#0x05			; KOS_VIEW_OP_REPLACE
	jr	view_op

; ----------------------------------------------------------------------
; Routine: _vclose
; Purpose:
;   Close DATA zone top and restore predecessor/home pages.
; Entry:
;   HL=nonnull accessible kview whose first byte is prepared DATA id.
; Exit:
;   DE=0 or negative carried errno; map changes only on success.
; Clobbers:
;   AF, BC, DE, HL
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
;   Permanent code/stack remain visible across zone change. RST28 preserves
;   caller IFF; no allocation, descriptor free or CODE activation. IX/IY not
;   locally modified.
; ----------------------------------------------------------------------
_vclose::
	ld	l,(hl)
	ld	h,#0x02			; KOS_VIEW_OP_CLOSE
view_op:
	rst	0x28
	jp	c,_exe_runtime_error	; A = errno -> DE = -errno
	ld	de,#0
	ret
