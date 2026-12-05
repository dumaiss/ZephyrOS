; -----------------------------------------------------------------------------
; libgfx V9958 backend port I/O (user/sdk/gfx/src/backends/v9958).
;
; The port layer the C backend uses (v9958_gfx.c: the mode, the display,
; the page switch, the palette): the ports are the
; KVIDEO_OP_DIRECT_INFO record's, mirrored into the bytes below at
; gfx_open, so the OUT forms name the port through C.  The drawing
; itself - the command path, the shapes, text and the upload - is the
; gfx_*.asm modules beside this file.
;
; Call convention (sdcccall(1)):
;   void f(uint8_t value, uint8_t reg)    A = value, L = reg
;   void f(uint8_t value)                 A = value
;   void f(void)
;   void f(uint8_t r 14, uint16_t offset)  A = r 14, DE = offset
;   void f(const uint8_t *src, uint16_t length)  HL = src, DE = length
;
; The register write and the command wait mirror the proven driver
; primitives (drivers/v9958/v9958_io.asm v9958_io_reg /
; v9958_io_wait_command) without the driver's interrupt masking: the
; display init on release leaves the
; frame interrupt off and status register 2 selected, and the mode setup
; re-establishes both, so no interrupt can split a register pair or
; reselect the status register.
; -----------------------------------------------------------------------------

	.module gfx_v9958_io

	.globl _gfx_v9958_io_reg
	.globl _gfx_v9958_io_wait_command
	.globl _gfx_v9958_io_wait_vblank
	.globl _gfx_v9958_io_set_vram
	.globl _gfx_v9958_io_stream_vram
	.globl _gfx_v9958_io_palette_byte
	.globl _gfx_v9958_port_cmd
	.globl _gfx_v9958_port_indirect
	.globl _gfx_v9958_port_data
	.globl _gfx_v9958_port_palette
	.globl _gfx_v9958_r1
	.globl _gfx_pointer_flags
	.globl _gfx_pointer_sat
	.globl _gfx_upload_active
	.globl _gfx_font_transpose6
	.globl _gfx_font_transpose4

GFX_V9958_REG_SELECT    = 0x80
GFX_V9958_REG_R14       = 14
GFX_V9958_STATUS2_CE    = 0x01
GFX_V9958_STATUS2_VR    = 0x40
GFX_V9958_VRAM_ADDR_HI  = 0x40

	.area _DATA

; The ports the record reported (gfx_open loads them).
_gfx_v9958_port_cmd::
	.ds 1
_gfx_v9958_port_indirect::
	.ds 1
_gfx_v9958_port_data::
	.ds 1
_gfx_v9958_port_palette::
	.ds 1

; R#1 as last written: the display bit and, while the pointer is shown,
; SI (16x16 sprites).  The mode set clears it with the register.
_gfx_v9958_r1::
	.ds 1

; The pointer (gfx_pointer.asm, gfx_pointer.c): bit 0 the tables are
; installed in the band, bit 1 the pointer is shown; the SAT entry's Y
; and X as last written.  The mode set clears the flags, so the next
; show installs the tables again.
_gfx_pointer_flags::
	.ds 1
_gfx_pointer_sat::
	.ds 2

; 1 between gfx_upload_begin and gfx_upload_end (gfx_upload.asm): the
; stream keeps its VRAM address across calls, so a pointer move waits.
_gfx_upload_active::
	.ds 1

	.area _CODE

; ---------------------------------------------------------------------------
; void gfx_v9958_io_reg(uint8_t value, uint8_t reg);  A=value, L=reg
;   One register write under native WAIT: value, register | 80h.  The
;   hardware holds the I/O cycle while the engine accepts the byte.
; ---------------------------------------------------------------------------
; Routine: _gfx_v9958_io_reg
; Purpose:
;   A=value,L=register; write value and selector through command port.
; AF/C/H change locally; DE/IX/IY and alternate registers are untouched
; locally.
; Entry:
;   A=value,L=VDP register selector; mirrored command port valid.
; Exit:
;   Value then register|80h emitted; DE, B, IX, IY and alternate registers
; untouched locally.
; Clobbers:
;   AF, C, H. Alternate registers are untouched by this assembly path. IX/IY
; have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET only.
; Interrupts:
;   IFF unchanged; no calls or DI/EI. Caller serializes the two-byte
; register latch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_v9958_io_reg::
	ld	h,a
	ld	a,(_gfx_v9958_port_cmd)
	ld	c,a
	ld	a,h
	out	(c),a
	ld	a,l
	or	#GFX_V9958_REG_SELECT
	out	(c),a
	ret

; ---------------------------------------------------------------------------
; void gfx_v9958_io_wait_command(void);
;   Block until S#2.CE clears: the status read resets the command
;   port's two-byte latch, so every register pair is written after the
;   wait, never across it.  A command that never completes is a
;   hardware fault.
; ---------------------------------------------------------------------------
; Routine: _gfx_v9958_io_wait_command
; Purpose:
;   Poll selected status 2 CE clear and return C=command port. AF/C change;
; no timeout, DI/EI or software queue execution.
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
_gfx_v9958_io_wait_command::
	ld	a,(_gfx_v9958_port_cmd)
	ld	c,a
gfx_v9958_wait_loop:
	in	a,(c)
	and	#GFX_V9958_STATUS2_CE
	jr	nz,gfx_v9958_wait_loop
	ret

; ---------------------------------------------------------------------------
; void gfx_v9958_io_wait_vblank(void);
;   Block until the start of the next vertical retrace: first wait for
;   S#2.VR to clear (leaving any current retrace), then for it to rise.
;   A call inside a retrace therefore waits for the following frame.
; ---------------------------------------------------------------------------
; Routine: _gfx_v9958_io_wait_vblank
; Purpose:
;   Poll selected status 2 VR low then high, C=command port. AF/C change;
; entry within retrace waits for the next frame, with no timeout.
; Entry:
;   Exclusive VDP handle, selected status 2 and mirrored command port.
; Exit:
;   C=command port; return after observed VR low then high.
; Clobbers:
;   AF, C. Alternate registers are untouched by this assembly path. IX/IY
; have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET only.
; Interrupts:
;   IFF unchanged; no calls or DI/EI. Interfering selector/latch access is
; forbidden.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_v9958_io_wait_vblank::
	ld	a,(_gfx_v9958_port_cmd)
	ld	c,a
gfx_v9958_vblank_clear:
	in	a,(c)
	and	#GFX_V9958_STATUS2_VR
	jr	nz,gfx_v9958_vblank_clear
gfx_v9958_vblank_set:
	in	a,(c)
	and	#GFX_V9958_STATUS2_VR
	jr	z,gfx_v9958_vblank_set
	ret

; ---------------------------------------------------------------------------
; void gfx_v9958_io_set_vram(uint8_t r 14, uint16_t offset);  A=r 14, DE=offset
;   Wait for the engine, select R#14 = A16..A14, then the two
;   command-port address bytes; the data port's following writes land at
;   the address and auto-increment.  The caller computes r 14 and offset
;   from the pixel row (gfx_upload.c).
; ---------------------------------------------------------------------------
; Routine: _gfx_v9958_io_set_vram
; Purpose:
;   A=R14 high address,DE=offset. Save high address across engine wait,
; program R14 then low/high write address. Source and active code/stack
; mapping remain stable.
; Entry:
;   A=R14 high address,DE=low 14-bit offset.
; Exit:
;   CPU VRAM write address programmed; DE and alternate registers unchanged.
; Clobbers:
;   AF, C, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   One saved AF word across wait plus nested CALL returns; no SP switch.
; Interrupts:
;   IFF unchanged locally and in called wait/register helpers; caller owns
; latch/address ordering.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_v9958_io_set_vram::
	push	af			; the R#14 value survives the wait
	call	_gfx_v9958_io_wait_command
	pop	af
	ld	l,#GFX_V9958_REG_R14
	call	_gfx_v9958_io_reg
	ld	a,(_gfx_v9958_port_cmd)
	ld	c,a
	ld	a,e
	out	(c),a			; the address's low byte
	ld	a,d
	and	#0x3F
	or	#GFX_V9958_VRAM_ADDR_HI
	out	(c),a			; its high byte, write mode
	ret

; ---------------------------------------------------------------------------
; void gfx_v9958_io_stream_vram(const uint8_t *src, uint16_t length);
;   HL = src, DE = length.  The upload's byte stream: `length` bytes
;   through the data port, the hardware WAIT pacing every OUT.  The
;   256-byte blocks and the remainder's whole 16s run as 16 OUTIs and a
;   JP NZ (B counts the bytes: 16.6 T a byte), the last 0-15 bytes one
;   at a time.
; ---------------------------------------------------------------------------
; Routine: _gfx_v9958_io_stream_vram
; Purpose:
;   HL=readable bytes,DE=length; stream 256-byte blocks,16-byte groups then
; tail bytes under native WAIT. Caller owns the programmed VRAM address.
; AF/BC/DE/HL change; no local DI/EI.
; Entry:
;   HL=readable source,DE=byte length; valid programmed VRAM write address.
; Exit:
;   Requested bytes emitted, source advanced; no error/status channel.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET only; no CALL or local pushes.
; Interrupts:
;   IFF unchanged; no DI/EI. Caller ensures callbacks cannot redirect the
; VRAM address.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_v9958_io_stream_vram::
	ld	a,(_gfx_v9958_port_data)
	ld	c,a
	ld	a,e
	ld	e,d			; E = the 256-byte blocks
	ld	d,a			; D = the remainder
gfx_v9958_vram_next:
	ld	a,e
	or	a
	jr	z,gfx_v9958_vram_rest
	dec	e
	ld	b,#0x00		; a 256-byte block
gfx_v9958_vram_16:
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
	outi
	outi
	outi
	outi
	outi
	jp	nz,gfx_v9958_vram_16
	jr	gfx_v9958_vram_next
gfx_v9958_vram_rest:
	ld	a,d
	and	#0xF0
	jr	z,gfx_v9958_vram_tail
	ld	b,a			; the remainder's whole 16s
	xor	d
	ld	d,a			; D = the last 0-15 bytes
	jr	gfx_v9958_vram_16
gfx_v9958_vram_tail:
	or	d
	ret	z			; done
	ld	b,a
gfx_v9958_vram_byte:
	ld	a,(hl)
	out	(c),a
	inc	hl
	djnz	gfx_v9958_vram_byte
	ret

; ---------------------------------------------------------------------------
; void gfx_v9958_io_palette_byte(uint8_t value);  A=value
;   One palette-port byte; the hardware WAIT paces it, and the palette
;   pointer auto-advances after every pair.
; ---------------------------------------------------------------------------
; Routine: _gfx_v9958_io_palette_byte
; Purpose:
;   A=palette byte; write through mirrored palette port, preserving
; DE/HL/IX/IY locally. AF/C change and palette pair ordering belongs to
; caller.
; Entry:
;   A=palette byte; mirrored palette port/selector valid.
; Exit:
;   One byte emitted; BC high byte,DE,HL,IX,IY and alternate registers
; untouched locally.
; Clobbers:
;   C; AF is restored before OUT and unchanged by it. Alternate registers
; are untouched by this assembly path. IX/IY have no local assignments; any
; C callee follows its compiler ABI.
; Stack:
;   One saved AF word, restored before output; no SP switch.
; Interrupts:
;   IFF unchanged; no calls or DI/EI. Caller serializes palette pairs.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_v9958_io_palette_byte::
	push	af
	ld	a,(_gfx_v9958_port_palette)
	ld	c,a
	pop	af
	out	(c),a
	ret

; ---------------------------------------------------------------------------
; void gfx_font_transpose6(uint8_t page, const uint8_t *src);  A, DE
; void gfx_font_transpose4(uint8_t page, const uint8_t *src);  A, DE
;   Lay a const font (256 glyphs at an 8-byte stride) out row-major for
;   the text loop (gfx_text.asm): row r of glyph c goes to page + r,
;   offset c.  The 6x8's pixels (bits 7..2) are kept as they are (the
;   pattern times 4); the 4x6's (bits 7..4) become the pattern times 2.
; ---------------------------------------------------------------------------
; Routine: _gfx_font_transpose6
; Purpose:
;   A=aligned first destination page,DE=256 glyphs at eight-byte stride.
; Store all eight rows in page-major order, preserving high-six-bit pixels;
; caller owns destination pages and input asset.
; Entry:
;   A=first aligned RAM row page,DE=readable 256-glyph eight-byte-stride
; asset.
; Exit:
;   Font row pages filled; source/destination extent is caller-owned.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET only; no local pushes or CALL.
; Interrupts:
;   IFF unchanged; no calls or DI/EI. Shared RAM font state is nonreentrant.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_font_transpose6::
	ex	de,hl			; HL = the glyphs
	ld	c,a			; C = the first row page
	ld	e,#0
	ld	b,e			; 256 glyphs
gfx_transpose6_glyph:
	ld	d,c
	ld	a,(hl)
	inc	hl
	and	#0xFC
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	and	#0xFC
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	and	#0xFC
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	and	#0xFC
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	and	#0xFC
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	and	#0xFC
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	and	#0xFC
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	and	#0xFC
	ld	(de),a
	inc	d
	inc	e
	djnz	gfx_transpose6_glyph
	ret

; Routine: _gfx_font_transpose4
; Purpose:
;   A=aligned first destination page,DE=256 glyphs at eight-byte stride.
; Store six high-four-bit rows as low-nibble-times-two page bytes, skipping
; two pads; caller owns source/destination extents.
; Entry:
;   A=first aligned RAM row page,DE=readable 256-glyph eight-byte-stride
; asset.
; Exit:
;   Font row pages filled; source/destination extent is caller-owned.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   RET only; no local pushes or CALL.
; Interrupts:
;   IFF unchanged; no calls or DI/EI. Shared RAM font state is nonreentrant.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
_gfx_font_transpose4::
	ex	de,hl
	ld	c,a
	ld	e,#0
	ld	b,e
gfx_transpose4_glyph:
	ld	d,c
	ld	a,(hl)
	inc	hl
	rrca
	rrca
	rrca
	and	#0x1E
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	rrca
	rrca
	rrca
	and	#0x1E
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	rrca
	rrca
	rrca
	and	#0x1E
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	rrca
	rrca
	rrca
	and	#0x1E
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	rrca
	rrca
	rrca
	and	#0x1E
	ld	(de),a
	inc	d
	ld	a,(hl)
	inc	hl
	rrca
	rrca
	rrca
	and	#0x1E
	ld	(de),a
	inc	d
	inc	hl			; the two pad rows
	inc	hl
	inc	e
	djnz	gfx_transpose4_glyph
	ret
