# KRES containers and resource lifetime

## Working with named resources

KRES stores named binary resources in record-based containers and provides portable core I/O, mutation, verification, caching and staged loading. [kres.h](../user/sdk/include/kos/kres.h) and [the KonaOS adapter](../user/sdk/include/kos/kres_konaos.h) own public contracts. [The private layout header](../user/sdk/kres/src/kres_layout.h) owns on-disk offsets.

An application can have hundreds of logically independent assets without needing hundreds of simultaneous filesystem objects. An illustrated adventure might have a picture, a room description, a hotspot table and several sounds for each location. A compiler workspace might have source modules, intermediate representations and diagnostics. Keeping every such object in a separate file makes distribution inconvenient and forces the target to open, close and resolve names repeatedly through a storage provider with finite open-file capacity.

KRES takes the WAD-style approach: package these logical objects into an ordinary backing file, and let a user-space library locate each one by name. It does not extend the operating system's namespace, install a filesystem driver or add another on-media allocation layer to the nucleus. The application still opens a file through the usual SDK; the library interprets ranges of that file as independently named resources.

```text
 application: picture / sound / text / program resource
                         |
                       libkres
                 names, catalog, cursors
                  allocation and commit
                         |
                 ordinary backing file
                         |
               SDK FILE / VFS / provider
                         |
                      storage
```

A KRES container is therefore a packaging and resource-management abstraction. A resource has a logical length, a byte cursor and one contiguous allocation of backing-file records. It is not a miniature filesystem node with its own permissions, parent directory or chain of extents. Keeping that model narrow makes resource lookup and transfers tractable on the target and lets host utilities share the same portable format and core.

### Flat names and logical cursors

Names are flat keys in the catalog. The application can choose a convention that looks hierarchical, for example:

```text
rooms/house/west.image
rooms/house/west.hotspots
music/forest.ztr
```

The slash is an ordinary name byte, not a directory separator interpreted by KRES. There is no implicit creation of a parent object and no traversal of directory entries. The application owns the meaning of its naming convention. The exact byte comparison, length and validity rules are in the [format specification](kres-format.md).

A resource descriptor translates its logical offset to the backing file's record allocation. Multiple descriptors may refer to different resources in one open container without consuming a separate OS file handle for each. They have independent logical cursors, but operations still serialize access to the backing file and core scratch. This distinction is important for a player and a renderer sharing one asset container: they can keep their own resource positions, but must not treat the underlying seek/read sequence as concurrently reentrant.

## Adapters and backing files

The portable core uses an installed callback adapter and borrowed context. Host and native adapters share container logic while differing in allocation, seek/read/count and filesystem semantics. KRES is above FILE/reader APIs; it is not a VFS provider or a concurrent filesystem.

The core's portability comes from placing the platform-specific work behind adapters. It needs to read and write bounded byte ranges, move the backing cursor, synchronize storage and perform the file operations required by maintenance. The host can satisfy those requests using its filesystem and heap. The native adapter uses the SDK's FILE interface and can put larger metadata working sets into XMEM.

The same container and catalog semantics apply on both platforms. The differences in adapter capacities and failure behavior are real, however: a file format that admits a large catalog does not imply a native program has enough memory to load the entire working catalog, and the host's file-replacement semantics cannot simply be assumed on the target. The adapter contract is part of the reliability of the core operations.

## Core, cache and staged loaders

Core record/header/catalog code parses metadata, lookup/read code exposes resources, mutation code maintains a working catalog, verify checks full structure, builder creates sealed output and compaction swaps files. Memory/XMEM catalog backends supply sorted working storage and sealed lookup caches. Load descriptors integrate bounded windows with native prepared views.

### Resources, capacity and the catalog

KRES organizes storage in 512-byte records. Each live catalog entry names an extent by its starting record and allocated record count, and separately records the number of logical bytes used. The distinction between allocated capacity and logical size allows an editor to grow a resource within its existing allocation without relocating adjacent resources.

```text
 one catalog entry
   name:        scene
   start:       r
   capacity:    three records = 1536 bytes
   used:        900 bytes

 extent:       [ 512 used ][ 388 used | 124 spare ][ 512 spare ]
                <------- logical resource -------> 
                <------------ allocation --------------------->
```

The bytes after the used extent do not become readable data merely because they belong to the allocation. A resource read stops at its logical end. A resource can be shrunk without necessarily releasing its spare capacity, and a later explicit growth operation can expose additional bytes according to the mutation contract.

The sorted catalog is the link between the flat name and its storage. Moving an entry within the catalog does not mean that the corresponding resource bytes have moved. Conversely, relocating a resource changes its extent without necessarily changing its name. Resource descriptors and cached lookup metadata therefore have to account for catalog changes; a stale entry index alone is not a durable identity.

## Container admission

An open container supplies named entries and checks the catalog geometry. Use `kres_verify` for full structural verification, including live overlaps. Use the [KRES format](kres-format.md) for offsets, record encoding, CRC coverage and commit order.

### Mutable and sealed containers

There are two storage layouts for different phases of an application's lifecycle. A mutable container is intended for editing. It has working catalog state and alternate committed catalog areas. It can reserve extra capacity for a resource that is expected to grow. A sealed container is prepared as a read-only distribution artifact: resources are packed into their final extents and the catalog is appended after them. There is no need to maintain an inactive mutable catalog for a container that will not be edited in place.

```text
 Mutable (schematic)
 [header][catalog A][catalog B][resource][spare][abandoned][resource]...
     | active catalog selection; allocation mark moves as new extents are reserved

 Sealed (schematic)
 [header][resource 1][resource 2] ... [resource N][sorted catalog]
```

Both layouts expose the same basic resource abstraction to a reader. A game can use a mutable container during asset preparation and ship a sealed container without changing the decoder that consumes the resources. A sealed file is rebuilt if its contents must change. This is a useful distinction from general-purpose file archives: sealing is a layout and mutability decision, not compression of the resource payload.

Opening a container establishes enough metadata to work with its catalog, but it is not synonymous with proving every resource extent is valid and disjoint. Full verification is a separate operation. In particular, untrusted or externally generated containers should be verified before use; a plausible header and directory do not prove absence of overlaps or that every application-specific asset is correctly encoded.

## Catalog storage and descriptor lifetimes

One installed borrowed adapter/context and one shared 512-byte scratch buffer serialize core operations. Plain install clears cache but does not clear mutation/catalog hooks; install only while quiescent. Container/resource/iterator/load structs are caller-owned descriptors borrowing a stable open container; logical resource close only clears its open flag.

Mutable catalogs use host heap or two XMEM stores. Each XMEM store supports up to sixteen 16 KiB chunks, 256 entries each; the first chunk starts at 2 KiB and grows by allocation/copy before replacement. Sealed lookup cache packs names to longest-name+9 bytes and adds 16-bit linear-probe slots. Target pointer/index/mask limits prevent a general full-format-count cache guarantee.

### Working catalogs and lookup caches

A writable container needs a catalog that can be edited before the next committed version is published. Inserting a name at its sorted position, deleting an entry or relocating an extent changes that working set. The target cannot reserve primary-address-space storage for every possible catalog size. Instead the mutable catalog backend grows in XMEM chunks. A small container can begin with a small store and obtain more space only as its catalog requires it.

The sealed lookup cache addresses another problem. A read-only application may repeatedly look up names in a large catalog. It need not acquire mutation machinery just to read those resources. A cache can trade extended or ordinary memory for faster lookup while the underlying sorted catalog remains the authoritative file representation. It does not change the format's naming semantics.

The file's representable entry count, the working catalog's allocated storage and the cache's indexing limits are independent ceilings. A host utility may have enough heap to process a container that the target cannot admit into its mutable store or accelerated lookup cache. That is not evidence that the file is malformed. It is a reason to choose the appropriate host/native workflow and distinguish format validity from runtime capacity.

Descriptor lifetime is equally important. A resource descriptor borrows an open container, and the container borrows its adapter/context. A resource iterator or staged load may in turn borrow those objects. Keep all the predecessors alive until the last dependent operation has finished. Copying a descriptor does not duplicate the underlying file or create another independently owned container.

## Reading, changing and staging resources

Read resolves catalog entries and advances resource cursors; seek may pass EOF, while write refuses a cursor beyond used EOF. Lookup failures can collapse to `ENOENT`. A resource opened from a writable container can remain writable regardless of get flags; caller policy must follow the actual header contract.

Mutation writes payload in place. Flush orders payload sync, inactive catalog write/sync, selecting header write/sync and publication of clean local metadata. This is ordered metadata commit, not payload rollback or unconditional power-loss durability. Relocation reserves destination space before copying, with partial effects possible before final catalog store.

A loader seeks each step, opens/clips a destination window, loops bounded positive short reads, attempts CLOSE, then advances progress only after successful reads. KEEP retains a closed prepared descriptor at completion. A separate xload show operation activates it; caller closes a shown view before stepping/canceling. Cancel attempts RELEASE and clears progress even if release fails.

The sealed builder starts with an invalid header, writes resources (even empty entries receive a record), appends sorted catalog and syncs before final sealed header/sync. Compaction builds a temporary, renames original to recovery, promotes temporary, then unlinks recovery.

### Allocation, growth and abandoned extents

A mutable container does not need a general free-space allocator. New resource capacity can be appended at the allocation mark. An update within an existing capacity modifies that resource in place. When capacity is insufficient, KRES reserves a larger extent, copies the existing bytes and eventually publishes the new location through the catalog. The former extent becomes abandoned rather than being reused immediately.

For example, suppose resource A occupies records 20–21, with B in records 22–23. A now needs three records. Moving B to enlarge A in place would turn one resource edit into a cascade of unrelated moves. KRES instead allocates a new extent after the current allocation mark, copies A and updates its working catalog entry.

```text
 before:  ... [A A][B B] ... allocation mark
 after:   ... [old A][B B] ... [new A A A] ... new allocation mark
                     ^ B is untouched
 catalog A: old start, old capacity -> new start, new capacity
```

Deletion likewise removes the live catalog reference; the old bytes need not be immediately reclaimed. This deliberately makes ordinary allocation simple and predictable at the cost of abandoned space accumulating over an editing session. Reclaiming that space is a separate maintenance operation, not a hidden consequence of an ordinary resource write.

Because updates to existing allocations are in place, it is essential to distinguish the metadata transaction from payload modifications. Selecting an older catalog does not roll back bytes that were overwritten at an extent still named by that catalog.

### The mutable commit sequence

A flush publishes the working catalog as the next committed version. The currently selected catalog must not be overwritten while a new catalog is being assembled, since the header may still refer to it. The alternate area allows the system to prepare the replacement first. If that area does not have sufficient capacity, its replacement extent is allocated at the mark rather than overwriting the active area.

```text
 before: header --> catalog A (active)
                    catalog B (inactive)

 1. write/sync payload changes
 2. write/sync new catalog B (relocate inactive area if needed)
 3. write/sync header selecting B
 4. publish clean local metadata

 after:  header --> catalog B (active)
                    catalog A (inactive)
```

The ordering ensures that the selecting header is not intentionally published before the new catalog has been written and synchronized. Until the header is changed, the previous catalog remains the one named by the old metadata. A failed header sync is not proof that the new header was never written. Nor can the library promise that the physical medium honors every assumption behind synchronization or atomically stores the selecting header. The committed metadata sequence is an ordering discipline, not a journal, a general transaction system or a guarantee of recovery after every conceivable power loss.

This tradeoff suits a resource editor that changes a working catalog and commits it at explicit boundaries. It avoids publishing a catalog change for every individual payload write, while preserving a clear point at which the application must check for errors. For critical project data retain independent backups; flush and close results must be interpreted under the actual adapter guarantees.

### Compaction and sealing

Compaction rebuilds the live catalog and resource extents into another backing file. It can preserve reserved capacity, pack tightly or produce sealed output according to the selected operation. Unlike a normal update, it has to read and copy the live resource set; it is therefore naturally a maintenance workflow and can consume both source and destination file contexts as well as temporary storage space.

```text
 old:  [header][catalogs][A][abandoned][B][abandoned][C]...
 new:  [header][catalogs][A][B][C]...
                  copy only live entries
```

The target's rename sequence preserves an intermediate recovery name while attempting to promote the temporary file. This is useful for recovery but not equivalent to a guaranteed atomic replacement. The actual short-read and rename failure cases described below limit what can be promised about the result. Validate a replacement before relying on it and retain a recoverable source copy when a compaction matters.

A sealed builder similarly separates writing resource data from publishing valid metadata. It begins with an invalid header, appends resource extents and the final sorted catalog, synchronizes, and then writes the header that makes the completed container recognizable. The header-last order is meaningful even when the resource count was not known at the start. It permits a host asset pipeline to stream the resources and construct the final directory once it knows the contents.

### Loading into the mapped memory model

A resource can be much larger than the logical zone available to the application. Staged loading turns that into a sequence of bounded operations. The destination object owns the complete allocation, while a view exposes the portion that the next I/O request can reach. The loader tracks a logical progress offset independent of the temporary pointer returned by the mapping layer.

```text
 KRES resource: [........... logical byte range ...........]
                   | step at offset
                   v
 reader --> bounded copy --> open DATA view --> XMEM object pages
                                |
                         close before next step
```

The usable view span can be shorter than the requested amount, particularly if the current object offset is not page-aligned. The loader must respect the actual span, advance only according to completed progress and avoid keeping the pointer beyond the view's lifetime. Retaining a closed prepared descriptor with KEEP reduces setup for the next consumer; opening it later is still a separate action. A decoder or renderer receiving the pointer must finish with it before the caller closes or replaces that view.

### Loading a resource that spans a window

A picture viewer can keep one container and one resource descriptor open for the whole image. For each step, select the next resource offset and request the space left in the destination zone. Use the span returned by preparation, which can end at either the zone boundary or the end of the object. Finish the bounded reads before closing that view. Advance the application cursor after a successful step. A failed step can have copied a prefix at the same offset.

KEEP lets a finished load retain its prepared descriptor. Show it while a renderer needs its pointer, close the shown view, then release the descriptor and object. Close the resource before its container and keep the adapter context alive through both closes. Two copied descriptors borrowing one container cannot release that container independently.

### A practical asset-packaging workflow

On the host, prepare the mode-specific image data and the encoded music streams, choose a stable naming convention and build a sealed container. Verify its structure and, separately, the application formats carried by the resources. The container cannot know that an entry named with a music suffix is valid ZTR or that a particular image fits the viewer's mode.

On the target, open the container once, obtain a resource descriptor for an image and use a staged loader or bounded reads to supply libgfx. A sound player can use a reader over a separate music resource in that same container. The readers retain independent logical positions but depend on the same backing object, so foreground accesses must remain serialized. Close the sound reader/player and any image views before closing the container. The architecture avoids opening a new physical file for every logical asset without requiring a new filesystem or a special kernel service.

## Serialization and ownership

Borrowed containers/backends/contexts remain alive and unmoved through every descriptor. No outstanding-descriptor registry atomically invalidates copies on container close. Independent resource descriptors are not automatically coherent after relocation/deletion; epoch/start relookup repairs only the cases the implementation covers.

Adapters must report bounded counts, preserve required scratch/windows and provide their actual sync/rename semantics. Native read splits/caps individual SDK requests at 4096 bytes while core loops continue short reads. Native write forwards one request, so arbitrary large writes inherit descriptor refusal. Closing a shown activation is distinct from releasing a prepared descriptor.

## Partial effects and recovery

Errors can leave payload bytes, file size, capacity growth, append marks or descriptor/catalog fields changed. Header sync may fail after the selecting header was written. Container close attempts flush/close/store release, ignores secondary errors and clears opened state; it does not certify storage cleanup.

Loader read failure can modify destination bytes without advancing progress; retry repeats that whole step. CLOSE/END/RELEASE errors are ignored. XMEM store release can discard metadata despite `xfree` refusal. Native adapter close discards its slot even on failure; seek accepts any nonnegative returned position. Native swap names truncate and can collide, especially short extensions.

Compaction suppresses negative iterator termination. A zero short read in sealed copy can abort yet return zero, allowing the outer swap; nonzero short results remain positive. Remaining lengths narrowed before the 512-byte clamp can become zero at 65536 multiples; zero-count host writes can leave zero-fill loops without progress. Final recovery unlink can fail after replacement; attempted recovery rename failure is ignored. These branches prevent unconditional complete-copy/crash-safe claims.

## Container and target capacities

Record/name capacities are format limits; RAM/XMEM caches and signed target counts impose tighter runtime limits. Full overlap verification uses a 4096-record bitmap window in shared scratch plus a separate record cache. xget caps returned bytes by caller max and 32767. No universal catalog scale, atomic-compaction or throughput guarantee follows from format maxima.

## Implementation locator

| Source | Responsibility |
|---|---|
| [Layout](../user/sdk/kres/src/kres_layout.h), [records](../user/sdk/kres/src/kres_records.c), [verify](../user/sdk/kres/src/kres_verify.c) | Binary and structural admission |
| [Read](../user/sdk/kres/src/kres_read.c), [mutation](../user/sdk/kres/src/kres_mut.c) | Resource cursors, working catalog and commit |
| [Load](../user/sdk/kres/src/kres_load.c), [XMEM windows](../user/sdk/kres/konaos/kres_xmem.c) | Step progress and prepared/active views |
| [Native adapter](../user/sdk/kres/konaos/kres_adapter.c), [mutable adapter](../user/sdk/kres/konaos/kres_adapter_mut.c) | FILE slots and filesystem names |
| [XMEM catalog](../user/sdk/kres/konaos/kres_cache_xmem.c), [sealed cache](../user/sdk/kres/src/kres_catalog.c) | Storage growth and lookup publication |
| [Builder](../user/sdk/kres/src/kres_build.c), [compaction](../user/sdk/kres/src/kres_compact.c) | Ordered output and file replacement |
| [Host CLI/adapter](../tools/kres/main.c) | Host callbacks and command dispatch |

## Further reading

[Files/readers](filesystem.md) · [SDK](sdk.md) · [Memory/views](memory.md) · [Graphics](gfx-sdk.md) · [Audio](snd-sdk.md)
