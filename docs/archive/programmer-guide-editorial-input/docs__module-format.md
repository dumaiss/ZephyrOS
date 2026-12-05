# Driver images and persistent domains

## 1. Purpose and scope

A MOD is a host-linked driver load plan, not a relocatable application. [mod.h](../formats/include/mod.h) owns exact little-endian record layouts; [driver.h](../drivers/include/driver.h) owns runtime callbacks. The loader allocates native physical domain pages and retains them for system lifetime.

## 2. Architectural context

Drivers execute in a shared mapped domain while fixed/common nucleus callbacks remain visible. System entries 3–6 hold domain resident pages during calls/IRQs; page zero is mapped for driver boot and bulk-map spans. [Memory](memory.md) owns physical/logical visibility. No fixed physical bank number identifies driver ownership.

## 3. Components and responsibilities

[System generation](../tools/systemgen.py) selects load order/dependencies. [Module packing](../tools/modpack.py) links final logical bases, numbers endpoints and emits the plan. [The loader](../kernel/driver/driver_loader.c) validates protective bounds, allocates/copies domain pages and invokes entries. [IPC](../kernel/ipc/ipc.c) owns runtime call/descriptor/stack state.

## 4. Interfaces and contracts

The canonical stream has a 16-byte header, segment rows (12 bytes), endpoint rows (8), dependency rows (4), publication rows (20), then concatenated payloads. Header `payload_offset` is exactly the table end; `total_size` is the exact container length. [The format header](../formats/include/mod.h) owns all field offsets and maxima.

Header fields include `KMOD`, table counts, absolute hot init entry, payload offset, total size and zero reserved word. There is no version/import/relocation/fini table. Endpoint rows carry class/instance/version/flags/host number/absolute dispatch; recorded protocol version is not a boot compatibility negotiation.

Dependencies are resolved endpoint numbers in declaration order. Zero represents an unresolved optional dependency. Publications contain provider-relative NUL-padded names, type, endpoint number and object id. Protocol type, endpoint number and process handle are distinct.

## 5. Data and memory model

| Role | Logical extent | Lifetime/access |
|---|---|---|
| hot | `6000h–DFFFh` | Persistent runtime code/data and init |
| io | `8000h–BFFFh` | Persistent descriptor I/O buffers |
| boot | `0100h–5FFFh` | One-time boot code |
| bulk | `0100h–5FFFh` | Data reached through nucleus copies |
| mapped | `0100h–1FFFh` | Data reached during a bulk-map span |

Low `0000h–00FFh` holds stubs. Role extents and host-assigned bases are logical domain addresses, backed by up to seven allocated physical pages. At most one segment per role is present, hot is required, and at most four segments occur in a container. Runtime code cannot directly depend on hidden boot/bulk data.

## 6. Operation and lifecycle

`drivers.man` is a flat sequence of 24-byte NUL-padded ROMFS filenames, read one record at a time in load order. The loader obtains the native domain, validates containers, copies segment payloads and zeros declared BSS. Endpoints/publications are installed before invoking the associated driver code.

Boot entry runs in its mapped domain and its return value is ignored. Hot init receives a bootstrap bundle and resolved dependencies; nonzero init status fails loading. The dependency-number array is mutable reused storage, so a driver retaining it must copy it. Required driver failure prevents normal boot. Repeated loader admission after success is a no-op; drivers have no unload/restart/fini lifecycle.

## 7. Invariants and constraints

Entry/init/dispatch addresses lie within their appropriate images; tables, role extents and payload boundaries validate before use. Callbacks reached while the domain occupies entries 3–6 remain fixed/common and cannot call cold sets. A private driver stack cannot lie in entries a callback remaps while using that stack.

Bulk-map ownership is singleton. Ownership is published before lending page zero and restored mapping precedes ownership release. Descriptor identities/directions/extents apply only during the synchronous call; pointers/descriptor ids must not escape it.

## 8. Errors, cleanup and recovery

Host validation prevents malformed plans; runtime still protects kernel/domain extents and installed table limits. A load/init failure can retain allocated pages, publications, endpoints and earlier driver effects. It is a fatal required-boot failure, not a transaction with complete rollback.

Init failure, absent image, copy/endpoint/publication rejection and corrupt containers are reported through short early-console diagnostics. A recorded successful load does not acknowledge future release or universal device reset.

## 9. Performance and resource constraints

Hot+I/O shares 32768 bytes; boot/bulk/mapped uses the 24576-byte lower tier with the low-stub restriction; mapped data has 7936 bytes at `0100h–1FFFh`. The host plan, not source length, reports occupied bytes and reserve. [Memory](memory.md#9-performance-and-resource-constraints) distinguishes accepted driver-hot reserve from common free space.

## 10. Implementation map

[Format records](../formats/include/mod.h) · [Runtime bootstrap API](../drivers/include/driver.h) · [Loader](../kernel/driver/driver_loader.c) · [IPC call/IRQ mapping](../kernel/ipc/ipc.c) · [Assembly call shim](../kernel/ipc/ipc_asm.asm) · [Manifest ownership](../drivers/manifests.md) · [Host packer](../tools/modpack.py)

## 11. Validation and acceptance evidence

[Service/driver source review](validation/2026-12-04-docs-services-drivers.md) and [architecture review](validation/2026-12-04-docs-architecture.md) check role geometry and actual failure policy. No new module load or hardware test is implied; physical board validation remains PENDING.

## 12. Related documentation

[Architecture](architecture.md) · [Memory](memory.md) · [Devices](devices.md) · [Namespace](vfs.md) · [Recovery store](romfs-format.md)
