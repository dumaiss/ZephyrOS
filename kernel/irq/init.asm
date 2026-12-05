; KonaOS IM2 page initialization and interrupt-mode selection.
; Kernel-owned IRQ executive initialization; the platform declares the
; vector-page geometry and the I-register value in irq.inc.
	.module platform_irq
	.include "hardware.inc"
	.include "irq.inc"
	.include "map_ops.inc"
	.globl _irq_arch_init, irq_ctc0_stub, irq_ctc2_stub, irq_ctc3_stub, irq_ff_unexpected

; irq_init calls this with the system bank selected.  Entries 1-2 stay
; mapped throughout vector setup and the final interrupt enable.
	.area _CODE

; ----------------------------------------------------------------------
; Routine: _irq_arch_init
; Purpose:
;   Initialize vector page/guard and enable kernel IM2.
; Entry:
;   System mapping, exclusive startup, fixed entries1/2 visible; common
;   state/stacks reserved.
; Exit:
;   I=KOS_IM2_I_VALUE, IM2, IRQs enabled after RET; valid vectors0/4/6/FF.
; Clobbers:
;   AF, BC, HL, I, IM/IFF; DE/IX/IY and alternate sets untouched.
; Stack:
;   Current stack valid and visible through initialization; no switch.
; Mapping:
;   Vector page/guard in common; entry fixed code remains executable.
; Interrupts:
;   DI before vector writes, EI only after I/IM2 and all explicit words
;   initialized. NMI independent.
; Implementation walkthrough:
;   1. DI and fill 256 vector bytes with alternating fallback low/high
;   bytes. 2. Install CTC0/2/3 vector words and repair FF word spanning
;   FDFF/FE00. 3. Load I, IM2, EI/RET. Fill does not make every odd vector
;   valid; only explicit entries are guaranteed.
; ----------------------------------------------------------------------
_irq_arch_init::
	; Phase 1: mask while seeding deterministic vector bytes.
	di
	; Seed the vector page with deterministic alternating target bytes.
	; Only explicitly installed vectors are guaranteed entry points.
	ld	hl,#irq_ff_unexpected
	ld	a,l
	ld	c,h
	ld	hl,#KOS_IRQ_VECTOR_BASE
	ld	b,#0x80
100$:
	ld	(hl),a
	inc	hl
	ld	(hl),c
	inc	hl
	djnz	100$
	; CTC0 source: vector base 00h -> vector byte 00h.
	; Phase 2: install supported vectors and repair overlapping FF guard word.
	ld	hl,#irq_ctc0_stub
	ld	(KOS_IRQ_VECTOR_BASE),hl
	; CTC2 source (the timer driver's tick): the base's channel 2
	; contributes vector byte 04h.
	ld	hl,#irq_ctc2_stub
	ld	(KOS_IRQ_VECTOR_BASE + 0x0004),hl
	; CTC3 source (the timer driver's event channel): vector byte 06h.
	ld	hl,#irq_ctc3_stub
	ld	(KOS_IRQ_VECTOR_BASE + 0x0006),hl
	; The final fill store overlaps the linked FF vector word at FDFF/FE00.
	; Restore that mandatory fallback from its linked target address.
	ld	hl,#irq_ff_unexpected
	ld	(KOS_IRQ_VECTOR_BASE + 0x00FF),hl
	; Kernel-owned I register and interrupt mode; EI only after every
	; enabled entry and all transition state are valid.
	; Phase 3: publish I/IM2 before EI and return.
	ld	a,#KOS_IM2_I_VALUE
	ld	i,a
	im	2
	ei
	ret
