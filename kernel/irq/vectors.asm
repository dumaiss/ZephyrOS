; State/layout: common FD00h vector page plus FE00h guard; init owns runtime
; writes before IM2 enable. The linked FF target word is literal image data,
; not a callback table for every vector value. irq_vector_guard is an address alias.

; Linked FFh-vector guard identity.  The full page is initialized by
; irq_arch_init before IM2 is enabled; this word makes the final image's
; FDFFh/FE00h relationship independently checkable.
	.module irq_vectors
	.include "irq.inc"
	.globl irq_vector_page, irq_vector_guard, irq_ff_unexpected

	.area _IRQ_VECTOR (ABS)
	.org KOS_IRQ_VECTOR_BASE
irq_vector_page::
	.ds	0x00FF
	.dw	irq_ff_unexpected
irq_vector_guard = KOS_IRQ_VECTOR_BASE + 0x0100
