; KonaOS diagnostic port helpers in owning cold set.
; diag.c validates ports before these unchecked sdcccall(1) leaves.

	.module diag_io

	.globl _kos_diag_hw_in
	.globl _kos_diag_hw_out

	.area _WINDOW
; ----------------------------------------------------------------------
; Routine: _kos_diag_hw_in
; Purpose:
;   Sample caller-validated raw device port.
; Entry:
;   HL=stable two-byte request; port at +0, value unused. sdcccall(1).
; Exit:
;   A=input byte; flags follow Z80 IN (carry retained).
; Preserves:
;   HL/DE/IX/IY, alternate sets, SP and IFF.
; Clobbers:
;   AF/BC (B=0 ensures eight-bit port decoding).
; Stack:
;   CALL return word only; no temporary pushes or switch.
; Mapping:
;   Owning cold set selected; no DAT change. Request remains readable.
; Interrupts:
;   No DI/EI; serialized diagnostic caller owns device access.
; Errors:
;   None checked here. Caller rejects 00h..0Fh mapper aliases.
; Callers:
;   kos_diag_io_in; raw read can have device side effects.
; ----------------------------------------------------------------------
_kos_diag_hw_in::
	ld	c,(hl)			; port
	ld	b,#0x00			; 8-bit port -> 00pp
	in	a,(c)
	ret
; ----------------------------------------------------------------------
; Routine: _kos_diag_hw_out
; Purpose:
;   Write caller-validated device port.
; Entry:
;   HL=stable request, port at +0 and value at +1; sdcccall(1).
; Exit:
;   No result or device acknowledgment, HL advances to value byte.
; Preserves:
;   DE/IX/IY, alternate sets, flags, SP and IFF.
; Clobbers:
;   A/BC/HL; B=0 for eight-bit port decoding.
; Stack:
;   CALL return word only; no temporary pushes or switch.
; Mapping:
;   Owning cold set selected; request visible, no DAT change.
; Interrupts:
;   No DI/EI; caller serializes port/device ownership.
; Errors:
;   None checked; caller rejects mapper aliases 00h..0Fh.
; Callers:
;   kos_diag_io_out.
; ----------------------------------------------------------------------
_kos_diag_hw_out::
	ld	c,(hl)			; port
	inc	hl
	ld	a,(hl)			; value
	ld	b,#0x00			; 8-bit port -> 00pp
	out	(c),a
	ret
