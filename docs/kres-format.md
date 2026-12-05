# KRES container format

A KRES file addresses storage in 512-byte records. Record 0 selects a catalog. Each live catalog entry identifies a named resource, its contiguous allocation and its used length. All multibyte fields are little-endian. Record numbers count from the start of the file. A resource cursor counts bytes from the start of its own extent.

## Record zero

| Offset | Size | Field | Description |
|---:|---:|---|---|
| `00h` | 4 | `magic` | ASCII `KRES` |
| `04h` | 2 | `major` | `1` |
| `06h` | 2 | `minor` | `0` |
| `08h` | 2 | `record_size` | `512` |
| `0Ah` | 2 | `reserved` | Zero |
| `0Ch` | 4 | `generation` | Catalog generation, zero in a sealed header |
| `10h` | 1 | `active_area` | `0` = catalog A, `1` = catalog B; zero when sealed |
| `11h` | 1 | `reserved` | Zero |
| `12h` | 2 | `resource_count` | Live entries in the active catalog |
| `14h` | 4 | `next_record` | Allocation mark: the first record not yet allocated |
| `18h` | 4 | `flags` | Bit 0 `SEALED`, other bits zero |
| `1Ch` | 4 | `catalog_a_start` | Catalog A's first record |
| `20h` | 4 | `catalog_a_records` | Catalog A's capacity in records |
| `24h` | 4 | `catalog_b_start` | Catalog B's first record; zero when sealed |
| `28h` | 4 | `catalog_b_records` | Catalog B's capacity in records; zero when sealed |
| `2Ch` | 2 | `header_check` | CRC-16/CCITT (polynomial 1021h, initial FFFFh, unreflected) of bytes 00h–2Bh |
| `2Eh` | 466 | `reserved` | Zero |

CRC-16/CCITT starts at FFFFh and uses polynomial 1021h, unreflected, over bytes 00h through 2Bh inclusive. The check field and record padding lie outside that range. The library caps the allocation mark at 65,535 records even though the stored mark is 32 bits.

## Catalog entries

| Offset | Size | Field | Description |
|---:|---:|---|---|
| `00h` | 48 | `name` | Name bytes, zero-padded; not NUL-terminated at full length |
| `30h` | 4 | `start_record` | First allocation record |
| `34h` | 4 | `allocated_records` | Reserved capacity |
| `38h` | 4 | `used_bytes` | Logical byte size |
| `3Ch` | 1 | `name_length` | 1–48 |
| `3Dh` | 1 | `flags` | Zero |
| `3Eh` | 2 | `reserved` | Zero |

Eight entries fit in one record. For catalog index i, the record is start + floor(i / 8) and the byte offset is 64 × (i modulo 8). The count determines the live entries. Sort by unsigned name bytes, with a proper prefix first. Names contain 1–48 non-NUL bytes and are unique. A slash inside a key is a literal byte. Only an export tool interprets a key as a path.

A resource extent excludes the header, catalogs and other live resources. Its used length in bytes cannot exceed 512 times its allocated record count. Reads stop at used length even if spare capacity remains. The allocation mark advances for new and relocated extents. Compaction recovers abandoned space.

## Mutable and sealed layouts

```text
fresh mutable: [0 header A selected][1 catalog A][2 catalog B][3 ... allocations]
sealed:        [0 sealed header][contiguous payload extents ...][sorted catalog]
```

For a mutable file both catalog areas have capacity, lie below the allocation mark and do not overlap. The selected area must fit the live count. A growing inactive area may move to appended storage. For sealed output B start/length, active selector and generation are zero. The builder reserves an invalid header, writes resources and the sorted catalog, syncs, then writes and syncs the final header. Empty resources still receive a record.

## Commit order and failure semantics

1. Write or update the payload and request sync.
2. Write the working catalog to the inactive area and sync it.
3. Write record zero selecting that area and sync the header.
4. Publish clean metadata to the live library state.

The header selects the visible catalog. Payload updates can already be visible through the preceding catalog when they overwrite an existing extent. Header sync can fail after the selector reached storage. The CRC detects many damaged headers but supplies neither a redundant header nor a guarantee of sector atomicity. Reopen and verify when the outcome is uncertain.

## Admission and verification

Open checks format identity, header check, flags, allocation mark, catalog geometry, selected count/capacity and sealed versus mutable shape. Full verification also checks reserved bytes, name padding, sort order, uniqueness, physical lengths and overlaps among live extents. It uses a windowed bitmap so verification memory stays bounded. A successful metadata lookup only establishes that the requested entry was found.

Compaction builds a separate file and uses rename steps to replace the original. A failed copy, rename or final recovery-file unlink can leave externally visible effects. Adapter semantics determine what sync and rename mean on the underlying storage. For reader, loader and recovery behavior see the [KRES SDK](kres-sdk.md).
