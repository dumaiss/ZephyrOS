# Memory, mappings and ownership

## 1. Purpose and scope

This is the authoritative explanation of physical/logical memory, DAT contexts, stacks, residency and object/view lifetime. Public value/layout definitions remain in [hardware](../platform/zephyr80mk2/public/hardware.h), [private memory geometry](../platform/zephyr80mk2/private/memory.h), [IRQ geometry](../platform/zephyr80mk2/private/irq.h) and [the residency policy](../config/residency-mk2.json).

## 2. Architectural context

A Z80 logical address has eight 8 KiB regions. The DAT has sixteen slots arranged as two eight-entry contexts: system and working. With mapping enabled, `physical = (page << 13) | (logical & 1FFFh)`. A context identity used by crossing code is zero for system or the working page-zero identity; it is not a full page map.

| Physical pages | Backing | Capacity |
|---|---|---|
| `00h–3Fh` | ROM | 512 KiB |
| `40h–7Fh` | SRAM | 512 KiB |

ROM has no writable RAM shadow. System entry 7 and working entry 15 both map common SRAM page `7Fh`.

## 3. Components and responsibilities

| System entry | Logical extent | Role |
|---|---|---|
| 0 | `0000h–1FFFh` | System page zero `40h`, lent to caller/driver page zero for crossings |
| 1–2 | `2000h–5FFFh` | Fixed nucleus pages `41h–42h`; never remapped |
| 3–4 | `6000h–9FFFh` | Selected cold pair (`43h–44h` or `45h–46h`) or driver-domain pages |
| 5 | `A000h–BFFFh` | Source copy window or driver-domain page |
| 6 | `C000h–DFFFh` | Destination copy window or driver-domain page |
| 7 | `E000h–FFFFh` | Common page `7Fh`; never remapped |

The page allocator reserves system page zero, fixed/cold pages and common page. It allocates remaining SRAM pages by owner. Drivers retain nucleus-owned domain pages; process objects and primary pages are released at process exit.

## 4. Interfaces and contracts

[XMEM ABI](../abi/kos/xmem.h), [SDK XMEM](../user/sdk/include/kos/xmem.h) and [segment API](../user/sdk/include/kos/seg.h) define caller contracts. Byte-counted and page-unit allocations have different admission limits. Capacity is rounded to pages and contents are undefined until written.

A DATA descriptor is prepared over an object/zone range without changing DAT entries. Open/close/replace acts through RST 28h. A loader CODE descriptor is pinned metadata; each ENTER creates a separate activation cookie, and LEAVE restores predecessor/home mapping. View ids, object handles and cookies use wrapping generations and are not indefinitely unique.

The syscall gate preserves the caller's exact map, including open views. Descriptor-based I/O resolves buffers against this captured map. Pointers into hidden zone pages are valid only during their activation; stored pointers do not pin a mapping.

## 5. Data and memory model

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

## 6. Operation and lifecycle

The bootstrap copies ROM-backed nucleus pages and constructs stubs before selecting final SRAM maps and establishing SP. Cold set 0 links at `6000h`; set 1 at `16000h` and executes at the same low addresses. Fixed veneers preserve return/prior pair in eight software frames, panic on overflow, and restore the caller's pair. Dispatch resets abandoned frames after nonreturning paths.

DAT writes invalidate cached working-image identity before partial/zone updates, store each mirror before OUT, and publish identity after a complete image load or return to empty-zone home state. The early stackless ROM boot is the explicit mirror-storage exception before SRAM is available; final common setup rewrites all sixteen mirrors.

DATA zone tops and CODE activation tops form predecessor stacks. Event scope forbids CODE activation and closing pre-handler DATA views; a refused REPLACE restores its provisional top. Event return closes contiguous handler DATA views while preserving interrupted views. Free first requires a runtime object; loader segments refuse individual free with `EINVAL` and release at exit. For a runtime object, any open referring view produces `EBUSY` before prepared descriptors are invalidated. Exit invalidates activations/views before releasing object pages.

Raw copies map fixed windows, split at page boundaries and leave ordinary window mappings changed. Driver copies use private fixed scratch/stack and save/restore windows before restoring caller SP. Raw nonzero in-page chunk primitives require their documented bounds; zero-fill length zero underflows, whereas list wrappers explicitly accept zero.

## 7. Invariants and constraints

Every remap must preserve execution, referenced data and SP. The CPU has already pushed the RST return PC; syscall gate code saves caller SP without further pushes, selects its common stack before system context, and restores caller mapping before foreground SP. View entry saves IFF on the permanent stack; its fixed mapping body performs no stack operations. Cold pointers cannot survive calls that select another cold set.

The IRQ executive saves foreground and alternate register state, runs nonnested dispatch on the fixed ISR stack, restores mapping/SP, and ends the ordinary enabled path with adjacent EI/RETI. NMI at `0066h` forwards to common `EF08h`; its CPU-pushed PC uses the interrupted stack. The fixed NMI forwarding path does not remap; registered owner handlers must not remap and must meet their register/RETN contract. Address-only admission does not enforce those instructions.

Mirror-before-OUT creates a short interval in which the mirror describes an impending write. Forced-copy mapping cannot use mirror equality alone to skip that hardware write. Copy windows and scratch are foreground, nonreentrant resources, absent from IRQ paths.

Event handler frames occupy 22 bytes of permanent process stack, with handler stack growth below them. Pending/missed counters saturate. RT registration validates address range, not handler instructions, stack usage or clock ownership.

## 8. Errors, cleanup and recovery

Exhaustion is reported at the owning allocator/view/activation boundary; it does not imply all earlier output was undone. Invalid EVENT_RETURN returns `EINVAL`. Invalid cold-call depth is fatal.

Valid process ids are required by the allocator: its `pid+1` byte owner encoding maps unsupported pid 255 to FREE, so allocation/release bookkeeping is unsafe for that value. Ordinary process ids and the reserved nucleus owner avoid it. Separately, pid 0 is allocatable but event rows use raw owner 0 as FREE; a pid-0 subscription can be free-looking and undeliverable. Neither limitation is repaired by documentation.

RT route release resets vector/owner but does not itself stop the IOC clock. Teardown and personality takeover attempt provider cleanup without guaranteeing acknowledged hardware shutdown.

## 9. Performance and resource constraints

The packed common ceiling is 3072 bytes; the [accepted layout evidence](validation/2026-12-04-mk2-simulator-retirement.md) reports 2675 bytes used and 397 free for that image. The separate 360-byte figure is driver-hot reserve, not common free space. These are snapshot quantities, not extra configured reservations or fresh measurements.

The driver hot tier spans 32 KiB; the boot/bulk tier 24 KiB and mapped page-zero data tier 7936 bytes. Their actual allocation comes from the driver plan. The residency checker verifies stack/remap compatibility, fixed/cold regions, external data references and packed-common ceiling. No universal call-chain timing follows from page sizes or stack reservations.

## 10. Implementation map

| Source | Responsibility |
|---|---|
| [Page allocator](../kernel/memory/mk2/pages.c) | Physical ownership and capacity |
| [DAT operations](../kernel/memory/mk2/map_ops.inc), [DAT implementation](../kernel/memory/mk2/dat_map.asm) | Mirror/cache programming |
| [Copy primitives](../kernel/memory/mk2/page_copy.asm) | Windows, fixed scratch and driver copy stack |
| [View metadata](../kernel/memory/mk2/view.c), [view transition](../kernel/memory/mk2/view_ops.asm), [XMEM](../kernel/syscall/xmem.c) | Objects, descriptors, activations and cleanup |
| [Cold calls](../kernel/memory/mk2/cold_call.asm) | Fixed veneers/software frames |
| [Syscall gate](../kernel/syscall/entry.asm), [IRQ entry](../kernel/irq/entry.asm), [event return](../kernel/event/event_common.asm) | SP/IFF/context ordering |
| [Layout checker](../tools/mapcheck.py), [image packer](../tools/pack_image.py) | Linked geometry validation |

## 11. Validation and acceptance evidence

[Mapping source review](validation/2026-12-04-docs-mapping-interrupts.md) and [process/XMEM review](validation/2026-12-04-docs-process-xmem.md) establish source contracts and preservation. [Architecture review](validation/2026-12-04-docs-architecture.md) checks these references against current bytes. No fresh timing, stack-depth or hardware proof is implied; physical board validation remains PENDING.

## 12. Related documentation

[OS architecture](architecture.md) · [Boot](boot.md) · [ABI](abi.md) · [EXE](exe-format.md) · [Driver lifecycle](module-format.md) · [Personality takeover](personalities.md) · [Audio RT region](snd-sdk.md)
