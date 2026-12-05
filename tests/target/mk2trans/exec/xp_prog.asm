; -----------------------------------------------------------------------------
; Executable-zone image: the program's permanent fragments (test-only;
; tests/test_mk2_transitions.py).  The tests point PC at a fragment, push a
; return where one is needed and run to its `_done` label.
; -----------------------------------------------------------------------------

	.module	xp_prog

	.globl	___sdcc_bcall_ehl
	.globl	_xv_anop, _bk_nop, b_bk_nop, _pk_nop, b_pk_nop
	.globl	_xv_a16

SYS_SUM = 0x01
SYS_EVENT_RETURN = 0x0E

	.area	_CODE

; The launch entry: SP = stack_top - 2 with the trap above it, HL = 0080h.
_xp_entry::
	ld	(_xp_entry_sp),sp
	ld	(_xp_entry_hl),hl
p_idle::
	jr	p_idle

; An entry that returns at once: the launch's trap takes it.
_xp_raw_return::
	ret

; Scenario calls return here.
p_done::
	jr	p_done

; RST 28h with the test's HL and DE.
p_rst::
	rst	0x28
p_rst_done::
	jr	p_rst_done

; RST 30h with the test's A and HL.
p_call::
	rst	0x30
p_call_done::
	jr	p_call_done

; The cost fragments: one call each, to an empty function.
p_dnop::
	call	_p_nop
p_dnop_done::
	jr	p_dnop_done
p_vnop::
	call	_xv_anop
p_vnop_done::
	jr	p_vnop_done
p_bnop::
	ld	e,#b_bk_nop
	ld	hl,#_bk_nop
	call	___sdcc_bcall_ehl
p_bnop_done::
	jr	p_bnop_done
p_pnop::
	ld	e,#b_pk_nop
	ld	hl,#_pk_nop
	call	___sdcc_bcall_ehl
p_pnop_done::
	jr	p_pnop_done
p_v16::
	ld	hl,#0x1000
	ld	de,#0x0234
	call	_xv_a16
p_v16_done::
	jr	p_v16_done

_p_nop::
	ret

; The event trampoline (the libkos one's shape): RETI lands here with
; BC = the handler, HL = the count, DE = missed; SP is the frame.  The
; handler is permanent code; it counts the events and makes a syscall.
p_trampoline::
	ld	de,#p_trampoline_back
	push	de
	push	bc
	ret
p_trampoline_back:
	ld	a,#SYS_EVENT_RETURN
	rst	0x30
p_handler::				; HL = count
	ld	de,(_xp_events)
	add	hl,de
	ld	(_xp_events),hl
	ld	hl,#_xp_event_block
	ld	a,#SYS_SUM
	rst	0x30
	ret

; unsigned int xp_sum(unsigned int *block): SYS_SUM from any zone.
_xp_sum::
	ld	a,#SYS_SUM
	rst	0x30
	ex	de,hl
	ret

	.area	_DATA
_xp_events::
	.ds	2
_xp_event_block::
	.ds	6
_xp_entry_sp::
	.ds	2
_xp_entry_hl::
	.ds	2
; The SDK's low-window scratch (user/sdk/src/runtime.asm _kos_scratch):
; kos_vcall_init builds its SEG_INFO blocks there.
_kos_scratch::
	.ds	16
