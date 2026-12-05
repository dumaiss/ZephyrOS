# SDK contracts and native program structure

## 1. Purpose and scope

The SDK supplies native Mk2 startup, C libraries, public headers, placement rules and packers. This is the contract/organization reference used by [application development](development.md#application-development) and [progressive tutorials](tutorials.md). Public C APIs live at their header declarations; this document links them instead of reproducing signatures/error tables.

## 2. Architectural context

Applications use typed handles and ordinary files, with optional exclusive graphics/audio/serial paths. Programs can stay permanent or use named CODE/DATA segments and logical zones. Application policy belongs in SDK/application code; the nucleus mediates mapping, process resources and provider calls.

## 3. Components and responsibilities

| Component | Purpose |
|---|---|
| [Program rule](../mk/kos.mk) | `exe_program`, compiler/link roots, library selection and placement options |
| [Startup](../user/sdk/src/crt0.asm) | Initialize supported runtime state, split raw tail and call main/exit |
| libkos / klibc | Syscall/protocol wrappers, buffers, readers and compact C support |
| libgfx / libsnd | Exclusive device policy and resident/direct hot paths |
| libtui / widgets | Logical text surface and controls |
| libkres | Named resources, adapters, caches and staged loads |
| [SDK packer](../tools/sdkpack.py) | Standalone headers, libraries, tools and rules |

The native placement pipeline links program/library members, derives areas/relocations, classifies permanent/segment closure and emits CODE veneers plus manifests before packing. Explicit pointer-member metadata covers callback tables that ordinary call relocations cannot discover. Module placement is therefore a runtime visibility contract, not just size optimization.

## 4. Interfaces and contracts

Include [kos.h](../user/sdk/include/kos.h) and appropriate public SDK headers. The build puts the ABI include root before wrapper headers so quoted `kos/...` references resolve correctly; clients do not include nucleus-private `abi/` paths.

| API family | Public contract |
|---|---|
| Console, key, mouse, joy | [console](../user/sdk/include/kos/console.h), [key](../user/sdk/include/kos/key.h), [mouse](../user/sdk/include/kos/mouse.h), [joy](../user/sdk/include/kos/joy.h) |
| Files/objects/processes | [fs](../user/sdk/include/kos/fs.h), [ipc](../user/sdk/include/kos/ipc.h), [process](../user/sdk/include/kos/process.h) |
| Objects/views/segments | [xmem](../user/sdk/include/kos/xmem.h), [seg](../user/sdk/include/kos/seg.h) |
| Events/timers/RT/serial | [event](../user/sdk/include/kos/event.h), [timer](../user/sdk/include/kos/timer.h), [rt](../user/sdk/include/kos/rt.h), [serial](../user/sdk/include/kos/serial.h) |
| Readers/stream planning | [reader](../user/sdk/include/kos/reader.h), [stream](../user/sdk/include/kos/stream.h) |
| Drawing/audio/resources/TUI | [gfx](../user/sdk/include/kos/gfx.h), [snd](../user/sdk/include/kos/snd.h), [kres](../user/sdk/include/kos/kres.h), [tui](../user/sdk/include/tui.h) |
| Compact C support | [stdio](../user/sdk/include/klibc/stdio.h), [string](../user/sdk/include/klibc/string.h), [formatting](../user/sdk/include/klibc/fmt.h) |

The SDK converts native carried errors where specified; provider CALL may return negative signed status with carry clear. C `int`/pointers/counts and arithmetic representation follow the supported SDCC Z80 target, not a host compiler's defaults.

## 5. Data and memory model

Code/data requiring continuous visibility is permanent: entry/stack, low syscall staging, event handlers and their closure, CODE adapters/returns and asynchronously used tick state. A CODE segment may hide another segment while called; ordinary pointers into its hidden pages are not valid.

No initialized writable global data is supported in native EXE/SDK linking. Use zero-initialized storage plus runtime initialization; constants and declared DATA/CODE placement obey packer rules. The compact runtime does not supply every ISO C facility; compiler helper/library availability and format widths remain source constraints.

Readers copy descriptors but borrow backing resources. FILE/library singleton state is serialized. Saved mapping descriptors are metadata, not permanently displayed pointers.

## 6. Operation and lifecycle

The nucleus supplies a startup block at `0080h`, entry and permanent stack. Startup initializes BSS/runtime state, splits the counted raw tail and calls `main`. The argument vector contains supplied arguments without a synthetic program-name element. On return, SDK exit attempts buffered output then requests nonreturning teardown; ignored output errors do not change the requested status.

`exec/run` synchronously suspends a parent after the child is fully prepared and source resources close. Child exit restores the parent's exact context. A personality takeover uses a different, one-way lifecycle.

Standalone build rules use the SDK's prebuilt archives/startup; in-tree wrappers build matching inputs. Packing itself does not require the emulator. `make run` additionally stages 8.3 card names and uses MAME plus an OS image/map/plugin; those external prerequisites do not affect ordinary compilation.

## 7. Invariants and constraints

### 7.1 Zones

`ZONES=name=FIRST+COUNT[/code|/data]:...` declares up to four disjoint runs in pages 1–6; ids follow declaration order. Generated `zones.h` names ids/bases/sizes/use and segment ids. [EXE](exe-format.md) owns encoded bytes and entry/stack exclusions.

`OVERLAYS=name@zone:...` declares CODE segments. `DATASEGS=name@zone:...` declares bound data; a data-only CODE-zone segment follows CODE activation rules. `BLOBS=file:...` declares unbound DATA. `PLACE=module=segment` pins members; `PERMANENT=...` retains source closure, and `PRIVATE=...` keeps designated module data/constants with its segment and rejects outside references. `HEADROOM` and `STACK_TOP` affect permanent layout. [The rule](../mk/kos.mk) owns exact accepted syntax; FARn/DATAn/RESIDENT options are refused.

Event/callback closure must stay permanent unless the specific callback metadata proves a shared CODE placement. A handler cannot invoke CODE veneers. View preparation, opening, closing and release are separate; For runtime objects, `xfree` returns `EBUSY` while any view is open; loader segments refuse individual free and release at exit. Keep arithmetic/counts and NUL scans within their public contracts.

## 8. Errors, cleanup and recovery

Failed calls can retain partial buffers/output or local state; see [files](filesystem.md), [graphics](gfx-sdk.md), [KRES](kres-sdk-design.md), [audio](snd-sdk.md) and [TUI](tui.md). SDK cleanup often ignores provider/refusal status. Formatting temporary bounds, unbounded string scans, input numeric wrap and narrowed handles/coordinates remain caller constraints in the reviewed source.

Unbound segment image+BSS is at most 65535 bytes under packer admission, with nonempty host payload and row/object/page availability constraints. Bound segments also fit their zones. Runtime success does not follow from satisfying only a format maximum.

## 9. Performance and resource constraints

Permanent capacity, declared zones, finite page/object/view/activation pools, private stack and library BSS all constrain a program. The placer leaves configured headroom and emits a plan on refusal. No complete application timing or stack maximum follows from library reservations or default stack options.

Stream planning APIs report configuration/measurements; chosen rates, worst foreground pause and producer slack determine safe buffering. No universal uninterrupted-audio or frame-rate promise applies.

## 10. Implementation map

[Rules](../mk/kos.mk) · [In-tree SDK wrapper](../user/sdk/exe.mk) · [Placer](../tools/exeplace.py) · [EXE packer](../tools/exepack.py) · [SDK packer](../tools/sdkpack.py) · [Emulator runner](../tools/exerun.py) · [Startup](../user/sdk/src/crt0.asm) · [Veneers](../user/sdk/src/mk2/vcall.asm) · [Native ABI](abi.md)

## 11. Validation and acceptance evidence

[SDK source review](validation/2026-12-04-docs-sdk-abi.md) and [architecture review](validation/2026-12-04-docs-architecture.md) establish these contracts. This reference has no new compilable C example; practical guide commands/examples require their own focused verification. No fresh product build or physical-board result is claimed; hardware remains PENDING.

## 12. Related documentation

[Application and build guide](development.md) · [Tutorials](tutorials.md) · [Driver guide](driver-development.md) · [Architecture](architecture.md) · [Memory](memory.md) · [EXE](exe-format.md) · [Files](filesystem.md) · [Graphics](gfx-sdk.md) · [Audio](snd-sdk.md) · [TUI](tui.md) · [Resources](kres-sdk-design.md)
