# KonaOS architecture

Start with the [address translation example](#2-how-a-logical-address-reaches-memory) and [reset sequence](#3-from-reset-to-the-shell) for the machine foundations. The [child lifecycle](#5-from-shell-to-child-and-back), [syscall crossing](#6-crossing-into-the-nucleus) and [view examples](#7-objects-views-and-code-activations) follow one running program. The [reading map](#17-glossary-and-reading-map) indexes the detailed references.

## 1. A native operating system for the Zephyr-80

KonaOS lets a Z80 run C programs, use files, and drive a display, instruments and other peripherals while seeing only 64 KiB of memory at a time. Consider the shell launching a picture viewer. The shell can ask the system to load the program by name. The viewer can open a file, acquire the display and stream pixels to video RAM. When it exits, the shell continues at the call that launched it. Each of those conveniences depends on a different part of the system.

```text
 Host tools ── place code, resolve dependencies, pack images ──► Boot ROM
                                                                  │
                                                         bootstrap + ROMFS
                                                                  │
 Shell or application                                             ▼
   ├─ SDK wrappers ── common entry ──► nucleus (processes, maps, namespace)
   │                                      │                  │
   │                               recovery files       service dispatch
   │                                                         │
   └─ SDK rendering/playback ── exclusive device access      ▼
                                 └───────────────► hardware ◄── resident drivers
```

The nucleus keeps the information that has to agree across callers: which physical pages belong to a process, which process is running, where a path resolves and who holds a device. A protocol defines what a request means. The provider decides how to carry it out. Whether to draw a picture immediately, queue drawing commands, or discard a partly loaded picture is application policy. Keeping that work in the SDK saves resident nucleus space and lets each program link the policies it uses.

Drivers remain resident because devices retain state between calls and can interrupt while someone else is running. The system builder selects the drivers and resolves their dependencies before boot. The host can inspect all linked code and reject a placement that would hide an interrupt callback. It can also decide where each executable segment fits. This moves work off the Z80 and makes the memory cost of a configuration visible before it is installed.

One foreground program runs at a time. It can synchronously call a child and receive events, but there is no general thread scheduler. Native code is trusted: it can issue port instructions. An exclusive handle records an agreement that the rest of the system observes. Page ownership makes release predictable but cannot contain a program that deliberately changes the machine. Software using paths, typed protocols and SDK calls depends chiefly on those interfaces. A direct renderer also depends on the backend and capabilities it negotiated. That distinction sets the practical boundary for portability.

### The design problem

The central difficulty is not simply how to attach more memory to an eight-bit computer. It is how to make that memory useful to independently developed programs without asking each author to understand the wiring of the mapper, the placement of every driver, or the private state of the kernel. An application that opens a file needs the identity of that file and a way to transfer its contents. It does not need to know which physical pages contain the filesystem provider or how to get back from those pages after the operation.

KonaOS therefore distinguishes the mechanism that establishes an execution environment from the interfaces used inside that environment. Address translation, process ownership and context restoration are nucleus mechanisms. A device's protocol describes the useful work that can be requested of its provider. An SDK library can then turn that protocol into a more convenient programming interface, or perform work locally when involving the nucleus would be unnecessary.

There is another consequence of this division: the appropriate unit of work is not always the system call. Drawing a line or advancing a music stream may involve many small hardware operations. When a program legitimately owns a device, the negotiated direct-access path allows its library to carry out those operations without repeatedly entering the nucleus. Ownership is still established through the system. This is not a bypass of the resource model but a different way of exercising a resource once acquired.

The distinction between preparation and execution recurs throughout the design. The host prepares a linked executable; the loader establishes its backing pages; the running application enters a prepared CODE segment. A driver is selected and its dependencies resolved when constructing the system image; its endpoints are installed at boot; a later request uses an already established service. Each stage performs the work for which it has the best information. On a small machine this is both a memory-saving technique and a way to make the runtime behavior easier to reason about.

The following chapters trace those ideas from reset through ordinary application execution. The detailed subsystem manuals develop the same mechanisms with their specific constraints and interfaces.

## 2. How a logical address reaches memory

The CPU puts a 16-bit address on its bus. With translation enabled, the top three bits select one of eight logical regions, and the low thirteen bits give a byte offset within an 8 KiB page. The LS612 dynamic address translator (DAT) supplies the physical page number. For example, a fetch at `6123h` uses entry 3 and offset `0123h`. Changing just entry 3 can make that instruction fetch entirely different bytes.

```text
 Physical memory                  Logical address     system context        working context
 00h–3Fh   512 KiB ROM            0000h–1FFFh         system/lent page 0     process low page
 40h–7Fh   512 KiB SRAM           2000h–5FFFh         fixed nucleus         primary or zone
                                  6000h–9FFFh         cold pair or driver   primary or zone
                                  A000h–BFFFh         source window/driver  primary or zone
                                  C000h–DFFFh         dest. window/driver   primary or zone
                                  E000h–FFFFh         common page 7Fh       common page 7Fh
```

The DAT holds both sets of eight entries. Selecting a context changes which eight are used together. Editing an entry changes the page visible in that region when its context is selected. Both contexts keep their highest region on the same SRAM page. A gate executing there can switch contexts and still fetch its next instruction. Low page-zero stubs at the Z80's fixed entry addresses forward system calls, view changes and NMI into code that survives the transition. The remainder of the two address spaces can serve substantially different purposes.

Each process has a **home image**, the list of its seven primary pages followed by common. An active zone can temporarily replace some entries. The system context can likewise lend page zero, select a cold set, run a driver or expose source and destination pages for copying. A copy across a physical page boundary must advance to the next page from the owner's list. Adjacent logical bytes need not belong to adjacent physical pages.

Software mirrors record the intended DAT entries. A mapper writes the mirror **before** issuing the corresponding hardware OUT. An NMI can fall between those instructions, so mirror equality alone cannot prove an outstanding write reached the hardware. Partial changes invalidate the identity used to skip redundant full working-image loads. A completed load can publish its identity once all entries agree. Even a correct final map is unsafe if the transition temporarily removes the executing instruction, a datum needed for the next step, or the stack holding the return address. The design of every gate follows from that constraint.

## 3. From reset to the shell

```text
 Reset, ROM in pass mode      instruction fetch at zero, no usable SRAM stack
   → enable translation      keep the executing ROM page at logical zero
   → copy ROM into SRAM      fixed nucleus, cold sets and common image
   → build low vectors       construct system page zero in writable memory
   → jump into common SRAM   finish both maps and mirrors, select system, set SP
   → start the C runtime     copy initialized data and clear designated BSS
   → initialize nucleus      reserve pages, initialize events, RT route and IRQs
   → validate ROMFS          admit the recovery directory before consuming it
   → process drivers.man     load domain pages, publish services, run boot/init
   → launch shell.exe        enter an ordinary native process in its working map
```

Reset code disables maskable interrupts and stops the IOC real-time source. Even a subroutine call would push a return address, so the first stage works in registers without CALL or PUSH. ROM has no writable shadow. The bootstrap programs source and destination mappings and copies actual bytes into SRAM. It keeps its own fetch path on ROM until it can jump into the common SRAM image. From there it can replace low ROM with system page zero and establish a stack. Final common setup initializes all sixteen mirrors, including entries programmed before mirror storage was available. C startup clears the sections it owns. Individual subsystems must initialize their own common state.

Boot needs a filesystem before external storage has a driver. The image therefore carries an immutable ROMFS containing the driver manifest, modules and recovery programs. After validating its directory, the nucleus loads the required modules in build order. Once services are ready, the launcher attempts console reset and starts `/system/shell.exe`. Normal exit follows the configured relaunch policy.

A corrupt ROMFS or a required driver initialization failure stops normal boot. Polled serial output is available early enough to report these failures. Later, if the selected program fails to load, the launcher can try `/system/monitor.exe`. A successful monitor exit retries the configured program. Failure to load the fallback halts. Reboot requests reset from the IOC. An absent controller, conflicting RT ownership or a reset request that returns can produce an error.

## 4. Where nucleus and driver instructions execute

Fixed nucleus pages remain visible in the system context while the two middle regions change roles. Frequent crossing code, bookkeeping and operations that change the windows themselves belong here or in common. Less frequently needed loader and namespace code occupies **cold sets**. Two physical page pairs can link to execute at the same logical addresses. A fixed veneer saves the old pair and return information, selects the callee's pair and transfers control. On return the veneer restores the predecessor before resuming the caller. A pointer into the departing pair loses its meaning for the duration of the call. Data needed across it must travel in stable storage.

```text
 application               common gate           nucleus                resident driver
 working map, process SP → shared code/stack → system, fixed dispatch
                                                 ├─ veneer → cold set → restore
                                                 └─ install domain and fixed driver SP → dispatch
                                                    fixed/common callbacks             │
 resume same map and SP ← shared return gate ← restore system windows ◄────────────────┘
```

A driver endpoint shares the processor with its caller. Its hot code and data occupy system entries 3–6 during dispatch. Those entries displace the cold and copy windows. A driver callback that needs to copy bytes must run from code that remains reachable as those windows change, using a safe stack and restoring the windows before returning to driver code. An ordinary call into displaced cold code would fetch unrelated instructions. This is why an internal nucleus service available to a cold routine is not automatically a service a driver can invoke. The driver bootstrap exposes a bounded set of callbacks with suitable placement and lifetime rules.

The outermost driver call uses the fixed driver stack. IRQ handling has its own fixed ISR stack and a common transition area. A foreground process owns its permanent stack, including any retained event frame. These separate stacks allow the system to restore a suspended computation even when an intervening handler temporarily gives its old logical addresses another meaning.

## 5. From shell to child and back

The shell asks to execute a file with a raw argument tail. The nucleus must keep the shell recoverable until it knows it can enter the new program. It also needs the file provider and loader workspace while constructing the image. It therefore separates **preparing a child** from **suspending its parent**.

1. The loader opens the source and reads the EXE header and segment table. It checks file extents, target, primary image, entry, permanent stack, disjoint zones and segment geometry. A segment linked for a particular zone must fit at that address. A malformed header or table can be rejected before allocating a child.
2. The nucleus reserves a process slot and seven primary pages, copies the CWD and prepares the working image. It builds low entry stubs, puts the startup block and bounded argument tail at `0080h`, copies the primary image to `0100h` and clears its declared BSS, the zero-initialized storage whose bytes the EXE omits. Other newly allocated bytes have undefined contents.
3. Named segments receive process-owned extended-memory pages. The loader copies their payloads, zeros declared BSS and pins descriptors for executable segments. ROMFS can supply physical-page copies directly. An external FILE source supplies data in bounded transfers. Loader, source and provider work finishes before the parent is suspended.
4. The nucleus saves the shell continuation, publishes the child's identity, map and zone-home state, and enters at the admitted entry point with the permanent stack and interrupts enabled. The child gets fresh standard console bindings where available. Its parent's open file handles and stream cursors stay with the shell. SDK startup interprets the tail and calls the application's main routine.
5. On exit the nucleus records status, releases local file and device handles and related event state, retires activations and views before objects, releases RT routing and pages, and invalidates stale mapping identity. The saved shell continuation can now resume with the child's status.

The nucleus has seven ordinary process slots. A separate depth limit admits up to four user processes in a synchronous execution chain. Only its leaf is the running foreground program. If preparation fails after reserving a slot, teardown reclaims the incomplete child's resources. Releasing a partially filled destination is sufficient to reclaim its pages. Teardown cannot retract bytes already transferred by a provider. Similarly, normal child exit restores the parent's execution state but cannot undo the child's writes to a file or guarantee that every device acknowledged release.

### What a suspended process retains

A synchronous EXEC is more closely related to a call with an independently owned address space than to the creation of a competing task. Suppose the shell opens a directory and launches a viewer. The directory cursor and the shell's pages remain the shell's resources even though the viewer becomes the running process. The viewer's standard streams and newly opened file belong to the viewer. A service call made by the viewer must therefore resolve its handles against the viewer, not against the shell whose continuation is waiting.

```text
 A running ── EXEC ──► prepare B; A still current
     ▲                         │
     │                         ├── failure: reclaim B, return error to A
     │                         │
     │                         └── success: enter B, suspend A
     │                                            │
     └──────── resume A ◄──── reclaim B ◄────── B exits
```

The preparation failure path in this illustration does not run the child. Once the child has been entered, its exit path is instead responsible for reclaiming its resources before the parent is resumed. In both cases the shell can continue, but the observable effects need not be identical: a child that actually ran may already have changed a file or written to a device.

The saved continuation is also a mapping commitment. If the shell had a DATA view open when it launched the viewer, merely selecting the shell's default page list would not reconstruct its execution state. Returning to its continuation requires the mapping associated with that continuation. Process identity, the allocated backing, the currently visible mapping and the saved return state are related but distinct pieces of information.

There is no general scheduling decision to make after an ordinary child exits. The caller that issued EXEC is the continuation to restore. This keeps foreground execution predictable while still giving the system a reason to track multiple process records and to distinguish the owner of every object from the identity of the currently executing program.

## 6. Crossing into the nucleus

SDCC's C calling convention governs a call between linked functions. The native ABI governs a call from any compatible program into a separately built nucleus. An SDK wrapper can change its C implementation while continuing to marshal the same native selector and argument record. The distinction also lets an assembly program call the system directly.

Consider a FILE call whose output buffer lies in an open DATA view. The wrapper puts its argument record in permanent low memory. It loads A with the CALL selector, HL with the record address and executes `RST 30h`. The CPU has already pushed the return PC on the process stack when the low stub transfers to the common gate.

The gate saves the caller SP without another push on that stack, switches to its common stack, saves the preserved registers and captures the actual working map. It can then select the system context and lend system entry zero to the process's low page. The dispatcher sees the argument record at its original low address. The rest of the caller's map is represented by the saved page list. A pointer into the DATA view must be resolved against that list. Looking it up in the child's home image would put the bytes in the wrong object.

The dispatcher checks the request and calls the service with the caller's saved interrupt state. On ordinary return the gate masks IRQs around restoration, restores registers and the exact map, then restores the process stack. A safe return boundary also provides an opportunity to deliver a pending event. The application ultimately resumes with its previous interrupt-enable state and its view still open. BC, DE, IX and IY survive an ordinary returning call. AF and HL carry results. A structural error sets carry and supplies native errno in A. A completed CALL clears carry and can still return a negative signed provider result. A write that reached the provider can have effects before that result arrives.

## 7. Objects, views and CODE activations

An 8 KiB asset is easy to address when there is a spare logical page. Ten such assets cannot all be permanently visible alongside program code and stack. KonaOS separates **ownership of bytes** from **the address used to reach them now**. An XMEM object owns a process-accounted list of physical pages. The application holds an opaque handle. Allocation rounds capacity to pages and supplies no initial contents guarantee. A logical zone reserves addresses in which some of those pages can be displayed.

An EXE may declare up to four disjoint zones in logical pages 1–6. Each has a DATA or CODE use and ordinary primary backing. The address exists even before the first view. Preparing a DATA descriptor records the object range and destination zone. OPEN changes visibility through the `RST 28h` mapping gate. That separation lets a loader do allocation and range checking ahead of a time-sensitive operation.

```text
 Example: a two-page DATA zone at 8000h–BFFFh
 Operation                         8000h–9FFFh    A000h–BFFFh    saved predecessor
 home                              primary 4      primary 5      —
 prepare views A, B and C          primary 4      primary 5      —
 OPEN A                            A[0]           A[1]           home
 OPEN B                            B[0]           B[1]           A over home
 REPLACE top with C                C[0]           C[1]           A over home
 CLOSE C                           A[0]           A[1]           home
 CLOSE A                           primary 4      primary 5      —
```

REPLACE changes the top without adding a nesting level. A refused replacement preserves the preceding top. A numerical pointer such as `8100h` survives these operations as a number, but names a different byte at each change of backing. A consumer must finish using a pointer before the producer closes or replaces its view. A closed prepared descriptor can be reused while its object remains available. For an offset inside a page, preparation returns a logical address with that same within-page offset and a usable span clipped to the request, zone and object. A streaming reader advances by that span and can prepare the next range without requiring all of the object to fit at once.

Executable segments add a control-flow problem. Suppose a routine in segment A calls a routine in B linked for the same CODE zone. Selecting B inside A and then fetching the next instruction from A would execute B's bytes at the old address. Instead, a permanent SDK veneer enters the prepared CODE descriptor while its own instructions and stack remain visible. ENTER selects B and returns an **activation cookie** identifying this invocation. On the way back, permanent code uses LEAVE with that cookie to restore A before returning into it. Nested calls therefore have distinct cookies even if they refer to the same pinned segment descriptor.

```text
 CODE zone       home → ENTER A → ENTER B → LEAVE B → LEAVE A → home
 next caller             permanent veneer   restore A before resuming A
```

The entry point, process stack, low syscall data, veneers, event handlers and their required code and data stay permanent. Syscalls and IRQs preserve the exact interrupted mapping. An event handler cannot enter CODE or close an interrupted DATA view. Its own scoped DATA views can be unwound on event return. A runtime object with an open referring view refuses free. Freeing an eligible runtime object invalidates its prepared descriptors. Loader segments remain owned until process exit. Handles and cookies have wrapping identities, so a saved stale value cannot be treated as permanently unique.

## 8. Synchronous IPC and the service model

A program that binds a keyboard or a file gets a process-local handle and a protocol type. The path names a **publication**. Its provider has an **endpoint** that understands the protocol and an object identity identifying the instance. The handle lets the nucleus recover those identities, check ownership and route the call. Two programs can use the same integer handle for different objects. Build-time wiring gives drivers resolved endpoint numbers for their dependencies, so a storage provider can call its IOC transport without rediscovering it by path on every read.

Synchronous IPC lets the nucleus lend a bounded buffer and know when to take it back. It also puts one place in charge of map transitions and endpoint reentrancy. Both properties matter even when callers trust each other. A Z80 pointer meaningful inside one map is a poor interface to code running in another.

```text
 application     fill request + buffer direction/range, CALL handle
 nucleus         validate handle, capture current caller pages, create call frame
 driver domain   dispatch endpoint with frame and temporary descriptor identity
 fixed callback  resolve descriptor offset → physical page(s) → copy bytes
 driver          set protocol result, finish any borrow, return
 nucleus         retire call-depth resources, restore map/stack, return reply
 application     inspect structural result, service status and transferred count
```

The 32-byte request/reply frame carries an operation, inline arguments and small results. A descriptor captures a larger caller span for that invocation, up to 4096 bytes. The copy callback checks identity, direction, offset and driver-side extent, splitting physical copies at page boundaries. A driver may use its assigned bulk storage to retain data between operations. For a suitable low caller buffer it can temporarily borrow page zero, avoiding a copy. Conversely, mapping a driver's low bulk region lends that mapping for a limited span. Such access must end before a conflicting remap. Returning from dispatch expires access owned by that depth. Saving the pointer in a persistent driver variable does not extend the loan.

For example, let a viewer request 32 bytes into a DATA view at 9FF0h. The first sixteen destination bytes use the physical page currently at 8000h–9FFFh. The next sixteen start at offset zero of the page currently at A000h. Under the driver map, 9FF0h can be driver storage. Capturing the caller's two entries before dispatch lets a fixed copy routine reach the right destinations even when those physical pages are far apart. The driver receives a descriptor and a length. It never has to reconstruct the viewer's address space.

A driver-to-driver call creates a nested frame and preserves the outer call's state. Dispatch allows at most four levels and refuses recursion into an active endpoint unless it declares reentrancy. A persistent driver with shared scratch must honor that declaration. A synchronous return tells the caller when the endpoint finished using its descriptor. The provider's signed result tells it whether the operation succeeded and, for a transfer, how much progress it made.

## 9. Names, objects and files

The root router recognizes a small, static set of providers. The root exposes the top-level namespace. Under `/system` the nucleus presents flat, immutable recovery entries. Under `/fs` the external filesystem provider manages files and directories. Under `/dev` driver publications expose typed objects. The nucleus normalizes separators and dot components and resolves relative paths against a process's current directory. A child receives a copy of that directory, so changing it in the child leaves the shell's location intact.

Bind resolves a path, obtains any provider-side object, and assigns a local handle. CALL uses that handle and its protocol. UNBIND releases the local claim and invokes provider cleanup where required. Standard output and input use handles 1 and 2 when established. Ordinary bindings begin at 3. A FILE object carries an open cursor. FS operations work on the namespace, for example looking up metadata, enumerating directories or changing names. Holding a file handle and enumerating its parent directory consume different state.

```text
 fread → SDK stream buffer → raw FILE read → syscall + handle lookup
       → IOC-FAT file/cursor → cache hit or IOC command and bulk transfer
       → descriptor copy to caller → stream supplies requested items
```

On a buffered read, the application first consumes locally available bytes. A refill issues a bounded request. IOC-FAT can satisfy it from a cached block or request data from the controller. The returned count determines how far the provider cursor advances. The SDK may have read ahead, so the stream's logical position tracks bytes consumed by the application. For a recovery file, routing reaches a nucleus FILE cursor over a validated ROMFS extent. Fixed copy windows make its physical ROM pages readable in chunks. The same stream interface works before writable storage is available.

Raw SDK calls issue one request. Buffered streams and explicit loops arrange larger transfers. Directory iteration retains its own cursor or cookie. Short counts, EOF and negative results have distinct meanings. A buffered write can succeed locally and fail later on flush. In particular, if a prefix reached storage before a failed push, retrying the retained dirty buffer can repeat that prefix. Local close can discard the slot even when release fails. Software that needs to report save failures must check the operation at which buffered bytes actually leave the process.

## 10. Interrupts, events and real-time NMI

A device can require attention while a child is running, while a zone is open or while the nucleus is servicing a request. KonaOS uses three execution paths with different entry conditions and budgets.

**A maskable IRQ services hardware.** In IM2 the device-supplied vector selects an entry through a table in common memory. The interrupt source is claimed by a driver so dispatch can find a handler and its domain. An unexpected interrupt or an unclaimed source contributes diagnostic state for the monitor. The transition path preserves the interrupted registers, including alternate state, stack and mapping. The executive uses the fixed ISR stack, maps the owning driver's domain and invokes its installed handler. Drivers can acknowledge hardware and post a notification. They cannot borrow foreground copy scratch during this interruption. Dispatch is non-nested. It restores displaced pages, registers and SP and ends the ordinary enabled path with adjacent EI/RETI. If the interrupted program was displaying object B, it returns to B even if its primary page for that address belongs to a different allocation.

**An event delivers work to a process.** The application subscribes on a handle and supplies a permanent handler through the SDK trampoline. A driver may post multiple occurrences while delivery is deferred. Pending/missed state coalesces occurrences and counters can saturate. At an eligible foreground boundary, the nucleus retains an event frame on the permanent process stack and enters the trampoline. The SDK preserves its designated low marshaling state while the handler runs. EVENT_RETURN unwinds handler-scoped views and resumes the interrupted computation or delivers pending work. The frame itself occupies 22 bytes before handler stack growth. Callback closure and serialized library scratch still need attention. Event delivery supplies neither an independent thread nor an exact sample clock.

**An NMI meets a real-time device deadline.** The IOC clock can interrupt even inside DI, including between the mirror store and the DAT OUT. Hardware pushes the interrupted PC on the current stack and enters at `0066h`. The low stub forwards into common memory. The registered owner needs common-resident instructions and state, a bounded stack footprint, register preservation and RETN. Changing DAT entries here could invalidate a foreground map transition half-way through. Registering an address in the RT region cannot prove the handler obeys those rules.

For PCM audio the foreground reads compressed data, decodes it and publishes only completed sample pages in common SRAM. The installed NMI routine saves AF, outputs one sample to the DAC and advances its pointer. At the producer boundary it can replay the finished page. It restores AF and returns directly. File reads, decoding and page allocation would all make the sample interval depend on foreground latency. Buffer capacity gives the producer time to refill, but the actual margin depends on clock rate and refill cost. Releasing the RT vector and stopping the clock are separate responsibilities.

### One interruption, two address spaces

Consider a foreground service operation that has entered the nucleus and is using a system window to access an application buffer. At that instant an enabled maskable interrupt arrives from a device whose handler is in the driver domain. The window contents at the interruption are not necessarily the nucleus's normal cold-set contents, nor are they necessarily those of the driver that owns the IRQ.

```text
 interrupted foreground operation
   system map = S, SP = foreground continuation
                  │ IRQ
                  ▼
 common transition: retain interrupted state
                  │
                  ▼
 ISR stack + owning driver domain
   acknowledge device; optionally post event
                  │
                  ▼
 restore S and interrupted SP/registers
                  │ RETI
                  ▼
 foreground operation continues
```

The handler cannot treat the windows that it displaced as scratch that belongs to it. Nor can it assume that it interrupted an application directly. The exact system context is part of the interrupted operation. Restoring that context lets the foreground code finish its copy, return through its own gate and eventually restore the application's working map.

If the interrupt posted an event, the event and the IRQ have different continuations. Hardware service is complete when the IRQ path returns. Application work can be delivered only at an appropriate foreground boundary and consumes space on the application's permanent stack, not the ISR stack. Multiple notifications can accumulate before then. The application should interpret the delivered count as pending work rather than as a series of precisely timed calls.

The real-time route solves a different problem. An audio sample may be due even while the foreground is updating a DAT entry or while maskable interrupts are disabled. It cannot wait for the event mechanism. Its NMI handler must be able to run without selecting either another driver domain or another application's pages. The fixed/common residency constraints thus become stricter as the timing requirement becomes more immediate.

| Execution path | Work appropriate to the path | Work to keep out of the path |
|---|---|---|
| Driver IRQ | Device acknowledgment, short resident hardware service, posting notifications | Foreground copy scratch and general application work |
| Application event | Bounded foreground callback work with permanent closure | Assumptions of independent execution or exact sample timing |
| RT NMI | Common-resident, bounded device output | Mapping changes, file loading, allocation and unbounded decoding |

The boundaries matter when choosing where to place a playback routine, an event callback or a driver helper. See [memory](memory.md) for the residency rules, [ABI](abi.md) for entry and return conventions and [audio](snd-sdk.md) for the producer/consumer example.

## 11. Resident drivers and hardware ownership

A driver MOD contains preplaced segments, endpoints, dependencies and publications. The loader allocates persistent domain backing, copies initialized bytes, clears declared BSS and installs endpoint/publication records. A boot entry can use the low boot mapping. Hot initialization receives callbacks and resolved dependencies. A driver that keeps dependency information copies it out of the reused bootstrap array. Normal operation retains hot code and device state for the life of the system. Releasing an application handle gives the driver an opportunity to restore hardware policy. It does not unload the module.

| Service | What happens behind the interface |
|---|---|
| SIO | Provides serial I/O and exclusive direct-port ownership. Polled early serial supplies diagnostics before the full console exists. An application that owns the serial device can run a timing-sensitive port loop. |
| IOC | Owns the controller link, its command/reply lane and bulk data lane. The driver waits for command readiness. A matching READY admits a bounded transfer for an eligible request. Completion is checked against the expected operation, including DONE where required. Recovery clears stale transfer state before a new command uses the link. |
| HID and JOY | HID interprets IOC keyboard and mouse reports for typed input clients. JOY samples controller ports and publishes separate controller objects. The console can consume keyboard input while a graphical application can use the device interfaces directly. |
| V9958 and CONSOLE | VIDEO owns display setup and exposes the negotiated graphics backend. CONSOLE combines video, keyboard and serial services according to the build, with a serial configuration also available. It translates byte or semantic rendering requests into terminal behavior. Release of exclusive VIDEO lets display/console restoration run. |
| TIMER | A CTC-backed service exposes counters, rates and event subscriptions. Several elapsed ticks can accumulate before foreground code receives an event. |
| SOUND | Afternoon Blend provides PSG and DAC output. SOUND reports capabilities and direct information, accepts batches and handles release/reset. The application chooses an appropriate output path under exclusive ownership. |
| IOC-FAT | Uses IOC transport for external storage, retains provider-side FILE/DIR state and caches blocks and paths. It supplies the operations exposed by the namespace at `/fs`. |

Exclusive VIDEO, SOUND or SERIAL binding lets a client obtain the information required to issue port operations itself. Doing each pixel, PSG write or serial byte as a separate service crossing would spend time changing maps and stacks at the point where latency matters most. The driver still decides who may acquire the device and how to restore shared use. Clients must finish queued work, respect reported capabilities and release ownership. Trusted native code can defeat this agreement.

## 12. Programming with the native SDK

A native application is an ordinary EXE. Its startup code establishes supported runtime state, interprets the argument tail and calls main. Returning from main follows the SDK exit path. The program rule selects startup, libraries and placement for SDCC. Use zero-initialized writable globals and initialize them at runtime. Constants, permanent state and declared segments have distinct placement requirements.

| Library | Work it does for an application |
|---|---|
| `libkos` | Marshals register ABI calls and provides process, object, memory, file, input, event and device operations. Segment helpers and generated veneers coordinate temporary visibility. |
| `klibc` | Supplies compact C facilities including strings, formatting and buffered byte streams. Its small fixed FILE pool matters even when the process has handles left. |
| `libgfx` | Acquires VIDEO, negotiates direct access and draws through V9958 ports. Applications own mode selection, presentation, upload lifetime and the layout of their VRAM resources. |
| `libsnd` | Acquires SOUND and renders manual PSG voices, ZTR tracker songs or pre-rendered ZVG commands. Foreground service supplies data, resident ticks advance playback, and the PCM path uses common-memory NMI output. |
| `libtui` and widgets | Maintain a logical surface of character/attribute cells, clip windows, decode input and flush changed cells to the console. Optional controls add interaction and layout above this surface. |
| `libkres` | Looks up named resources inside an ordinary file, supplies readers and stages data into memory objects. A container remains the owner of access needed by borrowed descriptors. |

A reader packages read, seek and size operations with a context. A loader can consume memory, a file stream or a KRES entry through this interface. Copying the reader copies access to its backing state, including any shared cursor. Keep the context alive until the last player or loader releases it. Close dependent consumers before releasing the handle, view, object or exclusive device they require.

Optional libraries are static archives. Selecting a library allows the linker to pull members needed by the program and their dependencies. A callback stored in a table may need explicit placement metadata so its code stays reachable during an event or a segment switch. Size alone is a poor guide: a small helper can require permanent placement because of who calls it. Check operation-specific errors, short counts and flush or submission results while the caller still has the state needed to respond.

## 13. Graphics, music and resource pipelines

```text
 Artwork → KIMG tools → file / KRES / XMEM → libgfx → V9958 VRAM
```

The host converts artwork to a mode-specific pixel representation and optional palette. KIMG records mode, geometry and payload length so the consumer can plan the upload. YJK encodes luminance with chroma shared across a pixel group. YAE also permits palette-selected pixels. Encoding these choices on the host allows the target to stream display-ready bytes. Drawing operations that assume individually indexed pixels must respect the selected mode.

The viewer acquires VIDEO, sets the mode, chooses a destination screen page and reads bounded chunks. For XMEM it opens the appropriate view only while using each mapped chunk. VRAM has its own address and command state. The upload owns that state until it ends. Glyph atlases, sprite tables and screen pages must occupy compatible regions. To present a completed back page the application submits pending batches, waits for the relevant hardware completion and selects the display page, synchronizing with vertical blank where required. Submitting, completing and displaying are three different operations.

```text
 CSM score → parser and semantic analysis → musical timeline → voice allocation
           → SN76489 backend → ZTR file → libsnd playback → Afternoon Blend
```

A CSM author writes roles, patterns and sections in musical time. Instruments describe how notes sound. Orchestras, layers, scenes and forms specify how material combines over the piece. Targets and routes connect these musical roles to realizations the backend can play. The compiler resolves timing and simultaneous demands, assigns finite hardware voices and lowers the result to ZTR orders, instruments and sparse channel patterns. A score can express intent before choosing a hardware realization. Allocation and backend diagnostics expose where that realization runs out of voices or cannot express the request.

ZTR is the handoff between composition and playback. The native player needs no CSM parser or allocator. Foreground code loads resident tables and prefetches order data. Resident tick code interprets events, effects and instrument macros, updates PSG tone/noise and attenuation, and emits changes. ZVG moves more work to the host: its player consumes prepared register commands and waits from a refillable ring. Keep only one ZTR or ZVG stream tick-active. Streaming cuts primary-memory demand but introduces a producer deadline. A KRES entry can supply either pipeline through a reader while the container stays open. It adds names and packaging to a file without adding a new filesystem provider.

## 14. From source to a bootable system

```text
 application sources + static libraries → SDCC objects → placement + veneers → link → EXE
 driver sources + manifests + system selection → dependencies + placement → linked MODs
 configured programs + modules + resources + drivers.man → ROMFS
 reset + fixed/cold/common nucleus images + ROMFS → placement checks → bootable ROM
 SDK headers + archives + host tools + build rules → standalone development kit
```

The assembler and compiler produce relocatable objects. Archive selection determines which library members participate. For applications the host examines references, assigns permanent and segmented code and data, and generates veneers for crossings. Link results determine entry, stack, zone geometry, payload and zero-fill sizes. Packing turns these into an EXE that the target loader can check and copy without solving placement again. Indirect callbacks matter because ordinary direct-call analysis can miss a dependency that must remain permanent.

For the system, configuration selects the console and other drivers, dependencies and boot program. Module planning assigns logical bases, endpoint numbers, dependency bindings and storage tiers. ROMFS packing includes the manifest and payloads in the selected order. Final packing places reset, linked nucleus regions and the recovery store into the 512 KiB ROM. Residency checks enforce rules such as fixed code remaining reachable during remaps, cold data references staying within their valid lifetime, and common code fitting below reserved interrupt state. A successful link alone cannot establish those properties.

Standalone SDK packaging gathers matching headers, libraries, tools and rules so another project can reproduce the application build against the same interfaces. The packager traverses files in a stable order and normalizes archive metadata, including timestamps and ownership, so host directory order and account names do not change the release archive. Debugging uses the ROM, executable and matching map. Record the selected DAT context and physical page with a logical breakpoint, since several routines can execute at one address. A simulator can exercise mapping and failure paths. MAME with the matching machine and debugging plugin can run complete programs and inspect device traffic. Physical interrupt timing, wiring, controller behavior and analog sound require observations on the board.

### Why the host and target share a placement contract

The output of a native build is not merely a sequence of Z80 instructions. It is a description of instructions that expect to find particular other instructions and data at particular logical addresses. For permanent code the expectation is straightforward. For CODE segments, cold nucleus sets and resident driver domains the expectation is conditional: the appropriate backing must be selected before those instructions can execute.

A general-purpose linker can tell whether a symbol has an address. It cannot, by itself, establish that the bytes at that address will still be the intended bytes after a mapping change. KonaOS's placement machinery and residency checks express this additional property. A veneer, for example, has to remain available while it replaces the very region containing the caller. A callback reachable from an interruption must retain its entire required closure, not just its first instruction. These are properties of the execution model, so build failures that identify such violations are architectural diagnostics rather than merely size-limit errors.

The packers then record the results in forms the target can consume. A loader should be able to validate that a proposed image fits the declared model, allocate its backing and install it. It should not have to repeat the host's dependency resolution and linking work. This is why the binary formats are worth reading as part of the system architecture: they are the handoff between a relatively capable host and a resource-constrained runtime.

For the practical commands and tools, start with [development](development.md). The [EXE](exe-format.md), [MOD](module-format.md) and [ROMFS](romfs-format.md) references describe the resulting artifacts from the perspective of their producers and consumers.

## 15. Personality takeover

An execution personality supplies the CPU environment, memory layout, entry conventions and hardware assumptions of another kind of program. The implemented transition is a whole-machine handoff. The foreground program first builds its destination image in owned XMEM pages, including anything the destination needs for stack, entry and interrupts. It submits eight object-page records and an entry address to `SYS_PERSONALITY`.

While native services still work, the nucleus checks the request, resolves every record to owned SRAM and copies the page list into stable storage. Invalid admission can return to the caller. After admission the nucleus masks IRQs, redirects RT to idle, attempts IOC RT release and sound shutdown, stops the CTC channels and enters the fixed switch. The switch installs the destination map and transfers control. Its transition stack writes impose a constraint on the bytes immediately below the entry address.

At that point there is no retained native continuation. Process records, open objects and driver state have been abandoned. Device shutdown attempts need not have been acknowledged. The destination assumes responsibility for its vectors, stack and hardware. A returning CP/M compatibility environment with a filesystem bridge would require additional machinery; it is a proposal in the personality reference. Ordinary synchronous EXE execution is the implemented way to regain a native parent.

## 16. Recovery, diagnostics and limits

Start diagnosis by asking which services could already have run. A failure before common SRAM and the stack are ready cannot use a C diagnostic routine. Early polled serial has bounded waits and can drop characters. ROMFS rejection occurs before normal drivers and the shell. Required module initialization can fail after allocations or publications have become visible. Boot stops there because later services could otherwise run with missing dependencies.

After the launcher becomes available, the recovery monitor is an ordinary native program. It accepts console commands, can poll a serial command lane, inspect supported memory and I/O ranges, and exercise synchronous execution. Its diagnostic calls still pass through nucleus admission. A functioning monitor distinguishes failures in an application or external storage from failures that prevent any native program from running.

Resource limits are independent. A free physical page does not imply a free process slot, handle, descriptor, activation, FILE slot or device lease. The packed common code/data ceiling is 3072 bytes. Driver hot storage, boot/bulk storage, transition stacks and the RT region have separate budgets. A successful image reports one particular linked occupancy. A reserved stack size alone cannot establish a worst-case call chain or an NMI timing bound. The allocatable pid zero also collides with the free marker in event subscription rows, so its subscriptions can fail to deliver.

When extending the system, trace the whole failure path as well as the successful one. EXE preparation can reclaim a partial child. Driver initialization can leave prior hardware effects. File writes and graphics uploads can expose a prefix before an error. Local handle release can succeed without confirmed hardware restoration. Each new crossing must preserve instruction, data and stack reachability, each temporary descriptor must have an identifiable owner and expiry, and every asynchronous path must fit its placement and timing budget.

## 17. Glossary and reading map

| Term | Meaning |
|---|---|
| DAT context / working image | A hardware set of eight translation entries / the page list used to populate the working context. |
| Common / fixed / cold | Common is visible in both contexts. Fixed nucleus pages stay visible in system context. Cold sets share a system execution window in turn. |
| Driver domain | Persistently allocated backing mapped into the system context for driver execution. |
| Primary page / zone | Ordinary process backing / a declared logical range where alternate backing may appear. |
| Object / view / activation | An owned list of physical pages / a prepared mapping onto a zone / one entered CODE invocation with a restoration cookie. |
| Publication / endpoint / protocol | A provider's named offering / its dispatch destination / the operations and results understood there. |
| Handle / IPC descriptor | A process-local binding / a bounded, direction-checked buffer reference valid for a synchronous call. |
| IRQ / event / RT owner | A maskable hardware interruption / deferred process notification / the owner of the common real-time route. |
| Reader | A borrowed context and operations through which a consumer reads or seeks in a data source. |

| To go further | Detailed reading |
|---|---|
| Reproduce a mapping or a reset transition | [Memory and residency](memory.md), [boot and launch](boot.md) |
| Build a native image or make an assembly call | [EXE geometry](exe-format.md), [native register ABI](abi.md), [application SDK](sdk.md) |
| Implement a provider or handle an interrupt | [Devices and IPC](devices.md), [driver development](driver-development.md), [MOD records](module-format.md), [event and RT ABI](abi.md) |
| Resolve a path or implement file access | [Namespace and handles](vfs.md), [filesystem behavior](filesystem.md), [ROMFS records](romfs-format.md) |
| Draw, play sound or build a terminal application | [Graphics](gfx-sdk.md), [sound](snd-sdk.md), [text UI](tui-sdk.md), [worked tutorials](tutorials.md) |
| Prepare graphics, scores or named resources | [KIMG conversion quality](kimg-quality.md), [CSM language](csm-language.md), [ZTR format](ZTR-Format.md), [KRES programming](kres-sdk.md), [KRES storage format](kres-format.md) |
| Build or debug the system, inspect a failure or take over the machine | [Development](development.md), [monitor](monitor.md), [personalities](personalities.md) |
| Understand the tracker application's screen and controls | [SNTracker UI](sntrack-ui.md) |
