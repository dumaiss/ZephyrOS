; idle_halt.asm: native SDK entry contracts and ordered implementation below.

	.module idle_halt
	.globl _kos_idle_halt

	.area _CODE

IDLE_NO_SOURCE = 0xFF                   ; KOS_IRQ_NO_SOURCE

; ----------------------------------------------------------------------
; Routine: _kos_idle_halt
; Purpose:
;   Wait through NMI-only HALT wakes for a maskable IRQ when IFF is enabled.
; Entry:
;   HL=common writable IRQ-last-source byte; future IRQ source guaranteed by
;   caller.
; Exit:
;   Return when masked or after IRQ wrote source byte; NMI-only wake halts
;   again.
; Clobbers:
;   AF
; Stack:
;   Caller return remains on unchanged stack; IRQ/NMI use interrupted stack
;   under nucleus contract.
; Mapping:
;   Code, referenced data and stack must be visible in current process
;   mapping; no local DAT writes.
; Interrupts:
;   Samples IFF2 up to three times; masked entry returns. HALT repeats after
;   NMI-only wake. No local DI/EI, future maskable IRQ is caller obligation.
; Invariants:
;   IFF2 sampled up to three times for LD A,I race. No DI/EI or SP switch;
;   caller IRQ state retained. A IRQ between sentinel store/HALT delays until
;   another IRQ; no bounded latency.
; Implementation walkthrough:
;   1. Sample IFF2 up to three times; return if disabled rather than HALT
;   forever.
;   2. Mark no IRQ before HALT; an intervening IRQ may defer wake to
;   following IRQ.
;   3. Repeat after NMI-only wake until IRQ changes last-source marker.
; ----------------------------------------------------------------------
	; Phase 3 — Repeat after NMI-only wake until IRQ changes last-source
	; marker.
_kos_idle_halt::
	; Phase 1 — Sample IFF2 up to three times; return if disabled rather than
	; HALT forever.
	ld	a,i
	jp	pe,idle_halt
	ld	a,i
	jp	pe,idle_halt
	ld	a,i
	ret	po
idle_halt:
	; An interrupt between the store and the HALT only makes this wait
	; run to the next one.
	; Phase 2 — Mark no IRQ before HALT; an intervening IRQ may defer wake to
	; following IRQ.
	ld	(hl),#IDLE_NO_SOURCE
idle_wait:
	halt
	ld	a,(hl)
	inc	a
	jr	z,idle_wait		; an NMI's wake: no interrupt yet
	ret
