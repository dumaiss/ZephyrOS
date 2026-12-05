; -----------------------------------------------------------------------------
; libgfx: an LZ block upload (docs/gfx-sdk.md section 10), a member of its
; own so that a program that does not call it does not link the decoder.
;
; int gfx_upload_lz(const void *block, void *buffer);
;
; gfx_upload_lz decodes one block of a KIMG LZ payload (tools/kimglz.py)
; into a buffer and streams it as gfx_upload_write streams a chunk.
; -----------------------------------------------------------------------------

	.module gfx_upload_lz

	.globl _gfx_upload_lz

	.globl _gfx_upload_write
	.globl _gfx_upload_active
	.globl gfx_ret_einval

	.area _CODE

; ---------------------------------------------------------------------------
; gfx_upload_lz: HL = the block, DE = the buffer.  The block decodes into
; the buffer, then the decoded bytes stream as one gfx_upload_write (its
; result; outside an upload -KOS_EINVAL before anything is decoded).
; Routine: _gfx_upload_lz
; Purpose:
;   Require active upload, decode trusted HL block into DE buffer, then
; tail-call upload_write with decoded byte extent. Buffer mutation occurs
; before upload length admission; malformed inputs are not validated.
; Entry:
;   HL=trusted block,DE=writable separate decode buffer.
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
_gfx_upload_lz::
	ld	a,(_gfx_upload_active)
	or	a
	jp	z,gfx_ret_einval
	push	de
	call	lz_block
	pop	hl			; HL = the buffer, DE = its end
	ex	de,hl
	or	a
	sbc	hl,de
	ex	de,hl			; DE = the decoded length
	jp	_gfx_upload_write

; lz_block: decode the block at HL into DE; DE ends past the last byte.
; Token: literal count (bits 7-4), match length - 4 (bits 3-0), a nibble
; of 15 continued by bytes (255 continues); the literals; a 16-bit offset
; back into the output (0 ends the block); the match length's bytes.
; Routine: lz_block
; Purpose:
;   Decode token literals and backward matches from HL into DE until zero
; offset; DE ends past output. Caller proves compressed input extent,
; terminated token stream, valid match history and output capacity; no
; malformed-stream refusal exists.
; Entry:
;   HL=trusted terminated compressed input,DE=writable nonoverlapping output
; with valid match history.
; Exit:
;   DE ends past decoded output; no malformed-stream error status exists.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Token/count/source words pushed locally; matched EX(SP),HL uses live
; saved words and recursive token iteration is JP, not recursive CALL.
; Interrupts:
;   IFF unchanged through decoder/lz_more; no DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
lz_block:
	ld	a,(hl)
	inc	hl
	push	af			; the match nibble
	and	#0xF0
	jr	z,lz_offset
	rrca
	rrca
	rrca
	rrca
	ld	c,a
	ld	b,#0
	cp	#15
	call	z,lz_more
	ldir
lz_offset:
	ld	c,(hl)
	inc	hl
	ld	b,(hl)
	inc	hl
	ld	a,b
	or	c
	jr	z,lz_end
	pop	af
	and	#0x0F
	cp	#15
	jr	z,lz_long
	add	a,#4			; carry clear for the subtraction
	push	hl			; the block's next byte
	ld	h,d
	ld	l,e
	sbc	hl,bc			; the match's first byte
	ld	c,a
	ld	b,#0
	ldir				; byte by byte: an overlap repeats
	pop	hl
	jp	lz_block
lz_end:
	pop	af
	ret

; A match of 19 bytes or more: its length continues after the offset.
lz_long:
	push	hl
	ld	h,d
	ld	l,e
	or	a
	sbc	hl,bc
	ex	(sp),hl
	ld	bc,#19
	call	lz_more
	ex	(sp),hl
	ldir
	pop	hl
	jp	lz_block

; BC += the continuation bytes at HL (each 255 continues).
; Routine: lz_more
; Purpose:
;   Add continuation bytes at HL into BC, continuing on 255. Input
; readability, termination and nonoverflow are caller obligations; HL
; advances past consumed bytes.
; Entry:
;   HL=readable continuation bytes,BC=initial count.
; Exit:
;   BC accumulates continuation bytes modulo 16 bits; HL advances. DE
; unchanged.
; Clobbers:
;   AF, BC, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET only.
; Interrupts:
;   IFF unchanged; no calls or DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
lz_more:
	ld	a,(hl)
	inc	hl
	add	a,c
	ld	c,a
	jr	nc,lz_more_carry
	inc	b
lz_more_carry:
	dec	hl
	ld	a,(hl)
	inc	hl
	inc	a
	jr	z,lz_more
	ret
