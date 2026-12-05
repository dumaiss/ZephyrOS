; State ownership: common gate registers/DAT block are single-depth syscall
; transition state; nested exec explicitly shadows the 12 DAT bytes in fixed
; data per depth. The gate stack is common, image tables/shadows system data.
; Mirror/control/cache cells have fixed addresses and kernel lifetime; no page
; allocator may own them. Cached high byte zero invalidates identity, not pages.

; -----------------------------------------------------------------------------
; KonaOS mapping state and gates: the Zephyr-80 Mk2 implementation.
;
; The syscall gate's
; common state, the DAT state (mirrors, control, the working bank's image),
; the processes' DAT images, the DAT routines the mapping operations call,
; and the fatal path.  Transition state is common memory (logical
; E000h-FFFFh, shared by entries 7 and 15).  Process images and suspended
; gate blocks are fixed data, accessed only with the system bank selected.
;
; Each process has one 8-byte DAT image (_kos_dat_images, indexed by pid):
; entry 0 is its page-0 page, entries 1-6 its other pages, entry 7 the
; common page.  _kos_dat_running names the running process's image; the
; working bank holds it unless a zone of the program shows a view or an
; activation (kernel/memory/mk2/view_ops.asm) or a syscall body loaded
; another image.
; -----------------------------------------------------------------------------

	.module banking_mk2
	.include "hardware.inc"
	.include "memory.inc"
	.include "map_ops.inc"

	.globl __kos_mode_fault
	.globl kos_gate_saved_sp
	.globl kos_gate_saved_latch
	.globl kos_gate_result_hl
	.globl kos_gate_result_a
	.globl kos_gate_result_c
	.globl kos_gate_saved_iff
	.globl kos_gate_saved_a
	.globl kos_gate_stack
	.globl kos_gate_stack_top
	.globl _early_console_init
	.globl _panic

; The gate's DAT block (kos_gate_dat below).
KOS_GATE_DAT_SIZE = 12

	.area _COMMON

; ----------------------------------------------------------------------
; Routine: kos_dat_restore
; Purpose:
;   Restore abstract mapping value and close a program syscall crossing.
; Entry:
;   A=0 system or nonzero working; common code/stack, IRQs masked.
; Exit:
;   System selected for zero; nonzero restores saved caller image/page0 when
;   gate open, selects working and closes gate.
; Clobbers:
;   AF only observable; BC/HL saved locally, DE/IX/IY and alternate sets
;   untouched.
; Stack:
;   Existing common stack supports local saves/calls; no SP switch.
; Mapping:
;   Common remains mapped while system entry0 changes; image
;   dereference/load requires system context on open crossing.
; Interrupts:
;   No DI/EI; caller owns exclusion and restoration. NMI never remaps.
; Implementation walkthrough:
;   1. Zero selects system immediately. 2. For program return with open
;   gate, compare saved image identity and reload working if needed. 3.
;   Select working before restoring system page0, then clear open flag.
;   Closed crossings only select working; no validation/rollback.
; ----------------------------------------------------------------------
kos_dat_restore::
	; Phase 1: split system selection from returning to a program.
	or	a
	jr	nz,dat_restore_program
	push	bc
	KOS_MAP_SYSTEM
	pop	bc
	ret
dat_restore_program:
	push	bc
	ld	a,(kos_gate_open)
	or	a
	jr	nz,dat_restore_close
	ld	a,#KOS_DAT_CTL_WORKING
	KOS_DAT_SELECT
	pop	bc
	ret
	; Phase 2: restore saved working image only when cache differs.
dat_restore_close:
	push	hl
	ld	hl,(kos_gate_saved_image)
	ld	a,(KOS_DAT_CACHED)
	cp	l
	jr	nz,dat_restore_load
	ld	a,(KOS_DAT_CACHED + 1)
	cp	h
	jr	z,dat_restore_loaded
dat_restore_load:
	call	kos_dat_load_working
	; Phase 3: select working before returning system page0 and closing gate.
dat_restore_loaded:
	pop	hl
	ld	a,#KOS_DAT_CTL_WORKING
	KOS_DAT_SELECT
	ld	a,(kos_gate_saved_page0)
	KOS_DAT_REMAP 0
	xor	a
	ld	(kos_gate_open),a
	pop	bc
	ret

; Macro: DAT_LOAD_ENTRY
; Loader expansion: n=working slot0..7, HL=image cursor. AF clobbered, HL
; unchanged. KOS_DAT_SET writes entry8+n mirror before OUT; caller invalidates
; cached identity before all eight expansions and publishes after them. System
; mapping and masked IRQs required.
	.macro	DAT_LOAD_ENTRY n
	ld	a,(hl)
	KOS_DAT_SET KOS_DAT_ENTRIES+n
	.endm

; ----------------------------------------------------------------------
; Routine: kos_dat_load_working
; Purpose:
;   Install eight working pages and publish their cached identity last.
; Entry:
;   HL=valid readable image[8], system selected, IRQs masked.
; Exit:
;   Entries8..15 match image; KOS_DAT_CACHED=entry HL.
; Clobbers:
;   AF; preserves HL, BC, DE, IX/IY and alternate registers.
; Stack:
;   One saved HL word beyond CALL frame locally; not a whole-path/NMI
;   maximum.
; Mapping:
;   Working context must not be selected; image, code, stack remain visible.
; Interrupts:
;   No IFF change; caller masks IRQs; mirrors precede OUT for instruction-
;   boundary NMI.
; Implementation walkthrough:
;   1. Save HL and clear cache high byte. 2. Install ascending entries
;   through DAT_LOAD_ENTRY, mirror before each OUT. 3. Restore HL and
;   publish full pointer after entry15. No validation or recoverable
;   refusal.
; ----------------------------------------------------------------------
kos_dat_load_working::
	; Phase 1: retain source identity and invalidate it before writes.
	push	hl
	xor	a
	ld	(KOS_DAT_CACHED + 1),a
	; Phase 2: install all eight slots in order, mirror first.
	DAT_LOAD_ENTRY 0
	inc	hl
	DAT_LOAD_ENTRY 1
	inc	hl
	DAT_LOAD_ENTRY 2
	inc	hl
	DAT_LOAD_ENTRY 3
	inc	hl
	DAT_LOAD_ENTRY 4
	inc	hl
	DAT_LOAD_ENTRY 5
	inc	hl
	DAT_LOAD_ENTRY 6
	inc	hl
	DAT_LOAD_ENTRY 7
	; Phase 3: publish pointer only after final hardware entry write.
	pop	hl
	ld	(KOS_DAT_CACHED),hl
	ret

; ----------------------------------------------------------------------
; Routine: kos_dat_enter
; Purpose:
;   Select running home image as working context.
; Entry:
;   System selected, _kos_dat_running valid, IRQs masked, common code/stack.
; Exit:
;   Working selected; cached identity is running image.
; Clobbers:
;   AF; HL and BC saved, DE/IX/IY and alternate sets untouched.
; Stack:
;   Existing common frame, temporary saves and nested loader call; no
;   switch.
; Mapping:
;   Compare full identity before reload; executing code/stack must survive
;   selecting working.
; Interrupts:
;   Caller owns DI/EI; no IFF change here.
; Implementation walkthrough:
;   1. Read running-image pointer and compare cache. 2. Reload all pages
;   only on mismatch. 3. Restore registers and select working. No NULL/page
;   validation or rollback.
; ----------------------------------------------------------------------
kos_dat_enter::
	; Phase 1: compare full running-image identity with installed cache.
	push	hl
	ld	hl,(_kos_dat_running)
	ld	a,(KOS_DAT_CACHED)
	cp	l
	jr	nz,dat_enter_load
	ld	a,(KOS_DAT_CACHED + 1)
	cp	h
	jr	z,dat_enter_loaded
	; Phase 2: fill working entries only when identity differs.
dat_enter_load:
	call	kos_dat_load_working
	; Phase 3: recover caller registers before selecting working.
dat_enter_loaded:
	pop	hl
	push	bc
	ld	a,#KOS_DAT_CTL_WORKING
	KOS_DAT_SELECT
	pop	bc
	ret

; ----------------------------------------------------------------------
; Routine: kos_dat_gate_suspend
; Purpose:
;   Shadow parent DAT gate state and close crossing for child launch.
; Entry:
;   A=validated exec depth; system selected, IRQs masked.
; Exit:
;   Nonzero depth stores 12-byte DAT block; open crossing restores system
;   page0 and closes.
; Clobbers:
;   AF, BC, DE, HL; IX/IY and alternate sets untouched.
; Stack:
;   Caller stack remains; launch window must leave room below saved frame.
; Mapping:
;   System fixed shadow storage readable, common DAT block visible.
; Interrupts:
;   No IFF change; serialized launch state.
; Implementation walkthrough:
;   1. Resolve depth shadow. 2. At nonzero depth copy full gate DAT block
;   before mutation. 3. If open, restore system page0 mirror-first and clear
;   open. Depth0 skips snapshot; no rollback/validation.
; ----------------------------------------------------------------------
kos_dat_gate_suspend::
	; Phase 1: resolve depth before modifying open crossing state.
	call	dat_gate_shadow		; HL = the depth's copy, Z at depth 0
	jr	z,dat_gate_close
	; Phase 2: snapshot all DAT gate bytes for a suspended parent.
	ex	de,hl
	ld	hl,#kos_gate_dat
	ld	bc,#KOS_GATE_DAT_SIZE
	ldir
	; Phase 3: restore system page0 then close crossing; shared depth0 cleanup.
dat_gate_close:
	ld	a,(kos_gate_open)
	or	a
	ret	z
	ld	a,(kos_gate_saved_page0)
	KOS_DAT_REMAP 0
	xor	a
	ld	(kos_gate_open),a
	ret

; ----------------------------------------------------------------------
; Routine: kos_dat_gate_resume
; Purpose:
;   Restore suspended parent DAT crossing or close exited child crossing.
; Entry:
;   A=validated exec depth; system selected, IRQs masked.
; Exit:
;   Nonzero restores 12-byte DAT block and lends parent page0; zero closes
;   current open crossing.
; Clobbers:
;   AF, BC, DE, HL; IX/IY and alternate sets untouched.
; Stack:
;   CALL/temporary work uses launch gate free stack below restored frame; no
;   SP switch.
; Mapping:
;   Fixed shadow readable and common state visible; system entry0 changes.
; Interrupts:
;   Caller owns masked launch window.
; Implementation walkthrough:
;   1. Locate depth shadow. 2. Nonzero copies block before remapping parent
;   page0 from saved latch. 3. Depth0 shares close path with suspend,
;   restoring system page0 only if open. No bounds check or independent
;   cleanup.
; ----------------------------------------------------------------------
kos_dat_gate_resume::
	; Phase 1: depth0 closes child crossing through shared cleanup.
	call	dat_gate_shadow
	jr	z,dat_gate_close
	; Phase 2: recover full parent DAT state before lending its page0.
	ld	de,#kos_gate_dat
	ld	bc,#KOS_GATE_DAT_SIZE
	ldir
	; Phase 3: publish parent page0 mirror before hardware remap.
	ld	a,(kos_gate_saved_latch)	; the parent's page 0
	KOS_DAT_REMAP 0
	ret

; ----------------------------------------------------------------------
; Routine: dat_gate_shadow
; Purpose:
;   Resolve fixed per-depth DAT shadow slot.
; Entry:
;   A=depth.
; Exit:
;   HL=kos_dat_gate_shadow+12*A; Z iff A=0, A unchanged.
; Clobbers:
;   F, DE, HL; BC/IX/IY and alternate sets untouched.
; Stack:
;   Ordinary CALL/RET on current stack.
; Mapping:
;   System fixed shadow storage; does not dereference or remap it.
; Interrupts:
;   No IFF change; caller serializes depth state.
; ----------------------------------------------------------------------
dat_gate_shadow:
	ld	l,a
	ld	h,#0
	add	hl,hl
	add	hl,hl			; 4 * index
	ld	d,h
	ld	e,l
	add	hl,hl			; 8 * index
	add	hl,de			; 12 * index = KOS_GATE_DAT_SIZE * index
	ld	de,#kos_dat_gate_shadow
	add	hl,de
	or	a
	ret

; ----------------------------------------------------------------------
; Routine: __kos_mode_fault
; Purpose:
;   Fatal common path for unsupported system-context gate entry.
; Entry:
;   Common executable, common RAM writable.
; Exit:
;   Tail-enters panic with mapping assertion string; no return expected.
; Clobbers:
;   SP, HL and console/panic callees; no preservation contract.
; Stack:
;   Replaces SP with common boot stack, abandoning old continuation.
; Mapping:
;   Common code/string/stack remain visible; does not repair DAT.
; Interrupts:
;   Faulting gate has masked IRQs; panic masks before halt, NMI is separate.
; Implementation walkthrough:
;   1. Abandon unusable gate stack ownership by selecting common boot SP. 2.
;   Initialize early serial path. 3. Pass common diagnostic to panic; no
;   attempted gate unwind.
; ----------------------------------------------------------------------
__kos_mode_fault::
	; Phase 1: abandon gate continuation and claim common boot stack.
	ld	sp,#KOS_STACK_INIT_SP
	; Phase 2: establish resident diagnostics before fatal tail transfer.
	call	_early_console_init
	ld	hl,#_kos_str_mode_fault
	; Phase 3: no recovery or return to unsupported crossing.
	jp	_panic

_kos_str_mode_fault:
	.asciz	"mapping assertion failed"

; ---------------------------------------------------------------------------
; Gate state (common RAM).  Single-depth: the gate runs masked and never
; nests. The first block holds register/IFF state; the second is DAT state
; the syscall crossing saves (KOS_MAP_GATE_ENTER) and puts back
; (kos_dat_restore).
; ---------------------------------------------------------------------------
	.area _COMMON_DATA

kos_gate_saved_sp::
	.ds	2
kos_gate_saved_latch::		; the caller's mapping value (its page 0)
_kos_gate_saved_latch::
	.ds	1
kos_gate_result_hl::
	.ds	2
kos_gate_result_a::
	.ds	1
kos_gate_result_c::
	.ds	1
kos_gate_saved_iff::
	.ds	1
kos_gate_saved_a::
	.ds	1
; The gate's DAT block: KOS_GATE_DAT_SIZE bytes in this order (the launch
; gate keeps it per depth, kos_dat_gate_suspend).
kos_gate_dat::
kos_gate_saved_page0::		; system entry 0 before the call
	.ds	1
kos_gate_saved_image::		; the caller's working image: its current
_kos_gate_saved_image::		; mapping, views and activations included
	.ds	2
kos_gate_open::			; 1 while a crossing is open (0 at boot:
	.db	0			; the common page is copied from ROM)
kos_gate_image::		; the caller's bank when no image matched it
	.ds	KOS_DAT_ENTRIES
kos_gate_dat_end::
kos_gate_stack::
	.ds	KOS_GATE_STACK_SIZE
kos_gate_stack_top::

; The gate's DAT block per exec depth (KOS_EXEC_MAX_DEPTH, abi/kos/
; process.h; depth 0 unused).  Both suspend and resume run in the system
; bank; no working-bank path reads the saved blocks.
	.area _DATA
kos_dat_gate_shadow::
	.ds	4 * KOS_GATE_DAT_SIZE
kos_dat_gate_shadow_end::

; One DAT image per process (PROCESS_TABLE_SIZE, kernel/include/
; process.h), indexed by pid, and the running process's image (0 while
; the nucleus runs no program).  Readers run in the system bank: the
; lifecycle, view body and personality path, and kos_dat_enter before it
; selects the working bank.  Cached identities may point here, but the
; image is dereferenced only by kos_dat_load_working in the system bank.
_kos_dat_images::
	.ds	7 * KOS_DAT_ENTRIES
_kos_dat_images_end::
_kos_dat_running::
	.ds	2

; The DAT state at its fixed address (memory.inc): the mirrors of both
; banks, the control mirror and the working bank's image.
	.area _DAT_STATE (ABS)
	.org KOS_DAT_STATE_BASE
kos_dat_state::
	.ds	KOS_DAT_STATE_SIZE
