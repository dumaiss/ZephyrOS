# Recovery ROMFS

## Recovery store

ROMFS is the immutable recovery/boot container. [romfs.h](../formats/include/romfs.h) owns its byte layout and nucleus API. It supplies driver images/resources and the `/system` FILE provider; it is separate from the mutable filesystem protocol.

## Addressing the ROM stream

The ROM image reserves physical pages `08h–2Bh` for a logical stream up to 288 KiB. Offsets are relative to the stream, not CPU logical addresses. Runtime reads map ROM source pages through fixed nucleus copy windows; [memory](memory.md) owns DAT geometry.

## Building and consuming the store

[System generation](../tools/systemgen.py) emits a store manifest. [ROMFS packing](../tools/romfspack.py) emits deterministic metadata/payloads. [Image packing](../tools/pack_image.py) checks placement/capacity. [The reader](../kernel/romfs/romfs.c) validates the whole directory before publication. [The system provider](../kernel/vfs/system.c) exposes FILE reads and enumeration.

### Why ROMFS is a separate storage layer

The machine needs a way to locate its drivers before the normal filesystem provider can offer files. Depending on that provider to load its own executable would create a bootstrap dependency. ROMFS breaks the dependency by placing the required images and data in a compact, directly addressable region of the ROM itself.

The store has no allocation policy, free-space management or update mechanism. Those responsibilities belong to the host constructing the image or to a mutable filesystem once the system is running. The target needs only to establish that the directory is structurally valid, find a named extent and copy a bounded portion of it.

```text
 recovery stream offset 0
 ┌─────────────┬───────────────┬─────────────┬─────────────┐
 │ KRFS header │ directory     │ payload A   │ payload B   │ ...
 └─────────────┴───────────────┴─────────────┴─────────────┘
                                 ▲
 entry: name, media, offset ─────┘
```

The directory's offsets describe positions within this stream, not CPU addresses and not necessarily positions within a single physical ROM page. A file may begin partway through one page and continue into several others. The reader resolves the requested portion into physical pages and uses the copy windows to make the bytes accessible. It need not map the whole file into the CPU address space.

Boot and the native namespace use this same store at different levels. The driver loader works with validated image metadata; an application opening a recovery file under /system sees the normal read-only FILE interface with a per-handle cursor. The latter is an adapter over ROMFS rather than another on-disk directory format.

## Header and directory records

The header is 16 bytes: `KRFS`, version 1, entry size 36, file count, directory size, reserved zero and 32-bit image size. Each 36-byte entry has a 24-byte NUL-terminated/zero-padded name, 32-bit logical payload offset and size, 16-bit media flag and reserved zero. Media flags distinguish MOD, EXE and DATA. Header/entry layout and API declarations are in [romfs.h](../formats/include/romfs.h).

Payloads follow the directory in manifest order without alignment gaps. Names are ASCII case-folded for lookup, with duplicate/name/extent checks in admission. ROMFS metadata handles are copied immutable records, not open kernel FILE handles.

### Header (16 bytes)

| Offset | Size | Field | Value |
| ---: | ---: | --- | --- |
| `00h` | 4 | `magic[4]` | `"KRFS"` |
| `04h` | 1 | `version` | `1` |
| `05h` | 1 | `entry_size` | `36` |
| `06h` | 2 | `file_count` | number of entries |
| `08h` | 2 | `directory_size` | `file_count x 36` |
| `0Ah` | 2 | `reserved` | `0` |
| `0Ch` | 4 | `image_size` | total stream bytes |

### Directory entry (36 bytes)

| Offset | Size | Field |
| ---: | ---: | --- |
| `00h` | 24 | `name[24]`: NUL-terminated, zero-padded, printable ASCII |
| `18h` | 4 | `logical_offset` of the payload |
| `1Ch` | 4 | `size` in bytes |
| `20h` | 2 | `flags` |
| `22h` | 2 | `reserved` (`0`) |

Media values are 1 for MOD, 2 for EXE and 3 for DATA. A name uses 1–23 printable ASCII bytes followed by NUL and zero padding. Duplicate names under ASCII case folding would make lookup ambiguous.

## Offset translation

A stream offset resolves to `page = 08h + offset/2000h`, within-page offset `offset & 1FFFh`. There are 36 capacity pages; the actual payload can end earlier. A singleton 128-byte nucleus staging array serves metadata/diagnostics. File reads can copy directly into destination page lists rather than staging the payload.

### Checking an extent by hand

With two entries, the directory is 72 bytes and the first payload can start at stream offset 88. A payload that begins at 1FF0h crosses from physical ROM page 08h to 09h after its first sixteen bytes. Read those sixteen, advance the destination, then resume at offset zero of the next ROM page. Check file-relative offset and remaining length before translating to a page. An extent reaching past the declared image size or starting inside the directory must be refused.

## Validation and reads

Initialization validates header, directory geometry, all entries/names and extents, then publishes ready state. Lookup returns copied file metadata. Bounded read refuses requests outside a validated file rather than clamping; zero length at exact end is accepted.

The reader splits at 8 KiB ROM page boundaries. DATA-only driver resource callbacks reject MOD/EXE entries and lengths above their 16-bit limit. `/system` supplies per-handle cursors, EOF clamping and read-only FILE semantics above the lower strict reader.

## Staging and window lifetime

Reader staging and copy windows are serialized nucleus resources. A staging pointer is invalidated by the next access. Caller-owned destination/page lists must survive remaps and have their own validated extents. ROM is read-only and there is no mode-switch shadow-copy trampoline or recovery bank-number convention.

## Corruption and partial output

Corrupt metadata keeps ready state clear and prevents normal boot. Lower read errors or a later copy boundary can leave partial output; no buffer rollback is promised. Enumeration can collapse an entry-read refusal to end-of-directory as its source contract states. `/system` writes/truncation return read-only refusal.

## ROM capacity

Recovery capacity is `36 * 8192 = 294912` bytes. Image size remains 512 KiB. Metadata staging is 128 bytes; the lower stream API has bounded target count/address representation. These limits do not imply every recovery byte is occupied or every API accepts a 288 KiB transfer.

## Implementation locator

[Format/API](../formats/include/romfs.h) · [Reader](../kernel/romfs/romfs.c) · [System FILE provider](../kernel/vfs/system.c) · [Module loader](../kernel/driver/driver_loader.c) · [ROMFS packer](../tools/romfspack.py) · [Image packer](../tools/pack_image.py)

## Further reading

[Boot](boot.md) · [Memory](memory.md) · [VFS](vfs.md) · [Files](filesystem.md) · [MOD](module-format.md) · [EXE](exe-format.md)
