; joy_read.asm: native SDK entry contracts and ordered implementation below.

	.module joy_read
	.globl _joy_read
	.globl _joy_port

JOY_IDLE = 0x7F

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _joy_read
; Purpose:
;   Read cached JOY port selected by actual handle low nibble.
; Entry:
;   HL=actual live joy_open handle; singleton cache valid.
; Exit:
;   A=raw pad byte, or7Fh for cached port0.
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
;   Indexes ONLY low4bits: unrelated integers can alias live cache. BC high
;   byte survives; no syscall, mapping or IRQ change.
; ----------------------------------------------------------------------
_joy_read::
	ld	a,l
	and	#0x0F
	ld	e,a
	ld	d,#0
	ld	hl,#_joy_port
	add	hl,de			; HL = &joy_port[handle & 15]
	ld	c,(hl)
	ld	a,#JOY_IDLE
	inc	c
	dec	c
	ret	z			; not a joy_open handle
	in	a,(c)
	ret
