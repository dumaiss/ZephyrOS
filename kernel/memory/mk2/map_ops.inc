; -----------------------------------------------------------------------------
; KonaOS mapping operations: the Zephyr-80 Mk2 implementation (the LS612
; DAT mapper, architecture 2.7).
;
; The single nucleus/driver mapping authority. Sources find these named
; DAT operations through the native include path; other kernel sources
; do not name mapper ports.
;
; The mapping value names the context in
; force: 00h is the system bank; any other value is the working bank, and
; the value is the page of its logical page 0 - the program's page-0
; image, an SRAM page (40h-7Fh), which also names the program.  The
; working bank's full contents are tracked separately: KOS_DAT_CACHED is
; the 8-byte image it holds (memory.inc).
;
; NMI rule (architecture 2.7.6): every operation writes the mirror before
; the OUT, so at every instruction boundary the mirrors describe the
; mapping in force or the one the next OUT installs.  An NMI handler never
; uses these operations.  Entry writes are wiring-agnostic: OUT (n),A puts
; the page on D0-D6 and A8-A14.  The control register needs BC = 800Fh.
;
; The including file includes hardware.inc and memory.inc first.
;
; Value operations (no mapping change):
;
;   KOS_MAP_CURRENT        A = the current mapping value.  F, HL.
;                          9 bytes, 38 T.
;   KOS_MAP_IS_PROGRAM     A = mapping -> Z set when it names a program
;                          context.  A, F.  4 bytes, 15 T.
;   KOS_MAP_IS_SYSTEM      A = mapping -> Z set when it is the system
;                          bank.  F.  1 byte, 4 T.
;   KOS_MAP_PROGRAM_CHECK fault
;                          A = a launch request's context byte (the
;                          child's page-0 page): jump to fault unless it
;                          names a program.  F.  4 bytes, 14 T.
;
; Installing operations:
;
;   KOS_MAP_RESTORE        install the mapping value in A exactly.
;                          Leaving to a program closes an open syscall
;                          crossing: the caller's working image comes
;                          back if a body replaced it, and system entry 0
;                          its own page.  Interrupts masked.  A, F.
;                          3 bytes; with kos_dat_restore 101 T to the
;                          system bank, 130 T to a program, 279 T closing
;                          a crossing (+ KOS_DAT_LOAD_WORKING when the
;                          body replaced the image).
;   KOS_MAP_SYSTEM         select the system bank (A ignored).  A, BC.
;                          10 bytes, 42 T.
;   KOS_MAP_APP            enter the running program (A ignored): the
;                          working bank gets the running image
;                          (kos_dat_running) unless it holds it, then is
;                          selected.  System bank, interrupts masked.
;                          A, F.  3 bytes; kos_dat_enter 163 T when the
;                          bank holds the image (+ KOS_DAT_LOAD_WORKING).
;   KOS_MAP_GATE_ENTER slot, fault
;                          the syscall gate's entry: slot = the caller's
;                          mapping value; anything but a program context
;                          jumps to fault.  Saves system entry 0 and the
;                          working image's identity (copying the working
;                          mirror into the gate's image when an entry was
;                          remapped), opens the crossing, maps the caller's
;                          page 0 as system entry 0 and selects the system
;                          bank.  Interrupts masked.  A, F, BC, DE, HL.
;                          242 T (a remapped working bank: +214 T).
;   KOS_MAP_GATE_SUSPEND   the launch of a child from a syscall body at
;                          depth kos_proc_index: the open crossing's state
;                          (the gate's DAT block) is kept for that depth
;                          and the crossing closed for the child (system
;                          entry 0 back to the system page-0 image).
;                          Interrupts masked.  A, F, BC, DE, HL.  6 bytes
;                          + kos_dat_gate_suspend.
;   KOS_MAP_GATE_RESUME    the resume of depth kos_proc_index: its kept
;                          crossing is open again (kos_gate_saved_latch,
;                          the parent's page 0, as system entry 0); at
;                          depth 0 the exited child's crossing is closed.
;                          Interrupts masked.  A, F, BC, DE, HL.  6 bytes
;                          + kos_dat_gate_resume.
;
; DAT operations:
;
;   KOS_DAT_SELECT         A = control byte: install it.  BC.  8 bytes, 35 T.
;   KOS_DAT_CONTROL_BC     BC = the control register's port, for
;                          KOS_DAT_SELECT_BC.  3 bytes, 10 T.
;   KOS_DAT_SELECT_BC      A = control byte, BC = the control register's
;                          port (KOS_DAT_CONTROL_BC): install it.  5 bytes,
;                          25 T.
;   KOS_DAT_SET n          A = page, n = entry 0-15 (constant): write
;                          one entry, mirror first.  The image identity
;                          is the caller's (kos_dat_load_working).
;                          5 bytes, 24 T.
;   KOS_DAT_REMAP n        A = page, n = entry 0-15 (constant): remap one
;                          entry.  0-7: KOS_DAT_SET.  8-15 also marks
;                          the working bank as holding no image first:
;                          HL; 10 bytes, 44 T.
;   KOS_DAT_SET_AT         A = page, C = system entry 0-7 (a register): write
;                          it, mirror first, OUT (C),A with B = A.  F, B,
;                          HL.  9 bytes, 52 T.
;   KOS_DAT_SET_NEXT       (DE) = page, C = entry 0-15 (a register),
;                          HL = its mirror: write it, mirror first, OUT
;                          (C),A with B = A, then step DE, HL and C to the
;                          next entry (the mirrors share one high byte).
;                          AF, B, C, DE, HL.  8 bytes, 44 T.
;   KOS_DAT_LOAD_WORKING   HL = an 8-byte image: load it into the working
;                          bank, which must not be selected.  Interrupts
;                          masked.  A, F.  3 bytes, kos_dat_load_working
;                          371 T.
;   KOS_DAT_SELECT_VIA     A = control byte, HL = two writable bytes in
;                          the mapping in force: install A from there -
;                          the mirror, then OUT (C),A written at HL and
;                          jumped to with BC = the control port - so the
;                          instruction after the select is the one at
;                          HL + 2 in the mapping it selects.  Does not
;                          return.  8 bytes.
; -----------------------------------------------------------------------------


	.globl	kos_dat_restore
	.globl	kos_dat_load_working
	.globl	kos_gate_saved_page0
	.globl	kos_gate_saved_image
	.globl	kos_gate_open
	.globl	kos_gate_image
	.globl	kos_dat_enter
	.globl	kos_dat_gate_suspend
	.globl	kos_dat_gate_resume

; Macro: KOS_MAP_CURRENT
; Read mapping identity without hardware access: A=0 system or working page0
; mirror; clobbers AF/HL, BC/DE/IX/IY/alternates preserved, no stack. Requires
; initialized control/page mirrors.
	.macro	KOS_MAP_CURRENT
	ld	hl,#KOS_DAT_WORKING
	ld	a,(KOS_DAT_CONTROL)
	rra				; carry = DAT_BANK
	sbc	a,a			; FFh working, 00h system
	and	(hl)			; the working bank's page 0
	.endm

; Macro: KOS_MAP_IS_PROGRAM
; Predicate: A=mapping identity, Z set iff nonzero program context. Clobbers
; AF (A becomes0 for program,1 for system); no mapping, stack or IFF effects.
	.macro	KOS_MAP_IS_PROGRAM
	add	a,#0xFF			; carry = (A != 0)
	sbc	a,a
	inc	a			; 0 (Z) for a program context
	.endm

; Macro: KOS_MAP_IS_SYSTEM
; Predicate: A=identity, Z set iff0. F clobbered, A/registers preserved; no
; stack/mapping/IFF effects.
	.macro	KOS_MAP_IS_SYSTEM
	or	a
	.endm

; Macro: KOS_MAP_PROGRAM_CHECK
; Reject A=0 by JP fault; nonzero falls through. F clobbered, no local stack
; or mapping effect. This checks only the abstract identity, not page
; ownership or full DAT validity.
	.macro	KOS_MAP_PROGRAM_CHECK fault
	or	a
	jp	z,fault
	.endm

; Macro: KOS_MAP_RESTORE
; CALL kos_dat_restore with A=abstract mapping value. AF clobbered, other
; main/alternate registers preserved by runtime. Requires common code/stack
; and IRQs masked; may reload image and close crossing on program return. See
; runtime contract for ordering.
	.macro	KOS_MAP_RESTORE
	call	kos_dat_restore
	.endm

; Macro: KOS_DAT_SELECT
; A=control byte: mirror store first, BC=800Fh, OUT(C),A. BC clobbered; AF and
; other registers/alternates preserved. No stack/IFF effect; code/stack must
; survive selected context; caller owns critical ordering.
	.macro	KOS_DAT_SELECT
	ld	(KOS_DAT_CONTROL),a
	ld	bc,#KOS_DAT_CONTROL_PORT
	out	(c),a
	.endm

; Macro: KOS_DAT_CONTROL_BC
; Load BC=control register port800Fh, preserving all other registers/flags. No
; mapping, stack or IFF effect; paired with KOS_DAT_SELECT_BC.
	.macro	KOS_DAT_CONTROL_BC
	ld	bc,#KOS_DAT_CONTROL_PORT
	.endm

; Macro: KOS_DAT_SELECT_BC
; A=control byte, BC=control port. Mirror store precedes OUT; all
; registers/flags preserved. No local stack/IFF effects; caller ensures next
; fetch and stack are visible in selected context.
	.macro	KOS_DAT_SELECT_BC
	ld	(KOS_DAT_CONTROL),a
	out	(c),a
	.endm

; Macro: KOS_MAP_SYSTEM
; Select system context via KOS_DAT_SELECT; A/BC clobbered, flags/other
; registers/alternates preserved. No local stack/IFF change; caller runs from
; common or identical memory across select.
	.macro	KOS_MAP_SYSTEM
	ld	a,#KOS_DAT_CTL_SYSTEM
	KOS_DAT_SELECT
	.endm

; Macro: KOS_MAP_APP
; CALL kos_dat_enter, requiring system context, common return/stack, valid
; running image and masked IRQs. AF clobbered; other registers/alternates
; preserved. Load working only on cache mismatch, then select it; see runtime
; contract.
	.macro	KOS_MAP_APP
	call	kos_dat_enter
	.endm

; Macro: KOS_DAT_SET
; A=page,n=constant entry0..15. Mirror store then immediate OUT(n),A puts page
; on D0-D6 and A8-A14. Registers/flags/alternates preserved, no stack/IFF
; effect. Caller owns cache identity and executability; low port must keep A15
; clear.
	.macro	KOS_DAT_SET n
	ld	(KOS_DAT_SYSTEM + (n)),a
	out	(KOS_DAT_SYSTEM_PORT + (n)),a
	.endm

; Macro: KOS_DAT_SET_AT
; A=page,C=system entry0..7. Compute mirror HL, store first, B=A for OUT(C),A.
; Clobbers F/B/HL; A/C/DE/IX/IY/alternates preserved, no stack/IFF effect.
; Caller keeps code/stack outside changed entry and serializes span.
	.macro	KOS_DAT_SET_AT
	.ifne	KOS_DAT_SYSTEM_PORT
	.error	1	; C is the entry and its port
	.endif
	ld	hl,#KOS_DAT_SYSTEM
	ld	b,#0
	add	hl,bc
	ld	(hl),a
	ld	b,a
	out	(c),a
	.endm

; Macro: KOS_DAT_SET_NEXT
; DE=page cursor,C=entry,HL=mirror cursor. Read page into A, store mirror, B=A
; then OUT; increment DE/L/C. Clobbers A/B/C/DE/L/F (INC L/C retain carry);
; H/IX/IY/alternates preserved. Seven instructions/eight bytes per expansion.
; No stack/IFF effect; cursor low-byte increments require same-high-byte
; mirrors.
	.macro	KOS_DAT_SET_NEXT
	.ifne	KOS_DAT_SYSTEM_PORT
	.error	1	; C is the entry and its port
	.endif
	.ifgt	(KOS_DAT_SYSTEM & 0xFF) + 16 - 0x100
	.error	1	; INC L steps the mirror
	.endif
	ld	a,(de)
	ld	(hl),a
	ld	b,a
	out	(c),a
	inc	de
	inc	l
	inc	c
	.endm

; Macro: KOS_DAT_REMAP
; A=page,n=entry. Working entries clear cached-pointer high byte before
; KOS_DAT_SET, clobbering HL only in that case; registers/flags otherwise
; preserved. No stack/IFF change. Caller prevents code/stack disappearance and
; serializes identity changes.
	.macro	KOS_DAT_REMAP n
	.ifge	(n) - KOS_DAT_ENTRIES
	ld	hl,#KOS_DAT_CACHED + 1
	ld	(hl),#0
	.endif
	KOS_DAT_SET n
	.endm

; Macro: KOS_DAT_LOAD_WORKING
; CALL kos_dat_load_working with HL=image[8], system selected and IRQs masked.
; AF clobbered; other main/alternate registers preserved. Cache invalid before
; writes and pointer published last; see runtime for local stack and mapping
; requirements.
	.macro	KOS_DAT_LOAD_WORKING
	call	kos_dat_load_working
	.endm

; Macro: KOS_DAT_SELECT_VIA
; One-way select: A=control,HL=two writable bytes at entry-2. Store control
; mirror, write ED79 (OUT(C),A), load BC=800Fh and JP(HL). BC clobbered; HL
; temporarily advances/restores, other registers/flags/alternates preserved.
; No stack access, no return. Caller masks IRQs/stops NMI and validates
; overwrites; next fetch is HL+2 in selected context.
	.macro	KOS_DAT_SELECT_VIA
	ld	(KOS_DAT_CONTROL),a
	ld	(hl),#0xED		; OUT (C),A
	inc	hl
	ld	(hl),#0x79
	dec	hl
	ld	bc,#KOS_DAT_CONTROL_PORT
	jp	(hl)
	.endm

; Macro: KOS_MAP_GATE_ENTER
; Masked syscall entry with common stack/code. Save abstract identity to slot,
; JP fault if system; capture old system page0 and cached image, copying eight
; working mirrors to gate image if uncached. Publish saved image/open flag
; before lending caller page0 and selecting system. Clobbers AF/BC/DE/HL,
; preserves IX/IY/alternates, no local stack use. Runtime return closes this
; single-depth crossing.
	.macro	KOS_MAP_GATE_ENTER slot, fault, ?have
	KOS_MAP_CURRENT
	ld	(slot),a
	or	a			; the system bank made no call
	jp	z,fault
	ld	a,(KOS_DAT_SYSTEM)
	ld	(kos_gate_saved_page0),a
	ld	hl,(KOS_DAT_CACHED)
	ld	a,h
	or	a
	jr	nz,have
	; An entry was remapped: the gate keeps the exact bank as its image.
	ld	hl,#KOS_DAT_WORKING
	ld	de,#kos_gate_image
	ld	bc,#KOS_DAT_ENTRIES
	ldir
	ld	hl,#kos_gate_image
	ld	(KOS_DAT_CACHED),hl
have:
	ld	(kos_gate_saved_image),hl
	ld	a,#1
	ld	(kos_gate_open),a
	ld	a,(slot)
	KOS_DAT_REMAP 0
	KOS_MAP_SYSTEM
	.endm

; Macro: KOS_MAP_GATE_SUSPEND
; Load A=kos_proc_index then CALL kos_dat_gate_suspend. AF/BC/DE/HL clobbered;
; IX/IY/alternates preserved. System context/masked IRQs and launch stack free
; space required; shadow DAT block before closing parent crossing.
	.macro	KOS_MAP_GATE_SUSPEND
	ld	a,(kos_proc_index)
	call	kos_dat_gate_suspend
	.endm

; Macro: KOS_MAP_GATE_RESUME
; Load A=kos_proc_index then CALL kos_dat_gate_resume. AF/BC/DE/HL clobbered;
; IX/IY/alternates preserved. System/masked launch window; nonzero depth
; restores parent shadow before lending page0, depth0 closes exited child
; crossing.
	.macro	KOS_MAP_GATE_RESUME
	ld	a,(kos_proc_index)
	call	kos_dat_gate_resume
	.endm
