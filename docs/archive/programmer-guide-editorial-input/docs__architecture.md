# KonaOS architecture

## 1. Purpose and scope

KonaOS is a native Z80 operating system for the Zephyr-80 Mk2. It provides synchronous process execution, typed device objects, files, extended-memory objects and a C SDK. The supported machine uses the LS612 DAT and physical 8 KiB pages.

This document owns OS component boundaries. [Memory](memory.md), [register ABI](abi.md), [executable format](exe-format.md) and [driver image format](module-format.md) own their detailed contracts. Public headers own individual API signatures and error rules.

## 2. Architectural context

The CPU executes one foreground process at a time. A synchronous child suspends its parent; IRQ handlers and deferred device events provide asynchronous notification without a general thread scheduler. A common physical page carries crossings that must execute in both DAT contexts.

```mermaid
flowchart TD
  ROM[ROM bootstrap] --> Kernel[Fixed nucleus and cold sets]
  Kernel --> Drivers[Persistent driver domain]
  Kernel --> Process[Foreground native process]
  Process --> SDK[SDK libraries]
  SDK --> Gate[Common syscall and view gates]
  Gate --> Kernel
  Kernel --> VFS[Namespace and handles]
  VFS --> Drivers
  VFS --> Recovery[Read-only recovery store]
```

The SDK performs application policy and direct device work under exclusive ownership. The nucleus mediates ownership, mapping and protocol crossings; it does not put every glyph, sample or pixel through IPC.

## 3. Components and responsibilities

| Component | Responsibility |
|---|---|
| Bootstrap and runtime | Copy linked ROM pages to SRAM, establish low stubs/common state/stacks, initialize C state |
| Fixed nucleus | Dispatch, process/IPC bookkeeping, DAT/copy primitives, IRQ/event paths and ROMFS access that must survive window remaps |
| Cold sets | Mutually mapped 16 KiB code/data sets for loader, namespace and less frequent syscall work |
| Process layer | Validate/load EXEs, suspend/resume synchronous parents, own primary pages and teardown |
| Driver domain | Persistent device code/data, endpoint dispatch, hardware state and interrupts |
| VFS | Canonical paths, process handles/CWD, recovery FILE service and external filesystem routing |
| SDK | Startup, low-window marshaling, buffered I/O, readers, graphics, audio, TUI and resources |

[The residency policy](../config/residency-mk2.json) assigns nucleus objects. [Driver manifests](../drivers/manifests.md) identify live images and publications. Applications depend on public headers rather than nucleus-private layouts.

## 4. Interfaces and contracts

Native calls enter at RST 30h; prepared-view and CODE activation changes enter at RST 28h. The [ABI](abi.md) distinguishes carried structural errors from signed provider results. Object handles, endpoint numbers, physical pages and process ids are different identities.

The [driver API](../drivers/include/driver.h) passes bounded descriptors and callbacks, with explicit mapping and lifetime rules. Binary records are specified by [EXE](../formats/include/exe.h), [MOD](../formats/include/mod.h) and [ROMFS](../formats/include/romfs.h) headers. Hardware ports belong to [platform definitions](../platform/zephyr80mk2/public/hardware.h).

## 5. Data and memory model

A logical 64 KiB address space has eight 8 KiB regions. Two DAT contexts hold eight mappings each; their common entry names the same SRAM page. Fixed nucleus, cold sets, driver-domain pages, copy windows and process zones have distinct visibility rules in [memory](memory.md).

Every process has seven primary physical pages plus the shared common page. CODE/DATA segments are owned extended-memory objects; declared zones provide logical space in which prepared views or CODE activations can expose their pages. Preparing a view does not display it.

Files, readers and resource descriptors borrow state according to their source contracts. Closing a local record does not generally certify successful provider cleanup or invalidate every copy of a borrowed descriptor.

## 6. Operation and lifecycle

[Boot](boot.md) establishes the runtime, loads required drivers and launches the configured program. Production selects `/system/shell.exe` with relaunch policy in [the system description](../systems/production.json). The monitor is a fallback/inspection program.

Process slots are allocated from seven ordinary slots, including pid 0. Preparation completes source/provider/workspace work before suspension. Launch publishes the child's image, current pid and zone-home pointers before entering it. The child receives its startup block at `0080h`, permanent stack and enabled interrupts.

Exit publishes status and removes the running child, closes VFS state, releases views/activations before objects, releases RT routing and pages, invalidates cached mapping identity and resumes the saved parent. Cleanup statuses are not generally propagated. A one-way [personality takeover](personalities.md) abandons this managed lifecycle.

IRQ dispatch is nonnested. Event delivery uses a retained frame on the permanent process stack and enters an SDK trampoline; it is not a thread or a second process.

## 7. Invariants and constraints

Mapping transitions must keep the next instruction, required data and active stack visible. Fixed/common driver callbacks cannot reach cold-set code while the driver domain occupies the window. External data references into cold sets are refused by the layout tooling.

Mirror stores precede DAT OUT instructions. NMI does not remap; mirror equality during an interrupted store/OUT pair is not proof that hardware already matches. Full working-image identity is published only after the map is complete.

Permanent code, callback closure, syscall marshaling data and process stack must survive every zone activation. Event handlers do not enter CODE segments or reenter nonreentrant SDK scratch. The system is cooperative and native code can issue I/O; mapping and descriptor checks are correctness boundaries, not a security sandbox.

## 8. Errors, cleanup and recovery

A corrupt recovery store or required driver failure prevents normal boot. Driver loading can retain allocated pages/publications/endpoints before a failure; no full rollback or unload is promised. An EXE preparation failure rolls its child resources back through slot teardown, while source reads or provider output can already have partial effects.

Provider calls and direct device operations can fail after observable output. SDK teardown often ignores secondary release/flush errors. Subsystem references describe actual commit points rather than assuming atomic transactions.

Known source limitations include the allocatable pid-0/event-owner-0 collision, wrapping generation identifiers, unchecked arithmetic/cleanup cases in providers and SDKs, the dual-stream audio tick-count defect, and best-effort display/resource cleanup. [Memory](memory.md), [devices](devices.md), [resources](kres-sdk-design.md), [audio](snd-sdk.md) and [TUI](tui.md) state their concrete consequences. These observations do not define repaired behavior.

## 9. Performance and resource constraints

RAM, driver tiers, common code/data and stacks are separately budgeted. [Memory](memory.md#9-performance-and-resource-constraints) distinguishes reservations from measured usage. The linked layout, rather than source-line counts, determines capacity.

Graphics amortizes command setup and uses exclusive direct ports. Audio separates foreground reads from resident ticks/NMI sampling. No single buffering duration, stack maximum or timing bound applies without its exact configuration and measured/proved path. Product acceptance evidence does not turn an emulator result into physical-board acceptance.

## 10. Implementation map

| Implementation | Boundary |
|---|---|
| [Bootstrap](../boot/mk2/start.asm) | Reset, copy and runtime entry |
| [Kernel main](../kernel/main.c) | Subsystem initialization and launcher |
| [Syscall gate](../kernel/syscall/entry.asm), [dispatcher](../kernel/syscall.c) | Working/system crossing and selectors |
| [Process lifecycle](../kernel/process/process.c), [loader](../kernel/process/exec.c) | Child resources and continuations |
| [Mapping operations](../kernel/memory/mk2/map_ops.inc), [views](../kernel/memory/mk2/view_ops.asm) | DAT/cache and zone transitions |
| [IPC](../kernel/ipc/ipc.c), [VFS router](../kernel/vfs/router.c) | Driver calls and typed handles |
| [IRQ entry](../kernel/irq/entry.asm), [events](../kernel/event/event.c) | Interrupt context and deferred delivery |
| [SDK rules](../mk/kos.mk) | Native application placement and libraries |

## 11. Validation and acceptance evidence

The [software acceptance record](validation/2026-12-04-mk2-simulator-retirement.md) and [source documentation review](validation/2026-12-04-docs-architecture.md) distinguish inherited product evidence from documentation checks. Linked bytes are preserved by documentation work; no fresh product benchmark or broad test run is implied. Physical board validation remains PENDING.

## 12. Related documentation

[Memory and residency](memory.md) · [Boot](boot.md) · [ABI](abi.md) · [SDK](sdk.md) · [Devices](devices.md) · [VFS](vfs.md) · [Files](filesystem.md) · [Documentation conventions](documentation/STRUCTURE.md)
