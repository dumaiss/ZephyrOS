; KonaOS Mk2 common process launch/resume gates.
; The system-context launcher keeps SP, IX, mapping value, IFF and the
; single-depth syscall gate's DAT state per exec depth. User parents keep
; their gate frames in common memory; depth zero uses the boot stack.
; Launch requests contain +0 page-zero identity, +1..2 entry, +3 depth,
; +4..5 stack_top. The child enters its DAT image with the raw-return trap
; below its entry. Resume restores the exact parent image and continuation.
; Before restoring a gate frame, SP moves below it so NMI pushes cannot
; write into its live bytes. DAT restore calls use this free stack space.
; Common state stays reachable across system/working selection.

	.module process_launch
	.include "hardware.inc"
	.include "memory.inc"
	.include "map_ops.inc"

	.globl _kos_process_launch
	.globl _kos_process_resume
	.globl _kos_process_continuation_size
	.globl kos_proc_gate_sp
	.globl kos_proc_gate_latch
	.globl kos_proc_gate_iff
	.globl kos_process_return_trap
	.globl _kos_process_page_zero_vector
	.globl kos_proc_cont
	.globl kos_proc_ix
	.globl kos_proc_latch
	.globl kos_proc_iff
	.globl kos_proc_frames
	.globl kos_proc_frames_end
	.globl kos_gate_saved_sp
	.globl kos_gate_saved_latch
	.globl kos_gate_saved_iff
	.globl kos_proc_index
	.globl kos_proc_status
	.globl kos_proc_bank
	.globl kos_proc_entry
	.globl kos_syscall_entry
	.globl kos_gate_stack_top
	.globl __kos_mode_fault
	.globl _process_abort

	.area _COMMON
; ----------------------------------------------------------------------
; Routine: _kos_process_launch
; Purpose:
;   Save one synchronous launcher continuation and enter prepared child.
; Entry:
;   HL=stable six-byte request (+0 identity,+1 entry,+3 index,+4 stack top),
;   system selected, valid running child image and serialized lifecycle.
;   index0..3, live saved-frame length <=48 and safe stack room are caller
;   preconditions; no local depth/frame bounds check is made.
; Exit:
;   Child starts enabled at entry with HL=0080h, SP=top-2 and return trap.
;   After later resume, execution returns to original launch CALL site.
; Preserves:
;   Launcher IX is explicitly saved per depth/restored by resume; IY and
;   alternate sets are untouched locally, not saved against child changes.
; Clobbers:
;   AF/BC/DE/HL during transition; child code owns its own register state.
; Stack:
;   Capture entry SP before pushes, including original CALL return word.
;   index0 retains boot stack; user gate-frame bytes [savedSP,gateTop) are
;   copied to 48-byte per-depth storage. Temporaries/CALLs use lower stack.
;   Switch to child top only after working mapping selected; push trap then
;   entry, EI/RET consumes entry and retains trap at top-2. No whole-path
;   stack maximum is asserted by these local facts.
; Mapping:
;   Common code/state/stack remain visible. Shadow parent DAT gate state
;   before closing crossing; select child working image through map runtime.
; Interrupts:
;   Sample launcher IFF2 up to three times before DI, retain sampled token.
;   Child always enters enabled. Resume restores sampled launcher IFF;
;   user launcher bodies are not categorically masked. NMI is not disabled.
; Errors:
;   Zero child identity or non-system launcher jumps to mode fault; all other
;   bounds/ownership checks belong to C preflight/loader, no rollback here.
; Callers:
;   process_launch; returns through _kos_process_resume after child teardown.
; Implementation walkthrough:
;   1. Read request, sample IFF and capture original continuation SP.
;   2. Save per-depth mapping/IFF and gate/DAT state before child reuse.
;   3. Save SP/IX and copy user gate frame; boot continuation needs no copy.
;   4. Select child map, establish its stack, and enter enabled via RET.
; ----------------------------------------------------------------------
_kos_process_launch::
	; Phase 1: read request before state changes, then capture IFF/SP.
	; Nonzero identity is necessary, not a physical-page ownership check.
	ld	a,(hl)
	KOS_MAP_PROGRAM_CHECK __kos_mode_fault
	ld	(kos_proc_bank),a
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(kos_proc_entry),de
	inc	hl
	ld	a,(hl)
	ld	(kos_proc_index),a
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(kos_proc_stack_top),de

	; Snapshot IFF2 before DI clears it, then mask IRQs.
	; IFF2 is read up to three times: on the board an interrupt
	; accepted right after LD A,I makes that read report 0 (the
	; documented LD A,I behaviour), and the interrupt's own EI/RETI
	; makes the next read true.
	ld	a,i
	jp	pe,launch_iff1
	ld	a,i
	jp	pe,launch_iff1
	ld	a,i
launch_iff1:
	di
	ld	a,#0
	jp	po,001$
	inc	a
001$:
	ld	(kos_proc_iff_tmp),a

	; Capture the launch call site's SP before any push.  This is the
	; continuation resume point (it points at the return address into
	; the C launch wrapper).
	ld	hl,#0
	add	hl,sp
	ld	(kos_proc_sp_tmp),hl

	; Save the launcher latch; reject a caller that is not in system context.
	KOS_MAP_CURRENT
	ld	(kos_proc_latch_tmp),a
	KOS_MAP_IS_SYSTEM
	jp	nz,__kos_mode_fault

	; Phase 2: save per-depth launcher and syscall-gate transition state.
	; saved_latch[index] = mapping value
	ld	hl,#kos_proc_latch
	ld	a,(kos_proc_index)
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(kos_proc_latch_tmp)
	ld	(hl),a

	; saved_iff[index] = iff
	ld	hl,#kos_proc_iff
	ld	a,(kos_proc_index)
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(kos_proc_iff_tmp)
	ld	(hl),a

	; Shadow the single-depth syscall-gate transition state.  The
	; child's syscalls overwrite kos_gate_saved_*, so a user launcher
	; keeps its own copy at the depth of its continuation.  Depth 0 is
	; the kernel launcher: it has no gate state and no child of its own
	; to shadow against.
	ld	a,(kos_proc_index)
	or	a
	jr	z,002$

	; gate_latch[index] = kos_gate_saved_latch
	ld	hl,#kos_proc_gate_latch
	ld	a,(kos_proc_index)
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(kos_gate_saved_latch)
	ld	(hl),a

	; gate_iff[index] = kos_gate_saved_iff
	ld	hl,#kos_proc_gate_iff
	ld	a,(kos_proc_index)
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(kos_gate_saved_iff)
	ld	(hl),a

	; gate_sp[index] = kos_gate_saved_sp
	ld	hl,(kos_gate_saved_sp)
	ld	(kos_proc_gate_tmp),hl
	ld	hl,#kos_proc_gate_sp
	ld	a,(kos_proc_index)
	add	a,a			; 2 * index
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(kos_proc_gate_tmp)
	ld	(hl),a
	inc	hl
	ld	a,(kos_proc_gate_tmp+1)
	ld	(hl),a
002$:
	; The board's own gate state, if any (Mk2: the crossing's DAT block),
	; kept for this depth; the child starts with no open crossing.
	KOS_MAP_GATE_SUSPEND

	; Phase 3: retain continuation SP/IX and copy user gate frame.
	; saved_sp[index] = captured SP
	ld	hl,#kos_proc_cont
	ld	a,(kos_proc_index)
	add	a,a			; 2 * index
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(kos_proc_sp_tmp)
	ld	(hl),a
	inc	hl
	ld	a,(kos_proc_sp_tmp+1)
	ld	(hl),a

	; saved_ix[index] = IX.  IX is the C launcher's frame pointer and is
	; callee-saved; the child clobbers it, so the resume must restore it
	; before RET or the C epilogue's SP=IX would use a stale value.
	ld	hl,#kos_proc_ix
	ld	a,(kos_proc_index)
	add	a,a
	ld	e,a
	ld	d,#0
	add	hl,de
	push	ix
	pop	de
	ld	(hl),e
	inc	hl
	ld	(hl),d

	; Depth 0 (the kernel launcher) needs no frame copy: its stack is the
	; boot stack, which the child never touches.  A user parent's gate
	; frame is copied to kos_proc_frames[index-1].
	ld	a,(kos_proc_index)
	or	a
	jr	z,003$
	dec	a			; frame area 0..KOS_EXEC_MAX_DEPTH - 2
	; HL = a * KOS_EXEC_FRAME_SAVE.  The factor is a shift chain
	; (a + 2a = 3a, then four doublings = 48a) because the Z80 has no
	; multiply; KOS_EXEC_FRAME_SAVE in kernel/include/process.h is
	; pinned against this chain by kernel/include/process.h.
	ld	l,a
	ld	h,#0
	ld	d,h
	ld	e,l			; DE = a
	add	hl,hl			; 2a
	add	hl,de			; 3a
	add	hl,hl			; 6a
	add	hl,hl			; 12a
	add	hl,hl			; 24a
	add	hl,hl			; 48a = a * KOS_EXEC_FRAME_SAVE
	ld	de,#kos_proc_frames
	add	hl,de			; HL = frame destination
	push	hl			; save destination
	ld	hl,#kos_proc_cont
	ld	a,(kos_proc_index)
	add	a,a
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	e,(hl)
	inc	hl
	ld	d,(hl)			; DE = saved SP
	push	de			; save source
	ld	hl,#kos_gate_stack_top
	or	a
	sbc	hl,de			; HL = gate stack bytes in use
	ld	b,h
	ld	c,l			; BC = length
	pop	hl			; HL = source
	pop	de			; DE = destination
	ldir
003$:
	; Phase 4: select child mapping before building its private stack.
	; Enter working context over the child bank; everything after this OUT is
	; fetched from common memory.
	ld	a,(kos_proc_bank)
	KOS_MAP_APP

	; Build the child stack: SP = the request's
	; stack_top, the trap below it, the entry on top.  The first push
	; lands at top-2..top-1 inside the child's pages, so the reserved
	; stack is [top-stack_size, top) and the entry sees SP = top - 2.
	ld	sp,(kos_proc_stack_top)
	ld	hl,#kos_process_return_trap
	push	hl
	ld	hl,(kos_proc_entry)
	push	hl

	; The startup block (v1) lives at 0080h in the child page zero;
	; the program is entered with HL = 0080h.  A program that ignores
	; HL is unaffected.  The RET enters the child with interrupts
	; enabled; the trap address stays on the stack.
	ld	hl,#0x0080
	ei
	ret
; ----------------------------------------------------------------------
; Routine: kos_process_return_trap
; Purpose:
;   Convert raw program RET into process_exit(KOS_EFAULT).
; Entry:
;   Working child mapping, trap entered by RET on child stack (SP=top).
; Exit:
;   No return; teardown resumes parent or fatal mode fault handles anomaly.
; Clobbers:
;   AF/BC/HL/DE and child SP may be destroyed by teardown; no register
;   restoration contract to abandoned child, alternates/IY untouched locally.
; Stack:
;   DI then switch to common gate stack before selecting system or CALL.
; Mapping:
;   Common code/state execute across working-to-system selection.
; Interrupts:
;   DI masks IRQs; NMI remains possible and needs current common stack.
; Errors:
;   Unexpected process_abort return jumps to fatal mode fault.
; Callers:
;   Child entry RET through stack word installed by launch.
; Implementation walkthrough:
;   1. Mask IRQs and abandon child SP for common gate stack.
;   2. Select system and call fixed process-abort teardown; no child return.
; ----------------------------------------------------------------------
kos_process_return_trap::
	; Phase 1: mask and move to common stack before system selection.
	di
	ld	a,(kos_proc_bank)
	ld	sp,#kos_gate_stack_top
	KOS_MAP_SYSTEM
	; Phase 2: system teardown abandons this trap continuation.
	call	_process_abort
	jp	__kos_mode_fault	; process_abort does not return
; ----------------------------------------------------------------------
; Routine: _kos_process_resume
; Purpose:
;   Abandon exited child and resume the saved launcher CALL continuation.
; Entry:
;   HL=stable packed status/index request, system selected; live saved index
;   and bounded frame were established by lifecycle. IRQs are masked here.
; Exit:
;   Never to caller: RET resumes original launch with HL=status, carry clear,
;   saved launcher SP/IX and sampled IFF restored.
; Preserves:
;   Restores saved launcher IX; IY/alternate sets untouched locally but not
;   recovered from child. Not a full user register-save operation.
; Clobbers:
;   AF/BC/DE/HL and abandoned child SP; HL receives status on resumed path.
; Stack:
;   Recover saved SP in IX; index>0 moves SP to saved-frame base before LDIR.
;   Restored bytes lie at/above SP, so CALL words and NMI pushes use free
;   lower stack. KOS_MAP_RESTORE and KOS_MAP_GATE_RESUME do CALL: this region
;   is not stackless. Finally set SP=IX and restore saved IX without pushes.
; Mapping:
;   Common code/state and fixed DAT shadows survive. Restore launcher
;   context then parent syscall-gate state/DAT block before final RET.
; Interrupts:
;   DI covers restoration. Restore actual sampled IFF, with optional EI
;   followed by result setup before RET; an IRQ can be accepted after that
;   setup instruction. Mapping/stack/IX are valid before enabling. NMI stays
;   possible and must not remap or corrupt restored-frame bytes.
; Errors:
;   No request/index/frame validation or recoverable failure in this gate.
; Callers:
;   process_exit after resources released and parent identity/home selected.
; Implementation walkthrough:
;   1. Mask and read request, locate saved continuation SP.
;   2. Restore user gate bytes with SP below live frame; index0 skips copy.
;   3. Restore mapping and per-depth gate/DAT state using free lower stack.
;   4. Restore SP/IX, status and sampled launcher IFF, then RET to launcher.
; ----------------------------------------------------------------------
_kos_process_resume::
	; Phase 1: capture request and locate live saved continuation.
	di
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	inc	hl
	ld	a,(hl)
	ld	(kos_proc_index),a
	ld	(kos_proc_status),de

	; IX = saved_sp[index]
	ld	hl,#kos_proc_cont
	ld	a,(kos_proc_index)
	add	a,a
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(hl)
	inc	hl
	ld	h,(hl)
	ld	l,a
	push	hl
	pop	ix

	; Phase 2: restore user gate bytes while keeping SP below live frame.
	; Restore the gate frame for a user parent (index >= 1).
	; SP moves to the frame's base first: an NMI (the
	; real-time interrupt, 4.12) is not masked and pushes wherever SP
	; points, so it must point below the bytes being restored - into the
	; gate stack's free part - never inside them.
	ld	a,(kos_proc_index)
	or	a
	jr	z,004$
	dec	a			; frame area 0..KOS_EXEC_MAX_DEPTH - 2
	; HL = a * KOS_EXEC_FRAME_SAVE.  The factor is a shift chain
	; (a + 2a = 3a, then four doublings = 48a) because the Z80 has no
	; multiply; KOS_EXEC_FRAME_SAVE in kernel/include/process.h is
	; pinned against this chain by kernel/include/process.h.
	ld	l,a
	ld	h,#0
	ld	d,h
	ld	e,l			; DE = a
	add	hl,hl			; 2a
	add	hl,de			; 3a
	add	hl,hl			; 6a
	add	hl,hl			; 12a
	add	hl,hl			; 24a
	add	hl,hl			; 48a = a * KOS_EXEC_FRAME_SAVE
	ld	de,#kos_proc_frames
	add	hl,de			; HL = frame source
	push	hl			; save source
	push	ix
	pop	bc			; BC = saved SP
	ld	hl,#kos_gate_stack_top
	or	a
	sbc	hl,bc			; HL = bytes to restore
	ld	b,h
	ld	c,l			; BC = length
	pop	hl			; HL = source
	push	ix
	pop	de			; DE = destination (saved SP)
	ld	sp,ix			; below the frame (see above)
	ldir

004$:
	; Phase 3: restore mapping and parent gate state; macros CALL below frame.
	; Restore the launcher mapping value through common map runtime.
	ld	hl,#kos_proc_latch
	ld	a,(kos_proc_index)
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(hl)
	KOS_MAP_RESTORE

	; Put the resumed process's own syscall-gate transition state back;
	; the child's last syscalls left theirs in the common single-depth
	; copy.  Plain field copies do not push; gate-resume macro below CALLs.
	ld	a,(kos_proc_index)
	or	a
	jr	z,006$

	; kos_gate_saved_latch = gate_latch[index]
	ld	hl,#kos_proc_gate_latch
	ld	a,(kos_proc_index)
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(hl)
	ld	(kos_gate_saved_latch),a

	; kos_gate_saved_iff = gate_iff[index]
	ld	hl,#kos_proc_gate_iff
	ld	a,(kos_proc_index)
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	a,(hl)
	ld	(kos_gate_saved_iff),a

	; kos_gate_saved_sp = gate_sp[index]
	ld	hl,#kos_proc_gate_sp
	ld	a,(kos_proc_index)
	add	a,a			; 2 * index
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(kos_gate_saved_sp),de
006$:
	; The board's own gate state for this depth back (Mk2: the parent's
	; crossing open again; at depth 0 the child's last one closed).
	KOS_MAP_GATE_RESUME

	; Phase 4: finish SP/IX/result restoration before restoring sampled IFF.
	; Restore the launcher SP; the next RET returns to the launch call
	; site.  From here to RET there is no stack access.
	ld	sp,ix

	; Restore IX to the C launcher's frame pointer so its epilogue is
	; valid.  LD IX,(nn) needs the value in common memory first.
	ld	hl,#kos_proc_ix
	ld	a,(kos_proc_index)
	add	a,a
	ld	e,a
	ld	d,#0
	add	hl,de
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(kos_proc_ix_tmp),de
	ld	ix,(kos_proc_ix_tmp)

	ld	hl,(kos_proc_status)
	or	a			; carry clear: SYS_EXEC success

	; Restore the launcher IFF sampled before launch DI. Either a kernel
	; or user launcher can have entered with IRQs enabled.
	ld	a,(kos_proc_index)
	ld	e,a
	ld	d,#0
	ld	hl,#kos_proc_iff
	add	hl,de
	ld	a,(hl)
	or	a
	jr	z,005$
	ei
005$:
	ld	hl,(kos_proc_status)
	or	a
	ret
; ----------------------------------------------------------------------
; Routine: _kos_process_continuation_size
; Purpose:
;   Measure gate-stack use for SYS_EXEC preflight.
; Entry:
;   Caller on common gate stack; no runtime stack-membership test.
; Exit:
;   DE=unsigned gateTop-(entrySP+2), SDCC 16-bit result. Not HL. Another
;   stack yields arithmetic difference, not a guaranteed zero.
; Preserves:
;   BC/IX/IY, alternate sets and IFF; same SP after ordinary RET.
; Clobbers:
;   AF/DE/HL; carry cleared before subtraction then reflects subtraction.
; Stack:
;   No local pushes or SP switch; +2 excludes this CALL return word.
; Mapping:
;   Common code/constant, no DAT operations.
; Interrupts:
;   IFF unchanged; caller serializes gate-stack measurement.
; Errors:
;   No validation, bounds check or recoverable refusal.
; Callers:
;   syscall_exec; deeper launch copy includes caller-preflighted slack.
; ----------------------------------------------------------------------
_kos_process_continuation_size::
	ld	hl,#0
	add	hl,sp
	inc	hl
	inc	hl			; caller SP (undo the call's push)
	ex	de,hl			; DE = caller SP
	ld	hl,#kos_gate_stack_top
	or	a
	sbc	hl,de			; HL = gate_top - caller SP
	ex	de,hl			; SDCC 16-bit return is in DE
	ret

	.area _COMMON_DATA

; The three bytes every process page zero carries at 0030h.  Emitted as
; data so the loader can copy one deterministic vector into any bank
; (C name kos_process_page_zero_vector).
_kos_process_page_zero_vector::
	.db	0xC3			; JP kos_syscall_entry
	.dw	kos_syscall_entry

; Continuation state (common RAM, kernel-lifetime). Assembly owns and
; reads/writes these arrays; C selects depth in the launch/resume request.
; All of it is read by
; the resume gate during restoration; common storage survives each map
; change. Temporary calls/NMI pushes use free stack below the saved frame.
kos_proc_cont::
	.ds	8			; saved SP per depth (2 * KOS_EXEC_MAX_DEPTH)
kos_proc_ix::
	.ds	8			; saved IX (C frame pointer) per depth
kos_proc_latch::
	.ds	4			; saved latch per depth
kos_proc_iff::
	.ds	4			; saved IFF2 per depth
kos_proc_index::
	.ds	1			; active depth for the primitive
kos_proc_status::
	.ds	2			; child status carried into resume
kos_proc_gate_sp::
	.ds	8			; shadowed gate caller SP per depth
kos_proc_gate_latch::
	.ds	4			; shadowed gate caller latch per depth
kos_proc_gate_iff::
	.ds	4			; shadowed gate caller IFF per depth
kos_proc_gate_tmp::
	.ds	2
kos_proc_iff_tmp::
	.ds	1
kos_proc_latch_tmp::
	.ds	1
kos_proc_sp_tmp::
	.ds	2
; The resume's IX scratch; also the launch's stack top, read from
; the request and used before the child runs (never live together).
kos_proc_ix_tmp::
kos_proc_stack_top::
	.ds	2
kos_proc_bank::
	.ds	1
kos_proc_entry::
	.ds	2
; KOS_EXEC_MAX_DEPTH - 1 gate-frame save areas of KOS_EXEC_FRAME_SAVE
; bytes each (index i + 1 uses area i).  kos_proc_frames_end pins the
; exact size for mapcheck; KOS_EXEC_FRAME_SAVE is owned by
; kernel/include/process.h.
kos_proc_frames::
	.ds	144
kos_proc_frames_end::
