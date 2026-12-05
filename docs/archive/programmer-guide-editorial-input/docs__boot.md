# Bootstrap and system launch

## 1. Purpose and scope

This explains the Mk2 reset image, SRAM initialization and managed boot lifecycle. [Memory](memory.md) owns page/DAT/stack geometry; [ROMFS](romfs-format.md) owns recovery bytes. Boot uses physical 8 KiB pages throughout.

## 2. Architectural context

Reset starts at ROM address zero with interrupts disabled by the reset code. The bootstrap cannot use a stack before its SRAM common path is ready. Enabling the DAT must preserve the ROM page supplying the next instruction; ROM writes do not shadow into RAM.

## 3. Components and responsibilities

[The bootstrap](../boot/mk2/start.asm) owns reset vectors, copy mappings, SRAM stubs and C runtime entry. [The image packer](../tools/pack_image.py) places linked bytes and recovery data. [Kernel main](../kernel/main.c) initializes allocators/events/RT/IRQs, validates VFS/ROMFS, loads drivers and runs the launcher. [The system description](../systems/production.json) selects driver/store content and boot program.

## 4. Interfaces and contracts

RST 30h, RST 28h and NMI page-zero stubs connect native processes to common gates. Their addresses are [memory/ABI contracts](abi.md), not application entry points. Driver boot/init use the [driver bootstrap interface](../drivers/include/driver.h). The EXE startup block and entry/stack admission belong to [EXE](exe-format.md).

## 5. Data and memory model

| ROM pages | Contents |
|---|---|
| `00h` | Stackless reset/bootstrap |
| `01h–04h` | Fixed nucleus and cold set 0 |
| `05h–06h` | Cold set 1 |
| `07h` | Common image |
| `08h–2Bh` | Recovery capacity: 36 pages / 288 KiB |
| `2Ch–3Fh` | Remaining ROM capacity |

The file is 512 KiB. Recovery payload occupies only the pages needed by its actual length within the capacity range; the packer's last-page field describes that occupied extent. Unused image bytes are `FFh`. [Memory](memory.md#5-data-and-memory-model) owns SRAM destinations and stack reservations.

## 6. Operation and lifecycle

The stackless pass-mode path stops the IOC RT source, establishes DAT mappings that keep ROM page zero executable, and copies fixed/cold/common bytes into SRAM through source/destination page pairs. It constructs system page-zero stubs before entering common SRAM. Common setup rewrites final mirrors, selects system context and establishes SP before calls/runtime work.

Runtime initialization copies initialized fixed data and zeros the fixed/cold data areas it owns. The entire common page is not implicitly cleared: individual subsystems initialize their state. The final handoff checks system page zero, nucleus entries and shared common mapping.

Kernel initialization reserves nucleus pages, initializes events and the idle RT vector, and enables the IRQ executive before driver startup. VFS validates the recovery store; the loader resolves `drivers.man`, copies domains and invokes required boot/init entries.

Production launches `/system/shell.exe`. The launcher attempts console reset before each launch. A program-load failure selects `/system/monitor.exe`; failure to load the fallback halts. After a successful fallback exit the configured program is retried. The configured after-exit policy controls normal relaunch/monitor selection.

## 7. Invariants and constraints

No CALL/PUSH or implicit stack use is allowed before stack setup. The IOC RT source remains stopped while the bootstrap cannot service NMI. The low vector bytes and common crossing code must remain executable across context changes.

Mirror-first updates are mandatory once common SRAM is available. Early boot writes performed before RAM can store mirrors are the documented exception, repaired by final common setup. Drivers are loaded only after recovery metadata validates. Bootstrap/runtime state and permanent region bounds must agree with linked placement.

## 8. Errors, cleanup and recovery

Corrupt recovery metadata is diagnosed through the polled early console and panics before normal driver execution. A required driver load/init failure stops boot; there is no automatic serial fallback that treats it as success. The normal console can be absent or fail after driver initialization, with diagnostics falling back to early output.

The native reboot syscall requests IOC reset: missing IOC is `ENODEV`, RT ownership can refuse it, and a returning reset attempt is `EIO` regardless of provider result. It does not locally jump to ROM or prove every peripheral has stopped.

## 9. Performance and resource constraints

Copy units and recovery capacity are fixed by platform constants. Stack reservations and packed-common ceiling are [separate memory constraints](memory.md#9-performance-and-resource-constraints). The early console has bounded polling and can drop characters; its output is diagnostic evidence, not a lossless transport guarantee.

## 10. Implementation map

| Source | Responsibility |
|---|---|
| [Reset/runtime source](../boot/mk2/start.asm) | Stackless copy and handoff |
| [Main](../kernel/main.c) | Initialization, failure policy and launcher |
| [ROMFS reader](../kernel/romfs/romfs.c) | Store admission |
| [Driver loader](../kernel/driver/driver_loader.c) | Persistent domains and boot/init |
| [System generator](../tools/systemgen.py) | Configured program and store manifest |
| [Image packer](../tools/pack_image.py) | ROM placement and capacity refusal |
| [Reboot implementation](../kernel/syscall.c) | IOC reset request |

## 11. Validation and acceptance evidence

[Mapping review](validation/2026-12-04-docs-mapping-interrupts.md), [driver review](validation/2026-12-04-docs-services-drivers.md) and [architecture review](validation/2026-12-04-docs-architecture.md) trace these branches. Existing software acceptance is inherited; no image rebuild or physical smoke run is claimed. Board validation remains PENDING.

## 12. Related documentation

[Architecture](architecture.md) · [Memory](memory.md) · [Recovery format](romfs-format.md) · [Driver image](module-format.md) · [Monitor](monitor.md)
