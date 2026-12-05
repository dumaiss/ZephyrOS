# Documentation structure

## Authority and navigation

Documentation must explain the system at four distinct levels.

| Layer | Purpose | Authoritative home |
|---|---|---|
| Public API contracts | What callers can rely upon | Public headers |
| Implementation documentation | What routines do, how they work and what they must preserve | Source files |
| Architecture documentation | How subsystems are organized and interact | Architecture Markdown |
| Developer documentation | How to build, use, extend and debug the system | Guides, tutorials and examples |

Source walkthrough policy is defined in [STYLE](STYLE.md#in-source-walkthroughs).

Architecture documents may include high-level sequences showing interactions among subsystems. They must not duplicate the implementation walkthroughs already embedded in individual functions.

Avoid documenting the same behavior independently in multiple places.

Prefer a single authoritative definition with cross-references.

Documentation quality is measured by accuracy, usefulness and comprehensibility—not comment volume or the number of Markdown files.

## Architecture form

Architecture documents describe subsystem design, interfaces, responsibilities and invariants.

They do not provide line-by-line source walkthroughs.

All authoritative subsystem documents should follow this standard structure:

```markdown
# Subsystem name

## 1. Purpose and scope
## 2. Architectural context
## 3. Components and responsibilities
## 4. Interfaces and contracts
## 5. Data and memory model
## 6. Operation and lifecycle
## 7. Invariants and constraints
## 8. Errors, cleanup and recovery
## 9. Performance and resource constraints
## 10. Implementation map
## 11. Validation and acceptance evidence
## 12. Related documentation
```

Sections may be omitted when demonstrably inapplicable, but the overall ordering and terminology should remain consistent.

### Required characteristics

**Authoritative ownership**

Every important architectural fact must have one authoritative home.

Examples:

- Memory model and physical/logical mapping.
- Executable binary format.
- Public syscall ABI.
- Driver lifecycle.
- XMEM object/view semantics.
- Resource container format.
- Real-time interrupt constraints.

Other documents should link to these definitions rather than maintain independent, potentially contradictory versions.

**Implementation accuracy**

Every architectural mechanism must be traceable to actual implementation files, entry points and contracts.

**Invariants**

Clearly identify assumptions that must remain true, especially:

- Mapping availability during transitions.
- Stack ownership and reserved boundaries.
- Interrupt/NMI behavior.
- Resource lifetime and cleanup.
- ABI and driver-table stability.
- Physical address identity.
- Timing and memory-budget contracts.

**Diagrams**

Use Mermaid where it materially clarifies:

- Component relationships.
- State transitions.
- Memory mappings.
- Cross-subsystem execution.
- Ownership and lifetime.

Diagrams must reflect implemented behavior.

**Status**

Separate:

- Implemented behavior.
- Known limitations.
- Proposed future behavior.

Never describe planned features as active architecture.

**History**

Do not describe Mk2 as an exception to Mk1.

Historical design and validation material remains in Git and immutable records, not in authoritative current architecture descriptions.

## Developer categories and audiences

Maintain distinct developer-facing categories.

### API reference

Precise, implementation-backed contracts for public interfaces.

### Architecture explanation

Why the system is organized as it is, its subsystems and invariants.

### How-to guides

Instructions for completing specific practical tasks.

### Tutorials

Progressive, reproducible introductions for developers unfamiliar with KonaOS.

These categories must remain distinct.

### Required audiences

**Application developers**

Document SDK installation, native executables, memory management, graphics, audio, input, resources, packaging and debugging.

Application developers should not have to understand kernel mapping internals to use the SDK.

**Driver developers**

Document driver APIs, services, IPC, hardware ownership, page mapping, interrupt registration, initialization, failure behavior and cleanup.

**Kernel developers**

Document nucleus organization, memory mapping, processes, syscall gates, common/fixed/cold residency, interrupts, build rules and validation.

Provide practical guides for locating, modifying, testing and debugging subsystems.

Examples must come from the supported Mk2 platform.

Do not treat retired or nonfunctional experiments as supported examples.

## Reconciliation

Inspect all active Markdown and README files in the repository.

Identify:

- Obsolete Mk1 terminology and architecture.
- Incorrect memory maps.
- Stale interfaces or function names.
- Incorrect executable/ABI descriptions.
- Duplicated specifications.
- Conflicting API semantics.
- Invalid source links.
- Outdated build instructions.
- Unimplemented features described as working.
- Historical explanations incorrectly presented as current design.
- Missing architectural invariants.
- Unsupported developer workflows.

The documentation campaign must systematically reconcile these files against current Mk2 implementation.

Avoid deleting useful conceptual explanations merely because they are old. Rewrite them to reflect the current architecture when the concept is still relevant.

Immutable historical validation records are excluded.

The final active documentation must have no contradictory authoritative claims.

## Directory and navigation

Create a coherent structure allowing developers to navigate from general concepts to detailed contracts.

The structure must clearly separate:

- Architecture.
- API reference.
- Developer guides.
- Tutorials.
- Tools and build system.
- Source-code documentation conventions.
- Validation and debugging.

Avoid unnecessary duplication or proliferation of tiny documents.

Prefer useful, cohesive subsystem documentation with stable relative links.

The top-level README must provide clear entry points for application, driver and kernel developers.

Preserve established public documentation paths where practical.

In particular, the existing KonaOS Programmer's Guide should eventually be replaced with the Mk2 version at its established path, using the appropriate document-generation and validation workflow.

Do not generate the final Programmer's Guide before its underlying references have been reconciled.

## Fact ownership

| Fact | Authoritative documentation home | Source checks |
|---|---|---|
| Public C API | declaration in public header | definition, callers, native tests |
| Private algorithm | definition in source | actual branches, cleanup and callers |
| Physical/logical memory, DAT, stacks, residency | docs/memory.md | platform private memory.*, residency-mk2.json, linked map |
| OS component boundaries | docs/architecture.md | boot/kernel/driver graph |
| Syscall numbers/register convention | abi/kos/*.h plus docs/abi.md for register ABI | syscall gate and dispatcher |
| EXE bytes | formats/include/exe.h plus docs/exe-format.md | exec.c, exepack, generated manifests |
| Driver lifecycle and callbacks | drivers/include/driver.h plus docs/module-format.md | loader and IPC, module format header |
| Device services | abi/kos/protocol.h and relevant public records; docs/devices.md explanation | driver dispatch tables |
| XMEM objects/views/activations | public ABI/SDK headers; docs/memory.md lifecycle | syscall/xmem.c, memory/mk2/view* |
| Filesystems/namespace | docs/vfs.md and docs/filesystem.md distinct kernel/application roles | vfs, romfs, IOC-FAT |
| ROM recovery container | formats/include/romfs.h and docs/romfs-format.md | reader/packer |
| KRES format/library | public KRES headers and docs/kres-sdk-design.md | core, KonaOS adapter, packer |
| Real-time constraints | abi/kos/rt.h; docs/memory.md invariant section | rt, NMI entry, accepted R1 evidence |
| SDK workflows | docs/sdk.md; focused gfx/snd/tui guides | mk/kos.mk, sdkpack, examples |
| Build/debug tools | cohesive docs/development.md (planned) | Makefile, tools, tests/simcore |



Markdown links to header contracts rather than maintaining competing error or
field tables. Wire-format layout tables belong to their ABI reference and are
checked against assertions; unrelated guides link to them. Source is authoritative;
the obsolete Programmer's Guide supplies no implementation facts. Its Mk2
replacement is generated only after the references agree.

## Temporary review copies

Before a substantial rewrite or retirement, preserve exact original bytes in
docs/archive/ with original path, hash, replacement path or retirement reason
and review ownership in a manifest. This is temporary owner-review space for
inspection before discarding, not an alternative authority or historical library.
Delete review copies only after owner review. Keep them out of ordinary navigation;
only a clearly labelled owner-review index links them. Immutable docs/validation/
records stay in place. Archive material does not count toward active coverage.

## Scope boundaries

Tests have catalogue-only coverage as defined in [STYLE](STYLE.md#writing-and-scope).
Production Python contracts live at definitions; build usage belongs in development
guidance and subsystem synthesis in architecture. The whole DonkeyKong application
is outside scope. Preserve external project sources and identify their prerequisites
when describing supported workflows.
