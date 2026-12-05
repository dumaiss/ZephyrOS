# Devices, IPC and hardware ownership

## Resident providers

This explains persistent driver responsibilities, synchronous IPC and device ownership. [Driver callbacks](../drivers/include/driver.h), [protocol operations](../abi/kos/protocol.h) and specialized ABI headers own exact declarations/records. [MOD](module-format.md) owns image bytes/lifecycle; [driver manifests](../drivers/manifests.md) own selected publications/dependencies.

A device service is a persistent part of the system, but it does not have to occupy the logical address space of every program that uses it. The nucleus keeps the routing and ownership information needed to find the service; the driver keeps the state needed to operate the hardware. When a program calls a device, the system establishes the driver's execution environment for the duration of the request.

This architecture is particularly useful on a machine whose peripherals have stateful interfaces. A video controller has a current mode and register state; a storage controller has outstanding command and file contexts; a keyboard has queued input. It would be wasteful for each application to discover, initialize and maintain all of those devices. Equally, making every pixel or byte of direct output a nucleus operation would consume CPU time and resident memory. KonaOS therefore combines a small routing and ownership mechanism with coarse-grained service operations and negotiated direct access where appropriate.

The separation into a nucleus and resident driver domain is an execution boundary, not a security boundary. All native code is trusted. A driver can rely on the nucleus to resolve a caller's buffers and restore its mapping, while the application can rely on the driver to implement the protocol without knowing the physical pages or ports used internally.

## Calling into the domain

The nucleus routes typed process handles to endpoints/object ids. Driver code executes with native physical domain pages mapped at system entries 3–6, with fixed/common callbacks still available. Descriptor copies resolve the captured current caller map. Exclusive device handles authorize direct SDK port paths; they do not assign a fixed physical bank.

### From a publication to a running endpoint

A protocol is the vocabulary of operations understood by a class of objects. A publication gives an object a name in the namespace. An endpoint is the actual dispatch destination that implements the protocol; an object identity distinguishes the particular instance to which the request applies. For example, the controller driver can publish two gamepad objects without needing two copies of its dispatch code. Similarly, two open files have different instance state even though the same provider implements their READ operation.

The application binds a publication and receives a process-owned handle. Subsequent requests use that handle, which lets the nucleus identify the endpoint, instance and protocol without repeating path lookup. Drivers also receive resolved dependencies from system composition; a driver need not bind the public path of another driver afresh on every invocation.

```text
 process             nucleus                 resident driver
   | BIND path -------->| resolve publication --> acquire if needed
   |<--- handle + type  |
   | CALL handle ------>| resolve endpoint and instance
   |                    | capture caller buffer, save mapping
   |                    | install domain ------------> dispatch
   |                    |                             | call dependency
   |                    |                             | copy/borrow buffer
   |                    |<---------------------------- return result
   |<--- restored context, reply and status
   | UNBIND ----------->| release notification -----> restore device policy
```

The outermost invocation uses the fixed driver stack. Entries 3–6 of the system map expose the hot driver domain, temporarily displacing cold nucleus code and ordinary copy windows. Nested driver calls can retain the appropriate driver environment. This shared domain permits a filesystem driver and its transport dependency to work together without treating their persistent state as application memory.

A nested invocation is still a distinct IPC operation with its own frame and lifetime. The kernel must be able to distinguish the returning inner call's temporary resources from those belonging to the outer invocation. A driver with a single scratch buffer cannot safely call back into its own endpoint simply because its instructions remain mapped; the endpoint's reentrancy declaration and depth limit establish which call patterns are supported.

## Published devices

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

## Descriptors, copies and borrowing

The [IPC ABI](../abi/kos/ipc.h) owns the 32-byte frame, directions and signed result channels. A descriptor captures a bounded caller buffer for one synchronous invocation; callbacks validate live id/direction/offset/driver-side extent before copying. Nucleus staging capacity is an additional caller obligation.

Borrow lends an eligible caller page-zero span without copying, writes required length output only on success, and expires when its owning dispatch returns. Explicit release ends it earlier before conflicting remaps/lifetimes; dispatch cleanup invalidates the returning depth automatically. Bulk callbacks access the calling endpoint's assigned extent. Bulk-map temporarily lends driver page zero; no descriptor/raw pointer persists beyond its span.

Nonreentrant active endpoints refuse recursion unless declared reentrant. Nested calls have a four-level limit. IRQ callbacks and event posting have separate restrictions; foreground open spans prohibit operations whose remaps would invalidate them.

### Why the descriptor is not a pointer

A caller may have an extended-memory view open when it requests a transfer. Consider a caller passing a 32-byte destination at `9FF0h`. Sixteen bytes lie at the end of one logical page, and sixteen at the beginning of the next. Neither page need be the corresponding primary page of the process, and the two physical pages need not be contiguous. After the driver domain is selected, the numeric address `9FF0h` may name driver data.

The nucleus resolves this problem before the crossing. It captures the actual caller map and a bounded span in a descriptor. A driver receives a descriptor identity rather than an unrestricted pointer. When it wants to return bytes, the fixed callback checks that the descriptor is live, permits output, and covers the requested range. It resolves the first sixteen bytes against one physical entry and the rest against the next. The copy code performs the transfer without requiring the application map to be active and restores the driver windows before returning to it.

Descriptor direction is defined from the perspective of the caller. A write to a device supplies IN data; a read from a device supplies OUT storage. A nested service can forward an admitted descriptor without turning the caller's buffer into driver-owned state. The synchronous lifetime is what makes this feasible: a descriptor cannot remain usable after its owning request has returned.

### Choosing between copy, bulk storage and borrowing

Drivers have three related but different ways to move larger data:

* A descriptor copy moves bytes between a captured caller span and driver-accessible storage. It is the general path for noncontiguous physical pages and mapped application zones.
* Persistent driver bulk storage lets a provider retain data, such as cached filesystem blocks, between requests. A bulk copy can deliver bytes from that storage without first staging them in a second hot buffer.
* A borrow makes a suitable caller page-zero buffer temporarily accessible through system entry zero. A receiving service can write directly into the loan instead of receiving into a scratch buffer and copying afterward.

Borrowing changes the mapping, not ownership. The caller still owns the physical page; the driver holds only a temporary right to access a bounded span during dispatch. Mapping a driver's lower bulk extent uses a related mechanism in the other direction: the driver exposes its own page zero for a limited operation. These uses compete for the same logical window, so a live borrow or bulk-map span must be ended before an operation that would replace it. The dispatch cleanup invalidates temporary access at the appropriate return depth.

The performance benefit of lending depends on the location and geometry of the original buffer. It is not a general DMA mechanism and cannot make an arbitrary application pointer valid in the driver map. The copy path is necessary even on a system where the common case can avoid it.

## Device operations

In these tables, descriptor directions refer to the caller. IN supplies bytes to a service and OUT receives them. Small inline results travel in the reply frame.

### Serial console and direct serial

SIO bounds its waits. A timeout after a prefix can produce a short count. INFO supplies the data and control ports individually. While a direct holder owns the channel, even rescue-console polling must leave the ports alone. Releasing a direct hold reapplies channel setup and drains the receive FIFO.

| op | number | frame | result |
|---|---|---|---|
| `KSIO_OP_PUTC` | 0 | `arg0` = byte | 0 or `-KOS_ETIMEDOUT` |
| `KSIO_OP_WRITE` | 1 | desc in, offset, length | bytes written |
| `KSIO_OP_POLL` | 2 | — | 1 when a byte is pending, else 0 |
| `KSIO_OP_GETC` | 3 | — | byte 0-255, or `-KOS_EAGAIN` |
| `KSIO_OP_READ` | 4 | desc out, offset, length | bytes drained |
| `KSIO_OP_INFO` | 5 | — | 0; `payload[0]` the flags (`KSIO_CAP_DIRECT_IO`), `[1]` the data port, `[2]` the control port, `[3..6]` the baud rate little-endian |

### IOC command and bulk lanes

A command reply can admit one bulk phase only when the request class supports it and the READY record supplies a valid direction, transfer id and length (1–512 bytes). An ordinary reply of the same size leaves the lane idle. The driver refuses competing operations until the admitted phase finishes. A bulk write needs a successful DONE with the matching transfer id. On malformed replies, mismatched completion or timeout, the driver releases the lane and clears admission. Link recovery precedes the next command. A successful transport exchange can still carry a controller refusal.

| op | number | frame | result |
|---|---|---|---|
| `KIOC_OP_COMMAND` | 0 | `arg0` request type, `arg1` DATA length (0-24), `payload` DATA | 0; reply: `arg0` type, `arg1` DATA length, `payload[0..1]` reply-frame address, `payload[2]` STATUS |
| `KIOC_OP_REPLY` | 1 | desc out, offset, length | bytes copied from the stored reply |
| `KIOC_OP_BULK_READ` | 2 | `arg1` length (1-512); desc out, or `payload[0..1]` a hot-tier buffer of the caller's | the length |
| `KIOC_OP_BULK_WRITE` | 3 | `arg1` length (1-512); desc in, or `payload[0..1]` a hot-tier buffer of the caller's | the length |
| `KIOC_OP_STATUS` | 4 | — | the semantic status word (`KIOC_STATUS_*`) |
| `KIOC_OP_READY` | 5 | — | 1 when the link is up and no recovery is pending |
| `KIOC_OP_COMMAND_READ` | 6 | as `KIOC_OP_COMMAND` with DATA 0-20, `payload[20..21]` the capacity, `payload[22..23]` the buffer: a hot-tier buffer of the caller's, or inside the live lend (`borrowed`) | the bulk length, 0 when the reply admitted no bulk phase; the READY is refused (`-KOS_EINVAL`, the link recovers before the next command) unless it admits at most the capacity into that buffer and echoes the request's DATA 2-5 (the FS2 offset) at its DATA 4-7, all checked before the first payload byte is stored |
| `KIOC_OP_RT_CLOCK` | 7 | `arg1` rate in Hz, 0 stops | 0; `-KOS_EINVAL` without the `/dev/rtclock` hold or for a rate the controller refuses, `-KOS_ENOTSUP` for firmware without the RT clock |

#### The IOC as a transport

The IOC driver exists below the filesystem and input protocols. It carries commands, replies and bulk bytes across the CPU-to-controller link; it does not understand directory names, a file's logical cursor or a keyboard's text semantics. Those belong to the services that use the transport. The two synchronous SIO lanes make a distinction between the small command exchange and the larger byte transfer it may authorize. Command framing, sequencing and CRC checks establish that the reply belongs to the exchange that was initiated. They do not establish that an arbitrary service command succeeded.

Preserving synchronization is part of the normal operation. Resetting a channel or unnecessarily re-entering receive synchronization during an otherwise valid transaction can lose its established character boundary. A transport fault is different: the driver abandons the outstanding admission and recovers the link before starting a fresh exchange. The application does not need to reconstruct SIO state itself.

#### READY/DONE is an admission protocol

A bulk transaction has a lifetime that extends beyond the first command reply. It begins only when the request class permits it and the validated READY fields admit a specific direction, length and transfer identity. A reply merely resembling a READY in size is not enough. Otherwise an ordinary eight-byte semantic reply could leave the transport expecting a data phase that the controller never intended.

```text
 IDLE
   |
   | command / matching validated reply
   +---- ordinary reply ------------------------------> IDLE
   |
   +---- admitted READY (id, direction, length)
               |
               +---- read: receive admitted data ----> IDLE
               |
               +---- write: send admitted data
                            |
                       wait for matching DONE
                            |
                       confirmed success -------------> IDLE

 any malformed frame, mismatch or timeout
      --> release lane, clear admission --> RECOVERY --> fresh command
```

The receiving buffer must be admitted before the first bulk byte is stored. COMMAND_READ is useful to a client that can supply an eligible hot buffer or borrowed span, because the command and bounded data reception can then be one operation from that client's perspective. Capacity, direction and the echoed offset identify the data expected by the consumer; accepting bytes for a different file position would corrupt an apparently successful read.

Sending all the bytes of a write is not the same as having the controller accept them. A matching successful DONE is required. This distinction propagates upward to IOC-FAT's write result and cache policy. When a transfer fails, a stale READY or mismatched DONE must not be reused by the next call. Recovery restores transport state; it does not roll back a provider operation or prove that bytes already received had no effect.

The command and bulk loops also coexist with asynchronous hardware activity. Some port sequences must be protected from maskable IRQ interference, but NMI is not disabled by DI. The real-time clock and transport therefore have an explicit coexistence requirement; timing-sensitive data movement must respect the real-time path rather than assume that disabling maskable interrupts makes every interval uninterrupted. See the [audio chapter](snd-sdk.md) for the foreground and NMI split.

### Keyboard

The keyboard ring buffers bytes, including control and VT100 sequences. The driver first serves available bytes. When the controller signals pending input, it requests only what it has room to retain because the controller dequeues the bytes it sends. An empty or failed fetch backs off so a dead link cannot monopolize console polling.

| op | number | frame | result |
|---|---|---|---|
| `KHID_OP_READ_TEXT` | 0 | desc out, offset, maximum | bytes transferred (0 when empty) |
| `KHID_OP_POLL` | 1 | — | 1 when a byte is buffered |
| `KHID_OP_GETC` | 2 | — | byte, or `-KOS_EAGAIN` |
| `KHID_OP_READY` | 3 | — | 1 when the IOC link is up |

#### Input buffering and polling policy

Input arrives independently of the process that eventually consumes it. The keyboard driver's ring decouples controller fetches from individual application reads, so an interactive client can poll or ask for a bounded string without requiring a new controller exchange for every byte. Because a controller fetch consumes input, the driver's available ring capacity constrains the request. Fetching more than the available space would lose bytes before a caller could read them.

A lack of input is ordinary, not exceptional. A busy polling application also needs bounded behavior when a controller is absent or the link is degraded. Backoff separates the absence of useful input from continuously repeating an expensive failed transaction. The console and direct input clients use the same typed service vocabulary rather than each interpreting the transport's signaling independently.

### Mouse

Motion is relative. Each successful report consumes accumulated controller motion and includes held buttons and press edges. The application or SDK tracks position, scaling and clipping. Keyboard buffering and mouse backoff have independent state.

| op | number | frame | result |
|---|---|---|---|
| `KMOUSE_OP_READ` | 0 | — | 0, the 9-byte report in the reply payload |

### V9958 terminal and direct graphics

Terminal clients can send bytes or validated semantic rendering records. Direct graphics clients acquire exclusive VIDEO, read backend information and select their own mode. Terminal, VRAM and sprite state can all have changed when the holder releases the display. The provider owns restoration.

| op | number | frame | result |
|---|---|---|---|
| `KVIDEO_OP_SEND` | 0 | `arg0` = native operation; desc in, offset, length for the streaming ones | 0 or negative |
| `KVIDEO_OP_WRITE` | 1 | desc in, offset, length: bytes for the terminal | bytes consumed |
| `KVIDEO_OP_PUTC` | 2 | `arg0` = byte | 0 |
| `KVIDEO_OP_RESET` | 3 | — | 0, or `-KOS_ENODEV` |
| `KVIDEO_OP_RENDER` | 4 | desc in: one validated console render stream | bytes consumed |
| `KVIDEO_OP_INFO` | 5 | — | 0 |
| `KVIDEO_OP_DIRECT_INFO` | 6 | —, only to the exclusive holder | 0, or `-KOS_EBUSY` |

#### A terminal implemented on graphics hardware

The terminal is not a hardware character generator exposed directly to applications. It uses the V9958 bitmap and command facilities to present a character-cell interface. Character bytes are interpreted as printable glyphs or controls, and the renderer turns cells into packed VRAM pixels. A six-pixel-wide glyph in the 512-column four-bit mode occupies three whole bytes per scanline. Font and expansion data can therefore generate the cell's packed bytes without reading neighbouring pixels back from VRAM. Runs of glyphs amortize video-address setup across several cells.

Scrolling is a particularly important example of hardware-aware policy. Instead of copying every visible row upward whenever a line is added, a circular bitmap can change the display origin. The renderer clears newly exposed rows and uses the VDP for the areas that must retain their position. Logical terminal coordinates and the physical scanline at which a cell resides are consequently distinct. Cursor and pointer placement must account for the origin; sprites allow those indicators to be moved without reconstructing all the pixels beneath them.

The semantic rendering protocol is designed for applications that already have a logical cell surface. Such a client can express changed text, inversion or scrolling rather than reconstructing the operation as a long series of escape sequences and characters. The driver validates the rendering description before consuming it and can synchronize the physical update at a transaction boundary. A client should still test capabilities before using these operations: an ANSI serial stream and a V9958 cell renderer have different execution costs and abilities.

Exclusive graphics changes who may configure the hardware. During a direct graphics session, normal terminal output must not reprogram the VDP behind the holder's back. Release is more than clearing a handle bit: the driver may have to reestablish the console's display mode, terminal, palette and sprite state. The application-facing rendering model and its own VRAM layout are described in [libgfx](gfx-sdk.md).

### Console composition

The configured console combines its output and input dependencies. The console can forward a descriptor down a nested call. INFO reports the grid and supported rendering capabilities. Test these capabilities before choosing a rendering path. A serial client can receive ANSI bytes even though it cannot execute a semantic cell-render stream.

| op | number | frame | result |
|---|---|---|---|
| `KCONSOLE_OP_WRITE` | 0 | desc in, offset, length | bytes written |
| `KCONSOLE_OP_READ` | 1 | desc out, offset, length | bytes pending, without waiting |
| `KCONSOLE_OP_GETC` | 2 | — | byte, or `-KOS_EAGAIN` |
| `KCONSOLE_OP_POLL` | 3 | — | 1 when input is pending |
| `KCONSOLE_OP_PUTC` | 4 | `arg0` = byte | 1, or negative |
| `KCONSOLE_OP_RESET` | 5 | — | 0 |
| `KCONSOLE_OP_RENDER` | 6 | desc in, offset, length: one `kos/console_render.h` stream | bytes consumed, or `-KOS_ENOTSUP` |
| `KCONSOLE_OP_INFO` | 7 | — | 0; the reply payload is `struct kconsole_info` |

### Controller ports, timers and sound

JOY publishes two objects served by one endpoint. READ samples the selected controller's active-low byte. The SDK decodes directions, buttons or keypad states; an idle byte can also indicate an absent pad.

The CTC timer exposes NOW (0), INFO (1) and EVENT (2). NOW combines a tick count and down-counter, retrying if a tick changed between readings. INFO supplies the units needed for conversion. EVENT programs a subscribed event period, with zero stopping it. Applications that need elapsed time use unsigned differences and account for counter wrap. A notification may cover several periods.

SOUND INFO describes the available backend and ports. WRITE consumes target/value pairs in order and RESET requests hardware initialization. A direct holder uses the reported capabilities to choose PSG output or the DAC. Releasing exclusive ownership invokes device reset. A batch refusal after output and the player's own cached register values have separate consequences. See [audio sessions](snd-sdk.md) for foreground and tick ownership.

#### Timer notifications and real-time sample deadlines

The TIMER service reports elapsed time through a stable interpretation of the CTC counter and its accumulated ticks. Reading a down-counter independently of the associated tick count would be ambiguous if the counter wrapped between observations; the service uses a consistent observation before reporting NOW. A subscriber can request notifications, but a delivered event can represent multiple elapsed periods. A program that advances animation or musical time should distinguish elapsed time from the count of callback invocations.

SOUND has a different need: it must communicate register updates to a finite set of physical sound sources, often at regular musical ticks. The provider handles capabilities, ownership and reset, while the sound SDK interprets songs or manual notes. A batch amortizes service overhead and preserves the ordering of output operations. Direct output is available to an exclusive holder where its capabilities permit it. PCM sample output has tighter deadlines than deferred events can provide; the IOC real-time clock and common-resident NMI path meet those deadlines without adding a general scheduler. The [audio architecture](snd-sdk.md) explains the buffering and ownership consequences.

### Storage provider

IOC-FAT translates FILE cursor operations and FS namespace requests into controller commands. Cached block and path entries persist across individual calls. A bulk READY authorizes movement of bytes, while a matching write completion establishes the transport result. Provider-level position, short counts and errors are reported back through FILE. See the [filesystem protocol tables](filesystem.md#transfer-semantics).

## Domain and cache storage

The shared domain holds up to seven physical pages, with persistent hot/I/O data and lower boot/bulk/mapped roles. Call frames retain endpoint owner, caller identity and descriptor data. Outermost calls use the fixed driver stack; nested calls retain the appropriate driver context/stack. Driver-side copies can use a nucleus fixed copy stack while system windows change.

IOCFAT bulk cache is 32 × 512-byte blocks plus 8 × 128-byte path records. V9958 mapped font/cache data is driver-owned; CONSOLE/TUI/graphics each maintain separate logical/physical state. Holding exclusive VIDEO/SOUND/SERIAL changes ownership, not the lifetime of arbitrary application buffers.

### Persistent storage does not mean continuously visible storage

The driver layout is built around several roles. Hot code and data remain accessible throughout ordinary domain execution. Boot-only work can use the lower boot mapping; other lower regions are mapped for specific data or bulk operations. A filesystem block cache is useful across thousands of calls even if its bytes are visible only when a callback maps the relevant region. The nucleus tracks the assigned domain pages throughout these operations rather than allocating a new domain for every request.

The model avoids permanently reserving a copy of every driver's cache or font in the application's address space. The cost is the need for strict residency rules. Any driver path that maps its own lower extent or invokes the fixed copy machinery must preserve the executing instructions, active stack and referenced state. A pointer into an unmapped region is not made safe by the fact that its physical pages are still allocated.

## Initialization, dispatch and release

Boot copies/zeros admitted module roles, installs endpoint/publication metadata and invokes boot/init. At runtime a process binds a typed object, sends a synchronous frame and optional buffer descriptor, then receives signed protocol status/output. The shim maps the domain and restores prior mappings/stack on return.

Exclusive bind checks conflicts and provider capability; release notifications let a driver restore its console/serial/sound policy. Process teardown performs the same local handle release path. IRQ trampolines preserve interrupted mapping and invoke installed domain handlers without using foreground copy windows. TIMER events accumulate counts for deferred process delivery.

### Taking over a shared peripheral

Exclusive binding is useful when a sequence of operations must be performed without a second client changing the device state. VIDEO, SOUND and SERIAL are examples. The normal provider interface remains the place to acquire ownership and negotiate the direct access information; a raw port address alone does not establish a session.

For example, a picture viewer acquires VIDEO, selects its mode and uploads pixels directly. The console no longer controls the display while the viewer is using it. On exit the handle release gives the VIDEO driver an opportunity to restore the console. A sound player similarly acquires SOUND, sets up the output state and releases it when finished, allowing the provider to reset the hardware. A direct serial holder needs exclusive access because a rescue polling path consuming input concurrently could destroy its receive protocol.

Process-owned handles make these operations part of ordinary process teardown. This is useful when a child exits with an outstanding device claim, but release is not a transaction that undoes every byte sent to hardware. Clients should finish their own pending operations, stop any active producer or clock that depends on them, and handle errors before relinquishing ownership.

## Restrictions during dispatch

Driver-reachable nucleus code/data stays fixed/common. Driver private stacks obey the residency policy's remap checks. Borrow/bulk-map ownership is singleton and must be retired before unrelated remaps. NMI code does not remap or depend on these foreground windows.

Direct port users retain a live exclusive handle and obey the reported backend/port capabilities. VDP command completion and two-byte port sequences have distinct wait/IFF contracts; a submitted command is not necessarily complete. Sound batches can partially OUT before refusal. Timer deadline comparisons rely on half-range arithmetic and sufficiently frequent observations.

## Device and transport failures

IPC can fail after provider output; carried structural errors and negative signed results differ. Borrow-release and IRQ-release helpers do not universally revalidate owner identity. Domain boot/init failure can retain pages/metadata and is fatal for required drivers.

Limits that callers must account for include 16-bit driver-span addition wrap, IOC pre-copy staging bounds that remain caller obligations, IOCFAT seek overflow, timer half-range assumptions and HID initialization that latches availability failure. [Audio](snd-sdk.md) and [graphics](gfx-sdk.md) describe further direct-path cleanup/partial-effect limits.

## Driver budgets

Tier capacities are [memory constraints](memory.md#linked-budgets); descriptor, nesting, staging and provider caches are separate limits. Accepted timing evidence applies only to its named path/configuration. MAME and source review do not prove peripheral wiring, real IRQ/NMI timing or analog output.

## Implementation locator

[IPC](../kernel/ipc/ipc.c) · [Call/IRQ shim](../kernel/ipc/ipc_asm.asm) · [Loader](../kernel/driver/driver_loader.c) · [Driver API](../drivers/include/driver.h) · [IOC](../drivers/ioc/ioc_proto.c) · [HID](../drivers/hid/hid.c) · [VIDEO](../drivers/v9958/v9958_proto.c) · [CONSOLE](../drivers/console/console_proto.c) · [IOCFAT](../drivers/iocfat/iocfat.c) · [TIMER](../drivers/timer/timer_proto.c) · [SOUND](../drivers/sound/sound_proto.c) · [SIO](../drivers/sio/sio_proto.c) · [JOY](../drivers/joy/joy_io.asm)

## Further reading

[Architecture](architecture.md) · [Memory](memory.md) · [Driver images](module-format.md) · [VFS](vfs.md) · [Graphics](gfx-sdk.md) · [Audio](snd-sdk.md) · [TUI](tui-sdk.md)
