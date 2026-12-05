; -----------------------------------------------------------------------------
; libgfx: text (docs/gfx-sdk.md sections 12 to 14).
;
; int gfx_text(uint16_t x, uint16_t y, const char *text,
;              const struct gfx_text_style *style);
; int gfx_text_n(uint16_t x, uint16_t y, const char *text, uint16_t length,
;                const struct gfx_text_style *style);
;
; Opaque text is scanline-major: one VRAM address per scanline of the
; string, then every glyph's bytes for that scanline through the data
; port.  The RAM fonts are row-major (gfx_font.c, gfx_font4.c): one
; 256-byte page per glyph row, indexed by the character code, holding the
; row's pixels pre-scaled as an index into the colour pair's expansion
; table (6x8: pixels * 4; 4x6: pixels * 2).  The expansion tables sit at
; the start of 256-byte pages too, built for the current colour pair:
;   kind 0, GRAPHIC 6 6x8: 64 entries of 4 bytes (3 used), page A;
;   kind 1, GRAPHIC 6 4x6: 16 entries of 2 bytes, page A;
;   kind 2, GRAPHIC 7 6x8: pixels 0-3 at index * 4 on page A, pixels 4-5
;           at index * 4 on page B (page A + 1);
;   kind 3, GRAPHIC 7 4x6: 16 entries of 4 bytes, page A.
; The inner loop is then the character, the font byte, the table and the
; OUTs, the alternate registers holding the font page (H'), the table
; page (D') and the data port (C').
;
; Transparent text goes to the glyph atlas (gfx_atlas_draw.asm).
; -----------------------------------------------------------------------------

	.module gfx_text

	.globl _gfx_text
	.globl _gfx_text_n
	.globl gfx_text_emit
	.globl gfx_fit
	.globl gfx_e_x
	.globl gfx_e_y
	.globl gfx_e_ptr
	.globl gfx_e_n
	.globl gfx_e_fg
	.globl gfx_e_bg
	.globl gfx_e_font

	.globl gfx_atlas_draw
	.globl gfx_ad_x
	.globl gfx_ad_y
	.globl gfx_ad_ptr
	.globl gfx_ad_len
	.globl gfx_ad_fg

	.globl gfx_wait_ce
	.globl gfx_cmd_block
	.globl gfx_cmd_commit_short
	.globl gfx_ret_zero
	.globl gfx_ret_einval
	.globl gfx_ret_enotsup
	.globl _gfx_flush
	.globl _gfx_draw_ready
	.globl _gfx_draw_mode
	.globl _gfx_draw_width
	.globl _gfx_v9958_port_cmd
	.globl _gfx_v9958_port_data
	.globl _gfx_font6_page
	.globl _gfx_font4_page
	.globl _gfx_pair_page
	.globl _gfx_font4_install

GFX_MODE_G6             = 0
GFX_MODE_YJK            = 2
GFX_MODE_YAE            = 3
GFX_TEXT_TRANSPARENT    = 0x01
GFX_TEXT_CELL           = 0x02
GFX_YAE_A               = 0x08
GFX_CMD_HMMV            = 0xC0

	.area _DATA

t_x:
	.ds 2
t_y:
	.ds 2
t_ptr:
	.ds 2
t_len:
	.ds 2
t_style:
	.ds 2
t_flags:
	.ds 1

; The emit's arguments (the atlas fills them too).
gfx_e_x::
	.ds 2
gfx_e_y::
	.ds 2
gfx_e_ptr::
	.ds 2
gfx_e_n::
	.ds 1
gfx_e_fg::
	.ds 1
gfx_e_bg::
	.ds 1
gfx_e_font::
	.ds 1

e_kind:
	.ds 1
e_col:
	.ds 1
e_rows:
	.ds 1
e_line:
	.ds 2
e_loop:
	.ds 2

; The cell text's partial groups (gfx_text_cell): the left one's first
; column and length, the right one's, the rows, the pass, the line.
c_lcol:
	.ds 1
c_llen:
	.ds 1
c_rcol:
	.ds 1
c_rlen:
	.ds 1
c_rows:
	.ds 1
c_mode:
	.ds 1
c_line:
	.ds 2

; The expansion tables' key: built for this pair and kind.
pk_valid:
	.ds 1
pk_fg:
	.ds 1
pk_bg:
	.ds 1
pk_kind:
	.ds 1

	.area _CODE

; ---------------------------------------------------------------------------
; The entry points.
; ---------------------------------------------------------------------------
; Routine: _gfx_text
; Purpose:
;   Capture x/y/text/style and scan NUL-terminated text before joining
; text_n validation. NULL text becomes length zero; invalid nonterminated
; pointers are caller errors.
; Entry:
;   HL=x,DE=y; stack:text pointer,style pointer.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. Alternate
; BC/DE/HL are scratch through emit; alternate AF is untouched by assembly
; instructions. EXX register-set selection is balanced.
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
_gfx_text::
	ld	(t_x),hl
	ld	(t_y),de
	pop	bc
	pop	hl
	ld	(t_ptr),hl
	pop	de
	ld	(t_style),de
	push	bc
	ld	a,h			; the length: strlen, or 0 without text
	or	l
	jr	z,gfx_text_len
	ld	d,h
	ld	e,l
	xor	a
	ld	b,a
	ld	c,a
	cpir
	scf
	sbc	hl,de			; past the NUL - start - 1
gfx_text_len:
	ld	(t_len),hl
	jr	gfx_text_common

; Routine: _gfx_text_n
; Purpose:
;   Capture explicit bytes/style, validate ready
; mode/style/font/flags/colour and geometry, then dispatch transparent atlas
; or opaque CPU text. Flush before output; return DE=0/skipped count
; orEINVAL/ENOTSUP. Controls are glyph codes and caller bytes remain mapped
; through rendering.
; Entry:
;   HL=x,DE=y; stack:text pointer,length,style pointer.
; Exit:
;   DE/status and state effects follow the Purpose contract; void begin has
; no result.
; Clobbers:
;   AF, BC, DE, HL; text paths also use alternate BC/DE/HL. Alternate
; BC/DE/HL are scratch through emit; alternate AF is untouched by assembly
; instructions. EXX register-set selection is balanced.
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
; 1. Capture explicit compiler arguments before common validation.
; 2. Validate ready mode, style, input and colour/font/flags.
; 3. Validate opaque geometry, flush, and fit whole glyphs.
; 4. Emit opaque bytes; transparent and YAE CELL paths branch to their
; owners.
_gfx_text_n::
	; Phase 1 — Capture explicit compiler arguments before common validation.
	ld	(t_x),hl
	ld	(t_y),de
	pop	bc
	pop	hl
	ld	(t_ptr),hl
	pop	hl
	ld	(t_len),hl
	pop	hl
	ld	(t_style),hl
	push	bc

	; Phase 2 — Validate ready mode, style, input and colour/font/flags.
gfx_text_common:
	ld	a,(_gfx_draw_ready)
	or	a
	jp	z,gfx_ret_einval
	ld	a,(_gfx_draw_mode)
	cp	#GFX_MODE_YJK
	jp	z,gfx_ret_enotsup
	ld	hl,(t_style)
	ld	a,h
	or	l
	jp	z,gfx_ret_einval
	ld	de,(t_ptr)		; no text with a length
	ld	a,d
	or	e
	jr	nz,gfx_text_style
	ld	de,(t_len)
	ld	a,d
	or	e
	jp	nz,gfx_ret_einval
gfx_text_style:
	ld	a,(hl)			; HL = the style: fg, bg, flags, font
	ld	(gfx_e_fg),a
	inc	hl
	ld	a,(hl)
	ld	(gfx_e_bg),a
	inc	hl
	ld	a,(hl)
	ld	(t_flags),a
	inc	hl
	ld	a,(hl)
	cp	#2
	jp	nc,gfx_ret_einval
	ld	(gfx_e_font),a
	ld	a,(t_flags)
	and	#~(GFX_TEXT_TRANSPARENT | GFX_TEXT_CELL)
	jp	nz,gfx_ret_einval
	ld	a,(_gfx_draw_mode)
	cp	#GFX_MODE_YAE
	jr	z,gfx_text_colours_16	; palette indices
	or	a
	jr	nz,gfx_text_colours_ok
gfx_text_colours_16:
	ld	a,(gfx_e_fg)
	ld	c,a
	ld	a,(gfx_e_bg)
	or	c
	and	#0xF0
	jp	nz,gfx_ret_einval
gfx_text_colours_ok:
	ld	a,(t_flags)
	and	#GFX_TEXT_TRANSPARENT
	jr	z,gfx_text_opaque
	ld	hl,(t_x)
	ld	(gfx_ad_x),hl
	ld	hl,(t_y)
	ld	(gfx_ad_y),hl
	ld	hl,(t_ptr)
	ld	(gfx_ad_ptr),hl
	ld	hl,(t_len)
	ld	(gfx_ad_len),hl
	ld	a,(gfx_e_fg)
	ld	(gfx_ad_fg),a
	jp	gfx_atlas_draw

	; Phase 3 — Validate opaque geometry, flush, and fit whole glyphs.
gfx_text_opaque:
	; GRAPHIC 6 streams whole bytes: x is even
	ld	a,(_gfx_draw_mode)
	or	a
	jr	nz,gfx_text_x_ok
	ld	a,(t_x)
	rrca
	jp	c,gfx_ret_einval
gfx_text_x_ok:
	; y <= 512 - height
	ld	a,(gfx_e_font)
	or	a
	ld	de,#512 - 8
	jr	z,gfx_text_y
	ld	de,#512 - 6
gfx_text_y:
	ld	hl,(t_y)
	ex	de,hl
	or	a
	sbc	hl,de
	jp	c,gfx_ret_einval
	; x < width
	ld	hl,(_gfx_draw_width)
	ld	de,(t_x)
	or	a
	sbc	hl,de			; HL = the room
	jp	c,gfx_ret_einval
	jp	z,gfx_ret_einval
	push	hl
	call	_gfx_flush
	pop	hl
	ld	a,(gfx_e_font)
	or	a
	ld	c,#6
	jr	z,gfx_text_fit
	ld	c,#4
gfx_text_fit:
	ld	de,(t_len)
	call	gfx_fit
	ld	(gfx_e_n),a
	ld	hl,(t_x)
	ld	(gfx_e_x),hl
	ld	hl,(t_y)
	ld	(gfx_e_y),hl
	ld	hl,(t_ptr)
	ld	(gfx_e_ptr),hl
	ld	a,(_gfx_draw_mode)
	cp	#GFX_MODE_YAE
	jr	nz,gfx_text_plain
	call	gfx_text_yae
	ld	a,(t_flags)
	and	#GFX_TEXT_CELL
	jp	nz,gfx_text_cell
	; Phase 4 — Emit opaque bytes; transparent and YAE CELL paths branch to their owners.
gfx_text_plain:
	call	gfx_text_emit
	jp	gfx_ret_zero

; ---------------------------------------------------------------------------
; gfx_text_yae: YJK+YAE opaque text.  The emit writes whole bytes, so the
; colours become palette bytes ((index << 4) | A) and the string's cell is
; widened to its outer four-pixel group edges: [x & ~3, x) and [end,
; (end + 3) & ~3) take one HMMV each in the background, so every group the
; string touches holds palette pixels only and no picture pixel is left
; with a stranger's J/K share.  The glyphs do not move.  GFX_TEXT_CELL
; takes the colours only (gfx_text_cell draws the string).
; ---------------------------------------------------------------------------
; Routine: gfx_text_yae
; Purpose:
;   Encode palette colours into whole YAE bytes, optionally pad outer groups
; in background before opaque emit. CELL flag suppresses widening; geometry
; and fitted glyph count are already validated.
; Entry:
;   gfx_e geometry/count/font/colours validated, t_flags controls CELL.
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
; Implementation walkthrough:
; 1. Convert palette colours into YAE bytes before widening.
; 2. Skip group padding for CELL mode.
; 3. Compute fitted text extent before preparing edge pads.
gfx_text_yae:
	; Phase 1 — Convert palette colours into YAE bytes before widening.
	ld	a,(gfx_e_fg)
	add	a,a
	add	a,a
	add	a,a
	add	a,a
	or	#GFX_YAE_A
	ld	(gfx_e_fg),a
	ld	a,(gfx_e_bg)
	add	a,a
	add	a,a
	add	a,a
	add	a,a
	or	#GFX_YAE_A
	ld	(gfx_e_bg),a
	; Phase 2 — Skip group padding for CELL mode.
	ld	a,(t_flags)
	and	#GFX_TEXT_CELL
	ret	nz			; the cell's own pixels only
	; Phase 3 — Compute fitted text extent before preparing edge pads.
	ld	a,(gfx_e_n)
	or	a
	ret	z
	; the pads' common fields: DY, NY (the glyph height), CLR, ARG, HMMV
	ld	hl,(gfx_e_y)
	ld	(gfx_cmd_block+6),hl
	ld	a,(gfx_e_font)
	or	a
	ld	hl,#8
	ld	c,#6
	jr	z,gfx_text_yae_h
	ld	hl,#6
	ld	c,#4
gfx_text_yae_h:
	ld	(gfx_cmd_block+10),hl
	ld	a,(gfx_e_bg)
	ld	(gfx_cmd_block+12),a
	xor	a
	ld	(gfx_cmd_block+13),a
	; end = x + n * the glyph width (at most the mode's width)
	ld	a,(gfx_e_n)
	ld	b,a
	ld	hl,(gfx_e_x)
	ld	d,#0
	ld	e,c
gfx_text_yae_w:
	add	hl,de
	djnz	gfx_text_yae_w
	push	hl
	; the left pad: x & 3 dots from x & ~3
	ld	hl,(gfx_e_x)
	ld	a,l
	and	#3
	jr	z,gfx_text_yae_right
	ld	e,a
	ld	d,#0
	or	a
	sbc	hl,de
	ld	(gfx_cmd_block+4),hl
	ld	(gfx_cmd_block+8),de
	call	gfx_text_yae_pad
gfx_text_yae_right:
	; the right pad: 4 - (end & 3) dots from end
	pop	hl
	ld	a,l
	and	#3
	ret	z
	ld	(gfx_cmd_block+4),hl
	neg
	add	a,#4
	ld	l,a
	ld	h,#0
	ld	(gfx_cmd_block+8),hl
; Routine: gfx_text_yae_pad
; Purpose:
;   Set HMMV for the prebuilt background pad and tail-commit it. The lexical
; span also contains gfx_text_cell, whose separate frame/merge phases are
; documented at that branch entry.
; Entry:
;   Command block contains validated background pad geometry/colour.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Pad entry tail-commits without a local frame. Internal gfx_text_cell
; saves IX, lowers SP by 48 bytes, calls save/emit/merge, adds 48 to SP and
; restores IX before tail return.
; Interrupts:
;   Command submission reached directly or through callees uses DI then
; unconditional EI/RET, so disabled entry IFF is not preserved. Other paths
; have no local DI/EI. Caller serializes VDP selectors/latches and shared
; graphics state.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
; Implementation walkthrough:
; 1. Tail-submit one validated pad; CELL is a separate internal branch
; below.
; 2. Compute partial-group geometry and reserve a 48-byte live stack frame.
; 3. Save IX before lowering SP; all nested calls use the reserved frame
; below the caller.
; 4. Emit between the save and merge passes, then restore SP/IX before
; returning.
gfx_text_yae_pad:
	; Phase 1 — Tail-submit one validated pad; CELL is a separate internal branch below.
	ld	a,#GFX_CMD_HMMV
	ld	(gfx_cmd_block+14),a
	jp	gfx_cmd_commit_short

; ---------------------------------------------------------------------------
	; Phase 2 — Compute partial-group geometry and reserve a 48-byte live stack frame.
; gfx_text_cell: YJK+YAE opaque text, GFX_TEXT_CELL: only the glyph
; cells' own pixels change.  The emit writes whole bytes; a four-pixel
; group the string covers only in part (at most one at each end, up to
; three dots each) keeps its bits 2-0, so its other pixels keep their
; colours: each such byte is read before the emit (into a 48-byte frame
; on the stack) and after it, and written back as the glyph's bits 7-3
; with the saved bits 2-0.
; ---------------------------------------------------------------------------
; Internal branch: gfx_text_cell (owned by gfx_text_yae_pad span).
; Entry: fitted opaque YAE text and CELL flag; no overlapping VDP access.
; Algorithm: find partial four-pixel edge groups, save their bytes, emit
; glyphs, merge saved low share bits, then restore caller SP and IX.
; Stack: saved IX plus 48-byte frame, with nested calls below that frame;
; this local reservation is not a whole-path or interrupt-stack bound.
; Mapping: frame/code/shared scratch stay mapped; no DAT changes.
; Interrupts: no local DI/EI; cell/emit helpers preserve entry IFF.
; Clobbers: AF/BC/DE/HL and alternate BC/DE/HL; IX restored at final return.
gfx_text_cell:
	ld	a,(gfx_e_n)
	or	a
	jp	z,gfx_ret_zero
	ld	b,a
	ld	a,(gfx_e_font)
	or	a
	ld	de,#6
	ld	c,#8
	jr	z,gfx_text_cell_font
	ld	e,#4
	ld	c,#6
gfx_text_cell_font:
	ld	a,c
	ld	(c_rows),a
	ld	hl,(gfx_e_x)
gfx_text_cell_end:
	add	hl,de
	djnz	gfx_text_cell_end
	; the right group: [end & ~3, end); the left: [x, (x + 3) & ~3)
	ld	a,l
	and	#3
	ld	(c_rlen),a
	ld	a,l
	and	#0xFC
	ld	(c_rcol),a
	ld	a,(gfx_e_x)
	ld	(c_lcol),a
	and	#3
	neg
	and	#3
	ld	(c_llen),a
	; Phase 3 — Save IX before lowering SP; all nested calls use the reserved frame below the caller.
	push	ix
	ld	ix,#-48
	add	ix,sp
	ld	sp,ix
	call	gfx_wait_ce
	xor	a			; the pass before the emit: save
	call	gfx_cell_pass
	; Phase 4 — Emit between the save and merge passes, then restore SP/IX before returning.
	call	gfx_text_emit
	ld	a,#1			; the pass after it: merge
	call	gfx_cell_pass
	ld	hl,#48
	add	hl,sp
	ld	sp,hl
	pop	ix
	jp	gfx_ret_zero

; gfx_cell_pass: A = 0 saves the partial groups' bytes at (IX), 1 merges
; them back; every row, the left group then the right.  Keeps IX.
; Routine: gfx_cell_pass
; Purpose:
;   A = 0 saves partial-group VRAM bytes into the 48-byte frame at IX; A = 1
; merges saved low bits after glyph output. Walk each row left then right,
; restoring IX on return. Caller bounds c_rows/group lengths to the frame.
; Entry:
;   A=0 save or 1 merge,IX=48-byte frame base and bounded c_rows/group
; extents.
; Exit:
;   Frame saved/VRAM merged; entry IX restored.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Save IX then nested per-row/per-byte CALL frames on the same stack;
; restore IX before RET.
; Interrupts:
;   IFF unchanged through cell helpers; caller serializes VRAM use.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_cell_pass:
	ld	(c_mode),a
	push	ix
	ld	hl,(gfx_e_y)
	ld	(c_line),hl
	ld	a,(c_rows)
gfx_cell_row:
	push	af
	ld	a,(c_lcol)
	ld	e,a
	ld	a,(c_llen)
	call	gfx_cell_run
	ld	a,(c_rcol)
	ld	e,a
	ld	a,(c_rlen)
	call	gfx_cell_run
	ld	hl,(c_line)
	inc	hl
	ld	(c_line),hl
	pop	af
	dec	a
	jr	nz,gfx_cell_row
	pop	ix
	ret

; gfx_cell_run: A = the dots (0-3) from column E on c_line, one byte each.
; Routine: gfx_cell_run
; Purpose:
;   A is 0..3 byte dots from column E on c_line. Save or merge according to
; c_mode, advance IX once per byte; EX(SP),HL twice supplies VRAM prefetch
; delay using the valid live return frame.
; Entry:
;   A=0..3 dots,E=column,c_line=row,c_mode=save/merge,IX=frame cursor.
; Exit:
;   IX and E advance per byte; saved bytes or merged VRAM output reflect
; c_mode.
; Clobbers:
;   AF, BC, DE, HL, IX. Alternate registers are untouched by this assembly
; path.
; Stack:
;   Saved BC plus temporary AF/HL words; paired EX(SP),HL uses and restores
; the top live word.
; Interrupts:
;   IFF unchanged locally and through address helper; caller owns VRAM/latch
; exclusion.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_cell_run:
	or	a
	ret	z
	ld	b,a
gfx_cell_byte:
	push	bc
	xor	a			; a read address
	call	gfx_cell_addr
	ex	(sp),hl			; the VDP's prefetch: about 4 us
	ex	(sp),hl
	in	b,(c)
	ld	a,(c_mode)
	or	a
	jr	nz,gfx_cell_merge
	ld	0(ix),b
	jr	gfx_cell_next
gfx_cell_merge:
	ld	a,0(ix)
	xor	b
	and	#7
	xor	b			; bits 7-3 drawn, bits 2-0 saved
	push	af
	ld	a,#0x40			; a write address
	call	gfx_cell_addr
	pop	af
	out	(c),a
gfx_cell_next:
	inc	ix
	inc	e
	pop	bc
	djnz	gfx_cell_byte
	ret

; gfx_cell_addr: the VRAM address of column E on c_line, A = 40h to
; write or 0 to read; C = the data port.  Keeps E.
; Routine: gfx_cell_addr
; Purpose:
;   Program read/write VRAM address for column E/c_line, A=0 read or 40h
; write; C returns data port. E is preserved locally and caller owns the
; two-byte command latch.
; Entry:
;   E=column,c_line=row,A=0 read or 40h write.
; Exit:
;   C=data port; E is unchanged.
; Clobbers:
;   AF, C, D, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   One saved HL word across R14 setup; caller frame stays live.
; Interrupts:
;   IFF unchanged; no DI/EI. Caller owns selector/latch ordering.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_cell_addr:
	ld	d,a
	ld	a,(_gfx_v9958_port_cmd)
	ld	c,a
	ld	hl,(c_line)
	ld	a,l
	rlca
	rlca
	and	#3
	bit	0,h
	jr	z,gfx_cell_r14
	or	#4
gfx_cell_r14:
	out	(c),a
	ld	a,#0x8E
	out	(c),a
	out	(c),e
	ld	a,l
	and	#0x3F
	or	d
	out	(c),a
	ld	a,(_gfx_v9958_port_data)
	ld	c,a
	ret

; ---------------------------------------------------------------------------
; gfx_fit: HL = the room in dots (1..512), C = the glyph width (4 or 6),
; DE = the length.  A = min(length, room / width), at most 128.
; ---------------------------------------------------------------------------
; Routine: gfx_fit
; Purpose:
;   HL is 1..512 remaining pixels, C glyph width 4/6, DE requested count.
; Return A=min(requested,room/width), at most 128; no screen state changes.
; Entry:
;   HL=room 1..512,C=glyph width 4/6,DE=requested glyph count.
; Exit:
;   A=min(requested,room/width), at most 128; DE may change in divide path.
; Clobbers:
;   AF, BC, DE, HL. Alternate registers are untouched by this assembly path.
; IX/IY have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Temporary saved values on caller stack; no SP switch.
; Interrupts:
;   IFF unchanged; no command submission.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_fit::
	ld	a,c
	cp	#6
	jr	z,gfx_fit_6
	srl	h
	rr	l
	srl	h
	rr	l			; room / 4
	jr	gfx_fit_min
gfx_fit_6:
	srl	h
	rr	l			; m = room / 2 (<= 256)
	; m / 3 = (m * 171) >> 9, exact for m <= 256 (171 = 128+32+8+2+1)
	push	de
	ld	d,h
	ld	e,l
	add	hl,hl			; 2m
	push	hl
	add	hl,hl
	add	hl,hl			; 8m
	push	hl
	add	hl,hl
	add	hl,hl			; 32m
	push	hl
	add	hl,hl
	add	hl,hl			; 128m
	add	hl,de			; 128m + m
	pop	de
	add	hl,de			; + 32m
	pop	de
	add	hl,de			; + 8m
	pop	de
	add	hl,de			; + 2m
	pop	de
	ld	l,h
	ld	h,#0
	srl	l			; >> 9
gfx_fit_min:
	; HL = the quotient (<= 128); A = min(DE, HL)
	ld	a,d
	or	a
	ld	a,l
	ret	nz			; length >= 256: the quotient
	ld	a,e
	cp	l
	ret	c			; length < quotient
	ld	a,l
	ret

; ---------------------------------------------------------------------------
; gfx_text_emit: the opaque glyphs gfx_e_ptr[0 .. gfx_e_n - 1] at
; (gfx_e_x, gfx_e_y) in gfx_e_fg on gfx_e_bg, font gfx_e_font.  The caller
; validated the geometry; the emit waits for the command engine, so the
; bytes land after every running command.  Clobbers everything but IX.
; ---------------------------------------------------------------------------
; Routine: gfx_text_emit
; Purpose:
;   Render validated opaque glyphs from shared emit state. Install
; font/colour expansion as needed, wait for engine, then stream each row
; through one of four address-taken emit loops. IX is preserved; main and
; alternate BC/DE/HL are scratch.
; Entry:
;   gfx_e_ptr/n/x/y/fg/bg/font describe fitted opaque glyphs and initialized
; workspace.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate BC/DE/HL are scratch through emit; alternate
; AF is untouched by assembly instructions. EXX register-set selection is
; balanced.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   No local DI/EI; preserve entry IFF unless a command-submission path
; below is reached. Caller serializes VDP latches and shared scratch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
; Implementation walkthrough:
; 1. Skip zero glyph count and install the selected RAM font.
; 2. Prepare expansion tables before streaming rows.
; 3. Program each row address and enter the selected computed emit loop.
; 4. Advance the alternate font row page before the next scanline.
gfx_text_emit::
	; Phase 1 — Skip zero glyph count and install the selected RAM font.
	ld	a,(gfx_e_n)
	or	a
	ret	z
	ld	a,(gfx_e_font)
	or	a
	call	nz,_gfx_font4_install	; the 4x6 RAM copy, made at first use
	call	gfx_wait_ce
	ld	a,(_gfx_draw_mode)
	or	a
	jr	z,gfx_emit_kind
	ld	a,#2
gfx_emit_kind:
	ld	hl,#gfx_e_font
	add	a,(hl)
	ld	(e_kind),a
	; Phase 2 — Prepare expansion tables before streaming rows.
	call	gfx_text_pairs
	; the column byte: x / 2 in GRAPHIC 6
	ld	hl,(gfx_e_x)
	ld	a,(_gfx_draw_mode)
	or	a
	jr	nz,gfx_emit_col
	srl	h
	rr	l
gfx_emit_col:
	ld	a,l
	ld	(e_col),a
	ld	hl,(gfx_e_y)
	ld	(e_line),hl
	; the inner loop of the kind
	ld	a,(e_kind)
	add	a,a
	ld	l,a
	ld	h,#0
	ld	de,#gfx_emit_loops
	add	hl,de
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(e_loop),de
	; the rows and the font's first row page
	ld	a,(gfx_e_font)
	or	a
	ld	a,(_gfx_font6_page)
	ld	b,#8
	jr	z,gfx_emit_font
	ld	a,(_gfx_font4_page)
	ld	b,#6
gfx_emit_font:
	ld	c,a
	ld	a,b
	ld	(e_rows),a
	ld	a,c
	exx
	ld	h,a			; H' = the font row page
	ld	a,(_gfx_pair_page)
	ld	d,a			; D' = the expansion page
	ld	a,(_gfx_v9958_port_data)
	ld	c,a			; C' = the data port
	exx
	; Phase 3 — Program each row address and enter the selected computed emit loop.
gfx_emit_row:
	; the scanline's VRAM address: R#14 = line >> 6, then A7-A0 (the
	; column) and A13-A8 (the line's low six bits) with the write bit
	ld	a,(_gfx_v9958_port_cmd)
	ld	c,a
	ld	hl,(e_line)
	ld	a,l
	rlca
	rlca
	and	#3
	bit	0,h
	jr	z,gfx_emit_r14
	or	#4
gfx_emit_r14:
	out	(c),a
	ld	a,#0x8E
	out	(c),a
	ld	a,(e_col)
	out	(c),a
	ld	a,l
	and	#0x3F
	or	#0x40
	out	(c),a
	; the glyphs
	ld	de,(gfx_e_ptr)
	ld	a,(gfx_e_n)
	ld	b,a
	ld	hl,(e_loop)
	call	gfx_jp_hl
	exx
	; Phase 4 — Advance the alternate font row page before the next scanline.
	inc	h			; the next row page
	exx
	ld	hl,(e_line)
	inc	hl
	ld	(e_line),hl
	ld	hl,#e_rows
	dec	(hl)
	jr	nz,gfx_emit_row
	ret

; Routine: gfx_jp_hl
; Purpose:
;   Computed tail entry to the emit loop in HL; it adds no return frame. The
; selected loop RET consumes the CALL to this trampoline.
; Entry:
;   HL=address-taken emit-loop entry with its prepared main/alternate
; registers.
; Exit:
;   Computed JP transfers directly; selected emit RET returns to trampoline
; caller.
; Clobbers:
;   No register or flag changed by JP itself. Alternate registers are
; untouched by this assembly path. IX/IY have no local assignments; any C
; callee follows its compiler ABI.
; Stack:
;   No extra return frame beyond the CALL to this trampoline.
; Interrupts:
;   IFF unchanged by JP; target loop owns its local effects.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_jp_hl:
	jp	(hl)

gfx_emit_loops:
	.dw	gfx_emit_k0
	.dw	gfx_emit_k1
	.dw	gfx_emit_k2
	.dw	gfx_emit_k3

; kind 0, GRAPHIC 6 6x8: three bytes per glyph row.
; Routine: gfx_emit_k0
; Purpose:
;   Emit one G6 6x8 row: main DE points to byte glyph codes and B counts
; glyphs; alternate registers address font/expansion pages and data port.
; Three packed bytes per glyph; return to emit caller with register set
; selection balanced.
; Entry:
;   Main DE=glyph bytes,B=count; alternate HL/font row and DE/pair table,
; C=data port.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate BC/DE/HL are scratch through emit; alternate
; AF is untouched by assembly instructions. EXX register-set selection is
; balanced.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   No local DI/EI; preserve entry IFF unless a command-submission path
; below is reached. Caller serializes VDP latches and shared scratch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_emit_k0:
	ld	a,(de)
	inc	de
	exx
	ld	l,a
	ld	e,(hl)
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	exx
	djnz	gfx_emit_k0
	ret

; kind 1, GRAPHIC 6 4x6: two bytes per glyph row.
; Routine: gfx_emit_k1
; Purpose:
;   Emit one G6 4x6 row using main DE/B and alternate font/pair registers.
; Two packed bytes per glyph; EXX selection is balanced at RET.
; Entry:
;   Main DE=glyph bytes,B=count; alternate row/pair pages and C=data port.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate BC/DE/HL are scratch through emit; alternate
; AF is untouched by assembly instructions. EXX register-set selection is
; balanced.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   No local DI/EI; preserve entry IFF unless a command-submission path
; below is reached. Caller serializes VDP latches and shared scratch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_emit_k1:
	ld	a,(de)
	inc	de
	exx
	ld	l,a
	ld	e,(hl)
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	exx
	djnz	gfx_emit_k1
	ret

; kind 2, GRAPHIC 7 6x8: six bytes per glyph row, four from page A and
; two from page B.
; Routine: gfx_emit_k2
; Purpose:
;   Emit one G7 6x8 row using two expansion pages, four then two bytes per
; glyph. Main DE/B and alternate BC/DE/HL are live scratch; EXX selection is
; balanced at RET.
; Entry:
;   Main DE=glyph bytes,B=count; alternate font/two expansion pages and
; C=data port.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate BC/DE/HL are scratch through emit; alternate
; AF is untouched by assembly instructions. EXX register-set selection is
; balanced.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   No local DI/EI; preserve entry IFF unless a command-submission path
; below is reached. Caller serializes VDP latches and shared scratch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_emit_k2:
	ld	a,(de)
	inc	de
	exx
	ld	l,a
	ld	e,(hl)
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	inc	d
	ld	e,(hl)
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	dec	d
	exx
	djnz	gfx_emit_k2
	ret

; kind 3, GRAPHIC 7 4x6: four bytes per glyph row (the font byte is the
; pixels * 2; the table's entries are four bytes).
; Routine: gfx_emit_k3
; Purpose:
;   Emit one G7 4x6 row, four expanded bytes per glyph. Main DE/B and
; alternate BC/DE/HL are live scratch; EXX selection is balanced at RET.
; Entry:
;   Main DE=glyph bytes,B=count; alternate font/expansion pages and C=data
; port.
; Exit:
;   Shared state/register outputs are specified in Purpose; flags not
; promised there are scratch.
; Clobbers:
;   AF, BC, DE, HL. Alternate BC/DE/HL are scratch through emit; alternate
; AF is untouched by assembly instructions. EXX register-set selection is
; balanced.
; Stack:
;   Caller return frame and temporary pushed words on the same live stack;
; no SP switch.
; Interrupts:
;   No local DI/EI; preserve entry IFF unless a command-submission path
; below is reached. Caller serializes VDP latches and shared scratch.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_emit_k3:
	ld	a,(de)
	inc	de
	exx
	ld	l,a
	ld	a,(hl)
	add	a,a
	ld	e,a
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	inc	e
	ld	a,(de)
	out	(c),a
	exx
	djnz	gfx_emit_k3
	ret

; ---------------------------------------------------------------------------
; gfx_text_pairs: the expansion tables for (gfx_e_fg, gfx_e_bg, e_kind),
; rebuilt only when the key changes.
; ---------------------------------------------------------------------------
; Routine: gfx_text_pairs
; Purpose:
;   Reuse expansion tables only when valid colour/font-kind key matches;
; otherwise publish key and rebuild mode-specific packed-byte tables. Caller
; serializes shared page use and supplies initialized page bases.
; Entry:
;   gfx_e_fg/bg/e_kind key and initialized gfx_pair_page workspace.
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
; Implementation walkthrough:
; 1. Compare cached colour/font-kind key before reusing expansions.
; 2. Publish the replacement key and select its packed representation.
; 3. Build the two-page 6x8 G7 representation after other mode cases.
gfx_text_pairs:
	; Phase 1 — Compare cached colour/font-kind key before reusing expansions.
	ld	a,(pk_valid)
	or	a
	jr	z,gfx_pairs_build
	ld	a,(e_kind)
	ld	hl,#pk_kind
	cp	(hl)
	jr	nz,gfx_pairs_build
	ld	a,(gfx_e_fg)
	ld	hl,#pk_fg
	cp	(hl)
	jr	nz,gfx_pairs_build
	ld	a,(gfx_e_bg)
	ld	hl,#pk_bg
	cp	(hl)
	ret	z
	; Phase 2 — Publish the replacement key and select its packed representation.
gfx_pairs_build:
	ld	a,#1
	ld	(pk_valid),a
	ld	a,(e_kind)
	ld	(pk_kind),a
	ld	a,(gfx_e_fg)
	ld	(pk_fg),a
	ld	a,(gfx_e_bg)
	ld	(pk_bg),a
	ld	a,(e_kind)
	cp	#2
	jr	nc,gfx_pairs_g7_kinds
	; GRAPHIC 6: the four two-pixel bytes (00 bg|bg, 01 bg|fg, 10 fg|bg,
	; 11 fg|fg) at page B's start, so a pattern indexes them with L
	ld	a,(_gfx_pair_page)
	ld	h,a
	inc	h
	ld	l,#0
	ld	a,(gfx_e_bg)
	ld	e,a
	ld	a,(gfx_e_fg)
	ld	d,a
	ld	a,e
	add	a,a
	add	a,a
	add	a,a
	add	a,a
	ld	c,a			; bg << 4
	or	e
	ld	(hl),a
	inc	l
	ld	a,c
	or	d
	ld	(hl),a
	inc	l
	ld	a,d
	add	a,a
	add	a,a
	add	a,a
	add	a,a
	ld	c,a			; fg << 4
	or	e
	ld	(hl),a
	inc	l
	ld	a,c
	or	d
	ld	(hl),a
	; DE = page A, the table; H = page B, L = a pattern
	ld	a,(_gfx_pair_page)
	ld	d,a
	ld	e,#0
	ld	a,(e_kind)
	or	a
	jr	z,gfx_pairs_k0
	; kind 1: 16 entries of two bytes, [p(i >> 2), p(i & 3)]
	ld	c,#0
gfx_pairs_k1_loop:
	ld	a,c
	rrca
	rrca
	and	#3
	ld	l,a
	ld	a,(hl)
	ld	(de),a
	inc	e
	ld	a,c
	and	#3
	ld	l,a
	ld	a,(hl)
	ld	(de),a
	inc	e
	inc	c
	ld	a,c
	cp	#16
	jr	nz,gfx_pairs_k1_loop
	ret
gfx_pairs_k0:
	; kind 0: 64 entries of four bytes, [p(i >> 4), p(i >> 2), p(i), -]
	ld	c,#0
gfx_pairs_k0_loop:
	ld	a,c
	rrca
	rrca
	rrca
	rrca
	and	#3
	ld	l,a
	ld	a,(hl)
	ld	(de),a
	inc	e
	ld	a,c
	rrca
	rrca
	and	#3
	ld	l,a
	ld	a,(hl)
	ld	(de),a
	inc	e
	ld	a,c
	and	#3
	ld	l,a
	ld	a,(hl)
	ld	(de),a
	inc	e
	inc	e
	inc	c
	ld	a,c
	cp	#64
	jr	nz,gfx_pairs_k0_loop
	ret

gfx_pairs_g7_kinds:
	ld	a,(gfx_e_fg)
	ld	d,a			; D = fg
	ld	a,(gfx_e_bg)
	ld	e,a			; E = bg
	ld	a,(_gfx_pair_page)
	ld	h,a
	ld	l,#0
	ld	a,(e_kind)
	cp	#2
	jr	z,gfx_pairs_k2
	; kind 3: 16 entries of four pixel bytes (bits 3..0)
	ld	c,#0
gfx_pairs_k3_loop:
	ld	a,c
	add	a,a
	add	a,a
	add	a,a
	add	a,a			; the index in bits 7..4
	call	gfx_pairs_g7_4
	inc	c
	ld	a,c
	cp	#16
	jr	nz,gfx_pairs_k3_loop
	ret
	; Phase 3 — Build the two-page 6x8 G7 representation after other mode cases.
gfx_pairs_k2:
	; kind 2: 64 entries; pixels 0-3 (bits 5..2) on page A, 4-5 on page B
	ld	c,#0
gfx_pairs_k2_loop:
	ld	a,c
	add	a,a
	add	a,a			; the index in bits 7..2
	call	gfx_pairs_g7_4
	inc	h
	dec	l
	dec	l
	dec	l
	dec	l
	ld	a,c
	rrca
	rrca				; bits 1..0 to 7..6
	call	gfx_pairs_g7_2
	inc	l
	inc	l
	dec	h
	inc	c
	ld	a,c
	cp	#64
	jr	nz,gfx_pairs_k2_loop
	ret

; Four (gfx_pairs_g7_4) or two (gfx_pairs_g7_2) pixel bytes from A's top
; bits at (HL++): D for a set bit, E otherwise.  Keeps BC, DE.
; Routine: gfx_pairs_g7_4
; Purpose:
;   Write four palette bytes selected by A high bits, D foreground/E
; background, by calling then falling through the two-pixel helper. BC/DE
; are preserved locally; HL advances four.
; Entry:
;   A=source high pixel bits,HL=destination,D=foreground,E=background.
; Exit:
;   Two/four bytes filled and HL advanced; BC/DE/IX/IY and alternate
; registers untouched.
; Clobbers:
;   AF, HL. Alternate registers are untouched by this assembly path. IX/IY
; have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Four-byte helper CALLs two-byte helper then falls through its body;
; original return retained.
; Interrupts:
;   IFF unchanged; no DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_pairs_g7_4:
	call	gfx_pairs_g7_2
; Routine: gfx_pairs_g7_2
; Purpose:
;   Write two palette bytes selected by A high bits, D foreground/E
; background. BC/DE are preserved locally; AF/HL change.
; Entry:
;   A=source high pixel bits,HL=destination,D=foreground,E=background.
; Exit:
;   Two/four bytes filled and HL advanced; BC/DE/IX/IY and alternate
; registers untouched.
; Clobbers:
;   AF, HL. Alternate registers are untouched by this assembly path. IX/IY
; have no local assignments; any C callee follows its compiler ABI.
; Stack:
;   Four-byte helper CALLs two-byte helper then falls through its body;
; original return retained.
; Interrupts:
;   IFF unchanged; no DI/EI.
; Mapping:
;   Live code, shared data, arguments and stack remain mapped across every
; direct access; no DAT mapping transition occurs in these assembly bodies.
gfx_pairs_g7_2:
	ld	(hl),e
	add	a,a
	jr	nc,gfx_pairs_g7_bit1
	ld	(hl),d
gfx_pairs_g7_bit1:
	inc	l
	ld	(hl),e
	add	a,a
	jr	nc,gfx_pairs_g7_bit2
	ld	(hl),d
gfx_pairs_g7_bit2:
	inc	l
	ret
