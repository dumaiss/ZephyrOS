; -----------------------------------------------------------------------------
; SIO0/B low-level port primitives for the SIO driver.
;
; These are deliberately trivial: raw Zephyr-80 port access only, no
; policy.  They live in the driver's hot segment with the rest of the
; driver (the early console keeps its own independent common-resident
; access path).  sio0b_setup is the channel's programming after its
; reset; the boot runs it once, and the end of an exclusive hold runs it
; again through sio0b_restore, because the holder may have left any
; register in any state.
;
; SDCC sdcccall(1) convention: first uint8_t argument in A, uint8_t
; result in L.
; -----------------------------------------------------------------------------

	.module sio_io
	.include "hardware.inc"

	.globl _sio0b_status
	.globl _sio0b_write_ctrl
	.globl _sio0b_read_data
	.globl _sio0b_write_data
	.globl _sio0b_setup
	.globl _sio0b_restore

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _sio0b_status
; Purpose:
;   Read one byte from SIO0/B RR0.
; Entry:
;   Caller has selected required register/status; receive data caller
;   checks readiness.
; Exit:
;   A=L=sampled byte, no readiness/error check.
; Preserves:
;   BC, DE, H, IX, IY; alternate registers untouched.
; Clobbers:
;   L on read; A contains input/output byte. No explicit arithmetic flag
;   operation.
; Stack:
;   Normal CALL/RET, no switch.
; Mapping:
;   Driver hot code/domain remains mapped; no DAT operation.
; Interrupts:
;   No local DI/EI; caller serializes channel register selection and
;   hardware ownership.
; ----------------------------------------------------------------------
_sio0b_status::
	in	a,(KOS_SIO0B_CTRL)
	ld	l,a
	ret

; ----------------------------------------------------------------------
; Routine: _sio0b_write_ctrl
; Purpose:
;   Write one byte to SIO0/B control.
; Entry:
;   A=byte to write.
; Exit:
;   No result; one port write.
; Preserves:
;   BC, DE, H, IX, IY; alternate registers untouched.
; Clobbers:
;   L on read; A contains input/output byte. No explicit arithmetic flag
;   operation.
; Stack:
;   Normal CALL/RET, no switch.
; Mapping:
;   Driver hot code/domain remains mapped; no DAT operation.
; Interrupts:
;   No local DI/EI; caller serializes channel register selection and
;   hardware ownership.
; ----------------------------------------------------------------------
_sio0b_write_ctrl::
	out	(KOS_SIO0B_CTRL),a
	ret

; ----------------------------------------------------------------------
; Routine: _sio0b_read_data
; Purpose:
;   Read one byte from SIO0/B data.
; Entry:
;   Caller has selected required register/status; receive data caller
;   checks readiness.
; Exit:
;   A=L=sampled byte, no readiness/error check.
; Preserves:
;   BC, DE, H, IX, IY; alternate registers untouched.
; Clobbers:
;   L on read; A contains input/output byte. No explicit arithmetic flag
;   operation.
; Stack:
;   Normal CALL/RET, no switch.
; Mapping:
;   Driver hot code/domain remains mapped; no DAT operation.
; Interrupts:
;   No local DI/EI; caller serializes channel register selection and
;   hardware ownership.
; ----------------------------------------------------------------------
_sio0b_read_data::
	in	a,(KOS_SIO0B_DATA)
	ld	l,a
	ret

; ----------------------------------------------------------------------
; Routine: _sio0b_write_data
; Purpose:
;   Write one byte to SIO0/B data.
; Entry:
;   A=byte to write.
; Exit:
;   No result; one port write.
; Preserves:
;   BC, DE, H, IX, IY; alternate registers untouched.
; Clobbers:
;   L on read; A contains input/output byte. No explicit arithmetic flag
;   operation.
; Stack:
;   Normal CALL/RET, no switch.
; Mapping:
;   Driver hot code/domain remains mapped; no DAT operation.
; Interrupts:
;   No local DI/EI; caller serializes channel register selection and
;   hardware ownership.
; ----------------------------------------------------------------------
_sio0b_write_data::
	out	(KOS_SIO0B_DATA),a
	ret

; ----------------------------------------------------------------------
; Routine: _sio0b_setup
;
; Purpose:
;   Program mode/enables/IRQ-off register table.
; Entry:
;   Caller owns reset/restore SIO0/B, mapped immutable setup bytes.
; Exit:
;   Eight register-select/value bytes output in order, no result.
; Clobbers:
;   AF,BC,HL; DE/IX/IY/alternate sets untouched locally.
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
;   void sio0b_setup(void);  WR4, WR3, WR5 (RTS asserted), WR1, in the
;   documented order: the mode first, then the enables, then interrupts
;   off.  Each pair is a WR0 register select and the value.
;
; ----------------------------------------------------------------------
_sio0b_setup::
	ld	hl,#sio0b_setup_bytes
	ld	bc,#((sio0b_setup_end - sio0b_setup_bytes) << 8) | KOS_SIO0B_CTRL
	otir
	ret
sio0b_setup_bytes:
	.db	KOS_SIO_WR_SELECT_WR4, KOS_SIO_WR4_X16_1STOP_NOPARITY
	.db	KOS_SIO_WR_SELECT_WR3, KOS_SIO_WR3_RX8_NO_AUTO_ENABLES
	.db	KOS_SIO_WR_SELECT_WR5, KOS_SIO_WR5_TX8_DTR_RTS_ASSERT
	.db	KOS_SIO_WR_SELECT_WR1, KOS_SIO_WR1_INT_DISABLED
sio0b_setup_end:

; ----------------------------------------------------------------------
; Routine: _sio0b_restore
;
; Purpose:
;   Reprogram SIO0/B and bounded-drain received input after takeover.
; Entry:
;   Caller owns channel, current mapped driver stack.
; Exit:
;   Setup applied, up to 256 FIFO bytes dropped until empty; no error
;   result.
; Clobbers:
;   AF,BC,HL; DE/IX/IY/alternate sets untouched locally.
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
;   void sio0b_restore(void);  the setup, then the receiver drained: every
;   byte the FIFO holds is read and dropped, at most 256 reads, so a line
;   that keeps sending cannot hold the call.
;
; ----------------------------------------------------------------------
_sio0b_restore::
	call	_sio0b_setup
	ld	b,#0
sio0b_restore_drain:
	in	a,(KOS_SIO0B_CTRL)
	rrca				; RR0 D0: a received byte is pending
	ret	nc
	in	a,(KOS_SIO0B_DATA)
	djnz	sio0b_restore_drain
	ret
