# KonaOS

KonaOS is the native operating system for the Zephyr-80 Mk2: a trusted,
single-tasking Z80 system with LS612 mapped memory, resident drivers, typed
handles and one namespace (`/system`, `/fs`, `/dev`). The production system
starts the shell; the monitor is a diagnostic program and boot fallback.

## Where to start

| Task | Practical route | Contracts and explanation |
|---|---|---|
| Understand the operating system | [KonaOS architecture](docs/architecture.md) | [Glossary and reading map](docs/architecture.md#17-glossary-and-reading-map) |
| Write an application | [Tutorials](docs/tutorials.md), then [application development](docs/development.md#application-development) | [SDK](docs/sdk.md), public headers linked there |
| Write or change a driver | [Driver development](docs/driver-development.md) | [Devices](docs/devices.md), [module format](docs/module-format.md), [driver callbacks](drivers/include/driver.h) |
| Work on the kernel | [Kernel development](docs/development.md#kernel-development) | [Architecture](docs/architecture.md), [memory](docs/memory.md), [ABI](docs/abi.md) |
| Build or diagnose an image | [Build and debug](docs/development.md#build-and-debug) | [Boot](docs/boot.md), [monitor](docs/monitor.md) |
| Maintain documentation | [Structure](docs/documentation/STRUCTURE.md), [style](docs/documentation/STYLE.md) | [Templates](docs/documentation/TEMPLATES.md), [traceability](docs/documentation/TRACEABILITY.md) |

## Requirements and build

Use GNU Make, SDCC 4.5 with Z80 tools (`sdcc`, `sdasz80`, `sdldz80`,
`sdar`, `makebin`), Python 3 and a host C compiler for native host utilities
and the simulator library. Run these commands from the source checkout:

```sh
make KOS_JOBS=1                         # build-mk2/konaos-mk2.bin
make sdk KOS_JOBS=1                     # build-mk2/sys/kos-sdk-0.2.0-mk2.tar.gz
```

The SDK version is selected by [config/sdk.mk](config/sdk.mk). Its unpacked
root is `build-mk2/sys/kos-sdk-0.2.0-mk2/`. Follow the
[standalone tutorial](docs/tutorials.md#1-build-and-run-a-program) to build a
program without rebuilding the OS. Emulator execution additionally needs MAME,
a compatible image/map and the KonaOS plugin; ordinary compilation does not.

[Image selection](docs/development.md#image-selection) explains isolated
`BUILD`/`MK2_DIR` outputs and focused image targets. `make check` performs a
clean rebuild and broad validation, including an external WestOfHouse application
prerequisite. `make clean` deletes `build*` directories. Preserve required
artifacts and read the [validation workflow](docs/development.md#validation-and-measurement)
before either command. A build target's existence is not hardware acceptance.

## Running on a board

The production image is a 512 KiB ROM image. Follow
[board bring-up](docs/development.md#board-bring-up) to identify and hash the
exact file, program the board with its appropriate external programmer, and
capture reset and device results. Physical board validation remains **PENDING**.
Production uses the video/HID console; serial diagnostics and a serial-console
image have distinct roles. Do not expect a production monitor prompt on serial.

## Tree

| Path | Purpose |
|---|---|
| `boot/`, `kernel/` | Reset/bootstrap and nucleus |
| `drivers/` | Resident drivers, manifests and driver callback interface |
| `abi/kos/`, `formats/` | Public native records and container layouts |
| `platform/`, `config/`, `linker/`, `systems/` | Board, residency, link and image selection |
| `mk/kos.mk`, `user/sdk/` | Native program rule, libraries, headers and examples |
| `user/`, `UserSoftware/` | System programs and applications |
| `tools/`, `tests/` | Host utilities and software validation |
| `docs/` | Architecture, practical guides and validation records |

See [LICENSE](LICENSE).
