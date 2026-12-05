; serial_io.asm: native SDK entry contracts and ordered implementation below.

	.module serial_io
	.globl _serial_rts
	.globl _serial_getc_wait
	.globl _serial_putc
	.globl _serial_write
	.globl _serial_data_port
	.globl _serial_ctrl_port

SERIAL_WR5_SELECT  = 0x05
SERIAL_WR5_RTS_ON  = 0xEA		; DTR, TX 8 bits, TX enable, RTS
SERIAL_WR5_RTS_OFF = 0xE8		; the same without RTS
SERIAL_RR0_TX_EMPTY = 0x04
; The receive poll below is 49 T-states, so 2041 polls are 10 ms at
; 10 MHz: one tick (SERIAL_TICKS_PER_SECOND = 100).
SERIAL_POLLS_PER_TICK = 2041

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _serial_rts
; Purpose:
;   Write holder-owned SIO WR5 with requested RTS level.
; Entry:
;   A=on/off; live exclusive cached serial ports.
; Exit:
;   No result; port0 returns without OUT.
; Clobbers:
;   AF, C, E
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI or IM instruction; called target/service may have its own
;   interrupt contract. Alternate registers are not locally touched.
; Invariants:
;   Select WR5 before writing value; TX/DTR stay enabled. No interrupt
;   masking, serialize register-select users.
; ----------------------------------------------------------------------
_serial_rts::
	ld	e,#SERIAL_WR5_RTS_OFF
	or	a
	jr	z,serial_rts_write
	ld	e,#SERIAL_WR5_RTS_ON
serial_rts_write:
	ld	a,(_serial_ctrl_port)
	or	a
	ret	z			; not held
	ld	c,a
	ld	a,#SERIAL_WR5_SELECT
	out	(c),a
	out	(c),e
	ret

; ----------------------------------------------------------------------
; Routine: _serial_getc_wait
; Purpose:
;   Poll holder-owned SIO for byte within bounded iteration budget.
; Entry:
;   HL=ticks, cached ports from live exclusive hold.
; Exit:
;   DE=byte0..255 orFFFFh on timeout/nohold.
; Clobbers:
;   AF, C, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI or IM instruction; called target/service may have its own
;   interrupt contract. Alternate registers are not locally touched.
; Invariants:
;   Initial poll then2041polls per nonzero tick; IRQ service lengthens
;   elapsed time. No syscall/DAT/IFF changes.
; ----------------------------------------------------------------------
_serial_getc_wait::
	ld	a,(_serial_ctrl_port)
	ld	c,a
	or	a
	jr	z,serial_getc_none	; not held
	in	a,(c)
	rrca
	jr	c,serial_getc_hit
	ld	a,h
	or	l
	jr	z,serial_getc_none	; 0 ticks: one check only
serial_getc_tick:
	ld	de,#SERIAL_POLLS_PER_TICK
serial_getc_poll:
	in	a,(c)			; 12
	rrca				;  4
	jr	c,serial_getc_hit	;  7
	dec	de			;  6
	ld	a,d			;  4
	or	e			;  4
	jr	nz,serial_getc_poll	; 12
	dec	hl
	ld	a,h
	or	l
	jr	nz,serial_getc_tick
serial_getc_none:
	ld	de,#0xFFFF
	ret
serial_getc_hit:
	ld	a,(_serial_data_port)
	ld	c,a
	in	e,(c)
	ld	d,#0
	ret

; ----------------------------------------------------------------------
; Routine: serial_tx
; Purpose:
;   Poll transmitter and emit B while preserving cursor/remaining count.
; Entry:
;   B=byte,cached ports valid or0disabled.
; Exit:
;   Carryclear after OUT,carryset on nohold/65536poll timeout; DE/HL
;   preserved.
; Clobbers:
;   AF, C
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI or IM instruction; called target/service may have its own
;   interrupt contract. Alternate registers are not locally touched.
; Invariants:
;   One temporary DEword across poll. No IRQ masking or mapping, byte B
;   preserved; live exclusive hold caller precondition.
; ----------------------------------------------------------------------
serial_tx:
	ld	a,(_serial_ctrl_port)
	ld	c,a
	or	a
	scf
	ret	z			; not held
	push	de
	ld	de,#0
serial_tx_poll:
	in	a,(c)
	and	#SERIAL_RR0_TX_EMPTY
	jr	nz,serial_tx_ready
	dec	de
	ld	a,d
	or	e
	jr	nz,serial_tx_poll
	pop	de
	scf
	ret
serial_tx_ready:
	pop	de
	ld	a,(_serial_data_port)
	ld	c,a
	out	(c),b
	or	a			; carry clear: sent
	ret

; ----------------------------------------------------------------------
; Routine: _serial_putc
; Purpose:
;   Send one byte through bounded TX polling.
; Entry:
;   A=byte,cached exclusive serial hold.
; Exit:
;   DE=0/-1 based on serial_tx carry.
; Clobbers:
;   AF, BC, DE
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI or IM instruction; called target/service may have its own
;   interrupt contract. Alternate registers are not locally touched.
; Invariants:
;   No SP switch, local IFF/mapping change; HL/IX/IY and alternate sets
;   untouched.
; ----------------------------------------------------------------------
_serial_putc::
	ld	b,a
	call	serial_tx
	ld	de,#0
	ret	nc
	dec	de
	ret

; ----------------------------------------------------------------------
; Routine: _serial_write
; Purpose:
;   Send buffer until complete or first TX refusal, reporting prefix count.
; Entry:
;   HL=readable buffer,DE=length,exclusive hold.
; Exit:
;   DE=sent count(bit pattern); stop first TX failure.
; Clobbers:
;   AF, BC, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI or IM instruction; called target/service may have its own
;   interrupt contract. Alternate registers are not locally touched.
; Invariants:
;   Push original length, serial_tx preserves cursor/remaining; pop/subtract
;   on every exit. Zero length no dereference; nonwrapping buffer required.
;   No IRQ/mapping change.
; ----------------------------------------------------------------------
_serial_write::
	push	de			; the length, for the count
serial_write_next:
	ld	a,d
	or	e
	jr	z,serial_write_done
	ld	b,(hl)
	call	serial_tx
	jr	c,serial_write_done
	inc	hl
	dec	de
	jr	serial_write_next
serial_write_done:
	pop	hl			; length - left = sent
	or	a
	sbc	hl,de
	ex	de,hl
	ret
