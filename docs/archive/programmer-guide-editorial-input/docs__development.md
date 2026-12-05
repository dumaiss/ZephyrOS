# Application and kernel development

This is a task guide for the supported Mk2 checkout. Start with the
[progressive tutorials](tutorials.md) if you have not built a native program.
[SDK](sdk.md) and [architecture](architecture.md) explain the system;
headers and source definitions own exact contracts and algorithms.

## Application development

### Choose the boundary

Use the SDK for ordinary file, input, drawing, sound and resource tasks. Open
namespace paths and keep typed handles intact; a driver endpoint number is not a
file handle. Put application policy in the application. Use
[driver development](driver-development.md) for a provider or peripheral, and
[kernel development](#kernel-development) for process, mapping or gate work.
There is no returning CP/M/BDOS bridge in the supported application path.

### Set up a program

Build `make sdk KOS_JOBS=1` in the checkout, or unpack a matching Mk2 SDK
release. Copy its `template` directory outside the SDK. Set `KOS_SDK_ROOT` to
the SDK root and use `exe_program` as in [tutorial 1](tutorials.md#1-build-and-run-a-program).
Include `kos.h` before optional SDK headers. The rule supplies ABI include order,
startup and archives; do not add nucleus-private include paths or include `abi/`.
Use source filenames relative to the declaration's directory and `LIBS=gfx`,
`LIBS=snd`, `LIBS=kres`, `LIBS=tui` or `LIBS=tui_widgets:tui` as required.

The standalone archive bundles SDK, TUI and EXE references, not the entire
checkout documentation/source tree. Use these checkout guides alongside the
release; links to source files require the checkout. SDK packaging is defined by
[the packer](../tools/sdkpack.py).

Initialize writable globals at runtime; zero-initialized storage and immutable
constant tables have different placement rules. Keep full mathematical buffer
extents inside target memory and avoid unsupported compiler helpers such as
32-bit multiplication. `main` receives supplied arguments starting at `argv[0]`,
without a program-name argument. Check `argc` before reading it.

### Grow beyond permanent memory

First build without explicit placement. Inspect `build/user/NAME/place/placement.txt`
and the manifest/map when placement refuses or size grows. Reserve stack/headroom
for the actual call path. Then declare [named zones](sdk.md#71-zones), CODE
segments for callable overlays and DATA segments for tables/state. Use
[tutorial 3](tutorials.md#3-use-objects-and-named-zones) rather than manually
changing page mappings. Keep callbacks, event handlers and their transitive code,
constants and data permanent. Mark a handler source `PERMANENT=events.c`; placing
only its entry symbol is insufficient. A handler cannot call CODE veneers.

Review pointer tables when adding callbacks to a library: ordinary call
relocations cannot discover every function-pointer edge. The
[program rule](../mk/kos.mk) declares library pointer-member metadata. For private
CODE-local state, use `PRIVATE` with explicit placement and resolve every outside
reference the placer refuses. Do not suppress a placement refusal by hiding
references. Keep pointers only while the matching object/view is valid and shown.

### Files, events and shutdown

Use `/system` for recovery files and `/fs` for card files; select paths explicitly
in examples because production need not contain demo files. Handle short reads,
short writes, zero progress and negative status separately. Buffered acceptance
is not a successful provider flush. Check `fflush` and `fclose`; a failed push can
leave a batch after partial progress, so blind retry can duplicate output.
[Tutorial 2](tutorials.md#2-read-a-file-with-buffered-io) shows a read-only path.

For events, open the device, install a permanent handler with `notify`, arm the
source (for timers, `timer_event`), and keep its handle and closure alive. Consume
counts in foreground work; do not put blocking I/O or overlay calls in the
handler. Before repurposing state, disarm the source and remove its notification,
then close the handle. Check the [event header](../user/sdk/include/kos/event.h)
for the zero-period and null-handler forms. Review each registration and cleanup result before continuing. Process exit is cleanup assistance, not
proof that an ignored release succeeded. A parent invoking `run` is suspended
synchronously and resumes after child exit; children receive fresh standard
handles, not an inherited open-file table. See [process contracts](../user/sdk/include/kos/process.h).

## Build and debug

### Image selection

From the checkout, a production build is `make KOS_JOBS=1`. The nucleus image
lands at `build-mk2/konaos-mk2.bin`; driver/program/SDK inputs are below
`build-mk2/sys`. Keep a custom system's generated configuration separate:

```sh
make KOS_JOBS=1 SYSTEM=production BUILD=build-guide/sys MK2_DIR=build-guide mk2
make KOS_JOBS=1 sdk BUILD=build-guide/sys
```

`SYSTEM` selects `systems/NAME.json`; it does not create a system definition.
Review its ordered drivers, `boot`, `store` and after-exit policy before building.
`systems/production.json` boots `/system/shell.exe` with relaunch policy. The
[launcher](../kernel/main.c) selects the monitor on configured-program load
failure, and stops on required-driver failure.

| Task | Build target | Result |
|---|---|---|
| Serial console | `console-serial-image` | `build-console-serial-selftest/konaos-console-serial-selftest.bin` |
| Filesystem scenario | `fs-image` | `build-fs-selftest/konaos-fs-selftest.bin` |
| IPC scenario | `ipc-image` | `build-ipc-selftest/konaos-ipc-selftest.bin` |
| Namespace scenario | `ns-image` | `build-ns-selftest/konaos-ns-selftest.bin` |
| XMEM scenario | `xmem-image` | `build-xmem-selftest/konaos-xmem-selftest.bin` |
| SDK demo | `hello-image` | `build-helloworld/konaos-helloworld.bin` |
| Missing/corrupt boot file | `boot-missing-image`, `boot-corrupt-image` | Corresponding `build-boot-*-selftest/` images |

These image targets build; their `*-selftest` counterparts also run focused
software checks where defined. `helloworld-image` includes the SDK check while
`hello-image` is the build-only target. Use the current [Makefile](../Makefile)
for exact prerequisites. Do not infer a target from an older image name.

### Inspect and diagnose

Record the command, compiler version, selected system, input hashes and output
SHA-256 before comparing results. Inspect the generated `sys/system.mk`,
`sys/drivers.man`, `sys/modules/drivers.plan.json`, nucleus `$(MK2_DIR)/$(MK2_LINK_NAME).map` (production
`build-mk2/konaos-mk2.map`) and
program `build/user/NAME/` map, manifest and placement report. Link, pack and map
checks enforce different constraints; a successful link does not prove valid
residency, an admitted image does not prove boot, and boot does not prove a device
operation completed.

If the image fails before normal console output, capture the SIO channel-B early
diagnostic lane at 115200 8N1. Check recovery validation, required image lookup,
dependency resolution, boot and hot init in that order. A missing required driver
is fatal; do not assume a serial fallback. If the shell is running, invoke
`/system/monitor.exe` for diagnosis. Its memory bank selector `0` denotes the
caller's map, and port access is raw I/O after minimum-port admission; consult
[monitor](monitor.md) before writing device ports. Arbitrary kernel-map inspection
is not supplied by a wider help constant.

For program debugging, `make run KOS_MAME=...` needs a compatible Zephyr-80 Mk2
MAME build or emulator bundle, ROM image, matching nucleus map (`konaos-mk2.map` for production) and the KonaOS Lua
plugin. Outside a bundle provide `KOS_FLASH`, `KOS_OSMAP` and `KOS_MAME_PLUGINS`.
Use `KOS_RUN`, `KOS_RUN_ARGS`, `KOS_ASSETS`, `KOS_MAME_ARGS=-debug` and
`KOS_BREAK` as defined in [the rule](../mk/kos.mk). Staged card names are 8.3;
check the runner's displayed mapping. Emulator behavior is a debugging aid;
[board results](#board-bring-up) need separate evidence.

### Validation and measurement

Choose a focused build/check for the changed behavior. `make check` invokes
`clean`, rebuilds, checks reproducibility and runs broad discovery. `check-fast`
also builds native applications and `native-woh`; its external prerequisite is
`WOH_APP` (default `../WestOfHouse/app`). Do not invoke it just to validate prose
or compile an application. `make clean` removes `build*` artifacts and prior
acceptance images. Copy required artifacts/evidence before authorized cleaning.

For shared heavy jobs use one foreground lock, at least 6 GiB available RAM,
`KOS_JOBS=1`, one OMP/BLAS thread, a timeout and a 4 GB address-space limit.
Serialize builds. Capture stdout/stderr, elapsed time, failure/skip reasons,
image names and hashes. Do not call a missing prerequisite a pass.

When measuring, compare an uninstrumented image with a deliberately instrumented
one and state which path is timed. `phase-image` builds IOC phase instrumentation;
it does not establish zero observer effect. Include syscall staging, descriptor
capture, provider work, return copies, SDK buffering and completion waits in a
full-path comparison. Compare counters with wall time and real device completion;
submission/queue acceptance is not completion. Maintain stream refill slack for
the worst foreground pause, not just average throughput. Keep transport chunks,
record boundaries, ring wrap and zero/short reads explicit.

### Board bring-up

1. Select a system whose console matches the available display/HID or serial
   setup. Build the image, record its 512 KiB length and SHA-256, and retain its
   matching map and manifest. Check board revision, ROM device and programmer
   wiring against the actual machine; this repository provides no universal
   flash command.
2. Program that exact ROM image using the board's external programmer and verify
   readback against the retained hash. Connect the early SIO-B diagnostic lane at
   115200 8N1 and the configured normal console. Reset and capture the full boot
   transcript. A software restart does not guarantee reset of peripheral state.
3. Confirm required drivers and the selected program. Production reaches the
   shell on video/HID. Run `/system/hwtest.exe` from the shell for the exerciser
   only when the attached hardware matches its prerequisites.
4. For automated capture, start `make smoke-hardware SERIAL_PORT=/dev/ttyUSB0`
   after the image exists, then press RESET. The tool prints its expected image
   and hash; it does not flash ROM. `smoke-hardware-hwtest` uses production;
   `smoke-hardware-shell` uses the serial-console image and checks a whole shell
   session. Read [the smoke implementation](../tools/serial_smoke.py) for wiring,
   host synchronization and each mode's prerequisites.
5. Save card-present and card-absent observations, failed stages, device setup and
   reset method with the image hash. Hardware status remains PENDING until these
   observations exist. Simulator/MAME results do not establish wiring, interrupt
   timing or analog behavior.

## Kernel development

### Locate the change

Start at [architecture](architecture.md) and [memory](memory.md), then choose
one boundary and follow its callers before editing:

| Task | Starting points and related contracts |
|---|---|
| Reset or launcher | [bootstrap](../boot/mk2/start.asm), [main](../kernel/main.c), [boot](boot.md) |
| Syscall or driver crossing | [gate](../kernel/syscall/entry.asm), [dispatcher](../kernel/syscall.c), [IPC](../kernel/ipc/ipc.c), [ABI](abi.md) |
| Process/EXE | [exec](../kernel/process/exec.c), [launch](../kernel/process/launch.asm), [format header](../formats/include/exe.h), [EXE](exe-format.md) |
| Objects, views and stacks | [XMEM syscalls](../kernel/syscall/xmem.c), [views](../kernel/memory/mk2/view.c), [view operations](../kernel/memory/mk2/view_ops.asm) |
| Namespace/files | [router](../kernel/vfs/router.c), [handles](../kernel/vfs/handles.c), [VFS](vfs.md), [files](filesystem.md) |
| Interrupts/RT | [IRQ entry](../kernel/irq/entry.asm), [RT](../kernel/syscall/rt.c), [memory constraints](memory.md#7-invariants-and-constraints) |

### Plan a coherent change

For a syscall change, trace public declaration/record, SDK staging, assembly gate,
dispatch, kernel service and callers; keep error representation and ownership
consistent across them. For a handle limit, inspect tag/generation encoding,
invalid sentinels, narrowing, descriptor tables and every producer/consumer;
raising one array bound is insufficient. For VFS changes, exercise routing,
provider dispatch, short I/O and close/failed-open cleanup. For EXE changes,
review the format header, host manifest/placer/packer and target loader together,
including malformed input and rollback before parent suspension. The tables in
[EXE](exe-format.md) own wire details. A new device service usually belongs in a
driver, not an added kernel hardware branch.

Before changing residency, locate each instruction, literal, stack and saved
return address across system/working/domain mappings. Preserve mirror-before-OUT,
common gate-stack visibility and caller page-zero identity. Distinguish ordinary
calls from RST entries and NMI; NMI has its own minimal contract and cannot use
ordinary call/mapping/stack-switch machinery. Trace IFF capture/restoration and
EI/return ordering from actual source; do not introduce a blanket DI/EI pair
around a path that must preserve caller state.

### Build, inspect and validate

Use an isolated image directory as above. Compare the linked map and generated
residency inputs in [config/residency-mk2.json](../config/residency-mk2.json), not
just source size. Fixed/common/cold and driver-hot room are different budgets;
recount the complete linked system, including alignment, veneers, stubs, BSS and
stack reservations. A free-byte snapshot is not a promise of callable-stack room.

Reproduce the smallest observable failure first, then validate normal and refusal
paths with the appropriate focused image. Capture mapping identity as well as PC
when stopping in simulator code: the same logical address can name another page.
For a driver change follow [the driver validation procedure](driver-development.md#validate-and-debug).
Measure full-path cost and persistent peripheral state as above. Keep software
acceptance, reproducibility and physical smoke evidence separate. Do not promote
a board result from unchanged bytes alone.

## Related paths

[SDK](sdk.md) · [Tutorials](tutorials.md) · [Driver guide](driver-development.md) ·
[Graphics](gfx-sdk.md) · [Audio](snd-sdk.md) · [TUI](tui.md) · [KRES](kres-sdk-design.md)
