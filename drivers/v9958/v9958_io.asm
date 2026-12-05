; -----------------------------------------------------------------------------
; V9958 video port I/O and streaming primitives (drivers/v9958, MOD module).
;
; Every A0h-A4h access for the VIDEO class lives here; v9958.c owns the
; sequencing, register values, palette table, atlas conversion and the
; class operation validation.  The timing-critical pieces are in this
; file so the proven behavior does not depend on compiler output:
;
;   - the bounded bootstrap delay (software pacing while R#25.WTE=0);
;   - the paced register write (value, delay, register|80h, delay);
;   - the native-WAIT register write (value, register|80h);
;   - the CE completion wait and the frame interrupt's acknowledge;
;   - the four port streams (control/data/palette/indirect) used for
;     operations, VRAM addressing bytes, atlas rows and command blocks;
;   - the renderer's hot path: the print run's glyph copies and the
;     printable-byte fast path in front of the C parser.
;
; Call convention (sdcccall(0), the default of this project's SDCC):
;   void   f(uint8_t value)              A = value
;   void   f(uint8_t value, uint8_t reg) A = value, L = reg
;   void   f(struct v9958_block *b)      HL = block
;   uint8_t f(void)                      A = L = result
;
; struct v9958_block layout (driver-private):
;   src    0..1  const uint8_t *source
;   length 2..3  uint16_t byte count (1..65535)
; The streams deliberately accept any 16-bit length: the historical
; 16-byte non-block ceiling belongs to the old Virtual Drip transport
; contract, not to this directly attached chip.
; -----------------------------------------------------------------------------

	.module v9958_io
	.include "hardware.inc"

	.globl _v9958_io_bootstrap_delay
	.globl _v9958_io_reg_paced
	.globl _v9958_io_reg
	.globl _v9958_io_wait_command
	.globl _v9958_io_latch_write
	.globl _v9958_io_stream_ctrl
	.globl _v9958_io_stream_data
	.globl _v9958_io_stream_palette
	.globl _v9958_io_stream_indirect
	.globl _v9958_char_putc
	.globl _v9958_char_write
	.globl _v9958_render_transaction
	.globl _v9958_char_putc_worker
	.globl _v9958_char_write_worker
	.globl _v9958_driver_render_worker
	.globl _v9958_render_finish_worker
	.globl _v9958_out_flush
	.globl _v9958_status0
	.globl _v9958_io_select_status0
	.globl _v9958_io_vblank_ack
	.globl _v9958_term_write
	.globl _v9958_term_feed
	.globl _v9958_state
	.globl _v9958_sprites_restore
	.globl _v9958_run_ptr
	.globl _v9958_span_open, _v9958_span_close
	.globl _v9958_font_pages, _v9958_expand

; struct v9958_state offsets and the renderer constants (pinned by the
; _Static_asserts in v9958_driver.h).
V9958_ST_ORIGIN    = 1
V9958_ST_TERM      = 2
V9958_ST_ESC       = 3
V9958_ST_COL       = 9
V9958_ST_ROW       = 10
V9958_ST_CURSOR    = 11
V9958_ST_ATTR      = 12
V9958_ST_RUN_COUNT = 17
V9958_ST_RUN_COL   = 18
V9958_ST_RUN_ROW   = 19
V9958_ST_EXCLUSIVE = 20
V9958_ST_POINTER   = 28
V9958_RUN_SIZE     = 64
V9958_LAST_COLUMN  = 84
V9958_CELL_LINES   = 8

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _v9958_io_bootstrap_delay
;
; Purpose:
;   Register-only bounded bootstrap pacing.
; Entry:
;   Current mapped driver CALL frame.
; Exit:
;   Delay loop completes; all main/alternate registers and flags
;   preserved.
; Clobbers:
;   None; BC saved/restored, DJNZ does not alter flags.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes state and hardware ownership.
;
;
; Algorithm details:
;   void v9958_io_bootstrap_delay(void);
;     Bounded software pacing for accesses made while R#25.WTE=0, exactly
;     the proven count: the loop is register-only, preserves every caller
;     register, and never relies on incidental instruction timing.
;
; ----------------------------------------------------------------------
_v9958_io_bootstrap_delay::
	push	bc
	ld	b,#KOS_V9958_BOOT_DELAY_COUNT
v9958_delay_loop:
	djnz	v9958_delay_loop
	pop	bc
	ret

; ----------------------------------------------------------------------
; Routine: _v9958_io_reg_paced
;
; Purpose:
;   Write bootstrap register pair with software spacing.
; Entry:
;   A=value,L=register; porch bypassed/WTE0, caller serializes latch and
;   IRQ status reads.
; Exit:
;   Value then register|80h output with pacing; no acknowledgment.
; Clobbers:
;   AF; L/main pairs otherwise retained, alternate sets untouched.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI, caller protects pair if asynchronous status reads
;   possible.
;
;
; Algorithm details:
;   void v9958_io_reg_paced(uint8_t value, uint8_t reg);  A=value, L=reg
;     Bootstrap register write: value, paced, register | 80h, paced.  Only
;     valid while the porch is bypassed and WTE=0.
;
; ----------------------------------------------------------------------
_v9958_io_reg_paced::
	out	(KOS_V9958_CMD_PORT),a
	call	_v9958_io_bootstrap_delay
	ld	a,l
	or	#KOS_V9958_REG_SELECT
	out	(KOS_V9958_CMD_PORT),a
	jp	_v9958_io_bootstrap_delay

; ---------------------------------------------------------------------------
; The vertical-blank event (v9958_proto.c).  While a program holds the
; VDP with the frame interrupt subscribed, status register 0 is selected
; (`v9958_status0` = 1): the interrupt is released by reading it, and it is
; the status a TMS9918-style program reads.  Reading status also resets the
; command port's two-byte latch, so while the flag is set this driver's
; register writes are masked, and its command-engine polls select status
; register 2 around the poll (`v9958_poll_s2`), which the acknowledge
; honours.
; ---------------------------------------------------------------------------
	.area _DRIVER_IO
_v9958_status0::
	.ds	1
v9958_poll_s2:
	.ds	1

	.area _CODE

; ----------------------------------------------------------------------
; Routine: v9958_irq_off
; Purpose:
;   Capture IFF2 and mask IRQs for VDP latch/status sequence.
; Entry:
;   Mapped driver stack/code, no arguments.
; Exit:
;   A1 enabled sample,0 disabled sample; IRQs masked.
; Preserves:
;   BC, DE, HL, IX, IY; alternate sets untouched.
; Clobbers:
;   A and flags.
; Stack:
;   Normal CALL/RET, no switch.
; Mapping:
;   No DAT changes.
; Interrupts:
;   Up to three LD A,I samples before DI; caller restores via
;   v9958_irq_on.
;
; Implementation walkthrough:
;   1. Sample IFF2 retries before masking; flags carry sample.
;   2. Return enabled token only for observed enabled branch, with IRQs
;   masked.
; ----------------------------------------------------------------------
	; Phase 1 — Sample IFF2 retries before masking; flags carry sample.
v9958_irq_off:
	ld	a,i
	jp	pe,v9958_irq_was_on
	ld	a,i
	jp	pe,v9958_irq_was_on
	ld	a,i
	jp	pe,v9958_irq_was_on
	di
	xor	a
	ret
	; Phase 2 — Return enabled token only for observed enabled branch, with
	; IRQs masked.
v9958_irq_was_on:
	di
	ld	a,#1
	ret

; ----------------------------------------------------------------------
; Routine: v9958_irq_on
; Purpose:
;   Restore previously captured IRQ-enable token after a masked region.
; Entry:
;   A=token and IRQs already masked by matching save helper.
; Exit:
;   Token 0 returns with caller-established DI; nonzero enables with
;   EI/RET. No value result.
; Preserves:
;   A and main pairs; alternate registers untouched.
; Clobbers:
;   Flags from OR A.
; Stack:
;   Normal CALL/RET or tail-return, no switch.
; Mapping:
;   No DAT operation.
; Interrupts:
;   Zero does not execute DI; entry precondition supplies masked state. EI
;   delay covers RET on nonzero branch.
;
; Implementation walkthrough:
;   1. Test caller token before selecting unchanged/masked/enabled return.
;   2. Complete return with EI delay where selected; token restoration
;   owns no DAT state.
; ----------------------------------------------------------------------
	; Phase 1 — Test caller token before selecting unchanged/masked/enabled
	; return.
v9958_irq_on:
	or	a
	; Phase 2 — Complete return with EI delay where selected; token
	; restoration owns no DAT state.
	ret	z
	ei
	ret

; ----------------------------------------------------------------------
; Routine: v9958_select_status
;
; Purpose:
;   Write VDP R15 selector as two-byte pair.
; Entry:
;   A=status index; caller serializes/masks when atomic pair required.
; Exit:
;   R15 updated, A=R15-select byte, no value status.
; Clobbers:
;   A; other main/alternate registers and flags retained locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller owns latch atomicity.
;
;
; Algorithm details:
;   R#15 = A, as one two-byte pair (the caller masks while it matters).
;
; ----------------------------------------------------------------------
v9958_select_status:
	out	(KOS_V9958_CMD_PORT),a
	ld	a,#(KOS_V9958_REG_R15 | KOS_V9958_REG_SELECT)
	out	(KOS_V9958_CMD_PORT),a
	ret

; ----------------------------------------------------------------------
; Routine: _v9958_io_select_status0
;
; Purpose:
;   Select VDP status 0 and publish acknowledgment mode.
; Entry:
;   Serialized VDP ownership, valid driver stack/state.
; Exit:
;   Hardware status selector 0 and status 0 flag 1; no result.
; Clobbers:
;   AF; main pairs and alternate sets untouched locally.
; Stack:
;   Current mapped stack, one saved AF plus helper frames; no switch.
; Mapping:
;   No DAT write, driver state remains visible.
; Interrupts:
;   Capture entry IFF/DI before two-byte selector write; publish flag
;   before restoring token.
;
; Implementation walkthrough:
;   1. Capture/mask before selector and state publication.
;   2. Restore entry IFF only after selector 0 flag is valid.
; ----------------------------------------------------------------------
_v9958_io_select_status0::
	; Phase 1 — Capture/mask before selector and state publication.
	call	v9958_irq_off
	push	af
	xor	a
	call	v9958_select_status
	ld	a,#1
	ld	(_v9958_status0),a
	; Phase 2 — Restore entry IFF only after selector 0 flag is valid.
	pop	af
	jp	v9958_irq_on

; ----------------------------------------------------------------------
; Routine: _v9958_io_vblank_ack
;
; Purpose:
;   Acknowledge VDP frame flag while preserving foreground selector.
; Entry:
;   IRQ context/masked, status 0 mode and poll flag initialized.
; Exit:
;   Frame flag cleared; when foreground polls 2 temporarily select 0 then
;   restore 2. No return value.
; Clobbers:
;   A/flags; all other main/alternate registers untouched locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; entry is masked IRQ context. Retain executive mask
;   throughout selector acknowledgment and return.
;
;
; Algorithm details:
;   void v9958_io_vblank_ack(void);
;     The frame interrupt's acknowledge (interrupt context, masked): read
;     status register 0, which clears the frame flag and releases /INT.  A
;     command-engine poll may have status register 2 selected: then status
;     register 0 is selected for the read and 2 again after it.
;
;
; Implementation walkthrough:
;   1. Inspect foreground poll state under IRQ mask.
;   2. Temporarily select0 to acknowledge, restore2 so foreground CE poll remains valid.
; ----------------------------------------------------------------------
_v9958_io_vblank_ack::
	; Phase 1 — Inspect foreground poll state under IRQ mask.
	ld	a,(v9958_poll_s2)
	or	a
	jr	nz,v9958_ack_in_poll
	in	a,(KOS_V9958_CMD_PORT)
	ret
	; Phase 2 — Temporarily select 0 to acknowledge, restore 2 so foreground
	; CE
	; poll remains valid.
v9958_ack_in_poll:
	xor	a
	call	v9958_select_status
	in	a,(KOS_V9958_CMD_PORT)
	ld	a,#KOS_V9958_R15_STATUS2
	jp	v9958_select_status

; ----------------------------------------------------------------------
; Routine: _v9958_io_reg
;
; Purpose:
;   Write a native-WAIT VDP register pair.
; Entry:
;   A=value,L=register, WTE1/porch enabled and serialized VDP latch.
; Exit:
;   Two command-port writes; no hardware acknowledgment or result.
; Clobbers:
;   AF,H,E; BC,D,IX,IY untouched locally, L retained.
; Stack:
;   Current driver/renderer stack; helper CALLs but no switch.
; Mapping:
;   Domain code/state remain visible, no DAT write.
; Interrupts:
;   status 0 clear uses unmasked pair; status 0 set captures IFF/DI through
;   pair then restores token. Caller prevents other direct port writers.
;
; Implementation walkthrough:
;   1. Preserve value before choosing ordinary or status0-protected pair.
;   2. Capture IFF/DI before paired latch write, restore only after second byte.
; ----------------------------------------------------------------------
_v9958_io_reg::
	; Phase 1 — Preserve value before choosing ordinary or status 0-protected
	; pair.
	ld	h,a
	ld	a,(_v9958_status0)
	or	a
	jr	nz,v9958_reg_masked
	ld	a,h
	out	(KOS_V9958_CMD_PORT),a
	ld	a,l
	or	#KOS_V9958_REG_SELECT
	out	(KOS_V9958_CMD_PORT),a
	ret
	; Phase 2 — Capture IFF/DI before paired latch write, restore only after
	; second byte.
v9958_reg_masked:
	call	v9958_irq_off
	ld	e,a
	ld	a,h
	out	(KOS_V9958_CMD_PORT),a
	ld	a,l
	or	#KOS_V9958_REG_SELECT
	out	(KOS_V9958_CMD_PORT),a
	ld	a,e
	jp	v9958_irq_on

; ----------------------------------------------------------------------
; Routine: _v9958_io_wait_command
;
; Purpose:
;   Wait for VDP command-engine CE clear.
; Entry:
;   Foreground, serialized VDP access and status selector tracking; never
;   ISR.
; Exit:
;   CE clear, original status 0 mode retained. No timeout or failure
;   result; faulty hardware can block.
; Clobbers:
;   AF; main pairs/alternate sets untouched locally.
; Stack:
;   Current driver/renderer stack, saved AF and helper CALLs; no switch.
; Mapping:
;   No DAT write; state/code remain mapped.
; Interrupts:
;   Ordinary status 2 polls do not mask. In status 0 mode capture IFF/DI to
;   select 2 and publish poll flag, restore while polling, then capture/DI
;   again to clear flag/select 0 before restoring. IRQ acknowledgment
;   honors poll flag.
;
; Implementation walkthrough:
;   1. Choose ordinary status 2 polling or coordinated status 0 handoff.
;   2. Under captured DI select 2/publish poll flag, then restore for wait.
;   3. After CE clears, capture/DI again and restore status 0/flag before IFF.
; ----------------------------------------------------------------------
_v9958_io_wait_command::
	; Phase 1 — Choose ordinary status 2 polling or coordinated status 0
	; handoff.
	ld	a,(_v9958_status0)
	or	a
	jr	nz,v9958_wait_cmd_s0
v9958_wait_cmd_loop:
	in	a,(KOS_V9958_CMD_PORT)
	and	#KOS_V9958_STATUS2_CE
	jr	nz,v9958_wait_cmd_loop
	ret
	; Status register 0 is the frame interrupt's: select 2 for the poll,
	; tell the acknowledge, and select 0 again after it.
	; Phase 2 — Under captured DI select 2/publish poll flag, then restore for
	; wait.
v9958_wait_cmd_s0:
	call	v9958_irq_off
	push	af
	ld	a,#KOS_V9958_R15_STATUS2
	call	v9958_select_status
	ld	a,#1
	ld	(v9958_poll_s2),a
	pop	af
	call	v9958_irq_on
	; Phase 3 — After CE clears, capture/DI again and restore status 0/flag
	; before IFF.
v9958_wait_cmd_s2:
	in	a,(KOS_V9958_CMD_PORT)
	and	#KOS_V9958_STATUS2_CE
	jr	nz,v9958_wait_cmd_s2
	call	v9958_irq_off
	push	af
	xor	a
	ld	(v9958_poll_s2),a
	call	v9958_select_status
	pop	af
	jp	v9958_irq_on

; ----------------------------------------------------------------------
; Routine: _v9958_io_latch_write
;
; Purpose:
;   Output configuration latch shadow value.
; Entry:
;   A=value prepared by C shadow owner preserving interrupt-route bit.
; Exit:
;   One latch write, no result.
; Clobbers:
;   No register/flag changes locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes state and hardware ownership.
;
;
; Algorithm details:
;   void v9958_io_latch_write(uint8_t value);  A=value
;     LunchCrema configuration latch.  The C caller owns the shadow and
;     preserves D0 (interrupt route) on every write; this primitive only
;     emits the byte.
;
; ----------------------------------------------------------------------
_v9958_io_latch_write::
	out	(KOS_V9958_CONFIG_PORT),a
	ret

; ---------------------------------------------------------------------------
; Streaming primitives.  Each one loads {src, length} from the block in
; HL, then writes every byte to its port.  A zero length is accepted by
; the primitive (no bytes); the C class dispatcher validates non-zero
; length before any I/O.
; ---------------------------------------------------------------------------

; ----------------------------------------------------------------------
; Routine: v9958_load_block
;
; Purpose:
;   Load borrowed stream descriptor.
; Entry:
;   HL points to readable {src:u16,length:u16}; no bounds validation.
; Exit:
;   HL=src,BC=length,Z when length 0.
; Clobbers:
;   AF,BC,DE,HL; IX/IY/alternate sets untouched locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes state and hardware ownership.
;
;
; Algorithm details:
;   Load the block in HL; return HL=src, BC=length, Z set when length==0.
;
; ----------------------------------------------------------------------
v9958_load_block:
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	inc	hl
	ld	c,(hl)
	inc	hl
	ld	b,(hl)
	ex	de,hl
	ld	a,b
	or	c
	ret

; ----------------------------------------------------------------------
; Routine: _v9958_io_stream_ctrl
;
; Purpose:
;   Stream complete block to VDP command/control port.
; Entry:
;   HL=readable block with borrowed readable src and 16-bit length; caller
;   owns VDP setup/serialization.
; Exit:
;   Zero length no output, otherwise every byte output in order; no
;   timeout/error result.
; Clobbers:
;   AF,BC,DE,HL; IX/IY/alternate sets untouched locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller prevents asynchronous latch/status interference
;   where required.
;
;
; Algorithm details:
;   void v9958_io_stream_ctrl(struct v9958_block *block);
;
; ----------------------------------------------------------------------
_v9958_io_stream_ctrl::
	call	v9958_load_block
	ret	z
v9958_ctrl_loop:
	ld	a,(hl)
	out	(KOS_V9958_CMD_PORT),a
	inc	hl
	dec	bc
	ld	a,b
	or	c
	jr	nz,v9958_ctrl_loop
	ret

; ----------------------------------------------------------------------
; Routine: _v9958_io_stream_data
;
; Purpose:
;   Stream complete block to VDP VRAM data port.
; Entry:
;   HL=readable block with borrowed readable src and 16-bit length; caller
;   owns VDP setup/serialization.
; Exit:
;   Zero length no output, otherwise every byte output in order; no
;   timeout/error result.
; Clobbers:
;   AF,BC,DE,HL; IX/IY/alternate sets untouched locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller prevents asynchronous latch/status interference
;   where required.
;
;
; Algorithm details:
;   void v9958_io_stream_data(struct v9958_block *block);
;
; ----------------------------------------------------------------------
_v9958_io_stream_data::
	call	v9958_load_block
	ret	z
v9958_data_loop:
	ld	a,(hl)
	out	(KOS_V9958_DATA_PORT),a
	inc	hl
	dec	bc
	ld	a,b
	or	c
	jr	nz,v9958_data_loop
	ret

; ----------------------------------------------------------------------
; Routine: _v9958_io_stream_palette
;
; Purpose:
;   Stream complete block to VDP palette port.
; Entry:
;   HL=readable block with borrowed readable src and 16-bit length; caller
;   owns VDP setup/serialization.
; Exit:
;   Zero length no output, otherwise every byte output in order; no
;   timeout/error result.
; Clobbers:
;   AF,BC,DE,HL; IX/IY/alternate sets untouched locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller prevents asynchronous latch/status interference
;   where required.
;
;
; Algorithm details:
;   void v9958_io_stream_palette(struct v9958_block *block);
;
; ----------------------------------------------------------------------
_v9958_io_stream_palette::
	call	v9958_load_block
	ret	z
v9958_palette_loop:
	ld	a,(hl)
	out	(KOS_V9958_PALETTE_PORT),a
	inc	hl
	dec	bc
	ld	a,b
	or	c
	jr	nz,v9958_palette_loop
	ret

; ----------------------------------------------------------------------
; Routine: _v9958_io_stream_indirect
;
; Purpose:
;   Stream complete block to VDP indirect port.
; Entry:
;   HL=readable block with borrowed readable src and 16-bit length; caller
;   owns VDP setup/serialization.
; Exit:
;   Zero length no output, otherwise every byte output in order; no
;   timeout/error result.
; Clobbers:
;   AF,BC,DE,HL; IX/IY/alternate sets untouched locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller prevents asynchronous latch/status interference
;   where required.
;
;
; Algorithm details:
;   void v9958_io_stream_indirect(struct v9958_block *block);
;
; ----------------------------------------------------------------------
_v9958_io_stream_indirect::
	call	v9958_load_block
	ret	z
v9958_indirect_loop:
	ld	a,(hl)
	out	(KOS_V9958_INDIRECT_PORT),a
	inc	hl
	dec	bc
	ld	a,b
	or	c
	jr	nz,v9958_indirect_loop
	ret

; ===========================================================================
; Renderer hot path
; ===========================================================================

; Sprite evaluation consumes VRAM cycles that the command engine can use.
; Console entry wrappers bracket the entire terminal operation with these
; helpers, so glyph copies, fills and scrolling all run with SPD set -
; unless the pointer is visible: then sprites stay on, so drawing never
; blinks it.  The worker's final sync makes the command engine idle before
; restore, which turns sprites on while the cursor or the pointer is
; visible (KVIDEO_OP_POINTER calls it too, from C).
v9958_sprites_off:
	ld	a,(_v9958_state+V9958_ST_POINTER)
	or	a
	ret	nz				; the pointer is shown
	ld	a,#(KOS_V9958_R8_64K_DRAM | KOS_V9958_R8_SPRITES_OFF)
	ld	l,#KOS_V9958_REG_R8
	jp	_v9958_io_reg

_v9958_sprites_restore::
v9958_sprites_restore:
	ld	a,(_v9958_state+V9958_ST_CURSOR)
	ld	hl,#_v9958_state+V9958_ST_POINTER
	or	(hl)
	ld	a,#(KOS_V9958_R8_64K_DRAM | KOS_V9958_R8_SPRITES_OFF)
	jr	z,v9958_sprites_write
	ld	a,#KOS_V9958_R8_64K_DRAM
v9958_sprites_write:
	ld	l,#KOS_V9958_REG_R8
	jp	_v9958_io_reg

; ----------------------------------------------------------------------
; Routine: v9958_hold_off
;
; Purpose:
;   Disable sprites around renderer work unless device exclusively held.
; Entry:
;   Stable singleton hold flag for whole serialized transaction.
; Exit:
;   Held path no port access; otherwise tail-call sprite-off, no value.
; Clobbers:
;   AF plus sprite helper clobbers; no ownership change.
; Stack:
;   Current private renderer stack; no switch here.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; sprite register primitive owns any status 0 protection.
;
;
; Algorithm details:
;   The hold-aware bracket.  While a program holds the VDP exclusively
;   (state offset V9958_ST_EXCLUSIVE), no console entry may touch a port:
;   hold_off skips the R#8 sprites-off write, hold_restore skips its
;   restore, and the worker itself drops and counts the bytes.  The flag
;   cannot change during the synchronous call, so the entry and the exit
;   read the same value.
;
; ----------------------------------------------------------------------
v9958_hold_off:
	ld	a,(_v9958_state+V9958_ST_EXCLUSIVE)
	or	a
	ret	nz				; held: nothing is written
	jp	v9958_sprites_off

; ----------------------------------------------------------------------
; Routine: v9958_hold_restore
;
; Purpose:
;   Restore sprite state unless exclusive hold is active.
; Entry:
;   Stable serialized exclusive state matching entry bracket.
; Exit:
;   Held path no port access; otherwise tail-call sprite restore; no
;   result.
; Clobbers:
;   AF and sprite helper clobbers.
; Stack:
;   Current private renderer stack, no switch here.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; sprite primitive preserves its entry IFF.
; ----------------------------------------------------------------------
v9958_hold_restore:
	ld	a,(_v9958_state+V9958_ST_EXCLUSIVE)
	or	a
	ret	nz				; held: nothing was written
	jp	v9958_sprites_restore

; ----------------------------------------------------------------------
; Routine: _v9958_out_flush
;
; Purpose:
;   Render pending glyph run inside mapped font span.
; Entry:
;   Singleton valid run/count/geometry, font/expansion initialized and
;   serialized; private stack/hot code remain visible.
; Exit:
;   Run count 0 after success; empty run no-op, no hardware error result.
;   Page-zero span closed before return.
; Clobbers:
;   AF/BC/DE/HL and callback caller-saved registers may change; no
;   additional register preservation is promised beyond explicit saves.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller supplies foreground serialization. Called
;   callbacks/port primitives follow their stated entry-IFF policy.
;
;
; Algorithm details:
;   void v9958_out_flush(void);
;     Render the pending print run at (out_run_col, out_run_row) and empty it
;     (architecture 5.6).  The glyph bytes go straight to VRAM through the
;     data port, scanline by scanline: one VRAM address per scanline, then
;     three bytes per glyph.  Inside one bulk-map span the font pages and the
;     expansion pages of the mapped segment are readable at their linked
;     addresses: H selects a 256-byte page, L the index, so a glyph scanline
;     is the character code into the font page (C = its high byte) and the
;     font row byte into the three expansion pages of the run's attribute.
;     The expansion set's page is patched into the loop once per run (the
;     hot tier is RAM), because no register is left for it.
;
;     A GRAPHIC 6 cell is three whole bytes, so nothing is read back.  The
;     cell row y = row * 8 + the scroll origin is a multiple of 8, so the
;     eight scanlines never cross a 64-line R#14 page and R#14 is written
;     once.  A command still running on these cells (the fill of a freshly
;     exposed row) is waited for first.
;
;   Implementation walkthrough:
;     1. Skip empty run, wait prior command and select expansion attribute.
;     2. Prepare coordinates before opening font/expansion bulk span.
;     3. Stream eight glyph scanlines from mapped lookup pages to VRAM.
;     4. Close page-zero span before clearing pending count and returning.
;
; ----------------------------------------------------------------------
	; Phase 1 — Skip empty run, wait prior command and select expansion
	; attribute.
_v9958_out_flush::
	ld	a,(_v9958_state+V9958_ST_RUN_COUNT)
	or	a
	ret	z
	call	_v9958_io_wait_command
	; The expansion set: the normal pair, or the reverse pair 3 pages on.
	ld	hl,#_v9958_expand
	ld	a,(_v9958_state+V9958_ST_ATTR)
	and	#0x01
	ld	a,h
	jr	z,v9958_flush_set
	add	a,#3
	; Phase 2 — Prepare coordinates before opening font/expansion bulk span.
v9958_flush_set:
	ld	(v9958_flush_expand+1),a
	; y = row * 8 + origin, x = column * 3
	ld	a,(_v9958_state+V9958_ST_RUN_ROW)
	add	a,a
	add	a,a
	add	a,a
	ld	hl,#_v9958_state+V9958_ST_ORIGIN
	add	a,(hl)
	ld	(v9958_flush_y),a
	ld	a,(_v9958_state+V9958_ST_RUN_COL)
	ld	b,a
	add	a,a
	add	a,b
	ld	(v9958_flush_x),a
	call	_v9958_span_open
	; R#14 = y >> 6: page zero, the 16 KiB block of this cell row.
	ld	a,(v9958_flush_y)
	rlca
	rlca
	and	#0x03
	out	(KOS_V9958_CMD_PORT),a
	ld	a,#(KOS_V9958_REG_R14 | KOS_V9958_REG_SELECT)
	out	(KOS_V9958_CMD_PORT),a
	ld	hl,#_v9958_font_pages
	ld	c,h			; C = the font page of scanline 0
	ld	a,#V9958_CELL_LINES
	ld	(v9958_flush_lines),a
	; Phase 3 — Stream eight glyph scanlines from mapped lookup pages to VRAM.
v9958_flush_scan:
	ld	a,(v9958_flush_x)
	out	(KOS_V9958_CMD_PORT),a
	ld	a,(v9958_flush_y)
	and	#0x3F
	or	#0x40			; write
	out	(KOS_V9958_CMD_PORT),a
	ld	a,(_v9958_state+V9958_ST_RUN_COUNT)
	ld	b,a
	ld	de,(_v9958_run_ptr)
v9958_flush_glyph:
	ld	a,(de)
	inc	de
	ld	l,a
	ld	h,c
	ld	a,(hl)			; the glyph's row byte
	ld	l,a
v9958_flush_expand:
	ld	h,#0			; patched: the expansion set's first page
	ld	a,(hl)
	out	(KOS_V9958_DATA_PORT),a
	inc	h
	ld	a,(hl)
	out	(KOS_V9958_DATA_PORT),a
	inc	h
	ld	a,(hl)
	out	(KOS_V9958_DATA_PORT),a
	djnz	v9958_flush_glyph
	inc	c
	ld	hl,#v9958_flush_y
	inc	(hl)
	ld	hl,#v9958_flush_lines
	dec	(hl)
	jr	nz,v9958_flush_scan
	; Phase 4 — Close page-zero span before clearing pending count and
	; returning.
	call	_v9958_span_close
	xor	a
	ld	(_v9958_state+V9958_ST_RUN_COUNT),a
	ret

; The flush's working cells (driver I/O data: visible inside the span).
	.area _DRIVER_IO
v9958_flush_x:
	.ds	1
v9958_flush_y:
	.ds	1
v9958_flush_lines:
	.ds	1

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _v9958_term_write
;
; Purpose:
;   Fast printable loop with C parser fallback.
; Entry:
;   HL readable buf,DE 16-bit len, initialized serialized
;   renderer/private-stack caller.
; Exit:
;   All len bytes consumed, terminal run/parser retained; no value/error,
;   zero len no read.
; Clobbers:
;   AF/BC/DE/HL and callback caller-saved registers may change; no
;   additional register preservation is promised beyond explicit saves.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller supplies foreground serialization. Called
;   callbacks/port primitives follow their stated entry-IFF policy.
;
;
; Algorithm details:
;   void v9958_term_write(const uint8_t *buf, uint16_t len);  HL=buf, DE=len
;     The write path's byte loop.  A printable byte (20h and up) while the
;     parser is in its normal state, with room in the run and the cursor
;     left of the last column, is appended here exactly as
;     v9958_put_printable appends it (the triple-ESC count cleared, the
;     run's origin taken by its first byte, the cursor one cell right).
;     Every other byte goes to v9958_term_feed (A = byte).
;
;   Implementation walkthrough:
;     1. Return on zero length before reading borrowed source.
;     2. Select printable normal-state fast path only while run/cursor have
;     room.
;     3. Preserve source/count across C parser for controls/edge cases.
;     4. Advance exactly one input byte and continue; run state persists for
;     final sync.
;
; ----------------------------------------------------------------------
	; Phase 1 — Return on zero length before reading borrowed source.
_v9958_term_write::
	ld	a,d
	or	e
	ret	z
	; Phase 2 — Select printable normal-state fast path only while run/cursor
	; have room.
v9958_tw_loop:
	ld	a,(_v9958_state+V9958_ST_TERM)
	or	a
	jr	nz,v9958_tw_slow
	ld	a,(hl)
	cp	#0x20
	jr	c,v9958_tw_slow
	ld	a,(_v9958_state+V9958_ST_RUN_COUNT)
	cp	#V9958_RUN_SIZE
	jr	z,v9958_tw_slow
	ld	c,a			; C = run count
	ld	a,(_v9958_state+V9958_ST_COL)
	cp	#V9958_LAST_COLUMN
	jr	nc,v9958_tw_slow
	ld	b,a			; B = column
	xor	a
	ld	(_v9958_state+V9958_ST_ESC),a
	or	c
	jr	nz,v9958_tw_append
	ld	a,b
	ld	(_v9958_state+V9958_ST_RUN_COL),a
	ld	a,(_v9958_state+V9958_ST_ROW)
	ld	(_v9958_state+V9958_ST_RUN_ROW),a
v9958_tw_append:
	push	de
	push	bc
	ld	a,(hl)
	ex	de,hl			; DE = buf
	ld	hl,(_v9958_run_ptr)
	ld	b,#0
	add	hl,bc
	ld	(hl),a			; run[count] = byte
	ex	de,hl			; HL = buf
	pop	bc
	pop	de
	inc	c
	ld	a,c
	ld	(_v9958_state+V9958_ST_RUN_COUNT),a
	inc	b
	ld	a,b
	ld	(_v9958_state+V9958_ST_COL),a
	jr	v9958_tw_next
	; Phase 3 — Preserve source/count across C parser for controls/edge cases.
v9958_tw_slow:
	ld	a,(hl)
	push	hl
	push	de
	call	_v9958_term_feed
	pop	de
	pop	hl
	; Phase 4 — Advance exactly one input byte and continue; run state
	; persists for final sync.
v9958_tw_next:
	inc	hl
	dec	de
	ld	a,d
	or	e
	jr	nz,v9958_tw_loop
	ret

; ===========================================================================
; Renderer private stack (module BSS, _DATA)
; ===========================================================================
;
; Terminal workers use a private driver stack so their parser/renderer call
; chain does not consume the caller's shared gate/driver stack. No numeric
; whole-path stack bound follows from this comment. At entry,
; the caller's SP, return address and arguments are parked in module BSS,
; SP moves to _v9958_alt_stack_top, the worker runs there, and SP plus
; the return path are restored exactly.  The renderer is single-depth by
; construction (never nested, never re-entered), so one save area and one
; stack are sufficient; the helpers are not ISR-safe.
;
; The entries implement the unchanged sdcccall(1) prototypes:
;   int (*putc)(void *state, char ch)               state HL, ch stack
;   int (*write)(void *state, const char *buf, u16) state HL, buf DE,
;                                                   len stack, result DE

	.area _DRIVER_IO
_v9958_alt_saved_sp::
	.ds	2
_v9958_alt_ret::
	.ds	2
_v9958_alt_state::
	.ds	2
_v9958_alt_buf::
	.ds	2
_v9958_alt_word::
	.ds	2
_v9958_alt_result::
	.ds	2
_v9958_alt_stack::
	.ds	256
_v9958_alt_stack_top::

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _v9958_char_putc
;
; Purpose:
;   Run terminal worker on private renderer stack.
; Entry:
;   HL state, one-byte character stack argument; serialized foreground
;   entry. Singleton saved-SP/return cells forbid nested or IRQ entry.
; Exit:
;   DE worker result; caller arguments consumed per ABI, caller SP and
;   sprite bracket restored, unless exclusive hold suppresses sprite
;   writes.
; Clobbers:
;   AF/BC/DE/HL and C worker caller-saved registers.
; Stack:
;   Save caller continuation/arguments in singleton cells, switch to
;   private stack, restore caller SP and jump to saved continuation.
; Mapping:
;   No local DAT write; worker bulk-map callbacks own temporary page 0
;   spans, hot code/stack stay visible.
; Interrupts:
;   No local DI/EI; sprite primitives preserve their entry IFF.
;
; Implementation walkthrough:
;   1. Save return/arguments in singleton driver scratch before switching
;   SP.
;   2. Use private renderer stack and sprite bracket for worker.
;   3. Restore caller stack only after worker/bracket cleanup; return
;   saved DE result.
; ----------------------------------------------------------------------
	; Phase 1 — Save return/arguments in singleton driver scratch before
	; switching SP.
_v9958_char_putc::
	pop	bc
	ld	(_v9958_alt_ret),bc
	ld	(_v9958_alt_state),hl
	pop	hl			; HL = {char, pad}: one-byte stack arg
	ld	(_v9958_alt_word),hl
	dec	sp			; back to the caller's stack level
	ld	(_v9958_alt_saved_sp),sp
	; Phase 2 — Use private renderer stack and sprite bracket for worker.
	ld	sp,#_v9958_alt_stack_top
	call	v9958_hold_off
	ld	hl,(_v9958_alt_state)
	ld	bc,(_v9958_alt_word)
	push	bc			; char argument (low byte)
	call	_v9958_char_putc_worker
	ld	(_v9958_alt_result),de
	call	v9958_hold_restore
	; Phase 3 — Restore caller stack only after worker/bracket cleanup; return
	; saved DE result.
	ld	sp,(_v9958_alt_saved_sp)
	ld	hl,(_v9958_alt_ret)
	ld	de,(_v9958_alt_result)
	jp	(hl)

; ----------------------------------------------------------------------
; Routine: _v9958_char_write
;
; Purpose:
;   Run terminal worker on private renderer stack.
; Entry:
;   HL state, DE readable buffer,16-bit length on stack; buffers visible
;   throughout serialized foreground call. Singleton saved-SP/return cells
;   forbid nested or IRQ entry.
; Exit:
;   DE worker result; caller arguments consumed per ABI, caller SP and
;   sprite bracket restored, unless exclusive hold suppresses sprite
;   writes.
; Clobbers:
;   AF/BC/DE/HL and C worker caller-saved registers.
; Stack:
;   Save caller continuation/arguments in singleton cells, switch to
;   private stack, restore caller SP and jump to saved continuation.
; Mapping:
;   No local DAT write; worker bulk-map callbacks own temporary page 0
;   spans, hot code/stack stay visible.
; Interrupts:
;   No local DI/EI; sprite primitives preserve their entry IFF.
;
; Implementation walkthrough:
;   1. Save return/arguments in singleton driver scratch before switching
;   SP.
;   2. Use private renderer stack and sprite bracket for worker.
;   3. Restore caller stack only after worker/bracket cleanup; return
;   saved DE result.
; ----------------------------------------------------------------------
	; Phase 1 — Save return/arguments in singleton driver scratch before
	; switching SP.
_v9958_char_write::
	pop	bc
	ld	(_v9958_alt_ret),bc
	ld	(_v9958_alt_state),hl
	ld	(_v9958_alt_buf),de
	ex	(sp),hl			; HL = length, (sp) = scratch
	ld	(_v9958_alt_word),hl
	pop	hl			; drop the consumed stack word
	ld	(_v9958_alt_saved_sp),sp
	; Phase 2 — Use private renderer stack and sprite bracket for worker.
	ld	sp,#_v9958_alt_stack_top
	call	v9958_hold_off
	ld	hl,(_v9958_alt_state)
	ld	de,(_v9958_alt_buf)
	ld	bc,(_v9958_alt_word)
	push	bc			; 16-bit length argument
	call	_v9958_char_write_worker
	ld	(_v9958_alt_result),de
	call	v9958_hold_restore
	; Phase 3 — Restore caller stack only after worker/bracket cleanup; return
	; saved DE result.
	ld	sp,(_v9958_alt_saved_sp)
	ld	hl,(_v9958_alt_ret)
	ld	de,(_v9958_alt_result)
	jp	(hl)

; ----------------------------------------------------------------------
; Routine: _v9958_render_transaction
;
; Purpose:
;   Run validated render on private stack with sprite bracket.
; Entry:
;   HL frame validated against immutable descriptor; nonreentrant
;   foreground singleton saved-SP state.
; Exit:
;   DE worker result; cleanup/sprite/caller SP restored, finish worker
;   skipped while exclusive; partial VRAM effects remain on late error.
; Clobbers:
;   AF/BC/DE/HL and callback caller-saved registers may change; no
;   additional register preservation is promised beyond explicit saves.
; Stack:
;   Save caller SP in singleton scratch, switch to private renderer stack,
;   then restore caller SP and return; nested entry is forbidden.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; sprite-register callees preserve their own entry IFF.
;   Caller supplies foreground serialization.
;
;
; Algorithm details:
;   int v9958_render_transaction(struct kos_ipc_frame *frame); frame in HL.
;   Validation ran before this entry.  One private-stack/sprites-off interval
;   is
;   the transaction; finish sync runs once unless an exclusive hold suppresses it.
;
;   Implementation walkthrough:
;     1. Save return/arguments in singleton driver scratch before switching
;     SP.
;     2. Use private renderer stack and sprite bracket for worker.
;     3. Restore caller stack only after worker/bracket cleanup; return
;     saved DE result.
;
; ----------------------------------------------------------------------
	; Phase 1 — Save return/arguments in singleton driver scratch before
	; switching SP.
_v9958_render_transaction::
	pop	bc
	ld	(_v9958_alt_ret),bc
	ld	(_v9958_alt_buf),hl
	ld	(_v9958_alt_saved_sp),sp
	; Phase 2 — Use private renderer stack and sprite bracket for worker.
	ld	sp,#_v9958_alt_stack_top
	call	v9958_hold_off
	ld	hl,(_v9958_alt_buf)
	call	_v9958_driver_render_worker
	ld	(_v9958_alt_result),de
	call	v9958_hold_finish
	call	v9958_hold_restore
	; Phase 3 — Restore caller stack only after worker/bracket cleanup; return
	; saved DE result.
	ld	sp,(_v9958_alt_saved_sp)
	ld	hl,(_v9958_alt_ret)
	ld	de,(_v9958_alt_result)
	jp	(hl)

; ----------------------------------------------------------------------
; Routine: v9958_hold_finish
;
; Purpose:
;   Finish rendering unless exclusive hold is active.
; Entry:
;   Serialized hold state matching entry bracket.
; Exit:
;   Held path no sync; otherwise C finish sync runs then clears
;   render_active.
; Clobbers:
;   AF and C worker caller-saved registers.
; Stack:
;   Current private renderer stack, no switch here.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; worker port primitives preserve entry IFF.
; ----------------------------------------------------------------------
v9958_hold_finish:
	ld	a,(_v9958_state+V9958_ST_EXCLUSIVE)
	or	a
	ret	nz				; held: nothing was drawn
	jp	_v9958_render_finish_worker
