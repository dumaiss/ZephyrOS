; The Z80 side of the core tests: start-up and the story backend's entry
; points.  The test stops at hb_read, hb_write and hb_page and performs
; them itself (they are never executed); hb_close and hb_dump are stops
; that return.
	.module target_rt
	.globl	_main, _hb_read, _hb_write, _hb_page, _hb_close, _hb_dump
	.globl	_hb_gen, _hb_scope, _start, ___sdcc_bcall_ehl

	.area	_CODE
_start::
	ld	sp,#0xFFF0
	call	_main
	halt
_hb_read::
	halt
_hb_write::
	halt
_hb_page::
	halt
_hb_close::
	ret
_hb_dump::
	ret

; The banked-call adapter: the routine HL with the cold code's view
; (COLD_VIEW in zvmcase.py) ENTERed over the 8000h zone, as the SDK's
; adapter shows a code segment; results in A, F and DE.
___sdcc_bcall_ehl::
	push	hl
	ld	hl,#0x0302
	rst	0x28
	ld	a,l
	pop	hl
	push	af			; the cookie
	call	1$
	push	af
	push	de
	ld	hl,#5
	add	hl,sp
	ld	l,(hl)
	ld	h,#4
	rst	0x28
	pop	de
	pop	af
	inc	sp
	inc	sp
	ret
1$:	jp	(hl)

	.area	_DATA
_hb_gen::	.ds	1
_hb_scope::	.ds	1
