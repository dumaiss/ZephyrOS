# Native executable format

## Native image identity

The supported native container is KEX2 format 4, ABI 2, board 1. [exe.h](../formats/include/exe.h) owns exact packed fields, constants and offsets. The loader interprets file offsets, logical addresses and page counts separately.

## Placement and load plan

The host links and places permanent code plus named CODE/DATA segments, then packs their payloads. The nucleus validates the complete load plan before allocating a child. Entry/stack stay permanent while logical zones can display segment or object pages. [SDK](sdk.md) explains placement inputs.

## Producer and consumer

[The packer](../tools/exepack.py) encodes/validates containers. [The placer](../tools/exeplace.py) assigns module/callback closure. [The loader](../kernel/process/exec.c) validates bytes, allocates process/objects and copies payload/BSS. [The process layer](../kernel/process/process.c) owns launch/teardown; [views](memory.md#changing-visibility) own activation.

### Reading a container as an execution plan

An executable describes two things that are easy to confuse: the bytes stored in the file and the logical environment in which those bytes will execute. The primary payload is linked for the ordinary application entry region. Its BSS describes additional storage to clear, not additional bytes to read. Segment rows describe independently backed images. A CODE segment is linked for the logical base of its declared zone even though its physical backing will not be known until the loader allocates pages.

```text
 EXE file                         Running process
 ┌─────────────────────┐          ┌────────────────────────┐
 │ header              │          │ low stubs / startup    │
 │ primary payload     │ ───────► │ primary image at 0100h │
 │ segment table       │          │ primary BSS / stack    │
 │ segment A payload   │ ──┐      │ declared CODE zone     │
 │ segment B payload   │ ──┼──┐   │ declared DATA zone     │
 └─────────────────────┘   │  │   └────────────────────────┘
                           ▼  ▼
                       separately owned segment pages
```

The arrows into segment backing do not imply that both segments must be visible when the process starts. Their zone associations describe where they may appear. The loader installs their backing and the descriptors necessary to use it; generated SDK code establishes the required CODE activation when a function is called.

Consider a program with two groups of rarely used functions, both linked for the same CODE zone. Their file extents and physical allocations are distinct, although their link bases can be identical. A branch address within one group cannot identify which group is intended by itself. The veneer identifies the segment, establishes the corresponding mapping and restores the predecessor on return. That behavior is why a segment table records more than a list of bytes to append to the primary image.

An unbound DATA blob is different: it supplies owned data but has no declared execution or view address in the image. The application can access it through the extended-memory mechanisms described in [memory](memory.md). It should not interpret the blob's file offset as a runtime pointer.

## Header and segment records

The file contains a 40-byte header, a primary image, a table of 16-byte segment rows and segment payloads located by absolute 32-bit file offsets. The loader validates extents and pairwise payload/table/header disjointness; canonical host output places primary payload, then segment table, then segment payloads. Do not infer general section order beyond validated extents.

Header: `KEX2`, format/ABI/flags/board, header size, segment count/page total, primary image/BSS sizes, entry offset, stack size, segment-table/primary offsets, exact file size, four zone bytes, stack top and zero reserved field. Segment row: ascending id, kind, image/BSS sizes, zone, zero flags, payload offset, link base and zero reserved word. The [header assertions](../formats/include/exe.h) are the byte-layout reference.

CODE rows bind a CODE zone. DATA rows bind a DATA zone or use zone/base zero for an unbound blob. Entry is `0100h + entry_offset`. Internal loader rejection codes belong to `EXE_EXEC_ERR_*`, not the native carried errno table.

Fields are packed little-endian. Offsets restart at zero in each row.

### KEX2 header

| Offset | Bytes | Field |
|---:|---:|---|
| 00h | 4 | `magic` |
| 04h | 1 | `format_version` |
| 05h | 1 | `abi_version` |
| 06h | 1 | `flags` |
| 07h | 1 | `board` |
| 08h | 2 | `header_size` |
| 0Ah | 1 | `segment_count` |
| 0Bh | 1 | `total_segment_pages` |
| 0Ch | 2 | `image_size` |
| 0Eh | 2 | `bss_size` |
| 10h | 2 | `entry_offset` |
| 12h | 2 | `stack_size` |
| 14h | 4 | `segment_table_offset` |
| 18h | 4 | `primary_payload_offset` |
| 1Ch | 4 | `file_size` |
| 20h | 4 | `zones` |
| 24h | 2 | `stack_top` |
| 26h | 2 | `reserved` |

### Segment row

| Offset | Bytes | Field |
|---:|---:|---|
| 00h | 1 | `id` |
| 01h | 1 | `kind` |
| 02h | 2 | `image_size` |
| 04h | 2 | `bss_size` |
| 06h | 1 | `zone` |
| 07h | 1 | `flags` |
| 08h | 4 | `payload_offset` |
| 0Ch | 2 | `link_base` |
| 0Eh | 2 | `reserved` |

## Zone and stack geometry

A zone byte encodes first page in bits 0–2, count in 3–5 and DATA/CODE use in 6–7. Use 1 denotes DATA and 2 denotes CODE. An unused zone byte is zero. Active runs lie wholly in pages 1–6 and are disjoint. Neither entry nor any stack byte may lie in a zone. A bound segment links at its zone base and fits its width.

The primary image loads at `0100h`; its BSS follows. The stack is `[stack_top-stack_size, stack_top)`, with at least two bytes and top at most `E000h`. Seven primary pages provide home backing, including unused/zone space. Only declared BSS/startup regions are zeroed; unrelated allocation contents are undefined.

## Admission and loading

The loader reads header/table into serialized cold scratch and validates magic/version/board, exact file size, primary bounds, zones, stack, segment rows and rounded page total. It then obtains a process slot/CWD and primary pages, constructs low syscall/view/NMI stubs and startup tail, copies primary payload and zeros BSS.

Segment allocations and payload/BSS copying follow primary loading. CODE descriptors are pinned after all payloads are loaded. A prepared CODE descriptor is not an active invocation; generated permanent veneers perform activation/return. ROMFS sources copy directly from ROM pages; other FILE providers receive bounded destination page lists. Source/provider/workspace lifetimes end before parent suspension.

The four zone bytes passed to the primary-page constructor must be readable; NULL is not a supported production precondition. Raw tail bytes are copied verbatim within the startup limit and terminated in the zeroed startup region.

## Segment and residency rules

Header flags and reserved fields are zero. Segment kind 2 denotes DATA and kind 3 denotes CODE. Each segment id ascends from 1; kinds/zone use/link base agree. Segment image+BSS is at most `FFFFh` and a bound row also fits its zone. There are at most eight rows and at most 128 rounded segment pages in the container. Runtime free-page/object/view availability can impose tighter limits.

Permanent handlers and their call/data closure, veneer state and stack cannot be hidden by CODE activation. Cold loader metadata needed across another cold-set call is copied to stable stack/common state first.

## Rejection and rollback

Header/table rejection precedes child allocation. Later failures can leave partial destination bytes or resources for outer slot rollback, which releases handles/views/objects/pages in ownership order. Source unbind status is ignored. A missing handle immediately after a successful bind returns `EINVAL` without explicit unbind; ordinary reachability of that branch is not established.

The guarded raw-ROM test hook passes NULL zones to a constructor that dereferences them. Use the native EXE loader for a supported launch.

## Representable sizes

File offsets/size are 32-bit; target segment sizes/count returns remain constrained by 16-bit representation. Unbound blobs are not inherently limited to 32 KiB: the segment maximum is 65535 bytes including BSS, with nonempty payload admission in the host input path. More than one zone/segment still shares the finite physical page/object pools. Accepted placement reports and linked maps determine actual headroom.

## Implementation locator

| Source | Responsibility |
|---|---|
| [Format header](../formats/include/exe.h) | Packed records, geometry constants and rejection codes |
| [Loader](../kernel/process/exec.c) | Header/row checks, source admission and copy/rollback |
| [Packer](../tools/exepack.py) | Host validation and payload publication |
| [Placer](../tools/exeplace.py), [manifest builder](../tools/exemanifest.py) | Permanent/segment placement and link-derived metadata |
| [Native veneers](../user/sdk/src/mk2/vcall.asm), [banked adapter](../user/sdk/src/mk2/bcall.asm) | CODE activation and return |
| [Startup](../user/sdk/src/mk2/crt0.asm) | Runtime initialization and exit |

## Further reading

[Memory](memory.md) · [Native ABI](abi.md) · [SDK placement](sdk.md) · [ROMFS container](romfs-format.md)
