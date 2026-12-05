# Bootstrap and system launch

## The reset environment

This explains the reset image, SRAM initialization and managed boot lifecycle. [Memory](memory.md) owns page/DAT/stack geometry; [ROMFS](romfs-format.md) owns recovery bytes. Boot uses physical 8 KiB pages throughout.

Boot is a succession of execution environments, each of which establishes the conditions needed by the next. It begins on a bare processor, without the ordinary facilities of an operating system: there is no allocator, process context, usable native syscall interface, driver registry or filesystem. By the time the shell begins execution, those facilities must exist and agree on the ownership and visibility of memory.

Two dependencies determine the sequence. First, the bootstrap must establish writable memory without relying on a stack in that memory. Second, the nucleus must load its device drivers before it can rely on external storage. The first problem is solved by the stackless ROM bootstrap and the second by carrying a recovery filesystem in ROM. The resulting system can initialize its own software environment even when the SD card is absent.

It is useful to distinguish the boot image from the boot program. The image contains everything needed to establish the configured system, including its native executables and drivers. The boot program is an ordinary executable selected by that configuration and launched after the system is ready. The shell is not part of the early assembly bootstrap.

## Keeping ROM visible

Reset starts at ROM address zero with interrupts disabled by the reset code. The bootstrap cannot use a stack before its SRAM common path is ready. Enabling the DAT must preserve the ROM page supplying the next instruction; ROM writes do not shadow into RAM.

### Establishing the first usable execution environment

On reset, instruction fetches reach ROM in pass mode. The bootstrap must preserve that instruction stream while programming the translator. If it enables translation with an entry that maps some other physical page at the PC, the very next opcode would come from the wrong storage. Keeping the ROM bootstrap at logical zero allows the other entries to be used to address the bytes being copied.

The lack of a usable stack imposes a less obvious constraint. CALL and PUSH are not simply inconvenient during this phase: they would write into whatever storage the uninitialized stack address happens to select. Even an otherwise correct subroutine would introduce a dependency on memory that boot has not established. The bootstrap consequently performs the early copies and control transfers without stack operations.

The IOC real-time source must also be stopped. Disabling maskable interrupts does not disable an NMI, and an NMI would push a return address before software had an opportunity to respond. The early path establishes a world in which that implicit stack use is not needed before the vectors and stack exist.

```text
             bootstrap running from ROM page 00
                             |
              program DAT, preserve fetch path
                             |
                 enable mapped ROM execution
                             |
       ROM source page <--- copy windows ---> SRAM destination
                             |
                 writable common image ready
                             |
                    jump to common SRAM
                             |
       install final contexts / mirror state / writable stack
```

The critical transition is not simply the point at which RAM has been filled. It is the point at which the executing instructions have moved to a region whose identity will survive the final mapping changes. Common memory supplies that region.

## Boot stages and their owners

[The bootstrap](../boot/mk2/start.asm) owns reset vectors, copy mappings, SRAM stubs and C runtime entry. [The image packer](../tools/pack_image.py) places linked bytes and recovery data. [Kernel main](../kernel/main.c) initializes allocators/events/RT/IRQs, validates VFS/ROMFS, loads drivers and runs the launcher. [The system description](../systems/production.json) selects driver/store content and boot program.

## Low entry vectors

RST 30h, RST 28h and NMI page-zero stubs connect native processes to common gates. Their addresses are [memory/ABI contracts](abi.md), not application entry points. Driver boot/init use the [driver bootstrap interface](../drivers/include/driver.h). The EXE startup block and entry/stack admission belong to [EXE](exe-format.md).

### The low vectors and the shared destination

The processor's RST and NMI entry addresses are logical addresses, regardless of which physical page happens to supply page zero. A native process cannot rely on a copy of the nucleus occupying those addresses in its own map. KonaOS constructs low stubs in the relevant page-zero images instead. The stubs reach entry code in the common page, where a context change will not remove the executing instructions.

These vectors provide the bridge between the initial machine setup and later process execution. The bootstrap creates the system's own low-page image; the native executable loader will subsequently create the low-page image of each process. Both must agree with the common crossing code. The bootstrap must therefore finish constructing the system vectors before handing off to the normal runtime.

## ROM layout

| ROM pages | Contents |
|---|---|
| `00h` | Stackless reset/bootstrap |
| `01h–04h` | Fixed nucleus and cold set 0 |
| `05h–06h` | Cold set 1 |
| `07h` | Common image |
| `08h–2Bh` | Recovery capacity: 36 pages / 288 KiB |
| `2Ch–3Fh` | Remaining ROM capacity |

The file is 512 KiB. Recovery payload occupies only the pages needed by its actual length within the capacity range; the packer's last-page field describes that occupied extent. Unused image bytes are `FFh`. [Memory](memory.md#working-images-and-stack-reservations) owns SRAM destinations and stack reservations.

### Why the recovery store stays in ROM

The fixed nucleus, cold sets and common page are linked for their runtime addresses but supplied in the boot image as physical ROM pages. Boot installs them in their SRAM destinations so that their runtime data and code can be used according to the system mapping. The recovery store is different: it is a read-only collection of files, not another code region to shadow into RAM at reset.

Keeping that store in ROM avoids committing scarce SRAM to a second copy of every driver and recovery executable. Files can be read through the memory windows when needed. Driver code and native executable images acquire their own runtime storage as the loader installs them. The distinction between the packed ROM extent and its capacity also means that a smaller configured store need not contain meaningful data throughout the entire reserved area.

The [ROMFS specification](romfs-format.md) describes the format and the [memory chapter](memory.md) explains how physical source pages become visible for copying.

## Reset to launcher

The stackless pass-mode path stops the IOC RT source, establishes DAT mappings that keep ROM page zero executable, and copies fixed/cold/common bytes into SRAM through source/destination page pairs. It constructs system page-zero stubs before entering common SRAM. Common setup rewrites final mirrors, selects system context and establishes SP before calls/runtime work.

Runtime initialization copies initialized fixed data and zeros the fixed/cold data areas it owns. The entire common page is not implicitly cleared: individual subsystems initialize their state. The final handoff checks system page zero, nucleus entries and shared common mapping.

Kernel initialization reserves nucleus pages, initializes events and the idle RT vector, and enables the IRQ executive before driver startup. VFS validates the recovery store; the loader resolves `drivers.man`, copies domains and invokes required boot/init entries.

Production launches `/system/shell.exe`. The launcher attempts console reset before each launch. A program-load failure selects `/system/monitor.exe`; failure to load the fallback halts. After a successful fallback exit the configured program is retried. The configured after-exit policy controls normal relaunch/monitor selection.

### The runtime handoff

When the bootstrap enters common SRAM, the instructions no longer depend on low ROM staying mapped. It can establish the final system page zero and finish the translator state. Both DAT contexts must retain the common page at their highest entry so that the native crossing machinery can later use it. Early mapper programming occurred before a writable mirror was available; this is why final initialization explicitly writes the full mirror state rather than assuming the initial values were recorded.

Only after the stack is ready does conventional subroutine execution become safe. The C runtime must then establish the data expected by the linked nucleus. The ROM-to-RAM copy and C initialization are separate activities: one installs the page images and the other initializes the runtime sections according to their link layout. A zero-initialized section has no requirement to carry a full copy of its eventual zero bytes in the ROM payload. Conversely, the common page contains carefully placed executable code and state and cannot simply be erased as though it were one large BSS.

### Establishing the services

The nucleus can now use ordinary calls, but that does not mean it is ready to run applications. Before giving pages to a process or driver it establishes the ownership of its own pages. It initializes interrupt, event and real-time machinery before admitting drivers that may rely on those facilities. At this point the system has a mechanism for managing memory and asynchronous hardware activity, but not yet the configured device services.

The read-only ROMFS solves the remaining bootstrap dependency. Its directory must be admitted before a file is used as executable input. The driver manifest selects the configured images and their order. Loading a driver gives its segments persistent storage in the driver domain; initialization establishes its hardware and service state. These are distinct from the creation of an ordinary child process: a driver remains resident so that its state and endpoints are available after an initialization call returns.

The driver sequence is determined by the host configuration. A provider that depends on another service needs that dependency to have been resolved and made available by the time it is initialized. Doing this work during system composition reduces the need for runtime service discovery on the Z80. The [driver image](module-format.md) and [device chapter](devices.md) explain the contracts that make that composition possible.

### Launching the first native program

The launcher does not simply jump into a shell embedded in the nucleus. It resolves and loads the configured executable through the established native execution machinery. The loader gives the program its primary pages, constructs its startup environment, and prepares any segment objects. The program runs in the working context with its own stack and the shared high page. At this point the same native ABI that a subsequently launched application uses is available to the shell.

```text
 Bootstrap           Nucleus                  Drivers                 Application
 ROM fetch
     | copy images
     v
 common SRAM -----> C startup
                      | reserve pages
                      | initialize IRQ/event/RT
                      | validate ROMFS
                      | load manifest --------> allocate domain
                      |                         initialize services
                      | <---------------------- return
                      | reset console
                      | load shell --------------------------------> EXE entry
                      |                                               shell prompt
                      | <-------------------------------------------- exit
                      | apply configured after-exit policy
```

This arrangement separates recovery and launch policy from the implementation of the kernel. A replacement boot program can be selected by the system description without becoming part of the stackless reset code. A load failure is likewise a launcher-level event: the system may still possess a functioning nucleus and driver set and can attempt the monitor instead.

### What to inspect at each boundary

| Last usable context | Expected observation | What becomes safe next |
|---|---|---|
| Pass-mode ROM | The next opcode remains on bootstrap ROM when translation starts. The IOC RT source is stopped. | Copy through independently selected ROM and SRAM entries. |
| Bootstrap copy map | Fixed, both cold sets and common have SRAM backing. System low stubs exist. | Transfer instruction fetch to common SRAM. |
| Common SRAM | Both mirror arrays describe the final mappings and SP is established. | CALL, PUSH and C runtime initialization. |
| System context | Page ownership, idle RT route and IRQ infrastructure exist. | Validate recovery metadata and call driver boot/init. |
| Native working context | Entry, permanent stack, startup block and shared common are visible together. | Start the selected EXE and use the native gates. |

At a reset failure, record the last completed boundary. A ROMFS diagnostic already implies successful SRAM handoff and C startup. A shell-load diagnostic also implies that required driver initialization completed. Those observations narrow the fault before a monitor command is available.

## Conditions for a safe handoff

No CALL/PUSH or implicit stack use is allowed before stack setup. The IOC RT source remains stopped while the bootstrap cannot service NMI. The low vector bytes and common crossing code must remain executable across context changes.

Mirror-first updates are mandatory once common SRAM is available. Early boot writes performed before RAM can store mirrors are the documented exception, repaired by final common setup. Drivers are loaded only after recovery metadata validates. Bootstrap/runtime state and permanent region bounds must agree with linked placement.

## Panic, fallback and reboot

Corrupt recovery metadata is diagnosed through the polled early console and panics before normal driver execution. A required driver load/init failure stops boot; there is no automatic serial fallback that treats it as success. The normal console can be absent or fail after driver initialization, with diagnostics falling back to early output.

The native reboot syscall requests IOC reset: missing IOC is `ENODEV`, RT ownership can refuse it, and a returning reset attempt is `EIO` regardless of provider result. It does not locally jump to ROM or prove every peripheral has stopped.

### Recovery is not a single fallback

It matters where boot fails. Before common memory and the stack exist, native software cannot be invoked to inspect the machine. A failure during nucleus initialization occurs in a different environment: code and writable memory exist, but the configured console and filesystem providers may not. The polled early serial path is valuable precisely because it requires fewer dependencies than those providers.

A required driver failure is not equivalent to a missing shell. Continuing after an essential provider fails would present later programs with a configuration that the system never successfully established. A shell load failure, by contrast, occurs after the launcher is reached and allows a monitor to be attempted using the already established environment. This explains why the production system has both a fatal boot path and a program-level fallback rather than treating every failure as a reason to start the monitor.

Once native programs are running, reboot is another boundary: it requests the hardware controller to reset the machine, not a software return to the bootstrap's first address. Jumping to ROM without resetting the mapper, device state and real-time source would not recreate the conditions assumed by reset code. The documented errors distinguish a request that cannot be issued from an attempt that fails to reset the machine.

## Early console and image capacity

Copy units and recovery capacity are fixed by platform constants. Stack reservations and packed-common ceiling are [separate memory constraints](memory.md#linked-budgets). The early console has bounded polling and can drop characters; its output is diagnostic evidence, not a lossless transport guarantee.

## Implementation locator

| Source | Responsibility |
|---|---|
| [Reset/runtime source](../boot/mk2/start.asm) | Stackless copy and handoff |
| [Main](../kernel/main.c) | Initialization, failure policy and launcher |
| [ROMFS reader](../kernel/romfs/romfs.c) | Store admission |
| [Driver loader](../kernel/driver/driver_loader.c) | Persistent domains and boot/init |
| [System generator](../tools/systemgen.py) | Configured program and store manifest |
| [Image packer](../tools/pack_image.py) | ROM placement and capacity refusal |
| [Reboot implementation](../kernel/syscall.c) | IOC reset request |

## Further reading

[Architecture](architecture.md) · [Memory](memory.md) · [Recovery format](romfs-format.md) · [Driver image](module-format.md) · [Monitor](monitor.md)
