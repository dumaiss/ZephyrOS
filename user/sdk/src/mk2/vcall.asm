; Permanent CODE veneers own return/cookie frames and restore hidden callers after target RET.

	.module kos_vcall

	.globl kos_vcall
	.globl _kos_vcall_init
	.globl _kos_bank_segments
	.globl kos_vc_target
	.globl kos_vc_banks
	.globl kos_vc_bad_segment
	.globl kos_vc_enter_refused
	.globl kos_vc_leave_refused
	.globl _kos_vcall_fault
	.globl _kos_scratch

SYS_EXIT        = 0x00
SYS_SEG_INFO    = 0x26
KOS_EFAULT      = 0x0C
KOS_SEG_KIND_CODE = 3
SEG_INFO_KIND   = 2		; struct kos_seg_info (abi/kos/seg.h)
SEG_INFO_VIEW   = 7
OP_ENTER        = 3		; KOS_VIEW_OP_ENTER
OP_LEAVE        = 4		; KOS_VIEW_OP_LEAVE
VC_SEGMENTS     = 8		; container ids 1-8
VC_DEPTH        = 16		; nested veneer calls
VC_FRAME        = 3		; the caller's return address, the cookie

; kos_vcall_fault's reason byte.
KOS_VC_FAULT_SEGMENT = 1	; the id names no CODE segment's view
KOS_VC_FAULT_DEPTH   = 2	; nested deeper than the frame stack
KOS_VC_FAULT_ENTER   = 3	; EXEC ENTER refused (error byte: its error)
KOS_VC_FAULT_LEAVE   = 4	; EXEC LEAVE refused (error byte: its error)

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _kos_vcall_init
; Purpose:
;   Initialize software-frame top and cache prepared CODE views from placer
;   ordinal table.
; Entry:
;   One-time startup, valid placer table of8ordinals containing0 or segment
;   ids1..8; zero BSS.
; Exit:
;   vc_fp reset and CODE views cached by ordinal/segment; invalid query/kind
;   caches0.
; Clobbers:
;   AF, BC, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI; RST30 restores caller saved map/IFF. Shared low-data
;   scratch/requests require serialized wrapper use.
; Invariants:
;   No explicit segment-index bounds before vc_views store; valid table is
;   required. Reinit does not fully clear vc_views. Shared low scratch used
;   only before program calls; no mapping activation yet.
; Implementation walkthrough:
;   1. Initialize software-frame top before any CODE invocation.
;   2. Read valid placer ordinal table; zero skips query and stores0.
;   3. Query segment metadata before caching; only CODE kind with successful
;   reply supplies view.
;   4. Publish per-segment and per-ordinal caches, no mapping activation.
; ----------------------------------------------------------------------
_kos_vcall_init::
	; Phase 1 — Initialize software-frame top before any CODE invocation.
	ld	hl,#vc_frames
	ld	(vc_fp),hl
	ld	hl,#_kos_bank_segments
	ld	de,#kos_vc_banks
	ld	b,#VC_SEGMENTS
init_next:
	; Phase 2 — Read valid placer ordinal table; zero skips query and stores0.
	ld	a,(hl)			; the ordinal's segment, 0 if none
	or	a
	jr	z,init_store
	push	bc
	push	de
	push	hl
	; Phase 3 — Query segment metadata before caching; only CODE kind with
	; successful reply supplies view.
	ld	(_kos_scratch),a	; the block in the low-window scratch
	ld	hl,#_kos_scratch + 4	; (argument blocks live in 0100h-1FFFh):
	ld	(_kos_scratch + 2),hl	; {segment, reserved, buffer}, the record
	xor	a
	ld	(_kos_scratch + 1),a
	ld	hl,#_kos_scratch
	ld	a,#SYS_SEG_INFO
	rst	0x30
	ld	c,#0
	jr	c,init_view		; no such segment: no view
	ld	a,(_kos_scratch + 4 + SEG_INFO_KIND)
	cp	#KOS_SEG_KIND_CODE
	jr	nz,init_view
	ld	a,(_kos_scratch + 4 + SEG_INFO_VIEW)
	ld	c,a
init_view:
	; Phase 4 — Publish per-segment and per-ordinal caches, no mapping
	; activation.
	ld	a,(_kos_scratch)	; vc_views[segment - 1] = the view
	add	a,#<(vc_views - 1)
	ld	l,a
	adc	a,#>(vc_views - 1)
	sub	l
	ld	h,a
	ld	(hl),c
	ld	a,c
	pop	hl
	pop	de
	pop	bc
init_store:
	ld	(de),a			; kos_vc_banks[ordinal - 1]
	inc	de
	inc	hl
	djnz	init_next
	ret

; ----------------------------------------------------------------------
; Routine: kos_vcall
; Purpose:
;   Enter CODE view while preserving ordinary caller argument and return
;   conventions.
; Entry:
;   Permanent generated veneer CALL followed by segment byte,target word;
;   caller registers/arguments intact, initialized cache.
; Exit:
;   Target entered with A/BC/DE/HL and ordinary argument stack restored;
;   invalid/deep/ENTER failure exits EFAULT.
; Clobbers:
;   Entry flags (not a preserved argument); scratch singleton
; Stack:
;   Permanent process stack survives CODE-zone remaps. Software veneer frames
;   retain caller return/cookie; __banked adapter adds exactly three bytes
;   below its argument frame.
; Mapping:
;   RST28 ENTER/LEAVE changes zone mapping and restores vector-entry IFF.
;   Permanent adapter/epilogue and stack remain executable; LEAVE precedes
;   hidden-caller fetch.
; Interrupts:
;   No local normal-path DI/EI. Target owns its own IFF effects. Event
;   handlers and callees stay permanent and never call veneers; shared
;   scratch is not asynchronously reentrant. Fatal unexpected return traps
;   DI/HALT.
; Invariants:
;   Check depth/id/view before ENTER, save caller return+cookie only after
;   success, substitute permanent epilogue before target. Nested calls
;   use16software frames. Event handlers/callees remain permanent and do not
;   call veneers. Code/stack must survive zone mapping.
; Implementation walkthrough:
;   1. Save argument registers in permanent scratch before consuming veneer
;   inline metadata.
;   2. Pop veneer continuation and validate frame capacity/id/view before
;   mapping.
;   3. ENTER CODE view; failure exits without target, no software frame
;   committed.
;   4. Save caller return+cookie, install permanent epilogue, then restore
;   arguments and RET into target.
; ----------------------------------------------------------------------
kos_vcall::
	; Phase 1 — Save argument registers in permanent scratch before consuming
	; veneer inline metadata.
	ld	(vc_hl),hl
	ld	(vc_de),de
	ld	(vc_bc),bc
	ld	(vc_a),a
	; Phase 2 — Pop veneer continuation and validate frame capacity/id/view
	; before mapping.
	pop	hl			; the veneer's segment and target
	ld	a,(vc_fp)
	cp	#<vc_frames_end		; exact: the frame stack is 48 bytes
	jr	z,vc_deep
	ld	a,(hl)
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(kos_vc_target),de
	dec	a			; segment 1-8 -> its CODE view
	cp	#VC_SEGMENTS
	jr	nc,kos_vc_bad_segment
	add	a,#<vc_views
	ld	l,a
	adc	a,#>vc_views
	sub	l
	ld	h,a
	ld	a,(hl)
	or	a
	jr	z,kos_vc_bad_segment
	; Phase 3 — ENTER CODE view; failure exits without target, no software
	; frame committed.
	ld	l,a
	ld	h,#OP_ENTER
	rst	0x28
	jr	c,kos_vc_enter_refused
	; Phase 4 — Save caller return+cookie, install permanent epilogue, then
	; restore arguments and RET into target.
	ld	a,l			; the cookie
	pop	de			; the caller's return address
	ld	hl,(vc_fp)
	ld	(hl),e
	inc	hl
	ld	(hl),d
	inc	hl
	ld	(hl),a
	inc	hl
	ld	(vc_fp),hl
	ld	hl,#vc_return		; the callee returns here
	push	hl
	ld	hl,(kos_vc_target)
	push	hl
	ld	hl,(vc_hl)
	ld	de,(vc_de)
	ld	bc,(vc_bc)
	ld	a,(vc_a)
	ret				; enter the target

; ----------------------------------------------------------------------
; Routine: vc_return
; Purpose:
;   Restore CODE caller mapping before resuming its return address,
;   preserving target results.
; Entry:
;   Target RET reached permanent epilogue; top software frame owns caller
;   return/cookie; result A/flags/DE/HL live.
; Exit:
;   LEAVE then restore caller PC and A/flags/DE/HL. Refusal exits EFAULT
;   after target effects.
; Clobbers:
;   BC via RST28; scratch singleton
; Stack:
;   Permanent process stack survives CODE-zone remaps. Software veneer frames
;   retain caller return/cookie; __banked adapter adds exactly three bytes
;   below its argument frame.
; Mapping:
;   RST28 ENTER/LEAVE changes zone mapping and restores vector-entry IFF.
;   Permanent adapter/epilogue and stack remain executable; LEAVE precedes
;   hidden-caller fetch.
; Interrupts:
;   No local normal-path DI/EI. Target owns its own IFF effects. Event
;   handlers and callees stay permanent and never call veneers; shared
;   scratch is not asynchronously reentrant. Fatal unexpected return traps
;   DI/HALT.
; Invariants:
;   Save result before LEAVE, restore map BEFORE returning to possibly hidden
;   caller. Software frame popped only after LEAVE success; no local IFF
;   toggle, vector restores entry state.
; Implementation walkthrough:
;   1. Save result words/AF before vector destroys registers.
;   2. Fetch top cookie and LEAVE; target effects already exist if refused.
;   3. After mapping restore recover caller return and pop software frame,
;   then restore result.
; ----------------------------------------------------------------------
vc_return:
	; Phase 1 — Save result words/AF before vector destroys registers.
	ld	(vc_hl),hl
	ld	(vc_de),de
	push	af
	; Phase 2 — Fetch top cookie and LEAVE; target effects already exist if
	; refused.
	ld	hl,(vc_fp)
	dec	hl
	ld	l,(hl)			; the cookie
	ld	h,#OP_LEAVE
	rst	0x28
	jr	c,kos_vc_leave_refused
	; Phase 3 — After mapping restore recover caller return and pop software
	; frame, then restore result.
	ld	hl,(vc_fp)
	dec	hl
	dec	hl
	ld	d,(hl)
	dec	hl
	ld	e,(hl)			; the caller's return, its code shown
	ld	(vc_fp),hl
	pop	af
	push	de
	ld	hl,(vc_hl)
	ld	de,(vc_de)
	ret

vc_deep:
	ld	a,#KOS_VC_FAULT_DEPTH
	jr	vc_fatal
; ----------------------------------------------------------------------
; Routine: kos_vc_bad_segment
; Purpose:
;   Terminate on invalid or uncached segment identity.
; Entry:
;   Invalid segment/id/view branch, caller code still permanent.
; Exit:
;   Record reasonSEGMENT and raw EXIT(EFAULT), no flushing.
; Clobbers:
;   AF, HL
; Stack:
;   Uses permanent caller stack until nonreturning kernel transition; no
;   local SP switch.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   RST30 gate owns normal mapping/IFF restoration. Unexpected carry-clear
;   nonreturning operation traps DI/HALT.
; Invariants:
;   No rollback/typed return; target not entered on this branch. Uses shared
;   fault/result scratch.
; ----------------------------------------------------------------------
kos_vc_bad_segment::
	ld	a,#KOS_VC_FAULT_SEGMENT
	jr	vc_fatal
; ----------------------------------------------------------------------
; Routine: kos_vc_enter_refused
; Purpose:
;   Record ENTER refusal and terminate before target invocation.
; Entry:
;   A=carried ENTER errno; permanent adapter code.
; Exit:
;   Record error+ENTER reason then raw EXIT(EFAULT).
; Clobbers:
;   AF, HL
; Stack:
;   Uses permanent caller stack until nonreturning kernel transition; no
;   local SP switch.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   RST30 gate owns normal mapping/IFF restoration. Unexpected carry-clear
;   nonreturning operation traps DI/HALT.
; Invariants:
;   No target call on ENTER failure; no console/stream flush or application
;   recovery.
; ----------------------------------------------------------------------
kos_vc_enter_refused::
	ld	(_kos_vcall_fault + 1),a
	ld	a,#KOS_VC_FAULT_ENTER
	jr	vc_fatal
; ----------------------------------------------------------------------
; Routine: kos_vc_leave_refused
; Purpose:
;   Record LEAVE refusal after target effects and terminate without unsafe
;   caller resume.
; Entry:
;   A=carried LEAVE errno AFTER target completed; permanent epilogue,
;   arbitrary signature result saved.
; Exit:
;   Record error+LEAVE reason then raw EXIT(EFAULT); unexpected return
;   DI/HALT trap.
; Clobbers:
;   AF, HL
; Stack:
;   Permanent process stack survives CODE-zone remaps. Software veneer frames
;   retain caller return/cookie; __banked adapter adds exactly three bytes
;   below its argument frame.
; Mapping:
;   RST28 ENTER/LEAVE changes zone mapping and restores vector-entry IFF.
;   Permanent adapter/epilogue and stack remain executable; LEAVE precedes
;   hidden-caller fetch.
; Interrupts:
;   No local normal-path DI/EI. Target owns its own IFF effects. Event
;   handlers and callees stay permanent and never call veneers; shared
;   scratch is not asynchronously reentrant. Fatal unexpected return traps
;   DI/HALT.
; Invariants:
;   Cannot resume hidden caller safely after failed LEAVE; target effects
;   remain, no rollback/flush. Fatal tail shares raw exit with
;   invalid/depth/enter branches.
; Implementation walkthrough:
;   1. Retain carried LEAVE error after target ran; safe typed return is
;   impossible.
;   2. Record fatal reason and issue raw EXIT(EFAULT), without flushing or
;   rollback.
;   3. Trap an unexpected raw EXIT return with IRQs masked and HALT loop.
; ----------------------------------------------------------------------
kos_vc_leave_refused::
	; Phase 1 — Retain carried LEAVE error after target ran; safe typed return
	; is impossible.
	ld	(_kos_vcall_fault + 1),a
	ld	a,#KOS_VC_FAULT_LEAVE
; The fatal exit: SYS_EXIT {status = KOS_EFAULT}, nothing else run.
vc_fatal:
	; Phase 2 — Record fatal reason and issue raw EXIT(EFAULT), without
	; flushing or rollback.
	ld	(_kos_vcall_fault),a
	ld	hl,#KOS_EFAULT
	ld	(vc_hl),hl
	ld	hl,#vc_hl
	ld	a,#SYS_EXIT
	rst	0x30
	; Phase 3 — Trap an unexpected raw EXIT return with IRQs masked and HALT
	; loop.
	di				; SYS_EXIT never returns
vc_stop:
	halt
	jr	vc_stop

; Per-process permanent BSS: fault pair, transient register/target scratch,
; vc_fp and16three-byte software frames, plus8view ids per segment/ordinal.
; Startup initializes frame top/cache under valid placer table; target calls
; nest via frames, but event handlers never reenter transient scratch.
	.area _DATA

_kos_vcall_fault::
	.ds	2			; the reason, the refused error
vc_hl:
	.ds	2
vc_de:
	.ds	2
vc_bc:
	.ds	2
vc_a:
	.ds	1
kos_vc_target::
	.ds	2
vc_fp:
	.ds	2
vc_views:
	.ds	VC_SEGMENTS		; per segment id: its CODE view, 0 none
kos_vc_banks::
	.ds	VC_SEGMENTS		; per bank ordinal: its CODE view
vc_frames:
	.ds	VC_DEPTH * VC_FRAME
vc_frames_end:
