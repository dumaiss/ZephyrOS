; -----------------------------------------------------------------------------
; The IOC-FAT read path (iocfat.c): the command exchange with the IOC
; driver, the FS2 data transfer, the block-cache lookup, the read-ahead
; rings and the file read itself, hand-written because the read runs on
; every card access (with the real-time clock running, every T-state of it
; is time the sound ring drains) and its 32-bit work compiles several
; times as large.  sdcccall(1): an 8-bit first argument in A, a 16-bit one
; in HL, the second in L or DE, the rest on the stack, popped by the
; callee; int16 results leave in DE.  IX and IY are untouched.
;
; The rings: one per file handle slot, IOCFAT_RING_BLOCKS / 2 consecutive
; blocks of one file each, the two halves of iocfat_ring.  The ring of the
; handle reading is the current one (`_iocfat_ring_first` .. `_iocfat_ring
; _key`, 12 bytes); the other handle's is kept in rg_other, and rg_select
; exchanges the two when the reading handle changes, so every check here,
; in iocfat_cfile.asm and in iocfat.c addresses the current ring as fixed
; memory.  A write, a truncate, a cache drop and the directory staging drop
; both rings (iocfat_ring_drop); a close forgets its own
; (iocfat_ring_forget).
;
; struct iocfat_file (21 bytes, iocfat.c): used 0, flags 1, token 2..3,
; generation 4..7, offset 8..11, size 12..15, key 16, next 17..20.
; struct iocfat_cslot (9 bytes): key 0, valid 1..2, block 3..6, stamp 7..8.
; -----------------------------------------------------------------------------

	.module iocfat_read

	.include "ioc_phase_build.inc"

	.globl _iocfat
	.globl _iocfat_api
	.globl _iocfat_ioc
	.globl _iocfat_run
	.globl _iocfat_ring_lost
	.globl _iocfat_frame
	.globl _iocfat_request
	.globl _iocfat_reply
	.globl _iocfat_cslots
	.globl _iocfat_clock
	.globl _iocfat_file_generation
	.globl _iocfat_map_status
	.globl _iocfat_cache_drop_all
.if ioc_phase_build
	.globl _iocfat_phase_peer
	.globl _iocfat_phase_mark
	.globl _iocfat_phase_cache
.endif

FILE_BYTES     = 21
FILE_TOKEN     = 2
FILE_OFFSET    = 8
FILE_SIZE      = 12
FILE_KEY       = 16
FILE_NEXT      = 17
KEY_UNCACHED   = 7		; bit: IOCFAT_KEY_UNCACHED 80h
SLOT_BYTES     = 9
SLOT_VALID     = 1
SLOT_STAMP     = 7
CACHE_SLOTS    = 32		; IOCFAT_CACHE_SLOTS
.if ioc_phase_build
RING_HALF      = 1		; IOCFAT_RING_BLOCKS / 2 (the measurement build)
.else
RING_HALF      = 2		; IOCFAT_RING_BLOCKS / 2
.endif
RING_STATE     = 12		; first 4, address 2, valid 2 * RING_HALF.., count, key

; struct kos_ipc_frame: op 0, flags 1, desc 2, arg0 3, arg1 4..5,
; payload 6..29.  struct kioc_frame: type 0, status 1, length 2, data 3..
FRAME_DESC     = 2
FRAME_ARG0     = 3
FRAME_ARG1     = 4
FRAME_PAYLOAD  = 6
READ_CAPACITY  = 20		; KIOC_COMMAND_READ_CAPACITY
READ_BUFFER    = 22		; KIOC_COMMAND_READ_BUFFER
REQUEST_MAX    = 24		; KIOC_PROTOCOL_REQUEST_MAX
FRAME_DATA     = 26		; KIOC_PROTOCOL_FRAME_DATA
OP_COMMAND     = 0		; KIOC_OP_COMMAND
OP_BULK_WRITE  = 3		; KIOC_OP_BULK_WRITE
OP_COMMAND_READ = 6		; KIOC_OP_COMMAND_READ
DESC_NONE      = 0xFF		; KOS_IPC_DESC_NONE
DESC_OUT       = 1		; KOS_IPC_DESC_OUT

FS2_CMD_READ   = 0x36
FS2_CMD_WRITE  = 0x3E
FS2_CMD_READ_RUN = 0x45
FS2_CMD_XFER_STATUS = 0x06
FS2_RSP_XFER_STATUS = 0x86
FS2_RSP_UNKNOWN = 0xFE
FS2_STATUS_STALE = 0x49
FS2_READY_LEN  = 8
FS2_DIR_Z80_TO_MCU = 0x01
; request.data: token 0..1, offset 2..5, length 6..7 (frame bytes 3..)
RQ_TOKEN       = 3
RQ_OFFSET      = 5
RQ_LENGTH      = 9
; reply.data: READY id 0, dir 1, length 2..3, offset 4..7; DONE status 1
RP_STATUS      = 1
RP_LENGTH      = 2
RP_READY_ID    = 3
RP_READY_DIR   = 4
RP_READY_LEN   = 5
RP_READY_OFF   = 7
RP_DONE_STATUS = 4

API_CALL       = 0		; struct driver_api
API_COPY_OUT   = 4
API_BULK_WRITE = 10
API_BULK_COPY_OUT = 28
API_BORROW     = 30
API_RELEASE    = 32
RD_DESC        = 2		; the read's desc above its return address

KFILE_PHASE_COPY = 7
KFILE_PHASE_CALLER = 8

E_INVAL        = 0xfffe		; -KOS_EINVAL
E_NOTSUP       = 0xfff9		; -KOS_ENOTSUP
E_IO           = 0xfff6		; -KOS_EIO
E_STALE        = 0xffeb		; -KOS_ESTALE

	.area _CODE

; ----------------------------------------------------------------------
; Routine: _iocfat_exchange
;
; Purpose:
;   Run one FS2 command through shared IOC frame.
; Entry:
;   A command,L request length<=24; shared request/API/dependency
;   initialized.
; Exit:
;   DE 0 command success or negative transport/type error, shared reply
;   populated on valid response.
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
;   int iocfat_exchange(uint8_t type, uint8_t length);
;     A = type, L = length.  One command exchange (KIOC_OP_COMMAND) with the
;     resident IOC driver: the request travels in the protocol frame, the
;     reply frame the driver staged is driver-domain memory read here directly (one
;     same-domain copy).  0 or a negative transport error in DE; the reply is
;     left in iocfat_reply.
;   xo_go: A = the IOC operation, B = type, C = length; the call's value (0,
;     or the bulk length) or a negative error in DE.
;
; ----------------------------------------------------------------------
_iocfat_exchange::
	ld	b,a
	ld	c,l
	xor	a			; KIOC_OP_COMMAND
; ----------------------------------------------------------------------
; Routine: xo_go
;
; Purpose:
;   Issue shared FS2 IOC exchange.
; Entry:
;   A=IOC op,B=type,C=payload length<=REQUEST_MAX; shared
;   request/API/dependency initialized and serialized.
; Exit:
;   DE command 0 or read bulk length; EINVAL payload bound, ENOTSUP unknown
;   reply, EIO transport/type/shape. Reply scratch can be partial.
; Clobbers:
;   AF/BC/DE/HL and callback caller-saved registers; reply copy uses LDIR.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; IOC callback owns transaction masking/restoration.
;
; Implementation walkthrough:
;   1. Construct shared frame and reject payload beyond own array.
;   2. Call IOC before reading its staged borrowed reply.
;   3. Copy bounded reply and validate expected type; errors retain
;   partial scratch.
; ----------------------------------------------------------------------
	; Phase 1 — Construct shared frame and reject payload beyond own array.
xo_go:
	ld	hl,#_iocfat_frame
	ld	(hl),a			; op
	inc	hl
	ld	(hl),#0			; flags
	inc	hl
	ld	(hl),#DESC_NONE
	inc	hl
	ld	(hl),b			; arg0 = type
	inc	hl
	ld	(hl),c			; arg1 = length
	inc	hl
	ld	(hl),#0
	push	af			; the operation
	push	bc			; the type
	ld	a,c
	cp	#REQUEST_MAX + 1
	jr	nc,xo_inval		; own-array bound
	ld	b,#0
	or	a
	jr	z,xo_call
	ld	hl,#_iocfat_request + RQ_TOKEN
	ld	de,#_iocfat_frame + FRAME_PAYLOAD
	ldir
	; Phase 2 — Call IOC before reading its staged borrowed reply.
xo_call:
	ld	hl,#_iocfat_frame
	push	hl
	ld	a,(hl)
	ld	l,a			; the operation
	ld	a,(_iocfat_ioc)
	ld	bc,#API_CALL
	call	rd_api			; DE = the call's value
	pop	bc			; B = the type
	pop	af			; A = the operation
	bit	7,d
	jr	nz,xo_eio
	or	a
	jr	nz,xo_reply		; a read's value is its bulk length
	ld	a,d
	or	e
	jr	nz,xo_eio
	; Phase 3 — Copy bounded reply and validate expected type; errors retain
	; partial scratch.
xo_reply:
.if ioc_phase_build
	; The measurement build's handshake, beside the staged frame: where
	; the IOC driver's phase table is (drivers/include/ioc_phases.h).
	ld	hl,(_iocfat_frame + FRAME_PAYLOAD + 5)
	ld	(_iocfat_phase_peer),hl
.endif
	set	7,b
	push	bc			; B = the reply type wanted
	push	de			; the call's value
	ld	hl,(_iocfat_frame + FRAME_PAYLOAD)	; the staged reply
	ld	de,#_iocfat_reply
	ld	bc,#3
	ldir				; type, status, length
	ld	a,(_iocfat_reply + RP_LENGTH)
	cp	#FRAME_DATA + 1
	jr	nc,xo_eio_pop		; own-array bound: 26 DATA bytes
	or	a
	jr	z,xo_type
	ld	c,a
	ldir
xo_type:
	pop	de			; the call's value
	pop	bc
	ld	a,(_iocfat_reply)
	cp	#FS2_RSP_UNKNOWN
	jr	z,xo_notsup
	cp	b
	ret	z
xo_eio:
	ld	de,#E_IO
	ret
xo_eio_pop:
	pop	de
	pop	bc
	jr	xo_eio
xo_notsup:
	ld	de,#E_NOTSUP
	ret
xo_inval:
	pop	bc
	pop	af
	ld	de,#E_INVAL
	ret

; ----------------------------------------------------------------------
; Routine: rd_api
;
; Purpose:
;   Indirect-call bootstrap entry at offset BC.
; Entry:
;   BC=valid API byte offset, A/HL/DE and stack arguments arranged for
;   callback.
; Exit:
;   Callback returns DE/result convention to original continuation.
; Clobbers:
;   BC plus callback clobbers; HL retained until callback entry.
; Stack:
;   Push/pop temporary HL, push target and RET into callback; original
;   CALL frame retained. Callback consumes its own arguments.
; Mapping:
;   Driver code and fixed API table visible; callback owns any temporary
;   windows.
; Interrupts:
;   No local DI/EI; callback contract applies.
;
;
; Algorithm details:
;   Call the driver API entry at offset BC with A, DE, HL and the stack
;   arguments as they are; the entry's result comes back in DE.
;
; ----------------------------------------------------------------------
rd_api:
	push	hl
	ld	hl,(_iocfat_api)
	add	hl,bc
	ld	c,(hl)
	inc	hl
	ld	b,(hl)
	pop	hl
	push	bc
	ret

; ----------------------------------------------------------------------
; Routine: _iocfat_transfer
;
; Purpose:
;   Run READY-bound read/write including DONE acknowledgment.
; Entry:
;   A command,DE token, stack offset 32/length/data; data is hot ring or
;   valid live borrow, caller owns full extent.
; Exit:
;   DE transferred count/EOF 0 or negative error; data/external effects can
;   be partial.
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
;   int iocfat_transfer(uint8_t command, uint16_t token, uint32_t offset,
;                       uint16_t length, uint8_t *data);
;     A = command, DE = token, stack: offset, length, data.  One FS2 data
;     transfer: the FS2_READ/FS2_READ_RUN/FS2_WRITE command, READY validation
;     and the matching bulk phase.  A read is one KIOC_OP_COMMAND_READ with
;     `length` as the capacity: the IOC driver judges the READY (at most the
;     capacity, the direction, a nonzero transfer id, the echoed offset)
;     before the first byte lands, so the read only matches the length it
;     received to the READY's.  A write's READY is checked here (exact
;     length, direction, id, offset) before its bulk phase, which then awaits
;     its DONE.  `data` is this driver's DRIVER_IO buffer or a borrowed
;     caller buffer, and the IOC driver's bulk loop moves the payload
;     straight into or out of it.  The transferred byte count (0 for an
;     end-of-file read) or a negative error in DE.
;
; ----------------------------------------------------------------------
_iocfat_transfer::
	ld	(_iocfat_request + RQ_TOKEN),de
	pop	hl			; the return address
	pop	de
	ld	(_iocfat_request + RQ_OFFSET),de
	pop	de
	ld	(_iocfat_request + RQ_OFFSET + 2),de
	pop	de
	ld	(_iocfat_request + RQ_LENGTH),de
	pop	de			; data
	push	hl
	ld	b,a			; the command
	ld	c,#8
	cp	#FS2_CMD_WRITE
	jr	z,xf_write
	; One IOC call: the command, and the bulk receive its READY admits,
	; straight into `data`, at most `length` bytes.
	ld	(_iocfat_frame + FRAME_PAYLOAD + READ_BUFFER),de
	ld	hl,(_iocfat_request + RQ_LENGTH)
	ld	(_iocfat_frame + FRAME_PAYLOAD + READ_CAPACITY),hl
	; A failed read is safe to repeat at the same offset and buffer.  The
	; IOC recovery gate runs LINK_SYNC before the repeated command.
	push	bc
	call	xf_read_once
	pop	bc
	ld	a,d
	cp	#0xFF
	ret	nz
	ld	a,e
	cp	#0xF6			; E_IO: transport or transfer error
	ret	nz
; ----------------------------------------------------------------------
; Routine: xf_read_once
;
; Purpose:
;   Execute transfer with exactly one EIO read retry.
; Entry:
;   Live transfer frame from iocfat_transfer, valid source/destination
;   extent and bound parameters.
; Exit:
;   DE count/status; write requires matching DONE, partial device/RAM
;   effects remain on error.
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
;   Exactly one retry; status errors other than E_IO pass through.
;
;   Implementation walkthrough:
;     1. Attempt combined read with exactly one EIO retry; other status
;     errors pass through.
;     2. For write, require READY shape before bulk and matching DONE query.
;     3. Restore transfer frame and propagate count/status without rollback
;     of device effects.
;
; ----------------------------------------------------------------------
	; Phase 1 — Attempt combined read with exactly one EIO retry; other status
	; errors pass through.
xf_read_once:
	ld	a,#OP_COMMAND_READ
	call	xo_go
	bit	7,d
	ret	nz
	push	de			; the bulk length
	call	xf_status
	pop	hl
	ret	nz
	; The IOC driver admitted and received exactly the READY's length;
	; 0 with no bulk phase is the end of the file.
	ld	de,(_iocfat_reply + RP_READY_LEN)
	ex	de,hl
	or	a
	sbc	hl,de
	ret	z
xf_eio:
	ld	de,#E_IO
	ret

	; Phase 2 — For write, require READY shape before bulk and matching DONE
	; query.
xf_write:
	push	de			; data
	xor	a			; KIOC_OP_COMMAND
	call	xo_go
	ld	a,d
	or	e
	jp	nz,xf_ret_pop
	call	xf_status
	jr	nz,xf_ret_pop
	; READY: the exact length, a transfer id, the direction, the offset.
	ld	hl,(_iocfat_reply + RP_READY_LEN)
	ld	de,(_iocfat_request + RQ_LENGTH)
	or	a
	sbc	hl,de
	jr	nz,xf_eio_pop
	ld	a,(_iocfat_reply + RP_READY_ID)
	or	a
	jr	z,xf_eio_pop
	ld	a,(_iocfat_reply + RP_READY_DIR)
	cp	#FS2_DIR_Z80_TO_MCU
	jr	nz,xf_eio_pop
	ld	hl,#_iocfat_reply + RP_READY_OFF
	ld	de,#_iocfat_request + RQ_OFFSET
	ld	b,#4
xf_off:
	ld	a,(de)
	cp	(hl)
	jr	nz,xf_eio_pop
	inc	hl
	inc	de
	djnz	xf_off
	; The bulk phase: the direct form's buffer, the transfer length in
	; `arg1`.
	pop	hl			; data
	ld	(_iocfat_frame + FRAME_PAYLOAD),hl
	ld	hl,#_iocfat_frame + FRAME_DESC
	ld	(hl),#DESC_NONE
	inc	hl
	ld	(hl),#0			; arg0
	ld	hl,(_iocfat_request + RQ_LENGTH)
	ld	(_iocfat_frame + FRAME_ARG1),hl
	ld	hl,#_iocfat_frame
	push	hl
	ld	a,(_iocfat_ioc)
	ld	l,#OP_BULK_WRITE
	ld	bc,#API_CALL
	call	rd_api
	ld	hl,(_iocfat_request + RQ_LENGTH)
	or	a
	sbc	hl,de
	jr	nz,xf_eio
	; Then its DONE.
	ld	a,#FS2_CMD_XFER_STATUS
	ld	l,#0
	call	_iocfat_exchange
	ld	a,d
	or	e
	jr	nz,xf_eio
	ld	a,(_iocfat_reply)
	cp	#FS2_RSP_XFER_STATUS
	jr	nz,xf_eio
	ld	a,(_iocfat_reply + RP_LENGTH)
	cp	#2			; FS2_DONE_MIN_DATA
	jr	c,xf_eio
	ld	a,(_iocfat_reply + RP_DONE_STATUS)
	or	a
	jp	nz,xf_eio
	ld	de,(_iocfat_request + RQ_LENGTH)
	ret
xf_eio_pop:
	ld	de,#E_IO
	; Phase 3 — Restore transfer frame and propagate count/status without
	; rollback of device effects.
xf_ret_pop:
	pop	hl
	ret

; ----------------------------------------------------------------------
; Routine: xf_status
;
; Purpose:
;   Validate FS2 command status and READY payload shape.
; Entry:
;   Serialized iocfat_reply contains current exchange; caller owns pending
;   transfer.
; Exit:
;   Z and DE 0 only for statusOK/exact READY length; otherwise NZ and
;   mapped/EIO/ESTALE. STALE invalidates cache.
; Clobbers:
;   AF,DE,HL plus status/cache callees; IX/IY preservation follows caller
;   ABI.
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
;   The reply status of a transfer's command: Z and DE = 0 when it is OK
;   with a READY's length; else NZ and the error in DE (a stale answer drops
;   the whole cache).
;
; ----------------------------------------------------------------------
xf_status:
	ld	a,(_iocfat_reply + RP_STATUS)
	cp	#FS2_STATUS_STALE
	jr	z,xf_stale
	or	a
	jr	nz,xf_map
	ld	a,(_iocfat_reply + RP_LENGTH)
	ld	de,#0
	cp	#FS2_READY_LEN
	ret	z
	ld	de,#E_IO
	ret
xf_map:
	ld	l,#0
	call	_iocfat_map_status
	or	#1			; NZ
	ret
xf_stale:
	call	_iocfat_cache_drop_all
	ld	de,#E_STALE
	or	#1
	ret

; ----------------------------------------------------------------------
; Routine: cf_find
;
; Purpose:
;   Find cached block metadata.
; Entry:
;   A nonzero file key, fr_blk aligned offset, cslots initialized.
; Exit:
;   A slot and HL record when found, A FFh absent.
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
;   The block cache's slots.
;   cf_find: A = key, fr_blk = the block.  A = the slot caching it and HL =
;     its record, or A = FFh.
;   cv_victim: A = a free slot, else the least recently used one.
;   cs_rec: A = a slot, HL = its record.  DE is clobbered.
;
; ----------------------------------------------------------------------
cf_find:
	ld	c,a
	ld	hl,(_iocfat_cslots)
	ld	b,#CACHE_SLOTS
cf_slot:
	ld	a,(hl)
	cp	c
	jr	nz,cf_next
	push	hl
	push	bc
	inc	hl
	inc	hl
	inc	hl
	ld	de,#fr_blk
	ld	b,#4
cf_cmp:
	ld	a,(de)
	cp	(hl)
	jr	nz,cf_differ
	inc	hl
	inc	de
	djnz	cf_cmp
cf_differ:
	pop	bc
	pop	hl
	jr	z,cf_hit
cf_next:
	ld	de,#SLOT_BYTES
	add	hl,de
	djnz	cf_slot
	ld	a,#0xFF
	ret
cf_hit:
	ld	a,#CACHE_SLOTS
	sub	b
	ret

; ----------------------------------------------------------------------
; Routine: cv_victim
;
; Purpose:
;   Select cache replacement slot without invalidating it.
; Entry:
;   Initialized cslots/clock, serialized replacement scratch.
; Exit:
;   A first key 0 slot or slot of greatest wrapping 16-bit age. No data copy
;   or metadata invalidation.
; Clobbers:
;   AF/BC/DE/HL; IX/IY/alternate sets untouched locally.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes singleton state and hardware.
; ----------------------------------------------------------------------
cv_victim:
	ld	hl,#0
	ld	(cv_age),hl
	xor	a
	ld	(cv_best),a
	ld	hl,(_iocfat_cslots)
	ld	b,#CACHE_SLOTS
cv_slot:
	ld	a,(hl)
	or	a
	jr	z,cv_free
	push	hl
	ld	de,#SLOT_STAMP
	add	hl,de
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	hl,(_iocfat_clock)
	or	a
	sbc	hl,de			; HL = the slot's age
	ex	de,hl
	ld	hl,(cv_age)
	or	a
	sbc	hl,de
	jr	nc,cv_older		; not older than the best
	ld	(cv_age),de
	ld	a,#CACHE_SLOTS
	sub	b
	ld	(cv_best),a
cv_older:
	pop	hl
	ld	de,#SLOT_BYTES
	add	hl,de
	djnz	cv_slot
	ld	a,(cv_best)
	ret
cv_free:
	ld	a,#CACHE_SLOTS
	sub	b
	ret

; ----------------------------------------------------------------------
; Routine: cs_rec
;
; Purpose:
;   Address cache slot metadata.
; Entry:
;   A validated slot index, initialized cslots.
; Exit:
;   HL=cslots+9*A; no bounds check or mutation.
; Clobbers:
;   DE/HL/flags; A/BC/IX/IY/alternate sets untouched locally.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes singleton state and hardware.
; ----------------------------------------------------------------------
cs_rec:
	ld	l,a
	ld	h,#0
	ld	e,l
	ld	d,h
	add	hl,hl
	add	hl,hl
	add	hl,hl
	add	hl,de
	ld	de,(_iocfat_cslots)
	add	hl,de
	ret

; ----------------------------------------------------------------------
; Routine: tk_stamp
;
; Purpose:
;   Advance LRU clock and store stamp.
; Entry:
;   HL=two writable stamp bytes, singleton clock serialized.
; Exit:
;   clock incremented, stamp written, HL points to stamp high byte, DE=new
;   stamp.
; Clobbers:
;   DE,HL; byte registers/alternate sets untouched locally, flags
;   unchanged by LD/INC 16/EX.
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
;   HL = a stamp: ++iocfat_clock into it.
;
; ----------------------------------------------------------------------
tk_stamp:
	ex	de,hl
	ld	hl,(_iocfat_clock)
	inc	hl
	ld	(_iocfat_clock),hl
	ex	de,hl
	ld	(hl),e
	inc	hl
	ld	(hl),d
	ret

; ----------------------------------------------------------------------
; Routine: rg_select
;
; Purpose:
;   Select FILE slot own ring as current.
; Entry:
;   HL=one of two valid FILE slots, initialized ring state.
; Exit:
;   Swap current/other ring metadata only if selected slot differs;
;   payload buffers not copied.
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
;   The rings.
;   rg_select: HL = the reading handle; its slot's ring becomes the current.
;   rg_holds: HL = a file.  CY when the current ring holds the block at its
;     position, A = the block's index in the ring.
;   void iocfat_ring_drop(void): both rings forget their blocks.
;   void iocfat_ring_forget(uint8_t key): A = key; the ring of that key
;     forgets its blocks.
;
; ----------------------------------------------------------------------
rg_select:
	ld	de,#_iocfat + FILE_BYTES
	or	a
	sbc	hl,de			; Z: handle slot 1
	ld	a,(rg_slot)
	jr	z,rg_want1
	or	a
	ret	z
	jr	rg_swap
rg_want1:
	or	a
	ret	nz
rg_swap:
	xor	#1
	ld	(rg_slot),a
	ld	hl,#_iocfat_ring_first
	ld	de,#rg_other
	ld	b,#RING_STATE
rg_swap_byte:
	ld	a,(de)
	ld	c,(hl)
	ld	(hl),a
	ld	a,c
	ld	(de),a
	inc	hl
	inc	de
	djnz	rg_swap_byte
	ret

; ----------------------------------------------------------------------
; Routine: rg_holds
;
; Purpose:
;   Test selected ring for current FILE position.
; Entry:
;   HL live current-generation FILE, initialized selected ring metadata.
; Exit:
;   Carry set and A block index only when key/aligned block lies within
;   count; carry clear otherwise.
; Clobbers:
;   AF/BC/DE/HL; IX/IY/alternate sets untouched locally.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes singleton state and hardware.
; ----------------------------------------------------------------------
rg_holds:
	ld	bc,#FILE_KEY
	add	hl,bc
	ld	a,(_iocfat_ring_key)
	cp	(hl)
	jr	nz,rg_no
	ld	bc,#FILE_OFFSET + 1 - FILE_KEY
	add	hl,bc
	ex	de,hl			; DE = &offset[1]
	ld	hl,#_iocfat_ring_first + 1
	; The distance from the ring's first block (both aligned): under
	; count * 512.
	ld	a,(de)
	and	#0xFE
	sub	(hl)
	ld	c,a
	inc	de
	inc	hl
	ld	a,(de)
	sbc	(hl)
	ld	b,a
	inc	de
	inc	hl
	ld	a,(de)
	sbc	(hl)
	or	b
	jr	nz,rg_no
	ld	a,c
	rrca				; the distance in blocks
	ld	hl,#_iocfat_ring_count
	cp	(hl)
	ret
rg_no:
	or	a
	ret

; ----------------------------------------------------------------------
; Routine: _iocfat_ring_drop
;
; Purpose:
;   Invalidate both ring keys.
; Entry:
;   Serialized singleton ring state.
; Exit:
;   Both keys 0; stale payload remains inaccessible through valid metadata;
;   no status.
; Clobbers:
;   AF; all other main/alternate registers unchanged locally.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes singleton state and hardware.
; ----------------------------------------------------------------------
_iocfat_ring_drop::
	xor	a
	ld	(_iocfat_ring_key),a
	ld	(rg_other + RING_STATE - 1),a
	ret

; ----------------------------------------------------------------------
; Routine: _iocfat_ring_forget
;
; Purpose:
;   Invalidate matching ring keys.
; Entry:
;   A key, serialized singleton ring state.
; Exit:
;   Each matching key cleared; other key and payload unchanged; no result.
; Clobbers:
;   HL/flags; A/BC/DE/IX/IY/alternate sets unchanged locally.
; Stack:
;   Current mapped driver stack; local CALL/RET frames unwind, no stack
;   switch.
; Mapping:
;   Driver code/state and borrowed extents remain visible; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes singleton state and hardware.
; ----------------------------------------------------------------------
_iocfat_ring_forget::
	ld	hl,#_iocfat_ring_key
	cp	(hl)
	jr	nz,rg_forget_other
	ld	(hl),#0
rg_forget_other:
	ld	hl,#rg_other + RING_STATE - 1
	cp	(hl)
	ret	nz
	ld	(hl),#0
	ret

; ----------------------------------------------------------------------
; Routine: _iocfat_read
;
; Purpose:
;   Read direct-borrow blocks then fallback ring/cache.
; Entry:
;   HL live FILE,DE len,stack descriptor/offset; serialized read scratch
;   and captured OUT descriptor.
; Exit:
;   DE delivered count or first error; advance position for delivered
;   bytes only. Borrow always released before fallback/return.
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
;   int iocfat_read(struct iocfat_file *handle, uint16_t len, uint8_t desc,
;                   uint16_t at);
;     HL = handle, DE = len, stack: desc, at.  KFILE_OP_READ's body.  While
;     the position is a block boundary of an uncached file, at least a block
;     is left to read and the handle's ring does not hold that block, one
;     block at a time goes straight from the card into the caller's buffer
;     through a borrow of it (iocfat_transfer into the lent address, then
;     borrow_release): no ring, no copy.  Then iocfat_file_read, entered
;     with the caller's own stack arguments, reads what is left on from
;     iocfat_read_done (the bytes delivered here) and returns the whole
;     count; a short block (the end of the file) or an error after bytes
;     leaves it nothing to read.  An error before any byte returns
;     directly.  Stale media needs no check of its own here: the controller
;     answers a token of earlier media STALE, which iocfat_transfer turns
;     into -KOS_ESTALE, and iocfat_file_read checks the generation on entry.
;
;   Implementation walkthrough:
;     1. Capture request state and delivered count before direct-borrow
;     optimization.
;     2. At aligned uncached blocks, borrow caller page-zero span and
;     transfer directly.
;     3. Release borrow and continue remaining bytes through ring/cache
;     reader.
;     4. Return first error or prior delivered count; caller bytes remain.
;
; ----------------------------------------------------------------------
	; Phase 1 — Capture request state and delivered count before direct-borrow
	; optimization.
_iocfat_read::
	ld	(rd_file),hl
	ld	(rd_left),de
	call	rg_select
	ld	hl,#0
	ld	(_iocfat_read_done),hl
	ld	hl,(rd_file)
	ld	bc,#FILE_KEY
	add	hl,bc
	bit	KEY_UNCACHED,(hl)
	jp	z,rd_rest		; a cached file: its blocks populate
	; Phase 2 — At aligned uncached blocks, borrow caller page-zero span and
	; transfer directly.
rd_next:
	ld	a,(rd_left + 1)
	cp	#2
	jp	c,rd_rest		; less than a block left
	ld	hl,(rd_file)
	ld	bc,#FILE_OFFSET
	add	hl,bc
	ld	a,(hl)
	inc	hl
	or	a
	jp	nz,rd_rest
	bit	0,(hl)
	jp	nz,rd_rest		; not a block boundary
	ld	hl,(rd_file)
	call	rg_holds
	jp	c,rd_rest		; held: the ring serves it
	; borrow(desc, at + done, 512, OUT, &rd_lent)
	ld	hl,#rd_lent
	push	hl
	ld	a,#DESC_OUT
	push	af
	inc	sp
	ld	hl,#0x0200
	push	hl
	ld	hl,#RD_DESC + 5
	add	hl,sp
	ld	a,(hl)			; desc
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)			; at
	ld	hl,(_iocfat_read_done)
	add	hl,de
	ex	de,hl
	ld	bc,#API_BORROW
	call	rd_api
	ld	a,d
	or	e
	jr	z,rd_rest		; nothing lent
	; iocfat_transfer(FS2_CMD_READ, token, offset, rd_lent, lent)
	push	de
	ld	hl,(rd_lent)
	push	hl
	ld	hl,(rd_file)
	ld	bc,#FILE_OFFSET + 3
	add	hl,bc
	ld	d,(hl)
	dec	hl
	ld	e,(hl)
	dec	hl
	push	de			; offset, high word
	ld	d,(hl)
	dec	hl
	ld	e,(hl)
	push	de			; offset, low word
	ld	bc,#FILE_TOKEN + 1 - FILE_OFFSET
	add	hl,bc
	ld	d,(hl)
	dec	hl
	ld	e,(hl)
	ld	a,#FS2_CMD_READ
	call	_iocfat_transfer
	push	de
	ld	bc,#API_RELEASE
	call	rd_api
	pop	de
	bit	7,d
	jr	nz,rd_failed
	ld	hl,(_iocfat_read_done)
	add	hl,de
	ld	(_iocfat_read_done),hl
	ld	hl,(rd_left)
	or	a
	sbc	hl,de
	ld	(rd_left),hl
	ld	hl,(rd_file)
	call	fr_advance
	ld	hl,(rd_lent)
	or	a
	sbc	hl,de
	jp	z,rd_next		; the whole lent length: go on
rd_end:
	ld	hl,#0
	ld	(rd_left),hl		; nothing more to read
	; Phase 3 — Release borrow and continue remaining bytes through ring/cache
	; reader.
rd_rest:
	ld	hl,(rd_file)
	ld	de,(rd_left)
	jp	_iocfat_file_read
	; Phase 4 — Return first error or prior delivered count; caller bytes
	; remain.
rd_failed:
	ld	hl,(_iocfat_read_done)
	ld	a,h
	or	l
	jr	nz,rd_end		; an error after bytes: the bytes
	jp	fr_ret

; ----------------------------------------------------------------------
; Routine: fr_advance
;
; Purpose:
;   Advance FILE logical position by delivered count.
; Entry:
;   HL=valid FILE, DE=byte count; caller already copied those bytes.
; Exit:
;   Four-byte position incremented modulo 32 bits; DE retained.
; Clobbers:
;   AF,BC,HL; IX/IY/alternate sets untouched locally.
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
;   HL = a file, DE = a count: the position advances by it.  DE survives.
;
; ----------------------------------------------------------------------
fr_advance:
	ld	bc,#FILE_OFFSET
	add	hl,bc
	ld	a,(hl)
	add	a,e
	ld	(hl),a
	inc	hl
	ld	a,(hl)
	adc	a,d
	ld	(hl),a
	ld	b,#2
fr_carry:
	inc	hl
	ld	a,(hl)
	adc	a,#0
	ld	(hl),a
	djnz	fr_carry
	ret

; ----------------------------------------------------------------------
; Routine: _iocfat_file_read
;
; Purpose:
;   Deliver remaining bytes through ring/cache/copy callbacks.
; Entry:
;   HL live FILE,DE len,stack descriptor/offset; iocfat_read_done
;   initialized and singleton ring state serialized.
; Exit:
;   DE cumulative count or first negative error; earlier output/position
;   remain after later failure.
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
;   int iocfat_file_read(struct iocfat_file *handle, uint16_t len,
;                        uint8_t desc, uint16_t at);
;     HL = handle, DE = len, stack: desc, at.  Read `len` bytes at the
;     handle's position into the caller's buffer (descriptor `desc`, from
;     offset `at` + iocfat_read_done, the bytes iocfat_read delivered before)
;     and advance the position past what was delivered.  The bytes come from
;     the handle's ring, one copy_out per run of consecutive blocks, or from
;     a cache slot, one bulk_copy_out per block the ring does not hold; any
;     other position refills the ring - the blocks the request needs, or the
;     whole ring when the read continues where the previous one ended
;     (read-ahead) and no change dropped the rings since their last fill.
;     The count (iocfat_read_done plus the bytes delivered here) or a
;     negative error in DE.
;
;   Implementation walkthrough:
;     1. Validate generation and initialize position/request accounting.
;     2. Choose retained ring, cached block or refill/read-ahead for current
;     position.
;     3. Copy contiguous retained bytes to OUT descriptor before advancing
;     published cursor.
;     4. Return first error or completed count, retaining earlier
;     copies/position.
;
; ----------------------------------------------------------------------
	; Phase 1 — Validate generation and initialize position/request
	; accounting.
_iocfat_file_read::
	ld	(rd_file),hl
	ld	(rd_left),de
	ld	hl,#RD_DESC
	add	hl,sp
	ld	a,(hl)
	ld	(fr_desc),a
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(fr_at),de
	ld	hl,(rd_file)
	call	rg_select
	ld	hl,(rd_file)
	call	_iocfat_file_generation
	ld	a,d
	or	e
	jp	nz,fr_ret
	; Phase 2 — Choose retained ring, cached block or refill/read-ahead for
	; current position.
fr_loop:
	ld	hl,(rd_left)
	ld	a,h
	or	l
	jp	z,fr_end
	; The block (fr_blk) and the offset within it.
	ld	hl,(rd_file)
	ld	bc,#FILE_OFFSET
	add	hl,bc
	ld	a,(hl)
	ld	(fr_within),a
	inc	hl
	ld	a,(hl)
	and	#1
	ld	(fr_within + 1),a
	xor	(hl)
	ld	(fr_blk + 1),a
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(fr_blk + 2),de
	xor	a
	ld	(fr_blk),a
	ld	a,#0xFF
	ld	(fr_slot),a
	ld	hl,(rd_file)
	call	rg_holds
	ld	(fr_index),a
.if ioc_phase_build
	; The cache phase: the ring's answer, stamped before the fill.
	push	af
	sbc	a,a
	and	#1
	call	_iocfat_phase_cache
	pop	af
.endif
	jp	c,fr_ring
	; A cached block the ring does not hold goes straight from its slot
	; to the caller (bulk_copy_out), one block a time: slots are not
	; consecutive.
	ld	hl,(rd_file)
	ld	bc,#FILE_KEY
	add	hl,bc
	ld	a,(hl)
	bit	KEY_UNCACHED,a
	jr	nz,fr_fill
	call	cf_find
	cp	#0xFF
	jr	z,fr_fill
	ld	(fr_slot),a
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ld	(fr_last),de		; the slot's valid bytes
	add	a,a
	ld	h,a
	ld	l,#0			; the slot's place in the bulk extent
	jp	fr_src

fr_fill:
	; The blocks the request needs, at most a ring ...
	ld	hl,(fr_within)
	ld	de,(rd_left)
	add	hl,de
	ld	de,#511
	add	hl,de
	ld	a,h
	srl	a
	cp	#RING_HALF
	jr	c,fr_need
	ld	a,#RING_HALF
fr_need:
	ld	(fr_count),a
	; ... or the whole ring when the read continues where the previous
	; one ended - unless a change dropped the rings since their last
	; fill (reads interleaved with writes, a copy): then the ring would
	; go again before its blocks are used.
	ld	a,(_iocfat_ring_lost)
	or	a
	jr	nz,fr_ahead_done
	ld	hl,(rd_file)
	ld	bc,#FILE_NEXT + 1
	add	hl,bc
	ld	a,(hl)
	and	#0xFE
	ld	c,a
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)			; next & ~511: D, E, C (bytes 3..1)
	call	fr_is_block
	jr	z,fr_ahead
	ld	a,c
	add	a,#2
	ld	c,a
	jr	nc,fr_next_block
	inc	de
fr_next_block:
	call	fr_is_block
	jr	nz,fr_ahead_done
fr_ahead:
	ld	a,#RING_HALF
	ld	(fr_count),a
fr_ahead_done:
	xor	a
	ld	(_iocfat_ring_lost),a
	; The end of the file: nothing at or past the size; one block left
	; when at most 512 bytes are.
	ld	hl,(rd_file)
	ld	bc,#FILE_SIZE
	add	hl,bc
	ld	e,(hl)
	inc	hl
	ld	a,(fr_blk + 1)
	ld	b,a
	ld	a,(hl)
	sub	b
	ld	d,a			; DE = size - block, low word
	inc	hl
	push	de
	ld	de,(fr_blk + 2)
	ld	a,(hl)
	sbc	e
	ld	c,a
	inc	hl
	ld	a,(hl)
	sbc	d
	ld	b,a			; BC = the high word
	pop	de
	jp	c,fr_end		; size < block
	ld	a,b
	or	c
	jr	nz,fr_go
	ld	a,d
	or	e
	jp	z,fr_end		; size == block
	dec	de
	ld	a,d
	cp	#2
	jr	nc,fr_go		; more than a block left
	ld	a,(fr_count)
	or	a
	jr	z,fr_go
	ld	a,#1
	ld	(fr_count),a
fr_go:
	call	rf_fill
	ld	a,d
	or	e
	jp	nz,fr_error
	ld	a,(_iocfat_ring_count)
	or	a
	jp	z,fr_end
	xor	a
	ld	(fr_index),a
fr_ring:
	; The ring's block: its valid bytes and its place.
	ld	a,(fr_index)
	call	fr_valid
	ld	(fr_last),de
	ld	a,(fr_index)
	add	a,a
	ld	hl,(_iocfat_ring_address)
	add	a,h
	ld	h,a
fr_src:
	; HL = the block's bytes: the source is `within` into it, and the
	; run its bytes from there (none: the end of the file).
	ld	de,(fr_within)
	add	hl,de
	ld	(fr_from),hl
	ld	hl,(fr_last)
	or	a
	sbc	hl,de
	jp	c,fr_end
	jp	z,fr_end
	ld	(fr_run),hl
	ld	a,(fr_slot)
	inc	a
	jr	nz,fr_copy
	; The ring's run goes on over every following full block it holds.
fr_extend:
	ld	hl,(fr_run)
	ld	de,(rd_left)
	or	a
	sbc	hl,de
	jr	nc,fr_copy		; the run covers the request
	ld	hl,(fr_last)
	ld	a,h
	xor	#2
	or	l
	jr	nz,fr_copy		; a short block ends it
	ld	a,(fr_index)
	inc	a
	ld	hl,#_iocfat_ring_count
	cp	(hl)
	jr	nc,fr_copy
	ld	(fr_index),a
	call	fr_valid
	ld	(fr_last),de
	ld	hl,(fr_run)
	add	hl,de
	ld	(fr_run),hl
	jr	fr_extend
	; Phase 3 — Copy contiguous retained bytes to OUT descriptor before
	; advancing published cursor.
fr_copy:
	ld	hl,(fr_run)
	ld	de,(rd_left)
	or	a
	sbc	hl,de
	ld	hl,(fr_run)
	jr	c,fr_count_n
	ex	de,hl
fr_count_n:
	ld	(fr_n),hl		; n = min(run, left)
.if ioc_phase_build
	; The payload is in this driver's buffer or cache.
	ld	a,#KFILE_PHASE_COPY
	call	_iocfat_phase_mark
	ld	hl,(fr_n)
.endif
	push	hl			; length
	ld	hl,(fr_from)
	push	hl			; source
	ld	hl,(fr_at)
	ld	de,(_iocfat_read_done)
	add	hl,de
	ex	de,hl			; the caller's offset
	ld	bc,#API_COPY_OUT
	ld	a,(fr_slot)
	inc	a
	jr	z,fr_api
	ld	bc,#API_BULK_COPY_OUT
fr_api:
	ld	a,(fr_desc)
	call	rd_api
	bit	7,d
	jr	nz,fr_copy_failed
.if ioc_phase_build
	ld	a,#KFILE_PHASE_CALLER
	call	_iocfat_phase_mark
.endif
	ld	a,(fr_slot)
	cp	#0xFF
	jr	z,fr_count_up
	call	cs_rec
	ld	de,#SLOT_STAMP
	add	hl,de
	call	tk_stamp
fr_count_up:
	ld	de,(fr_n)
	ld	hl,(_iocfat_read_done)
	add	hl,de
	ld	(_iocfat_read_done),hl
	ld	hl,(rd_left)
	or	a
	sbc	hl,de
	ld	(rd_left),hl
	ld	hl,(rd_file)
	call	fr_advance
	; On while the run went on (n < run) or ended in a full block.
	ld	hl,(fr_n)
	ld	de,(fr_run)
	or	a
	sbc	hl,de
	jp	c,fr_loop
	ld	hl,(fr_last)
	ld	a,h
	xor	#2
	or	l
	jp	z,fr_loop
fr_end:
	; next = offset
	ld	hl,(rd_file)
	ld	bc,#FILE_NEXT
	add	hl,bc
	ex	de,hl
	ld	hl,(rd_file)
	ld	c,#FILE_OFFSET
	add	hl,bc
	ld	b,#4
fr_next_byte:
	ld	a,(hl)
	ld	(de),a
	inc	hl
	inc	de
	djnz	fr_next_byte
	ld	de,(_iocfat_read_done)
fr_ret:
	pop	hl
	inc	sp
	inc	sp
	inc	sp
	jp	(hl)
fr_copy_failed:
	ld	de,#E_INVAL
	; Phase 4 — Return first error or completed count, retaining earlier
	; copies/position.
fr_error:
	; An error after bytes returns the bytes.
	ld	hl,(_iocfat_read_done)
	ld	a,h
	or	l
	jr	z,fr_ret
	ex	de,hl
	jr	fr_ret

; ----------------------------------------------------------------------
; Routine: fr_is_block
;
; Purpose:
;   Compare candidate block offset to current aligned block.
; Entry:
;   D/E/C=offset bytes 3/2/1, fr_blk initialized.
; Exit:
;   Z when all tested bytes equal, NZ otherwise; no mutation.
; Clobbers:
;   AF,HL; BC/DE/IX/IY/alternate sets untouched locally.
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
;   Z when D, E, C are bytes 3..1 of fr_blk.  HL is clobbered.
;
; ----------------------------------------------------------------------
fr_is_block:
	ld	a,(fr_blk + 1)
	cp	c
	ret	nz
	ld	hl,(fr_blk + 2)
	or	a
	sbc	hl,de
	ret

; ----------------------------------------------------------------------
; Routine: fr_valid
;
; Purpose:
;   Read selected current-ring valid-byte count.
; Entry:
;   A=validated ring block index, initialized rg_valid table.
; Exit:
;   DE=valid bytes, HL points to count high byte; no mutation.
; Clobbers:
;   AF,DE,HL; BC/IX/IY/alternate sets untouched locally.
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
;   A = a ring index: DE = its block's valid bytes, HL past them.
;
; ----------------------------------------------------------------------
fr_valid:
	add	a,a
	ld	e,a
	ld	d,#0
	ld	hl,#rg_valid
	add	hl,de
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ret

; ----------------------------------------------------------------------
; Routine: rf_fill
;
; Purpose:
;   Fill current ring with consecutive controller blocks.
; Entry:
;   rd_file/fr_blk/fr_count initialized; serialized current ring/cache
;   metadata.
; Exit:
;   DE 0 or negative, fr_blk advanced over completed blocks; partial ring
;   contents retained after later error.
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
;   rf_fill: fill the current ring with up to fr_count consecutive blocks of
;     rd_file from the aligned offset fr_blk, from the card, each kept in a
;     cache slot when the file is cached.  Stops after a short (end-of-file)
;     block and before a block the cache holds.  0 or a negative error in
;     DE; a failure after the first block keeps the blocks already in the
;     ring.  fr_blk is left past the last block read.
;
;   Implementation walkthrough:
;     1. Set bounded consecutive-block target from current file/request.
;     2. Transfer missing blocks from controller before cache publication.
;     3. Keep completed blocks and optional cache entries; short read ends
;     fill.
;     4. Publish retained ring extent and return 0/error; partial prior
;     blocks may remain.
;
; ----------------------------------------------------------------------
	; Phase 1 — Set bounded consecutive-block target from current
	; file/request.
rf_fill:
	xor	a
	ld	(_iocfat_ring_key),a
	ld	(_iocfat_ring_count),a
	ld	(rf_i),a
	ld	hl,(fr_blk)
	ld	(_iocfat_ring_first),hl
	ld	hl,(fr_blk + 2)
	ld	(_iocfat_ring_first + 2),hl
	ld	hl,(_iocfat_ring_address)
	ld	(rf_dst),hl
	ld	de,#0
	ld	a,(fr_count)
	or	a
	ret	z
	call	rf_key
	bit	KEY_UNCACHED,a
	jr	z,rf_block
	ld	a,(_iocfat_run)
	or	a
	jr	z,rf_block
	ld	a,(fr_count)
	cp	#2
	jr	c,rf_block
	; One FS2_READ_RUN for the whole fill: its blocks land in the ring
	; back to back.  The count stops at the end of the file, so only the
	; last block can be short.
	add	a,a
	ld	h,a
	ld	l,#0
	push	hl			; the length, saved over the transfer
	ld	de,(rf_dst)
	push	de			; data
	push	hl			; length
	call	rf_transfer_at
	ld	a,#FS2_CMD_READ_RUN
	call	_iocfat_transfer
	pop	hl
	bit	7,d
	ret	nz			; an error: an empty ring
	ld	a,d
	or	e
	ret	z			; the end: an empty ring
	; The last block holds what is past the full ones: more than none.
	dec	h
	dec	h			; HL = (count - 1) * 512
	ex	de,hl
	or	a
	sbc	hl,de
	ex	de,hl
	jr	c,rf_eio
	jr	z,rf_eio
	ld	hl,#rg_valid
	ld	a,(fr_count)
	ld	b,a
rf_full:
	dec	b
	jr	z,rf_last
	ld	(hl),#0
	inc	hl
	ld	(hl),#2
	inc	hl
	jr	rf_full
rf_last:
	ld	(hl),e
	inc	hl
	ld	(hl),d
	ld	a,(fr_count)
	ld	(_iocfat_ring_count),a
	call	rf_key
	ld	(_iocfat_ring_key),a
	ld	de,#0
	ret
rf_eio:
	ld	de,#E_IO
	ret

rf_block:
	; A cached block ends the fill: the read delivers it from its slot.
	; The first block is never cached here (the read delivers a cached
	; block before it fills).
	ld	a,(rf_i)
	or	a
	jr	z,rf_read
	call	rf_key
	bit	KEY_UNCACHED,a
	jr	nz,rf_read
	call	cf_find
	inc	a
	jp	nz,rf_done
	; Phase 2 — Transfer missing blocks from controller before cache
	; publication.
rf_read:
	ld	hl,(rf_dst)
	push	hl			; data
	ld	hl,#0x0200
	push	hl			; length
	call	rf_transfer_at
	ld	a,#FS2_CMD_READ
	call	_iocfat_transfer
	bit	7,d
	jr	z,rf_got
	ld	a,(rf_i)
	or	a
	ret	z			; the first block: the error
	jp	rf_done
	; Phase 3 — Keep completed blocks and optional cache entries; short read
	; ends fill.
rf_got:
	ld	(rf_valid),de
	call	rf_key
	bit	KEY_UNCACHED,a
	jr	nz,rf_ring
	ld	a,d
	or	e
	jr	z,rf_ring
	; Keep the block in a cache slot (its key only once it is there).
	call	cv_victim
	ld	(rf_slot),a
	call	cs_rec
	ld	(hl),#0
	ld	hl,(rf_valid)
	push	hl			; length
	ld	de,(rf_dst)
	ld	a,(rf_slot)
	add	a,a
	ld	h,a
	ld	l,#0
	ld	bc,#API_BULK_WRITE
	call	rd_api
	bit	7,d
	jr	nz,rf_ring
	call	rf_key
	push	af
	ld	a,(rf_slot)
	call	cs_rec
	pop	af
	ld	(hl),a			; key
	inc	hl
	ld	de,(rf_valid)
	ld	(hl),e
	inc	hl
	ld	(hl),d			; valid
	inc	hl
	ld	de,(fr_blk)
	ld	(hl),e
	inc	hl
	ld	(hl),d
	inc	hl
	ld	de,(fr_blk + 2)
	ld	(hl),e
	inc	hl
	ld	(hl),d			; block
	inc	hl
	call	tk_stamp
rf_ring:
	ld	a,(rf_i)
	call	fr_valid
	ld	de,(rf_valid)
	dec	hl
	ld	(hl),e
	inc	hl
	ld	(hl),d
	ld	hl,#rf_i
	inc	(hl)
	ld	a,(hl)
	ld	(_iocfat_ring_count),a
	call	rf_key
	ld	(_iocfat_ring_key),a
	ld	a,d
	cp	#2
	jr	c,rf_done		; a short block: the end of the file
	ld	a,(rf_i)
	ld	hl,#fr_count
	cp	(hl)
	jr	nc,rf_done
	ld	hl,#fr_blk + 1
	ld	a,(hl)
	add	a,#2
	ld	(hl),a
	inc	hl
	ld	a,(hl)
	adc	a,#0
	ld	(hl),a
	inc	hl
	ld	a,(hl)
	adc	a,#0
	ld	(hl),a
	ld	hl,(rf_dst)
	inc	h
	inc	h
	ld	(rf_dst),hl
	jp	rf_block
	; Phase 4 — Publish retained ring extent and return 0/error; partial prior
	; blocks may remain.
rf_done:
	ld	de,#0
	ret

; ----------------------------------------------------------------------
; Routine: rf_key
;
; Purpose:
;   Read current FILE cache identity key.
; Entry:
;   rd_file points to live FILE.
; Exit:
;   A=FILE key; no validation or mutation.
; Clobbers:
;   A,BC,HL,flags; DE/IX/IY/alternate sets untouched locally.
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
;   A = rd_file's key.  BC and HL are clobbered.
;
; ----------------------------------------------------------------------
rf_key:
	ld	hl,(rd_file)
	ld	bc,#FILE_KEY
	add	hl,bc
	ld	a,(hl)
	ret

; ----------------------------------------------------------------------
; Routine: rf_transfer_at
;
; Purpose:
;   Arrange aligned offset and controller token for transfer.
; Entry:
;   fr_blk four-byte offset, rd_file valid FILE, normal helper CALL frame.
; Exit:
;   DE=FILE token; four-byte offset inserted below helper return for
;   subsequent transfer call.
; Clobbers:
;   BC,DE,HL; AF/IX/IY/alternate sets untouched locally.
; Stack:
;   Pop return to BC, push offset high/low then return; inserted four
;   bytes remain as transfer arguments. Caller/transfer owns their
;   removal; no stack switch.
; Mapping:
;   Driver code/state and all borrowed buffers remain mapped; no local DAT
;   write.
; Interrupts:
;   No local DI/EI; caller serializes state and hardware ownership.
;
;
; Algorithm details:
;   Push fr_blk (the transfer's offset) under the return address and load
;   DE with rd_file's token, for an iocfat_transfer call.
;
; ----------------------------------------------------------------------
rf_transfer_at:
	pop	bc
	ld	hl,(fr_blk + 2)
	push	hl
	ld	hl,(fr_blk)
	push	hl
	push	bc
	ld	hl,(rd_file)
	inc	hl
	inc	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ret

	.area _DRIVER_IO
; The current ring (its fields public for iocfat.c and iocfat_cfile.asm),
; then the other handle slot's, the same 12 bytes.
_iocfat_ring_first::
	.ds	4			; the first block's file offset
_iocfat_ring_address::
	.ds	2			; its half of iocfat_ring
rg_valid:
	.ds	4			; each block's valid bytes
_iocfat_ring_count::
	.ds	1
_iocfat_ring_key::
	.ds	1			; 0 = empty
rg_other:
	.ds	4
_iocfat_ring1_address::
	.ds	RING_STATE - 4
rg_slot:
	.ds	1			; the handle slot of the current ring
_iocfat_read_done::
	.ds	2
rd_file:
	.ds	2
rd_left:
	.ds	2			; the request's bytes still to read
rd_lent:
	.ds	2
fr_desc:
	.ds	1
fr_at:
	.ds	2
fr_blk:
	.ds	4
fr_within:
	.ds	2
fr_slot:
	.ds	1
fr_index:
	.ds	1
fr_last:
	.ds	2
fr_from:
	.ds	2
fr_run:
	.ds	2
fr_n:
	.ds	2
fr_count:
	.ds	1
rf_i:
	.ds	1
rf_dst:
	.ds	2
rf_valid:
	.ds	2
rf_slot:
	.ds	1
cv_age:
	.ds	2
cv_best:
	.ds	1
