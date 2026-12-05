# SDK contracts and native program structure

## Building native programs

A native program starts with a C entry point, a list of source files and a stack reservation. The SDK supplies startup, libraries, placement tools and the EXE packer. Start with a permanent program, then declare zones if code or assets need more backing than fits in the working map. The [development guide](development.md#application-development) and [tutorials](tutorials.md) walk through building and running an example.

### The native programming model

A KonaOS application is an independently built executable, not a collection of functions statically linked into the operating system. It has a process identity, a working memory image, a permanent stack and resources that belong to that process. It invokes services through the native ABI, normally using SDK wrappers, and releases its resources when it exits. The shell can launch it synchronously and resume when it terminates.

The SDK exists to make that model practical in C. A simple program should not need to know physical page numbers, the driver-domain layout or how to preserve the map when entering a syscall. It can work with a file handle, request a timer reading or call a graphics operation. The libraries supply the appropriate native crossing or direct device path. When an application grows beyond permanent memory, the same SDK adds explicit placement, segments and mapped data without requiring the application to manage the LS612 entries directly.

There are two useful levels of knowledge for an application developer. The first is the public contract: what a function accepts, what its return value means and which object it owns or borrows. The second is residency: which code, stack and data must remain reachable while a zone changes or a callback runs. The latter is rarely important for a small entirely permanent program, but becomes central when using CODE segments, DATA views or timer-delivered audio. See [memory](memory.md) for the complete explanation of those mechanisms.

## Services available to an application

Applications use typed handles and ordinary files, with optional exclusive graphics/audio/serial paths. Programs can stay permanent or use named CODE/DATA segments and logical zones. Application policy belongs in SDK/application code; the nucleus mediates mapping, process resources and provider calls.

The application's normal route to the system is through typed handles and SDK library calls. Binding a file or a device obtains a process-local object identity. A buffered stream adds convenience above the FILE protocol. The graphics and sound libraries use negotiated direct device paths during exclusive ownership, allowing them to render without a syscall for every pixel or register update. Their policies and buffers remain local to the application rather than enlarging the resident nucleus for every native program.

For a portable application, the meaningful dependency is on the public protocol or library contract. Direct I/O and mode-specific assets have additional dependencies on the negotiated backend. A program should check capabilities and choose an appropriate path rather than assume that a particular set of ports always denotes a particular device.

## Libraries and placement tools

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

### Build-time placement is part of the application architecture

The build tools have a job beyond compiling C and producing a flat binary. They know the logical addresses at which the program's permanent and segmented code will run. They can derive call and data relationships from object files, select library members, construct the needed CODE veneers and check that each segment fits the zone for which it was linked. The resulting EXE describes the image and its storage requirements to the loader.

```text
 C / assembly + library members
                |
            compile/link
                |
    classify permanent closure and segments
                |
       generate CODE veneers and layout
                |
        validate and pack native EXE
                |
      loader creates process and segment objects
```

This is what makes ordinary C call syntax usable for many calls across CODE segments: the placement pipeline inserts the permanent crossing machinery before producing the final executable. It cannot infer every possible function-pointer relationship from ordinary direct call relocations, which is why callbacks and pointer-member metadata have explicit placement rules. A map report is valuable not merely for fitting code, but for understanding which instructions will be reachable when those calls execute.

The SDK's static archives also allow an application to select the functionality it needs. A command-line utility should not carry graphics rendering or the tracker decoder simply because those libraries exist. Selecting additional capabilities increases the linked code and data closure, and some of that closure must remain permanent when a callback uses it.

### Build a program against an installed SDK

For a source file `hello.c` in the project directory, set `KOS_SDK_ROOT` to the extracted kit and include its application rule in the Makefile.

```make
include $(KOS_SDK_ROOT)/mk/kos.mk
$(eval $(call exe_program,hello,.,hello.c,STACK=256))
```

Run `make hello`. Inspect `build/user/hello.exe` with the kit's `tools/exepack.py dump` command. The map and placement report show which members linked and which must remain permanent. The standalone kit includes the [text UI manual](tui.md) under its package filename alongside the SDK and EXE references.

### What a small application needs

A permanent application can begin with an ordinary entry routine. The SDK startup supplies the C runtime boundary, interprets the argument tail and exits through the native process interface when the routine returns.

```c
int main(void)
{
    /* Perform application work through SDK libraries. */
    return 0;
}
```

The useful next step is to include the appropriate SDK header for the work the program actually does. The tutorials provide concrete working examples of console I/O, file operations and packaging; there is no need to begin with a manually marshaled RST call. Use the EXE packer's dump and the linked map to distinguish the code that became part of the program from the facilities offered by the complete SDK.

When the program runs under MAME, it is still the same native EXE consuming the system's public interfaces. Emulator staging and the OS image are development prerequisites, not parts of the application's source or its runtime ABI.

## Public interfaces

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

### Reading the public interface families

An application usually begins with process and console facilities, then chooses a file or device interface. Raw namespace and IPC calls are useful for typed protocols and lower-level services; the file wrapper translates the conventional file operations; compact C support handles ordinary memory, string, formatting and buffered-stream work. Higher-level libraries then build on those facilities rather than requiring new kernel operations for every use case.

The relevant header is the precise reference for the function's parameters, returned counts and supported flags. This chapter describes how to choose the interface, while [filesystem](filesystem.md) explains I/O semantics and the focused [graphics](gfx-sdk.md), [audio](snd-sdk.md), [text UI](tui-sdk.md) and [KRES](kres-sdk.md) manuals explain their application-specific lifecycle.

Timing facilities also have different purposes. Polling the monotonic timer lets foreground code measure elapsed time; a subscribed event lets a permanent handler advance bounded work when the system delivers notifications; RT registration and the IOC clock provide the much narrower NMI execution path used by sample playback. A callback is not a concurrent process, and an RT handler is not an unrestricted C interrupt routine. Pick the mechanism that matches the deadline and residency requirements.

## Permanent and segmented storage

Code/data requiring continuous visibility is permanent: entry/stack, low syscall staging, event handlers and their closure, CODE adapters/returns and asynchronously used tick state. A CODE segment may hide another segment while called; ordinary pointers into its hidden pages are not valid.

No initialized writable global data is supported in native EXE/SDK linking. Use zero-initialized storage plus runtime initialization; constants and declared DATA/CODE placement obey packer rules. The compact runtime does not supply every ISO C facility; compiler helper/library availability and format widths remain source constraints.

Readers copy descriptors but borrow backing resources. FILE/library singleton state is serialized. Saved mapping descriptors are metadata, not permanently displayed pointers.

### Permanent storage and logical zones

A native process always starts with seven primary pages and common in its working image. Within the ordinary application space the EXE can reserve disjoint CODE and DATA zones. A zone's addresses remain part of the logical layout, but the pages displayed there can change. Permanent code and data must occupy addresses outside those zones.

Imagine a program with a permanent main loop, one CODE zone for several decoders and one DATA zone for a streaming image buffer. The code zone can display a decoder when a veneer calls it, then another decoder when needed, without requiring both to be present in the permanent image. The data zone can display successive portions of an XMEM image object. The permanent stack, current session handles and callback state remain accessible throughout.

```text
  process home image
  +---------------------------------------+
  | permanent | CODE zone | DATA zone     |
  +---------------------------------------+
                   |            |
       select decoder A/B       expose a portion of object
                   |            |
       return restores prior    close restores prior backing
```

The resulting address space is not a flat heap of all process-owned pages. Ownership of an object and its current visibility are separate. Use a handle plus offset to retain a long-lived reference; use a temporary mapped pointer only while its view is active. A pointer returned from a DATA zone cannot be stored and reused after the view closes merely because the object is still allocated.

An ordinary call to a CODE segment uses a generated permanent veneer and an activation. It differs from calling a permanent function because the caller's instructions may disappear while the callee executes. Return must restore the predecessor's mapping before resuming those instructions. This is the reason for the restrictions on function pointers, permanent closure and stack placement, not a convention the programmer can ignore when ordinary tests appear to work.

## Startup, execution and standalone builds

The nucleus supplies a startup block at `0080h`, entry and permanent stack. Startup initializes BSS/runtime state, splits the counted raw tail and calls `main`. The argument vector contains supplied arguments without a synthetic program-name element. On return, SDK exit attempts buffered output then requests nonreturning teardown; ignored output errors do not change the requested status.

`exec/run` synchronously suspends a parent after the child is fully prepared and source resources close. Child exit restores the parent's exact context. A personality takeover uses a different, one-way lifecycle.

Standalone build rules use the SDK's prebuilt archives/startup; in-tree wrappers build matching inputs. Packing itself does not require the emulator. `make run` additionally stages 8.3 card names and uses MAME plus an OS image/map/plugin; those external prerequisites do not affect ordinary compilation.

### From an argument tail to main

A shell invocation with tail `"FIRST SONG.ZTR" 2` supplies two arguments. The nucleus copies the raw bytes. Startup checks the block version and length, initializes the segment veneer cache where needed and splits a private copy. `argv[0]` is `FIRST SONG.ZTR` and `argv[1]` is `2`. The program name is absent. An empty tail gives argc zero. A returned main status becomes the process exit status.

Spaces and tabs separate unquoted words. Single quotes protect literal text. Double quotes protect separators and support escaped double quotes and backslashes. Adjacent quoted and unquoted pieces form one word. Empty quotes contribute an empty argument. Parsing stops at the buffer end even for an unclosed quote. The SDK admits up to sixteen arguments.

### Choosing an I/O interface

Use a raw FILE handle for a bounded, unbuffered transfer and check its returned byte count. For many small reads, open a buffered stream and let the stream own the handle. For a consumer such as a picture decoder or song player, pass a reader and keep its backing object open. This choice determines who can seek, who must flush, and when the backing storage may be released. Closing a copied reader descriptor cannot close every consumer of a shared cursor.

### Resource ownership across process execution

A synchronous child is prepared before the parent is suspended. It receives its own process resources and a copy of the CWD, with fresh standard console bindings when available. The parent's file cursors and objects remain its own. On exit the kernel reclaims the child's resources and restores the saved parent continuation. A program using the SDK should not rely on a child having inherited a parent handle simply because the numerical values in the two programs look alike.

Within a process, the application should still explicitly close resources in a useful order. A reader borrows its backing file or resource; a view depends on its object; a player may retain a reader and callback closure; an exclusive graphics or sound session controls a shared peripheral. Close dependents before owners and stop asynchronous delivery before retiring its state. Process teardown is a final ownership boundary, not a replacement for checking errors at the point that the application can still report or recover from them.

## Placement and callbacks

### Declaring zones

`ZONES=name=FIRST+COUNT[/code|/data]:...` declares up to four disjoint runs in pages 1–6; ids follow declaration order. Generated `zones.h` names ids/bases/sizes/use and segment ids. [EXE](exe-format.md) owns encoded bytes and entry/stack exclusions.

`OVERLAYS=name@zone:...` declares CODE segments. `DATASEGS=name@zone:...` declares bound data; a data-only CODE-zone segment follows CODE activation rules. `BLOBS=file:...` declares unbound DATA. `PLACE=module=segment` pins members; `PERMANENT=...` retains source closure, and `PRIVATE=...` keeps designated module data/constants with its segment and rejects outside references. `HEADROOM` and `STACK_TOP` affect permanent layout. [The rule](../mk/kos.mk) owns exact accepted syntax; FARn/DATAn/RESIDENT options are refused.

Event/callback closure must stay permanent unless the specific callback metadata proves a shared CODE placement. A handler cannot invoke CODE veneers. View preparation, opening, closing and release are separate. For runtime objects, `xfree` returns `EBUSY` while any view is open; loader segments refuse individual free and release at exit. Keep arithmetic/counts and NUL scans within their public contracts.

### Choosing what to place permanently

Begin by identifying the instructions and data that have to remain visible under every mapping the program uses. The entry and stack are obvious examples. Less obvious are an event handler's call graph, a player's tick tables, the code that opens and closes a view, and the data referenced by a function pointer invoked during a crossing. Treat these as a closure rather than marking only the handler's entry symbol permanent.

Then identify work that runs in bounded, synchronous phases: an infrequently used decoder, import operation or command-specific implementation. Such code is a candidate for a CODE segment provided its call/return and data references obey the placement contract. Large assets can be represented as DATA segments or XMEM objects and accessed through bounded views or copies. The object may outlive any particular view and may be accessed without reserving a logical window for its full size.

A useful debugging question is not simply "where did the linker put this function?" but "which map will be active when this function reads that datum or returns to its caller?" A pointer-member table that the placer cannot see may otherwise cause code to look correct in the home image but fail after a segment change. The placement report and the generated zone definitions give concrete evidence of the intended arrangement.

### Callback and stream scheduling

An application with a foreground event loop can periodically process input, draw bounded regions and service a streaming player. Timer events can advance the player's permanent resident tick closure; source reads and decoding that might block remain foreground work. This allows music to continue while the application performs ordinary operations, but it is not a guarantee of playback during an arbitrarily long redraw or synchronous child execution.

Before introducing callbacks into an existing application, identify its shared scratch and libraries that assume serialization. A callback must not independently reuse an interrupted FILE cursor, TUI model, graphics upload state or request scratch without a contract that makes the operation safe. The event mechanism preserves the native continuation and certain designated SDK state; it does not make every library reentrant. The [audio](snd-sdk.md) chapter provides a concrete producer/consumer example and the [ABI](abi.md) describes the underlying crossing.

## Reporting failures

Failed calls can retain partial buffers/output or local state; see [files](filesystem.md), [graphics](gfx-sdk.md), [KRES](kres-sdk.md), [audio](snd-sdk.md) and [TUI](tui-sdk.md). SDK cleanup often ignores provider/refusal status. Formatting temporary bounds, unbounded string scans, input numeric wrap and narrowed handles/coordinates remain caller constraints on the Z80 target.

Unbound segment image+BSS is at most 65535 bytes under packer admission, with nonempty host payload and row/object/page availability constraints. Bound segments also fit their zones. Runtime success does not follow from satisfying only a format maximum.

## Program and stream budgets

Permanent capacity, declared zones, finite page/object/view/activation pools, private stack and library BSS all constrain a program. The placer leaves configured headroom and emits a plan on refusal. No complete application timing or stack maximum follows from library reservations or default stack options.

Stream planning APIs report configuration/measurements; chosen rates, worst foreground pause and producer slack determine safe buffering. No universal uninterrupted-audio or frame-rate promise applies.

## Implementation locator

[Rules](../mk/kos.mk) · [In-tree SDK wrapper](../user/sdk/exe.mk) · [Placer](../tools/exeplace.py) · [EXE packer](../tools/exepack.py) · [SDK packer](../tools/sdkpack.py) · [Emulator runner](../tools/exerun.py) · [Startup](../user/sdk/src/crt0.asm) · [Veneers](../user/sdk/src/mk2/vcall.asm) · [Native ABI](abi.md)

## Further reading

[Application and build guide](development.md) · [Tutorials](tutorials.md) · [Driver guide](driver-development.md) · [Architecture](architecture.md) · [Memory](memory.md) · [EXE](exe-format.md) · [Files](filesystem.md) · [Graphics](gfx-sdk.md) · [Audio](snd-sdk.md) · [TUI](tui-sdk.md) · [Resources](kres-sdk.md)
