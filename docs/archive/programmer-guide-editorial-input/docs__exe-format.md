# Native executable format

## 1. Purpose and scope

The supported native container is KEX2 format 4, ABI 2, board 1. [exe.h](../formats/include/exe.h) owns exact packed fields, constants and offsets. This reference explains geometry, validation and resource lifetime; it does not define a second executable model.

## 2. Architectural context

The host links and places permanent code plus named CODE/DATA segments, then packs their payloads. The nucleus validates the complete load plan before allocating a child. Entry/stack stay permanent while logical zones can display segment or object pages. [SDK](sdk.md) explains placement inputs.

## 3. Components and responsibilities

[The packer](../tools/exepack.py) encodes/validates containers. [The placer](../tools/exeplace.py) assigns module/callback closure. [The loader](../kernel/process/exec.c) validates bytes, allocates process/objects and copies payload/BSS. [The process layer](../kernel/process/process.c) owns launch/teardown; [views](memory.md#6-operation-and-lifecycle) own activation.

## 4. Interfaces and contracts

The file contains a 40-byte header, a primary image, a table of 16-byte segment rows and segment payloads located by absolute 32-bit file offsets. The loader validates extents and pairwise payload/table/header disjointness; canonical host output places primary payload, then segment table, then segment payloads. Do not infer general section order beyond validated extents.

Header: `KEX2`, format/ABI/flags/board, header size, segment count/page total, primary image/BSS sizes, entry offset, stack size, segment-table/primary offsets, exact file size, four zone bytes, stack top and zero reserved field. Segment row: ascending id, kind, image/BSS sizes, zone, zero flags, payload offset, link base and zero reserved word. The [header assertions](../formats/include/exe.h) are the byte-layout reference.

CODE rows bind a CODE zone. DATA rows bind a DATA zone or use zone/base zero for an unbound blob. Entry is `0100h + entry_offset`. Internal loader rejection codes belong to `EXE_EXEC_ERR_*`, not the native carried errno table.

## 5. Data and memory model

A zone byte encodes first page in bits 0–2, count in 3–5 and DATA/CODE use in 6–7. An unused zone byte is zero. Active runs lie wholly in pages 1–6 and are disjoint. Neither entry nor any stack byte may lie in a zone. A bound segment links at its zone base and fits its width.

The primary image loads at `0100h`; its BSS follows. The stack is `[stack_top-stack_size, stack_top)`, with at least two bytes and top at most `E000h`. Seven primary pages provide home backing, including unused/zone space. Only declared BSS/startup regions are zeroed; unrelated allocation contents are undefined.

## 6. Operation and lifecycle

The loader reads header/table into serialized cold scratch and validates magic/version/board, exact file size, primary bounds, zones, stack, segment rows and rounded page total. It then obtains a process slot/CWD and primary pages, constructs low syscall/view/NMI stubs and startup tail, copies primary payload and zeros BSS.

Segment allocations and payload/BSS copying follow primary loading. CODE descriptors are pinned after all payloads are loaded. A prepared CODE descriptor is not an active invocation; generated permanent veneers perform activation/return. ROMFS sources copy directly from ROM pages; other FILE providers receive bounded destination page lists. Source/provider/workspace lifetimes end before parent suspension.

The four zone bytes passed to the primary-page constructor must be readable; NULL is not a supported production precondition. Raw tail bytes are copied verbatim within the startup limit and terminated in the zeroed startup region.

## 7. Invariants and constraints

Each segment id ascends from 1; kinds/zone use/link base agree. Segment image+BSS is at most `FFFFh` and a bound row also fits its zone. There are at most eight rows and at most 128 rounded segment pages in the container. Runtime free-page/object/view availability can impose tighter limits.

Permanent handlers and their call/data closure, veneer state and stack cannot be hidden by CODE activation. Cold loader metadata needed across another cold-set call is copied to stable stack/common state first.

## 8. Errors, cleanup and recovery

Header/table rejection precedes child allocation. Later failures can leave partial destination bytes or resources for outer slot rollback, which releases handles/views/objects/pages in ownership order. Source unbind status is ignored. A missing handle immediately after a successful bind returns `EINVAL` without explicit unbind; ordinary reachability of that branch is not established.

The guarded raw-ROM loader hook passes NULL zones although the constructor dereferences them; it is a separate test-hook defect, not supported executable behavior. No executable correction is implied by this reference.

## 9. Performance and resource constraints

File offsets/size are 32-bit; target segment sizes/count returns remain constrained by 16-bit representation. Unbound blobs are not inherently limited to 32 KiB: the segment maximum is 65535 bytes including BSS, with nonempty payload admission in the host input path. More than one zone/segment still shares the finite physical page/object pools. Accepted placement reports and linked maps determine actual headroom.

## 10. Implementation map

| Source | Responsibility |
|---|---|
| [Format header](../formats/include/exe.h) | Packed records, geometry constants and rejection codes |
| [Loader](../kernel/process/exec.c) | Header/row checks, source admission and copy/rollback |
| [Packer](../tools/exepack.py) | Host validation and payload publication |
| [Placer](../tools/exeplace.py), [manifest builder](../tools/exemanifest.py) | Permanent/segment placement and link-derived metadata |
| [Native veneers](../user/sdk/src/mk2/vcall.asm), [banked adapter](../user/sdk/src/mk2/bcall.asm) | CODE activation and return |
| [Startup](../user/sdk/src/mk2/crt0.asm) | Runtime initialization and exit |

## 11. Validation and acceptance evidence

[Process/loader review](validation/2026-12-04-docs-process-xmem.md), [SDK review](validation/2026-12-04-docs-sdk-abi.md) and [architecture review](validation/2026-12-04-docs-architecture.md) trace the current implementation. This prose introduces no runnable C sample or binary-format change. Physical board validation remains PENDING.

## 12. Related documentation

[Memory](memory.md) · [Native ABI](abi.md) · [SDK placement](sdk.md) · [ROMFS container](romfs-format.md)
