; -----------------------------------------------------------------------------
; IOC two-lane port I/O and streaming loops (drivers/ioc, MOD module).
;
; All SIO1/B (command lane) and SIO1/A (bulk lane) access for the IOC class
; lives here.  The C side (ioc.c) owns framing, CRC, validation, and state;
; this file owns every `in`/`out` and the timing-critical byte loops.
;
; Shared command block passed by pointer in HL (sdcccall(1), single 16-bit
; argument):
;
;   struct ioc_io_block {
;       uint8_t *buf;    0..1   TX packet / raw RX frame destination
;       uint8_t  len;    2      TX: total packet byte count
;       uint8_t  hunt;   3      TX: 1 = arm RX with Enter Hunt Phase
;       uint8_t  resume; 4      RX: nonzero = re-enable interrupts for
;                               the reply wait (transaction entered with
;                               interrupts enabled)
;   };
;
; Shared bulk block passed by pointer in HL:
;
;   struct ioc_bulk_block {
;       uint8_t *buf;     0..1  payload source/destination
;       uint16_t len;     2..3  payload byte count, 1..512
;       uint8_t  hunt;    4     read: 1 = Enter Hunt before the scan
;       uint8_t  header[5]; 5..9 LEN_LO LEN_HI TYPE SEQ STATUS
;   };
;   For a read the routine captures the header from the wire; for a write
;   the C side has already built it, bound to the READY's TYPE/sequence.
;
; Return values (sdcccall(1): 8-bit result in A):
;   ioc_io_wait_ready     0 = COMMAND_READY seen, 1 = bounded timeout
;   ioc_io_tx             0 = packet + trailers sent, RTS released, RX
;                            armed; 1 = byte timeout (RTS released)
;   ioc_io_rx             0 = raw frame captured; 1 = no first byte;
;                         2 = marker-scan byte timeout; 3 = scan budget
;                            exhausted; 4 = body byte timeout;
;                         5 = declared length out of range
;   ioc_io_bulk_read      0 = packet captured (header published);
;                         1 = bounded stall/timeout (RTS released);
;                         3 = marker-scan budget exhausted; 4 = /CTSA
;                            never deasserted after the RTS release
;   ioc_io_bulk_write     0 = sent and /CTSA deasserted; 1 = bounded
;                            stall (RTS released); 2 = sent but /CTSA
;                            never deasserted
;   ioc_io_status_sample  KOS_IOC_HID_DOORBELL_MASK or 0
;   ioc_io_irq_save_disable  previous IFF2 state (1 = enabled)
;
; Every wait is bounded by the verified platform budgets.  Interrupts: the C
; caller masks around the command transaction and restores the exact entry
; state; ioc_io_rx may re-enable them for the long MCU wait only when the
; entry state was enabled, and masks again before consuming a byte.  The
; bulk routines own their own save/mask and restore the exact entry IFF on
; every success and error path; the write routine restores them before the
; potentially long controller commit wait.
;
; Under the read-path measurement build (KOS_IOC_PHASES in the C sources,
; `ioc_phase_build` here: see the include at the top) the bulk read stamps
; its admission, first payload byte and payload end inline - two raw
; counter INs each, no call, no loop, no retry.  The board is why: the
; controller clocks this lane at about one byte per 250 T-states and the
; receiver's FIFO holds three, so the whole cushion is about 750
; T-states, while the call into C the stamps used to be cost the receiver
; service gaps of 741 and 878 T-states at the two sites of the first
; board run's failing transfer - every bulk transfer ended in EIO.  Twelve
; instructions, 88 T-states, 15 T-states between the two counter reads, is
; what fits.  Without the option none of it is assembled.
; -----------------------------------------------------------------------------

	.module ioc_io
	.include "hardware.inc"

	; The read-path measurement build's switch.  sdasz80 has no command
	; line to define a symbol, so the build materializes the flag as an
	; assignment here (0 in every shipped image, and only the
	; `phase-image` sub-make writes 1).
	.include "ioc_phase_build.inc"
.if ioc_phase_build
	; The instrument's table, defined in ioc.c: the stamps below write
	; it directly (an external symbol has to be declared here for the
	; assembler to accept it in an expression).
	.globl _ioc_phases
.endif

	.globl _ioc_io_ctrl_write
	.globl _ioc_io_ctrl_read
	.globl _ioc_io_data_write
	.globl _ioc_io_data_read
	.globl _ioc_io_wait_ready
	.globl _ioc_io_tx
	.globl _ioc_io_rx
	.globl _ioc_io_bulk_init
	.globl _ioc_io_bulk_read
	.globl _ioc_driver_rt, _ioc_driver_command
	.globl _ioc_driver_command_read
	.globl _ioc_admitted_read, _ioc_bulk_read
	.globl _ioc_api, _ioc_reply_address, _ioc_state
	.globl _ioc_io_run_read
	.globl _ioc_io_bulk_write
	.globl _ioc_io_status_sample
	.globl _ioc_io_irq_save_disable
	.globl _ioc_io_irq_restore
	.globl _ioc_crc16
	.globl _ioc_io_exchange

; Empty polls only: about 1 ms per live byte, 2 ms for admission,
; including the PCM NMI at the supported sample rates.
IOC_BYTE_POLLS = 160
IOC_ADMIT_POLLS = 240

	.area _CODE

; ---------------------------------------------------------------------------
; Raw port primitives.
; ---------------------------------------------------------------------------

; ----------------------------------------------------------------------
; Routine: _ioc_io_ctrl_write
; Purpose:
;   Write one byte to SIO1/B control.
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
_ioc_io_ctrl_write::
	out	(KOS_SIO1B_CTRL),a
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_ctrl_read
; Purpose:
;   Read one byte from SIO1/B control.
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
_ioc_io_ctrl_read::
	in	a,(KOS_SIO1B_CTRL)
	ld	l,a
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_data_write
; Purpose:
;   Write one byte to SIO1/B data.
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
_ioc_io_data_write::
	out	(KOS_SIO1B_DATA),a
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_data_read
; Purpose:
;   Read one byte from SIO1/B data.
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
_ioc_io_data_read::
	in	a,(KOS_SIO1B_DATA)
	ld	l,a
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_wait_ready
;
; Purpose:
;   Poll semantic command-ready line with bounded timeout.
; Entry:
;   Caller owns command lane and selected SIO status discipline.
; Exit:
;   A0 ready,1 bounded timeout.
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
;   uint8_t ioc_io_wait_ready(void);
;     Wait for COMMAND_READY on /DCDB (RR0 D3).  Each poll issues WR0 Reset
;     External/Status first: RR0 latches its modem bits on change, so a
;     stale latch could report a level the pin no longer carries.
;     Out: A = 0 ready, 1 bounded timeout.  Clobbers AF, BC, DE.
;
; ----------------------------------------------------------------------
_ioc_io_wait_ready::
	ld	b,#KOS_IOC_CMD_READY_OUTER
ioc_ready_outer:
	ld	de,#KOS_IOC_CMD_READY_TIMEOUT
ioc_ready_wait:
	ld	a,#KOS_IOC_WR0_RESET_EXT_STATUS
	out	(KOS_SIO1B_CTRL),a
	in	a,(KOS_SIO1B_CTRL)
	and	#KOS_IOC_CMD_READY_MASK
	jr	nz,ioc_ready_ok
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_ready_wait
	djnz	ioc_ready_outer
	ld	a,#1
	ret
ioc_ready_ok:
	xor	a
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_status_sample
;
; Purpose:
;   Sample semantic HID doorbell from command lane.
; Entry:
;   Caller owns status-selection serialization.
; Exit:
;   A mask when pending,0 absent; no receive dequeue.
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
;   uint8_t ioc_io_status_sample(void);
;     Unlatch RR0, then sample the /CTSB HID doorbell.  Returns the mask or
;     0; no other RR0 bit ever leaves this module.
;
; ----------------------------------------------------------------------
_ioc_io_status_sample::
	ld	a,#KOS_IOC_WR0_RESET_EXT_STATUS
	out	(KOS_SIO1B_CTRL),a
	in	a,(KOS_SIO1B_CTRL)
	and	#KOS_IOC_HID_DOORBELL_MASK
	ld	l,a
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_tx
;
; Purpose:
;   Send built command packet and arm reply receiver.
; Entry:
;   HL valid io block with bounded readable packet and hunt policy; caller
;   owns transaction IRQ token.
; Exit:
;   A0 success,1 byte timeout; RTS released on failure.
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
;   uint8_t ioc_io_tx(struct ioc_io_block *io);
;     One command request, in the deployed order:
;       enable TX (RTS off) -> preload A5 -> EOM reset -> assert RTS ->
;       stream remaining packet bytes -> two FFh trailers -> release RTS by
;       disabling TX -> arm RX (error latch cleared, channel untouched,
;       Enter Hunt only while io->hunt is set).
;     The C caller holds interrupts masked across this call, so the whole
;     stream is a bounded critical section.
;     Out: A = 0 success, 1 byte timeout.  Clobbers AF, BC, DE.
;
;   Implementation walkthrough:
;     1. Preload bounded packet prefix before streaming transmitter is
;     enabled.
;     2. Feed remaining command bytes with bounded readiness waits.
;     3. Send trailer/fill, finish wire and arm reply receiver.
;     4. Release RTS on timeout; caller owns transaction IFF restoration.
;
; ----------------------------------------------------------------------
_ioc_io_tx::
	ld	e,(hl)			; buf low
	inc	hl
	ld	d,(hl)			; buf high  -> DE = packet
	inc	hl			; block + 2
	ld	b,(hl)			; B = packet length
	inc	hl			; HL -> io->hunt
	push	hl
	ex	de,hl			; HL = packet; DE = empty-poll budget

	; Restore the documented idle programming: every previous
	; transaction ended with WR5 = 00h (TX disabled).
	ld	a,#0x05
	out	(KOS_SIO1B_CTRL),a
	ld	a,#KOS_IOC_WR5_TX_RTS_OFF
	out	(KOS_SIO1B_CTRL),a

	; PRELOAD, THEN GRANT.  Nothing shifts until the MCU clocks, so the
	; preloaded A5 waits in the transmitter; asserting RTS against an
	; empty transmitter would emit FFh underrun fill first.
	ld	de,#IOC_BYTE_POLLS
	; Phase 1 — Preload bounded packet prefix before streaming transmitter is
	; enabled.
ioc_tx_preload:
	in	a,(KOS_SIO1B_CTRL)
	and	#KOS_SIO_RR0_TX_EMPTY
	jr	nz,ioc_tx_preloaded
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_tx_preload
	jp	ioc_tx_fail
ioc_tx_preloaded:
	ld	a,(hl)
	out	(KOS_SIO1B_DATA),a

	; First byte is buffered: reset the Tx Underrun/EOM latch so the
	; transmitter leaves idle marking and shifts the preloaded byte.
	ld	a,#KOS_IOC_WR0_RESET_EOM
	out	(KOS_SIO1B_CTRL),a

	; Grant.  RTS is a held "unacknowledged request" level.
	ld	a,#0x05
	out	(KOS_SIO1B_CTRL),a
	ld	a,#KOS_IOC_WR5_TX_RTS_ON
	out	(KOS_SIO1B_CTRL),a

	; OUTI keeps the ready-byte path at 56 T.  Only empty polls spend
	; the byte-wait budget; the paced transmitter stays fed across NMIs.
	inc	hl
	dec	b
	ld	c,#KOS_SIO1B_DATA
	; Phase 2 — Feed remaining command bytes with bounded readiness waits.
ioc_tx_body:
	in	a,(KOS_SIO1B_CTRL)
	rrca
	rrca
	rra
	jr	nc,ioc_tx_empty
ioc_tx_got:
	outi
	jp	nz,ioc_tx_body

	; Two FFh trailers let the final frame byte leave the transmitter.
	ld	b,#KOS_IOC_SEND_TRAILER_BYTES
	; Phase 3 — Send trailer/fill, finish wire and arm reply receiver.
ioc_tx_trailer:
	ld	de,#IOC_BYTE_POLLS
ioc_tx_trailer_wait:
	in	a,(KOS_SIO1B_CTRL)
	and	#KOS_SIO_RR0_TX_EMPTY
	jr	nz,ioc_tx_trailer_got
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_tx_trailer_wait
	jr	ioc_tx_fail
ioc_tx_trailer_got:
	ld	a,#KOS_IOC_SEND_TRAILER_FILL
	out	(KOS_SIO1B_DATA),a
	djnz	ioc_tx_trailer
	pop	hl			; io->hunt

	; Release RTS by disabling TX: an External-Sync transmitter never
	; reports empty, so clearing only the RTS bit would latch /RTS low.
	ld	a,#0x05
	out	(KOS_SIO1B_CTRL),a
	ld	a,#KOS_IOC_WR5_IDLE
	out	(KOS_SIO1B_CTRL),a

	; Arm the receiver before interrupts return.  Clear the error latch
	; without resetting the channel, then enable RX - Enter Hunt only
	; for the first establishment (HL still addresses io->hunt).
	ld	a,#KOS_IOC_WR0_RESET_ERROR
	out	(KOS_SIO1B_CTRL),a
	ld	a,(hl)
	or	a
	ld	b,#KOS_IOC_WR3_RX_NO_HUNT
	jr	z,ioc_tx_arm
	ld	b,#KOS_IOC_WR3_RX_HUNT
ioc_tx_arm:
	ld	a,#0x03
	out	(KOS_SIO1B_CTRL),a
	ld	a,b
	out	(KOS_SIO1B_CTRL),a
	xor	a
	ret

ioc_tx_empty:
	ld	de,#IOC_BYTE_POLLS
ioc_tx_wait:
	in	a,(KOS_SIO1B_CTRL)
	and	#KOS_SIO_RR0_TX_EMPTY
	jr	nz,ioc_tx_got
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_tx_wait

	; Phase 4 — Release RTS on timeout; caller owns transaction IFF
	; restoration.
ioc_tx_fail:
	pop	hl			; io->hunt, balanced on every timeout
	; Release RTS exactly as the success path does, then report the
	; bounded timeout.  The receiver is deliberately left alone: only a
	; channel reset, a receiver disable, or Enter Hunt ends character
	; assembly, so a partial request cannot destroy the boundary.
	ld	a,#0x05
	out	(KOS_SIO1B_CTRL),a
	ld	a,#KOS_IOC_WR5_IDLE
	out	(KOS_SIO1B_CTRL),a
	ld	a,#1
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_rx
;
; Purpose:
;   Capture bounded raw command reply.
; Entry:
;   HL io block with writable raw-frame capacity/resume token.
; Exit:
;   A0 captured,1 no first byte,2 scan-byte timeout,3 scan exhaustion,4
;   body timeout,5 declared length invalid; partial frame remains.
; Clobbers:
;   AF/BC/DE/HL and callback caller-saved registers may change; no
;   additional register preservation is promised beyond explicit saves.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   Entry/exit masked; io->resume permits EI during long wait, then DI
;   before receive consumption.
;
;
; Algorithm details:
;   uint8_t ioc_io_rx(struct ioc_io_block *io);
;     Capture one reply for the current exchange into io->buf as the raw
;     wire frame LEN_LO LEN_HI TYPE SEQ STATUS DATA... CRC_HI CRC_LO.
;     Entered with interrupts masked; uses io->resume to restore them (when
;     the transaction entered enabled) for the long MCU wait, masks again
;     at the first receive-ready indication, and always returns masked.
;     The receiver stays enabled throughout; no channel reset, no disable.
;     Out: A = 0 captured, 1/2/4 byte-wait timeouts, 3 scan exhausted,
;     5 declared length out of range.  Clobbers AF, BC, DE.
;
;   Implementation walkthrough:
;     1. Discard stale receive bytes before waiting for new command reply.
;     2. Permit long wait only under saved entry resume policy, then DI
;     before consuming.
;     3. Bound marker search before trusting declared length.
;     4. Capture bounded header/body/trailer; return distinct timeout/shape
;     outcomes.
;
; ----------------------------------------------------------------------
_ioc_io_rx::
	ld	e,(hl)			; buf low
	inc	hl
	ld	d,(hl)			; buf high
	inc	hl			; block + 2
	inc	hl			; block + 3
	inc	hl			; block + 4 = resume
	ld	a,(hl)
	ex	de,hl			; HL = destination; DE free
	push	af			; stash the resume flag

	; Clear the error latch (not the channel, not the receiver).
	ld	a,#KOS_IOC_WR0_RESET_ERROR
	out	(KOS_SIO1B_CTRL),a

	; Drain at most the FIFO depth plus one stale full-duplex byte.
	ld	b,#KOS_IOC_RX_DRAIN_LIMIT
	; Phase 1 — Discard stale receive bytes before waiting for new command
	; reply.
ioc_rx_drain:
	xor	a
	out	(KOS_SIO1B_CTRL),a
	in	a,(KOS_SIO1B_CTRL)
	and	#KOS_SIO_RR0_RX_AVAILABLE
	jr	z,ioc_rx_drained
	in	a,(KOS_SIO1B_DATA)
	djnz	ioc_rx_drain
ioc_rx_drained:
	ld	a,#KOS_IOC_WR0_RESET_ERROR
	out	(KOS_SIO1B_CTRL),a

	; Restore interrupts for the potentially long MCU reply wait when
	; the transaction entered with them enabled.
	pop	af
	or	a
	jr	z,ioc_rx_wait_first
	ei
	; Phase 2 — Permit long wait only under saved entry resume policy, then DI
	; before consuming.
ioc_rx_wait_first:
	ld	b,#KOS_IOC_CMD_BYTE_OUTER
ioc_rx_wait_outer:
	ld	de,#KOS_IOC_CMD_BYTE_TIMEOUT
ioc_rx_wait:
	in	a,(KOS_SIO1B_CTRL)
	and	#KOS_SIO_RR0_RX_AVAILABLE
	jr	nz,ioc_rx_streaming
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_rx_wait
	djnz	ioc_rx_wait_outer
	di
	ld	a,#1
	ret
ioc_rx_streaming:
	di

	; Bounded search for the complete A5 5A marker.  The previous
	; reply's trailing FFh can become FIFO-visible only under these
	; clocks, so the marker - not byte zero - defines the frame start.
	ld	b,#KOS_IOC_CMD_REPLY_SCAN_LIMIT
	; Phase 3 — Bound marker search before trusting declared length.
ioc_rx_scan0:
	call	ioc_get_byte
	jr	c,ioc_rx_marker_timeout
	cp	#KOS_IOC_PACKET_SYNC0
	jr	z,ioc_rx_scan1
	djnz	ioc_rx_scan0
	jr	ioc_rx_scan_fail
ioc_rx_scan1:
	call	ioc_get_byte
	jr	c,ioc_rx_marker_timeout
	cp	#KOS_IOC_PACKET_SYNC1
	jr	z,ioc_rx_header
	cp	#KOS_IOC_PACKET_SYNC0
	jr	z,ioc_rx_scan1		; overlapping A5 A5 5A
	djnz	ioc_rx_scan0
ioc_rx_scan_fail:
	ld	a,#3
	ret
ioc_rx_marker_timeout:
	ld	a,#2
	ret

	; Five-byte header: LEN_LO LEN_HI TYPE SEQ STATUS.
	; Phase 4 — Capture bounded header/body/trailer; return distinct
	; timeout/shape outcomes.
ioc_rx_header:
	ld	b,#5
ioc_rx_header_loop:
	call	ioc_get_byte
	jr	c,ioc_rx_body_timeout
	ld	(hl),a
	inc	hl
	djnz	ioc_rx_header_loop

	; LEN must be 3..29 with a zero high byte; LEN counts TYPE + SEQ +
	; STATUS + DATA.  HL now points one past the header.
	ld	d,h
	ld	e,l
	dec	de
	dec	de
	dec	de
	dec	de			; DE -> LEN_HI
	ld	a,(de)
	or	a
	jr	nz,ioc_rx_bad_header
	dec	de			; DE -> LEN_LO
	ld	a,(de)
	cp	#KOS_IOC_PACKET_FIXED_LEN
	jr	c,ioc_rx_bad_header
	cp	#(KOS_IOC_PACKET_FIXED_LEN + KOS_IOC_CMD_MAX_DATA + 1)
	jr	nc,ioc_rx_bad_header
	sub	#KOS_IOC_PACKET_FIXED_LEN
	or	a
	jr	z,ioc_rx_crc
	ld	b,a
ioc_rx_data_loop:
	call	ioc_get_byte
	jr	c,ioc_rx_body_timeout
	ld	(hl),a
	inc	hl
	djnz	ioc_rx_data_loop
ioc_rx_crc:
	call	ioc_get_byte
	jr	c,ioc_rx_body_timeout
	ld	(hl),a
	inc	hl
	call	ioc_get_byte
	jr	c,ioc_rx_body_timeout
	ld	(hl),a
	xor	a
	ret
ioc_rx_bad_header:
	ld	a,#5
	ret
ioc_rx_body_timeout:
	ld	a,#4
	ret

; ---------------------------------------------------------------------------
; The command receive byte helper preserves HL and BC.
; ---------------------------------------------------------------------------

; ----------------------------------------------------------------------
; Routine: ioc_get_byte
;
; Purpose:
;   Read next command byte with bounded wait.
; Entry:
;   Current command lane receive state and caller-selected IRQ policy.
; Exit:
;   Carry set timeout, otherwise A=byte and carry clear.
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
;   Out: carry set on timeout; else A = received byte.  Clobbers AF, DE.
;
; ----------------------------------------------------------------------
ioc_get_byte:
	ld	de,#IOC_BYTE_POLLS
ioc_gb_wait:
	in	a,(KOS_SIO1B_CTRL)
	and	#KOS_SIO_RR0_RX_AVAILABLE
	jr	nz,ioc_gb_ready
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_gb_wait
	scf
	ret
ioc_gb_ready:
	in	a,(KOS_SIO1B_DATA)
	or	a
	ret

; ---------------------------------------------------------------------------
; Command-frame CRC.
; ---------------------------------------------------------------------------

; ----------------------------------------------------------------------
; Routine: _ioc_crc16
;
; Purpose:
;   Compute table-free CRC-16-CCITT with zero preset.
; Entry:
;   HL=readable bytes,E=count 0..255; caller bounds extent.
; Exit:
;   DE=CRC, HL advanced by count; zero count returns CRC 0.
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
;   uint16_t ioc_crc16(const uint8_t *data, uint16_t count);
;   HL = data, E = count (0..255), result in DE.  CRC-16-CCITT (1021h,
;   preset 0, MSB-first, no final XOR), one byte per step without a table:
;     x = (crc >> 8) ^ byte;  x ^= x >> 4;
;     crc = (crc << 8) ^ (x << 12) ^ (x << 5) ^ x
;   so with r = x rotated right three times (x >> 3 in its low five bits,
;   x << 5 in its top three):
;     hi = lo ^ ((x << 4) & F0h) ^ (r & 1Fh),  lo = (r & E0h) ^ x.
;
; ----------------------------------------------------------------------
_ioc_crc16::
	ld	b,e
	ld	de,#0
	ld	a,b
	or	a
	ret	z
ioc_crc_byte:
	ld	a,(hl)
	inc	hl
	xor	d
	ld	c,a
	rrca
	rrca
	rrca
	rrca
	and	#0x0F
	xor	c
	ld	c,a			; C = x
	rlca
	rlca
	rlca
	rlca
	and	#0xF0
	xor	e
	ld	e,a			; E = lo ^ (x << 4)
	ld	a,c
	rrca
	rrca
	rrca
	ld	d,a			; D = r
	and	#0x1F
	xor	e
	ld	e,a			; E = the new high byte
	ld	a,d
	and	#0xE0
	xor	c			; A = the new low byte
	ld	d,e
	ld	e,a
	djnz	ioc_crc_byte
	ret

; ---------------------------------------------------------------------------
; Command exchange.
; ---------------------------------------------------------------------------

; ----------------------------------------------------------------------
; Routine: _ioc_io_exchange
;
; Purpose:
;   Build/send/receive/validate one command packet.
; Entry:
;   HL valid ioc_exchange with borrowed request/reply buffers, singleton
;   scratch serialized.
; Exit:
;   A0 verified,4 bad frame/type,5 bad CRC,6 bad sequence, other nonzero
;   timeout; reply may be partial.
; Clobbers:
;   AF/BC/DE/HL and callback caller-saved registers may change; no
;   additional register preservation is promised beyond explicit saves.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   Capture entry IFF, DI around transaction; RX may resume for long
;   wait, then restore original entry IFF on every exit.
;
;
; Algorithm details:
;   uint8_t ioc_io_exchange(struct ioc_exchange *x);  HL = block.
;     One whole command exchange: build the request packet, wait for
;     COMMAND_READY, send it masked, receive and validate the reply, and
;     deliver it into the caller's reply frame.  The C side keeps the busy
;     guard, the sequence, the bulk admission and the DONE interlock.
;     struct ioc_exchange {
;         uint8_t  type;     0     request TYPE
;         uint8_t  status;   1     request STATUS
;         uint8_t  length;   2     request DATA length,
;   0..KOS_IOC_CMD_MAX_DATA
;         const uint8_t *data; 3..4 request DATA
;         uint8_t *reply;    5..6  struct kioc_frame: TYPE STATUS LENGTH
;   DATA[26]
;         uint8_t  seq;      7     this exchange's sequence
;         uint8_t  hunt;     8     1 = arm the receiver with Enter Hunt
;         uint8_t  unknown;  9     the reply TYPE accepted besides TYPE | 80h
;     };
;     Out: A = 0 reply delivered; 1 COMMAND_READY timeout; 2 send timeout;
;     3 reply timeout; 4 bad frame (scan, length or type); 5 bad CRC;
;     6 bad sequence.  The entry IFF is restored on every exit.  Clobbers
;     AF, BC, DE, HL (IX and IY are untouched).
;
;   Implementation walkthrough:
;     1. Save request state and build command packet/CRC before wire
;     admission.
;     2. Mask/send only after ready line; preserve captured IFF across
;     receive wait.
;     3. Validate length/CRC/sequence/type before publishing reply.
;     4. Restore transaction IFF before returning wire outcome.
;
; ----------------------------------------------------------------------
	; Phase 1 — Save request state and build command packet/CRC before wire
	; admission.
_ioc_io_exchange::
	ld	(_ioc_x_block),hl
	; Build A5 5A LEN 00 TYPE SEQ STATUS DATA... in the packet buffer.
	ld	de,#_ioc_x_packet
	ld	a,#KOS_IOC_PACKET_SYNC0
	ld	(de),a
	inc	de
	ld	a,#KOS_IOC_PACKET_SYNC1
	ld	(de),a
	inc	de
	inc	hl
	inc	hl
	ld	a,(hl)			; length
	ld	(_ioc_x_length),a
	add	a,#KOS_IOC_PACKET_FIXED_LEN
	ld	(de),a			; LEN_LO
	inc	de
	xor	a
	ld	(de),a			; LEN_HI
	inc	de
	ld	hl,(_ioc_x_block)
	ld	a,(hl)			; type
	ld	(de),a
	inc	de
	ld	bc,#7
	add	hl,bc
	ld	a,(hl)			; seq
	ld	(de),a
	inc	de
	ld	hl,(_ioc_x_block)
	inc	hl
	ld	a,(hl)			; status
	ld	(de),a
	inc	de
	inc	hl
	inc	hl
	ld	c,(hl)			; data pointer
	inc	hl
	ld	b,(hl)
	ld	l,c
	ld	h,b
	ld	a,(_ioc_x_length)
	or	a
	jr	z,ioc_x_built
	ld	c,a
	ld	b,#0
	ldir				; DATA (at most 26 bytes)
ioc_x_built:
	; CRC over LEN_LO through the last DATA byte, appended high first.
	push	de
	ld	a,(_ioc_x_length)
	add	a,#2 + KOS_IOC_PACKET_FIXED_LEN
	ld	e,a
	ld	hl,#_ioc_x_packet + 2
	call	_ioc_crc16		; DE = CRC
	pop	hl
	ld	(hl),d
	inc	hl
	ld	(hl),e

	; Backpressure, before any lane traffic: COMMAND_READY.
	call	_ioc_io_wait_ready
	or	a
	jr	z,ioc_x_ready
	ld	a,#1
	ret
	; Phase 2 — Mask/send only after ready line; preserve captured IFF across
	; receive wait.
ioc_x_ready:
	call	_ioc_io_irq_save_disable
	ld	(_ioc_x_token),a
	; The send block: the packet, its total length, the hunt flag.
	ld	hl,#_ioc_x_packet
	ld	(_ioc_x_io),hl
	ld	a,(_ioc_x_length)
	add	a,#2 + 2 + KOS_IOC_PACKET_FIXED_LEN + KOS_IOC_PACKET_CRC_BYTES
	ld	(_ioc_x_io + 2),a
	ld	hl,(_ioc_x_block)
	ld	bc,#8
	add	hl,bc
	ld	a,(hl)			; hunt
	ld	(_ioc_x_io + 3),a
	xor	a
	ld	(_ioc_x_io + 4),a
	ld	hl,#_ioc_x_io
	call	_ioc_io_tx
	or	a
	jr	z,ioc_x_sent
	ld	a,(_ioc_x_token)
	call	_ioc_io_irq_restore
	ld	a,#2
	ret
ioc_x_sent:
	; The reply: the receiver is armed; the long wait stays
	; interruptible when the caller had interrupts on.
	ld	hl,#_ioc_x_raw
	ld	(_ioc_x_io),hl
	ld	a,(_ioc_x_token)
	ld	(_ioc_x_io + 4),a
	ld	hl,#_ioc_x_io
	call	_ioc_io_rx
	push	af
	ld	a,(_ioc_x_token)
	call	_ioc_io_irq_restore
	pop	af
	or	a
	jr	z,ioc_x_received
	cp	#3			; marker scan exhausted
	jp	z,ioc_x_bad_frame
	cp	#5			; declared length out of range
	jp	z,ioc_x_bad_frame
	ld	a,#3
	ret

	; Phase 3 — Validate length/CRC/sequence/type before publishing reply.
ioc_x_received:
	; LEN within the command lane's bounds (the capture loop bounds it
	; too; repeated so the checks below cannot be fooled).
	ld	a,(_ioc_x_raw + 1)
	or	a
	jr	nz,ioc_x_bad_frame
	ld	a,(_ioc_x_raw)
	cp	#KOS_IOC_PACKET_FIXED_LEN
	jr	c,ioc_x_bad_frame
	cp	#KOS_IOC_PACKET_FIXED_LEN + KOS_IOC_CMD_MAX_DATA + 1
	jr	nc,ioc_x_bad_frame
	; CRC over LEN_LO through the last DATA byte.
	add	a,#2
	ld	e,a
	ld	hl,#_ioc_x_raw
	call	_ioc_crc16		; DE = CRC, HL = past the DATA
	ld	a,(hl)
	cp	d
	jr	nz,ioc_x_bad_crc
	inc	hl
	ld	a,(hl)
	cp	e
	jr	nz,ioc_x_bad_crc
	; The reply echoes this exchange's sequence.
	ld	hl,(_ioc_x_block)
	ld	bc,#7
	add	hl,bc
	ld	a,(_ioc_x_raw + 3)
	cp	(hl)
	jr	nz,ioc_x_bad_seq
	; Its TYPE is the request's with bit 7 set, or the unknown class.
	inc	hl
	inc	hl			; block + 9 = unknown
	ld	a,(_ioc_x_raw + 2)
	cp	(hl)
	jr	z,ioc_x_typed
	ld	hl,(_ioc_x_block)
	ld	a,(hl)
	or	#0x80
	ld	hl,#_ioc_x_raw + 2
	cp	(hl)
	jr	nz,ioc_x_bad_frame
ioc_x_typed:
	; Deliver TYPE STATUS LENGTH DATA, the rest of DATA zero.
	ld	hl,(_ioc_x_block)
	ld	bc,#5
	add	hl,bc
	ld	e,(hl)
	inc	hl
	ld	d,(hl)			; DE = reply frame
	ld	a,(_ioc_x_raw + 2)
	ld	(de),a
	inc	de
	ld	a,(_ioc_x_raw + 4)
	ld	(de),a
	inc	de
	ld	a,(_ioc_x_raw)
	sub	#KOS_IOC_PACKET_FIXED_LEN
	ld	(de),a			; LENGTH
	inc	de
	ld	c,a
	ld	b,#0
	ld	hl,#_ioc_x_raw + 5
	or	a
	jr	z,ioc_x_copied
	ldir
ioc_x_copied:
	; DE is past the copied DATA; zero to the field's end.
	ld	a,(_ioc_x_raw)
	sub	#KOS_IOC_PACKET_FIXED_LEN
	ld	c,a
	ld	a,#KOS_IOC_CMD_MAX_DATA
	sub	c
	jr	z,ioc_x_done
	ld	b,a
	xor	a
ioc_x_zero:
	ld	(de),a
	inc	de
	djnz	ioc_x_zero
	; Phase 4 — Restore transaction IFF before returning wire outcome.
ioc_x_done:
	xor	a
	ret
ioc_x_bad_frame:
	ld	a,#4
	ret
ioc_x_bad_crc:
	ld	a,#5
	ret
ioc_x_bad_seq:
	ld	a,#6
	ret

; ---------------------------------------------------------------------------
; Interrupt tokens (module-private; the kernel equivalents are not part of
; the driver API).  Standard Z80 pattern: LD A,I exposes IFF2 in P/V.
; ---------------------------------------------------------------------------

; ----------------------------------------------------------------------
; Routine: _ioc_io_irq_save_disable
; Purpose:
;   Capture caller IFF2 token and disable maskable interrupts.
; Entry:
;   Ordinary CALL on current mapped driver stack; no arguments. Foreground
;   caller owns token lifetime.
; Exit:
;   A=L=1 for sampled enabled state,0 otherwise. IFF is disabled on
;   return.
; Preserves:
;   BC, DE, H, IX, IY; alternate register sets untouched.
; Clobbers:
;   A, L, flags. Sampled P/V controls branch before INC L changes flags.
; Stack:
;   No SP switch; normal CALL/RET frame.
; Mapping:
;   No DAT operation; code and caller stack remain mapped.
; Interrupts:
;   Retry LD A,I up to three samples before DI/EI. EI precedes LD L so IRQ
;   may be accepted before final RET; enabled reader explicitly permits
;   this. Token is a sampled IFF2 state, not an atomic IRQ history.
;
; Implementation walkthrough:
;   1. Sample IFF2 up to three times before deciding saved token.
;   2. Change IFF only after sample, then materialize token without
;   altering sampled P/V.
; ----------------------------------------------------------------------
	; Phase 1 — Sample IFF2 up to three times before deciding saved token.
_ioc_io_irq_save_disable::
	; IFF2 is read up to three times: on the board an interrupt
	; accepted right after LD A,I makes that read report 0 (the
	; documented LD A,I behaviour), and the interrupt's own EI/RETI
	; makes the next read true.
	ld	a,i
	jp	pe,ioc_io_iff1
	ld	a,i
	jp	pe,ioc_io_iff1
	ld	a,i
	; Phase 2 — Change IFF only after sample, then materialize token without
	; altering sampled P/V.
ioc_io_iff1:
	di
	ld	l,#0
	jp	po,ioc_irq_was_off
	inc	l
ioc_irq_was_off:
	ld	a,l
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_irq_restore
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
_ioc_io_irq_restore::
	or	a
	; Phase 2 — Complete return with EI delay where selected; token
	; restoration owns no DAT state.
	ret	z
	ei
	ret

; ===========================================================================
; SIO1/A bulk lane (ports 30h/31h).
;
; Ported from the proven IOCBULK/IOCBULKW discipline of the deployed host
; transport.  The deployed pair bypasses bulk DATA CRC on both ends: the
; read path consumes the two trailer bytes and never compares them, while
; the write path still arms the SIO TX CRC generator and issues the
; terminating underrun so the wire/timing behavior stays identical.
; Marker, header, admission and state validation are never bypassed.
; ===========================================================================

; ----------------------------------------------------------------------
; Routine: _ioc_io_bulk_init
;
; Purpose:
;   Program bulk lane once.
; Entry:
;   Masked boot-owned SIO1/A channel and valid mapping.
; Exit:
;   Registers initialized, RX no-Hunt, TX/RTS idle; no result.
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
;   void ioc_io_bulk_init(void);
;     One-time SIO1/A programming: channel reset, WR1 interrupts/WAIT off,
;     External Sync x1, AAh fill on WR6/WR7, receiver enabled without Hunt,
;     transmitter disabled and RTS released.  Never called again: only a
;     channel reset, a receiver disable, or Enter Hunt ends character
;     assembly.
;
; ----------------------------------------------------------------------
_ioc_io_bulk_init::
	ld	a,#KOS_IOC_WR0_RESET_CHANNEL
	out	(KOS_SIO1A_CTRL),a

	ld	a,#KOS_SIO_WR_SELECT_WR1
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR1_INT_WAIT_OFF
	out	(KOS_SIO1A_CTRL),a

	ld	a,#KOS_SIO_WR_SELECT_WR4
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR4_EXTSYNC_X1
	out	(KOS_SIO1A_CTRL),a

	ld	a,#KOS_IOC_WR_SELECT_WR6
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_BULK_SYNC_FILL
	out	(KOS_SIO1A_CTRL),a

	ld	a,#KOS_IOC_WR_SELECT_WR7
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_BULK_SYNC_FILL
	out	(KOS_SIO1A_CTRL),a

	ld	a,#KOS_SIO_WR_SELECT_WR3
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR3_BULK_RX_NO_HUNT
	out	(KOS_SIO1A_CTRL),a

	ld	a,#KOS_SIO_WR_SELECT_WR5
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR5_BULK_IDLE
	out	(KOS_SIO1A_CTRL),a
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_bulk_read
;
; Purpose:
;   Receive one admitted bulk packet using singleton transport scratch.
; Entry:
;   HL valid block, len 1..512, writable payload and FIVE writable bytes
;   immediately before destination; caller supplies READY-authoritative
;   extent. Code, scratch and current driver stack stay mapped.
; Exit:
;   A0 captured/header published,1 timeout,3 marker-scan exhaustion,4 CTS
;   not released. Payload may already be partial; saved prefix restored on
;   ordinary success/failure cleanup. Trailer bytes consumed without DATA
;   CRC comparison.
; Clobbers:
;   AF, AF', BC, DE, HL. Alternate AF holds remaining full chunks; NMI
;   path must preserve it. IX/IY not used locally.
; Stack:
;   Current driver stack, no switch; prefix saved in serialized module
;   scratch, not caller ownership transfer.
; Mapping:
;   No local DAT writes, no reentry while module scratch live.
; Interrupts:
;   Helper captures entry IFF then DI through unpausable stream; every
;   ordinary cleanup restores token after RTS/prefix recovery. Optional
;   inline phase stamps are raw, consumer checks parity.
;
; Implementation walkthrough:
;   1. Preserve block pointer/IFF and five-byte destination prefix before lane access.
;   2. Receive marker and captured header under masked unpausable-stream lifetime.
;   3. Stream bounded payload, consume trailer and release RTS.
;   4. Publish header and restore borrowed prefix/IFF; all failures release/restore too.
; ----------------------------------------------------------------------
	; Phase 1 — Preserve block pointer/IFF and five-byte destination prefix
	; before lane access.
_ioc_io_bulk_read::
	; Preserve the block pointer before the IRQ helper: that helper
	; returns the token in A and L (the standard Z80 pattern), so it
	; clobbers HL.
	ld	(_ioc_bulk_block),hl
	call	_ioc_io_irq_save_disable
	ld	(_ioc_bulk_token),a
	ld	hl,(_ioc_bulk_block)

	; Copy the inputs into module scratch so the byte loops can use
	; every register.
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	inc	hl			; block + 2 = len low
	ld	(_ioc_bulk_buf),de
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	inc	hl			; block + 4 = hunt
	ld	(_ioc_bulk_len),de
	ld	a,(hl)
	ld	(_ioc_bulk_hunt),a

	; The header and the payload arrive as one stream with no gap the
	; three-byte FIFO could absorb, so they are captured as one: the
	; five header bytes land in the five bytes below the payload buffer,
	; which are saved here and put back once the header is copied out
	; (interrupts are masked throughout, so nothing else sees them).
	; The stream's counts are split here too, while nothing streams.
	ld	hl,#5
	add	hl,de
	ld	a,l
	ld	(_ioc_bulk_count),a
	ld	a,h
	ex	af,af'			; full chunks, preserved by the NMI
	ld	hl,(_ioc_bulk_buf)
	ld	de,#-5
	add	hl,de
	ld	(_ioc_bulk_dst),hl
	ld	de,#_ioc_bulk_save
	ld	bc,#5
	ldir

	; Clear the error latch without resetting the channel.
	ld	a,#KOS_IOC_WR0_RESET_ERROR
	out	(KOS_SIO1A_CTRL),a

	; Receiver: Hunt is used only until the first verified bulk packet.
	ld	a,#KOS_SIO_WR_SELECT_WR3
	out	(KOS_SIO1A_CTRL),a
	ld	a,(_ioc_bulk_hunt)
	or	a
	ld	a,#KOS_IOC_WR3_BULK_RX_NO_HUNT
	jr	z,ioc_br_wr3
	ld	a,#KOS_IOC_WR3_BULK_RX_HUNT
ioc_br_wr3:
	out	(KOS_SIO1A_CTRL),a

	; Drain at most the FIFO depth plus one stale full-duplex byte.
	; Unbounded, this races the reply and swallows its first byte; the
	; remainder is drained at the head of the next transfer.
	ld	b,#KOS_IOC_RX_DRAIN_LIMIT
ioc_br_drain:
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_RX_AVAILABLE
	jr	z,ioc_br_drained
	in	a,(KOS_SIO1A_DATA)
	djnz	ioc_br_drain
ioc_br_drained:

	; Tell the controller we are in the read loop.  It is blocked on
	; this; RTS is a held level, not an edge.
	ld	a,#0x05
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR5_BULK_RTS_ON
	out	(KOS_SIO1A_CTRL),a

	; RX admission.  Auto Enables is off, so /DCDA is a software level:
	; the controller asserts it, waits, and only then opens the clock
	; gate, so no bit can arrive before this poll succeeds.
	ld	bc,#IOC_ADMIT_POLLS
ioc_br_dcd_wait:
	ld	a,#KOS_IOC_WR0_RESET_EXT_STATUS
	out	(KOS_SIO1A_CTRL),a
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_DCD
	jr	nz,ioc_br_admitted
	dec	bc
	ld	a,b
	or	c
	jr	nz,ioc_br_dcd_wait
	jp	ioc_br_timeout
	; Phase 2 — Receive marker and captured header under masked
	; unpausable-stream lifetime.
ioc_br_admitted:
.if ioc_phase_build
	; The read-path instrument's admission stamp, in the shape every
	; stamp inside the receive has (see the note above and the byte
	; table in ioc.c): two raw counter INs moved through H and L (free
	; at every stamp point; B holds the marker scan's count) into the
	; table's two elapsed arrays.  80 T-states total, 15 between the two
	; counter reads, no call and no retry.
	; The negations are the table's own direction (a CTC counts down,
	; the elapsed bytes count up) and happen after both reads, so the
	; window in which the pair can tear stays those 15 T-states.
	; KFILE_PHASE_ADMIT = 4; elapsed_2 is KFILE_PHASE_COUNT = 10 bytes
	; after elapsed_1 (abi/kos/protocol.h, pinned by the host test).
	in	a,(KOS_CTC1_PORT)
	ld	h,a
	in	a,(KOS_CTC2_PORT)
	ld	l,a
	ld	a,h
	neg
	ld	(_ioc_phases + 4),a
	ld	a,l
	neg
	ld	(_ioc_phases + 10 + 4),a
.endif

	; Locate the complete A5 5A marker.  A trailing fill byte from the
	; preceding transaction can become FIFO-visible only under these
	; clocks, so the first visible byte is not necessarily a frame start.
	; The scan polls inline, like the header and payload loops: the
	; controller streams from admission on at the wire rate, and a
	; call per byte would leave the three-byte FIFO full before the
	; payload begins. DE bounds each marker byte's empty polls.
	ld	b,#KOS_IOC_BULK_SCAN_LIMIT
ioc_br_scan0:
	ld	de,#IOC_BYTE_POLLS
ioc_br_scan0_wait:
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_RX_AVAILABLE
	jr	nz,ioc_br_scan0_got
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_br_scan0_wait
	jp	ioc_br_timeout
ioc_br_scan0_got:
	in	a,(KOS_SIO1A_DATA)
	cp	#KOS_IOC_PACKET_SYNC0
	jr	z,ioc_br_scan1
	djnz	ioc_br_scan0
	jp	ioc_br_marker_fail
ioc_br_scan1:
.if ioc_phase_build
	; The marker stamp: same shape, KFILE_PHASE_FIRST = 5, taken when
	; the marker's first byte is in.  The six marker and header bytes
	; still to come leave the controller at its slower fixed-byte pace,
	; which gives the FIFO back these 80 T-states before the payload.
	in	a,(KOS_CTC1_PORT)
	ld	h,a
	in	a,(KOS_CTC2_PORT)
	ld	l,a
	ld	a,h
	neg
	ld	(_ioc_phases + 5),a
	ld	a,l
	neg
	ld	(_ioc_phases + 10 + 5),a
.endif
	ld	de,#IOC_BYTE_POLLS
ioc_br_scan1_wait:
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_RX_AVAILABLE
	jr	nz,ioc_br_scan1_got
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_br_scan1_wait
	jp	ioc_br_timeout
ioc_br_scan1_got:
	in	a,(KOS_SIO1A_DATA)
	cp	#KOS_IOC_PACKET_SYNC1
	jr	z,ioc_br_header
	cp	#KOS_IOC_PACKET_SYNC0
	jr	z,ioc_br_scan1		; overlapping A5 A5 5A
	djnz	ioc_br_scan0
	jp	ioc_br_marker_fail

ioc_br_header:
	; Header and payload: five bytes plus the admitted
	; (READY-authoritative) length, never a length taken from the wire.
	; B counts bytes, C is the data port, HL the destination.  A' holds
	; the remaining 256-byte chunks: the NMI handler uses only AF.
	ld	hl,(_ioc_bulk_dst)
	ld	c,#KOS_SIO1A_DATA
	ld	a,(_ioc_bulk_count)
	ld	b,a
	or	a
	jr	nz,ioc_br_poll
	; Phase 3 — Stream bounded payload, consume trailer and release RTS.
ioc_br_chunk:
	ex	af,af'
	or	a
	jp	z,ioc_br_trailer
	dec	a
	ex	af,af'
	; B is already zero after INI: the next chunk is 256 bytes.
ioc_br_poll:
	in	a,(KOS_SIO1A_CTRL)
	rra
	jr	nc,ioc_br_empty_start
ioc_br_got:
	ini
	jp	nz,ioc_br_poll
	jr	ioc_br_chunk
ioc_br_empty_start:
	ld	de,#IOC_BYTE_POLLS
ioc_br_empty:
	in	a,(KOS_SIO1A_CTRL)
	rra
	jr	c,ioc_br_got
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_br_empty
	jp	ioc_br_timeout

	; Two trailer bytes follow the payload.  The deployed pair bypasses
	; bulk DATA CRC: the bytes are consumed so the next transfer starts
	; clean, and deliberately never compared.
ioc_br_trailer:
.if ioc_phase_build
	; The payload-end stamp: same shape, KFILE_PHASE_LAST = 6.  The two
	; trailer bytes are still to come, so the FIFO holds what the
	; payload left plus these 88 T-states - well inside three bytes.
	in	a,(KOS_CTC1_PORT)
	ld	h,a
	in	a,(KOS_CTC2_PORT)
	ld	l,a
	ld	a,h
	neg
	ld	(_ioc_phases + 6),a
	ld	a,l
	neg
	ld	(_ioc_phases + 10 + 6),a
.endif
	call	ioc_bulk_get
	jp	c,ioc_br_timeout
	call	ioc_bulk_get
	jp	c,ioc_br_timeout

	; All bytes in: release RTS, then confirm the controller ended the
	; phase (it holds /CTSA for the duration of the transfer).
	call	ioc_bulk_rts_off
	ld	de,#IOC_BYTE_POLLS
ioc_br_cts_wait:
	ld	a,#KOS_IOC_WR0_RESET_EXT_STATUS
	out	(KOS_SIO1A_CTRL),a
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_CTS
	jr	z,ioc_br_ok
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_br_cts_wait
	call	ioc_br_unsave
	call	ioc_bulk_irq_restore
	ld	a,#4
	ret

	; Phase 4 — Publish header and restore borrowed prefix/IFF; all failures
	; release/restore too.
ioc_br_ok:
	; Publish the captured header for the C-side validation.
	ld	hl,(_ioc_bulk_block)
	ld	de,#5
	add	hl,de
	ex	de,hl
	ld	hl,(_ioc_bulk_dst)
	ld	bc,#5
	ldir
	call	ioc_br_unsave
	call	ioc_bulk_irq_restore
	xor	a
	ret

ioc_br_marker_fail:
	call	ioc_bulk_rts_off
	call	ioc_br_unsave
	call	ioc_bulk_irq_restore
	ld	a,#3
	ret

ioc_br_timeout:
	call	ioc_bulk_rts_off
	call	ioc_br_unsave
	call	ioc_bulk_irq_restore
	ld	a,#1
	ret

; ----------------------------------------------------------------------
; Routine: ioc_br_unsave
;
; Purpose:
;   Restore the five-byte bulk receive prefix borrowed below destination.
; Entry:
;   Singleton _ioc_bulk_save holds five saved bytes; _ioc_bulk_dst is
;   writable prefix start for current serialized transfer.
; Exit:
;   Copy exactly 5 bytes back; no error/result and payload bytes are not
;   restored.
; Clobbers:
;   HL/DE/BC and LDIR flags; A/IX/IY and alternate sets untouched
;   locally.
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
;   Put back the five bytes below the payload buffer the stream borrowed.
;
; ----------------------------------------------------------------------
ioc_br_unsave:
	ld	hl,#_ioc_bulk_save
	ld	de,(_ioc_bulk_dst)
	ld	bc,#5
	ldir
	ret

; ---------------------------------------------------------------------------
; uint8_t ioc_io_bulk_write(struct ioc_bulk_block *io);  HL = block.
;   Transmit one admitted bulk packet.  Interrupts are masked across the
;   unpausable stream and restored before the potentially long controller
;   commit wait; every exit restores the exact entry IFF.
;   Out: A = 0 sent and /CTSA deasserted, 1 bounded stall (RTS released),
;   2 sent but /CTSA never deasserted.  Clobbers AF, BC, DE, HL.
; ---------------------------------------------------------------------------
; ---------------------------------------------------------------------------
; uint8_t ioc_io_run_read(struct ioc_state *state);  HL = state.
;   The admitted bulk phase's packets, one per 512 bytes (only a run's
;   READY admits more than one): state->bulk.buf names the destination and
;   state->bulk.len the whole length on entry.  Each packet goes through
;   ioc_io_bulk_read and its captured header must be exactly the packet the
;   READY authorized - wire length, the armed response TYPE, the sequence
;   and a zero STATUS - before the next one; each verified packet proves
;   the lane's boundary (bulk_synced).  Out: A = 0, or the failed packet's
;   ioc_io_bulk_read code, or 3 for a header that does not match.  The
;   packets land back to back.  Clobbers AF, BC, DE, HL; IX is preserved.
;
; struct ioc_state offsets (pinned by the _Static_asserts in ioc.c):
IOC_ST_BULK_SYNCED = 2
IOC_ST_PHASE       = 4
IOC_ST_RECOVER     = 12
IOC_ST_RX_TYPE     = 10
IOC_ST_ADMIT_SEQ   = 11
IOC_ST_BULK        = 13		; struct ioc_bulk_block
IOC_ST_BUF         = 13
IOC_ST_LEN         = 15
IOC_ST_HUNT        = 17
IOC_ST_HEADER      = 18
IOC_RUN_PACKET     = 512	; KIOC_BULK_MAX
IOC_RUN_BAD_FRAME  = 3		; IOC_BULK_BAD_FRAME
; ----------------------------------------------------------------------
; Routine: _ioc_io_run_read
;
; Purpose:
;   Receive admitted run in packets of at most 512 bytes.
; Entry:
;   HL state with initialized remaining length/destination and READY
;   type/sequence; each destination has writable five-byte prefix.
; Exit:
;   A0 or packet error/header mismatch 3; partial payload remains. Advance
;   buffer/remaining and publish bulk_synced only after exact match.
; Clobbers:
;   AF/BC/DE/HL and AF' via bulk-read; IX saved/restored, IY untouched
;   locally.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   Packet helper saves/masks/restores entry IFF for each stream; no local
;   DI/EI.
;
; Implementation walkthrough:
;   1. Preserve IX and retain remaining run length.
;   2. Choose at most 512-byte packet and Hunt only before verified
;   boundary.
;   3. Receive packet before checking exact READY-bound
;   length/type/sequence/status.
;   4. Stop at first mismatch without undoing payload bytes already
;   stored.
; ----------------------------------------------------------------------
	; Phase 1 — Preserve IX and retain remaining run length.
_ioc_io_run_read::
	push	ix
	push	hl
	pop	ix
	ld	l,IOC_ST_LEN(ix)
	ld	h,IOC_ST_LEN+1(ix)
	; Phase 2 — Choose at most 512-byte packet and Hunt only before verified
	; boundary.
ioc_run_next:
	push	hl			; remaining
	ld	de,#IOC_RUN_PACKET
	or	a
	sbc	hl,de
	jr	nc,ioc_run_full
	add	hl,de			; the last packet: what remains
	jr	ioc_run_len
ioc_run_full:
	ex	de,hl
	; Phase 3 — Receive packet before checking exact READY-bound
	; length/type/sequence/status.
ioc_run_len:
	ld	IOC_ST_LEN(ix),l
	ld	IOC_ST_LEN+1(ix),h
	; Enter Hunt only until the first verified packet.
	ld	a,IOC_ST_BULK_SYNCED(ix)
	sub	#1
	ld	a,#0
	adc	a,a
	ld	IOC_ST_HUNT(ix),a
	push	ix
	pop	hl
	ld	de,#IOC_ST_BULK
	add	hl,de
	call	_ioc_io_bulk_read
	or	a
	jr	nz,ioc_run_fail
	ld	l,IOC_ST_LEN(ix)
	ld	h,IOC_ST_LEN+1(ix)
	ld	de,#KOS_IOC_PACKET_FIXED_LEN
	add	hl,de			; the wire length
	ld	a,IOC_ST_HEADER(ix)
	cp	l
	jr	nz,ioc_run_bad
	ld	a,IOC_ST_HEADER+1(ix)
	cp	h
	jr	nz,ioc_run_bad
	ld	a,IOC_ST_HEADER+2(ix)
	cp	IOC_ST_RX_TYPE(ix)
	jr	nz,ioc_run_bad
	ld	a,IOC_ST_HEADER+3(ix)
	cp	IOC_ST_ADMIT_SEQ(ix)
	jr	nz,ioc_run_bad
	ld	a,IOC_ST_HEADER+4(ix)
	or	a
	jr	nz,ioc_run_bad
	ld	IOC_ST_BULK_SYNCED(ix),#1
	; buf += n; remaining -= n
	ld	e,IOC_ST_LEN(ix)
	ld	d,IOC_ST_LEN+1(ix)
	ld	l,IOC_ST_BUF(ix)
	ld	h,IOC_ST_BUF+1(ix)
	add	hl,de
	ld	IOC_ST_BUF(ix),l
	ld	IOC_ST_BUF+1(ix),h
	pop	hl
	or	a
	sbc	hl,de
	jr	nz,ioc_run_next
	xor	a
	pop	ix
	ret
	; Phase 4 — Stop at first mismatch without undoing payload bytes already
	; stored.
ioc_run_bad:
	ld	a,#IOC_RUN_BAD_FRAME
ioc_run_fail:
	pop	hl
	pop	ix
	ret

; ----------------------------------------------------------------------
; Routine: _ioc_io_bulk_write
;
; Purpose: Transmit admitted bulk packet.
; Entry: HL nonnull bulk block with
; valid 1..512 source and prebuilt five-byte READY-bound header; singleton
; scratch and whole source stable.
; Exit: A0 sent/CTS released,1 stall,2
; commit-wait timeout.
; Clobbers: AF/BC/DE/HL; IX/IY and alternate registers untouched locally.
; Stack: ordinary mapped driver
; stack, no switch.
; Mapping: unchanged.
; Interrupts: preserve entry IFF, DI
; across unpausable stream, restore before controller commit wait and every
; failure. Storage success still requires DONE at C layer.
;
; Implementation walkthrough:
;   1. Preserve pointer/IFF before admitting masked streaming phase.
;   2. Send marker/header bound to READY before source payload.
;   3. Terminate stream and restore IFF before potentially long controller
;   commit wait.
;   4. Release RTS and restore saved IFF on bounded stall.
; ----------------------------------------------------------------------
	; Phase 1 — Preserve pointer/IFF before admitting masked streaming phase.
_ioc_io_bulk_write::
	; Preserve the block pointer before the IRQ helper: that helper
	; returns the token in A and L (the standard Z80 pattern), so it
	; clobbers HL.
	ld	(_ioc_bulk_block),hl
	call	_ioc_io_irq_save_disable
	ld	(_ioc_bulk_token),a
	ld	hl,(_ioc_bulk_block)

	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	inc	hl			; block + 2 = len low
	ld	(_ioc_bulk_buf),de
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(_ioc_bulk_len),de

	; Arm channel A for transmit without touching the persistent RX
	; boundary: WR3 C1 keeps the receiver enabled.  The full-duplex
	; idle bytes received while we send are drained by the next read.
	ld	a,#KOS_IOC_WR0_RESET_ERROR
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_SIO_WR_SELECT_WR3
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR3_BULK_TX
	out	(KOS_SIO1A_CTRL),a

	; Fill of its own (AAh), so a trailer byte is never mistaken for a
	; zeroed CRC register.
	ld	a,#KOS_IOC_WR_SELECT_WR6
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_BULK_SYNC_FILL
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR_SELECT_WR7
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_BULK_SYNC_FILL
	out	(KOS_SIO1A_CTRL),a

	; Transmitter enabled, RTS still off.
	ld	a,#0x05
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR5_BULK_RTS_OFF
	out	(KOS_SIO1A_CTRL),a

	; Arm the TX CRC generator before the first byte so its coverage is
	; the whole transmission; the sacrificial lead-in is inside it.
	ld	a,#KOS_IOC_WR0_RESET_TX_CRC
	out	(KOS_SIO1A_CTRL),a

	; Stage the lead-in BEFORE RTS.  RTS is the controller's "go":
	; whatever sits in the transmitter at that moment goes on the wire,
	; and an empty transmitter would emit fill first.
	ld	a,#KOS_IOC_BULK_LEADIN
	call	ioc_bulk_put
	jp	c,ioc_bw_stall

	; Grant.
	ld	a,#0x05
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR5_BULK_RTS_ON
	out	(KOS_SIO1A_CTRL),a

	; TX admission.  Auto Enables is off: /CTSA is sampled as a level
	; and the clock gate stays closed until the controller is ready.
	ld	de,#IOC_ADMIT_POLLS
ioc_bw_cts_wait:
	ld	a,#KOS_IOC_WR0_RESET_EXT_STATUS
	out	(KOS_SIO1A_CTRL),a
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_CTS
	jr	nz,ioc_bw_admitted
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_bw_cts_wait
	jp	ioc_bw_stall
ioc_bw_admitted:

	; Marker, then the five-byte header the C side built for this READY.
	ld	a,#KOS_IOC_PACKET_SYNC0
	call	ioc_bulk_put
	jp	c,ioc_bw_stall
	ld	a,#KOS_IOC_PACKET_SYNC1
	call	ioc_bulk_put
	jp	c,ioc_bw_stall
	ld	hl,(_ioc_bulk_block)
	ld	de,#5
	add	hl,de			; -> header[0]
	ld	b,#5
	; Phase 2 — Send marker/header bound to READY before source payload.
ioc_bw_header:
	ld	a,(hl)
	call	ioc_bulk_put
	jp	c,ioc_bw_stall
	inc	hl
	djnz	ioc_bw_header

	; Payload, OUTI-shaped, with a 56-T-state ready-byte budget.
	ld	hl,(_ioc_bulk_buf)
	ld	de,(_ioc_bulk_len)
	ld	a,d
	ld	b,e
	push	af
	ld	c,#KOS_SIO1A_DATA
	ld	de,#0
	ld	a,b
	or	a
	jp	nz,ioc_bw_poll
ioc_bw_chunk:
	pop	af
	or	a
	jp	z,ioc_bw_sent		; popped, not re-pushed: stack balanced
	dec	a
	push	af
	ld	b,#0
ioc_bw_poll:
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_TX_READY
	jr	nz,ioc_bw_got
	ld	de,#IOC_BYTE_POLLS
ioc_bw_empty:
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_TX_READY
	jr	nz,ioc_bw_got
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_bw_empty
	pop	af
	jp	ioc_bw_stall
ioc_bw_got:
	outi
	jp	nz,ioc_bw_poll
	jr	ioc_bw_chunk

	; Phase 3 — Terminate stream and restore IFF before potentially long
	; controller commit wait.
ioc_bw_sent:
	; The EOM reset is issued only now, after the final payload byte.
	; With the latch reset, an underrun makes the SIO send the
	; accumulated CRC in place of fill; issued earlier it would have
	; made the CTS-admission underrun emit the CRC.  Nothing may be
	; written to the data port after this.
	ld	a,#KOS_IOC_WR0_RESET_EOM
	out	(KOS_SIO1A_CTRL),a

	; Wait for the transmitter to run dry: RR0 D6 is the underrun flag
	; and marks the moment the CRC starts going out.
	ld	de,#IOC_BYTE_POLLS
ioc_bw_eom_wait:
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_TX_UNDERRUN
	jr	nz,ioc_bw_eom_done
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_bw_eom_wait
	jp	ioc_bw_stall
ioc_bw_eom_done:

	; Measured guard for the two CRC characters to clear the shift
	; register.  Counted, because RR1's All Sent reads "always 1" in
	; sync mode.  128 iterations is five times the requirement.
	ld	de,#KOS_IOC_BULK_UNDERRUN_GUARD
ioc_bw_crc_out:
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_bw_crc_out

	; Release RTS by disabling TX (which lets the CRC sequence
	; complete), then restore interrupts BEFORE the controller commit
	; wait: every byte is already out and this wait can span card
	; programming time, so it must not hold the machine masked.
	call	ioc_bulk_rts_off
	call	ioc_bulk_irq_restore
	ld	de,#0
ioc_bw_cts_out:
	ld	a,#KOS_IOC_WR0_RESET_EXT_STATUS
	out	(KOS_SIO1A_CTRL),a
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_CTS
	jr	z,ioc_bw_ok
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_bw_cts_out
	ld	a,#2
	ret
ioc_bw_ok:
	xor	a
	ret

	; Phase 4 — Release RTS and restore saved IFF on bounded stall.
ioc_bw_stall:
	call	ioc_bulk_rts_off
	call	ioc_bulk_irq_restore
	ld	a,#1
	ret

; ---------------------------------------------------------------------------
; Bulk-internal helpers.
; ---------------------------------------------------------------------------

; ----------------------------------------------------------------------
; Routine: ioc_bulk_rts_off
;
; Purpose:
;   Release bulk RTS by disabling SIO1/A transmitter.
; Entry:
;   Caller owns bulk lane and receiver synchronization state.
; Exit:
;   WR5 idle written; receiver boundary unchanged, no result.
; Clobbers:
;   A; other main/alternate registers untouched locally.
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
;   Release RTS on SIO1/A.  In External Sync an enabled transmitter streams
;   fill on underrun and may never satisfy transmit-empty, so releasing RTS
;   means disabling the transmitter.  WR5 does not touch the receiver or its
;   character boundary.
;
; ----------------------------------------------------------------------
ioc_bulk_rts_off:
	ld	a,#0x05
	out	(KOS_SIO1A_CTRL),a
	ld	a,#KOS_IOC_WR5_BULK_IDLE
	out	(KOS_SIO1A_CTRL),a
	ret

; ----------------------------------------------------------------------
; Routine: ioc_bulk_put
;
; Purpose:
;   Send one bulk byte with bounded TX-ready wait.
; Entry:
;   A=byte; caller owns admitted lane and already established IRQ policy.
; Exit:
;   Carry set timeout, else clear and byte written. No controller storage
;   acknowledgment.
; Clobbers:
;   AF,DE; BC/HL preserved by local code, IX/IY/alternate sets untouched.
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
;   In: A = byte.  Out: carry set on the bounded timeout.  Clobbers AF, DE;
;   preserves BC and HL.
;
; ----------------------------------------------------------------------
ioc_bulk_put:
	push	bc
	ld	c,a
	ld	de,#IOC_BYTE_POLLS
ioc_bput_wait:
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_TX_READY
	jr	nz,ioc_bput_ready
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_bput_wait
	pop	bc
	scf
	ret
ioc_bput_ready:
	ld	a,c
	out	(KOS_SIO1A_DATA),a
	pop	bc
	or	a
	ret

; ----------------------------------------------------------------------
; Routine: ioc_bulk_get
;
; Purpose:
;   Read one bulk byte with bounded RX-ready wait.
; Entry:
;   Caller owns admitted lane and IRQ policy.
; Exit:
;   Carry set timeout, else clear and A=received byte.
; Clobbers:
;   AF,DE; BC/HL/IX/IY/alternate sets untouched locally.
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
;   Out: carry set on the bounded timeout; else A = received byte.
;   Clobbers AF, DE.
;
; ----------------------------------------------------------------------
ioc_bulk_get:
	ld	de,#IOC_BYTE_POLLS
ioc_bget_wait:
	in	a,(KOS_SIO1A_CTRL)
	and	#KOS_SIO_RR0_RX_AVAILABLE
	jr	nz,ioc_bget_ready
	dec	de
	ld	a,d
	or	e
	jr	nz,ioc_bget_wait
	scf
	ret
ioc_bget_ready:
	in	a,(KOS_SIO1A_DATA)
	or	a
	ret

; ----------------------------------------------------------------------
; Routine: ioc_bulk_irq_restore
;
; Purpose:
;   Restore IRQ-enable token for current serialized bulk operation.
; Entry:
;   _ioc_bulk_token saved by matching save-disable helper; IRQs masked.
; Exit:
;   Token 0 leaves masked state, nonzero EI/RET via restore helper; no
;   value.
; Clobbers:
;   A/flags, other registers unchanged locally.
; Stack:
;   Current mapped driver stack, normal CALL/RET; no SP switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   Tail-calls token restore; zero token does not issue DI, matching entry
;   precondition supplies it.
;
;
; Algorithm details:
;   Restore the exact entry IFF for a bulk transfer (token in module
;   scratch) and return to the caller of the bulk routine.
;
; ----------------------------------------------------------------------
ioc_bulk_irq_restore:
	ld	a,(_ioc_bulk_token)
	jp	_ioc_io_irq_restore

; ---------------------------------------------------------------------------
; int16_t ioc_driver_rt(struct kos_ipc_frame *frame);  HL = frame, DE = result.
;   The RT clock's operations (abi/kos/protocol.h):
;     KIOC_OP_RT_CLOCK  arg1 = rate Hz (0 stops), arg0 = the lane gap in
;                       microseconds (0: the controller's KIOC_RT_GAP_US);
;                       payload[0] = guard microseconds (0: default);
;                       only while `/dev/rtclock`
;                       is held.  The frame becomes a CMD_RT_CLOCK request
;                       for ioc_driver_command; an older controller's
;                       other reply class is -KOS_ENOTSUP, a refused rate
;                       (non-zero status) -KOS_EINVAL.
;     KOS_OP_ACQUIRE    object KIOC_RT_OBJECT only: one holder.
;     KOS_OP_RELEASE    the exclusive hold of KIOC_RT_OBJECT ending (an
;                       unbind or the holder's exit) stops the clock.
;   Anything else is -KOS_EINVAL.  The frame: op 0, flags 1, desc 2,
;   arg0 3, arg1 4-5, payload 6- (abi/kos/ipc.h).
; ---------------------------------------------------------------------------
IOC_RT_OP_CLOCK   = 7             ; KIOC_OP_RT_CLOCK
IOC_RT_OP_ACQUIRE = 0xFE          ; KOS_OP_ACQUIRE
IOC_RT_OP_RELEASE = 0xFF          ; KOS_OP_RELEASE
IOC_RT_OBJECT     = 1             ; KIOC_RT_OBJECT
IOC_RT_CMD        = 0x50          ; IOC_CMD_RT_CLOCK
IOC_RT_RSP        = 0xD0          ; IOC_RSP_RT_CLOCK
IOC_RT_EINVAL     = 0xFFFE        ; -KOS_EINVAL
IOC_RT_EBUSY      = 0xFFFC        ; -KOS_EBUSY
IOC_RT_ENOTSUP    = 0xFFF9        ; -KOS_ENOTSUP

; ----------------------------------------------------------------------
; Routine: _ioc_driver_rt
;
; Purpose:
;   Serve RT clock/exclusive lifecycle.
; Entry:
;   HL visible frame; singleton hold serialized.
; Exit:
;   DE 0, EINVAL wrong object/op/rate/status, EBUSY duplicate hold, ENOTSUP
;   unsupported reply or transport error. RELEASE clears hold before stop
;   and does not roll back on failure.
; Clobbers:
;   AF/BC/DE/HL and command callback caller-saved registers.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; command helper owns transaction masking/restoration.
;
; Implementation walkthrough:
;   1. Decode clock/acquire/release before changing singleton hold.
;   2. Require hold and capture rate/gap/guard from caller frame.
;   3. Rewrite frame and issue command; map transport/type/controller
;   status separately.
; ----------------------------------------------------------------------
	; Phase 1 — Decode clock/acquire/release before changing singleton hold.
_ioc_driver_rt::
	ld	a,(hl)
	cp	#IOC_RT_OP_CLOCK
	jr	z,ioc_rt_clock
	inc	hl
	inc	hl
	inc	hl
	cp	#IOC_RT_OP_ACQUIRE
	jr	z,ioc_rt_acquire
	cp	#IOC_RT_OP_RELEASE
	jr	nz,ioc_rt_einval
	; RELEASE: arg0 = the object, arg1 = 1 for the exclusive handle.
	ld	a,(hl)
	cp	#IOC_RT_OBJECT
	jr	nz,ioc_rt_zero
	inc	hl
	ld	a,(hl)
	or	a
	jr	z,ioc_rt_zero
	dec	hl
	dec	hl
	dec	hl
	dec	hl			; the frame again
	xor	a
	ld	(_ioc_rt_held),a
	ld	de,#0			; rate 0: stop
	ld	b,d			; gap 0
	ld	c,d			; guard 0
	jr	ioc_rt_send
ioc_rt_acquire:
	ld	a,(hl)
	cp	#IOC_RT_OBJECT
	jr	nz,ioc_rt_einval
	ld	a,(_ioc_rt_held)
	or	a
	ld	de,#IOC_RT_EBUSY
	ret	nz
	inc	a
	ld	(_ioc_rt_held),a
ioc_rt_zero:
	ld	de,#0
	ret
ioc_rt_einval:
	ld	de,#IOC_RT_EINVAL
	ret
	; Phase 2 — Require hold and capture rate/gap/guard from caller frame.
ioc_rt_clock:
	ld	a,(_ioc_rt_held)
	or	a
	jr	z,ioc_rt_einval
	push	hl
	ld	de,#3
	add	hl,de
	ld	b,(hl)			; B = arg0, the lane gap (0: default)
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)			; DE = arg1, the rate
	inc	hl
	ld	c,(hl)			; payload[0]: optional guard (0: default)
	pop	hl
	; HL = frame, DE = rate, B = gap: the CMD_RT_CLOCK request in the frame.
	; Phase 3 — Rewrite frame and issue command; map transport/type/controller
	; status separately.
ioc_rt_send:
	push	hl
	inc	hl
	inc	hl
	inc	hl
	ld	(hl),#IOC_RT_CMD	; arg0: the request type
	inc	hl
	ld	(hl),#4			; arg1: four DATA bytes
	inc	hl
	ld	(hl),#0
	inc	hl
	ld	(hl),e			; payload: rate low, high, gap
	inc	hl
	ld	(hl),d
	inc	hl
	ld	(hl),b
	inc	hl
	ld	(hl),c
	pop	hl
	push	hl
	call	_ioc_driver_command
	pop	hl
	bit	7,d
	ret	nz			; a transport error passes through
	inc	hl
	inc	hl
	inc	hl
	ld	a,(hl)			; arg0: the reply type
	cp	#IOC_RT_RSP
	ld	de,#IOC_RT_ENOTSUP
	ret	nz
	ld	de,#5
	add	hl,de
	ld	a,(hl)			; payload[2]: the reply status
	or	a
	ld	de,#0
	ret	z
	ld	de,#IOC_RT_EINVAL
	ret

; ---------------------------------------------------------------------------
; int16_t ioc_driver_command_read(struct kos_ipc_frame *frame);  HL = frame.
;   KIOC_OP_COMMAND_READ (ioc_proto.c has the contract): the request's
;   DATA 2-5 are kept before the reply reuses the payload's head (the
;   capacity, payload[20..21], and the buffer word, payload[22..23], stay
;   in the frame); the command; then, before the first payload byte is stored, the admitted
;   length must fit the capacity, the READY's DATA 4-7 (the staged reply
;   frame's bytes 7-10) must echo the kept DATA 2-5, and the buffer must
;   lie in the hot tier or inside the live borrow in the OUT direction
;   (the driver API's `borrowed`).  A refusal abandons the admitted phase
;   (IDLE, and the link recovers before the next command) and
;   answers -KOS_EINVAL.  Out: DE = the bulk length, 0 when nothing was
;   admitted, or a negative error.  IX is preserved.  No masking here: the
;   receive masks per packet (ioc_io_bulk_read).
; ---------------------------------------------------------------------------
IOC_CR_CAPACITY  = 20             ; KIOC_COMMAND_READ_CAPACITY
IOC_CR_BUFFER    = 22             ; KIOC_COMMAND_READ_BUFFER
IOC_CR_ECHO      = 2              ; request DATA 2-5 (the FS2 offset)
IOC_CR_READY_OFF = 3 + 4          ; reply frame: TYPE STATUS LENGTH, DATA 4
IOC_CR_BORROWED  = 34             ; struct driver_api `borrowed`
IOC_CR_OUT       = 1              ; KOS_IPC_DESC_OUT
IOC_CR_EINVAL    = 0xFFFE         ; -KOS_EINVAL

; ----------------------------------------------------------------------
; Routine: _ioc_driver_command_read
;
; Purpose:
;   Combine command READY admission and bulk receive.
; Entry:
;   HL frame, request<=20 bytes, capacity and direct hot/live OUT-borrow
;   extent; descriptor stable across call.
; Exit:
;   DE length,0 without admission or negative error. Check capacity/echo
;   before receiving; refusal clears phase and sets recovery. Payload may
;   be partial after receive failure.
; Clobbers:
;   AF/BC/DE/HL and callback caller-saved registers; IX saved/restored,
;   AF' clobbered through bulk receive.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; command and per-packet bulk helpers preserve entry
;   IFF.
;
; Implementation walkthrough:
;   1. Capture request echo before command overwrites reply payload.
;   2. Check admitted capacity and exact offset echo before destination
;   use.
;   3. Validate live OUT borrow when hot-range direct path is unavailable.
;   4. Receive only after admission; refusal abandons phase and requires
;   recovery.
; ----------------------------------------------------------------------
	; Phase 1 — Capture request echo before command overwrites reply payload.
_ioc_driver_command_read::
	push	ix
	push	hl
	pop	ix			; IX = the frame
	ld	a,5 (ix)		; arg1 high: the request length
	or	a
	jp	nz,ioc_cr_einval
	ld	a,4 (ix)
	cp	#IOC_CR_CAPACITY + 1
	jp	nc,ioc_cr_einval
	ld	de,#6 + IOC_CR_ECHO
	add	hl,de
	ld	de,#ioc_cr_keep
	ld	bc,#4
	ldir				; the request's DATA 2-5
	push	ix
	pop	hl
	call	_ioc_driver_command
	ld	a,d
	or	e
	jp	nz,ioc_cr_out		; a transport error passes through
	ld	hl,#_ioc_state
	call	_ioc_admitted_read
	ld	a,d
	or	e
	jr	z,ioc_cr_out		; no bulk phase: 0
	ld	(ioc_cr_len),de
	ld	l,6 + IOC_CR_CAPACITY (ix)
	ld	h,6 + IOC_CR_CAPACITY + 1 (ix)
	or	a
	sbc	hl,de
	jr	c,ioc_cr_refuse		; more than the capacity
	ld	hl,(_ioc_reply_address)
	ld	bc,#IOC_CR_READY_OFF
	add	hl,bc
	ld	de,#ioc_cr_keep
	ld	b,#4
	; Phase 2 — Check admitted capacity and exact offset echo before
	; destination use.
ioc_cr_echo:
	ld	a,(de)
	cp	(hl)
	jr	nz,ioc_cr_refuse	; another offset than the request's
	inc	hl
	inc	de
	djnz	ioc_cr_echo
	ld	l,6 + IOC_CR_BUFFER (ix)
	ld	h,6 + IOC_CR_BUFFER + 1 (ix)
	ld	de,(ioc_cr_len)
	ld	a,h
	cp	#0x60
	jr	c,ioc_cr_lent		; below the hot tier
	add	hl,de
	dec	hl			; the last byte
	jr	c,ioc_cr_lent
	ld	a,h
	cp	#0xE0
	jr	c,ioc_cr_receive	; inside 6000h-DFFFh
	; Phase 3 — Validate live OUT borrow when hot-range direct path is
	; unavailable.
ioc_cr_lent:
	ld	hl,(_ioc_api)
	ld	bc,#IOC_CR_BORROWED
	add	hl,bc
	ld	c,(hl)
	inc	hl
	ld	b,(hl)
	ld	a,#IOC_CR_OUT
	push	af
	inc	sp
	ld	l,6 + IOC_CR_BUFFER (ix)
	ld	h,6 + IOC_CR_BUFFER + 1 (ix)
	ld	de,(ioc_cr_len)
	call	ioc_cr_call_bc		; borrowed(buffer, length, OUT)
	ld	a,d
	or	e
	jr	z,ioc_cr_refuse
	; Phase 4 — Receive only after admission; refusal abandons phase and
	; requires recovery.
ioc_cr_receive:
	ld	hl,(ioc_cr_len)
	push	hl
	ld	e,6 + IOC_CR_BUFFER (ix)
	ld	d,6 + IOC_CR_BUFFER + 1 (ix)
	ld	hl,#_ioc_state
	call	_ioc_bulk_read
	ld	a,d
	or	e
	jr	nz,ioc_cr_out		; KIOC_OK is 0; an error passes through
	ld	de,(ioc_cr_len)
	jr	ioc_cr_out
ioc_cr_refuse:
	; Abandon the admitted phase unreceived: IDLE, and the whole-link
	; recovery before the next command (the controller is mid-phase).
	xor	a
	ld	(_ioc_state + IOC_ST_PHASE),a
	inc	a
	ld	(_ioc_state + IOC_ST_RECOVER),a
ioc_cr_einval:
	ld	de,#IOC_CR_EINVAL
ioc_cr_out:
	pop	ix
	ret
; ----------------------------------------------------------------------
; Routine: ioc_cr_call_bc
;
; Purpose:
;   Call borrowed callback indirectly.
; Entry:
;   BC executable target, callback arguments in registers/stack.
; Exit:
;   Callback result; returns to helper caller.
; Clobbers:
;   Callback contract; push/RET itself changes no registers/flags.
; Stack:
;   Push target then RET into it; original CALL return remains for
;   callback.
; Mapping:
;   No local DAT change; caller owns target/argument mapping lifetime.
; Interrupts:
;   No local DI/EI; callback contract applies.
; ----------------------------------------------------------------------
ioc_cr_call_bc:
	push	bc
	ret

; ---------------------------------------------------------------------------
; Bulk-transport scratch.  Module BSS (_DATA): zeroed by the loader and
; relocated with the module image.  Single IOC instance, single foreground
; transfer, so these are not re-entrant by design (the C busy guard and the
; admission state serialize every operation).
; ---------------------------------------------------------------------------
	.area _DRIVER_IO
; The command exchange's scratch: its block pointer, the request length,
; the entry IFF, the transmit/receive block and the two wire frames
; (markers + LEN + header + DATA + CRC: 35 bytes).
_ioc_x_block:		.ds 2
_ioc_x_length:		.ds 1
_ioc_x_token:		.ds 1
_ioc_x_io:		.ds 5
_ioc_x_packet:		.ds 2 + 2 + KOS_IOC_PACKET_FIXED_LEN + KOS_IOC_CMD_MAX_DATA + KOS_IOC_PACKET_CRC_BYTES
_ioc_x_raw:		.ds 2 + KOS_IOC_PACKET_FIXED_LEN + KOS_IOC_CMD_MAX_DATA + KOS_IOC_PACKET_CRC_BYTES
_ioc_bulk_block:	.ds 2
_ioc_bulk_buf:		.ds 2
_ioc_bulk_len:		.ds 2
_ioc_bulk_count:	.ds 1
_ioc_bulk_dst:		.ds 2
_ioc_bulk_save:		.ds 5
_ioc_rt_held:		.ds 1		; `/dev/rtclock` held
_ioc_bulk_hunt:		.ds 1
_ioc_bulk_token:	.ds 1
; COMMAND_READ's kept request DATA 2-5 and the admitted length.
ioc_cr_keep:		.ds 4
ioc_cr_len:		.ds 2
