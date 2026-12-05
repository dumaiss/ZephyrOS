# Memory, mappings and ownership

## Address translation

This is the authoritative explanation of physical/logical memory, DAT contexts, stacks, residency and object/view lifetime. Public value/layout definitions remain in [hardware](../platform/zephyr80mk2/public/hardware.h), [private memory geometry](../platform/zephyr80mk2/private/memory.h), [IRQ geometry](../platform/zephyr80mk2/private/irq.h) and [the residency policy](../config/residency-mk2.json).

The useful way to think about memory on the Mk2 is to separate three questions that are often interchangeable on a machine with a flat address space: **which bytes exist, who owns them, and which addresses currently expose them?** A Z80 instruction contains, or computes, a sixteen-bit logical address. It does not carry the identity of the physical storage to which that address refers. KonaOS must therefore manage the relationship between a running computation and its current mapping as carefully as it manages allocations.

The operating system does not attempt to make the full megabyte look like one contiguous C heap. Ordinary instructions operate on the visible 64 KiB. Storage beyond that view is reached either by copying data or by temporarily substituting pages into selected logical regions. The system uses the same hardware mechanism to reach ROM, switch between the nucleus and an application, expose resident drivers and overlay parts of a program. Those uses have different lifetimes and constraints, despite being implemented with the same mapper.

This chapter follows that mechanism from the hardware upwards. The [native execution overview](architecture.md#5-from-shell-to-child-and-back) explains the process lifecycle; the [ABI](abi.md) defines the callable interfaces. Here the concern is what those operations mean for memory visibility and why their ordering matters.

## Physical pages and contexts

A Z80 logical address has eight 8 KiB regions. The DAT has sixteen slots arranged as two eight-entry contexts: system and working. With mapping enabled, `physical = (page << 13) | (logical & 1FFFh)`. A context identity used by crossing code is zero for system or the working page-zero identity; it is not a full page map.

| Physical pages | Backing | Capacity |
|---|---|---|
| `00h–3Fh` | ROM | 512 KiB |
| `40h–7Fh` | SRAM | 512 KiB |

ROM has no writable RAM shadow. System entry 7 and working entry 15 both map common SRAM page `7Fh`.

### Translating an address

The LS612 selects a page number using the logical region and the selected context. The offset within the page passes through unchanged. Neither context is a second CPU address space executing in parallel; the processor uses one set of entries at a time. Programming an inactive context prepares a future mapping, whereas changing an active entry changes the interpretation of addresses immediately.

```text
             logical address (16 bits)
        +-------------+---------------------+
        | region 15:13| byte offset 12:0    |
        +------+------+----------+----------+
               |                 |
 context ------+--> DAT slot     |
                    |            |
                    v            v
              +-----------+-----------------+
              | page 19:13| offset 12:0     | --> physical memory
              +-----------+-----------------+

 Physical address space (1 MiB)
 FFFFFh +--------------------------+
        | SRAM 7Fh: common         |
 FE000h +--------------------------+
        | remaining SRAM: assigned |
        | by physical page owner   |
 8E000h +--------------------------+
        | SRAM 40h–46h: system,    |
        | fixed and cold nucleus   |
 80000h +--------------------------+
        | ROM 00h–3Fh: bootstrap,  |
        | nucleus, recovery store  |
 00000h +--------------------------+
```

For example, logical address `6123h` selects region 3 with offset `0123h`. When system entry 3 contains `43h`, the physical address is `86123h`. If the entry instead contains `45h`, exactly the same logical address reaches `8A123h`. Nothing changes in the instruction that accesses the address. This is what makes it possible for two separately linked cold sets to occupy the same logical range.

The converse is equally important: two consecutive logical regions can select completely unrelated physical pages. Arithmetic on a logical pointer remains meaningful within a visible range, but one cannot use that arithmetic to infer physical contiguity. A transfer that crosses the end of an 8 KiB page must consult the next page of the appropriate mapping or object.

### Why there is common memory

A context change does not suspend the CPU. After the instruction selecting the new context, the CPU fetches the next instruction at its current PC. A routine that changes mappings must be able to continue executing at that address, and any stack or data it needs must remain reachable as well.

By mapping physical page `7Fh` in the highest region of both contexts, KonaOS creates a place for code and state that survive a complete change of context. The common page is not a privileged protection region. A trusted native program can address it, and the mapper does not enforce a distinction between kernel and application mode. Its purpose is continuity of execution, not isolation.

Page zero solves a different problem. The Z80 enters RST and NMI handlers at fixed low addresses, irrespective of the active DAT. Every executable page-zero image needs the appropriate low stubs so that those entries can transfer control to their common destinations. Sharing the high page alone would not be sufficient: the CPU must first reach it from the correct low vector.

## System windows

| System entry | Logical extent | Role |
|---|---|---|
| 0 | `0000h–1FFFh` | System page zero `40h`, lent to caller/driver page zero for crossings |
| 1–2 | `2000h–5FFFh` | Fixed nucleus pages `41h–42h`; never remapped |
| 3–4 | `6000h–9FFFh` | Selected cold pair (`43h–44h` or `45h–46h`) or driver-domain pages |
| 5 | `A000h–BFFFh` | Source copy window or driver-domain page |
| 6 | `C000h–DFFFh` | Destination copy window or driver-domain page |
| 7 | `E000h–FFFFh` | Common page `7Fh`; never remapped |

The page allocator reserves system page zero, fixed/cold pages and common page. It allocates remaining SRAM pages by owner. Drivers retain nucleus-owned domain pages; process objects and primary pages are released at process exit.

### The system context is a working environment, not a permanent flat kernel

The system entries are best understood as windows with distinct responsibilities. Entries 1 and 2 supply the stable nucleus while the remaining usable entries are reused. In particular, the space needed to execute a driver overlaps the space needed by cold nucleus code and copy operations. The layout is intentional: these activities need not all have their entire code and data visible at once.

```text
 Logical range    System: cold code    System: driver call    Working: process
 E000–FFFF        common 7F            common 7F               common 7F
 C000–DFFF        destination window   driver hot page        primary / zone
 A000–BFFF        source window        driver hot page        primary / zone
 8000–9FFF        cold pair, upper     driver hot page        primary / zone
 6000–7FFF        cold pair, lower     driver hot page        primary / zone
 4000–5FFF        fixed + stacks       fixed + stacks         primary / zone
 2000–3FFF        fixed nucleus        fixed nucleus          primary / zone
 0000–1FFF        system/lent page 0   system/lent page 0     process page 0
```

The fixed nucleus is fixed **within the system context**. It is not automatically visible in a process context. The common page is the only high region guaranteed to retain its physical identity across both contexts. The distinction matters when designing a gate: common code can initiate a context switch, after which fixed system code can manipulate the other system entries safely.

A driver call changes the meaning of the cold and copy-window addresses. The driver domain remains allocated between calls, but its bytes become visible to the CPU through the hot window during dispatch. A driver callback cannot simply call any nucleus routine that happens to have a link address in the cold window: that address now contains driver bytes. The fixed/common restriction on driver-reachable code follows directly from this overlap. The [IPC and service model](architecture.md#8-synchronous-ipc-and-the-service-model) describes the corresponding execution boundary.

### Ownership and reachability are independent

The page allocator accounts for physical SRAM, not the currently selected logical map. A suspended parent's pages do not become free when a child is running. A driver's pages do not cease to exist when the system selects cold code. Likewise, temporarily displaying a process object in a copy window does not transfer its ownership to the nucleus.

The reserved nucleus pages cannot be allocated to a process. A native process holds seven primary pages and may own additional lists of pages through XMEM objects. Process exit is an ownership operation, not merely a mapping operation: the kernel must retire the records that refer to those pages before returning them to the allocator. Otherwise a valid-looking mapping descriptor could expose pages already reassigned to another object.

## Object and view admission

[XMEM ABI](../abi/kos/xmem.h), [SDK XMEM](../user/sdk/include/kos/xmem.h) and [segment API](../user/sdk/include/kos/seg.h) define caller contracts. Byte-counted and page-unit allocations have different admission limits. Capacity is rounded to pages and contents are undefined until written.

A DATA descriptor is prepared over an object/zone range without changing DAT entries. Open/close/replace acts through RST 28h. A loader CODE descriptor is pinned metadata; each ENTER creates a separate activation cookie, and LEAVE restores predecessor/home mapping. View ids, object handles and cookies use wrapping generations and are not indefinitely unique.

The syscall gate preserves the caller's exact map, including open views. Descriptor-based I/O resolves buffers against this captured map. Pointers into hidden zone pages are valid only during their activation; stored pointers do not pin a mapping.

### Allocating storage versus displaying storage

An object is useful even when none of its pages is directly addressable by the application. Consider a program that loads a collection of image assets. It can allocate an object large enough for several pages, fill it through the copy interface and retain only the handle in its permanent data. No new logical address is required for each asset. When the program needs to inspect or send part of the object to a device, it can copy a range into ordinary memory or display that range through a DATA zone.

The latter mechanism involves three independent resources:

* The object owns the physical pages and establishes the valid byte extent.
* The zone reserves a contiguous run of logical entries in the executable's layout. The home pages are present even when the zone is unused.
* A prepared view records which part of the object should occupy the zone. Preparing it does not alter any hardware entry.

This separation allows the application to pay allocation and preparation costs separately from mapping changes. Opening a prepared view makes its pages visible; closing it restores the predecessor or home mapping. Replacing the top changes the visible object without adding another nested level. A numerical pointer into the zone is therefore a temporary address, not a stable reference to an object's storage.

```text
                  object A: [A0][A1]...
                  object B: [B0][B1]...
                       |        |
              prepare view A    prepare view B
                       |        |
 DATA zone     home -> OPEN A -> OPEN B -> CLOSE B -> CLOSE A
 backing       H0 H1   A0 A1     B0 B1      A0 A1      H0 H1
```

For instance, a decoder may open a DATA view for its input and pass the resulting pointer to a routine that consumes it. The pointer may be handed down through ordinary near calls while the view is active. It must not be saved for use after CLOSE or REPLACE. Nor does a prepared view make an object immune to release: the free operation checks for open references and invalidates prepared references when release is permitted.

### Executable views

A CODE segment adds a further requirement: restoring the bytes that contain the caller's instructions. Suppose segment A calls segment B, both linked for the same zone. If code in A simply selected B and attempted to execute its next instruction, the next fetch would already refer to B. A conventional return to A would be equally unsafe.

Permanent veneers provide a stable departure and arrival point. The call enters a loader-prepared CODE descriptor through the mapping gate, receives an activation cookie and transfers to the callee. The return travels through permanent code, which leaves the activation and restores the previous mapping before control returns to the caller. Even repeated entry into the same CODE descriptor needs a distinct activation record: the descriptor identifies a segment, while an activation identifies a particular outstanding invocation and its predecessor.

```text
 permanent veneer       CODE zone               permanent return path
 enter A             -> A executes
 enter B from A      -> B executes
                        B returns             -> LEAVE B, restore A
                        A resumes
                        A returns             -> LEAVE A, restore home
```

The permanent stack is crucial here. Return addresses and arguments must remain accessible while either segment is visible. Code required to complete the crossing must also remain permanent, including the veneers themselves. A saved function pointer into a CODE zone is not a substitute for an activation. See the [EXE format](exe-format.md) and [SDK](sdk.md) for the link and call contracts.

## Working images and stack reservations

Each process has an eight-byte home image: seven owned primary pages and common. Up to four disjoint zones cover runs of logical pages 1–6. The entry, permanent stack and permanently needed code/data stay outside zones. Each declared zone has home backing even before a view opens.

| Reservation | Extent/size |
|---|---|
| Fixed code/data | `2000h–5CFFh` |
| Driver stack | `5D00h–5EFFh`, 512 bytes |
| ISR stack | `5F00h–5FFFh`, 256 bytes |
| Cold link window | `6000h–9FFFh`, 16 KiB per set |
| Common packed code/data | `E000h–EBFFh`, 3072-byte ceiling |
| RT vector / idle target | `EF08h` / `EF0Bh` |
| DAT system/working mirrors | `EF10h` / `EF18h`, eight bytes each |
| DAT control/cache | `EF20h` / `EF21h` (cache is a pointer) |
| RT owner region | `F000h–FCFFh` |
| IM2 table / FF guard | `FD00h–FDFFh` / `FE00h` |
| IRQ transition state/stack | `FE01h–FE07h` / `FE08h–FE87h` |
| Common boot/runtime stack | `FE88h–FFFFh`, initial SP `0000h` |

The common syscall gate reserves 384 bytes inside the packed run. RST 28h uses a separate eight-byte common mapping stack for the transition. Reservations are not measured complete-call or NMI nesting maxima.

### The home image is not necessarily the interrupted image

Each process has a default map, but a syscall or interrupt may arrive after the process has changed one or more zone entries. The map that must be restored is the map in use at the time of the crossing, not merely the process's home image. Otherwise an application could return from a perfectly ordinary file operation to discover that the object it had opened is no longer visible, or that its return address lies in the wrong CODE segment.

The working-image cache is an optimization for cases in which the hardware already holds the required image. It is not a replacement for the actual eight-entry map. A cached identity must stop being usable as soon as the working entries are partially changed. When no views or activations remain, the home mapping can once again be identified as such. This avoids needless reloads without weakening the return contract.

## Changing visibility

The bootstrap copies ROM-backed nucleus pages and constructs stubs before selecting final SRAM maps and establishing SP. Cold set 0 links at `6000h`; set 1 at `16000h` and executes at the same low addresses. Fixed veneers preserve return/prior pair in eight software frames, panic on overflow, and restore the caller's pair. Dispatch resets abandoned frames after nonreturning paths.

DAT writes invalidate cached working-image identity before partial/zone updates, store each mirror before OUT, and publish identity after a complete image load or return to empty-zone home state. The early stackless ROM boot is the explicit mirror-storage exception before SRAM is available; final common setup rewrites all sixteen mirrors.

DATA zone tops and CODE activation tops form predecessor stacks. Event scope forbids CODE activation and closing pre-handler DATA views; a refused REPLACE restores its provisional top. Event return closes contiguous handler DATA views while preserving interrupted views. Free first requires a runtime object; loader segments refuse individual free with `EINVAL` and release at exit. For a runtime object, any open referring view produces `EBUSY` before prepared descriptors are invalidated. Exit invalidates activations/views before releasing object pages.

Raw copies map fixed windows, split at page boundaries and leave ordinary window mappings changed. Driver copies use private fixed scratch/stack and save/restore windows before restoring caller SP. Raw nonzero in-page chunk primitives require their documented bounds; zero-fill length zero underflows, whereas list wrappers explicitly accept zero.

### Cold-set calls: making a limited window reusable

The fixed nucleus cannot contain every loader, filesystem and management operation alongside the permanent transition machinery. Cold sets give less frequently needed code a larger combined physical budget without extending the fixed logical region. Both sets execute at `6000h–9FFFh` but have different backing pages.

```text
 system entries        before call     during cold-set 1     after return
 1–2 (fixed)           41 42           41 42                 41 42
 3–4 (cold window)     43 44           45 46                 43 44

 cold set 0 caller -> fixed veneer -> cold set 1 callee
                    save pair/PC      return to fixed veneer
 cold set 0 resumes <- restore pair <- fixed veneer
```

The veneer resides outside the window. It retains the caller's mapping and return information in a bounded frame, switches the pair and calls the target. On the way back it restores the pair before returning to the old address. Nested calls are possible within the frame limit. Cold data has the same visibility restriction as cold code: an address into the old set may silently designate unrelated bytes in the new one. A cross-set call must therefore use stable data rather than export an ordinary pointer into a displaced set. A call from a driver has a stronger restriction because it occupies the cold window itself.

### Copy windows: accessing two physical pages without moving the CPU

A copy between objects need not expose either object in the process's address space. In the system context the source window at `A000h` and destination window at `C000h` can each select a page independently. The copying instructions execute outside the windows.

```text
 physical source page S                  physical destination page D
           |                                         ^
           v                                         |
 system entry 5                                  system entry 6
 A000h–BFFFh                                    C000h–DFFFh
           +----------- byte transfer --------------+
                  fixed/common execution remains visible
```

For a transfer of N bytes at offsets s and d inside their respective pages, the next chunk is the minimum of N, `2000h - s` and `2000h - d`. After that chunk the exhausted side advances independently to its next physical page. A physical page list, rather than an incremented physical page number, supplies the new entry. This rule accommodates noncontiguous allocations and different offsets on the two sides.

A driver-domain copy is a particularly instructive case. The driver's hot pages occupy the very entries required by the copy. It must leave that window through fixed code, retain the values needed to restore the driver's map, use a stack that will not disappear, do the transfer and restore the driver entries before returning. This is why raw system copy primitives and driver-facing copy operations have different restoration contracts.

## Reachability during interruptions

Every remap must preserve execution, referenced data and SP. The CPU has already pushed the RST return PC; syscall gate code saves caller SP without further pushes, selects its common stack before system context, and restores caller mapping before foreground SP. View entry saves IFF on the permanent stack; its fixed mapping body performs no stack operations. Cold pointers cannot survive calls that select another cold set.

The IRQ executive saves foreground and alternate register state, runs nonnested dispatch on the fixed ISR stack, restores mapping/SP, and ends the ordinary enabled path with adjacent EI/RETI. NMI at `0066h` forwards to common `EF08h`; its CPU-pushed PC uses the interrupted stack. The fixed NMI forwarding path does not remap; registered owner handlers must not remap and must meet their register/RETN contract. Address-only admission does not enforce those instructions.

Mirror-before-OUT creates a short interval in which the mirror describes an impending write. Forced-copy mapping cannot use mirror equality alone to skip that hardware write. Copy windows and scratch are foreground, nonreentrant resources, absent from IRQ paths.

Event handler frames occupy 22 bytes of permanent process stack, with handler stack growth below them. Pending/missed counters saturate. RT registration validates address range, not handler instructions, stack usage or clock ownership.

### The mirror describes intent before completion

The mapper's software mirror is a record used by the crossing machinery to reconstruct mappings. A mapper update first records the new entry in common memory and then performs the OUT that programs the DAT. These are distinct instructions. Disabling maskable interrupts can exclude an ordinary IRQ during the transition, but cannot exclude a real-time NMI.

Consider a window whose old physical page is P and whose new page is Q:

```text
                          mirror          hardware
 before update             P               P
 store new mirror          Q               P
 possible NMI here         Q               P
 OUT to mapper             Q               Q
```

At the middle point the mirror is ahead of the hardware. NMI forwarding and the registered handler must not modify the map or assume the transient window contains Q. When the interrupted routine resumes it must still execute the outstanding OUT, even though the mirror already equals the requested page. Treating mirror equality as proof that a hardware write is unnecessary would leave the two representations permanently inconsistent.

The broader invariant is not that every software mirror and hardware entry agrees at every instruction. It is that transition code maintains the documented order, interrupt paths tolerate the permitted intermediate state, and the completed operation has an accurate representation. The bootstrap's early exception exists because the common SRAM mirror does not yet exist.

### Stacks, IRQs and NMI

Saving a stack pointer is different from preserving the stack itself. Its numeric value might still be valid after a remap while the bytes underneath it are completely different. On a syscall the RST instruction has already put a return address on the caller's stack. The common gate changes to its own stack before selecting system context, and restores the caller's map before restoring the caller SP. The process stack therefore remains intact even when its logical location is occupied by nucleus or driver memory.

The maskable IRQ executive similarly uses a shared transition area and fixed ISR stack. It may have interrupted a process, a kernel routine or a driver; returning to the right context alone is not sufficient if the individual entries have changed. It restores the interrupted mapping and stack as part of the return.

NMI is different. The hardware pushes its return PC onto whichever stack is active before entering the low NMI vector. The forwarding route is common and does not change mapping. A handler has to be reachable without choosing a different context, must obey its register and stack contract, and cannot borrow a foreground copy window. The compact stack used by the view transition is a particularly important example: it is not space for an ordinary call chain. These are software invariants on a trusted machine; range checks on a handler address cannot prove that its instructions obey them.

Deferred events are not IRQ handlers. They execute as part of application return and can use the permanent process stack. Their saved frame and scoped view restrictions let the application resume its interrupted computation without inadvertently discarding the mappings that computation needed.

### Resolving a view that starts partway into a page

Suppose a two-page DATA zone begins at 8000h and an object range begins at offset 2100h. The first zone entry takes object page 1 and the returned address is 8100h. If enough object bytes remain, a requested 4000h bytes still clips to 3F00h at the end of the zone. The caller advances by the returned span, closes the view, and prepares the next range. Where a zone extends past the object's final page, the remaining entries use home backing. That padding supplies no additional object capacity.

Byte-counted runtime allocation admits up to 56 KiB. Page-unit allocation admits up to sixteen 8 KiB pages. The object table, free SRAM, sixteen prepared-view slots and sixteen activation slots impose independent limits. An unbound loader DATA object can be read by offset without reserving a zone for its whole size. For a bounded copy between views, resolve both logical extents while the caller's actual page list is available. Advance each side independently to its next physical page boundary.

## Refusals and unsafe inputs

Exhaustion is reported at the owning allocator/view/activation boundary; it does not imply all earlier output was undone. Invalid EVENT_RETURN returns `EINVAL`. Invalid cold-call depth is fatal.

Valid process ids are required by the allocator: its `pid+1` byte owner encoding maps unsupported pid 255 to FREE, so allocation/release bookkeeping is unsafe for that value. Ordinary process ids and the reserved nucleus owner avoid it. Separately, pid 0 is allocatable but event rows use raw owner 0 as FREE; a pid-0 subscription can be free-looking and undeliverable.

RT route release resets vector/owner but does not itself stop the IOC clock. Teardown and personality takeover attempt provider cleanup without guaranteeing acknowledged hardware shutdown.

## Linked budgets

The packed common ceiling is 3072 bytes; the [accepted layout evidence](validation/2026-12-04-mk2-simulator-retirement.md) reports 2675 bytes used and 397 free for that image. The separate 360-byte figure is driver-hot reserve, not common free space. These are snapshot quantities, not extra configured reservations or fresh measurements.

The driver hot tier spans 32 KiB; the boot/bulk tier 24 KiB and mapped page-zero data tier 7936 bytes. Their actual allocation comes from the driver plan. The residency checker verifies stack/remap compatibility, fixed/cold regions, external data references and packed-common ceiling. No universal call-chain timing follows from page sizes or stack reservations.

## Implementation locator

| Source | Responsibility |
|---|---|
| [Page allocator](../kernel/memory/mk2/pages.c) | Physical ownership and capacity |
| [DAT operations](../kernel/memory/mk2/map_ops.inc), [DAT implementation](../kernel/memory/mk2/dat_map.asm) | Mirror/cache programming |
| [Copy primitives](../kernel/memory/mk2/page_copy.asm) | Windows, fixed scratch and driver copy stack |
| [View metadata](../kernel/memory/mk2/view.c), [view transition](../kernel/memory/mk2/view_ops.asm), [XMEM](../kernel/syscall/xmem.c) | Objects, descriptors, activations and cleanup |
| [Cold calls](../kernel/memory/mk2/cold_call.asm) | Fixed veneers/software frames |
| [Syscall gate](../kernel/syscall/entry.asm), [IRQ entry](../kernel/irq/entry.asm), [event return](../kernel/event/event_common.asm) | SP/IFF/context ordering |
| [Layout checker](../tools/mapcheck.py), [image packer](../tools/pack_image.py) | Linked geometry validation |

## Further reading

[OS architecture](architecture.md) · [Boot](boot.md) · [ABI](abi.md) · [EXE](exe-format.md) · [Driver lifecycle](module-format.md) · [Personality takeover](personalities.md) · [Audio RT region](snd-sdk.md)
