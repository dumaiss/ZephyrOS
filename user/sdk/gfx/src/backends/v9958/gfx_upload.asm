; -----------------------------------------------------------------------------
; libgfx: the streaming pixel upload (docs/gfx-sdk.md section 10).
;
; int gfx_upload_begin(uint16_t x, uint16_t y, uint16_t width,
;                      uint16_t height);
; int gfx_upload_write(const void *data, uint16_t length);
; int gfx_upload_end(void);
;
; gfx_upload_begin names a rectangle; gfx_upload_write streams payload
; bytes through the data port with the position kept across calls, and
; gfx_upload_end closes the transfer (gfx_upload_lz.asm streams a
; decoded LZ block the same way).  The stream follows the mode's
; packing, so the transfer takes exactly bytes(width, height); a chunk
; that would run past the end is refused whole.  One VRAM address is set
; per row (one for the whole transfer when the rectangle spans the full
; width, whose rows are contiguous), each after the command engine
; finishes, so the bytes land after every command.  A pending batch is
; flushed first; the upload does not nest.
; -----------------------------------------------------------------------------

	.module gfx_upload

	.globl _gfx_upload_begin
	.globl _gfx_upload_write
	.globl _gfx_upload_end

	.globl gfx_check_xw
	.globl gfx_check_yh
	.globl gfx_wait_ce
	.globl gfx_ret_zero
	.globl gfx_ret_einval
	.globl _gfx_flush
	.globl _gfx_draw_ready
	.globl _gfx_draw_mode
	.globl _gfx_draw_width
	.globl _gfx_v9958_io_stream_vram
	.globl _gfx_upload_active

GFX_MODE_G6             = 0
GFX_MODE_YJK            = 2
GFX_MODE_YAE            = 3

	.area _DATA

up_full:
	.ds 1			; the rectangle spans the full width
up_addressed:
	.ds 1			; the full-width address is set
up_col:
	.ds 1			; the byte column of the rows' start
up_line:
	.ds 2			; the current row (0..511)
up_row_bytes:
	.ds 2
up_row_left:
	.ds 2
up_remaining:
	.ds 2
up_x:
	.ds 2
up_y:
	.ds 2
up_w:
	.ds 2
up_h:
	.ds 2
up_src:
	.ds 2
up_len:
	.ds 2
up_done:
	.ds 2

	.area _CODE

; ---------------------------------------------------------------------------
; Routine: _gfx_upload_begin
; Purpose:
;   Capture rectangle arguments, validate ready/nonactive/bounds/alignment,
; flush and wait, then publish active state and packed row geometry.
; Remaining byte product wraps 16 bits; caller restricts actual total. DE=0
; orEINVAL; flush status is ignored.
; Entry:
;   HL=x,DE=y; stack:width,height.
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
; 1. Capture compiler arguments and reject unavailable/nested uploads.
; 2. Flush submitted queue and wait before publishing upload ownership.
; 3. Convert pixel geometry into byte rows/full-width addressing.
; 4. Publish the modulo 16-bit remaining count; caller proves
; representability.
_gfx_upload_begin::
	; Phase 1 — Capture compiler arguments and reject unavailable/nested uploads.
	ld	(up_x),hl
	ld	(up_y),de
	pop	bc
	pop	hl
	ld	(up_w),hl
	pop	hl
	ld	(up_h),hl
	push	bc
	ld	a,(_gfx_draw_ready)
	or	a
	jp	z,gfx_ret_einval
	ld	a,(_gfx_upload_active)
	or	a
	jp	nz,gfx_ret_einval
	ld	hl,(up_x)		; a zero size is refused, as the bounds
	ld	de,(up_w)
	call	gfx_check_xw
	or	a
	jp	nz,gfx_ret_einval
	ld	hl,(up_y)
	ld	de,(up_h)
	call	gfx_check_yh
	or	a
	jp	nz,gfx_ret_einval
	ld	a,(up_x)
	ld	c,a
	ld	a,(up_w)
	or	c
	ld	c,a
	ld	a,(_gfx_draw_mode)
	or	a
	jr	nz,up_not_g6
	ld	a,c
	rrca
	jp	c,gfx_ret_einval
	jr	up_start
up_not_g6:
	cp	#GFX_MODE_YJK
	jr	z,up_groups
	cp	#GFX_MODE_YAE
	jr	nz,up_start
up_groups:
	ld	a,c
	and	#3
	jp	nz,gfx_ret_einval
	; Phase 2 — Flush submitted queue and wait before publishing upload ownership.
up_start:
	call	_gfx_flush
	call	gfx_wait_ce
	ld	a,#1
	ld	(_gfx_upload_active),a
	xor	a
	ld	(up_addressed),a
	ld	(up_full),a
	ld	hl,#0
	ld	(up_row_left),hl
	; full width: x == 0 and width == the mode's width
	ld	hl,(up_x)
	ld	a,h
	or	l
	jr	nz,up_geometry
	ld	hl,(up_w)
	ld	de,(_gfx_draw_width)
	or	a
	sbc	hl,de
	jr	nz,up_geometry
	ld	a,#1
	ld	(up_full),a
	; Phase 3 — Convert pixel geometry into byte rows/full-width addressing.
up_geometry:
	ld	hl,(up_y)
	ld	(up_line),hl
	ld	hl,(up_x)
	ld	de,(up_w)
	ld	a,(_gfx_draw_mode)
	or	a
	jr	nz,up_bytes
	srl	h			; GRAPHIC 6: two pixels per byte
	rr	l
	srl	d
	rr	e
up_bytes:
	ld	a,l
	ld	(up_col),a
	ld	(up_row_bytes),de
	; remaining = row_bytes * height, modulo 2^16 (shift and add)
	ld	hl,#0
	ld	bc,(up_h)
up_mul:
	ld	a,b
	or	c
	jr	z,up_mul_done
	srl	b
	rr	c
	jr	nc,up_mul_shift
	add	hl,de
up_mul_shift:
	ex	de,hl
	add	hl,hl
	ex	de,hl
	jr	up_mul
	; Phase 4 — Publish the modulo 16-bit remaining count; caller proves representability.
up_mul_done:
	ld	(up_remaining),hl
	jp	gfx_ret_zero

; up_address: the VRAM address of the current row's start, after the
; command engine.
; Routine: up_address
; Purpose:
;   Wait for CE then program the current upload row start using
; up_line/up_col. The stream owns that VRAM address until row/full transfer
; advancement.
; Entry:
;   up_line/up_col name current row start; mirrored VDP ports valid.
; Exit:
;   R14 and CPU VRAM address programmed, C=command port.
; Clobbers:
;   AF, C, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Engine-wait CALL on the live stack; no SP switch.
; Interrupts:
;   IFF unchanged through wait helper; caller owns the upload address.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
up_address:
	call	gfx_wait_ce		; C = the command port
	ld	hl,(up_line)
	ld	a,l
	rlca
	rlca
	and	#3
	bit	0,h
	jr	z,up_r14
	or	#4
up_r14:
	out	(c),a
	ld	a,#0x8E
	out	(c),a
	ld	a,(up_col)
	out	(c),a
	ld	a,l
	and	#0x3F
	or	#0x40
	out	(c),a
	ret

; ---------------------------------------------------------------------------
; Routine: _gfx_upload_write
; Purpose:
;   HL=source,DE=length. Reject absent state/NULL nonempty/oversized chunk
; before pixel output, then stream full-width bytes or bounded row chunks
; and advance counters. DE returns bytes (signed 16 representation); valid
; input/mapping is caller-owned.
; Entry:
;   HL=source pointer,DE=byte length.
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
; Implementation walkthrough:
; 1. Capture readable source and reject unavailable/oversized chunks before
; pixels.
; 2. Stream a full-width run with one persistent VRAM address.
; 3. For a partial rectangle, readdress each row and bound chunks by row
; remainder.
; 4. Return accumulated bytes after committed row/counter updates.
_gfx_upload_write::
	; Phase 1 — Capture readable source and reject unavailable/oversized chunks before pixels.
	ld	(up_src),hl
	ld	(up_len),de
	ld	a,(_gfx_upload_active)
	or	a
	jp	z,gfx_ret_einval
	ld	a,h
	or	l
	jr	nz,up_write_some
	ld	a,d
	or	e
	jp	nz,gfx_ret_einval
up_write_some:
	; a chunk past the end is refused whole
	ld	hl,(up_remaining)
	or	a
	sbc	hl,de
	jp	c,gfx_ret_einval
	ld	hl,#0
	ld	(up_done),hl
	ld	a,(up_full)
	or	a
	jr	z,up_write_rows
	ld	a,(up_addressed)
	or	a
	jr	nz,up_write_full
	call	up_address
	ld	a,#1
	ld	(up_addressed),a
	; Phase 2 — Stream a full-width run with one persistent VRAM address.
up_write_full:
	ld	hl,(up_src)
	ld	de,(up_len)
	call	_gfx_v9958_io_stream_vram
	ld	hl,(up_remaining)
	ld	de,(up_len)
	or	a
	sbc	hl,de
	ld	(up_remaining),hl
	ld	de,(up_len)
	ret
	; Phase 3 — For a partial rectangle, readdress each row and bound chunks by row remainder.
up_write_rows:
	ld	hl,(up_len)
	ld	a,h
	or	l
	jr	z,up_write_end
	ld	hl,(up_row_left)
	ld	a,h
	or	l
	jr	nz,up_write_chunk
	call	up_address
	ld	hl,(up_row_bytes)
	ld	(up_row_left),hl
up_write_chunk:
	; chunk = min(length, row_left)
	ld	hl,(up_row_left)
	ld	de,(up_len)
	or	a
	sbc	hl,de
	jr	nc,up_chunk_len
	ld	de,(up_row_left)
up_chunk_len:
	push	de
	ld	hl,(up_src)
	call	_gfx_v9958_io_stream_vram
	pop	de
	ld	hl,(up_row_left)
	or	a
	sbc	hl,de
	ld	(up_row_left),hl
	ld	hl,(up_remaining)
	or	a
	sbc	hl,de
	ld	(up_remaining),hl
	ld	hl,(up_src)
	add	hl,de
	ld	(up_src),hl
	ld	hl,(up_done)
	add	hl,de
	ld	(up_done),hl
	ld	hl,(up_len)
	or	a
	sbc	hl,de
	ld	(up_len),hl
	; a finished row moves to the next line
	ld	hl,(up_row_left)
	ld	a,h
	or	l
	jr	nz,up_write_rows
	ld	hl,(up_remaining)
	ld	a,h
	or	l
	jr	z,up_write_rows
	ld	hl,(up_line)
	inc	hl
	ld	(up_line),hl
	jr	up_write_rows
	; Phase 4 — Return accumulated bytes after committed row/counter updates.
up_write_end:
	ld	de,(up_done)
	ret

; ---------------------------------------------------------------------------
; Routine: _gfx_upload_end
; Purpose:
;   Clear upload_active before checking remaining bytes, returning DE=0 when
; exact orEINVAL when incomplete/absent. Previously emitted pixels persist
; on cancellation.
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
_gfx_upload_end::
	ld	a,(_gfx_upload_active)
	or	a
	jp	z,gfx_ret_einval
	xor	a
	ld	(_gfx_upload_active),a
	ld	hl,(up_remaining)
	ld	a,h
	or	l
	jp	nz,gfx_ret_einval	; bytes missing: cancelled
	jp	gfx_ret_zero
