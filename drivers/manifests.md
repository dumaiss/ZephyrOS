# Resident driver manifests

The JSON files in this tree are input records for `tools/modpack.py`, using
`kos-driver-1`. They contain no comments or runtime registration logic. The
packer resolves endpoint classes and dependency names into numeric records;
`kernel/driver/driver_loader.c` consumes the resulting MOD plans. The public
callback contract is [include/driver.h](include/driver.h).

`objects` lists linked relocatable inputs. A `hot` segment selects `_CODE`,
`io` selects `_DRIVER_IO` BSS, and a `boot` segment selects `_BOOT` and names
its one-time entry. Logical tier addresses are host-assigned within the
physical driver domain; they are not a fixed physical bank number. Dependencies
are required names in manifest order and init copies the resolved numbers it
retains, because the bootstrap array is reused for the next image.

| Manifest | Endpoint dispatch / publications | Required dependencies | Additional placement and lifecycle |
|---|---|---|---|
| [console-serial](console/console-serial.json) | CONSOLE, `console_driver_dispatch`, `/dev/console` object0 | SERIAL | Hot and I/O; init `console_driver_init`; compiled serial branch shares input/output endpoint |
| [console-v9958-hid](console/console-v9958-hid.json) | CONSOLE, same dispatch/publication | INPUT, VIDEO, SERIAL | Hot and I/O; dependency order selects input/output/rescue; no runtime fallback |
| [hid](hid/hid.json) | INPUT `hid_driver_dispatch` at `/dev/input/keyboard`, MOUSE `hid_mouse_dispatch` at `/dev/input/mouse`, both object0 | IOC | Hot and I/O; one shared `hid_driver_init`; no IRQ/event declaration |
| [ioc](ioc/ioc.json) | IOC `ioc_driver_dispatch`, `/dev/ioc` object0 and `/dev/rtclock` object1 | None | Hot/I/O plus boot `ioc_boot_entry`; init `ioc_driver_init`; release notification declared |
| [iocfat](iocfat/iocfat.json) | FS `iocfat_dispatch`, `/fs` object0 | IOC | Hot/I/O plus `_FSCACHE` bulk BSS; init `iocfat_init`; cache extent is owned by dispatched endpoint |
| [joy](joy/joy.json) | JOY `joy_driver_dispatch`, `/dev/input/joy/0` object0 and `/dev/input/joy/1` object1 | None | Assembly hot only; no init, I/O BSS, release or events |
| [sio](sio/sio.json) | SERIAL `sio_driver_dispatch`, `/dev/serial/0` object0 | None | Hot/I/O plus boot `sio_boot_entry`; init `sio_driver_init`; release notification declared |
| [sound](sound/sound.json) | SOUND `sound_driver_dispatch`, `/dev/sound` object0 | None | Hot/I/O; init `sound_driver_init`; release notification declared |
| [timer](timer/timer.json) | TIMER `timer_driver_dispatch`, `/dev/timer` object0 | None | Hot/I/O plus boot `timer_boot_entry`; init `timer_driver_init`; release and events declared |
| [v9958](v9958/v9958.json) | VIDEO `v9958_driver_dispatch`, `/dev/video` object0 | None | Hot/I/O, boot `v9958_boot_entry` with `_BOOT_DATA`, and 256-aligned mapped `_MAPPED` image/`_MAPPED_BSS`; init `v9958_driver_init`; release/events declared |

All declared endpoints have instance0, version1 and explicit flags0. Optional
`release` and `events` booleans augment endpoint capabilities during packing;
flags0 alone does not mean that those capabilities are absent. Publications
are distinct from endpoint records: HID has two endpoints, while IOC and JOY
publish multiple objects of one endpoint. The `/fs` publication selects the
filesystem route rather than a `/dev` table row.

Mapped V9958 font bytes are immutable and scanline-major, eight 256-byte pages;
its six expansion pages are mutable init-built BSS. The reviewable CP850 bitmap
source assets preserve glyph comments and bytes; `tools/fontpack.py` produces the
paged include. IOCFAT bulk storage is 32×512-byte blocks followed by 8×128-byte path
records, reached through endpoint-bound bulk callbacks, not a raw caller pointer.
