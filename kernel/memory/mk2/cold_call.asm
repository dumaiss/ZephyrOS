; State ownership: cold_a/hl/target/ret are transient fixed scratch, cold_sp
; and depth own eight four-byte software frames. Nested targets use frames in
; LIFO order; IRQ paths never use the scratch. These are not Z80 stack frames.

; -----------------------------------------------------------------------------
; KonaOS cold-set calls: the Zephyr-80 Mk2 veneer runtime (architecture
; 2.7.6, config/residency-mk2.json).
;
; The nucleus's cold code is split into cold sets, 16 KiB page pairs all
; linked at 6000h-9FFFh; system entries 3-4 show one set at a time.  Every
; reference from outside a set to code inside it goes through a veneer
; that tools/mapcheck.py mk2 --link generates in the fixed region:
;
;   __cold<symbol>:  call kos_cold_call
;                    .dw  <symbol>
;                    .db  <the set's first page>, <its second page>
;
; kos_cold_call keeps the caller's return address and the pages entries
; 3-4 show in a frame on the veneer stack (fixed data), maps the set
; (mirror first), calls the target with the caller's registers and stack
; arguments exactly as a direct call would see them, then puts entries
; 3-4 back and returns to the caller with the target's A, DE and HL.
; So the syscall dispatcher (fixed) reaches each body in its set, and the
; sets reach each other, with nothing but the veneer knowing which pages
; hold what.
;
; The veneer stack is single-tasking nucleus state: a cross-set chain
; always unwinds in order, except a body that leaves the nucleus without
; returning (an event return, a process exit); the syscall dispatcher
; empties the stack at every entry, where no veneer frame can be live
; (kos_cold_reset).  Nothing an interrupt runs uses it.
;
; Interrupts: the target runs under the caller's state.  An interrupt
; between a mirror write and its OUT finds the mirror already describing
; the entry the OUT installs (the IRQ trampoline puts the mirror back).
;
; SDCC sdcccall(1): arguments in A, HL, DE and on the stack; results in
; A, DE, HL.  BC is not preserved.
; -----------------------------------------------------------------------------

	.module cold_call_mk2
	.include "hardware.inc"
	.include "memory.inc"
	.include "map_ops.inc"

	.globl kos_cold_call
	.globl _kos_cold_reset
	.globl _panic

; Frames: the caller's return address and the two pages it ran with.
COLD_FRAME = 4
COLD_DEPTH = 8

	.area _CODE

; ----------------------------------------------------------------------
; Routine: kos_cold_call
; Purpose:
;   Execute generated cold descriptor and restore caller cold pages/results.
; Entry:
;   System context; veneer CALL return points to target word + two page
;   bytes; caller A/HL/DE and stack arguments live.
; Exit:
;   Target A/DE/HL returned, entries3/4 restored, outer caller return
;   consumed normally.
; Clobbers:
;   AF, BC, HL internally; target may clobber its normal ABI registers;
;   IX/IY follow target convention, alternate sets unused by runtime.
; Stack:
;   Removes veneer descriptor PC and caller return, stores return in fixed
;   4-byte frame, leaves stack arguments at direct-call positions. Does not
;   switch SP.
; Mapping:
;   Runtime and frame state fixed, never in entries3/4; both remaps mirror-
;   first.
; Interrupts:
;   Target inherits caller IFF; runtime does not DI/EI. IRQ paths must not
;   use veneer scratch/frames; NMI never remaps.
; Implementation walkthrough:
;   1. Decode descriptor, save caller inputs/return and enforce depth<8
;   (overflow panics). 2. Push return/pages to fixed veneer frame, map
;   target set and call through cold_enter. 3. Save A/HL result, restore
;   pages in reverse, pop frame/depth, rebuild caller return and restore
;   result. DE is untouched by runtime; nonreturning targets rely on next
;   dispatcher reset, no local unwind.
; ----------------------------------------------------------------------
kos_cold_call::
	; Phase 1: decode veneer descriptor and save caller continuation/inputs.
	ld	(cold_a),a
	ld	(cold_hl),hl
	pop	hl			; the veneer's target and pages
	ld	c,(hl)
	inc	hl
	ld	b,(hl)
	inc	hl
	ld	(cold_target),bc
	ld	c,(hl)
	inc	hl
	ld	b,(hl)			; C, B = the set's pages for entries 3, 4
	pop	hl			; the caller's return address
	ld	(cold_ret),hl
	ld	a,(cold_depth)
	; Phase 2: reject capacity overflow before claiming a frame.
	cp	#COLD_DEPTH
	jr	nc,cold_overflow
	inc	a
	ld	(cold_depth),a
	ld	hl,(cold_sp)
	ld	a,(cold_ret)
	ld	(hl),a
	inc	hl
	ld	a,(cold_ret + 1)
	ld	(hl),a
	inc	hl
	ld	a,(KOS_DAT_SYSTEM + KOS_COLD_FIRST_ENTRY)
	ld	(hl),a
	inc	hl
	ld	a,(KOS_DAT_SYSTEM + KOS_COLD_FIRST_ENTRY + 1)
	ld	(hl),a
	inc	hl
	ld	(cold_sp),hl
	; Phase 3: map target pair only after caller return/pages are in fixed frame.
	ld	a,c
	KOS_DAT_SET KOS_COLD_FIRST_ENTRY
	ld	a,b
	KOS_DAT_SET KOS_COLD_FIRST_ENTRY+1
	ld	a,(cold_a)
	ld	hl,(cold_hl)
	; Phase 4: target sees caller arguments; its return resumes fixed runtime.
	call	cold_enter
	ld	(cold_a),a
	ld	(cold_hl),hl
	; Phase 5: restore old pair in reverse and reconstruct caller return.
	ld	hl,(cold_sp)
	dec	hl
	ld	a,(hl)
	KOS_DAT_SET KOS_COLD_FIRST_ENTRY+1
	dec	hl
	ld	a,(hl)
	KOS_DAT_SET KOS_COLD_FIRST_ENTRY
	dec	hl
	ld	b,(hl)
	dec	hl
	ld	c,(hl)			; BC = the caller's return address
	ld	(cold_sp),hl
	ld	hl,#cold_depth
	dec	(hl)
	push	bc
	ld	a,(cold_a)
	ld	hl,(cold_hl)
	ret

; ----------------------------------------------------------------------
; Routine: cold_enter
; Purpose:
;   Turn fixed target pointer into a RET-based indirect call.
; Entry:
;   cold_target valid, A/HL/DE caller inputs live.
; Exit:
;   Target sees direct-call argument layout; target RET resumes
;   kos_cold_call.
; Clobbers:
;   BC only locally; target owns its ABI effects; alternate sets untouched.
; Stack:
;   Push target then RET consumes it; existing runtime CALL continuation
;   remains below target stack arguments.
; Mapping:
;   Fixed entry, target set already mapped at entries3/4.
; Interrupts:
;   No IFF change or remap.
; ----------------------------------------------------------------------
cold_enter:
	ld	bc,(cold_target)
	push	bc
	ret

cold_overflow:
	ld	hl,#cold_str_overflow
	jp	_panic

cold_str_overflow:
	.asciz	"cold-set calls nested too deep"

; ----------------------------------------------------------------------
; Routine: _kos_cold_reset
; Purpose:
;   Discard fixed veneer stack state at a nonreturning-chain boundary.
; Entry:
;   System mapping; no cold call expected to return.
; Exit:
;   cold_sp=base, cold_depth=0.
; Clobbers:
;   AF, HL; BC/DE/IX/IY and alternate sets untouched.
; Stack:
;   No SP switch; clears software frame ownership only.
; Mapping:
;   Fixed data and code remain visible.
; Interrupts:
;   No IFF change; not callable from IRQ/nested cold chain.
; ----------------------------------------------------------------------
_kos_cold_reset::
	ld	hl,#cold_stack
	ld	(cold_sp),hl
	xor	a
	ld	(cold_depth),a
	ret

	.area _DATA

cold_a:
	.ds	1
cold_hl:
	.ds	2
cold_target:
	.ds	2
cold_ret:
	.ds	2
cold_depth:
	.ds	1
cold_sp:
	.ds	2
cold_stack:
	.ds	COLD_FRAME * COLD_DEPTH
