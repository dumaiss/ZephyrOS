# Native register ABI

## 1. Purpose and scope

This is the assembly-facing register/crossing reference for native Mk2 programs. [Public ABI headers](../abi/kos/syscall.h) own selectors and packed records; SDK headers own C signatures. The C compiler's private calling convention is not the syscall ABI.

## 2. Architectural context

RST 30h transfers from a working process map through common code to the system context. The gate lends the process's page zero at system entry 0 so low argument blocks stay visible. A nonzero working identity identifies page zero, not a bank-number/latch-mode encoding. [Memory](memory.md) owns DAT details.

## 3. Components and responsibilities

The common gate saves/restores crossing state. The fixed dispatcher validates selectors and enters cold implementations through fixed veneers. Namespace/IPC routing produces typed provider results. SDK wrappers marshal into serialized low data and translate carried errors into their documented C return values.

## 4. Interfaces and contracts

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

## 5. Data and memory model

A complete ordinary syscall block lies in `0100h–1FFFh`; normal caller buffers lie in `0100h–DFFFh` without wrap. Specific zero-length paths can bypass buffer validation; a generic zero-length predicate still requires a valid start. Strings use counted non-NUL path bytes (1–127), with a terminator appended only after a successful copy.

Startup at `0080h` is [process ABI data](../abi/kos/process.h). Program low stubs occupy `0000h–00FFh`; executable load base is `0100h`. Multibyte native records are little-endian and follow the target's packed SDCC layout assertions; host consumers decode wire bytes rather than assuming host structure padding.

## 6. Operation and lifecycle

After the CPU pushes the RST return PC, the gate captures SP without further pushes, moves to its common gate stack, saves preserved registers, captures the exact caller map and selects system context. The dispatcher runs with the caller's saved interrupt state. Return masks IRQs before using saved crossing state, restores registers/map before caller SP, offers event delivery and rebuilds the result. The ordinary enabled path ends with EI/RET.

RST 28h accepts the DATA open/close/replace and CODE enter/leave operations documented in [XMEM](../abi/kos/xmem.h). It preserves permanent execution/stack and changes only the selected zone through the fixed map body. It does not allocate a prepared descriptor.

A child launch is synchronous; exit returns status through the retained parent continuation. Valid EVENT_RETURN unwinds/redelivers through its retained event frame; an invalid invocation returns `EINVAL`. Personality takeover is explicitly nonreturning.

## 7. Invariants and constraints

Argument blocks, marshaling scratch, event trampolines and stack must remain permanently mapped. Shared SDK requests are serialized; event entry saves the designated low-data region rather than making every library reentrant. Callback code must obey its own residency rules.

The gate's IFF sampling compensates for the documented LD A,I interrupt sampling race with up to three reads. NMI remains possible during DI regions and must not remap. Do not derive a whole-call stack bound from the gate reservation.

## 8. Errors, cleanup and recovery

Native errno, signed provider status and internal `EXE_EXEC_ERR_*` loader codes are distinct namespaces. SDK wrappers can collapse or narrow values as their source contracts state. A negative result can follow partial buffer or device effects; cleanup failures are often discarded.

Diagnostic public constants and monitor guards do not all describe the implementation's narrower accepted ranges. [Monitor](monitor.md#8-errors-cleanup-and-recovery) documents this discrepancy. Raw native code is privileged enough to issue I/O; these checks are not memory protection against hostile programs.

## 9. Performance and resource constraints

Low data and descriptor capacity constrain calls independently of total process memory. IPC captures at most 4096 bytes per descriptor and has a four-deep nested-call bound. Use the public source contract for each operation's smaller limit. No copied timing table is an ABI guarantee.

## 10. Implementation map

| Source | Boundary |
|---|---|
| [Gate](../kernel/syscall/entry.asm) | Register, SP, map and IFF restoration |
| [Dispatcher/range checks](../kernel/syscall.c) | Selector and argument validation |
| [Object calls](../kernel/syscall/object.c), [SDK calls](../user/sdk/src/ipc.c) | Structural versus signed result channels |
| [IPC](../kernel/ipc/ipc.c) | Frame status and descriptor lifetime |
| [View entry](../kernel/memory/mk2/view_ops.asm) | RST 28h transitions |
| [Event trampoline](../user/sdk/src/event_entry.asm) | Handler marshaling backup and return |

## 11. Validation and acceptance evidence

[SDK/ABI source review](validation/2026-12-04-docs-sdk-abi.md), [mapping review](validation/2026-12-04-docs-mapping-interrupts.md) and [architecture review](validation/2026-12-04-docs-architecture.md) check source contracts, not a separate ABI implementation. No executable changes or fresh timing results are implied. Physical board validation remains PENDING.

## 12. Related documentation

[Architecture](architecture.md) · [Memory](memory.md) · [SDK](sdk.md) · [EXE](exe-format.md) · [Devices](devices.md) · [Namespace](vfs.md)
