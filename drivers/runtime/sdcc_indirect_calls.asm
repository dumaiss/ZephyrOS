; -----------------------------------------------------------------------------
; Module-local SDCC runtime glue, shared by every MOD that needs it.
;
; A MOD is linked at base zero and may not import kernel symbols, so the
; freestanding SDCC runtime helpers the z80 code generator emits
; (___sdcc_call_iy / ___sdcc_call_hl, plus the ___sdcc_enter_ix frame
; helper selected by --opt-code-size) must be provided inside each module
; image.  The kernel's own copy (kernel/runtime/sdcc_helpers.asm) is
; deliberately NOT referenced: importing it would be a forbidden external
; reference, while these intra-module calls are made position-independent
; by KREL_ABS16 relocation once the loader has chosen an arena address.
;
; This one source is compiled to a relocatable object and packed into every
; MOD that needs it (the SIO module variants and the synthetic test
; fixtures); each packed container carries its own copy.
; -----------------------------------------------------------------------------

	.module sdcc_indirect_calls
	.globl ___sdcc_call_iy, ___sdcc_call_hl, ___sdcc_enter_ix
	.globl _kos_block_copy

	.area _CODE

; ----------------------------------------------------------------------
; Routine: ___sdcc_call_iy
;
; Purpose:
;   Tail-jump to SDCC borrowed function.
; Entry:
;   IY executable in current mapping, ordinary CALL return and callback
;   arguments arranged.
; Exit:
;   Callee returns directly to original caller with its result convention.
; Clobbers:
;   Callee contract; local JP changes no registers/flags.
; Stack:
;   No extra frame or stack switch; callee owns ABI argument cleanup.
; Mapping:
;   No local DAT change; caller owns target/argument lifetime.
; Interrupts:
;   No local DI/EI; callee contract applies.
; ----------------------------------------------------------------------
___sdcc_call_iy::
	jp	(iy)

; ----------------------------------------------------------------------
; Routine: ___sdcc_call_hl
;
; Purpose:
;   Tail-jump to SDCC borrowed function.
; Entry:
;   HL executable in current mapping, ordinary CALL return and callback
;   arguments arranged.
; Exit:
;   Callee returns directly to original caller with its result convention.
; Clobbers:
;   Callee contract; local JP changes no registers/flags.
; Stack:
;   No extra frame or stack switch; callee owns ABI argument cleanup.
; Mapping:
;   No local DAT change; caller owns target/argument lifetime.
; Interrupts:
;   No local DI/EI; callee contract applies.
; ----------------------------------------------------------------------
___sdcc_call_hl::
	jp	(hl)

; ----------------------------------------------------------------------
; Routine: ___sdcc_enter_ix
;
; Purpose:
;   Enter SDCC frame.
; Entry:
;   CALL return on stack, caller IX to preserve in new frame.
; Exit:
;   HL helper return; old IX saved on stack, IX=SP; jump to body
;   continuation.
; Clobbers:
;   HL/IX/flags; all other main/alternate registers unchanged locally.
; Stack:
;   Pop helper return, push caller IX; body/epilogue owns saved IX and
;   locals, no stack switch.
; Mapping:
;   No local DAT change; code and current stack remain visible.
; Interrupts:
;   No local DI/EI.
; ----------------------------------------------------------------------
___sdcc_enter_ix::
	pop	hl
	push	ix
	ld	ix, #0
	add	ix, sp
	jp	(hl)

; ----------------------------------------------------------------------
; Routine: _kos_block_copy
;
; Purpose:
;   Forward-copy borrowed memory using unrolled LDI.
; Entry:
;   HL dst,DE src, stack count; caller validates visible extents and
;   overlap semantics.
; Exit:
;   count 0 no bytes; stack count consumed, IX/IY retained, no error
;   status.
; Clobbers:
;   AF/BC/DE/HL and callback caller-saved registers may change; no
;   additional register preservation is promised beyond explicit saves.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller supplies foreground serialization. Called
;   callbacks/port primitives follow their stated entry-IFF policy.
;
;
; Algorithm details:
;   void kos_block_copy(void *dst, const void *src, uint16_t count);
;
;   The drivers' block copy: an unrolled LDI run, 16.6 T-states a byte (LDIR
;   costs 21, and a C byte loop compiles to several hundred).  sdcccall(1): HL
;   = dst, DE = src,
;   count on the stack, which the callee removes.  A count of 0 copies
;   nothing.  Clobbers AF, BC, DE, HL (IX and IY are untouched).
;
; ----------------------------------------------------------------------
_kos_block_copy::
	push	hl			; dst
	ld	hl,#4
	add	hl,sp			; HL -> count (above dst and the return)
	ld	c,(hl)
	inc	hl
	ld	b,(hl)
	pop	hl
	ex	de,hl			; HL = src, DE = dst
	; BC mod 16 byte by byte, then sixteen LDIs per JP PE (P/V is set
	; while BC is not zero).
	ld	a,b
	or	c
	jr	z,kos_block_copy_done
	ld	a,c
	and	#0x0F
	jr	z,kos_block_copy_16
kos_block_copy_1:
	ldi
	dec	a
	jr	nz,kos_block_copy_1
	ld	a,b
	or	c
	jr	z,kos_block_copy_done
kos_block_copy_16:
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	ldi
	jp	pe,kos_block_copy_16
kos_block_copy_done:
	pop	hl			; the return address
	pop	bc			; drop count
	jp	(hl)
