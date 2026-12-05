; KonaOS Mk2 common device-event delivery core.
; The handler runs in the interrupted working context with its exact zones.
; SYS_EVENT_RETURN closes handler-owned views before restoring registers.
; The 22-byte program-stack frame contains HL'/DE'/BC'/AF' at +0, the main
; IY/IX/HL/DE/BC/AF set at +8, and PC at +20. The stack uses permanent pages
; outside every zone. Delivery builds below the interrupted SP.
; IRQ and syscall exits deliver only while returning to the owning process;
; otherwise they return to their gate. The trampoline returns through
; SYS_EVENT_RETURN; unwind restores the frame and leaves through EI; RET.
; Common state remains visible in working, system and driver contexts.

	.module event_common
	.include "hardware.inc"
	.include "memory.inc"
	.include "map_ops.inc"

	.globl _kos_event_irq_exit
	.globl _kos_event_syscall_exit
	.globl _kos_event_post_bank
	.globl _kos_event_return_frame
	.globl _kos_event_pick
	.globl _kos_event_pick_keep
	.globl _kos_event_enter
	.globl _kos_event_unwind
	.globl _kos_event_table
	.globl _kos_event_in_handler
	.globl _kos_event_frame
	.globl _kos_event_frame_latch
	.globl _kos_event_row
	.globl _kos_event_latch
	.globl _kos_event_maybe
	.globl irq_saved_sp, irq_common_sp, irq_saved_latch
	.globl kos_gate_saved_sp, kos_gate_saved_latch, kos_gate_saved_iff
	.globl kos_gate_result_a, kos_gate_result_c, kos_gate_result_hl

; Table shape, byte for byte: kernel/event/event.h owns the C view and
; tests/test_events.py pins the two together.
EVENT_MAX   = 4                     ; KOS_EVENT_MAX
EVENT_ROW   = 12                    ; KOS_EVENT_ROW_SIZE
EVENT_SLOTS = 7                     ; KOS_EVENT_IN_HANDLER_SIZE
EVENT_OFF_BANK = 1                  ; KOS_EVENT_OFF_BANK
EVENT_OFF_PENDING = 2
EVENT_OFF_TRAMPOLINE = 6
EVENT_OFF_HANDLER = 8

; Eighteen saved register bytes, AF and PC.
EVENT_SAVED_REGS = 18
EVENT_FRAME_SIZE = 22

	.area _COMMON

; ----------------------------------------------------------------------
; Routine: _kos_event_pick
; Purpose:
;   C ABI wrapper for common delivery scan.
; Entry:
;   IRQs masked, kos_event_latch set, common table initialized.
; Exit:
;   DE=row address or0 (sdcccall(1)); kos_event_row agrees.
; Clobbers:
;   AF, DE, HL; BC/IX/IY saved; alternate sets untouched.
; Stack:
;   Three saved register words plus scan CALL; no SP switch.
; Mapping:
;   Common code/state only; no DAT change.
; Interrupts:
;   Caller serializes scan/post and owns DI/EI.
; ----------------------------------------------------------------------
_kos_event_pick::
	push	bc
	push	ix
	push	iy
	call	_kos_event_pick_core
	pop	iy
	pop	ix
	pop	bc
	ex	de,hl
	ret

; ----------------------------------------------------------------------
; Routine: _kos_event_pick_keep
; Purpose:
;   Scan while preserving gate ABI-live registers.
; Entry:
;   IRQs masked, kos_event_latch set.
; Exit:
;   kos_event_row=deliverable row or0.
; Clobbers:
;   AF, HL; BC/DE/IX/IY preserved; alternate sets untouched.
; Stack:
;   Four saved words and scan CALL; current gate/transition stack.
; Mapping:
;   Common code/state only.
; Interrupts:
;   No IFF change; called by masked IRQ/syscall exits.
; ----------------------------------------------------------------------
_kos_event_pick_keep::
	push	bc
	push	de
	push	ix
	push	iy
	call	_kos_event_pick_core
	pop	iy
	pop	ix
	pop	de
	pop	bc
	ret

; ----------------------------------------------------------------------
; Routine: _kos_event_pick_core
; Purpose:
;   Select lowest deliverable pending row and rebuild advisory hint.
; Entry:
;   kos_event_latch describes target return context, IRQs masked; valid live
;   owner pids.
; Exit:
;   HL and kos_event_row=row or0; hint set if examined row has pending,
;   cleared/rebuilt on full scan.
; Clobbers:
;   AF, BC, DE, HL, IX; IY/alternate sets untouched.
; Stack:
;   One local PUSH IX/POP HL on success; no SP switch.
; Mapping:
;   Common code/table; no context select.
; Interrupts:
;   No DI/EI; callers mask IRQs, no nested handler delivery.
; Implementation walkthrough:
;   1. Return without scanning for system context or already-zero hint.
;   2. Otherwise clear hint,
;   visit live rows with pending, set hint before testing identity/handler
;   flag. 3. Publish first matching row or zero after exhaustion. Early
;   success leaves hint set for later draining; no counters consumed or
;   rollback.
; ----------------------------------------------------------------------
_kos_event_pick_core::
	; Phase 1: return for system context or zero hint; otherwise clear/rebuild.
	ld	a,(_kos_event_latch)
	KOS_MAP_IS_PROGRAM
	jr	nz,event_pick_none
	ld	a,(_kos_event_maybe)
	or	a
	jr	z,event_pick_none
	xor	a
	ld	(_kos_event_maybe),a
	ld	a,(_kos_event_latch)
	ld	c,a
	ld	ix,#_kos_event_table
	ld	b,#EVENT_MAX
	; Phase 2: rebuild hint for pending rows before matching identity/nonnesting.
event_pick_row:
	ld	a,0(ix)			; owner: 0 marks a free row
	or	a
	jr	z,event_pick_next
	ld	a,EVENT_OFF_PENDING(ix)	; it needs pending events
	or	EVENT_OFF_PENDING+1(ix)
	jr	z,event_pick_next
	ld	a,#1			; some row still holds pending events
	ld	(_kos_event_maybe),a
	ld	a,EVENT_OFF_BANK(ix)	; the owner's bank must be the latch's
	cp	c
	jr	nz,event_pick_next
	ld	e,0(ix)			; and no handler of that process may
	ld	d,#0			; be running
	ld	hl,#_kos_event_in_handler
	add	hl,de
	ld	a,(hl)
	or	a
	jr	nz,event_pick_next
	; Phase 3: publish first deliverable row; otherwise shared zero exit.
	push	ix
	pop	hl
	ld	(_kos_event_row),hl
	ret
event_pick_next:
	ld	de,#EVENT_ROW
	add	ix,de
	djnz	event_pick_row
event_pick_none:
	ld	hl,#0
	ld	(_kos_event_row),hl
	ret

; ----------------------------------------------------------------------
; Routine: _kos_event_enter
; Purpose:
;   Commit delivery and transfer to process trampoline.
; Entry:
;   Selected kos_event_row, kos_event_latch and owner frame valid, IRQs
;   masked.
; Exit:
;   Handler active, counters cleared; BC=handler,HL=pending,DE=missed,
;   EI/RETI to trampoline.
; Clobbers:
;   Main AF/BC/DE/HL/IX/SP internally; interrupted state belongs to frame;
;   IY/alternate sets not directly modified.
; Stack:
;   Restore mapping before moving SP to owner frame; push trampoline
;   immediately below frame for RETI.
; Mapping:
;   Common code/row visible, working image and permanent frame pages
;   restored before stack access.
; Interrupts:
;   Caller masks; EI directly precedes RETI, so handler runs enabled.
; Implementation walkthrough:
;   1. Mark owner active and save page-zero identity per pid. 2. Restore
;   target mapping before frame SP. 3. Push trampoline, snapshot/drain both
;   counters and load handler pointer, EI/RETI. Frame survives below handler
;   stack until EVENT_RETURN; no validation or local unwind.
; ----------------------------------------------------------------------
_kos_event_enter::
	; Phase 1: mark handler active and retain mapping identity per owner.
	ld	ix,(_kos_event_row)
	ld	e,0(ix)
	ld	d,#0
	ld	hl,#_kos_event_in_handler
	add	hl,de
	ld	(hl),#1
	ld	hl,#_kos_event_frame_latch
	add	hl,de
	ld	a,(_kos_event_latch)	; the exact latch, for EVENT_RETURN
	ld	(hl),a
	ld	a,(_kos_event_latch)
	; Phase 2: restore frame visibility before switching SP to its process.
	KOS_MAP_RESTORE
	sla	e			; the frame array is one word per process
	rl	d
	ld	hl,#_kos_event_frame
	add	hl,de
	ld	a,(hl)
	inc	hl
	ld	h,(hl)
	ld	l,a
	ld	sp,hl			; the frame memory is visible again
	ld	l,EVENT_OFF_TRAMPOLINE(ix)
	ld	h,EVENT_OFF_TRAMPOLINE+1(ix)
	push	hl			; the RETI target, below the frame
	; Phase 3: snapshot/drain counters and transfer through adjacent EI/RETI.
	ld	l,EVENT_OFF_PENDING(ix)
	ld	h,EVENT_OFF_PENDING+1(ix)
	ld	e,EVENT_OFF_PENDING+2(ix)
	ld	d,EVENT_OFF_PENDING+3(ix)
	xor	a
	ld	EVENT_OFF_PENDING(ix),a
	ld	EVENT_OFF_PENDING+1(ix),a
	ld	EVENT_OFF_PENDING+2(ix),a
	ld	EVENT_OFF_PENDING+3(ix),a
	ld	c,EVENT_OFF_HANDLER(ix)
	ld	b,EVENT_OFF_HANDLER+1(ix)
	ei
	reti

; ----------------------------------------------------------------------
; Routine: _kos_event_unwind
; Purpose:
;   Consume saved delivery frame and resume interrupted program.
; Entry:
;   HL=valid 22-byte frame, kos_event_latch set, IRQs masked.
; Exit:
;   Primary/alternate register sets restored, PC consumed, IRQs enabled.
; Clobbers:
;   Frame supplies all restored registers; no separate register-preservation
;   promise.
; Stack:
;   Mapping restored before SP=frame; pop alternate then primary words and
;   RET consumes PC.
; Mapping:
;   Common code survives; frame permanent process pages visible in restored
;   working context.
; Interrupts:
;   EI immediately before RET; NMI may arrive at any boundary and never
;   remaps.
; Implementation walkthrough:
;   1. Restore working mapping and select frame stack. 2. Pop HL/DE/BC
;   alternate and AF alternate, then main IY/IX/HL/DE/BC/AF. 3. EI/RET
;   consumes interrupted PC. No frame validation, disabled-IFF preservation
;   or cleanup beyond frame consumption.
; ----------------------------------------------------------------------
_kos_event_unwind::
	; Phase 1: mapping must precede frame SP.
	ld	a,(_kos_event_latch)
	KOS_MAP_RESTORE
	ld	sp,hl
	; Phase 2: consume saved alternate set before primary register words.
	exx
	pop	hl			; HL'
	pop	de			; DE'
	pop	bc			; BC'
	exx
	ex	af,af'
	pop	af			; AF'
	ex	af,af'
	pop	iy
	pop	ix
	pop	hl
	pop	de
	pop	bc
	pop	af
	; Phase 3: restore enabled execution only after full frame is consumed.
	ei
	ret

; ----------------------------------------------------------------------
; Routine: _kos_event_post_bank
; Purpose:
;   Resolve served process identity for driver posting.
; Entry:
;   A=in_irq; common IRQ/gate saved identities coherent.
; Exit:
;   A=L=served working page-zero identity; fallback is gate saved latch.
; Clobbers:
;   AF, L; H/BC/DE/IX/IY and alternate sets untouched.
; Stack:
;   Ordinary current CALL frame, no SP switch.
; Mapping:
;   Reads common saved state; no DAT select despite context predicate macro.
; Interrupts:
;   No IFF change; nonnested IRQ uses interrupted identity only for working
;   context.
; Implementation walkthrough:
;   1. Non-IRQ goes directly to gate fallback. 2. IRQ checks whether
;   interrupted mapping names program. 3. Return interrupted identity if so,
;   otherwise active gate identity. No independent owner validation or
;   mapping repair.
; ----------------------------------------------------------------------
_kos_event_post_bank::
	; Phase 1: non-IRQ chooses gate; IRQ tests interrupted context.
	or	a
	jr	z,event_post_bank_gate
	ld	a,(irq_saved_latch)
	KOS_MAP_IS_PROGRAM
	jr	nz,event_post_bank_gate
	ld	a,(irq_saved_latch)
	jr	event_post_bank_have
	; Phase 2 fallback: system IRQ is attributed to active gate caller.
event_post_bank_gate:
	ld	a,(kos_gate_saved_latch)
	; Phase 3: expose chosen identity in byte-return registers.
event_post_bank_have:
	ld	l,a
	ret

; ----------------------------------------------------------------------
; Routine: _kos_event_return_frame
; Purpose:
;   Resolve trampoline frame above its syscall RST return.
; Entry:
;   Active gate saved SP points to RST return PC.
; Exit:
;   DE=kos_gate_saved_sp+2 (sdcccall(1)).
; Clobbers:
;   F, DE, HL; A/BC/IX/IY and alternate sets untouched.
; Stack:
;   Reads saved SP, no SP switch.
; Mapping:
;   Common saved state; pointer returned without frame dereference.
; Interrupts:
;   No IFF change; caller validates delivery state.
; ----------------------------------------------------------------------
_kos_event_return_frame::
	ld	hl,(kos_gate_saved_sp)
	ld	de,#2
	add	hl,de
	ex	de,hl			; sdcccall(1): a 16-bit result is in DE
	ret

; ----------------------------------------------------------------------
; Routine: _kos_event_irq_exit
; Purpose:
;   Build event frame from IRQ transition saves before program return.
; Entry:
;   Restored interrupted mapping, IRQs masked; irq_saved_sp holds AF/PC and
;   irq_common_sp register block.
; Exit:
;   When no event is deliverable, returns; otherwise transfers through
;   _kos_event_enter.
; Clobbers:
;   AF, DE, HL on no-delivery path, BC/IX on transfer; gate restores frame-
;   owned registers. Alternate sets untouched locally.
; Stack:
;   Copy18 register bytes below foreground AF/PC creates22-byte frame;
;   current transition stack retained until enter.
; Mapping:
;   Common code/state and foreground permanent stack visible; reject PC high
;   byte at/above common.
; Interrupts:
;   Masked throughout frame construction, enter owns EI/RETI.
; Implementation walkthrough:
;   1. Reject nonapplication return PC and scan against saved mapping. 2.
;   Copy transition register block below foreground AF/PC. 3. Publish frame
;   pointer for selected owner then JP enter; no-delivery keeps transition
;   frame for ordinary IRQ cleanup.
; ----------------------------------------------------------------------
_kos_event_irq_exit::
	; Phase 1: accept only application PC and a selected deliverable row.
	ld	hl,(irq_saved_sp)
	ld	de,#3
	add	hl,de
	ld	a,(hl)			; the interrupted PC's high byte
	cp	#>KOS_COMMON_BASE	; application code lives below common
	ret	nc
	ld	a,(irq_saved_latch)
	ld	(_kos_event_latch),a
	call	_kos_event_pick_keep
	ld	hl,(_kos_event_row)
	ld	a,h
	or	l
	ret	z
	; Build the frame below the interrupted stack.
	ld	hl,(irq_saved_sp)
	ld	de,#-(EVENT_FRAME_SIZE - 4)
	add	hl,de			; HL = the frame
	ex	de,hl
	ld	hl,(irq_common_sp)	; the saved registers, HL' first
	; Phase 2: copy saved eighteen bytes below existing AF/PC pair.
	ld	bc,#EVENT_SAVED_REGS
	ldir
	; Record the frame for its owner, then enter.
	ld	hl,(irq_saved_sp)
	ld	de,#-(EVENT_FRAME_SIZE - 4)
	add	hl,de
	; Phase 3: publish process-owned frame before nonreturning enter.
	push	hl
	ld	ix,(_kos_event_row)
	ld	e,0(ix)
	ld	d,#0
	sla	e
	rl	d
	ld	hl,#_kos_event_frame
	add	hl,de
	pop	de
	ld	(hl),e
	inc	hl
	ld	(hl),d
	jp	_kos_event_enter

; ----------------------------------------------------------------------
; Routine: _kos_event_syscall_exit
; Purpose:
;   Build delivery frame carrying syscall results.
; Entry:
;   Caller mapping/SP restored, IRQs masked, saved IFF/result globals valid,
;   preserved ABI registers live.
; Exit:
;   No-delivery returns to gate; delivery never returns and transfers to
;   trampoline.
; Clobbers:
;   AF, HL on no-delivery path; transfer saves main/alternate registers into
;   frame and uses BC/DE/IX as scratch.
; Stack:
;   Remove this helper CALL return so RST PC is frame top, push
;   result/register words below it, publish SP.
; Mapping:
;   Common code/state, permanent program stack pages visible, return PC
;   below common.
; Interrupts:
;   Disabled original IFF refuses delivery; enabled path still masked until
;   enter EI/RETI.
; Implementation walkthrough:
;   1. Require saved enabled IFF and application PC, then scan. 2. Discard
;   helper return and push syscall AF/HL plus ABI/alternate state below RST
;   PC. 3. Publish owner frame and JP enter. No delivery leaves helper CALL
;   frame for RET; no duplicated result publication.
; ----------------------------------------------------------------------
_kos_event_syscall_exit::
	; Phase 1: require enabled application return and deliverable row.
	ld	a,(kos_gate_saved_iff)
	or	a
	ret	z			; the caller had interrupts masked
	ld	hl,(kos_gate_saved_sp)
	inc	hl
	ld	a,(hl)			; the return PC's high byte
	cp	#>KOS_COMMON_BASE
	ret	nc
	ld	a,(kos_gate_saved_latch)
	ld	(_kos_event_latch),a
	call	_kos_event_pick_keep
	ld	hl,(_kos_event_row)
	ld	a,h
	or	l
	ret	z
	; Build the frame by pushing downward from the caller's SP; the RST
	; return address is already at the top of it (the frame's PC).  This
	; call's own return address goes first, so that the RST return
	; address is exactly the frame's PC and the unwind leaves SP at the
	; caller's SP (as the IRQ path does).  Offsets are relative to the 22-byte frame.
	; Phase 2: discard helper return so RST PC caps reconstructed result frame.
	pop	hl
	ld	a,(kos_gate_result_c)
	rra				; the result flag -> carry
	ld	a,(kos_gate_result_a)
	push	af			; +18: AF, as the syscall returns it
	push	bc			; +16
	push	de			; +14
	ld	hl,(kos_gate_result_hl)
	push	hl			; +12: the primary result
	push	ix			; +10
	push	iy			; +8
	ex	af,af'
	push	af			; +6: AF', unspecified across a syscall
	ex	af,af'
	exx
	push	bc			; +4
	push	de			; +2
	push	hl			; +0
	exx
	; Record the frame for its owner: SP is the frame.
	; Phase 3: publish frame SP for selected owner before enter.
	ld	hl,#0
	add	hl,sp
	push	hl
	ld	ix,(_kos_event_row)
	ld	e,0(ix)
	ld	d,#0
	sla	e
	rl	d
	ld	hl,#_kos_event_frame
	add	hl,de
	pop	de
	ld	(hl),e
	inc	hl
	ld	(hl),d
	jp	_kos_event_enter

; ---------------------------------------------------------------------------
; State, all of it common memory: the table and the delivery state are read
; while the application's own latch is in force (the delivery) and while the
; driver's window is mapped (event_post).
; ---------------------------------------------------------------------------
	.area _COMMON_DATA
_kos_event_table::
	.ds	EVENT_MAX * EVENT_ROW
_kos_event_in_handler::
	.ds	EVENT_SLOTS
_kos_event_frame::		; one word per process slot
	.ds	EVENT_SLOTS * 2
_kos_event_frame_latch::
	.ds	EVENT_SLOTS
_kos_event_row::
	.ds	2
_kos_event_latch::
	.ds	1
_kos_event_maybe::		; 1 while some row may hold pending events
	.ds	1
