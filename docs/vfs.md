# Namespace, handles and providers

## The namespace

This owns nucleus namespace routing and process handle/CWD lifetime. [Filesystem](filesystem.md) explains the application view. Public records and C contracts live in [object ABI](../abi/kos/object.h), [filesystem ABI](../abi/kos/fs.h) and [SDK IPC](../user/sdk/include/kos/ipc.h).

An application should not have to know whether the bytes it wants reside in the recovery ROM or on the SD card, nor which physical device implements its console. KonaOS provides a single naming and binding mechanism for these otherwise unrelated resources. The namespace gives the application a way to find a provider; the protocol and handle give it a way to continue working with the object after that initial lookup.

This is deliberately not a promise that every name denotes a conventional file. A keyboard, a console and a file can all be bound by name, but the operations accepted by those objects differ. The type returned by BIND is part of the contract. An application must not send file commands to a device merely because it obtained the device through the same namespace.

The nucleus manages naming, process ownership and routing. It leaves file allocation, device state, directory interpretation and operation-specific semantics to the relevant provider. This separation keeps the namespace independent of the physical storage or peripheral configuration.

## Root routes

Names route through three roots: `/dev` for typed publications, `/system` for immutable recovery FILE objects, and `/fs` for the installed filesystem provider. Root/grouping enumeration does not necessarily produce a bindable object. Relative names resolve against process CWD before routing.

The root is a logical construction of the nucleus, not the root directory of the SD card. In particular, a working external filesystem is not a prerequisite for the system namespace to exist.

```text
 /
 +-- system/    nucleus ROMFS provider --> immutable recovery entries
 +-- fs/        external FS provider  --> IOC-FAT files/directories
 +-- dev/       publication registry  --> typed driver endpoints
     +-- input/
     +-- serial/
     +-- video
     ...
```

The routing decision consumes the provider prefix. A path below `/fs` is interpreted according to the selected filesystem provider; a device path identifies a publication; a recovery path identifies an entry in the ROM store. The namespace's grouping nodes can be enumerated without pretending that each grouping has an open file cursor. This lets software discover a machine's configured devices and storage roots using the same basic name operations.

## Provider responsibilities

The router chooses providers; device code installs publications/groupings; the system provider serves ROMFS cursors; filesystem mediation owns provider object ids and CWD; the handle table associates owner/number/type/endpoint/object/flags. Fixed workspace permits serialized path normalization while cold router bodies run.

## Paths and bindings

`bind` returns an opaque process-owned handle plus actual protocol type. A handle is not a physical page, provider object id or endpoint index. CALL validates handle/structural arguments, then forwards protocol status under the [register ABI](abi.md). UNBIND performs local release; ignored provider cleanup does not make release atomic.

Paths contain 1–127 non-NUL bytes. Canonicalization handles separators, relative CWD and dot components under [path implementation](../kernel/vfs/path.c). Enumeration uses a caller-owned cookie/output array and may advance/copy some records before an error. [Protocol definitions](../abi/kos/protocol.h) own provider operations.

### Names and instances have different lifetimes

Resolving a path answers the question "which object or provider does this name refer to now?" A binding establishes an instance with a lifetime: a file cursor, a device claim or another provider-specific object. Once the binding exists, the application uses a local handle to refer to that instance. In a file read there is no reason to normalize the original path again; the provider already knows the file associated with its cursor.

```text
 /fs/ART/FRAME.KIM
        |
        v
 canonical name --> root route --> provider OPEN
                                       |
                                       v
                             provider instance identity
                                       |
 handle row: owner / number / protocol / endpoint / object / flags
                                       |
                           CALL READ uses this row
```

These identities must not be collapsed into one integer. An endpoint identifies executable dispatch code, an object identifies its provider-side instance, and a handle identifies a process's binding. The same endpoint can implement many objects. The same numerical handle can be in use simultaneously in a parent and a child, but resolves to different rows. Unbinding releases the local relationship and, where necessary, requests provider cleanup.

A namespace operation such as STAT or RENAME, by contrast, operates on a name. It does not necessarily require the caller to maintain an open FILE object for that name. This distinction is why there are both FILE and FS protocols rather than one collection of operations all taking a file cursor.

## Process handles and CWD

The shared fixed handle pool has per-process numbers: standard stdout/stdin are 1/2, ordinary binds begin at 3. Rows retain owner, protocol and provider identity; identical numbers in different processes are different handles. CWD has one canonical-path slot for each active execution-depth owner.

A child receives a copied CWD and fresh console bindings, not inherited FILE cursors or arbitrary parent handles. Standard binding can be absent/partial if no console or capacity is available. Serialized fixed path/workspace data must remain valid through each routing/provider call.

### Resolving a relative name

A shell with CWD `/fs/SONGS` can open `../ART/FRAME.KIM`. Normalization produces `/fs/ART/FRAME.KIM`. The first component chooses the filesystem provider, which receives the suffix and returns its own identity for the open file. The router records that identity in a process handle row. Subsequent reads use the row without traversing the path again. Removing a handle releases that binding. A second open can have a different cursor even when it resolves to the same path.

Root and device-group enumeration synthesize entries from registered providers and publications. A displayed grouping need not support every operation on a leaf. Enumeration keeps progress in a cookie so a small output array can be reused. Consume the count returned on each call and retain the updated cookie until enumeration ends.

### Current directories and synchronous children

The CWD is process state rather than mutable global state of the external filesystem. A relative path is normalized against that state before selecting a root provider. The namespace can therefore represent a recovery or device directory as well as an external one.

When the shell starts a child, the child begins with a copy of the shell's location. The child may change its CWD without changing the shell's saved location. It does not receive the shell's open files or device claims by virtue of having the same directory. The two computations are suspended and restored according to native execution, and their bindings belong to their respective owners. Fresh standard console handles, when available, provide ordinary input/output for the new process.

## From bind to exit

Boot validates ROMFS, clears filesystem/namespace state and installs the in-process recovery FILE endpoint before publications/drivers complete setup. Bind normalizes/resolves the path, acquires any provider object and allocates the process handle. Unbind invokes provider release where required, removes the handle's event state and clears its local row.

Process exit releases handles first, then residual subscriptions and CWD. Parent handles/CWD survive synchronous child execution. `/system` cursor state is nucleus-owned per bound handle; `/fs` FILE/DIR ids refer to the external provider's table. Device exclusive flags belong to handle rows and govern conflicts/release notification.

### Why the router needs fixed workspace

Path normalization and provider mediation require temporary memory. On Mk2, code may execute in a cold window while the provider it calls displaces that window. A path string or a saved route record that lives in the displaced set would no longer refer to the original bytes when the driver attempts to use it. Stable workspace in the fixed nucleus allows a normalized path to cross such a boundary.

The workspace is finite and serialized. A temporary pointer into it is not a new persistent path object. Code using the router must finish with that pointer before releasing the workspace or starting another operation that can reuse it. A persistent binding instead records the provider identity in the handle table, which has a different lifetime.

### Failure and namespace extensibility

Routing errors and provider errors arise at different points. A missing root or incompatible object can be rejected before entering a driver. An external file operation can fail after the path resolved and the provider began processing it. The namespace cannot turn all such operations into atomic transactions; it owns the local binding and dispatch state, not the ability to reverse storage or hardware effects.

Another filesystem provider would implement the FILE and FS operations appropriate to its media, including its own file instances and name operations. The root routing and handle mechanism need not know the new media's allocation scheme or transport. Applications using those protocols do not need to acquire a new vocabulary simply because the underlying storage implementation changes.

## Temporary and cached identities

Do not retain normalized-workspace pointers across workspace release or another operation. Driver calls must preserve stable metadata across cold-set remaps. Provider object ids, descriptors and temporary spans have their own shorter lifetimes. Fixed handle memo hits recheck owner/number/endpoint; a cached pointer does not establish permanent identity.

## Routing and enumeration failures

Unknown routes, absent filesystem endpoint, wrong object kinds and read-only recovery operations return their specific source-defined errors. Prior provider allocations/output can precede a later failure; release paths often discard provider status while clearing local ownership.

The enumeration capacity helper uses 16-bit subtraction and relies on caller admission of at least one whole record. Component/path helpers and provider seek arithmetic have separately recorded representability limits; a native caller must obey the complete public contract rather than infer arbitrary-pointer protection. Recovery enumeration treats a lower entry refusal as completion, so zero records is not a universal proof of error-free media.

## Finite tables and workspace

Handles, CWD slots, publications, descriptors and workspace are finite independent resources. One synchronous chain obeys execution-depth bounds. IPC descriptors cap a single captured buffer at 4096 bytes; application stream libraries split larger operations. The namespace does not promise a reentrant or concurrent filesystem engine.

## Implementation locator

| Source | Responsibility |
|---|---|
| [Router](../kernel/vfs/router.c) | Root routing, enumeration, provider calls |
| [Path normalization](../kernel/vfs/path.c), [workspace](../kernel/vfs/workspace.c) | Canonical paths and serialized stable storage |
| [Handle/CWD lifecycle](../kernel/vfs/handles.c) | Process owner rows, startup and release |
| [Device provider](../kernel/vfs/dev.c) | Publications, grouping and exclusive ownership |
| [Filesystem mediation](../kernel/vfs/fs.c) | Provider FILE/DIR/metadata operations |
| [System provider](../kernel/vfs/system.c) | Read-only recovery cursor service |
| [Object syscall](../kernel/syscall/object.c) | Low-window validation and result channels |

## Further reading

[Architecture](architecture.md) · [Files](filesystem.md) · [Devices](devices.md) · [ROMFS](romfs-format.md) · [Native ABI](abi.md)
