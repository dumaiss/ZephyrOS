; State/layout: fixed zone/view/activation arrays match view.h and view.c
; assertions. Common kos_map_sp/stack are single-operation state; op_s1/cookie
; are fixed scratch. RST28 is nonnested and never calls a cold body. The three
; vector bytes are copied to every program page0, not executed at their source.

; -----------------------------------------------------------------------------
; KonaOS views and executable activations: the Zephyr-80 Mk2 mapping
; operations a program makes without a syscall (architecture 2.7.6).
;
; Every program page-0 image carries the view vector at KOS_VIEW_VECTOR
; (0028h: RST 28h), _kos_view_vector below, which exec copies there
; (kernel/process/exec.c).  It reaches kos_view_entry in common memory,
; which masks interrupts, moves SP onto kos_map_stack, selects the system
; bank and runs kos_map_op in the fixed region: H = the operation, L = a
; view id or an activation cookie (kernel/memory/mk2/view.h).
;
;   H = 1 DATA OPEN, 2 DATA CLOSE, 5 DATA REPLACE (E = the replaced view)
;   H = 3 EXEC ENTER (L = a CODE view), 4 EXEC LEAVE (L = a cookie)
;
; Each operation writes exactly one zone's working entries, ascending,
; each mirror before its OUT, the cached-image identity dropped before
; the first; a refusal changes nothing.  Any other H is EINVAL.
; -----------------------------------------------------------------------------

	.module view_ops_mk2
	.include "hardware.inc"
	.include "memory.inc"
	.include "map_ops.inc"

	.globl _kos_dat_running
	.globl _kos_dat_images
	.globl _kos_event_in_handler
	.globl _process_running_pid

; The view pool (kernel/memory/mk2/view.h struct kos_view, KOS_VIEW_*).
KOS_VIEW_MAX     = 16
KOS_VIEW_SIZE    = 13
KOS_VIEW_PID     = 1
KOS_VIEW_ZONE    = 2
KOS_VIEW_BELOW   = 3
KOS_VIEW_ENTRY   = 5
KOS_VIEW_PAGES   = 7
KOS_VIEW_GEN_MASK = 0x07
KOS_VIEW_CODE    = 0x08
KOS_VIEW_HANDLER = 0x40
KOS_VIEW_OPEN    = 0x80
; The activation pool (view.h struct kos_act): {generation, pid, view,
; below}; a cookie is KOS_ACT_COOKIE | slot << 3 | generation.
KOS_ACT_MAX      = 16
KOS_ACT_SIZE     = 4
KOS_ACT_VIEW     = 2
KOS_ACT_COOKIE   = 0x80
; A zone row (view.h struct kos_zone_state): plan[4], then top[4].
KOS_ZONES_MAX    = 4
KOS_ZONE_ROW     = 8
; abi/kos/xmem.h KOS_VIEW_OP_*, abi/kos/errno.h.
KOS_VIEW_OP_OPEN  = 1
KOS_VIEW_OP_CLOSE = 2
KOS_VIEW_OP_REPLACE = 5
VIEW_EINVAL      = 0x02		; KOS_EINVAL
VIEW_EBUSY       = 0x04		; KOS_EBUSY
VIEW_ENOSPC      = 0x06		; KOS_ENOSPC

; The entry's stack (common): an NMI with the RT handler's
; KOS_RT_STACK_MAX bytes (the body pushes nothing), and two spare words;
; the program's SP is kept just above it.
KOS_MAP_STACK_SIZE = 8

	.ifne	(KOS_DAT_CACHED >> 8) - (KOS_DAT_SYSTEM >> 8)
	.error	1	; view_write steps from KOS_DAT_CACHED to a mirror
	.endif

	.area _CODE

; The three bytes every program page-0 image carries at KOS_VIEW_VECTOR
; (C name kos_view_vector): RST 28h.
_kos_view_vector::
	.db	0xC3			; JP kos_view_entry
	.dw	kos_view_entry

	.area _COMMON

; ----------------------------------------------------------------------
; Routine: kos_view_entry
; Purpose:
;   RST28 entry for DATA views and CODE activations.
; Entry:
;   Working context, H=operation,L=id/cookie,E=replaced id; program stack
;   permanent outside zones.
; Exit:
;   Via kos_map_back: carry clear HL=0/cookie, or carry set A=errno, prior
;   IFF restored.
; Clobbers:
;   AF, BC, DE, HL; IX/IY and alternate sets untouched.
; Stack:
;   Push IFF sample on program stack, save resulting SP, switch to common
;   map stack before selecting system. Body is stackless.
; Mapping:
;   Common entry/return and scratch remain visible; fixed body writes only
;   target working zone.
; Interrupts:
;   Sample IFF2 up to three times then DI; NMI remains possible, never
;   remaps.
; Implementation walkthrough:
;   1. Sample caller IFF before masking. 2. Save IFF on still-visible
;   program stack and switch SP to common. 3. Select system and JP fixed
;   kos_map_op; all success/refusal returns converge at kos_map_back, no
;   nested entry.
; ----------------------------------------------------------------------
kos_view_entry::
	; Phase 1: sample enabled state before masking, covering LD A,I race.
	ld	a,i
	jp	pe,view_iff
	ld	a,i
	jp	pe,view_iff
	ld	a,i
view_iff:
	di
	; Phase 2: save IFF on program stack, then claim common stack before select.
	push	af			; P/V = the caller's IFF2
	ld	(kos_map_sp),sp
	ld	sp,#kos_map_stack_top
	ld	a,#KOS_DAT_CTL_SYSTEM
	KOS_DAT_SELECT
	; Phase 3: fixed stackless body owns validation and zone commitment.
	jp	kos_map_op

; ----------------------------------------------------------------------
; Routine: kos_map_back
; Purpose:
;   Shared successful/refused RST28 return.
; Entry:
;   HL=result,D=0 success/FF refusal,E=error,BC=control port; IRQs masked.
; Exit:
;   Working selected, saved program SP restored, carry from D bit0,A=E;
;   prior sampled IFF restored.
; Clobbers:
;   AF, SP locally; preserves incoming HL,BC,DE and IX/IY/alternate sets.
; Stack:
;   Restore SP only after working select, then pop saved AF/IFF sample
;   before ordinary RET.
; Mapping:
;   Common code survives select; program stack must remain permanent outside
;   zones.
; Interrupts:
;   P/V from saved sample chooses EI. EI precedes result reconstruction, so
;   IRQ may occur before RET after stack/mapping are valid; NMI never
;   remaps.
; Implementation walkthrough:
;   1. Select working mirror-first. 2. Restore saved SP/pop IFF and
;   conditionally EI. 3. Rebuild carry/error without destroying HL result
;   and RET; no error-specific cleanup remains here.
; ----------------------------------------------------------------------
kos_map_back::
	; Phase 1: restore working context before program stack.
	ld	a,#KOS_DAT_CTL_WORKING
	KOS_DAT_SELECT_BC
	; Phase 2: pop sampled IFF after frame memory is visible.
	ld	sp,(kos_map_sp)
	pop	af
	jp	po,view_masked
	ei
view_masked:
	; Phase 3: both IFF branches rebuild refusal carry/error then return.
	ld	a,d
	rra				; carry = refused
	ld	a,e
	ret

	.area _COMMON_DATA

kos_map_stack::
	.ds	KOS_MAP_STACK_SIZE
kos_map_stack_top::
kos_map_sp:
	.ds	2

	.area _DATA

; The zone rows, one per pid (kernel/memory/mk2/view.h kos_zone_state):
; fixed data, read with no cold set mapped.
_kos_zone_state::
	.ds	KOS_ZONE_ROW * 7	; PROCESS_TABLE_SIZE (tools/mapcheck.py)
_kos_zone_state_end::
; The view pool (kernel/memory/mk2/view.h kos_views).
_kos_views::
	.ds	KOS_VIEW_MAX * KOS_VIEW_SIZE
_kos_views_end::
; The running process's zone tops and event-handler flag
; (kernel/memory/mk2/view.h kos_view_tops, kos_view_handler).
_kos_view_tops::
	.ds	2
_kos_view_handler::
	.ds	2
; The activation pool, one for every process (kernel/memory/mk2/view.h
; kos_acts): a record per invocation of a CODE view.
_kos_acts::
	.ds	KOS_ACT_MAX * KOS_ACT_SIZE
_kos_acts_end::
; The body's scratch (it pushes nothing: the map stack is NMI headroom).
; ENTER: the view record, the cookie; LEAVE: the activation record.
op_s1:
	.ds	2
op_cookie:
	.ds	1

	.area _CODE

; Macro: VIEW_RECORD
; A=slot<<3 (valid view slot) -> HL=13-byte view record; AF/DE/HL clobbered,
; BC/IX/IY/alternates preserved. Pure fixed-address arithmetic, no stack,
; remap or IFF effect.
	.macro	VIEW_RECORD
	ld	e,a			; 8 * index
	rrca
	ld	d,a			; 4 * index
	rrca
	rrca
	add	a,d
	add	a,e			; 13 * index
	ld	hl,#_kos_views
	add	a,l
	ld	l,a
	adc	a,h
	sub	l
	ld	h,a
	.endm

; Macro: VIEW_WRITE
; A=count1..6,C=first working entry,DE=validated pages. Invalidate cached
; identity before first ascending mirror/OUT write. Clobbers AF/B/C/DE/HL, no
; stack/alternate use. Masked system-context body keeps code/stack fixed;
; caller commits zone links before invoking. Six suffix cases share
; KOS_DAT_SET_NEXT.
	.macro	VIEW_WRITE ?w1, ?w2, ?w3, ?w4, ?w5
	ld	hl,#KOS_DAT_CACHED + 1
	ld	(hl),#0
	ld	b,a
	ld	a,c
	add	a,#<KOS_DAT_SYSTEM
	ld	l,a			; HL = entry C's mirror
	ld	a,b
	cp	#2
	jr	z,w2
	cp	#1
	jr	z,w1
	cp	#3
	jr	z,w3
	cp	#4
	jr	z,w4
	cp	#5
	jr	z,w5
	KOS_DAT_SET_NEXT
w5:
	KOS_DAT_SET_NEXT
w4:
	KOS_DAT_SET_NEXT
w3:
	KOS_DAT_SET_NEXT
w2:
	KOS_DAT_SET_NEXT
w1:
	KOS_DAT_SET_NEXT
	.endm

; Macro: VIEW_CHECK
; L=live view id; validate nonzero generation, slot, exact generation and
; running pid. Success HL=record,C=id; failure JP op_einval before external
; mutation. AF/C/DE/HL clobbered, IX/IY/alternates preserved; stackless, no
; DAT/IFF effects.
	.macro	VIEW_CHECK
	ld	a,l
	and	#KOS_VIEW_GEN_MASK
	jp	z,op_einval		; generation 0: no view
	ld	c,l			; C = the id
	xor	l			; index << 3
	cp	#KOS_VIEW_MAX << 3
	jp	nc,op_einval
	VIEW_RECORD
	ld	a,(hl)
	xor	c
	and	#KOS_VIEW_GEN_MASK
	jp	nz,op_einval		; free or another generation
	inc	hl
	ld	a,(_process_running_pid)
	cp	(hl)
	jp	nz,op_einval		; another process's
	dec	hl
	.endm

; Macro: VIEW_RECORD_DE
; A=slot<<3 -> DE=view record, preserving HL/B/IX/IY/alternates. Clobbers
; AF/C/DE; pure stackless fixed address arithmetic, no DAT/IFF effect.
	.macro	VIEW_RECORD_DE
	rrca
	rrca
	rrca				; index
	ld	c,a
	add	a,a
	add	a,c			; 3 * index
	add	a,a
	add	a,a			; 12 * index
	add	a,c			; 13 * index
	add	a,#<_kos_views
	ld	e,a
	adc	a,#>_kos_views
	sub	e
	ld	d,a
	.endm

; Macro: VIEW_TOP
; HL=view zone byte (validated1..4), kos_view_tops bound -> DE=zone top byte.
; AF/DE clobbered, HL/BC/IX/IY/alternates preserved; stackless arithmetic, no
; mapping/IFF effect.
	.macro	VIEW_TOP
	ld	de,(_kos_view_tops)
	ld	a,(hl)			; zone 1-4
	dec	a
	add	a,e
	ld	e,a
	adc	a,d
	sub	e
	ld	d,a
	.endm

; Macro: ACT_RECORD
; A=activation slot<<3 -> HL=record+constant offset. AF/HL clobbered;
; BC/DE/IX/IY/alternates preserved. Caller validates cookie first; pure
; stackless fixed arithmetic, no DAT/IFF effect.
	.macro	ACT_RECORD offset
	rrca
	add	a,#<(_kos_acts + offset)
	ld	l,a
	adc	a,#>(_kos_acts + offset)
	sub	l
	ld	h,a
	.endm

; ----------------------------------------------------------------------
; Routine: kos_map_op
; Purpose:
;   Validate and commit DATA/CODE zone-stack operations.
; Entry:
;   System selected, IRQs masked, H=operation,L=id/cookie,E=REPLACE old id;
;   fixed running pointers coherent.
; Exit:
;   JP kos_map_back with HL=0/cookie,D=0 or D=FF/E=EINVAL,EBUSY,ENOSPC;
;   BC=control port.
; Clobbers:
;   AF, BC, DE, HL, fixed op_s1/op_cookie; IX/IY and alternates untouched.
; Stack:
;   No PUSH/POP/CALL in body or its macros; common map stack is reserved for
;   asynchronous entry headroom.
; Mapping:
;   Only one zone working run changes; cache invalid before first write,
;   mirrors before OUT. Refusals leave external state unchanged, including
;   REPLACE rollback.
; Interrupts:
;   Masked, nonnested map operation; NMI cannot remap.
; Implementation walkthrough:
;   1. Dispatch operation and validate live generation/owner/type, handler
;   scope and LIFO top. 2. OPEN links below/top; CLOSE/LEAVE pop; ENTER
;   reserves a generation-bearing activation; REPLACE exchanges top with one
;   handler-check rollback. 3. Write zone pages once through VIEW_WRITE, or
;   home pages on empty top; canonicalize cache to running image only if all
;   four tops empty. 4. Return result/refusal through common kos_map_back.
;   All validation precedes commitment except explicitly undone REPLACE top;
;   no allocator/page ownership transfer.
; ----------------------------------------------------------------------
kos_map_op::
	; Phase 1: dispatch OPEN and validate live view before linking it.
	dec	h
	jp	nz,op_close
	; OPEN: a live view that is not on a stack already.
	VIEW_CHECK
	bit	7,(hl)			; KOS_VIEW_OPEN
	jp	nz,op_ebusy
	ld	de,(_kos_view_handler)
	ld	a,(de)
	or	a
	ld	a,#KOS_VIEW_OPEN
	jr	z,op_open_flags
	ld	a,#KOS_VIEW_OPEN | KOS_VIEW_HANDLER
op_open_flags:
	or	(hl)
	ld	(hl),a
	inc	hl
	inc	hl
	VIEW_TOP
	ld	a,(de)			; below = the zone's top
	inc	hl
	ld	(hl),a
	ld	a,c			; top = this view
	ld	(de),a
	inc	hl
	inc	hl
	ld	c,(hl)			; C = the first entry
	inc	hl
	ld	a,(hl)			; A = the zone's pages
	inc	hl
	ex	de,hl			; DE = the view's pages
	; Phase 2 shared commit: drop cache before ascending working-zone writes.
op_write:				; also CLOSE and LEAVE to the one below,
					; and REPLACE
	VIEW_WRITE
op_done:
	ld	hl,#0
	ld	d,h
	KOS_DAT_CONTROL_BC
	jp	kos_map_back

op_ebusy:
	ld	e,#VIEW_EBUSY
	jr	op_refuse
op_einval:
	ld	e,#VIEW_EINVAL
	; Refusal exit: no zone remap; D/errno select common return result.
op_refuse:
	ld	hl,#0
	ld	d,#0xFF
	KOS_DAT_CONTROL_BC
	jp	kos_map_back

	; Phase 1 CLOSE: validate handler scope and top before unlinking.
op_close:
	dec	h			; H = KOS_VIEW_OP_CLOSE
	jp	nz,op_exec
	; CLOSE: an open view, opened in the running handler if one runs,
	; on top of its zone's stack.
	VIEW_CHECK
	ld	a,(hl)
	rla				; carry = KOS_VIEW_OPEN
	jp	nc,op_einval
	rla				; carry = KOS_VIEW_HANDLER
	jr	c,op_close_top
	ld	de,(_kos_view_handler)	; opened outside the running handler
	ld	a,(de)
	or	a
	jp	nz,op_einval
op_close_top:
	inc	hl
	inc	hl
	VIEW_TOP
	ld	a,(de)
	cp	c
	jp	nz,op_ebusy		; not the zone's last opened view
	dec	hl
	dec	hl
	ld	a,(hl)
	and	#KOS_VIEW_GEN_MASK	; neither OPEN nor HANDLER
	ld	(hl),a
	inc	hl
	inc	hl
	inc	hl
	ld	a,(hl)			; the view below
	ld	(de),a			; is the zone's top
	inc	hl
	inc	hl
	ld	c,(hl)			; C = the first entry
	inc	hl
	ld	b,(hl)			; B = the zone's pages
	or	a
	jr	z,op_close_own
	; The view below shows again; the identity stays dropped.
	and	#(KOS_VIEW_MAX - 1) << 3
op_close_view:				; also LEAVE: A = the view's index << 3
	VIEW_RECORD
	ld	de,#KOS_VIEW_PAGES
	add	hl,de
	ex	de,hl			; DE = its pages
	ld	a,b
	jp	op_write
	; Phase 2 empty-stack commit: restore home pages, canonicalize only if all tops empty.
op_close_own:
	ld	a,c			; the image row from the first page
	sub	#KOS_DAT_ENTRIES
	ld	hl,(_kos_dat_running)
	add	a,l
	ld	e,a
	adc	a,h
	sub	e
	ld	d,a			; DE = the program's own pages
	ld	a,b
	VIEW_WRITE
	; The identity rule: the running image when no zone has a top (no
	; view open, no activation).
	ld	hl,(_kos_view_tops)
	ld	a,(hl)
	inc	hl
	or	(hl)
	inc	hl
	or	(hl)
	inc	hl
	or	(hl)
	jp	nz,op_done
	ld	hl,(_kos_dat_running)
	ld	(KOS_DAT_CACHED),hl
	jp	op_done

; H - 2: 3 REPLACE, 1 ENTER, 2 LEAVE; anything else is EINVAL.
	; Phase 1 CODE/REPLACE dispatch: validate cookie and LIFO ownership.
op_exec:
	ld	a,h
	cp	#KOS_VIEW_OP_REPLACE - KOS_VIEW_OP_CLOSE
	jp	z,op_replace
	dec	h
	jp	z,op_enter
	dec	h
	jp	nz,op_einval
	; LEAVE: L = a live activation of the running process, outside an
	; event handler, on top of its zone.  The activation below it is the
	; zone's top again and the zone shows its view, or the zone's own
	; pages; the record is free.
	ld	c,l			; C = the cookie
	bit	7,l
	jp	z,op_einval		; a view id
	ld	a,l
	and	#(KOS_ACT_MAX - 1) << 3
	ACT_RECORD 0
	ld	a,c
	and	#KOS_VIEW_GEN_MASK
	jp	z,op_einval
	cp	(hl)
	jp	nz,op_einval		; free or another generation
	inc	hl
	ld	a,(_process_running_pid)
	cp	(hl)
	jp	nz,op_einval		; another process's
	ld	(op_s1),hl		; the record's pid byte
	ld	de,(_kos_view_handler)
	ld	a,(de)
	or	a
	jp	nz,op_ebusy		; a handler owns no activation
	inc	hl
	ld	a,(hl)			; the view
	inc	hl
	ld	b,(hl)			; B = the activation below
	and	#(KOS_VIEW_MAX - 1) << 3
	VIEW_RECORD
	inc	hl
	inc	hl			; the zone
	VIEW_TOP
	ld	a,(de)
	cp	c
	jp	nz,op_ebusy		; not the zone's top
	ld	a,b
	; Phase 2 LEAVE commit: unlink activation, retain generation, show predecessor/home.
	ld	(de),a			; the activation below is the top
	ld	de,(op_s1)
	dec	de
	ld	a,(de)
	rlca
	rlca
	rlca
	ld	(de),a			; free: the generation kept in bits 3-5
	inc	hl
	inc	hl
	inc	hl
	ld	c,(hl)			; C = the first entry
	inc	hl
	ld	a,b
	ld	b,(hl)			; B = the zone's pages
	or	a
	jp	z,op_close_own
	and	#(KOS_ACT_MAX - 1) << 3
	ACT_RECORD KOS_ACT_VIEW
	ld	a,(hl)			; the view of the activation below
	and	#(KOS_VIEW_MAX - 1) << 3
	jp	op_close_view

; ENTER: L = a live CODE view of the running process, outside an event
; handler, and a free activation record.  The record takes the next
; generation, the view and the zone's top (below it); its cookie becomes
; the zone's top and the zone shows the view.  A view already on top
; gets another record: every invocation has its own.
	; Phase 1 ENTER: validate CODE view and handler exclusion before reserving slot.
op_enter:
	ld	c,l			; C = the view id
	ld	a,l
	cp	#KOS_VIEW_MAX << 3
	jp	nc,op_einval		; a cookie, or past the pool
	and	#(KOS_VIEW_MAX - 1) << 3
	VIEW_RECORD
	ld	a,c
	and	#KOS_VIEW_GEN_MASK
	or	#KOS_VIEW_OPEN | KOS_VIEW_CODE
	cp	(hl)
	jp	nz,op_einval		; not a live CODE view of this generation
	inc	hl
	ld	a,(_process_running_pid)
	cp	(hl)
	jp	nz,op_einval		; another process's
	ld	de,(_kos_view_handler)
	ld	a,(de)
	or	a
	jp	nz,op_ebusy		; no activation inside a handler
	inc	hl			; the zone
	ld	(op_s1),hl
	ld	hl,#_kos_acts
	ld	de,#KOS_ACT_SIZE
	ld	b,#KOS_ACT_MAX
enter_scan:
	ld	a,(hl)
	and	#KOS_VIEW_GEN_MASK
	jr	z,enter_free
	add	hl,de
	djnz	enter_scan
	ld	e,#VIEW_ENOSPC		; every record is live
	jp	op_refuse
	; Phase 2 ENTER commit: mint generation/cookie, link predecessor and install pages.
enter_free:
	or	(hl)			; the last generation, in bits 3-5
	rrca
	rrca
	rrca
	inc	a
	and	#KOS_VIEW_GEN_MASK
	jr	nz,enter_gen
	inc	a			; 1 follows 7
enter_gen:
	ld	(hl),a
	ld	a,#KOS_ACT_MAX
	sub	b			; the slot
	add	a,a
	add	a,a
	add	a,a
	or	(hl)
	or	#KOS_ACT_COOKIE
	ld	(op_cookie),a
	ld	b,a			; B = the cookie
	inc	hl
	ld	a,(_process_running_pid)
	ld	(hl),a
	inc	hl
	ld	(hl),c			; the view
	inc	hl
	ex	de,hl			; DE = the record's below byte
	ld	hl,(op_s1)
	ld	a,(hl)			; the zone, 1-4
	ld	hl,(_kos_view_tops)
	dec	a
	add	a,l
	ld	l,a
	adc	a,h
	sub	l
	ld	h,a			; HL = the zone's top
	ld	a,(hl)
	ld	(de),a			; below: the zone's top
	ld	(hl),b			; the zone's top: this activation
	ld	hl,(op_s1)
	inc	hl
	inc	hl
	inc	hl
	ld	c,(hl)			; C = the first entry
	inc	hl
	ld	a,(hl)			; A = the zone's pages
	inc	hl
	ex	de,hl			; DE = the view's pages
	VIEW_WRITE
	ld	a,(op_cookie)
	ld	l,a
	ld	h,#0
	ld	d,h
	KOS_DAT_CONTROL_BC
	jp	kos_map_back

; REPLACE: L = the new view, checked as OPEN checks it; E = the replaced
; view, the top of the new view's zone (only the running process's own
; open views are ever a zone's top) and, inside an event handler, one
; the handler opened.  The replaced view is closed, the new one is open
; over the view below it, and the zone's entries are written once from
; the new view's pages.  The identity stays dropped: a view shows.
; Interrupts are masked: the top is written once the compare passes and
; put back by the one refusal that can follow.
	; Phase 1 REPLACE: validate new/old top; only handler-scope check can follow top mutation.
op_replace:
	ld	b,e			; B = the replaced view
	ld	a,l
	and	#KOS_VIEW_GEN_MASK
	jp	z,op_einval		; generation 0: no view
	ld	c,l			; C = the new view
	xor	l
	cp	#KOS_VIEW_MAX << 3
	jp	nc,op_einval
	VIEW_RECORD
	ld	a,c
	and	#KOS_VIEW_GEN_MASK
	cp	(hl)
	jp	nz,replace_bad		; not a closed view of this generation
	inc	hl
	ld	a,(_process_running_pid)
	cp	(hl)
	jp	nz,op_einval		; another process's
	inc	hl			; the zone
	VIEW_TOP
	ld	a,(de)
	or	a
	jp	z,op_einval		; the zone shows no view
	cp	b
	jp	nz,op_ebusy		; not the zone's last opened view
	ld	a,c
	ld	(de),a			; the zone's top: the new view
	ld	de,(_kos_view_handler)
	ld	a,(de)
	or	a
	jr	z,replace_old
	set	7,b			; inside a handler (a view id is below 80h)
replace_old:
	ld	a,b
	and	#(KOS_VIEW_MAX - 1) << 3
	VIEW_RECORD_DE			; DE = the replaced view's record
	bit	7,b
	jr	nz,replace_handler
	; Phase 2 REPLACE commit: close old record and preserve its predecessor, then one write.
replace_close:
	ld	a,(de)
	and	#KOS_VIEW_GEN_MASK
	ld	(de),a			; the replaced view is closed
	inc	de
	inc	de
	inc	de
	ld	a,(de)			; the view below it
	inc	hl
	ld	(hl),a			; is below the new one
	dec	hl
	dec	hl
	dec	hl
	ld	a,b
	and	#0x80			; inside a handler:
	rrca				; KOS_VIEW_HANDLER
	or	#KOS_VIEW_OPEN
	or	(hl)
	ld	(hl),a			; the new view is open
	ld	de,#KOS_VIEW_ENTRY
	add	hl,de
	ld	c,(hl)			; C = the first entry
	inc	hl
	ld	a,(hl)			; A = the zone's pages
	inc	hl
	ex	de,hl			; DE = the view's pages
	jp	op_write
; Inside a handler the replaced view must be one the handler opened;
; otherwise it is the zone's top again and nothing has changed.
	; Rollback: restore original top if replacement targets a pre-handler view.
replace_handler:
	ld	a,(de)
	and	#KOS_VIEW_HANDLER
	jr	nz,replace_close
	VIEW_TOP			; HL = the new view's zone byte
	ld	a,b
	and	#0x7F
	ld	(de),a
	jp	op_einval
; The new view's byte is not its live closed generation: EBUSY for an
; open one (a CODE view is always open), EINVAL for the rest.
replace_bad:
	xor	(hl)
	and	#KOS_VIEW_GEN_MASK
	jp	nz,op_einval		; free or another generation
	inc	hl
	ld	a,(_process_running_pid)
	cp	(hl)
	jp	nz,op_einval		; another process's
	jp	op_ebusy

; ----------------------------------------------------------------------
; Routine: _kos_caller_patch
; Purpose:
;   Patch active gate image without disturbing unrelated caller zones.
; Entry:
;   A=first working entry,L=count1..8, stack pages; valid range and open
;   gate, system mapping.
; Exit:
;   Saved image points to gate copy or identical running home image; cached
;   working identity invalid.
; Clobbers:
;   AF, BC, DE, HL; IX/IY and alternate sets untouched.
; Stack:
;   Removes pages stack argument, then uses temporary words on existing gate
;   stack; no SP ownership change.
; Mapping:
;   Fixed body and lists visible in system; hardware entries untouched until
;   gate restore.
; Interrupts:
;   Caller serializes gate; no DI/EI here.
; Implementation walkthrough:
;   1. Consume arguments and copy saved caller image to gate buffer unless
;   already there. 2. Overwrite requested byte run only. 3. Compare all
;   eight bytes with running home image, publish canonical pointer and
;   invalidate cache so return reloads. No bounds validation or recoverable
;   refusal.
; ----------------------------------------------------------------------
_kos_caller_patch::
	; Phase 1: extract pages argument and retain requested span.
	pop	de			; the return address
	pop	bc			; BC = pages
	push	de
	ld	h,l
	ld	l,a
	push	hl			; H = count, L = entry
	push	bc
	; Phase 2: preserve exact unedited caller slots in gate copy before patching.
	ld	hl,(kos_gate_saved_image)
	ld	de,#kos_gate_image
	or	a
	sbc	hl,de
	add	hl,de			; Z: the map is the gate's copy already
	jr	z,patch_copied
	ld	bc,#KOS_DAT_ENTRIES
	ldir
patch_copied:
	pop	de			; DE = pages
	pop	bc			; B = count, C = entry
	ld	a,c
	add	a,#<(kos_gate_image - KOS_DAT_ENTRIES)
	ld	l,a
	adc	a,#>(kos_gate_image - KOS_DAT_ENTRIES)
	sub	l
	ld	h,a			; HL = the entry's byte of the copy
	ex	de,hl
	ld	c,b
	ld	b,#0
	ldir
	; Phase 3: canonicalize full eight-byte identity against running home.
	ld	hl,(_kos_dat_running)
	ld	de,#kos_gate_image
	ld	b,#KOS_DAT_ENTRIES
patch_compare:
	ld	a,(de)
	cp	(hl)
	jr	nz,patch_other
	inc	hl
	inc	de
	djnz	patch_compare
	ld	hl,(_kos_dat_running)
	jr	patch_saved
patch_other:
	ld	hl,#kos_gate_image
	; Phase 4: publish saved image and invalidate cache for later gate reload.
patch_saved:
	ld	(kos_gate_saved_image),hl
	xor	a
	ld	(KOS_DAT_CACHED + 1),a
	ret
