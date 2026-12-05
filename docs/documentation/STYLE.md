# Source documentation style

The supported Mk2 source, public layouts and linked behavior establish the facts.
A comment disproved by source is a contradiction to correct. An ABI discrepancy
requiring executable changes is a separate finding. Material policy changes
require owner approval. Use these conventions without inventing alternate schemas.
[Structure](STRUCTURE.md) owns taxonomy and authority;
[traceability](TRACEABILITY.md) owns verification; [templates](TEMPLATES.md) illustrates forms.

## Contracts and state

### C public functions

Use Doxygen-compatible documentation comments.

**The public API contract belongs immediately before the declaration in its public header.**

Required when applicable:

- Purpose and behavior.
- Parameters and direction.
- Return values.
- Error conditions.
- Preconditions and postconditions.
- Ownership and lifetime.
- Side effects.
- Memory and mapping requirements.
- Interrupt or reentrancy constraints.
- Related API references.

Only document actual behavior and error codes established by the implementation.

Do not require empty or meaningless sections merely to satisfy a template.

Public definitions in `.c` files should not repeat the header's entire contract. They should document implementation-specific algorithms and invariants where necessary.

### C private functions

Private and static functions must also be documented.

Use Doxygen-compatible comments above their definitions.

For simple functions, a concise description is sufficient.

For more complicated functions, document:

- Their purpose within the subsystem.
- Important inputs and outputs.
- Assumptions established by callers.
- Modified state.
- Ownership and lifetime rules.
- Failure behavior.
- Non-obvious invariants.

Avoid comments that merely restate function names or paraphrase obvious statements.

A trivial getter may need only one useful sentence.

A function performing substantial state or resource management may need considerably more explanation.

### C structures, types and global state

Document public structures and their fields where appropriate.

For each public structure, establish:

- Purpose.
- ABI visibility and layout stability.
- Ownership.
- Lifetime.
- Mutability.
- Important field relationships.
- Packing, alignment and offset requirements.

Internal structures should explain their state model and invariants.

Global state should have an identifiable owner and clear rules governing modification.

Do not duplicate automatically derivable structure offsets in multiple documents unless an ABI specification requires them.

## Assembly contracts

Assembly routines use structured semicolon-comment headers directly in their source files.

Every independently callable routine, exported entry point and fixed-address execution entry must have a documented contract.

The canonical header form is in [TEMPLATES](TEMPLATES.md#assembly).

Omit genuinely inapplicable fields. Do not invent registers, stack bounds, clobbers or cycle counts.

### Specific assembly requirements

Pay attention to:

- AF, BC, DE, HL, IX and IY.
- Alternate register sets.
- Carry, zero and other condition flags.
- Stack selection and SP ownership.
- Maximum stack usage where proven.
- Mapping state before and after DAT operations.
- Executability during a mapping transition.
- IFF capture and restoration.
- EI/RET ordering.
- Interrupt masking and instruction-boundary NMI behavior.
- Physical versus logical address assumptions.
- Exact T-state limits when part of an accepted timing contract.

An internal branch label does not automatically count as an independent routine.

Classify assembly labels as:

- Callable entry.
- Exported interface.
- Fixed-address/vector entry.
- Internal control-flow label.
- Data label.
- Alias or marker.

Document independently callable and externally reachable entries.

Document internal labels only where their meaning or ordering is not otherwise clear.

## In-source walkthroughs

Complex functions require more than a contract header.

They must contain an **implementation walkthrough directly in the source file**, explaining the algorithm and its important execution phases.

Do not create standalone Markdown walkthrough documents for individual functions.

A walkthrough consists of:

1. A structured algorithm overview near the routine's entry.
2. Clearly identified execution phases.
3. Targeted comments beside important implementation sections.
4. Explanation of critical ordering and invariants.
5. Explanation of failure and cleanup paths.

See [TEMPLATES](TEMPLATES.md) for illustrative forms.

For assembly, use equivalent structured semicolon comments.

### Walkthrough quality requirements

A walkthrough must explain:

- The objective of the algorithm.
- The actual major execution phases.
- Important state transitions.
- Why critical operations occur in their specific order.
- Invariants maintained across phases.
- Error handling, cleanup and rollback.
- How phase descriptions correspond to the code.

Do not produce line-by-line paraphrases.

Do not add generic phase comments merely to increase comment coverage.

Do not duplicate public API descriptions.

## Complexity classification

Every C function and independently callable assembly routine must be classified:

| Level | Classification | Documentation |
|---|---|---|
| L1 | Simple | Concise contract |
| L2 | Moderate | Full applicable contract and important implementation assumptions |
| L3 | Complex | Contract plus mandatory in-source walkthrough and phase annotations |

Classification must use the following rules.

### Automatic L3 threshold

A function is automatically L3 when **at least two** of these indicators are present:

| Indicator | C threshold | Assembly threshold |
|---|---|---|
| Size | ≥60 executable lines | ≥40 instructions |
| Branching | Cyclomatic complexity ≥10 | ≥6 conditional branches |
| Nesting | ≥3 nested control structures | ≥3 logical control regions |
| Execution phases | ≥3 meaningful phases | Same |
| Cleanup complexity | ≥2 distinct rollback or cleanup paths | Same |
| Resource coordination | ≥2 independently owned resources with nontrivial lifetimes | Same |

Count executable C statements/lines consistently, excluding comments, blank lines and non-executable declarations.

For assembly, count instructions rather than directives, labels and data declarations.

Use a reproducible metric implementation where practical.

Record tool limitations. Macro expansion or generated code must not silently distort complexity measurements.

### Mandatory architectural L3 triggers

Regardless of size, a walkthrough is mandatory when correctness depends on non-obvious operation ordering involving:

- DAT mapping or execution-context transitions.
- Stack switching or SP restoration.
- Process launch, replacement, suspension or continuation.
- IRQ/NMI entry, state preservation or return.
- IFF management or critical DI/EI ordering.
- Multi-stage allocation and rollback.
- Nontrivial ownership transitions.
- Complex state machines.
- Banked execution and cross-bank return mechanics.

A simple wrapper calling one of these mechanisms is not automatically L3 unless the wrapper itself implements the sensitive transition.

### Mandatory review of large functions

Any function with:

- ≥120 executable C lines, or
- ≥80 assembly instructions

requires explicit complexity review, even if it does not meet two automatic indicators.

If classified below L3, the reviewer must record why an in-source walkthrough is unnecessary.

### Exceptions and overrides

Every L3 designation must appear in the documentation inventory.

The inventory must record:

- Measured size.
- Branching metric.
- Nesting metric.
- Other relevant indicators.
- Architectural triggers.
- Assigned L1/L2/L3 classification.
- Walkthrough requirement.
- Documentation status.
- Justification for an exception.

An agent must not silently downgrade a function that meets an automatic or mandatory L3 rule.

Any exception requires a recorded rationale and review.

### Threshold calibration

Calibrate against **20–30 representative actual KonaOS functions**, including:

- Kernel mapping routines.
- Process and executable loading.
- IPC and driver dispatch.
- IRQ/NMI entries.
- XMEM views and activations.
- Filesystem/resource loading.
- Graphics/audio SDK routines.
- Ordinary application helpers.

Apply the thresholds and report whether they produce sensible classifications.

If thresholds appear unsuitable, report the findings and propose precise adjustments for owner approval.

**Do not silently change the prescribed thresholds.**

The resulting classification mechanism should be reusable across the documentation campaign.

L1/L2 numeric heuristics are triage, not additional normative C/assembly thresholds.
Unknown semantic indicators are null, never false. Macro-expanded instruction
counts are separate from literal counts. Large routines remain conservative L3
candidates until explicit review; a below-L3 decision needs reviewed rationale.

## Production Python

Every production function, async function, method, nested function and class has
a first-statement docstring. L1 states useful purpose and non-obvious contract.
L2 covers applicable Args (types, units, ranges, defaults, ownership/mutation),
Returns or Yields, Raises and failure conditions, Side effects and Invariants.
CLI entries explain exit, error and output behavior. Omit inapplicable fields.
Classes explain purpose, Attributes/state, construction, mutability, ownership,
lifetime and invariants. Class size is not routine complexity; classify methods separately.

L3 adds an Algorithm overview in the docstring and comments beside actual phases,
explaining ordering, intermediate representations, invariants and failure/cleanup.
Address binary offsets/endianness, relocation, symbol resolution, placement,
residency/stack validation, deterministic order, filesystem/subprocess effects
and output publication where applicable. Thin wrappers do not inherit complexity.

Python uses executable AST statements, decision estimate and control nesting.
Two indicators require L3: at least 50 statements, decisions at least 10, nesting
at least 3, at least 3 meaningful phases, at least 2 cleanup paths or at least 2
independent resource lifetimes. At least 100 statements requires explicit large
routine review (conservative L3 pending review). Architecture-sensitive binary
layout, relocation, placement, residency/stack validation and multi-stage
publication require L3 independently. The numerical thresholds are separately
calibrated; they do not alter the C/assembly thresholds. L1 triage is at most 5
statements, at most 2 decisions, nesting at most 1, with no semantic trigger;
remaining routines are L2 unless an L3 rule applies. Semantic review decides
phases, cleanup and resources, including expression-heavy helpers.

Exclude nested definition bodies from parent metrics; enumerate nested definitions
with qualified names. Exclude only actual docstrings from statement counts;
other standalone string expressions are executable AST statements. Decision
estimates include conditionals, loops, exception handlers, comprehensions and
boolean alternatives. Control nesting counts statement control constructs. These
are proxies, not formal cyclomatic complexity; inspect match alternatives,
expression depth and helper decomposition. Detection never certifies quality.

## Writing and scope

Describe current behavior in the present tense. Dates, package identifiers and
change history belong in working or validation records. Explain reasons without
historical framing. Do not invent errors, stack bounds, timing or cleanup guarantees.
Mk2 is the sole supported architecture. Separate implemented behavior, limitations
and proposals. Source comments describe actual ignored failures as well as checked ones.

Production contract rules do not apply to tests: tests have one purpose/prerequisite
catalogue at tests/README.md, including application-local tests by path. Do not
edit test code or document its functions, fixtures or infrastructure as production.
The whole DonkeyKong application is outside scope. Historical validation remains
immutable. Preservation and review gates are defined in [TRACEABILITY](TRACEABILITY.md).
