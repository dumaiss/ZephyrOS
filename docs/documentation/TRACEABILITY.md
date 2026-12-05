# Documentation traceability

## Inventory and states

Construct a machine-readable inventory from the actual current source tree.

Include:

- Every C function, including static and inline definitions.
- Every independently callable assembly routine.
- Every exported/fixed-address assembly entry point.
- Public structures and ABI records.
- Public SDK declarations.
- Syscalls and driver service interfaces.
- Subsystems and architectural documents.
- Development tools and supported workflows.
- Existing Markdown documentation.
- Supported examples and applications.

For each function, record:

- Path and symbol.
- Language.
- Subsystem.
- Public/private classification.
- Complexity metrics.
- L1/L2/L3 classification.
- Architectural triggers.
- Existing contract-documentation location.
- Walkthrough requirement and status.
- Documentation quality/status.
- Assigned work package.

Use the following documentation states:

| Status | Definition |
|---|---|
| COMPLETE | Meets the applicable standard and has been verified |
| INCOMPLETE | Documentation exists but lacks required information |
| MISSING | No appropriate documentation |
| STALE | Describes obsolete behavior |
| CONTRADICTORY | Conflicts with source, ABI or other authoritative references |
| EXCLUDED | Not a separately documentable entity, with explicit justification |

Every missing or incomplete item must have an identified owner or work package.

Do not exclude a callable routine merely because it is private.

Do not count every assembly branch label as a separate routine.

Use static analysis and parsing where practical, supplemented by manual examination for indirect entry points, macros and assembly boundaries.

### Coverage metrics

Report separately:

- Public C contract coverage.
- Private C contract coverage.
- Assembly entry-contract coverage.
- L3 walkthrough coverage.
- Public structure/ABI coverage.
- Architecture-document completeness.
- Developer-guide completeness.
- Contradictions and stale references.

A high percentage of comment blocks is not evidence of good documentation.

The inventory must support both mechanical coverage checks and qualitative review.

## Schema

File rows contain path, source SHA-256, owner and documentation status. Entity
rows contain id (path:line:symbol), path, symbol, line/end_line, kind, language,
visibility, subsystem, assigned_package, documentation_status, review_status and
exception_justification. Routine rows also contain metrics and units, indicators,
architectural_triggers, classification and basis, existing_contract location,
walkthrough_required/status, large_function_review and metrics_limitations.
Public definitions cross-link declarations by path and linkage; disclose every
public declaration copy. Null metrics mean unmeasured. Class rows carry state
contract requirements; methods and nested functions use qualified names.

Inventory collections are files, sources, entities, assembly_labels, documents,
parser_warnings, counts, baseline identity, subsystems and supported workflows.
Keep tests as EXCLUDED with catalogue ownership and explicit justification;
exclude them from all contract/walkthrough denominators. DonkeyKong is absent
from active rows and every package scope. Data labels remain file-owned state
and layout obligations even when excluded from callable routine coverage.

The six assembly categories are defined in [STYLE](STYLE.md#assembly-contracts).
Record boundary rationale for excluded labels. Check exported declarations,
CALL/JP edges, callback/address tables, numeric-local scopes, inline-assembly
entries and generated vector/veneer templates against actual source and maps.
A lexical boundary is provisional until reviewed. Macro definitions have owners;
record expanded counts before clearing a complexity trigger. Do not resolve
public declaration collisions by name alone.

C executable-line metrics exclude comments, blanks, braces-only lines and
uninitialized declarations; include initialized automatic storage and executable
continuations. Lexical decisions are 1 plus if/for/while/case, &&, || and ternary
choices. Braced nesting is independent; inspect unbraced controls and macros.
Assembly literal counts exclude labels/data/directives and macro definitions;
count invocations separately from expanded instructions. Python measurement
rules are in [STYLE](STYLE.md#production-python).

## Verification and evidence

Documentation changes need substantive validation.

### Source coverage

- Every C function is inventoried.
- Every callable assembly routine is inventoried.
- Every public API has a documented contract.
- Every L3 routine has an in-source walkthrough.
- Every exception is justified.
- No misleading boilerplate is accepted.

### ABI and architecture consistency

- Public API names and signatures match the headers.
- ABI records match actual packed structures.
- Syscall numbers and errors match implementation.
- Memory diagrams match linker and DAT configuration.
- Driver/service contracts match actual callbacks.
- Source references resolve.
- Important invariants are documented accurately.

### Code preservation

Documentation-only changes must not silently change executable behavior.

Use source-token, compiled-object or linked-image comparisons where appropriate to establish executable identity.

A documentation worker discovering an implementation defect must report it separately rather than modifying code without authorization.

### Examples and guides

- Code examples compile with the supported SDK.
- Build commands work in the documented environment.
- Tutorials do not rely on retired Mk1 functionality.
- Tool invocations use the current Mk2 formats.
- External dependencies are documented.
- Missing prerequisites are reported, not silently skipped.

### Documentation consistency

- Markdown links resolve.
- Architecture sections follow the prescribed schema.
- Public API contracts are not duplicated inconsistently.
- No planned feature is presented as implemented.
- No current document describes Mk1 as an active target.
- Documentation terminology is consistent across the repository.

### Qualitative review

Reject documentation that:

- Merely repeats a function's name.
- Explains every line instead of the important algorithm.
- Invents error conditions or guarantees.
- Claims unmeasured timing or stack bounds.
- Omits critical memory or interrupt assumptions.
- Describes an idealized algorithm rather than actual code.
- Introduces contradictory descriptions of the same ABI.
- Fills a walkthrough with generic phase labels lacking implementation correspondence.

The purpose is to improve understanding, not simply increase comment volume.

COMPLETE requires named reviewer, source hash, contract/phase locations and
ABI, ownership, error and interrupt review, plus applicable example validation.
review_status records provenance; it never substitutes for a documentation state.
A comment or docstring detector does not establish COMPLETE. Provisional counts
are not certified coverage. Exceptions record measured indicators, triggers,
reason, reviewer and walkthrough decision. Mandatory L3 rules cannot be silently
downgraded. See [STYLE](STYLE.md#complexity-classification) for thresholds.

Report public declaration coverage separately from public definitions; Python
functions, classes and methods separately from C/assembly. Publish stale and
contradictory claims as findings with owners. Each package regenerates assigned
rows, reconciles new/missing/moved symbols, reviews all large functions, checks
links, signatures and phases, and records commands, exact counts, warnings,
skips, missing prerequisites and unresolved issues. Final certification permits
no unexplained parser boundary or unsupported current claim.

## Behavior preservation

Capture baseline hashes before edits. Preserve C preprocessing continuations,
all executable tokens, assembly instructions/directives and literal data; do not
turn executable text into comments. For Python compare ASTs after stripping only
first-statement docstrings; preserve defaults, decorators and all other literals
and executable nodes. Report intentional __doc__/help and line-number differences.
Compare affected objects or linked outputs when necessary; exclude source/debug
metadata only with explanation. Linked data remains identical. Freeze sources
before final validation. A real implementation defect is a separate finding,
not authority to alter code under a prose-only task.

Use focused checks appropriate to edits. Catalogue/prose work needs no product
acceptance suite. Missing prerequisites block the relevant check explicitly.
Heavy validation uses the shared foreground lock, RAM preflight, timeout,
address-space limit, KOS_JOBS=1 and one BLAS/OMP thread; serialize builds and
acceptance suites. Preserve evidence and never run detached jobs.

## Maintenance

The documentation should remain maintainable.

Maintain lightweight automated checks for:

- Missing function documentation.
- Newly introduced L3 candidates.
- Public API declarations without contracts.
- Broken Markdown links.
- Missing documentation references.
- Stale source-symbol references.
- ABI/example consistency where mechanically verifiable.

Do not introduce an elaborate documentation generator that becomes another major subsystem to maintain.

Favor simple, reproducible checks integrated with existing validation tools.

Changes affecting a documented contract or implementation walkthrough require
reviewing the corresponding documentation in the same change.

## Refreshing source locations

Line-based ids describe a particular snapshot. Match a refreshed row by path,
kind and symbol (qualified for Python), then check linkage/signature and
conditional alternatives when names collide. Retain origin_id from the reviewed
snapshot, refresh line spans and source hash, and preserve ownership explicitly.
A comment edit shifts locations without creating a new routine. Rebase contract
and phase locations against the reviewed definition; do not carry COMPLETE over
changed executable tokens without renewed semantic review. New, missing or
ambiguous entities require explicit reconciliation before updating package scopes.
Regenerate scope lists and the ownership crosswalk from reconciled rows together;
keep the original baseline evidence immutable. A scanner re-run is enumeration,
not approval of changed boundaries or a new behavior baseline.

Docstrings can be runtime inputs: CLI tools use module or function __doc__ in
help/usage output. AST comparison after docstring removal proves preservation
of the remaining executable tree, not identical help or __doc__ observations.
Audit such consumers and record the intended output change with focused help
checks where applicable; inspect __LINE__/source-line consumers for C/assembly too.
