; -----------------------------------------------------------------------------
; libsnd: the PCM real-time handler (docs/snd-sdk.md section 12).
;
; The IO controller's RT clock runs this handler through the Z80's NMI at
; the stream's sample rate (kos/rt.h).  An NMI ignores DI, so no masked
; section of the system can hold a sample back; the handler can arrive in
; any mapping, so it and everything it touches live in the RT region of
; common memory, which the nucleus lends to the interrupt's owner:
;
;   F000h-FBFFh   the ring: 12 pages of 256 samples, or 8 (F000h-F7FFh)
;                 with the staging buffer at F800h-FBFFh when the program
;                 gives none
;   FC00h-FC0Fh   counters (below)
;   FC10h-        the handler, copied/patched by pcm_install during prepare
;
; The handler's time is the board's lane gap (rt_gap): the IO controller
; holds its lanes around every tick, so it is kept short.  Its own code
; holds the ring state - it must run at SND_PCM_RT_AT:
;   rd     the operand of its LD A,(nn): the next sample's address.  Only
;          the handler writes it; the foreground reads rd's high byte (one
;          byte: atomic).
;   wr     the operand of its CP n: the first page the foreground has not
;          filled.  Only the foreground writes it, after the page's bytes
;          are in place.
; It checks the ring only when a page ends: it moves to the next page
; unless that page is wr, and otherwise plays the page it finished again
; (an underrun, or after the stream's closing silence page, the drain),
; counting those pages.  The foreground fills at most 11 of the 12 pages
; and never writes the page rd names.
;
; Cost (T-states, the NMI acknowledge's 11 included): a sample 107, a
; sample that ends a page 175, or 197 when replaying a starved page; the lane gap must
; cover the page's end (SND_PCM_GAP_US).  It pushes only AF
; (within KOS_RT_STACK_MAX) and touches no other register.
; -----------------------------------------------------------------------------

	.module snd_pcm_rt

	.globl _snd_pcm_rt_image, _snd_pcm_rt_image_end
	.globl _snd_pcm_rt_rd, _snd_pcm_rt_out, _snd_pcm_rt_wr, _snd_pcm_rt_end

; Keep in step with snd_pcm.c.
SND_PCM_RT_AT   = 0xFC10        ; where the image runs
PCM_RD_LO       = SND_PCM_RT_AT + 2     ; rd: the LD A,(nn) operand
PCM_RD_HI       = SND_PCM_RT_AT + 3
PCM_REPLAY      = 0xFC04        ; byte: pages replayed, widened by foreground
PCM_RING_FIRST  = 0xF0          ; first ring page
PCM_RING_END    = 0xFC          ; exclusive: the state page (patched)

	.area _CODE

; Routine: _snd_pcm_rt_image
; Purpose: NMI handler copied/patched at FC10h by pcm_install during prepare. Entry: RT-owned
; common code/ring, consumer operand points to readable sample. Exit: sample OUT, next
; offset/page published or finished page replayed; AF preserved by push/pop, other registers
; untouched, RETN restores IFF2 semantics. No calls, DAT change or SP switch; local stack is one
; AF word beyond NMI frame. Foreground owns wr operand, handler owns rd; byte publication
; follows completed page bytes.
; Entry: NMI entry at installed FC10h; RT-owned common ring and patched consumer/producer/DAC
; operands are initialized.
; Exit: One sample is output, rd advances or finished page replays, RETN returns.
; Preserves: AF, BC, DE, HL, IX, IY and alternate registers.
; Clobbers: Only common consumer/replay memory and DAC output; caller registers restored.
; Stack: Existing NMI entry stack; pushes/pops one AF word, no CALL and no SP switch.
; Mapping: Installed handler, ring and operands are in common RT region; no DAT writes.
; Interrupts: NMI ignores DI; RETN restores IFF from IFF2. Handler does not execute DI/EI;
; foreground publishes wr only after complete sample page.
; Implementation walkthrough:
; 1. Preserve only AF on existing NMI stack.
; 2. Read current common sample and output through patched DAC instruction.
; 3. On low-byte wrap choose next page, wrap ring and compare producer boundary.
; 4. Replay finished page and increment replay byte when producer has no next page.
_snd_pcm_rt_image::
; Phase 1: Preserve only AF on existing NMI stack.
	push	af				; 11
; Phase 2: Read current common sample and output through patched DAC instruction.
; Routine: _snd_pcm_rt_rd
; Purpose: Patch location inside the NMI body: LD A,(nn) whose operand is the consumer pointer.
; Not independently callable; preceding push AF and following shared epilogue are required.
; pcm_install initializes operands, NMI updates them.
; Entry: Internal patch location; enter only through _snd_pcm_rt_image.
; Exit: Results and modified state follow Purpose; no independent error channel unless stated.
; Preserves: Only the complete NMI body guarantees register restoration.
; Clobbers: A/flags are intermediate values until owning epilogue restores AF.
; Stack: Part of owning NMI body after its AF save; reaches shared pop AF/RETN. Not a separate
; callable stack contract.
; Mapping: Patch offset inside common FC10h installed image; no DAT write.
; Interrupts: Shares owning NMI entry/RETN contract; no independent IFF transition.
_snd_pcm_rt_rd::
	ld	a,(0xF000)			; 13  rd: patched as it plays
; Routine: _snd_pcm_rt_out
; Purpose: Patch location inside the NMI body: OUT immediate DAC instruction after sample load.
; Not independently callable; A is loaded sample and caller context is already saved by image
; entry. Remaining offset/page logic returns through shared pop AF/RETN.
; Entry: Internal patch location; enter only through _snd_pcm_rt_image.
; Exit: Results and modified state follow Purpose; no independent error channel unless stated.
; Preserves: Only the complete NMI body guarantees register restoration.
; Clobbers: A/flags are intermediate values until owning epilogue restores AF.
; Stack: Part of owning NMI body after its AF save; reaches shared pop AF/RETN. Not a separate
; callable stack contract.
; Mapping: Patch offset inside common FC10h installed image; no DAT write.
; Interrupts: Shares owning NMI entry/RETN contract; no independent IFF transition.
; Implementation walkthrough:
; 1. Output sample already fetched by owning NMI entry.
; 2. Advance low operand and use shared ordinary-sample return.
; 3. Page-end branch checks ring bound/wr before shared AF restore/RETN.
_snd_pcm_rt_out::
; Phase 1: Output sample already fetched by owning NMI entry.
	out	(0xE4),a			; 11  the DAC port, patched at prepare
; Phase 2: Advance low operand and use shared ordinary-sample return.
	ld	a,(PCM_RD_LO)			; 13
	inc	a				; 4
	ld	(PCM_RD_LO),a			; 13
	jr	z,rt_page			; 7
	pop	af				; 10
	retn					; 14
; Phase 3: On low-byte wrap choose next page, wrap ring and compare producer boundary.
; Phase 3: Page-end branch checks ring bound/wr before shared AF restore/RETN.
rt_page:
	ld	a,(PCM_RD_HI)			; 13
	inc	a				; 4
; Routine: _snd_pcm_rt_end
; Purpose: Patch location inside the page-end branch: CP immediate exclusive ring end. Not
; independently callable; A is incremented next consumer page. Equality wraps toF0 before
; comparing foreground wr; no register preservation promise separate from image.
; Entry: Internal patch location; enter only through _snd_pcm_rt_image.
; Exit: Results and modified state follow Purpose; no independent error channel unless stated.
; Preserves: Only the complete NMI body guarantees register restoration.
; Clobbers: A/flags are intermediate values until owning epilogue restores AF.
; Stack: Part of owning NMI body after its AF save; reaches shared pop AF/RETN. Not a separate
; callable stack contract.
; Mapping: Patch offset inside common FC10h installed image; no DAT write.
; Interrupts: Shares owning NMI entry/RETN contract; no independent IFF transition.
_snd_pcm_rt_end::
	cp	#PCM_RING_END			; 7  the ring's end, patched at prepare
	jr	nz,rt_wr			; 12
	ld	a,#PCM_RING_FIRST
; Patch: _snd_pcm_rt_wr
; Exported CP immediate operand location within the owning NMI page-end path.
; Foreground writes its one-byte producer page only after page bytes complete;
; it is not an independently callable routine. Installed offset is derived by pcm_install.
_snd_pcm_rt_wr::
rt_wr:
	cp	#0				; 7  wr: the foreground's
	jr	z,rt_starved			; 7
	ld	(PCM_RD_HI),a			; 13
	pop	af				; 10
	retn					; 14
; Phase 4: Replay finished page and increment replay byte when producer has no next page.
rt_starved:
	ld	a,(PCM_REPLAY)
	inc	a
	ld	(PCM_REPLAY),a
	pop	af
	retn
_snd_pcm_rt_image_end::
