; Event trampoline backs up low SDK marshaling around a nonnested permanent callback.

	.module kos_event_trampoline
	.globl _kos_event_entry
	.globl ___sdcc_call_iy
	.globl s__KOS_SDK_DATA
	.globl l__KOS_SDK_DATA

SYS_EVENT_RETURN = 0x0E

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _kos_event_entry
; Purpose:
;   Protect low SDK marshaling around one nonnested event callback and
;   request event-frame return.
; Entry:
;   Nucleus event frame on permanent program stack; BC=permanent handler,
;   HL=count, DE=missed; IRQs enabled.
; Exit:
;   Handler returns locally; EVENT_RETURN redelivers/unwinds interrupted
;   frame, no ordinary return.
; Clobbers:
;   AF, BC, DE, HL, IY locally; interrupted registers restored by nucleus
; Stack:
;   Nucleus retained event frame and handler calls use permanent program
;   stack. Singleton93-byte save relies on nonnested event delivery.
; Mapping:
;   Trampoline,handler and save buffer remain permanent. Save nonzero linker
;   low-data extent, which must fit fixed93-byte capacity; accepted maps
;   use5Dh.
; Interrupts:
;   Entry IRQs enabled; normal path has no DI/EI. Unexpected EVENT_RETURN
;   return traps DI/HALT. Other SDK globals are not backed up.
; Invariants:
;   Save/restore linker-sized nonzero _KOS_SDK_DATA around handler; fixed
;   save capacity93bytes must cover linked length (accepted maps5Dh).
;   Singleton save relies on nonnested events. No normal-path DI/EI. Other
;   SDK globals are NOT preserved; handler avoids interrupted
;   parser/stdio/console state. Unexpected syscall return traps DI/HALT.
; Implementation walkthrough:
;   1. Preserve handler/count/missed while copying entire nonzero low-data
;   section to singleton save.
;   2. Recover arguments and invoke permanent handler through IY on program
;   stack.
;   3. Restore only marshaling bytes before EVENT_RETURN can resume
;   interrupted wrapper.
;   4. Ask nucleus to unwind/redeliver retained event frame; unexpected
;   return traps DI/HALT.
; ----------------------------------------------------------------------
_kos_event_entry::
	; Phase 1 — Preserve handler/count/missed while copying entire nonzero
	; low-data section to singleton save.
	push	hl			; count, for the handler
	push	de			; missed
	push	bc			; the handler itself
	; Save the program's argument blocks (the LDIR needs all three
	; register pairs, and the handler call needs them all).
	ld	hl,#s__KOS_SDK_DATA
	ld	de,#_kos_event_block_save
	ld	bc,#l__KOS_SDK_DATA
	ldir
	; Phase 2 — Recover arguments and invoke permanent handler through IY on
	; program stack.
	pop	bc
	pop	de
	pop	hl
	push	bc
	pop	iy
	call	___sdcc_call_iy		; handler(count, missed)
	; Put the interrupted call's blocks back before it resumes: its
	; staged request, or the reply it is about to read.
	; Phase 3 — Restore only marshaling bytes before EVENT_RETURN can resume
	; interrupted wrapper.
	ld	hl,#_kos_event_block_save
	ld	de,#s__KOS_SDK_DATA
	ld	bc,#l__KOS_SDK_DATA
	ldir
	; Phase 4 — Ask nucleus to unwind/redeliver retained event frame;
	; unexpected return traps DI/HALT.
	ld	a,#SYS_EVENT_RETURN
	rst	0x30
	; SYS_EVENT_RETURN never returns; trap a kernel contract violation.
	di
001$:
	halt
	jr	001$

; Fixed93-byte save capacity must cover nonzero l__KOS_SDK_DATA; accepted linked extent is93. All marshaling bytes are saved; other SDK globals are not.
	.area _DATA
_kos_event_block_save::
	.ds	93
