# Recovery ROMFS

## 1. Purpose and scope

ROMFS is the immutable recovery/boot container. [romfs.h](../formats/include/romfs.h) owns its byte layout and nucleus API. It supplies driver images/resources and the `/system` FILE provider; it is separate from the mutable filesystem protocol.

## 2. Architectural context

The ROM image reserves physical pages `08h–2Bh` for a logical stream up to 288 KiB. Offsets are relative to the stream, not CPU logical addresses. Runtime reads map ROM source pages through fixed nucleus copy windows; [memory](memory.md) owns DAT geometry.

## 3. Components and responsibilities

[System generation](../tools/systemgen.py) emits a store manifest. [ROMFS packing](../tools/romfspack.py) emits deterministic metadata/payloads. [Image packing](../tools/pack_image.py) checks placement/capacity. [The reader](../kernel/romfs/romfs.c) validates the whole directory before publication. [The system provider](../kernel/vfs/system.c) exposes FILE reads and enumeration.

## 4. Interfaces and contracts

The header is 16 bytes: `KRFS`, version 1, entry size 36, file count, directory size, reserved zero and 32-bit image size. Each 36-byte entry has a 24-byte NUL-terminated/zero-padded name, 32-bit logical payload offset and size, 16-bit media flag and reserved zero. Media flags distinguish MOD, EXE and DATA. Header/entry layout and API declarations are in [romfs.h](../formats/include/romfs.h).

Payloads follow the directory in manifest order without alignment gaps. Names are ASCII case-folded for lookup, with duplicate/name/extent checks in admission. ROMFS metadata handles are copied immutable records, not open kernel FILE handles.

## 5. Data and memory model

A stream offset resolves to `page = 08h + offset/2000h`, within-page offset `offset & 1FFFh`. There are 36 capacity pages; the actual payload can end earlier. A singleton 128-byte nucleus staging array serves metadata/diagnostics. File reads can copy directly into destination page lists rather than staging the payload.

## 6. Operation and lifecycle

Initialization validates header, directory geometry, all entries/names and extents, then publishes ready state. Lookup returns copied file metadata. Bounded read refuses requests outside a validated file rather than clamping; zero length at exact end is accepted.

The reader splits at 8 KiB ROM page boundaries. DATA-only driver resource callbacks reject MOD/EXE entries and lengths above their 16-bit limit. `/system` supplies per-handle cursors, EOF clamping and read-only FILE semantics above the lower strict reader.

## 7. Invariants and constraints

Reader staging and copy windows are serialized nucleus resources. A staging pointer is invalidated by the next access. Caller-owned destination/page lists must survive remaps and have their own validated extents. ROM is read-only and there is no mode-switch shadow-copy trampoline or recovery bank-number convention.

## 8. Errors, cleanup and recovery

Corrupt metadata keeps ready state clear and prevents normal boot. Lower read errors or a later copy boundary can leave partial output; no buffer rollback is promised. Enumeration can collapse an entry-read refusal to end-of-directory as its source contract states. `/system` writes/truncation return read-only refusal.

## 9. Performance and resource constraints

Recovery capacity is `36 * 8192 = 294912` bytes. Image size remains 512 KiB. Metadata staging is 128 bytes; the lower stream API has bounded target count/address representation. These limits do not imply every recovery byte is occupied or every API accepts a 288 KiB transfer.

## 10. Implementation map

[Format/API](../formats/include/romfs.h) · [Reader](../kernel/romfs/romfs.c) · [System FILE provider](../kernel/vfs/system.c) · [Module loader](../kernel/driver/driver_loader.c) · [ROMFS packer](../tools/romfspack.py) · [Image packer](../tools/pack_image.py)

## 11. Validation and acceptance evidence

[Driver/ROMFS source review](validation/2026-12-04-docs-services-drivers.md) and [architecture review](validation/2026-12-04-docs-architecture.md) reconcile geometry/reader behavior. Existing corrupt/missing-store evidence is historical software evidence, not a fresh run. Physical board validation remains PENDING.

## 12. Related documentation

[Boot](boot.md) · [Memory](memory.md) · [VFS](vfs.md) · [Files](filesystem.md) · [MOD](module-format.md) · [EXE](exe-format.md)
