; diaggate.asm: native SDK entry contracts and ordered implementation below.

	.module kos_diaggate

	.globl _diag_mem_read
	.globl _diag_mem_write
	.globl _diag_io_in
	.globl _diag_io_out
	.globl _diag_bank_info
	.globl _diag_system_info
	.globl _exe_runtime_error
	.globl _kos_scratch

SYS_DIAG_MEM_READ    = 0x28
SYS_DIAG_MEM_WRITE   = 0x29
SYS_DIAG_IO_IN       = 0x2A
SYS_DIAG_IO_OUT      = 0x2B
SYS_DIAG_BANK_INFO   = 0x2C
SYS_DIAG_SYSTEM_INFO = 0x2D

; The system-info record's size (abi/kos/diag.h's
; KOS_DIAG_SYSTEM_INFO_SIZE): the platform constants plus the interrupt
; executive's dispatch counters.  The scratch is 16 bytes, so the
; record's 13 bytes leave room for the caller's pointer above them.
DIAG_SYSTEM_INFO_SIZE = 13

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _diag_mem_read
; Purpose:
;   Marshal recovery byte read in current caller mapping.
; Entry:
;   HL=readable four-byte request, current caller mapping and valid stack.
; Exit:
;   DE=read byte/write0 or negative errno.
; Clobbers:
;   AF, BC, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI; RST30 restores caller saved map/IFF. Shared low-data
;   scratch/requests require serialized wrapper use.
; Invariants:
;   LDIR request to shared low scratch; Mk2 accepts bank0=current caller map
;   only, not legacy header max6.
; ----------------------------------------------------------------------
_diag_mem_read::
	ld	de,#_kos_scratch
	ld	bc,#4
	ldir
	ld	a,#SYS_DIAG_MEM_READ
	ld	hl,#_kos_scratch
	rst	0x30
	jp	c,_exe_runtime_error
	ex	de,hl
	ret

; ----------------------------------------------------------------------
; Routine: _diag_mem_write
; Purpose:
;   Marshal recovery byte write in current caller mapping.
; Entry:
;   HL=readable four-byte request, current caller mapping and valid stack.
; Exit:
;   DE=read byte/write0 or negative errno.
; Clobbers:
;   AF, BC, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI; RST30 restores caller saved map/IFF. Shared low-data
;   scratch/requests require serialized wrapper use.
; Invariants:
;   LDIR request to shared low scratch; Mk2 accepts bank0=current caller map
;   only, not legacy header max6.
; ----------------------------------------------------------------------
_diag_mem_write::
	ld	de,#_kos_scratch
	ld	bc,#4
	ldir
	ld	a,#SYS_DIAG_MEM_WRITE
	ld	hl,#_kos_scratch
	rst	0x30
	jp	c,_exe_runtime_error
	ex	de,hl
	ret

; ----------------------------------------------------------------------
; Routine: _diag_io_in
; Purpose:
;   Marshal recovery I/O port read.
; Entry:
;   HL=readable port request (one/two bytes).
; Exit:
;   DE=sampled byte/0 or negative errno.
; Clobbers:
;   AF, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI; RST30 restores caller saved map/IFF. Shared low-data
;   scratch/requests require serialized wrapper use.
; Invariants:
;   Stage request in shared scratch before RST30. Kernel rejects ports<10h;
;   accepted port effects are raw recovery access, no exclusive-device
;   validation.
; ----------------------------------------------------------------------
_diag_io_in::
	ld	a,(hl)
	ld	(_kos_scratch),a
	ld	a,#SYS_DIAG_IO_IN
	ld	hl,#_kos_scratch
	rst	0x30
	jp	c,_exe_runtime_error
	ex	de,hl
	ret

; ----------------------------------------------------------------------
; Routine: _diag_io_out
; Purpose:
;   Marshal recovery I/O port write.
; Entry:
;   HL=readable port request (one/two bytes).
; Exit:
;   DE=sampled byte/0 or negative errno.
; Clobbers:
;   AF, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI; RST30 restores caller saved map/IFF. Shared low-data
;   scratch/requests require serialized wrapper use.
; Invariants:
;   Stage request in shared scratch before RST30. Kernel rejects ports<10h;
;   accepted port effects are raw recovery access, no exclusive-device
;   validation.
; ----------------------------------------------------------------------
_diag_io_out::
	ld	a,(hl)
	ld	(_kos_scratch),a
	inc	hl
	ld	a,(hl)
	ld	(_kos_scratch+1),a
	ld	a,#SYS_DIAG_IO_OUT
	ld	hl,#_kos_scratch
	rst	0x30
	jp	c,_exe_runtime_error
	ex	de,hl
	ret

; ----------------------------------------------------------------------
; Routine: _diag_bank_info
; Purpose:
;   Copy Mk2 bank0/mask01 diagnostic compatibility result.
; Entry:
;   HL=writable two-byte output; no local pointer validation.
; Exit:
;   DE=2 or negative errno; output bank0/mask01 from Mk2.
; Clobbers:
;   AF, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI; RST30 restores caller saved map/IFF. Shared low-data
;   scratch/requests require serialized wrapper use.
; Invariants:
;   Save output pointer scratch+8. No argument block for query; compatibility
;   constants6/7F do not match implemented bank0/01.
; ----------------------------------------------------------------------
_diag_bank_info::
	ld	(_kos_scratch+8),hl
	ld	a,#SYS_DIAG_BANK_INFO
	ld	hl,#0x0000
	rst	0x30
	jp	c,_exe_runtime_error
	ld	de,(_kos_scratch+8)
	ld	a,l
	ld	(de),a			; bank
	inc	de
	ld	a,h
	ld	(de),a			; mask
	ld	de,#2
	ret

; ----------------------------------------------------------------------
; Routine: _diag_system_info
; Purpose:
;   Copy thirteen-byte system/IRQ snapshot without overwriting output-pointer
;   stash.
; Entry:
;   HL=writable13-byte output; valid permanent stack.
; Exit:
;   DE=13 or negative errno.
; Clobbers:
;   AF, BC, DE, HL
; Stack:
;   Uses caller CALL/return stack; no local stack selection. Local pushes and
;   callee cleanup are described in Entry/Exit and adjacent code.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   No local DI/EI; RST30 restores caller saved map/IFF. Shared low-data
;   scratch/requests require serialized wrapper use.
; Invariants:
;   Pointer stash scratch+14 is outside returned0..12. No local pointer
;   validation; singleton scratch requires serialized use.
; ----------------------------------------------------------------------
_diag_system_info::
	ld	(_kos_scratch+14),hl
	ld	a,#SYS_DIAG_SYSTEM_INFO
	ld	hl,#_kos_scratch
	rst	0x30
	jp	c,_exe_runtime_error
	ld	de,(_kos_scratch+14)
	ld	hl,#_kos_scratch
	ld	bc,#DIAG_SYSTEM_INFO_SIZE
	ldir
	ld	de,#DIAG_SYSTEM_INFO_SIZE
	ret
