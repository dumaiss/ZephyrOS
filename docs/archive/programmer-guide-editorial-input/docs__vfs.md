# Namespace, handles and providers

## 1. Purpose and scope

This owns nucleus namespace routing and process handle/CWD lifetime. [Filesystem](filesystem.md) explains the application view. Public records and C contracts live in [object ABI](../abi/kos/object.h), [filesystem ABI](../abi/kos/fs.h) and [SDK IPC](../user/sdk/include/kos/ipc.h).

## 2. Architectural context

Names route through three roots: `/dev` for typed publications, `/system` for immutable recovery FILE objects, and `/fs` for the installed filesystem provider. Root/grouping enumeration does not necessarily produce a bindable object. Relative names resolve against process CWD before routing.

## 3. Components and responsibilities

The router chooses providers; device code installs publications/groupings; the system provider serves ROMFS cursors; filesystem mediation owns provider object ids and CWD; the handle table associates owner/number/type/endpoint/object/flags. Fixed workspace permits serialized path normalization while cold router bodies run.

## 4. Interfaces and contracts

`bind` returns an opaque process-owned handle plus actual protocol type. A handle is not a physical page, provider object id or endpoint index. CALL validates handle/structural arguments, then forwards protocol status under the [register ABI](abi.md). UNBIND performs local release; ignored provider cleanup does not make release atomic.

Paths contain 1–127 non-NUL bytes. Canonicalization handles separators, relative CWD and dot components under [path implementation](../kernel/vfs/path.c). Enumeration uses a caller-owned cookie/output array and may advance/copy some records before an error. [Protocol definitions](../abi/kos/protocol.h) own provider operations.

## 5. Data and memory model

The shared fixed handle pool has per-process numbers: standard stdout/stdin are 1/2, ordinary binds begin at 3. Rows retain owner, protocol and provider identity; identical numbers in different processes are different handles. CWD has one canonical-path slot for each active execution-depth owner.

A child receives a copied CWD and fresh console bindings, not inherited FILE cursors or arbitrary parent handles. Standard binding can be absent/partial if no console or capacity is available. Serialized fixed path/workspace data must remain valid through each routing/provider call.

## 6. Operation and lifecycle

Boot validates ROMFS, clears filesystem/namespace state and installs the in-process recovery FILE endpoint before publications/drivers complete setup. Bind normalizes/resolves the path, acquires any provider object and allocates the process handle. Unbind invokes provider release where required, removes the handle's event state and clears its local row.

Process exit releases handles first, then residual subscriptions and CWD. Parent handles/CWD survive synchronous child execution. `/system` cursor state is nucleus-owned per bound handle; `/fs` FILE/DIR ids refer to the external provider's table. Device exclusive flags belong to handle rows and govern conflicts/release notification.

## 7. Invariants and constraints

Do not retain normalized-workspace pointers across workspace release or another operation. Driver calls must preserve stable metadata across cold-set remaps. Provider object ids, descriptors and temporary spans have their own shorter lifetimes. Fixed handle memo hits recheck owner/number/endpoint; a cached pointer does not establish permanent identity.

## 8. Errors, cleanup and recovery

Unknown routes, absent filesystem endpoint, wrong object kinds and read-only recovery operations return their specific source-defined errors. Prior provider allocations/output can precede a later failure; release paths often discard provider status while clearing local ownership.

The enumeration capacity helper uses 16-bit subtraction and relies on caller admission of at least one whole record. Component/path helpers and provider seek arithmetic have separately recorded representability limits; a native caller must obey the complete public contract rather than infer arbitrary-pointer protection. Recovery enumeration treats a lower entry refusal as completion, so zero records is not a universal proof of error-free media.

## 9. Performance and resource constraints

Handles, CWD slots, publications, descriptors and workspace are finite independent resources. One synchronous chain obeys execution-depth bounds. IPC descriptors cap a single captured buffer at 4096 bytes; application stream libraries split larger operations. The namespace does not promise a reentrant or concurrent filesystem engine.

## 10. Implementation map

| Source | Responsibility |
|---|---|
| [Router](../kernel/vfs/router.c) | Root routing, enumeration, provider calls |
| [Path normalization](../kernel/vfs/path.c), [workspace](../kernel/vfs/workspace.c) | Canonical paths and serialized stable storage |
| [Handle/CWD lifecycle](../kernel/vfs/handles.c) | Process owner rows, startup and release |
| [Device provider](../kernel/vfs/dev.c) | Publications, grouping and exclusive ownership |
| [Filesystem mediation](../kernel/vfs/fs.c) | Provider FILE/DIR/metadata operations |
| [System provider](../kernel/vfs/system.c) | Read-only recovery cursor service |
| [Object syscall](../kernel/syscall/object.c) | Low-window validation and result channels |

## 11. Validation and acceptance evidence

[Service/VFS review](validation/2026-12-04-docs-services-drivers.md), [SDK review](validation/2026-12-04-docs-sdk-abi.md) and [architecture review](validation/2026-12-04-docs-architecture.md) trace current lifetime/error paths. No fresh provider test or hardware result is implied; board validation remains PENDING.

## 12. Related documentation

[Architecture](architecture.md) · [Files](filesystem.md) · [Devices](devices.md) · [ROMFS](romfs-format.md) · [Native ABI](abi.md)
