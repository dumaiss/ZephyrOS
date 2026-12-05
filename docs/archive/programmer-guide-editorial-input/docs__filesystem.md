# Application files, directories and readers

## 1. Purpose and scope

This explains supported file access and its ownership/error model. Exact flags, records and error behavior belong to [filesystem ABI](../abi/kos/fs.h), [SDK file API](../user/sdk/include/kos/fs.h), [stdio](../user/sdk/include/klibc/stdio.h) and [reader API](../user/sdk/include/kos/reader.h). [VFS](vfs.md) owns kernel routing.

## 2. Architectural context

`/system` is a flat read-only recovery namespace; `/fs` routes to IOC-FAT storage. `/dev` contains typed device objects rather than ordinary disk files. CWD and canonical paths are nucleus-managed; the provider owns its on-media objects/cursors.

## 3. Components and responsibilities

Raw SDK handles expose FILE/DIR protocol operations. Buffered stdio adds a process-local FILE pool. Readers adapt memory, handles, stdio or resources to seek/read/size callbacks. KRES adds named resource containers above files and can supply readers without changing VFS.

## 4. Interfaces and contracts

Use the public declarations for `open/read/write/seek/close`, metadata, directories and namespace mutations. Return values distinguish negative errors, positive counts and zero EOF as specified by each call. A short read/write is observable progress, not implicit completion; a read-full helper loops only according to its callback contract.

StdIO accepts r/w/a byte-stream modes with optional b suffixes; update `+` modes are not supported. FILE objects own raw handles while open. `fread/fwrite` count whole items; partially transferred final items and buffered acceptance can affect bytes even when the whole-item count is smaller. A complete `fwrite` count does not prove a later flush succeeded.

## 5. Data and memory model

The stdio pool has four slots, each with a 512-byte buffer and logical cursor/error/EOF state. FILE pointers reference these library-owned reusable slots and become invalid after close/reuse. Raw-handle adapters borrow a handle; stdio readers borrow a FILE; generic readers copy callback/context values without duplicating or closing the backing object.

Callers keep borrowed contexts, destination/source buffers and backing files alive until all readers/loaders/players forget them. Positive callback counts must not exceed the requested count and must fit the signed return representation.

## 6. Operation and lifecycle

Bind/open acquires provider state. Each raw SDK read/write issues one request and does not split an oversized buffer; stdio and explicit helpers loop over bounded requests. Successful progress advances the relevant cursor. Seek updates logical/provider positions under each wrapper's rules. Directory iteration uses its own owned handle/cookie and mutable output record. Close attempts flush/provider release then discards local state as specified, even when an error occurs.

Buffered input refills 512-byte blocks; logical position advances as consumed. Buffered output accepts bytes before pushing them. An append stream seeks to end at open according to the implementation; it does not provide a concurrent append transaction. Child execution copies CWD but creates fresh standard console handles; it does not inherit parent FILE cursors.

## 7. Invariants and constraints

Serialize library scratch and each shared file/reader cursor. Source/destination spans must be representable and remain mapped for the entire operation. A handle returned by one process cannot name an unrelated process's same numeric slot. `/system` remains immutable; cross-provider rename cannot be assumed.

## 8. Errors, cleanup and recovery

Read/write/seek/metadata errors can follow partial effects. In particular, buffered output push retains its original full dirty buffer/count after a later failed write, even if a prefix already reached the provider: retry can resend the prefix. `fclose` clears its slot despite flush/close error. Console buffering has its own discard/short-result limitations.

IOCFAT seek adds an offset in 32-bit arithmetic without a general overflow guard; caller range restrictions matter. Readers do not manufacture independent cursors. Successful local cleanup does not prove storage durability, physical media health or acknowledged release.

## 9. Performance and resource constraints

Descriptor requests are bounded at 4096 bytes; buffered stdio uses 512-byte blocks. Four FILE slots, provider FILE/DIR tables and process handles can exhaust independently. Larger file offsets do not make a single target count or mapped memory span larger than its 16-bit representation.

## 10. Implementation map

[Raw FILE wrappers](../user/sdk/src/fs.c) · [StdIO pool/refill/push](../user/sdk/src/stdio.c) · [Buffered reads](../user/sdk/src/fread.c) · [Buffered writes](../user/sdk/src/fwrite.c) · [Seek](../user/sdk/src/fseek.c) · [Readers](../user/sdk/src/reader.c) · [Handle reader](../user/sdk/src/reader_handle.c) · [StdIO reader](../user/sdk/src/reader_stdio.c) · [IOCFAT provider](../drivers/iocfat/iocfat.c)

## 11. Validation and acceptance evidence

[SDK/reader review](validation/2026-12-04-docs-sdk-abi.md), [provider review](validation/2026-12-04-docs-services-drivers.md) and [architecture review](validation/2026-12-04-docs-architecture.md) establish current semantics. This explanation contains no new compiled sample or media acceptance result. Physical board validation remains PENDING.

## 12. Related documentation

[SDK](sdk.md) · [VFS](vfs.md) · [KRES](kres-sdk-design.md) · [ROMFS](romfs-format.md) · [Audio reader lifetimes](snd-sdk.md)
