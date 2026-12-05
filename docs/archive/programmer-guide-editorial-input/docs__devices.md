# Devices, IPC and hardware ownership

## 1. Purpose and scope

This explains persistent driver responsibilities, synchronous IPC and device ownership. [Driver callbacks](../drivers/include/driver.h), [protocol operations](../abi/kos/protocol.h) and specialized ABI headers own exact declarations/records. [MOD](module-format.md) owns image bytes/lifecycle; [driver manifests](../drivers/manifests.md) own selected publications/dependencies.

## 2. Architectural context

The nucleus routes typed process handles to endpoints/object ids. Driver code executes with native physical domain pages mapped at system entries 3–6, with fixed/common callbacks still available. Descriptor copies resolve the captured current caller map. Exclusive device handles authorize direct SDK port paths; they do not assign a fixed physical bank.

## 3. Components and responsibilities

| Driver/publication | Responsibility |
|---|---|
| SIO `/dev/serial/0` | Serial protocol, bounded I/O and exclusive direct-port ownership |
| IOC `/dev/ioc`, `/dev/rtclock` | Controller command/reply transport, bulk transfers and RT-clock ownership |
| HID `/dev/input/keyboard`, `/dev/input/mouse` | IOC-backed keyboard/mouse reports |
| V9958 `/dev/video` | VIDEO protocol, direct-info/exclusive graphics and console restoration |
| CONSOLE `/dev/console` | Configured video+HID+serial composition or serial variant; semantic RENDER/byte stream |
| IOC-FAT `/fs` | FILE/DIR/metadata and block/path caches over IOC |
| TIMER `/dev/timer` | Counter/rate/event subscriptions over CTC |
| SOUND `/dev/sound` | SN76489/AY/DAC capabilities, direct information, batches and release/reset |
| JOY `/dev/input/joy/0`, `/1` | Controller port sampling |

Production selects the video/HID console in [its system description](../systems/production.json). Dependency selection is a build choice; required-driver failure is not runtime fallback.

## 4. Interfaces and contracts

The [IPC ABI](../abi/kos/ipc.h) owns the 32-byte frame, directions and signed result channels. A descriptor captures a bounded caller buffer for one synchronous invocation; callbacks validate live id/direction/offset/driver-side extent before copying. Nucleus staging capacity is an additional caller obligation.

Borrow lends an eligible caller page-zero span without copying, writes required length output only on success, and expires when its owning dispatch returns. Explicit release ends it earlier before conflicting remaps/lifetimes; dispatch cleanup invalidates the returning depth automatically. Bulk callbacks access the calling endpoint's assigned extent. Bulk-map temporarily lends driver page zero; no descriptor/raw pointer persists beyond its span.

Nonreentrant active endpoints refuse recursion unless declared reentrant. Nested calls have a four-level limit. IRQ callbacks and event posting have separate restrictions; foreground open spans prohibit operations whose remaps would invalidate them.

## 5. Data and memory model

The shared domain holds up to seven physical pages, with persistent hot/I/O data and lower boot/bulk/mapped roles. Call frames retain endpoint owner, caller identity and descriptor data. Outermost calls use the fixed driver stack; nested calls retain the appropriate driver context/stack. Driver-side copies can use a nucleus fixed copy stack while system windows change.

IOCFAT bulk cache is 32 × 512-byte blocks plus 8 × 128-byte path records. V9958 mapped font/cache data is driver-owned; CONSOLE/TUI/graphics each maintain separate logical/physical state. Holding exclusive VIDEO/SOUND/SERIAL changes ownership, not the lifetime of arbitrary application buffers.

## 6. Operation and lifecycle

Boot copies/zeros admitted module roles, installs endpoint/publication metadata and invokes boot/init. At runtime a process binds a typed object, sends a synchronous frame and optional buffer descriptor, then receives signed protocol status/output. The shim maps the domain and restores prior mappings/stack on return.

Exclusive bind checks conflicts and provider capability; release notifications let a driver restore its console/serial/sound policy. Process teardown performs the same local handle release path. IRQ trampolines preserve interrupted mapping and invoke installed domain handlers without using foreground copy windows. TIMER events accumulate counts for deferred process delivery.

## 7. Invariants and constraints

Driver-reachable nucleus code/data stays fixed/common. Driver private stacks obey the residency policy's remap checks. Borrow/bulk-map ownership is singleton and must be retired before unrelated remaps. NMI code does not remap or depend on these foreground windows.

Direct port users retain a live exclusive handle and obey the reported backend/port capabilities. VDP command completion and two-byte port sequences have distinct wait/IFF contracts; a submitted command is not necessarily complete. Sound batches can partially OUT before refusal. Timer deadline comparisons rely on half-range arithmetic and sufficiently frequent observations.

## 8. Errors, cleanup and recovery

IPC can fail after provider output; carried structural errors and negative signed results differ. Borrow-release and IRQ-release helpers do not universally revalidate owner identity. Domain boot/init failure can retain pages/metadata and is fatal for required drivers.

Known source limitations include 16-bit driver-span addition wrap, IOC pre-copy staging bounds that remain caller obligations, IOCFAT seek overflow, timer half-range assumptions and HID initialization that latches availability failure. These prevent an arbitrary-pointer or universal-recovery guarantee; they are not documentation-authorized fixes. [Audio](snd-sdk.md) and [graphics](gfx-sdk.md) describe further direct-path cleanup/partial-effect limits.

## 9. Performance and resource constraints

Tier capacities are [memory constraints](memory.md#9-performance-and-resource-constraints); descriptor, nesting, staging and provider caches are separate limits. Accepted timing evidence applies only to its named path/configuration. MAME and source review do not prove peripheral wiring, real IRQ/NMI timing or analog output.

## 10. Implementation map

[IPC](../kernel/ipc/ipc.c) · [Call/IRQ shim](../kernel/ipc/ipc_asm.asm) · [Loader](../kernel/driver/driver_loader.c) · [Driver API](../drivers/include/driver.h) · [IOC](../drivers/ioc/ioc_proto.c) · [HID](../drivers/hid/hid.c) · [VIDEO](../drivers/v9958/v9958_proto.c) · [CONSOLE](../drivers/console/console_proto.c) · [IOCFAT](../drivers/iocfat/iocfat.c) · [TIMER](../drivers/timer/timer_proto.c) · [SOUND](../drivers/sound/sound_proto.c) · [SIO](../drivers/sio/sio_proto.c) · [JOY](../drivers/joy/joy_io.asm)

## 11. Validation and acceptance evidence

[Driver/service review](validation/2026-12-04-docs-services-drivers.md) and [architecture review](validation/2026-12-04-docs-architecture.md) check actual callbacks, failures and ownership. Existing software acceptance and physical acceptance remain distinct; board validation remains PENDING.

## 12. Related documentation

[Architecture](architecture.md) · [Memory](memory.md) · [Driver images](module-format.md) · [VFS](vfs.md) · [Graphics](gfx-sdk.md) · [Audio](snd-sdk.md) · [TUI](tui.md)
