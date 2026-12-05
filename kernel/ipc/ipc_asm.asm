; KonaOS Mk2 fixed IPC primitives.
; Fixed entries 1-2 remain visible while the driver domain uses entries
; 3-6. The outer call switches to the 512-byte fixed driver stack; nested
; calls reuse it. The IRQ trampoline saves/remaps/restores domain entries
; with mirror-before-OUT ordering. C owns validation, tables and policy.
; Calling conventions are SDCC sdcccall(1): 16-bit result in DE, 8-bit in A,
; first 16-bit argument in HL and second in DE.

	.module ipc_asm
	.include "hardware.inc"
	.include "memory.inc"
	.include "map_ops.inc"
	.include "kernel/runtime/fastcopy.inc"

	.globl _ipc_invoke, _ipc_invoke_here
	.globl kos_driver_stack, kos_driver_stack_top
	.globl ipc_asm_begin, ipc_asm_end
	.globl _ipc_irq_trampoline
	.globl _irq_handler_entry, _irq_handler_context, _ipc_irq_active
	.globl _kos_driver_domain

; The resident driver domain (architecture 2.3), and the busy
; answer of a nested span (abi/kos/errno.h KOS_EBUSY).

	.area _CODE

ipc_asm_begin::


; ----------------------------------------------------------------------
; Routine: _ipc_invoke
;
; Purpose:
;   Dispatch true outermost driver call on fixed 512-byte stack.
; Entry:
;   HL target,DE frame; entries 3..6 already mapped; single saved-SP cell
;   requires serialized outermost entry.
; Exit:
;   DE driver result, original nucleus SP restored; nested calls use
;   ipc_invoke_here.
; Clobbers:
;   HL/DE and target caller-saved registers; alternate sets unused
;   locally.
; Stack:
;   Save nucleus SP, select fixed driver stack, call target then restore
;   nucleus SP before RET.
; Mapping:
;   Fixed code/state/stack visible; no local DAT write.
; Interrupts:
;   No local DI/EI; caller/target own entry policy.
;
; Implementation walkthrough:
;   1. Save true outermost nucleus SP before selecting fixed driver stack.
;   2. Dispatch visible frame on driver stack; nested entries use separate
;   path.
;   3. Restore original continuation stack before RET; no local IFF/DAT
;   change.
; ----------------------------------------------------------------------
	; Phase 1 — Save true outermost nucleus SP before selecting fixed driver
	; stack.
_ipc_invoke::
	ld	(_ipc_saved_sp),sp
	ld	sp,#kos_driver_stack_top
	; Phase 2 — Dispatch visible frame on driver stack; nested entries use
	; separate path.
	call	ipc_enter		; the dispatch returns here, DE = result
	; Phase 3 — Restore original continuation stack before RET; no local
	; IFF/DAT change.
	ld	sp,(_ipc_saved_sp)
	ret

; ---------------------------------------------------------------------------
; int16_t ipc_invoke_here(uint16_t entry, struct kos_ipc_frame *frame);
;
; A nested call: the driver stack is already active, so only the CALL
; happens: the dispatch entry returns straight to the caller.  Same result
; convention.  This is the same-domain fast path: the window already shows
; the target domain, so the mapping is untouched.
; ---------------------------------------------------------------------------
_ipc_invoke_here::
; ----------------------------------------------------------------------
; Routine: ipc_enter
;
; Purpose:
;   Shared indirect driver entry, alias ipc_invoke_here.
; Entry:
;   HL executable target,DE visible frame and valid current stack/domain.
; Exit:
;   Target sees HL=frame and returns DE result to original continuation.
; Clobbers:
;   DE/HL and target caller-saved registers; alternate sets unused
;   locally.
; Stack:
;   Exchange registers, push target then RET into it; no stack switch.
; Mapping:
;   No local DAT write; caller owns domain mapping/lifetime.
; Interrupts:
;   No local DI/EI; target contract applies.
; ----------------------------------------------------------------------
ipc_enter:
	ex	de,hl			; DE = entry, HL = frame
	push	de
	ret				; enter the driver dispatch

; ----------------------------------------------------------------------
; Routine: _ipc_irq_trampoline
;
; Purpose:
;   Dispatch claimed IRQ in resident domain on nucleus ISR stack.
; Entry:
;   HL validated source, IRQs masked, fixed code/state/ISR stack visible.
; Exit:
;   No-handler leaves mappings/active untouched. Claimed path restores
;   saved mirror pages and clears active, rather than restoring prior
;   active value.
; Clobbers:
;   Main registers and handler caller-saved registers; IX preserved by
;   handler ABI, alternate sets unused locally.
; Stack:
;   Use current ISR stack for saved pages/context and CALL frames; no
;   switch.
; Mapping:
;   Save entries 3..6 then mirror-before-OUT handler domain; restore saved
;   mirrors, which may differ from interrupted transient hardware byte.
; Interrupts:
;   No local EI; caller owns complete register/IFF restoration and RETI.
;
; Implementation walkthrough:
;   1. Resolve claimed handler/context; absent entry returns before state
;   mutation.
;   2. Publish restricted IRQ mode and save interrupted mirror pages.
;   3. Run handler only after domain mirror-before-OUT writes.
;   4. After restoring saved entries clear IRQ mode and return to
;   executive RETI owner.
; ----------------------------------------------------------------------
	; Phase 1 — Resolve claimed handler/context; absent entry returns before
	; state mutation.
_ipc_irq_trampoline::
	ld	a,l			; the source, validated by api_irq_claim
	add	a,a
	ld	c,a
	ld	b,#0			; BC = source * 2
	ld	hl,#_irq_handler_entry
	add	hl,bc
	ld	e,(hl)
	inc	hl
	ld	d,(hl)			; DE = the handler
	ld	a,d
	or	e
	ret	z			; no handler claimed
	ld	hl,#_irq_handler_context
	add	hl,bc
	ld	c,(hl)
	inc	hl
	ld	b,(hl)			; BC = its context
	ld	a,#1
	; Phase 2 — Publish restricted IRQ mode and save interrupted mirror pages.
	ld	(_ipc_irq_active),a
	ld	hl,(KOS_DAT_SYSTEM + 5)
	push	hl			; entries 5, 6
	ld	hl,(KOS_DAT_SYSTEM + 3)
	push	hl			; entries 3, 4
	ld	hl,(_kos_driver_domain + 3)
	ld	a,l
	KOS_DAT_SET 3
	ld	a,h
	KOS_DAT_SET 4
	ld	hl,(_kos_driver_domain + 5)
	ld	a,l
	KOS_DAT_SET 5
	ld	a,h
	KOS_DAT_SET 6
	ld	h,b
	ld	l,c			; HL = the context
	; Phase 3 — Run handler only after domain mirror-before-OUT writes.
	call	ipc_irq_enter
	pop	hl
	ld	a,l
	KOS_DAT_SET 3
	ld	a,h
	KOS_DAT_SET 4
	pop	hl
	ld	a,l
	KOS_DAT_SET 5
	ld	a,h
	KOS_DAT_SET 6
	; Phase 4 — After restoring saved entries clear IRQ mode and return to
	; executive RETI owner.
	xor	a
	ld	(_ipc_irq_active),a
	ret
; ----------------------------------------------------------------------
; Routine: ipc_irq_enter
;
; Purpose:
;   Indirect IRQ handler entry.
; Entry:
;   DE handler,HL context, domain mapped, masked IRQ on ISR stack.
; Exit:
;   Handler returns to trampoline continuation.
; Clobbers:
;   Handler contract; local push/RET changes no registers/flags.
; Stack:
;   Push target/RET consumes only target; no switch.
; Mapping:
;   No local DAT write; handler obeys restricted IRQ mapping contract.
; Interrupts:
;   No local DI/EI; handler must retain executive masked-IRQ policy.
; ----------------------------------------------------------------------
ipc_irq_enter:
	push	de			; the handler's entry returns to the caller
	ret

ipc_asm_end::

; ---------------------------------------------------------------------------
; Fixed state.  _DATA is the fixed runtime data area, so none of it
; disappears while a domain is open.
; ---------------------------------------------------------------------------
	.area _DATA
_ipc_saved_sp::
	.ds	2

; ---------------------------------------------------------------------------
; The driver-domain stack (architecture 4.9): 512 bytes in the fixed
; core, shared by the whole driver-call chain.  ABS so no ordinary
; allocation can enter the reservation.
; ---------------------------------------------------------------------------
	.area _IPC_DRIVER_STACK (ABS)
	.org KOS_DRIVER_STACK_BASE
kos_driver_stack::
	.ds	KOS_DRIVER_STACK_SIZE
kos_driver_stack_top::
