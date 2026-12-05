; Common IM2 source stubs and the non-nested Mk2 DAT interrupt gate.
; The gate saves the mapping value and dispatches in the system context.
	.module irq_entry
	.include "hardware.inc"
	.include "memory.inc"
	.include "map_ops.inc"
	.include "irq.inc"

	.globl _irq_dispatch
	.globl _irq_active_source
	.globl irq_common_entry
	.globl irq_ctc0_stub, irq_ctc1_stub, irq_ctc2_stub, irq_ctc3_stub
	.globl irq_sio0_stub, irq_sio1_stub, irq_ff_unexpected
	.globl irq_saved_sp, irq_saved_latch, irq_common_sp
	.globl irq_transition_stack, irq_transition_stack_top
	.globl irq_isr_stack, irq_isr_stack_top
	.globl _irq_arch_lock, _irq_arch_unlock
	.globl _irq_kernel_code_end
	.globl _kos_event_irq_exit

	.area _COMMON

; ----------------------------------------------------------------------
; Routine: irq_ctc0_stub
; Purpose:
;   IM2 source 0 forwarding stub.
; Entry:
;   CPU IRQ entry has pushed PC; current foreground mapping/stack still
;   selected.
; Exit:
;   A=0, foreground stack holds AF above PC; JP irq_common_entry.
; Clobbers:
;   A locally, saved AF restored by common exit; all other registers
;   untouched.
; Stack:
;   PUSH AF uses interrupted stack before switching; stack must accept
;   hardware PC and AF.
; Mapping:
;   Stub in common, foreground stack readable until gate captures SP.
; Interrupts:
;   Accepted IRQ masked; no EI until common exit or event transfer. NMI
;   remains separately serviceable.
; Implementation walkthrough:
;   1. Save original AF while foreground stack is visible. 2. Load logical
;   source id and tail-jump to shared gate. 3. Shared gate restores exact
;   context/registers or transfers event frame; this stub has no independent
;   RET.
; ----------------------------------------------------------------------
irq_ctc0_stub::
	; Phase 1: save AF on still-selected interrupted stack.
	push	af
	ld	a,#0
	; Phase 2: shared gate owns stack/mapping transition and final RETI.
	jp	irq_common_entry

; ----------------------------------------------------------------------
; Routine: irq_ctc1_stub
; Purpose:
;   IM2 source 1 forwarding stub.
; Entry:
;   CPU IRQ entry has pushed PC; current foreground mapping/stack still
;   selected.
; Exit:
;   A=1, foreground stack holds AF above PC; JP irq_common_entry.
; Clobbers:
;   A locally, saved AF restored by common exit; all other registers
;   untouched.
; Stack:
;   PUSH AF uses interrupted stack before switching; stack must accept
;   hardware PC and AF.
; Mapping:
;   Stub in common, foreground stack readable until gate captures SP.
; Interrupts:
;   Accepted IRQ masked; no EI until common exit or event transfer. NMI
;   remains separately serviceable.
; Implementation walkthrough:
;   1. Save original AF while foreground stack is visible. 2. Load logical
;   source id and tail-jump to shared gate. 3. Shared gate restores exact
;   context/registers or transfers event frame; this stub has no independent
;   RET.
; ----------------------------------------------------------------------
irq_ctc1_stub::
	; Phase 1: save AF on still-selected interrupted stack.
	push	af
	ld	a,#1
	; Phase 2: shared gate owns stack/mapping transition and final RETI.
	jp	irq_common_entry

; ----------------------------------------------------------------------
; Routine: irq_ctc2_stub
; Purpose:
;   IM2 source 2 forwarding stub.
; Entry:
;   CPU IRQ entry has pushed PC; current foreground mapping/stack still
;   selected.
; Exit:
;   A=2, foreground stack holds AF above PC; JP irq_common_entry.
; Clobbers:
;   A locally, saved AF restored by common exit; all other registers
;   untouched.
; Stack:
;   PUSH AF uses interrupted stack before switching; stack must accept
;   hardware PC and AF.
; Mapping:
;   Stub in common, foreground stack readable until gate captures SP.
; Interrupts:
;   Accepted IRQ masked; no EI until common exit or event transfer. NMI
;   remains separately serviceable.
; Implementation walkthrough:
;   1. Save original AF while foreground stack is visible. 2. Load logical
;   source id and tail-jump to shared gate. 3. Shared gate restores exact
;   context/registers or transfers event frame; this stub has no independent
;   RET.
; ----------------------------------------------------------------------
irq_ctc2_stub::
	; Phase 1: save AF on still-selected interrupted stack.
	push	af
	ld	a,#2
	; Phase 2: shared gate owns stack/mapping transition and final RETI.
	jp	irq_common_entry

; ----------------------------------------------------------------------
; Routine: irq_ctc3_stub
; Purpose:
;   IM2 source 3 forwarding stub.
; Entry:
;   CPU IRQ entry has pushed PC; current foreground mapping/stack still
;   selected.
; Exit:
;   A=3, foreground stack holds AF above PC; JP irq_common_entry.
; Clobbers:
;   A locally, saved AF restored by common exit; all other registers
;   untouched.
; Stack:
;   PUSH AF uses interrupted stack before switching; stack must accept
;   hardware PC and AF.
; Mapping:
;   Stub in common, foreground stack readable until gate captures SP.
; Interrupts:
;   Accepted IRQ masked; no EI until common exit or event transfer. NMI
;   remains separately serviceable.
; Implementation walkthrough:
;   1. Save original AF while foreground stack is visible. 2. Load logical
;   source id and tail-jump to shared gate. 3. Shared gate restores exact
;   context/registers or transfers event frame; this stub has no independent
;   RET.
; ----------------------------------------------------------------------
irq_ctc3_stub::
	; Phase 1: save AF on still-selected interrupted stack.
	push	af
	ld	a,#3
	; Phase 2: shared gate owns stack/mapping transition and final RETI.
	jp	irq_common_entry

; ----------------------------------------------------------------------
; Routine: irq_sio0_stub
; Purpose:
;   IM2 source 4 forwarding stub.
; Entry:
;   CPU IRQ entry has pushed PC; current foreground mapping/stack still
;   selected.
; Exit:
;   A=4, foreground stack holds AF above PC; JP irq_common_entry.
; Clobbers:
;   A locally, saved AF restored by common exit; all other registers
;   untouched.
; Stack:
;   PUSH AF uses interrupted stack before switching; stack must accept
;   hardware PC and AF.
; Mapping:
;   Stub in common, foreground stack readable until gate captures SP.
; Interrupts:
;   Accepted IRQ masked; no EI until common exit or event transfer. NMI
;   remains separately serviceable.
; Implementation walkthrough:
;   1. Save original AF while foreground stack is visible. 2. Load logical
;   source id and tail-jump to shared gate. 3. Shared gate restores exact
;   context/registers or transfers event frame; this stub has no independent
;   RET.
; ----------------------------------------------------------------------
irq_sio0_stub::
	; Phase 1: save AF on still-selected interrupted stack.
	push	af
	ld	a,#4
	; Phase 2: shared gate owns stack/mapping transition and final RETI.
	jp	irq_common_entry

; ----------------------------------------------------------------------
; Routine: irq_sio1_stub
; Purpose:
;   IM2 source 5 forwarding stub.
; Entry:
;   CPU IRQ entry has pushed PC; current foreground mapping/stack still
;   selected.
; Exit:
;   A=5, foreground stack holds AF above PC; JP irq_common_entry.
; Clobbers:
;   A locally, saved AF restored by common exit; all other registers
;   untouched.
; Stack:
;   PUSH AF uses interrupted stack before switching; stack must accept
;   hardware PC and AF.
; Mapping:
;   Stub in common, foreground stack readable until gate captures SP.
; Interrupts:
;   Accepted IRQ masked; no EI until common exit or event transfer. NMI
;   remains separately serviceable.
; Implementation walkthrough:
;   1. Save original AF while foreground stack is visible. 2. Load logical
;   source id and tail-jump to shared gate. 3. Shared gate restores exact
;   context/registers or transfers event frame; this stub has no independent
;   RET.
; ----------------------------------------------------------------------
irq_sio1_stub::
	; Phase 1: save AF on still-selected interrupted stack.
	push	af
	ld	a,#5
	; Phase 2: shared gate owns stack/mapping transition and final RETI.
	jp	irq_common_entry

; ----------------------------------------------------------------------
; Routine: irq_ff_unexpected
; Purpose:
;   Unexpected FF-vector fallback with out-of-range source sentinel 6.
; Entry:
;   CPU IRQ entry has pushed PC; current foreground mapping/stack still
;   selected.
; Exit:
;   A=6, foreground stack holds AF above PC; JP irq_common_entry.
; Clobbers:
;   A locally, saved AF restored by common exit; all other registers
;   untouched.
; Stack:
;   PUSH AF uses interrupted stack before switching; stack must accept
;   hardware PC and AF.
; Mapping:
;   Stub in common, foreground stack readable until gate captures SP.
; Interrupts:
;   Accepted IRQ masked; no EI until common exit or event transfer. NMI
;   remains separately serviceable.
; Implementation walkthrough:
;   1. Save original AF while foreground stack is visible. 2. Load logical
;   source id and tail-jump to shared gate. 3. Shared gate restores exact
;   context/registers or transfers event frame; this stub has no independent
;   RET.
; ----------------------------------------------------------------------
irq_ff_unexpected::
	; Phase 1: save AF on still-selected interrupted stack.
	push	af
	ld	a,#6
	; Phase 2: shared gate owns stack/mapping transition and final RETI.
	jp	irq_common_entry

; ----------------------------------------------------------------------
; Routine: irq_common_entry
; Purpose:
;   Nonnested IM2 gate with separate transition and dispatch stacks.
; Entry:
;   A=source, foreground SP points to saved AF/PC; IRQs masked by
;   acceptance.
; Exit:
;   Restored primary/alternate registers and interrupted mapping/SP,
;   EI/RETI; event delivery may instead enter trampoline.
; Clobbers:
;   Internal all main/alternate registers used, original full sets restored
;   on ordinary exit; I/R not explicitly saved.
; Stack:
;   Capture foreground SP before transition pushes. Common stack holds
;   register block; ISR stack in fixed system page2 holds dispatch.
; Mapping:
;   Common saves/return survive context changes. Fixed handler must restore
;   temporary system spans before gate restores mapping.
; Interrupts:
;   No nested maskable IRQ: dispatch stays masked; final EI immediately
;   precedes RETI. NMI may interrupt, never remaps.
; Implementation walkthrough:
;   1. Record source/SP, switch to common transition stack and save both
;   register sets. 2. Snapshot mapping, select system, save transition SP
;   and dispatch on ISR stack. 3. Restore transition stack and exact
;   mapping, offer event frame. 4. If no delivery, pop alternate/main
;   registers, restore foreground SP/AF, EI/RETI. Event branch owns frame
;   transfer instead of returning here.
; ----------------------------------------------------------------------
irq_common_entry::
	; Phase 1: capture foreground SP before common transition register saves.
	ld	(_irq_active_source),a
	ld	(irq_saved_sp),sp
	ld	sp,#irq_transition_stack_top

	push	bc
	push	de
	push	hl
	push	ix
	push	iy
	ex	af,af'
	push	af
	exx
	push	bc
	push	de
	push	hl
	exx

	; Phase 2: snapshot context, select system and dispatch on fixed ISR stack.
	KOS_MAP_CURRENT
	ld	(irq_saved_latch),a
	; Dispatch in the system context; preserve the exact interrupted
	; mapping value for the common return path.
	KOS_MAP_SYSTEM
	ld	(irq_common_sp),sp
	ld	sp,#irq_isr_stack_top
	call	_irq_dispatch
	ld	sp,(irq_common_sp)

	; Phase 3: restore exact context before considering event handoff.
	ld	a,(irq_saved_latch)
	KOS_MAP_RESTORE

	; Device events (architecture 4.10): the interrupted latch is back, so
	; the code about to return is the process the event belongs to.  The
	; check either returns here - nothing deliverable - or hands the
	; process its pending event and never returns through this path: the
	; delivery moves SP to the frame it just built below irq_saved_sp and
	; leaves through RETI to the libkos trampoline.
	call	_kos_event_irq_exit

	; Phase 4: no-event cleanup restores alternate/main state and foreground AF.
	exx
	pop	hl
	pop	de
	pop	bc
	exx
	pop	af
	ex	af,af'
	pop	iy
	pop	ix
	pop	hl
	pop	de
	pop	bc
	ld	sp,(irq_saved_sp)
	pop	af
	; Accepting the interrupt cleared IFF1 and IFF2, and RETI only copies
	; IFF2 back into IFF1.  EI here restores maskable interrupts (it takes
	; effect after RETI, so the exit is still one delivery deep).
	ei
	reti

; ----------------------------------------------------------------------
; Routine: _irq_arch_lock
; Purpose:
;   Capture enabled state despite LD A,I IRQ sampling race and mask IRQs.
; Entry:
;   Any supported selected context, writable current CALL stack.
; Exit:
;   A=L=0/1 sampled IFF2, IRQs disabled.
; Clobbers:
;   AF, L; H/BC/DE/IX/IY and alternate sets untouched.
; Stack:
;   No stack switch or local pushes.
; Mapping:
;   Common-resident, no DAT changes.
; Interrupts:
;   Up to three LD A,I samples; P/V is retained across DI and LD L,0 until
;   tested. Does not mask NMI.
; Implementation walkthrough:
;   1. Re-read IFF2 after a false sample to cover an IRQ accepted at LD A,I.
;   2. DI after final sample. 3. Convert retained P/V into 0/1 and return in
;   both SDCC A and L. Caller owns matching-token restoration; not a lock
;   against NMI.
; ----------------------------------------------------------------------
_irq_arch_lock::
	; IFF2 is read up to three times: on the board an interrupt
	; accepted right after LD A,I makes that read report 0 (the
	; documented LD A,I behaviour), and the interrupt's own EI/RETI
	; makes the next read true.
	; Phase 1: retry IFF2 samples that may coincide with accepted IRQ.
	ld	a,i
	jp	pe,entry_iff1
	ld	a,i
	jp	pe,entry_iff1
	ld	a,i
entry_iff1:
	; Phase 2: mask without changing sampled P/V, then form token.
	di
	ld	l,#0
	jp	po,100$
	inc	l
100$:
	; Phase 3: publish token in A and L for callers.
	ld	a,l
	ret

; ----------------------------------------------------------------------
; Routine: _irq_arch_unlock
; Purpose:
;   Restore sampled IRQ enabled token.
; Entry:
;   A=matching lock token, IRQs currently masked.
; Exit:
;   Zero keeps masked; nonzero enables after RET.
; Clobbers:
;   F only; A and other registers/alternates unchanged.
; Stack:
;   No SP switch; RET consumes ordinary CALL frame.
; Mapping:
;   Common-resident, no mapping change.
; Interrupts:
;   EI immediately followed by RET on enabled path; no NMI exclusion.
; Implementation walkthrough:
;   1. Test token without altering its value. 2. Zero returns directly. 3.
;   Nonzero EI/RET restores enabled state after leaving routine; no nested-
;   token validation.
; ----------------------------------------------------------------------
_irq_arch_unlock::
	; Phase 1: zero token returns masked.
	or	a
	ret	z
	; Phase 2: nonzero enables only after following RET.
	ei
	ret

; Fixed transition state and stack; no ordinary allocation may enter here.
; The state cells sit directly below the stack base and the region above
; the stack top is the common boot stack: the gate's saves can only ever
; reach the state cells, never the frames of the interrupted chain.
	.area _IRQ_COMMON_STATE (ABS)
	.org KOS_IRQ_STATE_BASE
irq_saved_latch::
	.ds	1
irq_saved_sp::
	.ds	2
irq_common_sp::
	.ds	2
_irq_active_source::
	.ds	1
	.ds	(KOS_IRQ_STACK_BASE - KOS_IRQ_STATE_BASE - KOS_IRQ_STATE_HEADER_SIZE)
irq_transition_stack::
	.ds	KOS_IRQ_STACK_SIZE
irq_transition_stack_top::

	.area _IRQ_ISR_STACK (ABS)
	.org KOS_IRQ_ISR_STACK_BASE
irq_isr_stack::
	.ds	KOS_IRQ_ISR_STACK_SIZE
irq_isr_stack_top::
