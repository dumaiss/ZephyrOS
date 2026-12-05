# KonaOS Native Syscall ABI

The interface between native programs and the nucleus. C names, layouts
inside the kernel and SDCC calling conventions are not part of it. Every
argument block below is declared in `abi/kos/` and pinned there with
static assertions; programs normally use the SDK wrappers (`docs/sdk.md`)
instead of calling the gate directly.

## 1. Entry and return

```text
entry   RST 30h        (page-zero vector at 0030h: JP kos_syscall_entry)
        A  = syscall number
        HL = argument block

return  carry clear: success, HL = result
        carry set:   failure, A = KOS_E* error code
```

| register | contract |
|---|---|
| `A` | the error code on failure; unspecified on success |
| `HL` | the result |
| `BC`, `DE`, `IX`, `IY` | preserved |
| `SP` | restored |
| the latch | restored exactly, bank and page included |
| other flags, alternate registers | unspecified |

**Argument blocks** must lie in the caller window `0100h-1FFFh`, which
stays visible while the nucleus runs; a block anywhere else is refused with
carry set and `KOS_EINVAL` before any of it is read. **Data buffers** named
inside a block may lie anywhere in `0100h-DFFFh` of the caller's bank.
Unassigned numbers return `KOS_ENOSYS`.

## 2. How the gate crosses

```text
program, mode 10 over bank N
  RST 30h                        the return address is pushed on the caller's stack
  JP kos_syscall_entry           page zero
common memory, still mode 10:
  save A, snapshot IFF2, DI
  save the caller SP without a push   (the caller's stack may be in 2000h-DFFFh,
                                       which disappears in mode 11)
  check mode 10 and a bank 0-6; anything else is fatal
  save the whole caller latch
  switch SP to the common gate stack; push BC, DE, IX, IY
  write (N & 07h) | 18h              mode 11, page field cleared
  EI when the caller had interrupts on
mode 11: kos_syscall_dispatch         the body runs with the caller's state
return, in common memory:
  DI                            masked again before the gate's own state
  stage HL, A and carry; pop BC, DE, IX, IY
  write the saved latch back         (bank and page restored exactly)
  restore the caller SP; rebuild A, HL, carry
  restore the caller's interrupt state
  RET
```

The gate is single-entry: one syscall is in flight at a time. Every step
that touches the crossing's own state - the saved registers, the stack
switch, the mapping, the result cells - runs masked; the **body** runs
with the caller's interrupt state, because a masked body would hold the
CTC's one pending request until its next tick was already lost. Masking
inside a body is therefore explicit and bounded: the copy primitives, ROM
access, the IOC frame exchange and bulk receive (architecture 4.5). The
IRQ executive keeps its own state and stacks, so it never sees a
half-made crossing, and a delivery taken anywhere in the body - on the
gate stack, in nucleus code or in a driver call - saves into the IRQ
transition reservation and restores the exact latch.

## 3. Interrupt delivery

Interrupts are not a syscall interface, but they can arrive at any
instruction boundary once a program enables them, so their contract is
part of the ABI:

- IM2 with `I = FDh`; vector page `FD00h-FDFFh` plus the guard byte at
  `FE00h`; vector `FFh` resolves to `irq_ff_unexpected`.
- Preserved across delivery: `AF BC DE HL IX IY`, the alternate set, `SP`,
  the exact latch (bank, mode and page) and `PC` (through `RETI`). `I`
  stays `FDh`.
- Delivery from mode 10 enters mode 11 over the interrupted bank; from mode
  11 it keeps that mode. Either way it restores the saved latch exactly on
  exit, so an interrupted aperture or window is unchanged.
- Handlers run on the ISR stack with interrupts masked; there is no
  nesting. The executive executes the final `RETI`.
- A syscall **body** runs with the caller's interrupt state (section 2),
  so a handler can arrive inside one: it is reentrant with respect to the
  gate because it keeps its own state and stacks and restores the exact
  latch. The registry it dispatches through is mutated under
  `irq_arch_lock`, so a claim or release from a body cannot be seen
  half-made.

## 4. Syscalls

| number | name | block (in) | result |
|---|---|---|---|
| `00h` | `EXIT` | `{status:u16}` | does not return |
| `04h` | `GETINFO` | record at the block | `HL` = 6 |
| `05h` | `EXEC` | `{path:u16, length:u16, args:u16, args_length:u16}` | `HL` = the child's exit status |
| `06h` | `BIND` | `{path:u16, length:u16, flags:u16, type:u8 out, reserved:u8}` | `HL` = handle; `type` written |
| `07h` | `CALL` | `{handle:u8, op:u8, flags:u8, frame_length:u8, buffer:u16, length:u16, direction:u8, reserved:u8, frame:32, status:i16}` | `HL` = the protocol status |
| `08h` | `UNBIND` | `{handle:u8}` | `HL` = 0 |
| `09h` | `NS_ENUM` | `{path:u16, length:u16, cookie:u16 in/out, out:u16, out_size:u16, count:u16 out}` | `HL` = entries written |
| `0Ah` | `CHDIR` | `{path:u16, length:u16}` | `HL` = 0 |
| `0Bh` | `GETCWD` | `{buffer:u16, length:u16}` | `HL` = length without the NUL |
| `0Ch` | `REBOOT` | none | does not return; `KOS_EBUSY` while a program holds the real-time interrupt |
| `0Dh` | `NOTIFY` | `{handle:u8, reserved:u8, handler:u16, trampoline:u16}` | `HL` = 0 |
| `0Eh` | `EVENT_RETURN` | none | does not return |
| `0Fh` | `PERSONALITY` | `{list:u16, count:u8, reserved:u8, entry:u16}` | Mk2 only (section 8.4): does not return; `KOS_ENOSYS` on Mk1 |
| `10h` | `RT_REGISTER` | `{handler:u16}` | `HL` = 0; the handler must lie in the RT region (`KOS_EINVAL`), `KOS_EBUSY` while another program holds it |
| `11h` | `RT_RELEASE` | none | `HL` = 0 |
| `12h` | `RT_INFO` | `{buffer:u16}` | 8-byte record at `buffer`: region base, size, held (0 free, 1 the caller, 2 another program) |
| `20h` | `XMEM_ALLOC` | `{size:u16, flags:u16}` | `HL` = object handle |
| `21h` | `XMEM_FREE` | `{handle:u16}` | `HL` = 0 |
| `22h` | `XMEM_READ` | `{handle:u16, offset:u16, buffer:u16, length:u16}` (Mk2: plus `offset_high:u8, reserved:u8`) | `HL` = bytes moved |
| `23h` | `XMEM_WRITE` | as `XMEM_READ` | `HL` = bytes moved |
| `24h` | `XMEM_INFO` | `{handle:u16, buffer:u16}` | 8-byte record at `buffer` |
| `25h` | `XMEM_MAP` | `{handle:u16, address:u16 out}` | `HL` = map token |
| `26h` | `SEG_INFO` | `{segment:u8, reserved:u8, buffer:u16}` | 8-byte record at `buffer` (Mk2: 12 bytes, section 8.3) |
| `27h` | `SEG_MAP` | `{segment:u8, reserved:u8}` | `HL` = map token |
| `28h`-`2Dh` | `DIAG_*` | section 9 | |
| `2Eh` | `VIEW_PREPARE` | `{handle:u16, offset:u16, offset_high:u8, zone:u8, length:u16, address:u16 out, span:u16 out}` | Mk2 only (section 8.3): `HL` = view id; `KOS_ENOSYS` on Mk1 |
| `2Fh` | `VIEW_RELEASE` | `{view:u8, reserved:u8}` | Mk2 only (section 8.3): `HL` = 0; `KOS_ENOSYS` on Mk1 |

Paths in every block are 1..127 bytes with no NUL, in `0100h-DFFFh`,
resolved against the process's CWD. A zero length, an over-long path, an
embedded NUL or a buffer outside the window is `KOS_EINVAL`.

## 5. Processes

### 5.1 `EXIT`

Records the status, unbinds every handle the process owns, frees its
extended-memory objects, its segments and its bank, and resumes the parent
after its `EXEC`. A block outside the window ends the process with status
`KOS_EFAULT`. A program that returns from its entry with `RET` instead of
exiting is caught by a common trap and ends the same way: a process never
unwinds into the kernel or into another process.

### 5.2 `GETINFO`

Writes a six-byte record and returns 6:

| offset | size | field |
|---|---|---|
| 0 | 1 | `size` = 6 |
| 1 | 1 | `abi` = 1 |
| 2 | 1 | `pid`, the process slot 0-6 |
| 3 | 1 | `bank`, the primary bank |
| 4 | 2 | `flags`: bit 0 = the parent is the kernel launcher |

### 5.3 `EXEC`

Runs a child to completion and returns its exit status. It is synchronous:
there is no `wait` and no asynchronous spawn.

- `path` is resolved through the namespace. It is staged in the fixed-core
  VFS workspace, because the owning provider (possibly a bank-6 driver)
  reads it.
- `args` is a raw tail of `args_length` bytes (0..125) in `0100h-DFFFh`,
  copied byte-exact into the child's startup block. The kernel never
  splits or interprets it. Length 0 means no arguments.
- The child gets a fresh primary bank, its own page zero, standard handles
  1 and 2, a copy of the parent's CWD, and nothing else. Its `chdir` never
  affects the parent. It starts with P = 0, and the parent's latch,
  including P, is restored when it exits.
- At most 4 user processes form one chain; the next `EXEC` is refused.
- Every fallible step happens before the child is entered; a failure frees
  everything allocated for it.

| condition | error (carry set) |
|---|---|
| missing file | `KOS_ENOENT` |
| a directory | `KOS_EISDIR` |
| no card behind `/fs` | `KOS_ENODEV` |
| malformed, oversize, wrong-format or wrong-ABI EXE (a bad zone declaration included), or not an EXE entry in `/system` | `KOS_EINVAL` |
| an EXE built for another CPU board (its header's `board`) | `KOS_EBOARD` |
| bad block, tail over 125 bytes, tail outside the window | `KOS_EINVAL` |
| no free slot, bank or auxiliary space | `KOS_ENOSPC` |
| depth limit reached, or the gate frame too large | `KOS_EBUSY` |
| a provider read error | passed through |

### 5.4 The startup block

Every program is entered with `HL = 0080h`, its startup block v1:

```text
0080h  u8   version = 1
0081h  u8   tail_length (0..125)
0082h  u8   tail[126]: tail_length bytes, then one NUL
```

Every program gets a valid block; with no arguments `tail_length` is 0.
The block is below `0100h`, so a program copies the tail into its own data
before passing it to a syscall. The SDK's startup code stores the block for
`startup()` and never modifies it; `splitargs()` parses a copy.

### 5.5 The warm reboot

`REBOOT` (`0Ch`) restarts the machine from the beginning: the kernel masks
interrupts, stops every CTC channel it may have left programmed
(`platform_ctc_quiesce_all`: the tick, the event timer, and the two
channels no image programs), writes the banking latch for the reset mode
and jumps to `0000h`. The ROM reset vector
then re-copies the operating system from ROM exactly as at power-on, and
the boot path runs from the first instruction. Nothing in RAM is trusted
across the jump — every buffer, driver state and open object belongs to the
machine that is going away.

No peripheral gets a hardware reset: a warm reboot is invisible to the
V9958, the SIO, the CTC, the IOC and the keyboard controller. Each driver's
bring-up therefore programs its device fully from any state rather than
from power-on defaults, which is what makes the reboot indistinguishable
from a cold start (`docs/devices.md` section 15).

On the Mk2 board (architecture 2.7.5) `REBOOT` is a reset: the IOC
driver sends the IO controller its reset command, the controller holds
the Z80 in reset, stops the real-time clock and releases it into the
pass-mode ROM view, and the bootstrap runs from the first instruction.
The call returns only when no reset came: `KOS_ENODEV` in a build without
the IOC driver, `KOS_EIO` when the controller did not take the command.

The SDK wrapper is `void reboot(void)`; it does not return. The monitor's
`B` command and the shell's `reboot` built-in call it.

## 6. Objects and the namespace

### 6.1 `BIND`

Resolves a name and binds an instance: `HL` is the handle (3 or more),
`type` is the 8-bit protocol type actually resolved (`KOS_TYPE_*` in
`abi/kos/object.h`). The caller passes no expected type. `flags` is
interpreted by the provider: open flags for files (`KFS_O_READ`, `WRITE`,
`CREATE`, `EXCL`, `TRUNC`), zero for most devices. Failure is `-KOS_E*`
in `HL`: `KOS_ENOENT` for an unknown name, `KOS_EMFILE` when the 12-entry
handle table is full, `KOS_ENODEV` for `/fs` without a card.

A DEVICE bind defines one flag: `KOS_BIND_EXCLUSIVE` (`8000h`,
`abi/kos/object.h`). It asks the device for a takeover — the caller may
then write the device's ports or reprogram it beyond the protocol — and
two failures come with it: a device whose driver declares no release
notification answers `-KOS_ENOTSUP`, and a device another handle already
holds exclusively answers `-KOS_EBUSY`. The takeover contract is
`docs/devices.md` section 15. Files and the other providers define no
exclusive flag, so `KOS_BIND_EXCLUSIVE` there is `-KOS_EINVAL`.

What a takeover permits is the device's protocol answer: the video driver
serves `KVIDEO_OP_DIRECT_INFO` (6, `abi/kos/protocol.h`) only to its
exclusive holder, replying with the struct `kvideo_direct_info`
(`abi/kos/kvideo.h`) — the backend, the capability flags, the VRAM size
and the ports the holder writes directly. `libgfx` consumes it
(`docs/gfx-sdk.md`). The serial driver lists its ports and baud rate with
`KSIO_OP_INFO` (5) on any handle, and while the port is held exclusively
it leaves them to the holder (`kos/serial.h`, `docs/devices.md`
section 3).

Paths are routed by the first component, case-insensitively, to the three
roots: `/fs` (the filesystem driver), `/system` (ROMFS) and `/dev` (the
publication table). `/` itself lists the three roots and is not bindable.

### 6.2 `CALL`

One protocol operation on a handle. The frame is 32 bytes; its meaning is
the handle's protocol (`abi/kos/protocol.h`).

**Two result channels.**

- **Carry set, `A` = `KOS_EINVAL`:** the request never reached the IPC
  layer: the block was outside the window, `frame_length` was 0 or above
  32, a reserved byte was not zero, or `handle` is not one of the caller's
  bound handles (unknown, released, stale or another process's).
- **Carry clear, `HL` = the status** (also written to `status`, and the
  reply frame written back into the block): 0 or positive is the driver's
  result. Negative is `-KOS_E*`, either a driver's protocol error or a
  refusal by the IPC layer:

  | refusal | error |
  |---|---|
  | forged or released descriptor id | `KOS_EINVAL` |
  | `offset + length` past the descriptor | `KOS_EINVAL` |
  | re-entry into a non-re-entrant endpoint | `KOS_EBUSY` |
  | nesting deeper than 4 | `KOS_ENOSPC` |

A negative status with carry clear is a normal reply, not a syscall
failure.

**A failed read.** When a call that names an OUT buffer fails - a FILE
`read` (`KFILE_OP_READ`) with a negative status - the bytes of the
requested range are unspecified (a device may have received a packet into
the buffer before its header or check failed); bytes outside the range are
unchanged, and the file position is not advanced.

**The descriptor.** One optional caller buffer per call, named by `buffer`,
`length` and `direction` (`KOS_IPC_DESC_IN` = 0, the caller supplies data;
`KOS_IPC_DESC_OUT` = 1, the caller receives it). `length` 0 means no buffer,
and the frame's `desc` is `KOS_IPC_DESC_NONE` (`FFh`). Otherwise:

- the buffer must lie in `0100h-DFFFh` of the caller's bank or in common
  memory, and be at most `KOS_IPC_DESC_MAX` (4,096) bytes;
- the nucleus captures it at entry from the caller's saved latch and hands
  the driver a small id; the driver never sees the address;
- drivers reach it only through the nucleus: `copy_in`/`copy_out`, which
  check `offset + length` on every use, or a borrow of part of it as plain
  memory (Mk2: a page-0 buffer at `0105h-1FFFh`, clear of the call block),
  which the nucleus bounds the same way and ends with the call;
- an id is valid only below the level that captured it, so ids flow down a
  call chain and a driver can never forge one;
- with a non-zero saved page, a buffer wholly inside `8000h-BFFFh` names the
  far bank in the aperture; a buffer that crosses the aperture's edge is
  refused.

**Copy paths.** The nucleus picks one per request; all are correct:

| path | when | how |
|---|---|---|
| A | caller buffer in `0000h-1FFFh` or in common | one `LDIR` in mode 11 |
| B | caller buffer in its bank clear of `8000h-BFFFh`, driver buffer in bank 6 `8000h-BFFFh` | one `LDIR` in mode 10 over the caller's bank with page 1; the latch is restored exactly; interruptible |
| C | anything else | chunked through the common bank-copy gate (slow) |

Page 1 is internal: no program ever receives a bank-6 latch.

**Nesting.** At most 4 levels. An endpoint marked `KOS_IPC_EP_REENTRANT` may
be re-entered; any other refuses a call while it is active. A driver runs on
the fixed driver stack with its page mapped. An interrupt during a call
runs the owning driver's handler with a restricted API (no calls, no
copies) on the ISR stack and restores the latch exactly.

### 6.3 `UNBIND`

Releases a handle the caller owns. A foreign handle, an unbound number or
a standard handle (1 or 2) is `-KOS_EINVAL`.

A released DEVICE handle tells the driver its instance went away, and an
exclusive one tells it that the takeover ended, so the driver can restore
what the program changed. The notification is the driver's own business:
its result is ignored and `UNBIND` still answers 0.

### 6.4 Standard handles

`KOS_HANDLE_STDOUT` (1) and `KOS_HANDLE_STDIN` (2) are bound to
`/dev/console` when each process starts, if the build has a console
driver. `BIND` never returns them. A child gets its own pair; no other
handle passes to a child. Process exit unbinds every handle.

### 6.5 `NS_ENUM`

Writes up to `out_size / 28` entries of `KOS_NS_ENTRY_SIZE` (28) bytes,
starting at the index in `cookie`, and writes the next index back:

```text
u8   type          the protocol type, or 0 for a container
u8   flags         KOS_NS_ENTRY_CONTAINER: further components may follow
u8   name_length
u8   reserved
char name[24]      NUL-terminated, zero-padded
```

Below `/fs` the filesystem driver supplies the entries. `/dev/input` and
`/dev/serial` are containers.

### 6.6 `CHDIR`, `GETCWD`

`CHDIR` asks the owning provider whether the path is a traversable
location and stores the canonical path; it binds nothing. `GETCWD` writes
the NUL-terminated path and returns its length; a buffer too small is
`KOS_EINVAL`.

### 6.7 `NOTIFY` and `EVENT_RETURN`

A program subscribes to events on a device handle it holds (`NOTIFY`), and
the nucleus delivers them when it is the program's turn to run again.

**`NOTIFY`.** One subscription per (process, handle) pair. `handle` is a
bound device handle, `handler` the signal handler and `trampoline` the
libkos entry the nucleus `RETI`s to (`kos/event.h`'s `notify()` fills it
in; a program never writes them itself). A second `NOTIFY` on the same
handle replaces the handler; `trampoline` 0 or a `reserved` byte that is
not zero is `-KOS_EINVAL`. `-KOS_ENOSPC` when the four subscription slots
are taken, `-KOS_ENOTSUP` when the endpoint does not serve events. The
nucleus tells the driver through `KOS_OP_SUBSCRIBE` on the same handle,
with the subscription id in `arg0` (0 unsubscribes); a driver that refuses
makes `NOTIFY` fail.

**Delivery.** The nucleus checks for a deliverable subscription at exactly
two points, and only for the process the check is returning to:

| the process ... | delivery |
|---|---|
| is running its own code (an interrupt ends) | now, before the interrupted instruction |
| is inside its own syscall or `CALL` (the call ends) | now, before the result registers are rebuilt |
| is inside its own handler | held: never nested |
| has a child running | dropped, counted in `missed` |
| has exited or unbound the handle | the subscription is gone |

Events coalesce: the handler receives `count` (the events that arrived
since the last delivery, saturating at `FFFFh`) and `missed` (the events
dropped while it was not running). Nothing is queued, and the handler
returns through `EVENT_RETURN`, which is the trampoline's job.

**`EVENT_RETURN`.** Its own number, in `A`, with no argument block, called
by the libkos trampoline after the handler returns - not by programs. The
nucleus either hands out the next pending event through the same frame or
restores the exact interrupted state (latch, registers, PC, SP) and returns
to it. Calling it without a delivery in progress is `-KOS_EINVAL`.

Because the delivery frame is built on the program's own stack and the
handler runs below it, the frame and the handler's own use must both fit in
the stack the program reserved (`docs/sdk.md`); the reserved stack never
sits in the `8000h-BFFFh` aperture, which the frame may not either.

## 7. Console

Console I/O is not a syscall: the SDK speaks the `CONSOLE` protocol
through the standard handles.

| SDK function | operation | descriptor |
|---|---|---|
| `console_write(buf, len)` | `KCONSOLE_OP_WRITE` | in: the caller's buffer |
| `console_read(buf, len)` | `KCONSOLE_OP_READ` (returns what is pending) | out: the caller's buffer |
| `console_poll()` | `KCONSOLE_OP_POLL` | none |
| `putchar(ch)` | `KCONSOLE_OP_PUTC` | none |
| — | `KCONSOLE_OP_RESET` (5) | none |
| `console_render(stream, len)` | `KCONSOLE_OP_RENDER` (6) | in: one versioned render stream |
| `console_info(&info)` | `KCONSOLE_OP_INFO` (7) | none; the reply payload is `struct kconsole_info` |

The version-1 render stream (`kos/console_render.h`) carries absolute TEXT,
INVERT and STATE records plus SCROLL. SCROLL moves one full-width region by
one logical row (`UP` or `DOWN`) and blanks the exposed row with its supplied
attribute. A backend validates the complete descriptor before changing the
display.

`KCONSOLE_OP_RESET` puts the terminal back to its start state and empties
the input queue; a console whose output driver owns the display forwards
the display reset to it. The kernel runs it before every start of the
boot program, so no program inherits a terminal another program left
behind (`docs/devices.md` section 15).

`getchar`, `console_puts` and `console_readline` are built on these. A
process without standard handles gets `-KOS_EINVAL`. The build decides which
console driver answers; the program cannot tell. The early console and the
panic path are nucleus code and need no driver.

## 8. Extended memory and segments

### 8.1 `XMEM_*`

- `ALLOC`: `flags` is `KOS_XMEM_FLAG_NONE` or `KOS_XMEM_FLAG_MAPPABLE` (at
  most 16 KiB, placed in the aperture slice). Any other bit, a zero size or
  a mappable size over 16 KiB is `-KOS_EINVAL`. A size over 32 KiB, a full
  object table or no fitting run is `-KOS_ENOSPC`. The size rounds up to
  whole 8 KiB slots; placement is never visible.
- **Contents are undefined.** Nothing is pre-zeroed.
- `READ`, `WRITE`: every range is checked before a byte moves; a copy-gate
  failure is `-KOS_EFAULT`.
- `INFO` writes `requested`, `allocated`, `flags` and `type`
  (`KOS_XMEM_TYPE_RUNTIME`, or `KOS_XMEM_TYPE_SEGMENT` for a data segment),
  never a bank or slot.
- `FREE` refuses a segment's handle: segments are released at exit.
- `MAP` returns the token that opens the aperture onto a mappable object,
  and the object's address there (`8000h` or `A000h`). A stale, foreign or
  non-mappable handle is `-KOS_EINVAL`. Tokens name only banks 0-5
  (P = 2-7).
- Handles are owner-tagged and generation-counted: a freed and reused entry
  yields a different handle. A child inherits no object.

The SDK opens and closes the aperture without a syscall:
`aperture_open(token)` writes the token and returns the previous latch;
`aperture_close(previous)` writes it back.

### 8.2 `SEG_INFO`, `SEG_MAP`

Segments are the program's own container segments, ids `1..segment_count`
in table order (far-code segments first). `SEG_INFO` writes:

```text
offset 0  u16  size     image + BSS
offset 2  u8   kind     KOS_SEG_KIND_FAR_CODE (1) or KOS_SEG_KIND_DATA (2)
offset 3  u8   state    KOS_SEG_STATE_LOADED
offset 4  u16  handle   a data segment's object handle; 0 for far code
offset 6  u16  flags    KOS_XMEM_FLAG_MAPPABLE for a mappable data segment
```

- A data segment is an extended-memory object of type `SEGMENT`; `XMEM_READ`
  and `XMEM_WRITE` take its handle, and a mappable one is opened with
  `XMEM_MAP`.
- `SEG_MAP` returns the token of a far-code segment, which is always at
  `8000h`. A data segment's id, an unknown id or a bad block is
  `-KOS_EINVAL`.
- A syscall made from far code may name a buffer inside the open aperture
  (the buffer identity rule).
- Every segment is placed at load or the exec fails, so a live segment is
  always `LOADED`.

The SDK wrappers are `seginfo`, `segmap`, `farcall`, the `__banked`
trampoline and `farmap`/`farunmap` (`docs/sdk.md`).

### 8.3 Zephyr-80 Mk2

On the Mk2 board (architecture 2.7.6; `KOS_BOARD_MK2` selects the
board-conditional parts of `kos/xmem.h`) the family keeps its numbers,
blocks, records and error rules. An object is a list of 8 KiB pages;
nothing about them is visible.

- `ALLOC`: an object is up to sixteen 8 KiB pages (128 KiB). `size`
  counts bytes, rounded up to whole 8 KiB units, at most
  `KOS_XMEM_MAX_OBJECT` (56 KiB); with `KOS_XMEM_FLAG_UNITS` (`0002h`) it
  counts units instead, 1 to `KOS_XMEM_MAX_UNITS` (16). A zero size or
  any other flag (`MAPPABLE` included) is `-KOS_EINVAL`; a larger size (bytes over 56 KiB, units over
  16), a full object table (32 objects system-wide) or too few free pages
  is `-KOS_ENOSPC`, and an allocation takes all its pages or none.
  Contents are undefined.
- `READ`, `WRITE`: the block is 10 bytes,
  `{handle:u16, offset:u16, buffer:u16, length:u16, offset_high:u8,
  reserved:u8}`, and the object offset is `offset_high << 16 | offset`
  (24 bits; `reserved` is 0). The buffer lies in `0100h-DFFFh`, so one
  request moves at most 56,063 bytes, and the range inside the object
  (`-KOS_EINVAL`, checked in 24 bits before a byte moves; an offset equal
  to the object's size is valid with length 0). The buffer is resolved
  through the caller's current mapping, open views and activations
  included, so it may also straddle a zone's edges; the bytes move
  directly between the caller's pages and the object's.
- `INFO` reports `allocated` in whole 8 KiB units, or for a `UNITS`
  object `requested` and `allocated` in units and `flags` with
  `KOS_XMEM_FLAG_UNITS`; `type` is `KOS_XMEM_TYPE_RUNTIME`, or
  `KOS_XMEM_TYPE_SEGMENT` for a loader segment.
- `MAP` (`25h`) and `SEG_MAP` (`27h`) do not exist on Mk2: `KOS_ENOSYS`.
- `FREE` of an object with an open view is `KOS_EBUSY`, nothing changed
  (close its views first); otherwise its prepared views are released
  with it and their ids are stale. Freeing the object the window shows
  closes the window (handle 0, the program's own pages on return) and
  keeps every open view.
- **The view vector.** Every program page-0 image carries
  `JP kos_view_entry` at `0028h` (`KOS_VIEW_VECTOR`), beside the syscall
  vector at `0030h`. `RST 28h` opens, closes and replaces DATA views and
  enters and leaves CODE views (below) without crossing the syscall gate:

  ```text
  entry   RST 28h        H = 1 OPEN, 2 CLOSE or 5 REPLACE: L = a DATA view,
                         for REPLACE E = the view it replaces;
                         H = 3 ENTER: L = a CODE segment's view;
                         H = 4 LEAVE: L = an activation cookie
  return  carry clear:   HL = 0 (ENTER: HL = the cookie)
          carry set:     A = KOS_EINVAL, KOS_EBUSY or KOS_ENOSPC,
                         nothing changed
  ```

  Any other `H`, 0 included, is `KOS_EINVAL`. Each operation writes
  exactly its zone's entries with interrupts masked, in common memory
  and the fixed region. The call preserves the caller's interrupt
  state, `IX`, `IY` and the alternate set, and clobbers `AF`, `BC`,
  `DE`, `HL`.
- `SEG_INFO`: every segment of the format-4 container
  (`docs/exe-format.md` section 3.1) is an object of its own pages,
  placed at load (or the `EXEC` fails with `KOS_ENOSPC` when the pages,
  the 32 object entries or the view pool run out), holding the segment
  from its first byte. `SEG_INFO` writes a 12-byte record
  `{size:u16, kind:u8, state:u8, handle:u16, zone:u8, view:u8, base:u16,
  flags:u16}`: every segment's object handle (for `READ`, `WRITE` and
  views of a DATA zone), its zone id and the zone's base address (0 and
  0 for an unbound DATA blob), for a CODE segment (`kind` 3) the id of
  the view the loader prepared for it in its CODE zone (0 for DATA), and
  `flags` 0. A CODE segment's view is the same id at every call; it is
  pinned open until the program exits, so OPEN, CLOSE, REPLACE and
  `VIEW_RELEASE` refuse it (`KOS_EBUSY`), and no CODE segment shows in its
  zone by default. `FREE` refuses a segment's handle (`KOS_EINVAL`); exit
  releases it.
- **Views of a data zone.** A program declares up to four zones in its
  EXE header (`docs/exe-format.md`); each shows the program's own pages
  until a view is opened in it. A DATA zone shows views of objects; a
  CODE zone shows only the loader's views of the program's CODE
  segments.
  - `VIEW_PREPARE` (`2Eh`) checks, once, a range of one of the caller's
    objects (a runtime object or a segment) against one of its zones:
    the zone's first page will show the object page holding
    `offset_high << 16 | offset`, the following zone pages the object
    pages after it, and a zone page past the object's end the program's
    own page. It writes `address` (the zone's base plus
    `offset & 1FFFh`) and `span` (the bytes valid from there: at most
    `length`, the zone's end and the object's end) and returns the view
    id in `HL` (one byte, never 0); nothing is mapped. A bad block, a
    handle that is not one of the caller's live objects, an undeclared
    zone, a CODE zone, an offset outside the object (every
    `offset_high` of 2 or more is past 128 KiB, the largest object) or a
    zero `length` is `KOS_EINVAL`, and no record is taken; a full view
    pool (16 views system-wide) is `KOS_ENOSPC`.
  - The view vector opens and closes it (`H` = 1, 2, 5, `L` = the view
    id). OPEN shows the view's pages in exactly its zone's entries; a view
    already open is `KOS_EBUSY`. The views of a zone stack: CLOSE takes
    the zone's last opened view off and shows the one opened before it,
    or the program's own pages. CLOSE of any other open view is
    `KOS_EBUSY` (views close in reverse order), of a view that is not
    open `KOS_EINVAL`, and inside an event handler of a view opened
    outside it `KOS_EINVAL`. A dead, stale or foreign id or any other
    `H` is `KOS_EINVAL`. Different zones stack independently and show
    views together. A prepared view opens and closes any number of
    times. REPLACE puts the view `L` in the place of `E` on its zone's
    stack in one operation: the zone's entries show `L`, `E` is closed and
    the view below it is untouched. `L` is checked as OPEN checks it; `E`
    must be the last view opened in `L`'s zone (`KOS_EBUSY` otherwise,
    `KOS_EINVAL` when the zone shows none) and, inside an event handler,
    one the handler opened (`KOS_EINVAL`). On the simulator OPEN of a
    two-page zone costs about 830 T-states, CLOSE about 1,000 (to the
    view below) or 1,060 (to the program's own pages) and REPLACE about
    1,050, the `RST` included (`tests/test_mk2_transitions.py`).
  - **Activations of a CODE zone.** ENTER runs a CODE segment's view
    as a new activation on top of its zone: the zone's entries show the
    segment's pages (padded with the program's own pages where the
    segment is shorter than the zone) and `HL` is the activation's
    cookie, `80h | slot << 3 | generation`, never a view id. LEAVE of
    the zone's last activation shows the activation below it again, or
    the zone's own pages. Every ENTER is its own activation, also of a
    view already on top (A -> A), so the activations of a zone nest and
    end in reverse order; zones nest independently, and DATA views stay
    as they are. The activation pool holds 16 activations system-wide.
    ENTER of a dead, stale, foreign or DATA view is `KOS_EINVAL`, any
    ENTER inside an event handler `KOS_EBUSY` and ENTER with the pool
    full `KOS_ENOSPC`; LEAVE of a dead, stale or foreign cookie or of a
    view id is `KOS_EINVAL`, and LEAVE of a cookie that is not its
    zone's last activation, or any LEAVE inside an event handler,
    `KOS_EBUSY`. Exit ends every activation of the program (its cookies
    are stale for a later program); a suspended parent's stay. The SDK's
    veneers and `__banked` adapter make these calls (`docs/sdk.md`). On
    the simulator ENTER costs about 1,070 T-states (1,120 over another
    activation) and LEAVE about 1,150, the `RST` included
    (`tests/test_mk2_transitions.py`).
  - `VIEW_RELEASE` (`2Fh`) ends a view. An open view is `KOS_EBUSY`; a
    dead, stale or foreign id or a nonzero `reserved` byte is
    `KOS_EINVAL`. Freeing the view's object (`FREE`, above) and the
    program's exit end it too; a later program never sees its id live.
  - **Open views are part of the program's context.** A syscall or a
    file or device call made with views open names its buffers through
    them: a buffer in a view, across a zone's edge or in a zone with no
    view open (the program's own page) is the memory the program
    addresses. An interrupt returns to the exact views, and so does a
    parent's `EXEC` once the child exits (a child's views are its own:
    it cannot name the parent's). An event handler runs with the
    interrupted code's views open; the views it opens are its own, and
    `EVENT_RETURN` closes those it left open, so the interrupted code
    resumes with exactly its zones.
- `EXEC` loads format-4 containers only (`docs/exe-format.md` section
  2.2): any other format is `KOS_EINVAL`, a format-4 program built for
  the other board `KOS_EBOARD`. The launch sets SP to the container's
  `stack_top` and pushes the raw-return trap, then the entry: the entry
  sees `SP = stack_top - 2`, and a return from it exits `KOS_EFAULT`.
- Handles are owner-tagged and generation-counted; a child inherits no
  object, and exit releases every object and page the process owns.

### 8.4 `PERSONALITY` (Zephyr-80 Mk2)

`PERSONALITY` (`0Fh`, `abi/kos/xmem.h`) hands the machine to another
personality, a whole 64 KiB space the program built in its own
extended-memory pages, and never returns: leaving it takes a reset. It is
how ColecoGo starts a ColecoVision. On Mk1 the number is unassigned
(`KOS_ENOSYS`).

```text
block   {list:u16, count:u8, reserved:u8, entry:u16}
list    count records {handle:u16, page:u8, reserved:u8}, in 0100h-DFFFh
```

Record `n` names the object page (object offset `page * 2000h`) that
becomes logical page `n` (`n * 2000h`) of the personality's space, so `count` is
`KOS_PERSONALITY_PAGES` (8) and the space is any eight pages of any of
the caller's objects (one 8-unit object holds a full space). No physical
page number crosses the ABI.

- **Checked first.** A block outside the window, a count other than 8, a
  reserved byte that is not 0, a list outside the buffer window, a
  handle that is not one of the caller's live objects (freed, stale,
  foreign), a page past its object's end, or an entry whose two bytes
  below it hold the nucleus's switch code is `KOS_EINVAL`, and nothing
  has changed.
- **Teardown**, with interrupts masked from its first step, through each
  owner's stop path: the real-time vector back to its idle `RETN` and
  the IO controller's RT clock stopped (the release of `/dev/rtclock`'s
  exclusive hold), so no NMI follows; the sound card reset (`KSOUND_OP_RESET`),
  which also ends any stream; every CTC channel stopped
  (`platform_ctc_quiesce_all`, the timer tick and the event timer). The
  serial lanes and the IO controller's HID doorbell raise no Z80
  interrupt in any KonaOS image (WR1 = 00h), and the V9958 interrupts
  only while a program holds the display, so nothing else is running.
- **The switch** runs from the fixed region, which the system bank keeps
  mapped throughout: the copy windows get the program's own pages, the
  eight pages become the working DAT entries 8-15, mirror first (the
  common page leaves the working bank), `IM 1` is set, and the two bytes
  below `entry` in the system mapping become `OUT (C),A`; the jump there
  selects the working bank, and the next fetch is `entry` in the
  personality's space. The image starts with interrupts masked and `IM 1`, the RT
  clock and the CTC stopped.
- **Abandoned:** every process, object, handle, driver state, the
  console and the nucleus itself stay in their pages, unreachable; no
  page is freed. The video chip is the program's: it leaves the display
  as the personality needs it before the call (ColecoGo's TMS-era
  V9958 state, the VDP interrupt routed to the NMI), and nothing may
  draw on the console afterwards.

The SDK wrapper is `personality` (`docs/sdk.md`).

## 9. Diagnostics

For the monitor and the diagnostic tools; ordinary programs use drivers.
Every failure changes nothing, and every call restores the exact latch.

```text
28h  DIAG_MEM_READ     {bank:u8, reserved:u8, address:u16}  -> byte in HL
29h  DIAG_MEM_WRITE    {bank:u8, value:u8, address:u16}
2Ah  DIAG_IO_IN        {port:u8}                            -> byte in HL
2Bh  DIAG_IO_OUT       {port:u8, value:u8}
2Ch  DIAG_BANK_INFO    no block                             -> HL = mask << 8 | bank
2Dh  DIAG_SYSTEM_INFO  record at the block                  -> HL = 8
```

- `MEM_READ`: banks 0-6, `0000h-DFFFh`; `reserved` must be 0.
- `MEM_WRITE`: banks 0-6, `0100h-DFFFh` (page zero and common memory are
  protected).
- Bank 7, out-of-range addresses and wrap-around are `KOS_EINVAL`.
- `IO_IN`, `IO_OUT`: ports `10h-FFh` only. Ports `00h-0Fh` alias the latch,
  so they are refused before anything runs.
- `BANK_INFO`: `L` is the caller's bank; `H` is `7Fh` (bit n set means bank
  n is reachable by these calls; bit 7, the nucleus bank, is always clear).
- `SYSTEM_INFO`, the eight-byte v1 record:

  | offset | size | field | value |
  |---|---|---|---|
  | 0 | 1 | `size` | 8 |
  | 1 | 1 | `abi` | 1 |
  | 2 | 1 | `app_mode` | `10h` |
  | 3 | 1 | `os_mode` | `18h` |
  | 4 | 2 | `common_base` | `E000h` |
  | 6 | 1 | `kernel_bank` | 7 |
  | 7 | 1 | `romfs_first_page` | 2 |

On the Mk2 board there are no banks: bank 0 is the caller's own memory,
read and written through its current mapping, open views and
activations included, and every other bank is `KOS_EINVAL`; `BANK_INFO` returns `H = 01h`,
`L = 0`; `SYSTEM_INFO`'s `app_mode`, `os_mode`, `kernel_bank` and
`romfs_first_page` are 0.

The SDK wrappers are in `kos/diag.h`, which `kos.h` does not include.

## 10. Errors

One numbering for the whole system (`abi/kos/errno.h`):

| value | name | meaning |
|---|---|---|
| `01h` | `KOS_ENOSYS` | no such syscall |
| `02h` | `KOS_EINVAL` | invalid argument, handle or descriptor |
| `03h` | `KOS_ENODEV` | no device, or no media |
| `04h` | `KOS_EBUSY` | busy, owned, or a limit on nesting |
| `05h` | `KOS_ENOENT` | not found |
| `06h` | `KOS_ENOSPC` | out of space, memory or table entries |
| `07h` | `KOS_ENOTSUP` | not supported by this object |
| `08h` | `KOS_ETIMEDOUT` | a bounded wait expired |
| `09h` | `KOS_EAGAIN` | nothing available yet |
| `0Ah` | `KOS_EIO` | corrupt, truncated or failed I/O |
| `0Bh` | `KOS_EINIT` | initialization refused |
| `0Ch` | `KOS_EFAULT` | a process fault (bad block at exit, raw return) |
| `10h` | `KOS_EEXIST` | already exists |
| `11h` | `KOS_ENOTDIR` | not a directory |
| `12h` | `KOS_EISDIR` | is a directory |
| `13h` | `KOS_ENOTEMPTY` | directory not empty |
| `14h` | `KOS_EROFS` | read-only |
| `15h` | `KOS_ESTALE` | stale object identity |
| `16h` | `KOS_EXDEV` | across providers |
| `17h` | `KOS_EMFILE` | handle table or open-file limit reached |
| `18h` | `KOS_EBOARD` | `EXEC` of a program built for another CPU board |

Syscalls return the code in `A` with carry set; `CALL` statuses and SDK
wrappers return it negated.
