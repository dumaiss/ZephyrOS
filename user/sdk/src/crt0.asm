; crt0.asm: native SDK entry contracts and ordered implementation below.

	.module kos_crt0

	.globl kos_entry
	.globl _main
	.globl _splitargs
	.globl _exit
	.globl _kos_startup_block
	.ifdef	KOS_SEG_START
	.globl	kos_seg_start
	.endif

	.area _CODE

; ----------------------------------------------------------------------
; Routine: kos_entry
; Purpose:
;   Copy startup tail, initialize segment support, call C main and terminate.
; Entry:
;   HL=startup block0080h; valid process stack, zeroed program BSS, permanent
;   code/data.
; Exit:
;   Nonreturning exit after main; malformed startup gives empty tail.
; Clobbers:
;   AF, BC, DE, HL, IY via called code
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
;   Copy raw tail before first syscall; clamp argc16 after splitter total
;   count. argv has no sentinel. Segment hook initializes CODE caches before
;   main. No local stack switch; uses supplied permanent stack.
; Implementation walkthrough:
;   1. Save raw startup pointer and validate version/length before copying
;   tail.
;   2. Copy bounded raw bytes to permanent program BSS before any crossing.
;   3. Initialize CODE cache hook after tail is safe, before main can call
;   segments.
;   4. Split tail into16pointer slots, then clamp total argc to stored
;   capacity.
;   5. Call main using owned argument copy, then attempt flush/exit; trap
;   unexpected return.
; ----------------------------------------------------------------------
kos_entry::
	; Phase 1 — Save raw startup pointer and validate version/length before
	; copying tail.
	ld	(_kos_startup_block),hl
	; Validate version and length; anything unexpected yields an empty
	; command line instead of reading past the block.
	ld	de,#_kos_tail_buffer
	ld	a,(hl)
	cp	#0x01
	jr	nz,003$
	inc	hl
	ld	a,(hl)
	cp	#126			; > KOS_STARTUP_TAIL_MAX (125)
	jr	nc,003$
	inc	hl
	; Copy tail_length bytes (B) from the block to the program buffer,
	; then NUL-terminate it: page zero is only valid until the first
	; syscall, and argv must survive the calls main() makes.
	; Phase 2 — Copy bounded raw bytes to permanent program BSS before any
	; crossing.
	ld	b,a
001$:
	ld	a,b
	or	a
	jr	z,002$
	ld	a,(hl)
	ld	(de),a
	inc	hl
	inc	de
	dec	b
	jr	001$
002$:
	xor	a
	ld	(de),a
	jr	004$
003$:
	xor	a			; empty command line
	ld	(de),a
004$:
	; Phase 3 — Initialize CODE cache hook after tail is safe, before main can
	; call segments.
	.ifdef	KOS_SEG_START
	call	kos_seg_start		; no register is live here
	.endif
	ld	hl,#_kos_tail_buffer
	ld	(_kos_tail),hl
	; splitargs(tail, argv, KOS_ARGV_MAX): the third argument is a stack
	; argument on the SDCC Z80 and the callee pops it.
	; Phase 4 — Split tail into16pointer slots, then clamp total argc to stored
	; capacity.
	ld	hl,#16
	push	hl
	ld	hl,#_kos_tail_buffer
	; Phase 5 — Call main using owned argument copy, then attempt flush/exit;
	; trap unexpected return.
	ld	de,#_kos_argv
	call	_splitargs
	; DE = total word count; clamp argc to the stored capacity.
	ex	de,hl
	ld	a,h
	or	a
	jr	nz,005$
	ld	a,l
	cp	#16
	jr	c,006$
005$:
	ld	hl,#16
006$:
	ld	de,#_kos_argv
	call	_main
	; int main(...) returns the status in DE; SYS_EXIT takes HL.
	ex	de,hl
	call	_exit
	di
007$:
	halt
	jr	007$

; A program's constant data (its C sources compile with --constseg
; RCONST, mk/kos.mk) follows the code and precedes the BSS: in a placed
; program it is resident (architecture 7.2), so a pointer to it reaches
; it from every zone.
	.area _RCONST

	.area _DATA

; Bounded argv store, the tail copy and the tail pointer, zero-initialized
; by the EXE loader (the block is writable BSS, never an initializer).
_kos_tail::
	.ds	2
_kos_tail_buffer::
	.ds	127			; KOS_STARTUP_TAIL_MAX + 1
_kos_argv::
	.ds	32
