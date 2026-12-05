# One-way personality takeover

## 1. Purpose and scope

A personality takeover hands all eight logical pages to an image assembled by the current program. It is an irreversible native syscall, with no returning process bridge or managed CP/M personality implementation. [The XMEM ABI](../abi/kos/xmem.h) and [SDK process contract](../user/sdk/include/kos/process.h) own its public records and calls.

## 2. Architectural context

Ordinary [process execution](architecture.md#6-operation-and-lifecycle) preserves a parent continuation. A personality caller instead builds its machine image in owned object pages and accepts abandonment of OS process, object, driver and console state.

## 3. Components and responsibilities

The caller owns the eight page records and target image. The cold syscall body validates and resolves physical pages while the OS is intact. The fixed mapper switch remains executable while selecting the takeover map and entering the supplied address. RT/IOC/sound/CTC paths provide limited shutdown attempts.

## 4. Interfaces and contracts

The request contains exactly eight object-page records, reserved fields zero and a target entry address. Each object handle/page must resolve to caller-owned SRAM. The SDK wrapper stages the request; it does not implement a loader, filesystem bridge or emulator for the destination machine.

## 5. Data and memory model

The resolved eight-byte physical page list covers the entire 64 KiB logical space. The request/list are copied into stable stack storage before teardown. The entry-minus-two and entry-minus-one bytes must not overlap the executing fixed-switch byte range, because transition pushes can touch them. This is not general validation of target opcodes or a complete target-stack safety proof.

## 6. Operation and lifecycle

Before DI, the kernel validates block/count/list/reserved fields and resolves every page. After admission it masks IRQs, redirects RT to idle, attempts IOC RT-object release and sound reset, stops all four physical CTC channels, and calls the fixed mapping switch. Accepted takeover does not return. The target owns its CPU/memory/peripheral setup.

## 7. Invariants and constraints

No caller pointer needed after remapping may name hidden storage. The shutdown helper copies endpoint names to an eight-byte stack buffer before a namespace cold-set lookup. NMI is not masked by DI; route/clock ordering must respect the source contracts. A valid entry address alone does not prove the destination's interrupt vectors or stack are usable.

## 8. Errors, cleanup and recovery

Invalid admission returns `EINVAL` before irreversible teardown. Missing optional endpoints are skipped and teardown IPC statuses ignored. There is no rollback after acceptance and no promise that every device acknowledges shutdown. Pages and OS records are abandoned rather than normally freed.

## 9. Performance and resource constraints

Takeover requires eight resolved pages and valid transition storage. No return-latency, stack maximum or physical quiescence bound is established. Applications needing a managed return use ordinary `exec`, not takeover.

## 10. Implementation map

[Syscall implementation](../kernel/syscall/personality.c) owns admission/shutdown ordering. [DAT switch](../kernel/memory/mk2/dat_map.asm) owns the irreversible mapping/entry. [SDK wrapper](../user/sdk/src/personality.c), [RT route](../kernel/syscall/rt.c) and [CTC operations](../kernel/irq/ctc.c) define their respective contracts.

## 11. Validation and acceptance evidence

[Process/personality source review](validation/2026-12-04-docs-process-xmem.md) and [architecture review](validation/2026-12-04-docs-architecture.md) establish implemented scope. No returning-personality acceptance or physical shutdown result is claimed; hardware remains PENDING.

## 12. Related documentation

[Architecture](architecture.md) · [Memory](memory.md) · [ABI](abi.md) · [Executable format](exe-format.md)
