# Driver development

Use this guide to extend a resident provider for KonaOS. Read
[devices](devices.md), [module layout](module-format.md) and the
[bootstrap callback contract](../drivers/include/driver.h) first. Applications
should use SDK APIs; [kernel work](development.md#kernel-development) is a
separate boundary. Drivers import the bootstrap API and resolved dependencies,
not nucleus symbols or application syscall wrappers.

## Start from a provider

For a timer-style provider inspect [timer.json](../drivers/timer/timer.json),
[timer_proto.c](../drivers/timer/timer_proto.c),
[timer_boot.c](../drivers/timer/timer_boot.c) and its assembly hardware paths.
For a composite provider compare
[console-v9958-hid.json](../drivers/console/console-v9958-hid.json) and
[console_proto.c](../drivers/console/console_proto.c). This comparison separates
one endpoint published at several objects from several distinct endpoints.
Choose an unused class/instance only after reviewing the
[protocol class declarations](../abi/kos/protocol.h) and all users. Do not invent
a numeric class in a client to bypass a missing provider contract.

Before implementing, write down the operations, native frame fields, descriptor
directions, object selectors, ownership/refusal rules and cleanup policy. Public
protocol records belong in ABI headers; driver callbacks retain their contracts
in `driver.h`. The guide does not redefine the wire layout.

## Author the manifest and select a system

1. Create a `kos-driver-1` manifest with the actual relocatable `objects`, init
   symbol and segment areas. A hot segment selects executable `_CODE`; an I/O
   segment supplies `_DRIVER_IO` BSS. Add `_BOOT` plus its entry only for one-time
   peripheral programming. Bulk and mapped segments require their particular
   callback/access rules; do not reach them with a raw caller pointer.
2. Declare endpoint class/instance/version, dispatch symbol and flags. Set
   `release` and `events` when the dispatch implements those capabilities;
   explicit flags zero does not negate those declarations. Add publications
   naming the endpoint and object. The publication path is distinct from the
   dependency's resolved endpoint number.
3. List symbolic `depends` in the order init expects. The console manifest needs
   INPUT, VIDEO and SERIAL, in that order. Copy retained resolved dependency
   numbers during init: the loader reuses its bootstrap array. Do not save a
   pointer into that transient array.
4. Select the driver in an ordered `systems/NAME.json` alongside its dependencies,
   boot path, store files and after-exit policy. Adapt actual Makefile object/link
   rules; a manifest by itself does not build new source. Review
   [the manifest catalogue](../drivers/manifests.md) and
   [system generator](../tools/systemgen.py) for current selection behavior.
5. Build in isolated `BUILD` and `MK2_DIR` paths as shown in
   [image selection](development.md#image-selection). Inspect generated resolved
   manifests, `drivers.man` and `modules/drivers.plan.json`. Host tools assign
   placement and resolve dependencies/publications; hand-editing a plan is not
   manifest authoring. Exact modpack/systemgen CLI details belong with the tools.

The timer is a useful review exercise: identify its hot, I/O and boot areas,
TIMER endpoint, `/dev/timer` object zero and empty dependency list. Then identify
which additional endpoints the console requires. Successful generation should
resolve every required peer and publication; a missing dependency must fail
before treating the image as deployable.

## Implement boot and hot initialization

Boot runs once under the loader's boot mapping with IRQs masked and a common
stack. Hot init follows after the loader has installed endpoint/publication and
dependency state. Keep reset/programming work in the correct segment; runtime
handlers cannot depend on discarded boot bytes. Put persistent state in
zero-initialized driver storage and initialize it deliberately. Hardware state
can survive software restarts: explicitly initialize the device mode, latches
and interrupt source needed by the driver.

Store the immutable API pointer before enabling a path that can use it. Copy
resolved peer numbers, initialize state and claim IRQ sources only when handler
code and context are resident. Use `irq_claim` source constants, not IM2 vector
bytes; the platform owns wiring and the executive owns final IRQ return.

Read `timer_driver_init` for a concrete failure review: CTC2 is claimed before
CTC3. A second-claim failure returns failure without releasing the first. Boot
failure is fatal; it is not transactional rollback. Do not copy this as a
recoverable hot-reload cleanup pattern. Match each init refusal with loader
behavior and record any retained hardware or claims.

## Dispatch, buffers and ownership

Validate operation, object, lengths and state before mutation. Decode and return
signed provider results consistently; a native CALL can have carry clear with a
negative provider result. `frame.status` and an operation argument block's own
status are different fields. Early refusal can leave a status field untouched.

For caller buffers, use the live descriptor and direction captured by the outer
call. `copy_in` and `copy_out` operate within its captured extent. Nested peer
calls consume ancestor descriptors rather than creating a new lifetime. Do not
retain descriptor ids or caller pointers after the enclosing dispatch returns.
Check every callback result and account for short progress before returning.

Choose ordinary copies for modest transfers. For endpoint-owned bulk storage,
use the bulk callbacks and supply nonwrapping driver-side extents; helper
predicates do not prove all arithmetic safe. For a mapped page-zero span, keep
code/stack in surviving hot/fixed/common storage, close the span before returning,
and avoid callbacks forbidden while it is open. The caller frame in page zero
is unavailable during that span. For borrow operations follow the separate
borrow contract exactly; an arbitrary pointer is not a descriptor.

For exclusive access, identify the process owner, reject competing acquisitions,
and implement release notification so ordinary close and process teardown can
stop the device and clear ownership. Compare
[sound dispatch](../drivers/sound/sound_proto.c) and
[SIO dispatch](../drivers/sio/sio_proto.c). Test close after partial setup as well
as normal release; clearing local ownership is not evidence that every hardware
stop succeeded. A shared timer clock is not an exclusive resource merely because
it has a handle.

## Interrupt and mapping review

Use a short, resident handler/context with no blocking I/O, outer descriptor
capture, bulk-span work or nested peer call. The callback table states which
operations refuse IRQ context. Post events through `event_post` rather than
calling application handlers directly. IRQ and NMI are different entry paths;
a driver IRQ handler does not acquire permission to implement a general NMI
routine. RT ownership and common-resident restrictions are described by
[memory](memory.md#reachability-during-interruptions) and
[the RT ABI](../abi/kos/rt.h).

Drivers execute in the temporary domain mapping and a driver stack; nested calls
reuse that stack. Check every callback's mapping/stack assumptions before
changing logical placement. Domain page zero, hot pages, mapped font bytes and
bulk data have distinct visibility. Use published callbacks instead of issuing
DAT writes. Preserve callback-table order and field layout; there is no table
version negotiation to make an incompatible insertion safe.

## Validate and debug

1. Build the selected system in isolated outputs. Inspect MOD validation/report,
   host placement, resolved peers/publications and the linked nucleus/map budget.
   Check hot/I/O/bulk/boot/mapped area sizes and alignment against their actual
   tier limits, not a remembered physical bank number.
2. Exercise a normal caller, invalid operation/object, wrong descriptor direction,
   out-of-range extent, ownership conflict and release after failed setup. Keep
   tests focused on the changed provider. A dispatch return alone does not prove
   peripheral completion; read status or wait as required by the device.
3. Exercise required-driver absence and init refusal using an appropriate image.
   Early diagnostics distinguish missing image, invalid MOD, unresolved dependency
   and init failure. Required-driver failure stops boot; there is no generic
   success fallback. Capture the transcript and image hash.
4. For interrupts, verify source admission/conflict/release, resident context,
   mapping restoration and event delivery. In simulator stops record both PC and
   page identity. Trace device status and acknowledgments separately from CPU
   handler entry. Instrumentation can change timing.
5. Follow [board bring-up](development.md#board-bring-up) on physical hardware and
   retain cold reset versus software restart observations. Record pin/wiring and
   source timing separately. Identify the board, ROM image and peripherals used for each observation.

Keep API/header contracts, source walkthroughs, architecture references and this
procedure aligned when changing a driver. Report a source discrepancy separately;
do not conceal retained state with an unconditional-cleanup promise.
