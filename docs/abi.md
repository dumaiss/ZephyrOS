# Native register ABI

## The assembly interface

This is the assembly-facing register/crossing reference for native programs. [Public ABI headers](../abi/kos/syscall.h) own selectors and packed records; SDK headers own C signatures. The C compiler's private calling convention is not the syscall ABI.

The ABI is the point at which an independently built program asks the operating system to perform an operation. Its definition must remain meaningful even when the caller and nucleus were compiled with different internal layouts. It describes the selector, registers, byte layout of arguments, result convention and state that survives the crossing. In contrast, an ordinary SDCC function call depends on the compiler's convention for passing parameters, saving registers and returning values.

An SDK function is the bridge between those two contracts. It can accept ordinary C arguments, construct a packed native request, invoke the register ABI and translate the result back to the C interface. An assembly program can construct the same request without using the C wrapper. Neither program needs to know the nucleus's link address, internal C signature or current cold-set placement.

The Z80's RST instruction is useful for such a boundary because its entry address is fixed. KonaOS installs a low-page trampoline in each executable context rather than requiring the nucleus to occupy the application's ordinary address space. The native ABI is thus independent of the physical pages that contain either computation.

## System entry from a working map

RST 30h transfers from a working process map through common code to the system context. The gate lends the process's page zero at system entry 0 so low argument blocks stay visible. A nonzero working identity identifies page zero, not a bank-number/latch-mode encoding. [Memory](memory.md) owns DAT details.

### Why syscall records live in low memory

A system call changes the logical-to-physical map. If the dispatcher tried to follow an arbitrary C pointer after switching contexts, that pointer could refer to nucleus or driver memory instead of the application bytes. KonaOS reserves a stable crossing convention: the request record lies in the ordinary caller's low page, and the gate lends that page to the system context. The record's logical address remains useful during dispatch.

A larger buffer named by the record need not occupy this low page. Its meaning is recovered from the map captured on entry. The distinction allows a small stable request record to describe data located in a higher primary page or an active DATA zone. Provider-facing descriptors express the resulting bounded physical access without passing a raw process pointer into the driver domain.

The low vectors and startup block are not ordinary syscall scratch. Use the admitted argument and buffer ranges listed below. These are architectural requirements for the crossing, not merely SDK implementation preferences.

## Gate and dispatcher

The common gate saves/restores crossing state. The fixed dispatcher validates selectors and enters cold implementations through fixed veneers. Namespace/IPC routing produces typed provider results. SDK wrappers marshal into serialized low data and translate carried errors into their documented C return values.

The gate has to preserve an interrupted computation while another execution environment uses the same CPU. Its tasks are more extensive than saving registers in a conventional subroutine: it must retain the return address, preserve the actual mapping, choose a stack that remains accessible, establish the nucleus's mapping and reconstruct the caller's context when the operation ends.

Dispatch takes place in fixed nucleus code, so it can select cold code or a driver domain when needed. A syscall's selector determines the operation; a CALL request then identifies a typed object and protocol operation. Those are two separate dispatch levels. The syscall itself does not need a selector for every operation offered by every device.

## Registers and results

| Boundary | Contract |
|---|---|
| RST 30h input | A = selector; HL = argument-block logical address where required |
| Carried error | Carry set, A = native errno |
| Successful gate result | Carry clear, HL = primary result; CALL primary result is signed and may be negative |
| Preserved on ordinary returning syscall path | BC, DE, IX, IY, caller SP, exact working map and saved IFF state |
| Unspecified/result state | AF/HL are result state; other flags and alternate registers have no general syscall guarantee |

[Syscall](../abi/kos/syscall.h), [object/namespace](../abi/kos/object.h), [XMEM/view/personality](../abi/kos/xmem.h), [RT](../abi/kos/rt.h), [diagnostic](../abi/kos/diag.h) and [segment](../abi/kos/seg.h) headers own the full selector/argument inventory. Unknown selectors produce `ENOSYS`; reserved XMEM mapping selectors refuse rather than implementing a second map model.

Nonreturning lifecycle operations and event transfer use their own continuation/frame paths rather than the ordinary return row.

CALL's [32-byte frame](../abi/kos/ipc.h) has a six-byte prefix, 24-byte payload and signed status at frame offset 30. Its 44-byte argument block has the frame at offset 10 and a separate status at offset 42. Completed endpoint calls write frame status; CALL separately writes block status. Early refusal can retain either incoming value. Carry clear is not a promise that a provider returned nonnegative status.

### Interpreting the result of a service request

There are two questions after CALL: did the native crossing and request dispatch succeed, and what did the provider report about its operation? A malformed argument record or invalid handle may prevent the system from reaching the endpoint. A valid, dispatched READ can still return a negative I/O error from the provider. These cases must not be treated as interchangeable.

```text
 RST 30h
    |
    +-- carry set     native errno in A
    |                 do not trust provider output as a completed result
    |
    +-- carry clear   HL contains the primary result
                         |
                         +-- CALL: signed provider result
                             negative = protocol error
                             nonnegative = operation-specific result
```

CALL also has status fields in its frame and enclosing argument block. An early refusal may leave incoming bytes unchanged, so a wrapper cannot blindly examine an old payload or status value before interpreting the actual result. For a read, a positive count is progress, not necessarily the full request. For a failed device write, a negative status does not certify that no earlier bytes were emitted.

This distinction lets one native gate carry many protocol vocabularies while retaining a consistent structural failure convention. The exact binary records follow.

### RST 30h selector inventory

Fields are listed in increasing address order. The widths are in bits. A field of type u16 used as a pointer is a logical address in the caller's map. Set reserved fields to zero.

| number | name | block (in) | result |
|---|---|---|---|
| `00h` | `EXIT` | `{status:u16}` | does not return |
| `04h` | `GETINFO` | record at the block | `HL` = 6 |
| `05h` | `EXEC` | `{path:u16, length:u16, args:u16, args_length:u16}` | `HL` = the child's exit status |
| `06h` | `BIND` | `{path:u16, length:u16, flags:u16, type:u8 out, reserved:u8}` | `HL` = handle; `type` written |
| `07h` | `CALL` | `{handle:u8, op:u8, flags:u8, frame_length:u8, buffer:u16, length:u16, direction:u8, reserved:u8, frame:32 bytes, status:i16}` | `HL` = the protocol status |
| `08h` | `UNBIND` | `{handle:u8}` | `HL` = 0 |
| `09h` | `NS_ENUM` | `{path:u16, length:u16, cookie:u16 in/out, out:u16, out_size:u16, count:u16 out}` | `HL` = entries written |
| `0Ah` | `CHDIR` | `{path:u16, length:u16}` | `HL` = 0 |
| `0Bh` | `GETCWD` | `{buffer:u16, length:u16}` | `HL` = length without the NUL |
| `0Ch` | `REBOOT` | none | External reset does not return. Missing IOC gives ENODEV, an RT conflict gives EBUSY, and a returning reset attempt gives EIO. |
| `0Dh` | `NOTIFY` | `{handle:u8, reserved:u8, handler:u16, trampoline:u16}` | `HL` = 0 |
| `0Eh` | `EVENT_RETURN` | none | Resumes retained event frame. Invalid call returns `EINVAL` |
| `0Fh` | `PERSONALITY` | `{list:u16, count:u8, reserved:u8, entry:u16}` | Accepted takeover does not return. Each of the eight list records is `{handle:u16, page:u8, reserved:u8}`. |
| `10h` | `RT_REGISTER` | `{handler:u16}` | `HL` = 0; the handler must lie in the RT region (`KOS_EINVAL`), `KOS_EBUSY` while another program holds it |
| `11h` | `RT_RELEASE` | none | `HL` = 0 |
| `12h` | `RT_INFO` | `{buffer:u16}` | 8-byte record at `buffer`: region base, size, held (0 free, 1 the caller, 2 another program) |
| `20h` | `XMEM_ALLOC` | `{size:u16, flags:u16}` | `HL` = object handle |
| `21h` | `XMEM_FREE` | `{handle:u16}` | `HL` = 0 |
| `22h` | `XMEM_READ` | `{handle:u16, offset:u16, buffer:u16, length:u16, offset_high:u8, reserved:u8}` | HL = bytes moved |
| `23h` | `XMEM_WRITE` | as `XMEM_READ` | `HL` = bytes moved |
| `24h` | `XMEM_INFO` | `{handle:u16, buffer:u16}` | 8-byte record at `buffer` |
| `25h` | Reserved | — | `ENOSYS` |
| `26h` | `SEG_INFO` | `{segment:u8, reserved:u8, buffer:u16}` | 12-byte segment record at buffer |
| `27h` | Reserved | — | `ENOSYS` |
| `28h–2Dh` | Diagnostics | See diagnostic records below | Selector-specific |
| `2Eh` | `VIEW_PREPARE` | `{handle:u16, offset:u16, offset_high:u8, zone:u8, length:u16, address:u16 out, span:u16 out}` | `HL` = view id |
| `2Fh` | `VIEW_RELEASE` | `{view:u8, reserved:u8}` | `HL` = 0 |

### Diagnostic records

| Selector | Argument at HL | Result |
|---|---|---|
| 28h MEM_READ | bank:u8, reserved:u8, address:u16 | Byte in HL, addresses 0000h–DFFFh |
| 29h MEM_WRITE | bank:u8, value:u8, address:u16 | Write one byte, addresses 0100h–DFFFh |
| 2Ah IO_IN | port:u8 | Byte in HL, ports 10h–FFh |
| 2Bh IO_OUT | port:u8, value:u8 | Write one byte to an admitted port |
| 2Ch BANK_INFO | None | H = 01h, L = 0 |
| 2Dh SYSTEM_INFO | Writable 13-byte record | size:u8, abi:u8, app_mode:u8, os_mode:u8, common_base:u16, kernel_bank:u8, romfs_first_page:u8, irq_unexpected:u16, irq_unclaimed:u16, irq_last_source:u8 |

For diagnostic memory requests bank must be zero. It selects the caller's current map. SYSTEM_INFO returns version 1 and reports zero in the mode and bank compatibility fields and romfs_first_page.

### Returned records

GETINFO writes size:u8, abi:u8, pid:u8, low-page identity:u8 and flags:u16. Flag bit zero identifies the kernel launcher as parent. RT_INFO writes region base:u16, region size:u16, held:u8 and three reserved bytes. Held is 0 when free, 1 for the caller, 2 for another owner.

XMEM_INFO writes requested:u16, allocated:u16, flags:u16, type:u8 and reserved:u8. UNITS allocations report sizes in pages. SEG_INFO writes size:u16, kind:u8, state:u8, handle:u16, zone:u8, view:u8, base:u16 and flags:u16. An unbound DATA blob has zero zone and base. A CODE row identifies the loader-prepared view.

### RST 28h view and activation gate

| H | Input | Success in HL |
|---|---|---|
| 1 OPEN | L = prepared DATA view | 0 |
| 2 CLOSE | L = top DATA view | 0 |
| 3 ENTER | L = pinned CODE descriptor | New activation cookie |
| 4 LEAVE | L = top activation cookie | 0 |
| 5 REPLACE | L = incoming DATA view, E = outgoing top | 0 |

Success clears carry. Refusal sets carry and A gives errno. IX, IY, the alternate registers and interrupt state are preserved. AF, BC, DE and HL are scratch/result registers. Dead or foreign identities, invalid operations and attempts to close a closed DATA view return EINVAL. OPEN of an already open view or CLOSE of an open view below the top returns EBUSY. CODE activations nest even on the same descriptor. Exhausting the activation pool returns ENOSPC. Event handlers may open their own DATA views but cannot close pre-handler views or enter or leave CODE activations. An unsuccessful operation leaves the previously visible top intact.

## Address windows and startup data

A complete ordinary syscall block lies in `0100h–1FFFh`; normal caller buffers lie in `0100h–DFFFh` without wrap. Specific zero-length paths can bypass buffer validation; a generic zero-length predicate still requires a valid start. Strings use counted non-NUL path bytes (1–127), with a terminator appended only after a successful copy.

Startup at `0080h` is [process ABI data](../abi/kos/process.h). Program low stubs occupy `0000h–00FFh`; executable load base is `0100h`. Multibyte native records are little-endian and follow the target's packed SDCC layout assertions; host consumers decode wire bytes rather than assuming host structure padding.

### Entry into a native process

HL points at 0080h. Byte 0 is version 1, byte 1 is the raw tail length (0–125), and byte 2 begins the tail followed by NUL. An empty tail still gets a valid block. The loader supplies a return trap on the permanent stack. Returning directly to that trap reports EFAULT. Use EXIT to return an application status. Copy low startup bytes into ordinary caller storage before naming them as a syscall buffer.

### Native startup is a separate ABI boundary

The loader supplies a new program with a permanent stack, an entry point and a startup block containing its raw argument tail. It does not call the program's C main as if it were a linked nucleus function. The SDK startup code interprets that block and establishes the C application environment before transferring control to the application's entry routine.

An ordinary return instruction is not the native process-exit protocol. Returning into the loader's trap is a fault; the EXIT operation provides the status that the retained parent continuation expects. This is what allows the shell to resume the EXEC operation that created the child without requiring the shell and child to share a C stack.

## Entry, dispatch and return

After the CPU pushes the RST return PC, the gate captures SP without further pushes, moves to its common gate stack, saves preserved registers, captures the exact caller map and selects system context. The dispatcher runs with the caller's saved interrupt state. Return masks IRQs before using saved crossing state, restores registers/map before caller SP, offers event delivery and rebuilds the result. The ordinary enabled path ends with EI/RET.

RST 28h accepts the DATA open/close/replace and CODE enter/leave operations documented in [XMEM](../abi/kos/xmem.h). It preserves permanent execution/stack and changes only the selected zone through the fixed map body. It does not allocate a prepared descriptor.

A child launch is synchronous; exit returns status through the retained parent continuation. Valid EVENT_RETURN unwinds/redelivers through its retained event frame; an invalid invocation returns `EINVAL`. Personality takeover is explicitly nonreturning.

### Worked crossing: reading into a DATA view from a CODE segment

Consider a native program whose CODE zone currently exposes a loaded decoder and whose DATA zone exposes part of an image object. The decoder issues a file read into a DATA-zone pointer. Its permanent SDK wrapper builds the CALL block in the low argument area. At entry the logical addresses of both the decoder and the image depend on active views.

```text
                     process map                    gate/system map
 1 RST 30h           active CODE + DATA              --
   CPU pushes PC     permanent process stack         --
 2 common entry      save SP / capture exact map     shared common stack
 3 select system     inactive but retained           fixed nucleus + lent low page
 4 dispatch FILE     saved DATA page list            driver or ROMFS copy operation
 5 return            restore CODE + DATA entries     common return code
 6 resume            original SP and PC               --
```

At step 2 it is not sufficient to identify the process by its page zero. That identifies the working context, not the whole map. At step 4 the destination pointer must be interpreted using the saved DATA-zone entries, even though the physical pages visible at that logical address in the system context are now different. The descriptor copy mechanism supplies that interpretation.

At step 5, restoring the home image rather than the captured image could put the return PC into a different CODE segment or hide the data just read. Likewise restoring SP before restoring its backing would risk reading the wrong return address. The ordering ensures the original execution resumes with the bytes and instructions it expected.

If an eligible deferred event is delivered during return, it uses the retained foreground context and permanent event path. Event-scoped mapping restrictions prevent the handler from dismantling the interrupted CODE activation or its previously opened DATA views. When the event returns, the original computation can continue.

### The two RST gates

The native syscall gate and the view gate solve related but different problems. RST 30h performs ordinary system services, including allocation and preparation of view metadata. RST 28h is the narrow mapping transition for already prepared views and CODE activations. It changes the selected zone while preserving the permanent execution environment. The distinction permits a program to arrange the expensive work before a view transition instead of combining object allocation, validation and mapping in every OPEN or ENTER.

A caller of either gate must retain its permanent stack and code across the operation. Neither is a mechanism for running arbitrary code from an address that the operation itself will make disappear.

## Interrupt state and permanent storage

Argument blocks, marshaling scratch, event trampolines and stack must remain permanently mapped. Shared SDK requests are serialized; event entry saves the designated low-data region rather than making every library reentrant. Callback code must obey its own residency rules.

The gate's IFF sampling compensates for the documented LD A,I interrupt sampling race with up to three reads. NMI remains possible during DI regions and must not remap. Do not derive a whole-call stack bound from the gate reservation.

### Preserving the interrupt state is part of the ABI

A caller may enter with maskable interrupts enabled or disabled. The gate needs to perform sensitive state transitions without allowing an ordinary IRQ to observe an unusable stack or incomplete context. The dispatcher must nevertheless operate under the saved caller state, rather than silently enabling interrupts for callers that entered with them disabled or extending a short critical section through all provider work.

The return contract includes the saved IFF state as well as SP, preserved registers and mapping. The exact sampling and final instruction sequence matter because a Z80 can take an interrupt at a boundary between instructions. NMI is a separate case: it cannot be suppressed by the gate's DI sequence. The common-resident RT path must therefore obey the constraints on mapping and stack use explained in the [memory chapter](memory.md#reachability-during-interruptions).

An SDK event callback is not an independent thread with its own full copy of the process's scratch state. Its designated marshaling backup allows the native boundary to preserve certain interrupted requests, but does not make unrelated library singletons, file cursors or device streams generally reentrant.

## Error channels

Native errno, signed provider status and internal `EXE_EXEC_ERR_*` loader codes are distinct namespaces. SDK wrappers can collapse or narrow values as their source contracts state. A negative result can follow partial buffer or device effects; cleanup failures are often discarded.

Diagnostic public constants and monitor guards do not all describe the implementation's narrower accepted ranges. [Monitor](monitor.md#command-refusals-and-port-effects) documents this discrepancy. Raw native code is privileged enough to issue I/O; these checks are not memory protection against hostile programs.

### Native errno values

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

### Handling a refusal

For EXEC, an invalid argument block, inadmissible tail or malformed image returns EINVAL. A mismatched board returns EBOARD. Missing source, exhausted resources and an execution-depth refusal are distinct outcomes (ENOENT, ENOSPC and EBUSY). A failed EXIT block instead synthesizes EFAULT for the terminating process.

For CALL, validate the wrapper before interpreting the frame. An invalid handle or malformed wrapper can fail before dispatch. A descriptor that the endpoint cannot use, an attempted reentrant call or a provider I/O error can surface as signed status. The frame prefix, in bytes, is op at 0, flags at 1, desc at 2, arg0 at 3 and little-endian arg1 at 4. The payload occupies bytes 6–29. Check the result channel before consuming payload or assuming the provider filled an OUT buffer.

## Frame and nesting bounds

Low data and descriptor capacity constrain calls independently of total process memory. IPC captures at most 4096 bytes per descriptor and has a four-deep nested-call bound. Use the public source contract for each operation's smaller limit. No copied timing table is an ABI guarantee.

## Implementation locator

| Source | Boundary |
|---|---|
| [Gate](../kernel/syscall/entry.asm) | Register, SP, map and IFF restoration |
| [Dispatcher/range checks](../kernel/syscall.c) | Selector and argument validation |
| [Object calls](../kernel/syscall/object.c), [SDK calls](../user/sdk/src/ipc.c) | Structural versus signed result channels |
| [IPC](../kernel/ipc/ipc.c) | Frame status and descriptor lifetime |
| [View entry](../kernel/memory/mk2/view_ops.asm) | RST 28h transitions |
| [Event trampoline](../user/sdk/src/event_entry.asm) | Handler marshaling backup and return |

## Further reading

[Architecture](architecture.md) · [Memory](memory.md) · [SDK](sdk.md) · [EXE](exe-format.md) · [Devices](devices.md) · [Namespace](vfs.md)
