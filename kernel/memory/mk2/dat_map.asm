; -----------------------------------------------------------------------------
; KonaOS system-entry spans: the Zephyr-80 Mk2 nucleus's routines that save,
; remap and restore a run of system DAT entries from C (architecture 2.7.6).
;
; A span is a first system entry and a count.  The driver domain (entries
; 3-6 for a driver's call, handler or init), the in-process endpoints' cold
; set (entries 3-4) and the domain's page 0 for a bulk-map span or a
; boot entry (entry 0) are installed and put back through them.  Each entry is
; written mirror
; first, then with the wiring-agnostic entry write (KOS_DAT_SET_NEXT,
; map_ops.inc), so the mirrors describe the mapping in force or the
; one the next OUT installs at every instruction boundary: an interrupt
; that saves and restores the mirror between two entries puts back exactly
; what these routines were installing.  The caller must not run from, or
; keep its stack in, an entry it remaps.
;
; A save area is the span's first entry, its count and the pages the
; mirrors named, one per entry (KOS_DAT_SAVE_SIZE(count) bytes); restoring
; it writes every entry back, whatever the entries show by then.
;
; Interface (kernel-internal, kernel/memory/mk2/pages.h; span =
; KOS_DAT_SPAN(first, count), count 1-8):
;
;   uint8_t kos_dat_span_enter(const uint8_t *want, uint16_t span,
;                              uint8_t *save);
;       HL = want (one page per entry), DE = span, save on the stack.
;       Records the span, then remaps it to `want` unless every mirror
;       already names it.  Returns 1 when it remapped, 0 when not.
;   uint8_t kos_dat_span_force(const uint8_t *want, uint16_t span,
;                              uint8_t *save);
;       The same, always remapping (an interrupt that may have found an
;       entry between its mirror write and its OUT).  Returns 1.
;   void kos_dat_span_restore(const uint8_t *save);
;       HL = save.  Writes the recorded pages back.
;   void kos_personality_switch(const uint8_t *pages, uint16_t entry);
;       SYS_PERSONALITY's one-way switch to a whole working mapping (the
;       first routine below); it never returns.
;
; SDCC sdcccall(1); the stack argument is the callee's to remove.  Runs
; under the caller's interrupt state.  Clobbers: AF, BC, DE, HL.
; -----------------------------------------------------------------------------

	.module dat_map_mk2
	.include "hardware.inc"
	.include "memory.inc"
	.include "map_ops.inc"

	.globl _kos_dat_span_enter
	.globl _kos_dat_span_force
	.globl _kos_dat_span_restore
	.globl _kos_personality_switch
	.globl _kos_personality_switch_end
	.globl _kos_dat_running

	; The mirrors of entries 0-15 share one high byte (INC E steps
	; one, as in KOS_DAT_SET_NEXT).
	.ifgt	(KOS_DAT_SYSTEM & 0xFF) + 16 - 0x100
	.error	1
	.endif

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _kos_personality_switch
; Purpose:
;   Complete one-way personality DAT takeover.
; Entry:
;   HL=pages[8], DE=entry; validated by SYS_PERSONALITY, IRQ/NMI sources
;   stopped, IRQs masked.
; Exit:
;   Next fetch at entry in working mapping, IM1; no return.
; Clobbers:
;   AF, BC, DE, HL; SP saved words consumed, no preservation interface.
; Stack:
;   Pops entry/list before final select; inherited SP is not a promised
;   personality stack.
; Mapping:
;   Fixed code, system selected; remap copy windows from running home image
;   so list-backed system pages remain accessible. Entry-2 writable and
;   outside this routine.
; Interrupts:
;   IM1 set while masked. No EI; NMI source must be quiesced.
; Implementation walkthrough:
;   1. Save entry/list and normalize system copy windows to running
;   pages5/6. 2. Load eight working entries without selecting them and
;   recover entry. 3. Write final OUT at entry-2, set IM1 and jump to it;
;   next fetch comes from new mapping. No returning cleanup or validation.
; ----------------------------------------------------------------------
_kos_personality_switch::
	; Phase 1: retain entry/list while reclaiming copy windows from running image.
	push	de			; the entry
	push	hl			; the pages
	ld	hl,(_kos_dat_running)
	ld	de,#KOS_DAT_COPY_SRC_ENTRY
	add	hl,de			; the program's page 5
	ld	a,(hl)
	KOS_DAT_SET KOS_DAT_COPY_SRC_ENTRY
	inc	hl
	ld	a,(hl)
	KOS_DAT_SET KOS_DAT_COPY_DST_ENTRY
	pop	hl
	; Phase 2: install all working pages while fixed system code still runs.
	KOS_DAT_LOAD_WORKING
	pop	hl
	; Phase 3: all stack reads finished; final OUT executes at entry minus two.
	dec	hl
	dec	hl			; HL = the entry - 2
	im	1
	ld	a,#KOS_DAT_CTL_WORKING
	KOS_DAT_SELECT_VIA
_kos_personality_switch_end::

; ----------------------------------------------------------------------
; Routine: span_save
; Purpose:
;   Save span header and mirror bytes before remapping.
; Entry:
;   HL=save[count+2], E=first, D=count (1..8, valid system range).
; Exit:
;   save contains first,count,old pages; pointers/count advanced.
; Clobbers:
;   AF, BC, DE, HL; IX/IY and alternate sets untouched.
; Stack:
;   CALL/RET, no SP switch.
; Mapping:
;   System mirrors/source and output remain visible; no hardware writes.
; Interrupts:
;   No IFF change; span ownership serialized by caller.
; ----------------------------------------------------------------------
span_save:
	ld	(hl),e
	inc	hl
	ld	(hl),d
	inc	hl
	ld	c,d
	ld	b,#0			; BC = count
	ex	de,hl			; DE = the saved pages, L = first
	ld	a,l
	add	a,#<KOS_DAT_SYSTEM
	ld	l,a
	ld	h,#>KOS_DAT_SYSTEM	; HL = the first mirror
	ldir
	ret

; ----------------------------------------------------------------------
; Routine: _kos_dat_span_force
; Purpose:
;   Save a system span then unconditionally install pages.
; Entry:
;   HL=want, DE=count:first, stack=save pointer; valid count/ranges, system
;   context.
; Exit:
;   A=1 if written, otherwise 0 for equal nonforced span; callee removes
;   save argument.
; Clobbers:
;   AF, BC, DE, HL; IX/IY and alternate sets untouched.
; Stack:
;   Rearranges return/save argument without changing stack ownership;
;   temporary pushes on caller stack outside remapped entries.
; Mapping:
;   Code/list/save/stack must survive span; each store mirror-first.
; Interrupts:
;   Caller IFF unchanged; serialization and no NMI remapping required.
; Implementation walkthrough:
;   1. Remove stack save argument while retaining want and return PC. 2.
;   Save header/old mirror pages, compare all desired pages (force seeds
;   differences). 3. Equal nonforce returns untouched; otherwise computed
;   tail writes every entry then returns1. Save always exists, no
;   validation/partial rollback.
; ----------------------------------------------------------------------
_kos_dat_span_force::
	; Phase 1: seed forced difference, then join saved-span path.
	ld	a,#1
	jr	span_enter

; ----------------------------------------------------------------------
; Routine: _kos_dat_span_enter
; Purpose:
;   Save a system span then install differing pages.
; Entry:
;   HL=want, DE=count:first, stack=save pointer; valid count/ranges, system
;   context.
; Exit:
;   A=1 if written, otherwise 0 for equal nonforced span; callee removes
;   save argument.
; Clobbers:
;   AF, BC, DE, HL; IX/IY and alternate sets untouched.
; Stack:
;   Rearranges return/save argument without changing stack ownership;
;   temporary pushes on caller stack outside remapped entries.
; Mapping:
;   Code/list/save/stack must survive span; each store mirror-first.
; Interrupts:
;   Caller IFF unchanged; serialization and no NMI remapping required.
; Implementation walkthrough:
;   1. Remove stack save argument while retaining want and return PC. 2.
;   Save header/old mirror pages, compare all desired pages (force seeds
;   differences). 3. Equal nonforce returns untouched; otherwise computed
;   tail writes every entry then returns1. Save always exists, no
;   validation/partial rollback.
; ----------------------------------------------------------------------
_kos_dat_span_enter::
	; Phase 1: start equality-aware saved-span path.
	xor	a
; Phase 2 shared: remove save argument, snapshot header/mirrors before comparison.
span_enter:				; A = force, HL = want, DE = span
	pop	bc			; the return address
	ex	(sp),hl			; HL = save; the slot holds want
	push	bc
	push	de
	push	af
	call	span_save
	pop	af
	pop	de			; E = first, D = count
	pop	bc
	pop	hl			; HL = want
	push	bc			; the argument is gone
	push	hl
	push	de
	ld	c,a			; C = the differences (force: 1)
	ld	b,d
	ld	a,e
	add	a,#<KOS_DAT_SYSTEM
	ld	e,a
	ld	d,#>KOS_DAT_SYSTEM	; DE = the first mirror
; Phase 3 shared: compare all pages; force preserves nonzero difference.
span_compare:
	ld	a,(de)
	xor	(hl)
	or	c
	ld	c,a
	inc	e
	inc	hl
	djnz	span_compare
	pop	hl			; L = first, H = count
	pop	de			; DE = want
	ld	a,c
	or	a
	ret	z			; A = 0: already mapped
	; Phase 4 shared: write complete span, then publish A=1.
	call	span_write
	ld	a,#1
	ret

; ----------------------------------------------------------------------
; Routine: _kos_dat_span_restore
; Purpose:
;   Restore saved span through the computed unrolled writer.
; Entry:
;   HL=valid save buffer holding first,count,pages; system context.
; Exit:
;   Recorded pages reinstalled; no status.
; Clobbers:
;   AF, BC, DE, HL; IX/IY and alternate sets untouched.
; Stack:
;   Falls through span_write, which uses a synthetic RET target then returns
;   to original caller; stack outside span.
; Mapping:
;   Code/save/stack remain visible; writes forced even if mirrors match.
; Interrupts:
;   Caller IFF unchanged; NMI never remaps.
; Implementation walkthrough:
;   1. Decode saved header. 2. Repackage page pointer and first/count for
;   span_write. 3. Fall through computed unrolled mirror-first tail; no
;   equality shortcut or validation.
; ----------------------------------------------------------------------
_kos_dat_span_restore::
	; Phase 1: recover first/count before consuming saved page bytes.
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	inc	hl
	; Phase 2: fall through computed writer; restore never trusts mirror equality.
	ex	de,hl			; DE = the pages, L = first, H = count

; ----------------------------------------------------------------------
; Routine: span_write
; Purpose:
;   Compute suffix entry into eight unrolled DAT writes.
; Entry:
;   DE=page bytes, L=first entry, H=count 1..8; system context.
; Exit:
;   RET transfers to suffix of span_blocks, whose RET returns to this
;   caller.
; Clobbers:
;   AF, C, HL; suffix also clobbers B and advances DE/C/L; IX/IY and
;   alternates untouched.
; Stack:
;   Pushes computed code address, RET consumes only that temporary word;
;   original CALL frame remains for tail RET.
; Mapping:
;   Code and current stack outside remapped span; mirror array fits one high
;   byte.
; Interrupts:
;   No IFF change; each suffix block uses mirror-before-OUT.
; Implementation walkthrough:
;   1. Retain first in C and compute span_blocks+(8-count)*8. 2. Push that
;   code pointer, point HL at first mirror. 3. RET into selected block;
;   final RET consumes caller frame. Eight-byte macro expansion size is
;   essential; count is caller-validated.
; ----------------------------------------------------------------------
span_write:
	; Phase 1: compute eight-byte suffix entry from validated count.
	ld	c,l			; C = the first entry, its port
	ld	a,#8
	sub	h
	add	a,a
	add	a,a
	add	a,a			; 8 bytes a block
	add	a,#<span_blocks
	ld	l,a
	adc	a,#>span_blocks
	sub	l
	ld	h,a
	; Phase 2: leave caller return below synthetic computed-RET target.
	push	hl			; the first block to run
	ld	a,c
	add	a,#<KOS_DAT_SYSTEM
	ld	l,a
	ld	h,#>KOS_DAT_SYSTEM	; HL = its mirror
	; Phase 3: transfer to suffix with page and mirror cursors ready.
	ret

; ----------------------------------------------------------------------
; Routine: span_blocks
; Purpose:
;   Computed-entry unrolled suffix of mapper writes.
; Entry:
;   DE=pages, C=first, HL=mirror; entry at an 8-byte block boundary leaves
;   count blocks.
; Exit:
;   All remaining blocks installed; DE/C/L advanced per block, final RET to
;   original span writer caller.
; Clobbers:
;   A, B, C, DE, HL(low byte); flags changed by INC L/INC C, carry retained;
;   IX/IY and alternate sets untouched.
; Stack:
;   No local pushes; final RET consumes original CALL frame left by
;   span_write.
; Mapping:
;   Every macro reads page, stores mirror, puts page on B and A, OUT,
;   advances. Code/stack/pages remain visible.
; Interrupts:
;   Instruction-boundary IRQ allowed only under caller span ownership; no
;   NMI remap or IFF change.
; Implementation walkthrough:
;   1. Begin at the suffix selected by span_write, not always first block.
;   2. Execute count eight-byte KOS_DAT_SET_NEXT expansions, each mirror
;   before OUT. 3. Final RET returns to original caller. No validation or
;   intermediate rollback; restore caller owns saved pages.
; ----------------------------------------------------------------------
span_blocks:
	; Phase 1: computed entry may skip leading blocks; each expansion mirrors before OUT.
	KOS_DAT_SET_NEXT
	KOS_DAT_SET_NEXT
	KOS_DAT_SET_NEXT
	KOS_DAT_SET_NEXT
	KOS_DAT_SET_NEXT
	KOS_DAT_SET_NEXT
	KOS_DAT_SET_NEXT
	KOS_DAT_SET_NEXT
	; Phase 2: final suffix block completes before consuming original return PC.
	ret
