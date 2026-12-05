; -----------------------------------------------------------------------------
; libgfx: the command path (docs/gfx-sdk.md sections 8, 8.1 and 9).
;
; The rectangle, line and point entry points, the batch and the command
; issue, in assembly from the public entry point to the port.  Each call
; validates its arguments in the order the API documents (a refusal
; queues nothing), builds the V9958's R#32..R#46 block in gfx_cmd_block
; and commits it: outside gfx_begin/gfx_end the block is issued at once
; (wait for CE, select R#17, OUTIs, the last one starting the command);
; inside a batch it is copied into the queue, which holds ready blocks
; (16-byte slots, 32 of them) and flushes itself when full.  The call
; returns with the command still drawing.  A command that reads no
; source (HMMV, LMMV, LINE, PSET) is issued from R#36, eleven bytes; a
; copy (HMMM, LMMM) from R#32, fifteen; the block's byte 15 says which,
; for the queue.
;
; The drawing state the entry points test is owned here: the C side
; (gfx.c, gfx_mode.c) writes it at open, mode set and close.
;
; Call convention (sdcccall(1)): the first two 16-bit arguments in HL and
; DE, the rest on the stack, two 8-bit arguments packed in one word; the
; callee pops its stack arguments; a 16-bit result in DE.  IX is
; preserved.
; -----------------------------------------------------------------------------

	.module gfx_cmd

	.globl _gfx_fill_rect
	.globl _gfx_clear
	.globl _gfx_copy_rect
	.globl _gfx_rect
	.globl _gfx_line
	.globl _gfx_point
	.globl _gfx_begin
	.globl _gfx_end
	.globl _gfx_flush

	.globl _gfx_draw_open
	.globl _gfx_draw_ready
	.globl _gfx_draw_mode
	.globl _gfx_draw_width
	.globl _gfx_batch_depth
	.globl _gfx_batch_count

	; shared with the other drawing modules
	.globl gfx_cmd_block
	.globl gfx_cmd_commit
	.globl gfx_cmd_commit_short
	.globl _gfx_draw_shape
	.globl gfx_line_block
	.globl gfx_line_body
	.globl gfx_point_body
	.globl gfx_take_whco
	.globl gfx_check_xw
	.globl gfx_check_yh
	.globl gfx_shape_op
	.globl gfx_op_nibble
	.globl gfx_ret_zero
	.globl gfx_ret_einval
	.globl gfx_ret_enotsup
	.globl gfx_a_x
	.globl gfx_a_y
	.globl gfx_a_w
	.globl gfx_a_h
	.globl gfx_a_c
	.globl gfx_a_op
	.globl gfx_wait_ce

	.globl _gfx_v9958_port_cmd
	.globl _gfx_v9958_port_indirect

; The modes (enum gfx_mode).
GFX_MODE_G6             = 0
GFX_MODE_YJK            = 2
GFX_MODE_YAE            = 3

; The command codes and ARG bits (V9958 Technical Data Book, the drawing
; commands); the low nibble of LINE/PSET/LMMV is the logical operation
; (IMP 0, EOR 3).
GFX_CMD_HMMV            = 0xC0
GFX_CMD_HMMM            = 0xD0
GFX_CMD_LMMV            = 0x80
GFX_CMD_LINE            = 0x70
GFX_CMD_PSET            = 0x50
GFX_OP_AND              = 0x01
GFX_OP_OR               = 0x02
GFX_OP_EOR              = 0x03

; YJK+YAE: a palette pixel's byte is (index << 4) | A; a masked write
; keeps bits 2-0, the pixel's share of its group's J/K.
GFX_YAE_A               = 0x08
GFX_YAE_KEEP            = 0x07
GFX_ARG_MAJ             = 0x01
GFX_ARG_DIX             = 0x04
GFX_ARG_DIY             = 0x08

; The block's R#32..R#46 offsets.
GFX_BLK_SX              = 0
GFX_BLK_SY              = 2
GFX_BLK_DX              = 4
GFX_BLK_DY              = 6
GFX_BLK_NX              = 8
GFX_BLK_NY              = 10
GFX_BLK_CLR             = 12
GFX_BLK_ARG             = 13
GFX_BLK_CMD             = 14
GFX_BLK_BYTES           = 15

GFX_BATCH_ENTRIES       = 32
GFX_BATCH_DEPTH_MAX     = 8

; R#17's value (the indirect pointer at R#32) and its select byte.
GFX_R17_CMD_BASE        = 32
GFX_R17_SELECT          = 0x91

	.area _DATA

; The drawing state (C writes it: gfx.c, gfx_mode.c).
_gfx_draw_open::
	.ds 1			; 1 while the VIDEO handle is held
_gfx_draw_ready::
	.ds 1			; 1 while open with a mode set
_gfx_draw_mode::
	.ds 1			; enum gfx_mode
_gfx_draw_width::
	.ds 2			; the mode's width in dots
_gfx_draw_shape::
	.ds 1			; 2 G7, 1 G6 (a colour check), 0 neither
_gfx_batch_depth::
	.ds 1
_gfx_batch_count::
	.ds 1

; The arguments of the call in progress.
gfx_a_x::
	.ds 2
gfx_a_y::
	.ds 2
gfx_a_w::
	.ds 2
gfx_a_h::
	.ds 2
gfx_a_c::
	.ds 1			; the colour, then the op (one stack word)
gfx_a_op::
	.ds 1

; The rectangle's corners (gfx_rect's four lines).
gfx_r_x0:
	.ds 2
gfx_r_y0:
	.ds 2
gfx_r_x1:
	.ds 2
gfx_r_y1:
	.ds 2

; The block being built (byte 15: the first register's offset, 0 for
; R#32 or 4 for R#36) and the queue of ready blocks.
gfx_cmd_block::
	.ds 16
gfx_batch_queue:
	.ds 16 * GFX_BATCH_ENTRIES

	.area _CODE

; ---------------------------------------------------------------------------
; The results.
; ---------------------------------------------------------------------------
; Routine: gfx_ret_zero
; Purpose:
;   Return signed DE=0 through the current caller return frame.
; Entry:
;   Tail entry with a valid caller return address.
; Exit:
;   DE is the named zero/negative result; all other registers and flags
; retain entry values.
; Clobbers:
;   DE. Alternate registers are untouched by this assembly path. IX/IY have
; no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET consumes the caller return word; no local pushes.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_ret_zero::
	ld	de,#0
	ret
; Routine: gfx_ret_einval
; Purpose:
;   Return DE=-KOS_EINVAL through the current caller return frame.
; Entry:
;   Tail entry with a valid caller return address.
; Exit:
;   DE is the named zero/negative result; all other registers and flags
; retain entry values.
; Clobbers:
;   DE. Alternate registers are untouched by this assembly path. IX/IY have
; no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET consumes the caller return word; no local pushes.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_ret_einval::
	ld	de,#0xFFFE		; -KOS_EINVAL
	ret
; Routine: gfx_ret_enotsup
; Purpose:
;   Return DE=-KOS_ENOTSUP through the current caller return frame.
; Entry:
;   Tail entry with a valid caller return address.
; Exit:
;   DE is the named zero/negative result; all other registers and flags
; retain entry values.
; Clobbers:
;   DE. Alternate registers are untouched by this assembly path. IX/IY have
; no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET consumes the caller return word; no local pushes.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_ret_enotsup::
	ld	de,#0xFFF9		; -KOS_ENOTSUP
	ret

; ---------------------------------------------------------------------------
; gfx_take_whco: called first by an (a, b, c, d, colour, op) entry point:
; HL and DE are a and b, the stack holds c, d and the colour/op word.
; Stores them in gfx_a_x/y/w/h/c/op and pops the stack arguments.
; ---------------------------------------------------------------------------
; Routine: gfx_take_whco
; Purpose:
;   Capture HL/DE plus stack width/height/colour-op into shared shape
; arguments. Temporarily pop helper and caller returns, consume three
; argument words, then reconstruct both returns. A and IX are untouched
; locally; caller supplies the exact SDCC stack layout.
; Entry:
;   HL/DE are the first two 16-bit arguments; stack holds helper return,
; caller return, width,height,colour/op.
; Exit:
;   Shared gfx_a fields capture all arguments; A/IX/IY and alternate
; registers are untouched.
; Clobbers:
;   BC, DE, HL; flags unchanged. Alternate registers are untouched by this
; assembly path. IX/IY have no local assignments; any C callee follows its
; compiler ABI.
; Stack:
;   Pop helper/caller returns and three argument words, then push
; caller/helper returns for normal RET. No stack is selected.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_take_whco::
	ld	(gfx_a_x),hl
	ld	(gfx_a_y),de
	pop	bc			; the return into the entry point
	pop	de			; the caller's return
	pop	hl
	ld	(gfx_a_w),hl
	pop	hl
	ld	(gfx_a_h),hl
	pop	hl
	ld	(gfx_a_c),hl		; the colour and the op
	push	de
	push	bc
	ret

; ---------------------------------------------------------------------------
; gfx_check_xw: HL = x, DE = width.  A = 0 inside the mode's width, 1 for a
; zero width, 2 outside (x >= width, or width > mode width - x).
; gfx_check_yh: HL = y, DE = height, the same against the 512-line space.
; ---------------------------------------------------------------------------
; Routine: gfx_check_xw
; Purpose:
;   Check HL=x, DE=width against current draw width; return A = 0 valid,1
; zero span,2 outside. Shares the span-check tail with gfx_check_yh; no
; state changes.
; Entry:
;   HL=start, DE=length; draw width or 512-row bound supplies the limit.
; Exit:
;   A=0 valid,1 zero,2 outside; DE is restored on the nonzero common-tail
; path.
; Clobbers:
;   AF, HL. Alternate registers are untouched by this assembly path. IX/IY
; have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Nonzero length pushes DE once, shared span tail pops it; zero length
; returns without a push.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_check_xw::
	ld	a,d
	or	e
	ld	a,#1
	ret	z
	push	de
	ex	de,hl
	ld	hl,(_gfx_draw_width)
	jr	gfx_check_span
; Routine: gfx_check_yh
; Purpose:
;   Check HL=y, DE=height against 512 rows; return A = 0 valid,1 zero span,2
; outside. A pushed DE word is consumed in the common span tail.
; Entry:
;   HL=start, DE=length; draw width or 512-row bound supplies the limit.
; Exit:
;   A=0 valid,1 zero,2 outside; DE is restored on the nonzero common-tail
; path.
; Clobbers:
;   AF, HL. Alternate registers are untouched by this assembly path. IX/IY
; have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Nonzero length pushes DE once, shared span tail pops it; zero length
; returns without a push.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_check_yh::
	ld	a,d
	or	e
	ld	a,#1
	ret	z
	push	de
	ex	de,hl
	ld	hl,#512
gfx_check_span:
	or	a
	sbc	hl,de			; the room left of the start
	pop	de
	jr	c,gfx_check_bad
	jr	z,gfx_check_bad
	or	a
	sbc	hl,de
	jr	c,gfx_check_bad
	xor	a
	ret
gfx_check_bad:
	ld	a,#2
	ret

; ---------------------------------------------------------------------------
; gfx_shape_op: the op and the shape rule, then the open mode and the
; 16-colour colour: an unknown op is -KOS_EINVAL, YJK -KOS_ENOTSUP, no mode
; or a colour above 15 in the 16-colour mode -KOS_EINVAL.  Returns with
; carry clear when the call may go on; with carry set DE holds the result.
; ---------------------------------------------------------------------------
; Routine: gfx_shape_op
; Purpose:
;   Validate shared colour/op/mode/readiness. Carry clear admits the shape;
; carry set returns DE=EINVAL/ENOTSUP. It does not validate coordinates.
; Entry:
;   gfx_a_op/gfx_a_c and draw readiness/mode describe the requested shape.
; Exit:
;   Carry clear admits; carry set has DE=-EINVAL or-ENOTSUP. Other flags are
; scratch.
; Clobbers:
;   AF, DE. Alternate registers are untouched by this assembly path. IX/IY
; have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET on the live caller frame; no local pushes.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_shape_op::
	ld	a,(gfx_a_op)
	cp	#2
	jr	nc,gfx_shape_einval
	ld	a,(_gfx_draw_shape)
	cp	#2
	jr	z,gfx_shape_g7
	dec	a
	jr	z,gfx_shape_g6
	; neither: YJK first, then no mode
	ld	a,(_gfx_draw_mode)
	cp	#GFX_MODE_YJK
	jr	z,gfx_shape_enotsup
	ld	a,(_gfx_draw_ready)
	or	a
	jr	z,gfx_shape_einval
	ld	a,(_gfx_draw_mode)
	or	a
	ret	nz			; carry clear
gfx_shape_g6:
	ld	a,(gfx_a_c)
	and	#0xF0
	ret	z			; carry clear
gfx_shape_einval:
	ld	de,#0xFFFE
	scf
	ret
gfx_shape_g7:
	or	a			; carry clear
	ret
gfx_shape_enotsup:
	ld	de,#0xFFF9
	scf
	ret

; gfx_op_nibble: A = the VDP logical-op nibble of gfx_a_op (IMP 0, EOR 3).
; Routine: gfx_op_nibble
; Purpose:
;   Return A=0 for COPY or 3 for the caller-validated XOR selector in shared
; arguments.
; Entry:
;   gfx_a_op is caller-validated COPY/XOR.
; Exit:
;   A=0 COPY,3 XOR; flags reflect local test.
; Clobbers:
;   AF. Alternate registers are untouched by this assembly path. IX/IY have
; no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET only.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_op_nibble::
	ld	a,(gfx_a_op)
	or	a
	ret	z
	ld	a,#GFX_OP_EOR
	ret

; ---------------------------------------------------------------------------
; The command commit and issue.
; ---------------------------------------------------------------------------

; gfx_wait_ce: wait until S#2.CE clears (status register 2 is selected).
; Leaves C = the command port.  Clobbers A.
; Routine: gfx_wait_ce
; Purpose:
;   Poll selected status 2 CE until clear, returning C=command port. AF/C
; change; no timeout, local DI/EI or software-queue flush.
; Entry:
;   Exclusive VDP handle; status register 2 selected and mirrored command
; port valid.
; Exit:
;   C=command port, A has the final status/test result; no timeout.
; Clobbers:
;   AF, C. Alternate registers are untouched by this assembly path. IX/IY
; have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET only.
; Interrupts:
;   IFF unchanged; no calls or DI/EI. IRQ/callback code must not change
; selector/latches.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_wait_ce::
	ld	a,(_gfx_v9958_port_cmd)
	ld	c,a
gfx_wait_ce_loop:
	in	a,(c)
	rrca
	jr	c,gfx_wait_ce_loop
	ret

; gfx_cmd_commit: issue gfx_cmd_block now from R#32 (fifteen bytes), or
; queue it inside a batch.  gfx_cmd_commit_short: the same from R#36
; (eleven bytes, a command that reads no source).  Clobber A, BC, DE, HL.
;
; In YJK+YAE a logical command below HMMV (PSET, LINE, LMMV) carries a
; palette index in CLR and IMP or EOR in its low nibble; the commit
; turns it into the masked form, which never changes bits 2-0 (the J/K
; shares of the picture pixels the shape leaves):
;   IMP: two commands, AND 07h, then OR (index << 4) | A;
;   EOR: one command, EOR index << 4 (A and the shares untouched).
; CLR and CMD are as the caller built them afterwards.  HMMV and the
; copies pass unchanged: their callers write whole palette bytes.
; Routine: gfx_cmd_commit_short
; Purpose:
;   Commit the source-free block, translating YAE logical COPY/XOR into
; share-preserving operations before raw queue/issue. Shared CLR/CMD are
; restored after translation; failures have no rollback channel.
; Entry:
;   gfx_cmd_block R36..R46 contains a validated source-free command.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_cmd_commit_short::
	ld	a,(_gfx_draw_mode)
	cp	#GFX_MODE_YAE
	jr	z,gfx_commit_yae
; Routine: gfx_commit_short_raw
; Purpose:
;   Mark the block as an eleven-byte source-free record, queue it inside a
; batch or issue it immediately. No validation occurs; caller owns all block
; fields.
; Entry:
;   gfx_cmd_block R36..R46 contains an already encoded command.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_commit_short_raw:
	ld	a,#4
	ld	(gfx_cmd_block+15),a
	ld	a,(_gfx_batch_depth)
	or	a
	jp	nz,gfx_cmd_queue
	ld	hl,#gfx_cmd_block+4
	jr	gfx_issue_short
; Routine: gfx_cmd_commit
; Purpose:
;   Mark the block as a full record and queue or issue it according to batch
; depth. Caller provides validated geometry/command; queued fields are
; copied into owned static storage.
; Entry:
;   gfx_cmd_block R32..R46 contains a validated source/destination command.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_cmd_commit::
	xor	a
	ld	(gfx_cmd_block+15),a
	ld	a,(_gfx_batch_depth)
	or	a
	jp	nz,gfx_cmd_queue
	ld	hl,#gfx_cmd_block
; gfx_issue_full: HL = a block's R#32 byte; gfx_issue_short: HL = its
; R#36 byte.  Wait for the engine, select R#17, stream the bytes; the
; last (R#46) starts the command.
; Routine: gfx_issue_full
; Purpose:
;   HL points at 15 command bytes beginning R32. Wait for CE, select R17, DI
; and stream source registers before the common eleven-byte tail. Final R46
; starts the command; EI/RET always enables maskable interrupts instead of
; restoring entry IFF.
; Entry:
;   HL=R32 start of 15-byte readable command sequence; ports valid,status 2
; selected.
; Exit:
;   Command fields streamed with R46 last; HL advances, C=indirect port.
; Clobbers:
;   AF, BC, HL; DE/IX/IY/alternate registers untouched locally.
; Stack:
;   One engine-wait CALL frame, no local SP switch.
; Interrupts:
;   DI protects command stream; unconditional EI immediately precedes RET.
; Entry IFF is not restored. Selection writes before DI also require caller
; latch exclusion.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
; Implementation walkthrough:
; 1. Wait before selecting the indirect register sequence.
; 2. Mask IRQ during the contiguous command-byte stream; entry IFF is not
; saved.
; 3. Join the eleven-byte tail, which emits CMD last and unconditionally
; EI/RET.
gfx_issue_full:
	; Phase 1 — Wait before selecting the indirect register sequence.
	call	gfx_wait_ce
	ld	a,#GFX_R17_CMD_BASE
	out	(c),a
	ld	a,#GFX_R17_SELECT
	out	(c),a
	; Phase 2 — Mask IRQ during the contiguous command-byte stream; entry IFF is not saved.
	ld	a,(_gfx_v9958_port_indirect)
	ld	c,a
	di
	outi
	outi
	outi
	outi
	; Phase 3 — Join the eleven-byte tail, which emits CMD last and unconditionally EI/RET.
	jr	gfx_issue_11
; Routine: gfx_issue_short
; Purpose:
;   HL points at 11 command bytes beginning R36. Wait for CE, select R17, DI
; and stream through R46, then EI/RET. The source span also contains
; gfx_commit_yae and gfx_cmd_queue branch-entry implementations, each
; separately annotated below.
; Entry:
;   HL=R36 start of 11-byte readable command sequence; ports valid,status 2
; selected.
; Exit:
;   Command fields streamed with R46 last; HL advances, C=indirect port.
; Clobbers:
;   AF, BC, HL; DE/IX/IY/alternate registers untouched locally.
; Stack:
;   One engine-wait CALL frame, no local SP switch.
; Interrupts:
;   DI protects command stream; unconditional EI immediately precedes RET.
; Entry IFF is not restored. Selection writes before DI also require caller
; latch exclusion.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
; Implementation walkthrough:
; 1. Wait before programming R17 to start at R36.
; 2. Mask IRQ while emitting eleven contiguous fields, CMD last.
; 3. Enable IRQ before RET; this is not restoration of entry IFF.
gfx_issue_short:
	; Phase 1 — Wait before programming R17 to start at R36.
	call	gfx_wait_ce
	ld	a,#GFX_R17_CMD_BASE + 4
	out	(c),a
	ld	a,#GFX_R17_SELECT
	out	(c),a
	; Phase 2 — Mask IRQ while emitting eleven contiguous fields, CMD last.
	ld	a,(_gfx_v9958_port_indirect)
	ld	c,a
	di
gfx_issue_11:
	outi
	outi
	outi
	outi
	outi
	outi
	outi
	outi
	outi
	outi
	outi
	; Phase 3 — Enable IRQ before RET; this is not restoration of entry IFF.
	ei
	ret

; Internal branch: gfx_commit_yae (owned by gfx_issue_short span).
; Entry: validated source-free logical block, palette index in CLR.
; Algorithm: save original CLR/CMD; COPY commits AND07h then OR(index<<4)|8;
; XOR commits index bits only. Restore original fields after the commits.
; Stack: two saved words retained across raw commit calls, balanced at RET.
; Clobbers: AF/BC/DE/HL through submission; IX/IY/alternate sets untouched
; by assembly. Submission can DI/EI and does not restore disabled entry IFF.
; Phase A — Save original colour/command before translating shared block.
gfx_commit_yae:
	ld	a,(gfx_cmd_block+GFX_BLK_CMD)
	cp	#GFX_CMD_HMMV
	jr	nc,gfx_commit_short_raw
	ld	hl,(gfx_cmd_block+GFX_BLK_CLR)
	push	hl			; L = the index
	push	af			; A = the command as built
	and	#0x0F
	jr	nz,gfx_commit_yae_eor
	ld	a,#GFX_YAE_KEEP		; AND 07h: the shares stay
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	pop	af
	push	af
	or	#GFX_OP_AND
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	call	gfx_commit_short_raw
	pop	af
	push	af
	or	#GFX_OP_OR		; then OR the index and A
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	ld	a,#GFX_YAE_A
	jr	gfx_commit_yae_last
gfx_commit_yae_eor:
	xor	a			; EOR the index bits only
; Phase B — Submit translated last command before restoring original fields.
gfx_commit_yae_last:
	pop	bc			; B = the command as built
	pop	hl
	push	hl
	push	bc
	ld	c,a
	ld	a,l
	add	a,a
	add	a,a
	add	a,a
	add	a,a
	or	c
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	call	gfx_commit_short_raw
	pop	af
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	pop	hl
	ld	a,l
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	ret

; Internal branch: gfx_cmd_queue (owned by gfx_issue_short span).
; Entry: complete validated 16-byte command record in gfx_cmd_block.
; Algorithm: flush a full queue before selecting its free slot; increment
; count and copy all 16 bytes, including the full/short starting offset.
; The source block must stay stable across the full-queue run.
; Stack: nested batch/issue calls on caller stack; no separate SP region.
; Clobbers: AF/BC/DE/HL; IRQ may be enabled by a full-queue submission.
; Phase A — Make capacity available before publishing the additional count.
gfx_cmd_queue:
	ld	a,(_gfx_batch_count)
	cp	#GFX_BATCH_ENTRIES
	call	z,gfx_batch_run
	ld	a,(_gfx_batch_count)
	ld	l,a
	inc	a
	ld	(_gfx_batch_count),a
	ld	h,#0
	add	hl,hl
	add	hl,hl
	add	hl,hl
	add	hl,hl
	ld	de,#gfx_batch_queue
	add	hl,de
	ex	de,hl
	; Phase B — Copy the complete command record into the selected queue slot.
	ld	hl,#gfx_cmd_block
	ld	bc,#16
	ldir
	ret

; gfx_batch_run: issue every queued block in order, then empty the queue.
; Routine: gfx_batch_run
; Purpose:
;   Issue queued 16-byte records in order, choosing full/short streams from
; their final offset marker. Preserve loop position across issue clobbers,
; then clear count; nesting depth remains unchanged.
; Entry:
;   gfx_batch_count valid queued records; each 16 th byte names start offset
; 0/4.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_batch_run:
	ld	a,(_gfx_batch_count)
	or	a
	ret	z
	ld	b,a
	ld	hl,#gfx_batch_queue
gfx_batch_run_loop:
	push	bc
	push	hl
	ld	de,#15
	add	hl,de
	ld	a,(hl)			; the first register's offset
	pop	hl
	push	hl
	or	a
	jr	z,gfx_batch_run_full
	ld	e,a
	ld	d,#0
	add	hl,de
	call	gfx_issue_short
	jr	gfx_batch_run_next
gfx_batch_run_full:
	call	gfx_issue_full
gfx_batch_run_next:
	pop	hl
	ld	de,#16
	add	hl,de
	pop	bc
	djnz	gfx_batch_run_loop
	xor	a
	ld	(_gfx_batch_count),a
	ret

; ---------------------------------------------------------------------------
; void gfx_begin(void); int gfx_end(void); int gfx_flush(void);
; ---------------------------------------------------------------------------
; Routine: _gfx_begin
; Purpose:
;   Increment batch depth for a live drawing owner, saturating at 255.
; Closed graphics is a no-op; no status is returned.
; Entry:
;   No register argument; initialized process-local graphics state required.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   No local DI/EI; preserve entry IFF unless a command-submission path
; below is reached. Caller serializes VDP latches and shared scratch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_begin::
	ld	a,(_gfx_draw_open)
	or	a
	ret	z
	ld	a,(_gfx_batch_depth)
	cp	#GFX_BATCH_DEPTH_MAX
	ret	nc
	inc	a
	ld	(_gfx_batch_depth),a
	ret

; Routine: _gfx_end
; Purpose:
;   Require live owner/nonzero depth, decrement nesting and run queue only
; at outermost end. DE=0 orEINVAL; calls may enable IRQ through command
; submission.
; Entry:
;   No register argument; initialized process-local graphics state required.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_end::
	ld	a,(_gfx_draw_open)
	or	a
	jp	z,gfx_ret_einval
	ld	a,(_gfx_batch_depth)
	or	a
	jp	z,gfx_ret_einval
	dec	a
	ld	(_gfx_batch_depth),a
	jp	nz,gfx_ret_zero
	call	gfx_batch_run
	jp	gfx_ret_zero

; Routine: _gfx_flush
; Purpose:
;   Require live owner, issue all pending records and return DE=0, orEINVAL
; when closed. Batch depth is retained; polling can block indefinitely.
; Entry:
;   No register argument; initialized process-local graphics state required.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_flush::
	ld	a,(_gfx_draw_open)
	or	a
	jp	z,gfx_ret_einval
	call	gfx_batch_run
	jp	gfx_ret_zero

; ---------------------------------------------------------------------------
; int gfx_fill_rect(uint16_t x, uint16_t y, uint16_t width,
;                   uint16_t height, gfx_color_t color, enum gfx_op op);
;   HMMV when the op is COPY and x and width are byte-aligned, LMMV (the
;   per-dot logical fill) otherwise.
; int gfx_clear(gfx_color_t color);  A = color
; ---------------------------------------------------------------------------
; Routine: _gfx_clear
; Purpose:
;   Set shared arguments to page-zero visible 512/256-by 212 COPY fill and
; enter the rectangle body. A supplies colour; validation and result follow
; fill_rect.
; Entry:
;   A=colour byte; active mode supplies visible geometry.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_clear::
	ld	(gfx_a_c),a
	xor	a
	ld	(gfx_a_op),a
	ld	hl,#0
	ld	(gfx_a_x),hl
	ld	(gfx_a_y),hl
	ld	hl,(_gfx_draw_width)
	ld	(gfx_a_w),hl
	ld	hl,#212
	ld	(gfx_a_h),hl
	jr	gfx_fill_rect_body

; Routine: _gfx_fill_rect
; Purpose:
;   Capture SDCC arguments and validate readiness, nonzero geometry,
; colour/op and mode alignment. Choose HMMV for aligned COPY, LMMV
; otherwise, splitting YAE edges to preserve shared colour bits. DE=0
; orEINVAL/ENOTSUP; pending batch records retain command order.
; Entry:
;   HL=x,DE=y; stack after caller return:width,height,colour byte and op
; byte.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
; Implementation walkthrough:
; 1. Capture compiler arguments before validating shared rectangle state.
; 2. Validate readiness, geometry, mode and operation before any output.
; 3. Split YAE aligned interior and masked edge groups after plain-mode
; selection.
_gfx_fill_rect::
	; Phase 1 — Capture compiler arguments before validating shared rectangle state.
	call	gfx_take_whco
	; Phase 2 — Validate readiness, geometry, mode and operation before any output.
gfx_fill_rect_body:
	ld	a,(_gfx_draw_ready)
	or	a
	jp	z,gfx_ret_einval
	ld	hl,(gfx_a_x)
	ld	de,(gfx_a_w)
	call	gfx_check_xw
	or	a
	jr	z,gfx_fill_rows
	dec	a
	jp	z,gfx_ret_zero
	jp	gfx_ret_einval
gfx_fill_rows:
	ld	hl,(gfx_a_y)
	ld	de,(gfx_a_h)
	call	gfx_check_yh
	or	a
	jr	z,gfx_fill_op
	dec	a
	jp	z,gfx_ret_zero
	jp	gfx_ret_einval
gfx_fill_op:
	ld	a,(gfx_a_op)
	cp	#2
	jp	nc,gfx_ret_einval
	ld	b,a			; B = the op
	ld	a,(_gfx_draw_mode)
	cp	#GFX_MODE_YAE
	jp	z,gfx_fill_yae
	cp	#GFX_MODE_YJK
	jr	nz,gfx_fill_not_yjk
	; YJK: only an aligned COPY keeps the four-pixel J/K runs
	ld	a,b
	or	a
	jp	nz,gfx_ret_enotsup
	ld	a,(gfx_a_x)
	ld	c,a
	ld	a,(gfx_a_w)
	or	c
	and	#3
	jp	nz,gfx_ret_einval
	jr	gfx_fill_build
gfx_fill_not_yjk:
	or	a
	jr	nz,gfx_fill_build
	ld	a,(gfx_a_c)
	and	#0xF0
	jp	nz,gfx_ret_einval
gfx_fill_build:
	call	gfx_fill_block
	ld	a,b
	or	a
	jr	nz,gfx_fill_lmmv	; XOR is per dot
	ld	a,(_gfx_draw_mode)
	or	a
	jr	nz,gfx_fill_hmmv_byte
	ld	a,(gfx_a_x)
	ld	c,a
	ld	a,(gfx_a_w)
	or	c
	rrca
	jr	c,gfx_fill_lmmv		; an odd G6 edge is per dot
	ld	a,(gfx_a_c)		; G6: the pixel in both nibbles
	ld	c,a
	add	a,a
	add	a,a
	add	a,a
	add	a,a
	or	c
	jr	gfx_fill_hmmv
gfx_fill_hmmv_byte:
	ld	a,(gfx_a_c)
gfx_fill_hmmv:
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	ld	a,#GFX_CMD_HMMV
	jr	gfx_fill_commit
gfx_fill_lmmv:
	ld	a,(gfx_a_c)
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	call	gfx_op_nibble
	or	#GFX_CMD_LMMV
gfx_fill_commit:
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	call	gfx_cmd_commit_short
	jp	gfx_ret_zero

	; Phase 3 — Split YAE aligned interior and masked edge groups after plain-mode selection.
; gfx_fill_yae: the YJK+YAE fill, B = the op.  XOR is one LMMV (the
; commit makes it EOR index << 4).  COPY splits at the four-pixel groups:
; [a, b) with a = (x + 3) & ~3 and b = (x + w) & ~3 is whole groups, one
; HMMV of (index << 4) | A; the edges [x, a) and [b, x + w) are partial
; groups, masked LMMVs (the commit's AND/OR pair).  A rectangle inside
; one group is one masked LMMV.
gfx_fill_yae:
	ld	a,(gfx_a_c)
	and	#0xF0
	jp	nz,gfx_ret_einval
	call	gfx_fill_block
	ld	a,b
	or	a
	jp	nz,gfx_fill_lmmv
	ld	hl,(gfx_a_x)
	ld	de,(gfx_a_w)
	add	hl,de
	ld	(gfx_r_x1),hl		; the end
	ld	a,l
	and	#0xFC
	ld	l,a
	ld	(gfx_r_y1),hl		; b
	ld	hl,(gfx_a_x)
	inc	hl
	inc	hl
	inc	hl
	ld	a,l
	and	#0xFC
	ld	l,a
	ld	(gfx_r_x0),hl		; a
	ld	de,(gfx_r_y1)
	or	a
	sbc	hl,de
	jp	nc,gfx_fill_lmmv	; a >= b: no whole group
	ld	hl,(gfx_r_x0)
	ld	(gfx_cmd_block+GFX_BLK_DX),hl
	ex	de,hl
	ld	hl,(gfx_r_y1)
	or	a
	sbc	hl,de
	ld	(gfx_cmd_block+GFX_BLK_NX),hl
	ld	a,(gfx_a_c)
	add	a,a
	add	a,a
	add	a,a
	add	a,a
	or	#GFX_YAE_A
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	ld	a,#GFX_CMD_HMMV
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	call	gfx_cmd_commit_short
	ld	hl,(gfx_r_x0)		; the left edge [x, a)
	ld	de,(gfx_a_x)
	or	a
	sbc	hl,de
	call	nz,gfx_fill_yae_edge
	ld	hl,(gfx_r_x1)		; the right edge [b, end)
	ld	de,(gfx_r_y1)
	or	a
	sbc	hl,de
	call	nz,gfx_fill_yae_edge
	jp	gfx_ret_zero

; gfx_fill_yae_edge: HL = the width, DE = the first dot: one masked LMMV
; on the block's DY/NY.
; Routine: gfx_fill_yae_edge
; Purpose:
;   Build a logical fill of HL dots starting at DE using the current DY/NY
; and shared palette colour, then tail-commit through masked YAE conversion.
; Entry:
;   HL=width,DE=first dot; block DY/NY and shared colour ready.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_fill_yae_edge:
	ld	(gfx_cmd_block+GFX_BLK_NX),hl
	ld	(gfx_cmd_block+GFX_BLK_DX),de
	ld	a,(gfx_a_c)
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	ld	a,#GFX_CMD_LMMV
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	jp	gfx_cmd_commit_short

; gfx_fill_block: DX/DY/NX/NY from gfx_a_x/y/w/h, ARG zero (a fill reads
; no source: SX/SY are not issued).  Keeps BC.
; Routine: gfx_fill_block
; Purpose:
;   Copy shared rectangle coordinates into DX/DY/NX/NY and clear ARG. BC is
; unchanged locally; the caller supplies colour and command separately.
; Entry:
;   gfx_a_x/y/w/h are validated rectangle fields.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   No local DI/EI; preserve entry IFF unless a command-submission path
; below is reached. Caller serializes VDP latches and shared scratch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_fill_block:
	ld	hl,(gfx_a_x)
	ld	(gfx_cmd_block+GFX_BLK_DX),hl
	ld	hl,(gfx_a_y)
	ld	(gfx_cmd_block+GFX_BLK_DY),hl
	ld	hl,(gfx_a_w)
	ld	(gfx_cmd_block+GFX_BLK_NX),hl
	ld	hl,(gfx_a_h)
	ld	(gfx_cmd_block+GFX_BLK_NY),hl
	xor	a
	ld	(gfx_cmd_block+GFX_BLK_ARG),a
	ret

; ---------------------------------------------------------------------------
; int gfx_copy_rect(uint16_t src_x, uint16_t src_y, uint16_t dst_x,
;                   uint16_t dst_y, uint16_t width, uint16_t height);
;   One HMMM; when the source sits left of (or above) the destination the
;   overlapping rows (columns) copy from the far edge: DIX (DIY) and both
;   rectangles' far edges.
; ---------------------------------------------------------------------------
; Routine: _gfx_copy_rect
; Purpose:
;   Capture source/destination dimensions, validate complete bounds and
; byte/group alignment, then choose horizontal/vertical far edges for
; overlap-safe HMMM and commit. DE=0 orEINVAL; zero size is a no-op after
; applicable checks.
; Entry:
;   HL=src_x,DE=src_y; stack:dst_x,dst_y,width,height.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
; Implementation walkthrough:
; 1. Capture both rectangles and consume compiler stack arguments.
; 2. Validate complete source/destination bounds before choosing direction.
; 3. Store directed horizontal endpoints before resolving vertical overlap.
; 4. Complete direction/command fields and submit the validated copy.
_gfx_copy_rect::
	; Phase 1 — Capture both rectangles and consume compiler stack arguments.
	ld	(gfx_r_x0),hl		; src_x
	ld	(gfx_r_y0),de		; src_y
	pop	bc
	pop	hl
	ld	(gfx_r_x1),hl		; dst_x
	pop	hl
	ld	(gfx_r_y1),hl		; dst_y
	pop	hl
	ld	(gfx_a_w),hl
	pop	hl
	ld	(gfx_a_h),hl
	push	bc
	ld	a,(_gfx_draw_ready)
	or	a
	jp	z,gfx_ret_einval
	ld	hl,(gfx_r_x0)
	ld	de,(gfx_a_w)
	; Phase 2 — Validate complete source/destination bounds before choosing direction.
	call	gfx_check_xw
	or	a
	jr	z,gfx_copy_rows
	dec	a
	jp	z,gfx_ret_zero
	jp	gfx_ret_einval
gfx_copy_rows:
	ld	hl,(gfx_r_y0)
	ld	de,(gfx_a_h)
	call	gfx_check_yh
	or	a
	jr	z,gfx_copy_dst
	dec	a
	jp	z,gfx_ret_zero
	jp	gfx_ret_einval
gfx_copy_dst:
	ld	hl,(gfx_r_x1)
	ld	de,(gfx_a_w)
	call	gfx_check_xw
	or	a
	jp	nz,gfx_ret_einval
	ld	hl,(gfx_r_y1)
	ld	de,(gfx_a_h)
	call	gfx_check_yh
	or	a
	jp	nz,gfx_ret_einval
	ld	a,(gfx_r_x0)
	ld	c,a
	ld	a,(gfx_r_x1)
	or	c
	ld	c,a
	ld	a,(gfx_a_w)
	or	c
	ld	c,a			; C = src_x | dst_x | width (low byte)
	ld	a,(_gfx_draw_mode)
	or	a
	jr	nz,gfx_copy_not_g6
	ld	a,c
	rrca
	jp	c,gfx_ret_einval
	jr	gfx_copy_build
gfx_copy_not_g6:
	cp	#GFX_MODE_YJK
	jr	z,gfx_copy_groups
	cp	#GFX_MODE_YAE
	jr	nz,gfx_copy_build
gfx_copy_groups:
	ld	a,c
	and	#3
	jp	nz,gfx_ret_einval
gfx_copy_build:
	ld	b,#0			; B = ARG
	; X: forward, or the far edges with DIX
	ld	hl,(gfx_r_x0)
	ld	de,(gfx_r_x1)
	or	a
	sbc	hl,de
	jr	nc,gfx_copy_x_fwd
	ld	b,#GFX_ARG_DIX
	ld	de,(gfx_a_w)
	dec	de
	ld	hl,(gfx_r_x0)
	add	hl,de
	ld	(gfx_cmd_block+GFX_BLK_SX),hl
	ld	hl,(gfx_r_x1)
	add	hl,de
	ld	(gfx_cmd_block+GFX_BLK_DX),hl
	jr	gfx_copy_y
	; Phase 3 — Store directed horizontal endpoints before resolving vertical overlap.
gfx_copy_x_fwd:
	ld	hl,(gfx_r_x0)
	ld	(gfx_cmd_block+GFX_BLK_SX),hl
	ld	hl,(gfx_r_x1)
	ld	(gfx_cmd_block+GFX_BLK_DX),hl
gfx_copy_y:
	ld	hl,(gfx_r_y0)
	ld	de,(gfx_r_y1)
	or	a
	sbc	hl,de
	jr	nc,gfx_copy_y_fwd
	ld	a,b
	or	#GFX_ARG_DIY
	ld	b,a
	ld	de,(gfx_a_h)
	dec	de
	ld	hl,(gfx_r_y0)
	add	hl,de
	ld	(gfx_cmd_block+GFX_BLK_SY),hl
	ld	hl,(gfx_r_y1)
	add	hl,de
	ld	(gfx_cmd_block+GFX_BLK_DY),hl
	jr	gfx_copy_rest
	; Phase 4 — Complete direction/command fields and submit the validated copy.
gfx_copy_y_fwd:
	ld	hl,(gfx_r_y0)
	ld	(gfx_cmd_block+GFX_BLK_SY),hl
	ld	hl,(gfx_r_y1)
	ld	(gfx_cmd_block+GFX_BLK_DY),hl
gfx_copy_rest:
	ld	hl,(gfx_a_w)
	ld	(gfx_cmd_block+GFX_BLK_NX),hl
	ld	hl,(gfx_a_h)
	ld	(gfx_cmd_block+GFX_BLK_NY),hl
	xor	a
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	ld	a,b
	ld	(gfx_cmd_block+GFX_BLK_ARG),a
	ld	a,#GFX_CMD_HMMM
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	call	gfx_cmd_commit
	jp	gfx_ret_zero

; ---------------------------------------------------------------------------
; int gfx_line(uint16_t x 0, uint16_t y 0, uint16_t x 1, uint16_t y 1,
;              gfx_color_t color, enum gfx_op op);
;   One LINE from (x 0, y 0) to (x 1, y 1) inclusive.
; ---------------------------------------------------------------------------
; Routine: _gfx_line
; Purpose:
;   Capture SDCC endpoint/colour/op arguments, then enter gfx_line_body with
; shared shape state.
; Entry:
;   HL=x 0,DE=y 0; stack:x 1,y 1,colour/op.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_line::
	call	gfx_take_whco		; x 0, y 0, x 1 (w), y 1 (h)
; Routine: gfx_line_body
; Purpose:
;   Validate shared line mode/op and both endpoints before building and
; committing the LINE command. Carry/DE refusal follows shape checks; valid
; output returns DE=0.
; Entry:
;   gfx_a_x/y/w/h name validated-or-to-be-checked endpoints and colour/op.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_line_body::
	call	gfx_shape_op
	ret	c
	ld	de,(_gfx_draw_width)
	ld	hl,(gfx_a_x)
	or	a
	sbc	hl,de
	jp	nc,gfx_ret_einval
	ld	hl,(gfx_a_w)
	or	a
	sbc	hl,de
	jp	nc,gfx_ret_einval
	ld	de,#512
	ld	hl,(gfx_a_y)
	or	a
	sbc	hl,de
	jp	nc,gfx_ret_einval
	ld	hl,(gfx_a_h)
	or	a
	sbc	hl,de
	jp	nc,gfx_ret_einval
	call	gfx_line_block
	call	gfx_cmd_commit_short
	jp	gfx_ret_zero

; gfx_line_block: the LINE block from gfx_a_x/y (the start), gfx_a_w/h
; (the end), gfx_a_c and gfx_a_op: DX/DY the start, Maj/Min the unsigned
; deltas with the longer on the major axis, ARG's MAJ/DIX/DIY from the
; delta signs (V9958 Technical Data Book, the LINE command: R#36-39 DX/DY,
; R#40-43 Maj/Min, R#44 CLR, R#45 ARG).
; Routine: gfx_line_block
; Purpose:
;   Build LINE major/minor lengths, octant/direction bits and colour/op from
; validated shared endpoints. This changes command scratch only; caller
; commits it.
; Entry:
;   Shared endpoints/colour/op have passed line-body checks.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   No local DI/EI; preserve entry IFF unless a command-submission path
; below is reached. Caller serializes VDP latches and shared scratch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_line_block::
	ld	c,#0			; C = ARG
	ld	hl,(gfx_a_w)
	ld	de,(gfx_a_x)
	or	a
	sbc	hl,de			; x 1 - x 0
	jr	nc,gfx_line_dx
	ex	de,hl
	ld	hl,#0
	or	a
	sbc	hl,de
	ld	c,#GFX_ARG_DIX
gfx_line_dx:
	push	hl			; |dx|
	ld	hl,(gfx_a_h)
	ld	de,(gfx_a_y)
	or	a
	sbc	hl,de			; y 1 - y 0
	jr	nc,gfx_line_dy
	ex	de,hl
	ld	hl,#0
	or	a
	sbc	hl,de
	set	3,c			; DIY
gfx_line_dy:
	pop	de			; DE = |dx|, HL = |dy|
	push	hl
	or	a
	sbc	hl,de			; |dy| - |dx|
	pop	hl
	jr	c,gfx_line_xmaj
	jr	z,gfx_line_xmaj
	set	0,c			; MAJ: Y is the long side
	ld	(gfx_cmd_block+GFX_BLK_NX),hl
	ld	(gfx_cmd_block+GFX_BLK_NY),de
	jr	gfx_line_rest
gfx_line_xmaj:
	ld	(gfx_cmd_block+GFX_BLK_NX),de
	ld	(gfx_cmd_block+GFX_BLK_NY),hl
gfx_line_rest:
	ld	a,c
	ld	(gfx_cmd_block+GFX_BLK_ARG),a
	ld	hl,(gfx_a_x)
	ld	(gfx_cmd_block+GFX_BLK_DX),hl
	ld	hl,(gfx_a_y)
	ld	(gfx_cmd_block+GFX_BLK_DY),hl
	ld	a,(gfx_a_c)
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	call	gfx_op_nibble
	or	#GFX_CMD_LINE
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	ret

; ---------------------------------------------------------------------------
; int gfx_point(uint16_t x, uint16_t y, gfx_color_t color, enum gfx_op op);
;   One PSET.
; ---------------------------------------------------------------------------
; Routine: _gfx_point
; Purpose:
;   Capture register/stack point arguments into shared shape state before
; entering gfx_point_body. Consumes compiler stack arguments and retains the
; caller return.
; Entry:
;   HL=x,DE=y; stack:colour/op.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_point::
	ld	(gfx_a_x),hl
	ld	(gfx_a_y),de
	pop	bc
	pop	hl
	ld	(gfx_a_c),hl
	push	bc
; Routine: gfx_point_body
; Purpose:
;   Validate mode/op and coordinate bounds, build PSET and commit. YAE
; translation preserves low shared bits; DE=0 orEINVAL/ENOTSUP.
; Entry:
;   gfx_a_x/y/c/op name point and requested logical operation.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_point_body::
	call	gfx_shape_op
	ret	c
	ld	de,(_gfx_draw_width)
	ld	hl,(gfx_a_x)
	or	a
	sbc	hl,de
	jp	nc,gfx_ret_einval
	ld	de,#512
	ld	hl,(gfx_a_y)
	or	a
	sbc	hl,de
	jp	nc,gfx_ret_einval
	ld	hl,(gfx_a_x)
	ld	(gfx_cmd_block+GFX_BLK_DX),hl
	ld	hl,(gfx_a_y)
	ld	(gfx_cmd_block+GFX_BLK_DY),hl
	ld	(gfx_cmd_block+GFX_BLK_NX),hl
	ld	(gfx_cmd_block+GFX_BLK_NY),hl
	xor	a
	ld	(gfx_cmd_block+GFX_BLK_ARG),a
	ld	a,(gfx_a_c)
	ld	(gfx_cmd_block+GFX_BLK_CLR),a
	call	gfx_op_nibble
	or	#GFX_CMD_PSET
	ld	(gfx_cmd_block+GFX_BLK_CMD),a
	call	gfx_cmd_commit_short
	jp	gfx_ret_zero

; ---------------------------------------------------------------------------
; int gfx_rect(uint16_t x, uint16_t y, uint16_t width, uint16_t height,
;              gfx_color_t color, enum gfx_op op);
;   Four LINE commands: the top and bottom edges, then the right and left
;   sides from bottom to top.
; ---------------------------------------------------------------------------
; Routine: _gfx_rect
; Purpose:
;   Capture rectangle arguments, validate full bounds and choose
; point/line/edge paths without repeated XOR corners. Shared command state
; is reused for each edge; DE=0 orEINVAL/ENOTSUP.
; Entry:
;   HL=x,DE=y; stack after caller return:width,height,colour byte and op
; byte.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. IX/IY have no
; local assignments; any C callee follows its compiler ABI.
; Stack:
;   Compiler stack arguments are consumed according to the entry layout;
; caller return is retained. Temporary saves/calls stay on the caller stack,
; except the separately documented CELL48-byte frame.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_rect::
	call	gfx_take_whco
	call	gfx_shape_op
	ret	c
	ld	hl,(gfx_a_x)
	ld	de,(gfx_a_w)
	call	gfx_check_xw
	or	a
	jr	z,gfx_rect_rows
	dec	a
	jp	z,gfx_ret_zero
	jp	gfx_ret_einval
gfx_rect_rows:
	ld	hl,(gfx_a_y)
	ld	de,(gfx_a_h)
	call	gfx_check_yh
	or	a
	jr	z,gfx_rect_draw
	dec	a
	jp	z,gfx_ret_zero
	jp	gfx_ret_einval
gfx_rect_draw:
	ld	hl,(gfx_a_x)
	ld	(gfx_r_x0),hl
	ld	de,(gfx_a_w)
	add	hl,de
	dec	hl
	ld	(gfx_r_x1),hl
	ld	hl,(gfx_a_y)
	ld	(gfx_r_y0),hl
	ld	de,(gfx_a_h)
	add	hl,de
	dec	hl
	ld	(gfx_r_y1),hl
	; (x 0, y 0) - (x 1, y 0)
	ld	hl,(gfx_r_x0)
	ld	(gfx_a_x),hl
	ld	hl,(gfx_r_y0)
	ld	(gfx_a_y),hl
	ld	hl,(gfx_r_x1)
	ld	(gfx_a_w),hl
	ld	hl,(gfx_r_y0)
	ld	(gfx_a_h),hl
	call	gfx_rect_edge
	; (x 1, y 0) - (x 1, y 1)
	ld	hl,(gfx_r_x1)
	ld	(gfx_a_x),hl
	ld	hl,(gfx_r_y0)
	ld	(gfx_a_y),hl
	ld	hl,(gfx_r_x1)
	ld	(gfx_a_w),hl
	ld	hl,(gfx_r_y1)
	ld	(gfx_a_h),hl
	call	gfx_rect_edge
	; (x 1, y 1) - (x 0, y 1)
	ld	hl,(gfx_r_x1)
	ld	(gfx_a_x),hl
	ld	hl,(gfx_r_y1)
	ld	(gfx_a_y),hl
	ld	hl,(gfx_r_x0)
	ld	(gfx_a_w),hl
	ld	hl,(gfx_r_y1)
	ld	(gfx_a_h),hl
	call	gfx_rect_edge
	; (x 0, y 1) - (x 0, y 0)
	ld	hl,(gfx_r_x0)
	ld	(gfx_a_x),hl
	ld	hl,(gfx_r_y1)
	ld	(gfx_a_y),hl
	ld	hl,(gfx_r_x0)
	ld	(gfx_a_w),hl
	ld	hl,(gfx_r_y0)
	ld	(gfx_a_h),hl
	call	gfx_rect_edge
	jp	gfx_ret_zero

; Routine: gfx_rect_edge
; Purpose:
;   Build and commit one already validated outline edge; callers arrange
; nonoverlapping corners and shared line arguments.
; Entry:
;   Shared endpoints for one validated, nonoverlapping outline edge.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_rect_edge:
	call	gfx_line_block
	jp	gfx_cmd_commit_short
