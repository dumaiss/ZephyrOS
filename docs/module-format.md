# Driver images and persistent domains

## Persistent driver images

A MOD is a host-linked driver load plan, not a relocatable application. [mod.h](../formats/include/mod.h) owns exact little-endian record layouts; [driver.h](../drivers/include/driver.h) owns runtime callbacks. The loader allocates native physical domain pages and retains them for system lifetime.

## Execution mapping

Drivers execute in a shared mapped domain while fixed/common nucleus callbacks remain visible. System entries 3–6 hold domain resident pages during calls/IRQs; page zero is mapped for driver boot and bulk-map spans. [Memory](memory.md) owns physical/logical visibility. No fixed physical bank number identifies driver ownership.

## Planning and loading

[System generation](../tools/systemgen.py) selects load order/dependencies. [Module packing](../tools/modpack.py) links final logical bases, numbers endpoints and emits the plan. [The loader](../kernel/driver/driver_loader.c) validates protective bounds, allocates/copies domain pages and invokes entries. [IPC](../kernel/ipc/ipc.c) owns runtime call/descriptor/stack state.

### What the host resolves before boot

A driver may contain the implementation of several protocol endpoints, publish several names and require services from other drivers. These relationships cannot be inferred from the machine addresses of its functions. The host constructs a system-wide plan assigning endpoint identities, selecting dependencies and arranging the driver domain's logical addresses. The MOD file carries the portion of that plan that the loader needs.

Consider a storage provider that depends on the controller transport. The dependency names a required service class and instance and carries the endpoint number selected for that dependency. The provider receives the resolved number at initialization rather than searching for a transport on each disk operation. Its own publication, in turn, allows the namespace to resolve a device or provider name into an endpoint and object identity. Neither number is an application handle: the application obtains its own binding at runtime.

```text
 driver manifest + system configuration
                │
                ▼
 host placement / endpoint assignment / dependency resolution
                │
                ▼
 MOD: segment images + endpoints + dependencies + publications
                │
                ▼
 boot loader: allocate domain, copy/clear, install, initialize
                │
                ▼
 synchronous IPC / IRQ dispatch into resident domain
```

The absence of relocation and import tables follows from this design. The payloads have already been linked for their planned logical positions. The target must check that their extents and entry addresses are acceptable and establish physical backing, but it is not expected to implement a general-purpose dynamic linker. Selecting a different collection of drivers is consequently a system construction operation, not a request to hot-load arbitrary modules into a running machine.

## Binary records

The canonical stream has a 16-byte header, segment rows (12 bytes), endpoint rows (8), dependency rows (4), publication rows (20), then concatenated payloads. Header `payload_offset` is exactly the table end; `total_size` is the exact container length. [The format header](../formats/include/mod.h) owns all field offsets and maxima.

Header fields include `KMOD`, table counts, absolute hot init entry, payload offset, total size and zero reserved word. There is no version/import/relocation/fini table. Endpoint rows carry class/instance/version/flags/host number/absolute dispatch; recorded protocol version is not a boot compatibility negotiation.

The table end is 16 + 12 × segments + 8 × endpoints + 4 × dependencies + 20 × publications. Maximum counts are respectively 4, 8, 8 and 12. A segment payload offset is relative to the payload base. Role codes 1–5 denote hot, boot, I/O, bulk and mapped. FFFFh marks an absent init or segment entry.

Dependencies are resolved endpoint numbers in declaration order. Zero represents an unresolved optional dependency. Publications contain provider-relative NUL-padded names, type, endpoint number and object id. Protocol type, endpoint number and process handle are distinct.

Fields are packed little-endian. Offsets restart at zero in each row.

### KMOD header

| Offset | Bytes | Field |
|---:|---:|---|
| 00h | 4 | `magic` |
| 04h | 1 | `segment_count` |
| 05h | 1 | `endpoint_count` |
| 06h | 1 | `dependency_count` |
| 07h | 1 | `publication_count` |
| 08h | 2 | `init_entry` |
| 0Ah | 2 | `payload_offset` |
| 0Ch | 2 | `total_size` |
| 0Eh | 2 | `reserved` |

### Segment row

| Offset | Bytes | Field |
|---:|---:|---|
| 00h | 1 | `role` |
| 01h | 1 | `reserved` |
| 02h | 2 | `base` |
| 04h | 2 | `image_size` |
| 06h | 2 | `bss_size` |
| 08h | 2 | `entry` |
| 0Ah | 2 | `payload_offset` |

### Endpoint row

| Offset | Bytes | Field |
|---:|---:|---|
| 00h | 1 | `class` |
| 01h | 1 | `instance` |
| 02h | 1 | `version` |
| 03h | 1 | `flags` |
| 04h | 2 | `number` |
| 06h | 2 | `dispatch` |

### Dependency row

| Offset | Bytes | Field |
|---:|---:|---|
| 00h | 1 | `class` |
| 01h | 1 | `instance` |
| 02h | 2 | `number` |

### Publication row

| Offset | Bytes | Field |
|---:|---:|---|
| 00h | 16 | `name` |
| 10h | 1 | `type` |
| 11h | 1 | `number` |
| 12h | 1 | `object` |
| 13h | 1 | `flags` |

## Segment roles and addresses

| Role | Logical extent | Lifetime/access |
|---|---|---|
| hot | `6000h–DFFFh` | Persistent runtime code/data and init |
| io | `8000h–BFFFh` | Persistent descriptor I/O buffers |
| boot | `0100h–5FFFh` | One-time boot code |
| bulk | `0100h–5FFFh` | Data reached through nucleus copies |
| mapped | `0100h–1FFFh` | Data reached during a bulk-map span |

Low `0000h–00FFh` holds stubs. Role extents and host-assigned bases are logical domain addresses, backed by up to seven allocated physical pages. At most one segment per role is present, hot is required, and at most four segments occur in a container. Runtime code cannot directly depend on hidden boot/bulk data.

## Manifest, boot and hot init

`drivers.man` is a flat sequence of 24-byte NUL-padded ROMFS filenames, read one record at a time in load order. The loader obtains the native domain, validates containers, copies segment payloads and zeros declared BSS. Endpoints/publications are installed before invoking the associated driver code.

Boot entry runs in its mapped domain and its return value is ignored. Hot init receives a bootstrap bundle and resolved dependencies; nonzero init status fails loading. The dependency-number array is mutable reused storage, so a driver retaining it must copy it. Required driver failure prevents normal boot. Repeated loader admission after success is a no-op; drivers have no unload/restart/fini lifecycle.

## Dispatch and placement restrictions

Entry/init/dispatch addresses lie within their appropriate images; tables, role extents and payload boundaries validate before use. Callbacks reached while the domain occupies entries 3–6 remain fixed/common and cannot call cold sets. A private driver stack cannot lie in entries a callback remaps while using that stack.

Bulk-map ownership is singleton. Ownership is published before lending page zero and restored mapping precedes ownership release. Descriptor identities/directions/extents apply only during the synchronous call; pointers/descriptor ids must not escape it.

## Load failures

Host validation prevents malformed plans; runtime still protects kernel/domain extents and installed table limits. A load/init failure can retain allocated pages, publications, endpoints and earlier driver effects. It is a fatal required-boot failure, not a transaction with complete rollback.

Init failure, absent image, copy/endpoint/publication rejection and corrupt containers are reported through short early-console diagnostics. A recorded successful load does not acknowledge future release or universal device reset.

## Tier capacities

Hot+I/O shares 32768 bytes; boot/bulk/mapped uses the 24576-byte lower tier with the low-stub restriction; mapped data has 7936 bytes at `0100h–1FFFh`. The host plan, not source length, reports occupied bytes and reserve. [Memory](memory.md#linked-budgets) distinguishes accepted driver-hot reserve from common free space.

## Implementation locator

[Format records](../formats/include/mod.h) · [Runtime bootstrap API](../drivers/include/driver.h) · [Loader](../kernel/driver/driver_loader.c) · [IPC call/IRQ mapping](../kernel/ipc/ipc.c) · [Assembly call shim](../kernel/ipc/ipc_asm.asm) · [Manifest ownership](../drivers/manifests.md) · [Host packer](../tools/modpack.py)

## Further reading

[Architecture](architecture.md) · [Memory](memory.md) · [Devices](devices.md) · [Namespace](vfs.md) · [Recovery store](romfs-format.md)
