# The KonaOS SDK

The only supported way to build a native KonaOS program: the tree's own
copy in `user/sdk/`, or the packaged standalone SDK (`make sdk`, section
11), which needs no OS source. A program is C with
`int main(int argc, char **argv)` and one line in a Makefile: no entry
assembly, no hand-written manifest, no kernel header, no hosted C library.

```c
#include "kos.h"

int main(int argc, char **argv)
{
	printf("Hello, KonaOS!\r\n");
	return 0;
}
```

```make
$(eval $(call exe_program,hello,user/sdk/examples,hello.c,STACK=256,STAGE=1))
```

The ABI is in `docs/abi.md`, the container format in
`docs/exe-format.md`.

## 1. Layout

```text
abi/kos/                  the public ABI (one copy for every build)

user/sdk/
  include/kos.h           the umbrella header a program includes
  include/kos/            console.h fs.h ipc.h process.h diag.h seg.h
                          xmem.h timer.h mouse.h sound.h joy.h serial.h
                          gfx.h
  include/klibc/          string.h fmt.h stdarg.h
  src/crt0.asm            startup: the startup block, argv, main, exit
  src/runtime.asm         the fixed low-data area, the shared scratch, the error mapper
  src/gate.asm            exit, getinfo and reboot gates
  src/ipcgate.asm         the call gate
  src/nsgate.asm          the bind, unbind, list and exec blocks
  src/diaggate.asm        the diagnostic gates
  src/xmemgate.asm        the aperture helpers (Zephyr-80: the latch)
  src/vcall.asm           kos_vcall, the placed programs' veneer
                          trampoline (Zephyr-80)
  src/mk2/crt0.asm        crt0 with the segment start hook (Zephyr-80 Mk2)
  src/mk2/segstart.asm    kos_seg_start for a program without CODE
                          segments (Zephyr-80 Mk2)
  src/mk2/vcall.asm       kos_vcall, the veneer engine: CODE-view
                          activations, and kos_vcall_init (Zephyr-80 Mk2)
  src/mk2/bcall.asm       the banked-call adapter (Zephyr-80 Mk2)
  src/mk2/viewgate.asm    vopen, vclose, vreplace: views through the view
                          vector (Zephyr-80 Mk2)
  src/view.c              xview, vfree (Zephyr-80 Mk2)
  src/sdcc_calls.asm      SDCC's indirect-call trampolines
  src/bcall.asm           ___sdcc_bcall_ehl, the banked-call trampoline
  src/args.c              startup(), splitargs()
  src/ipc.c               call, bind, unbind, list, chdir, getcwd
  src/fs.c                open, read, write, seek, sync, stat, mkdir, ...
  src/truncate.c          truncate
  src/exec.c              run()
  src/xmem.c              xalloc and friends
  src/personality.c       personality (Mk2)
  src/seg.c               seginfo, blob (Mk1: segmap, farcall, farmap)
  src/xload.c             xload()
  src/console_proto.c     the CONSOLE protocol client
  src/console_io.c        console_puts, getchar, console_readline
  src/timer.c             the TIMER protocol client: timer_open, timer_now,
                          timer_us, timer_wait_us
  src/mouse.c             the MOUSE protocol client: mouse_open,
                          mouse_read, mouse_init, mouse_track; the
                          pointer: pointer_open, pointer_move,
                          pointer_hide
  src/key.c               the keyboard key decoder: key_pending,
                          key_poll, key_reset (key_get.c: key_get)
  src/joy.c               the JOY protocol client: joy_open, joy_close,
                          joy_read_call
  src/joy_read.asm        joy_read, the direct latch read
  src/joy_decode.c        joy_dirs, joy_key: the two readings of a byte
  src/serial.c            the SERIAL hold: serial_hold, serial_release
  src/serial_io.asm       serial_rts, serial_getc_wait, serial_putc,
                          serial_write: the held port, directly
  src/klibc/              one archive member per function
  src/kos_internal.h      SDK-private glue (not for programs)
  exe.mk                  the in-tree wrapper: sets the in-tree roots, builds
                          libkos from src/, includes mk/kos.mk
  tui/                    the TUI SDK: libtui and libtui_widgets (tui.md)
  widgets/                the widget layer's sources (part of the TUI SDK)
  gfx/                    the graphics SDK: libgfx (gfx-sdk.md)
    src/gfx.c             gfx_open, gfx_close, gfx_get_info, the state
    src/gfx_mode.c        gfx_set_mode, gfx_display_enable, gfx_show_page,
                          gfx_wait_vblank, gfx_wait
    src/gfx_palette.c     gfx_set_palette
    src/gfx_font.c        the 6x8 RAM font, the text pages, text_width
    src/gfx_font4.c       the 4x6 RAM font, the glyph calls' dispatch
                          (font + stale marks)
    src/gfx_atlas.c       gfx_text_atlas: the atlas layout
    src/gfx_pointer.c     gfx_pointer_shape, the pointer's table install
    src/gfx_upload_xmem.c gfx_upload_xmem (Mk2): an upload from an XMEM
                          object through a kept view
    src/backends/v9958/   the V9958 backend: the drawing, in assembly
      gfx_cmd.asm         gfx_begin/end/flush, gfx_clear, gfx_fill_rect,
                          gfx_copy_rect, gfx_rect/line/point, the issue
      gfx_ellipse.asm     gfx_ellipse, gfx_fill_ellipse
      gfx_text.asm        gfx_text, gfx_text_n, the scanline emit
      gfx_atlas_draw.asm  transparent text: the atlas builds and copies
      gfx_upload.asm      gfx_upload_begin/write/end (pixel streaming)
      gfx_upload_lz.asm   gfx_upload_lz (an LZ block, decoded and streamed)
      gfx_pointer.asm     gfx_pointer_show, gfx_pointer_hide
      v9958_gfx.c         mode, display, page switch and palette setup
      v9958_io.asm        the setup's port I/O, the font transposes,
                          the R#1 and pointer state bytes
  template/               the copyable minimal program (Makefile, hello.c)
  examples/               hello, fardemo, fardata, files

mk/kos.mk                 the program build rule (shipped in the SDK)
user/monitor/             the monitor and its private helpers
user/shell/               the native shell (main, parse, path, lookup,
                          builtin, fscmd, banner, logo - the banner's
                          logo lives in logo.c, generated from
                          konaos-logo-80x46.lmmc by tools/g6pack.py)
user/helloworld/          the demo image's Makefile and README
```

## 2. Include rules

A program compiles with exactly:

```text
sdcc -mz80 -c --nostdinc --Werror -I abi -I user/sdk/include -I <program dir>
```

- `#include "kos.h"` is the only header a program needs. It pulls in
  `kos/console.h`, `kos/fs.h`, `kos/ipc.h`, `kos/process.h`, `kos/seg.h`,
  `kos/xmem.h`, `klibc/string.h`, `klibc/fmt.h` and `klibc/stdio.h`. The
  diagnostic wrappers are not included: a program that needs them includes
  `kos/diag.h` itself, as the monitor does. `kos/stream.h` is the same
  deal for the stream measurement and planning calls (section 6.10).
- The SDK's `kos/*.h` headers include the matching `abi/kos/*.h` header,
  so each ABI declaration exists once. SDCC resolves a quoted include in
  the including file's directory first, which is how `kos/fs.h` reaches
  `abi/kos/fs.h` and not itself.
- A program may include its own headers, and a test program may add a
  narrow include root with `INCLUDES=`.
- A program never includes `kernel/`, `drivers/`, `formats/` or
  `platform/`: no `-I` is given for them, and `tests/test_sdk.py` resolves
  every quoted include of every program to prove it.
- There is no hosted C library: `--nostdinc` plus `klibc` (section 5). No
  `malloc`, no stdio streams, no floating point, no POSIX emulation.

## 3. The build rule: `exe_program`

```make
include user/sdk/exe.mk          # in the tree; the standalone SDK includes mk/kos.mk
$(eval $(call exe_program,NAME,DIR,SOURCES[,OPTION=VALUE ...]))
```

`SOURCES` are relative to `DIR`; `.c` goes through SDCC, `.asm` through
`sdasz80`. The rule links crt0 and the runtime object, then the program,
then any `LIBS=` archives in their declared order, then `libkos.lib`;
derives the manifest from the link map; and packs and validates
`build/user/NAME.exe`. Intermediates go to `build/user/NAME/`, so programs
build in parallel. Each declaration also defines a `NAME` target.

| option | default | meaning |
|---|---|---|
| `STACK=N` | `256` | the stack reservation |
| `SCRATCH=SYM:SIZE` | `kos_scratch:16` | the scratch symbol the packer must find in `0100h-1FFFh`; `SCRATCH=` declares none |
| `ENTRY=SYM` | `kos_entry` | the entry symbol |
| `NO_CRT0=1` | off | link no crt0; `ENTRY` names the program's own entry |
| `LOWBASE=ADDR` | `0x0100` | base of the SDK's 93-byte fixed low-data area |
| `CODEBASE=ADDR` | `0x015D` | base of code, just after the low-data area |
| `STAGE=1` | off | copy the packed program into the image's module directory so a system file's `store` can name it |
| `INCLUDES=a:b` | empty | extra include roots, for program-owned headers |
| `LIBS=a:b` | empty | optional SDK libraries in link order; each resolves to `lib/lib<name>.lib` (or the corresponding in-tree archive) |
| `TUI_GRID=CxR` | `85x26` | the libtui capacity: `tui` in `LIBS` links `lib/libtui_<C>x<R>.lib` (`128x35`), or `libtui.lib` for `85x26`; any other grid is a build error |
| `RESIDENT=SRC:SRC` | none | Zephyr-80: sources that stay resident: event handlers and anything else that must run while a far segment is mapped (architecture 7.2) |
| `PLACE=MOD=ZONE:…` | none | placement pins, colon separated: a program source (`view.c=far1`) or a library member (`libgfx.lib(gfx_text.rel)=home`) pinned to `resident`, `home` or `farN` on Zephyr-80, to `permanent` or a declared segment's name on Zephyr-80 Mk2. The member form is written as shown, parentheses included, with no shell quotes: the rule quotes each pin. A library built for another grid is named by its archive (`libtui_128x35.lib(tui_mouse.rel)`) |
| `HEADROOM=N` | `64` | the resident (Mk2: permanent) bytes a placed program's fill leaves unused (section 3) |
| `FAR1=SRC:SRC` … `FAR4=SRC:SRC` | none | Zephyr-80: hand-declared far-code sources of segment n, linked at `8000h` (section 6.6); such a program is not placed |
| `DATA1=SRC:SRC` … `DATA4=SRC:SRC` | none | Zephyr-80: far-data sources of data segment n, linked at `8000h` (section 12) |
| `BLOBS=a.bin:b.bin` | none | binary payloads bundled as plain data segments (at most 32 KiB each) |
| `SEGMENTS=FILE` | none | a hand-written JSON segment table, instead of the generated one |
| `ZONES=n=F+C[/code\|/data]:…` | none | Zephyr-80 Mk2 zones (section 7.1): at most four `name=FIRST+COUNT` items, DATA unless `/code`, ids 1-4 in order |
| `OVERLAYS=name@zone:…` | none | Zephyr-80 Mk2 CODE segments, each in a declared CODE zone |
| `DATASEGS=name@zone:…` | none | Zephyr-80 Mk2 bound DATA segments, each in a declared DATA zone; their sources hold `const` tables and zeroed objects. An item naming a CODE zone is a data-only CODE segment (section 6.6) |
| `PERMANENT=SRC:SRC` | none | Zephyr-80 Mk2: sources that stay permanent with their call closure (event handlers) |
| `PRIVATE=SRC:SRC` | none | Zephyr-80 Mk2: sources pinned to a CODE segment (`PLACE=SRC=seg`) whose data and constants link in that segment (section 3) |
| `STACK_TOP=ADDR` | `0xE000` | Zephyr-80 Mk2: the stack's exclusive top, in a permanent page; the primary image and BSS lie below the stack |

`ZONES=`, `OVERLAYS=`, `DATASEGS=`, `PERMANENT=`, `PRIVATE=` and `STACK_TOP=` are
build errors with `KOS_BOARD=mk1`. With `KOS_BOARD=mk2`, `FARn=`, `DATAn=`
and `RESIDENT=` are build errors naming their Mk2 spelling (`FAR1=` is
`ZONES=exec=4+2/code OVERLAYS=far1@exec PLACE=<source>=far1`, `DATAn=` a
DATA zone, `DATASEGS=` and `PLACE=`, `RESIDENT=` is `PERMANENT=`), and so
are the pins `resident`, `home` and `farN` to no declared segment of that
name.

The TUI libraries are optional SDK archives: `LIBS=tui` links the core
`libtui`, and `LIBS=tui_widgets:tui` links the procedural widget archive
before its core dependency.  Include `tui.h` for the core and
`tui_widgets.h` for widgets.  The application guide is
[tui.md](tui.md); a program that uses neither library pays no TUI code or
data cost.

The graphics SDK is the same deal: `LIBS=gfx` links `libgfx`, whose
program includes `kos/gfx.h` and calls `gfx_open` to take `/dev/video`
exclusively.  The design is [gfx-sdk.md](gfx-sdk.md); a program that
uses no graphics pays no gfx code or data cost.

The sound SDK follows the same shape: `LIBS=snd` links `libsnd`, whose
program includes `kos/snd.h` and calls `snd_open` to hold `/dev/sound`
exclusively.  The design is [snd-sdk.md](snd-sdk.md).  Notes compile
into per-voice bytecode programs at the call, the assembly tick engine
steps them through fixed per-voice descriptors (one envelope step per
logical tick, a 16-tick catch-up cap). Each voice compares and writes its
own changed registers in voice order; there is no changed-slot queue or
second flush walk. The costs, in T-states on the emulated 10 MHz CPU
with interrupts taken out (tests/test_snd.py pins them; the simulator
charges a conditional branch its taken cost): a tick with 12 waiting
voices about 207, 12 voices each stepping an attenuation about 9,990
(about 830 per voice), 12 notes starting about 18,600, one active step
plus one DIRECT byte about 1,770 over the idle tick, a four-chip
invalid-shadow rewrite about 4,550 inside its tick, and a ZVG wait tick
about 230 with about 27 per byte of a write run. The descriptors and the
level table's copy use 768 bytes of RAM.
Pre-rendered ZVGC v1/v2 streams (`snd_zvg_*`) play from a borrowed
reader through a 256-byte ring: `snd_service` prefetches in the
foreground, the assembly decoder consumes complete commands on the
tick, and the application times ticks with `snd_timer_period`; a
program that uses no sound pays no snd code or data cost.

ZTR songs use the same borrowed-reader model through `snd_ztr_*`.
Call `snd_ztr_open`, then `snd_ztr_prepare` (order 0), then
`snd_ztr_play`.  Deliver elapsed timer counts to `snd_tick` and call
`snd_service` only from the foreground.  Two 1,024-byte order buffers
hold the current and the next order's raw pattern streams (a 64-byte
table of per-channel cursors, then the streams); `snd_service` refills
one order per call, and the assembly tick decodes each channel's due
event through its cursor, so no C decode runs per tick.  A missing due
order at an order change mutes the song and enters
`SND_ZTR_UNDERRUN`; foreground service automatically resumes playback
at that order's first row once its buffer is published.  Pause/resume
holds and restores musical state, while stop silences the reserved
voices and releases their mask.  The source is borrowed and must
remain open until `snd_ztr_close`.

The ZTR tick is assembly from cursor decode through PSG output and
makes no reader call.  Across the complete 3,000-tick validation
windows, the medians are 17,139 (Night Market) and 11,133
(RunawayCircuit) T-states and the worst ticks 59,343 (36% of a
166,667-T-state 60 Hz frame) and 108,945 (65%).  Both worst ticks
exceed the 25% reporting threshold; the validation record contains
their profiles and preserves oracle semantics.  Opening a song
validates whole 255-byte windows with one reader call per window; it
is currently dominated by the largest-order scan and exceeds the
5,000,000-T-state target (see the validation record's profile).
The resident ZTR state includes bounded orders, instruments/macros, a
compacted pattern directory, divisor/loudness/channel pages and the
two order buffers; pattern streams remain in the source.

The shared read-at view is [kos/reader.h](include/kos/reader.h):
`kos_reader_t` borrows a source and reads it absolutely (`read_at`,
exact `size`, never closing it), and `kos_reader_read_full` retries
short reads until a range is complete.  The four adapters are
`kos_reader_from_handle`, `kos_reader_from_stdio`,
`kos_reader_from_kres` and `kos_reader_from_memory` (the handle and
memory constructors take a small caller-owned descriptor).  Each
adapter is its own archive member: including the header links nothing,
the memory member needs no other library, the handle member uses the
native file wrappers, the stdio member uses the buffered streams, and
the KRES member lives in `libkres` (`LIBS=kres`), so a program pays
only for the sources it reads.

The drawing pieces hang off the same library, and every routine that
draws or moves pixels is assembly, from the entry point to the port
(gfx-sdk.md 2.6).  `gfx_clear`, `gfx_fill_rect` and `gfx_copy_rect`
are the rectangle primitives (HMMV/HMMM; a copy chooses its direction
from the rectangles' overlap, and source or destination may sit on the
off-screen page).  A drawing call validates, builds the V9958's
register block and issues it as it returns; `gfx_begin`/`gfx_end`/
`gfx_flush` instead queue the ready blocks (32 of them, flushed in
order when full), which costs a copy per command and buys only the
deferral.  `gfx_upload_begin`, `gfx_upload_write` and
`gfx_upload_end` stream a rectangle's pixels straight to VRAM through
the data port (any chunk length, one address per row, the exact byte
count enforced), and `gfx_set_palette` programs the 16-colour mode's
palette.  `gfx_text` and `gfx_text_n` draw a string with a style: the
colours, a `font` (the built-in 6x8 CP850, or the 4x6 that fits 128
columns in the 16-colour mode) and a `flags` word; a zeroed style is
opaque 6x8.  Opaque text is scanline-major: one VRAM address per
scanline of the string, then an inner loop streams every glyph's
bytes - the code indexes the font's row page, whose byte indexes the
colour pair's expansion table, built when the pair changes - and
`gfx_text_width` measures a string in the font's pixels (6 or 4 per
glyph).  `GFX_TEXT_TRANSPARENT` draws only each glyph's foreground:
`gfx_text_atlas` hands libgfx an off-screen band, a font and a glyph
range, and each glyph is one LMMM with transparency (TIMP) from an
atlas of its colour, so colour-0 pixels leave the screen untouched.
The band must lie whole in one page's spare lines (212-255 or
468-511) and hold one atlas; an atlas is built on its colour's first
transparent use (one opaque string per atlas row) and rebuilt least
recently used when the band is full, and a glyph redefined since the
atlas was built is redrawn into every atlas at its next use, alone.
`gfx_font_set_glyph(font, code, rows)` installs a glyph (the low six
bits of each 6x8 row, the low four of each 4x6 row) into the font's
RAM copy, `gfx_font_reset_glyph` restores one glyph and
`gfx_font_reset` restores them all.  The shapes of gfx-sdk.md section
8.1 take an `enum gfx_op` (COPY or XOR) each: `gfx_rect` is four LINE
commands with each corner plotted exactly once, `gfx_line` and
`gfx_point` are one LINE or PSET from the endpoint coordinates,
`gfx_fill_ellipse` and `gfx_ellipse` walk the midpoint ellipse
incrementally and draw one span per scanline (COPY an HMMV over its
whole bytes with an LMMV for an odd 16-colour end dot, XOR an LMMV) -
the outline ellipse is the fill's boundary, at most two
non-overlapping pieces per scanline, so an XOR ellipse drawn twice
restores everything - and `gfx_fill_rect` takes the op, with HMMV for
an aligned COPY and the per-pixel LMMV otherwise.  In YJK only an
aligned COPY `gfx_fill_rect` is accepted; the other shapes are
-KOS_ENOTSUP.  `GFX_MODE_256x212_YJK_YAE` mixes a YJK picture with
16-colour palette pixels (gfx-sdk.md section 6.1): every call takes a
palette index, and a drawing changes only bits 7-3 of a four-pixel
group it covers in part (an AND 07h then an OR per COPY command, one
EOR per XOR), so the picture around it keeps its colour; opaque text
widens the string to its outer group edges in the background colour,
transparent text is an AND from a mask atlas then an OR from its
colour's, and copies and uploads move whole groups.

The costs, on the emulated 10 MHz CPU in T-states of CPU time with the
command engine's waits taken out (the simulator's V9958 peer
timestamps every register and status access; tests/test_gfx.py pins
them, tests/gfxprof.py profiles them), in the 16-colour mode: one
`gfx_fill_rect` ~1,850, one `gfx_line` ~1,700 (a 128-segment polyline
~262,000 with its caller's loop), a filled circle of radius 50
~274,000 and its outline ~315,000; a full 128-glyph 4x6 row ~76,000
(~590 per glyph) cached or with a fresh colour pair, 8 opaque 6x8
glyphs ~12,300, a call of 4 transparent glyphs ~8,200 (their LMMMs
run on the VDP), a 95-glyph atlas build ~73,000 - a once-per-
colour cost - and the stale redraw of a redefined glyph into seven
atlases ~46,000.  The 4x6 font's RAM pages are made at its first use
(~75,000 once).

Drawing is asynchronous: the backend waits for the VDP's command
engine before it starts each command, not after, so `gfx_end` (and a
call outside a batch) returns with the VDP still drawing and the CPU
runs while it finishes; every CPU VRAM path - the upload, the text
stream, an atlas build, the palette, a mode set, a page switch,
`gfx_close` - waits for the engine first, so it can never race a
running command.  `gfx_wait` waits for the last command to finish, for a program that reads VRAM
or times its frame.  Both drawing modes hold two 256-line pages, and
`gfx_show_page(0|1)` switches the displayed page at the next vertical
blank (it waits for the engine and the retrace, then writes R#2 -
atomic, no tearing; `gfx_get_info` reports the shown page);
`gfx_wait_vblank` waits for the start of the next retrace, for a
frame loop or a partial present: draw a band on the hidden page
(y + 256 for page 1), then `gfx_wait_vblank()` and `gfx_copy_rect`
it onto the shown page - the ~3.2 ms blank holds about two
full-width 16-colour rows of copy (measured on the board); small items
that change often (meters, counters, a scope) are drawn in place on
the shown page right after `gfx_wait_vblank()` instead.
Pictures come prepared: the
KIMG v1 format (`kos/kimg.h`) carries a header, an optional palette and
the payload in the mode's packing, `tools/kimg.py` converts
PNG/JPEG to it on the host (with Pillow; `--mode yae` for the YJK+YAE
mode), or wraps already encoded G6/G7/YJK/YAE
bytes with `kimg.py pack` (no Pillow), and `pview.exe` (UserSoftware/PView)
displays a picture file; the design is gfx-sdk.md sections 10-17.
`convert` optionally selects nearest/box/Lanczos resampling, unsharp masking,
and an optimized YJK chroma/luminance search. Defaults remain nearest, no
sharpening and fast YJK; quality options do not change KIMG v1 or `pack`.
`gfxdemo.exe` (UserSoftware/GfxDemo) is the whole surface in one
picture - clear, bars, copied fills, text in two colour pairs and an
application glyph drawn, restored and drawn again (gfx-sdk.md
section 23).
The packings are the V9958's own:

- **16-colour (G6):** two palette indices per byte, the left pixel in
  the high nibble.
- **256-colour (G7):** one byte per pixel, green in bits 7-5, red in
  4-2, blue in 1-0.
- **YJK:** one byte per pixel, the pixel's 5-bit luminance Y in bits
  7-3.
  - **Shared colour:** each run of four pixels (x a multiple of 4)
    shares two signed 6-bit colour differences in bits 2-0: K in the
    first byte (low bits) and the second (high), J in the third (low)
    and the fourth (high).
  - **Display:** the chip shows R = Y + J, G = Y + K and
    B = (5Y - 2J - K) / 4, clamped to 0-31.

There is no hand-written manifest: `tools/exemanifest.py` computes
`image_size = s__DATA - 0100h`, `bss_size = l__DATA` and
`entry_offset = ENTRY - 0100h` from the map, and `tools/exepack.py`
validates the container against the map's symbols, the scratch window
included.

**Segment rows.** Without `SEGMENTS=`, the rule generates the table: one
far-code row per `FARn=` (ids 1..k), then one mappable data row per
`DATAn=` (ascending), then one plain data row per `BLOBS=` file (in
order). `FARn=` and `DATAn=` options are numbered from 1 without gaps. With
`SEGMENTS=`, the file lists every row and the far-code rows must come
first, because a far segment's id is the number its `__banked` definitions
name.

**Placement on Zephyr-80.** A program that fits its bank links as it
always has. One that does not is placed automatically (architecture 7.2):
every program
object and linked library member gets a zone - resident (`0100h-7FFFh`
and `C000h-DFFFh`), home (`8000h-BFFFh` of its own bank) or a far
segment - and every call that crosses zones goes through a generated
veneer, so the sources stay plain C. The program says only what the
toolchain cannot know: `RESIDENT=` for its event handlers' sources, and
optional `PLACE=` pins. Its data and its constants are always resident
(a pointer may reach them from anywhere); an SDK library places as one
unit. Code whose address is stored in data is resident: a function
pointer may be called from any zone. The placer finds the program's own
(an address in a data or constant table, such as a `const` table of
handlers) and keeps the pointed-to code resident with the functions it
calls. An SDK library keeps its own tables in its code, where the placer
cannot tell them from instructions, so the SDK declares the members
reached through function pointers (`KOS_POINTER_MEMBERS_<library>` in
`mk/kos.mk`: libtui's `tui_mouse.rel`; libkres's `kres_reader.rel`,
`kres_mut.rel`, `kres_adapter.rel`, `kres_adapter_mut.rel`,
`kres_cache_xmem.rel`, `kres_catalog.rel` and `kres_xmem.rel`) and
every placed program that links the library gets them resident. The placer
fills what is left of the resident zone with the most-called code, counting
the veneers each unit creates, and stops `HEADROOM=` bytes short of the end
(64 by default); pins and the resident set that alone overflow the zone are
an error naming the pins and the bytes. A `PLACE=`
pin of such a unit to `home` or a far segment is refused, naming the unit
and the table that points at it; a pin to `resident` is redundant but
accepted. The link writes the placement (each module's zone and size, every
veneer) into `build/user/NAME/place/placement.txt`. A program with
hand-declared `FARn=`/`DATAn=` segments keeps its own layout and the far
link rule below.

**The link rule.** In a placed program a reference is direct only when
its target is resident or in the referrer's own zone; calls elsewhere go
through veneers, and data or code addresses cross zones only to resident
targets. The packer checks this from the relocations, naming the module
and symbol of a violation. A program with hand-declared segments keeps
its primary image and BSS below `8000h` and its stack base at or above
`C000h`. Either way the packer refuses a far area over 16 KiB or not
based at `8000h`.

**Placement on Zephyr-80 Mk2.** Every module is permanent or in a
declared segment (architecture 7.2.1):

```make
$(eval $(call exe_program,game,src,$(SOURCES),STACK=768,STACK_TOP=0x8000,ZONES=exec=4+2/code:story=6+1/data,OVERLAYS=vm@exec:ui@exec,PERMANENT=events.c,PLACE=vm.c=vm:menu.c=ui))
```

The permanent runs are the pages below the stack base that no zone
covers, and permanent code, constants and data use all of them. The
runtime, the `PERMANENT=` sources, the `permanent` pins and every module
whose code address is a value (a function pointer in data or constants,
an SDK-declared pointer member, an address another module's code loads,
or a program source loading its own label's address) are permanent with
their static call closure; a pin of one to a segment is refused with the
chain that made it permanent. A pointer member the SDK declares with
the members that call through its pointers, `MEMBER@CALLER+CALLER`
(libkres: `kres_catalog.rel@kres_util.rel`,
`kres_xmem.rel@kres_load.rel+kres_catalog.rel`), is permanent the same
way unless a `PLACE=` pin holds it in a CODE segment: its pointers are
then called only while that segment is shown. Its declared callers
follow it into the segment; one pinned elsewhere or permanent is
refused, naming the member, the caller and where the caller is, and so
is an address of the member's code taken from another segment. A
program that links libkres's catalog cache and loader keeps them out of
the permanent image with
`PLACE=libkres.lib(kres_catalog.rel)=kres:libkres.lib(kres_xmem.rel)=kres`
and `kres_util.rel`, `kres_load.rel` and the code that hands the
`kres_span_xmem` table over in segment `kres`. The rest stays permanent while it fits with
the veneers it creates and `HEADROOM=`, the most-called first, and is
then grouped along the call graph into the declared CODE segments. A
plain program that fits one run links as written; one that does not, with
nothing declared, gets the plan `ZONES=exec=4+2/code` with overlays
`ovl1`, `ovl2`, ... as needed, and `placement.txt` starts with that
complete declaration. A program that declares its layout never gains a
zone or a segment. A call or jump into another CODE segment goes through
a generated permanent veneer; code reads a DATA segment's symbols
directly while its view is open. A `DATASEGS=` item naming a CODE zone
is a data-only CODE segment: its sources' `_DATA`, `_RCONST` and `_CODE`
areas (no code bytes) link at the zone base in `PLACE=` order as its
image, zeroed storage (`.ds`) included as zero bytes, with no zeroed
tail; its id follows the `OVERLAYS=` segments and precedes the DATA
segments, and its row is an ordinary CODE row
(`placement.json` marks it `data_only`). Any module may address its
symbols. A program source's data and constants are permanent (a pointer
may reach them from anywhere) unless `PRIVATE=` names the source: a
`PRIVATE=` source pinned to a CODE segment links its `_RCONST` in the
segment's image and its `_DATA` in the segment's zeroed tail, and every
reference to them must come from code or tables placed in that segment;
one from elsewhere is refused, naming the symbol and the referrer, and so
is a `PRIVATE=` source not pinned to a CODE segment. The source hands no
pointer to that data to code that runs while another segment is shown.
Refused, with the module, area, symbol,
segments and zone: a relative branch into another segment, the address
of segment code, a constant or data address into a segment, a segment
over its zone, a `DATASEGS=` source with code, a stack on a zone page,
a call or jump into a data-only segment,
an undefined symbol and more than eight rows. A `__banked` function in a
CODE segment gets the segment's id as its bank ordinal (`b_<fn>`), and
the placement records the ordinal-to-segment table.

**Data zones.** A program built with `ZONES=` (section 7.1) keeps every
primary byte off its zone pages: the packer refuses an area with a size
(code, constants, data, BSS), a linked byte outside the segments, the
syscall scratch or a stack byte in a zone page, naming the zone and the
area, address or stack.

The rule file is a prerequisite of the archive and of every link script,
so editing it rebuilds `libkos` from scratch and relinks every program.

## 4. Startup, arguments and exit

The kernel enters the program at `kos_entry` (crt0, linked first) with
`HL = 0080h`, the startup block (`docs/abi.md` section 5.4):

1. crt0 stores `HL` for `startup()`;
2. it checks `version == 1` and `tail_length <= 125`; anything else is
   treated as an empty command line;
3. on Zephyr-80 Mk2 it calls `kos_seg_start`: in a program with CODE
   segments this fills the veneer engine's view cache (section 6.6), in
   any other program it returns at once;
4. it copies the tail into the SDK's own 127-byte buffer and runs
   `splitargs(tail, argv, KOS_ARGV_MAX)` over the copy, in place, so
   `argv` points into program data and survives later syscalls;
5. it calls `main(argc, argv)` with `argc` clamped to `KOS_ARGV_MAX` (16);
6. it calls `exit` with `main`'s return value, and halts if that returns.

`argv` holds the tail's words only: the kernel passes no program name, so
`argv[0]` is the first argument and a program run with no arguments sees
`main(0, argv)`. A program that ignores its arguments may write
`int main(void)`.

**Splitting rules** (runtime policy, not ABI): words are separated by
spaces or tabs; a single quote toggles a literal section; a double quote
toggles a quoted section whose separators are literal and inside which
`\"` and `\\` are escapes; outside both quotes `\x` is a literal `x`;
adjacent pieces join (`ab"c d"e` is one word, `abc de`); `''` and `""`
are empty arguments; an unterminated quote runs to the end.

**The boot launcher's policy follows the image's system file.** A program
that is the image's boot program and exits normally gets one of two
treatments, and the launcher's line precedes each:

```text
boot: /system/shell.exe exit 0        (production: started again)
boot: /system/hello.exe exit 0        (an acceptance image: the monitor follows)
```

The line names the boot program and its status; a run that cannot start
prints `boot: <path> failed <n>` and falls back to the monitor instead. In
every case an exit returns the process slot, the bank, the handles and the
CWD before the next program starts.

## 5. `klibc`

One archive member per function, so a program links only what it calls.
Nothing allocates.

`klibc/string.h`:

```c
unsigned int strlen(const char *s);
int  strcmp(const char *a, const char *b);
int  strncmp(const char *a, const char *b, unsigned int n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
void *memcpy(void *dst, const void *src, unsigned int n);
void *memmove(void *dst, const void *src, unsigned int n);
void *memset(void *dst, int c, unsigned int n);
int   memcmp(const void *a, const void *b, unsigned int n);
unsigned int strlcpy(char *dst, const char *src, unsigned int size);
unsigned int strlcat(char *dst, const char *src, unsigned int size);
```

`klibc/fmt.h`:

```c
void utoa(char *dst, unsigned int value, unsigned char base,
          unsigned char width, char pad);
void ultoa(char *dst, unsigned long value, unsigned char base,
           unsigned char width, char pad);
void itoa(char *dst, int value, unsigned char base,
          unsigned char width, char pad);
void ltoa(char *dst, long value, unsigned char base,
          unsigned char width, char pad);
int  printf(const char *fmt, ...);
int  snprintf(char *dst, unsigned int size, const char *fmt, ...);
```

`printf` supports `%s %c %d %u %x %ld %lu %lx %%` with an optional width
and a `0` pad flag (`%05d`, `%4s`), and writes through `putchar` - so its
output is line-buffered with everything else on the console (section
6.1). `snprintf` uses the same formatter into a bounded buffer that is
always NUL-terminated. Integer division and modulo helpers (`__divuint`,
`__moduint`, `__divulong`, ...) are provided in `klibc`, built from shifts
and subtraction.

`klibc/stdio.h` is the buffered file layer (an ISO C subset; no
allocation):

```c
typedef struct kos_stream FILE;            /* four streams, one pool     */
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define EOF (-1)
FILE  *fopen(const char *path, const char *mode);   /* "r" "w" "a", 'b' ok */
int    fclose(FILE *stream);                        /* flush + close       */
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream);
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);
int    fgetc(FILE *stream);   int getc(FILE *stream);
int    fputc(int c, FILE *stream);   int putc(int c, FILE *stream);
char  *fgets(char *dst, int size, FILE *stream);
int    fputs(const char *src, FILE *stream);
int    fflush(FILE *stream);                        /* NULL: everything    */
int    feof(FILE *stream);    int ferror(FILE *stream);
int    fseek(FILE *stream, long offset, int whence);
long   ftell(FILE *stream);   void rewind(FILE *stream);
```

`fopen` takes one of the four streams (`NULL` when the pool is full or
the open failed); each carries its own 512-byte buffer, so a read is one
card read per 512 bytes and a write leaves when the buffer fills, at
`fclose`, at `fflush` and at exit. A read or write of a buffer or more
bypasses the buffer and moves the bytes once, straight into or out of the
caller's memory. `fread` and `fwrite` treat `size * nmemb` as one run of
bytes whatever the item size, so `fread(p, 1, n, f)` and `fread(p, n, 1, f)`
make the same backend requests; the result is the count of whole items, and
the bytes of a partial final item are still consumed (read) or accepted
(written). The caller's range `size * nmemb` must fit the 64 KiB address
space; the sum is formed in groups of at most 65535 bytes, so it never wraps.
Measured on the simulator (`tests/perf_os_sdk.py`: the call's entry to its
return, a freshly opened stream, 4,096 bytes of a file the driver's cache
holds, interrupts masked), `fread` costs about 190,000 T-states on Mk2
(Mk1 about 387,000) whether it asks for 4,096 one-byte items or one
4,096-byte item, and `fwrite` of the same bytes to a card file about
892,000 (Mk1 1,085,000), most of it the card writes; `fputs` of 512
characters into an empty buffer costs 137,929 (Mk1 160,627).
`fseek` flushes pending writes and drops the read
buffer, so the next read starts where it says; `ftell` is the logical
position, counting the bytes still buffered either way. `feof`/`ferror`
report the stream's state, and a call that cannot report an error through
its ISO result returns the negated native code.

A program that never calls `fopen` links none of these members; one that
does gets the exit flush for free, because `exit` calls the console
flush and that calls back into the stream layer when it is linked
(section 8).

One trap: the runtime provides 16-bit multiply helpers (`__mulint`, member
`klibc/mul`) and division helpers, but no 32-bit multiply. A 16-bit variable
product links `__mulint`; a 32-bit product becomes a call to `__mullong`,
which no member defines, so such a program does not link. Products of a
value and a small constant fit only when the low byte matters or the
constant is a power of two (a shift); otherwise write the shift-and-add
loop (the stream layer's `stream_plan` does, section 6.10).

A compiler trap: SDCC 4.5.0 (`-mz80`) miscompiles a compare-then-store on
byte globals against an array element. `if (x != arr[i]) { x = arr[i]; ... }`
stores the difference `arr[i] - x` into `x`:

```c
unsigned char a, b, c[4];
void f(void) { if (a != c[0]) { a = c[0]; b = 0; } }
/* ld a,(#_c+0) / ld hl,#_a / sub a,(hl) / ret Z / ld (_a+0),a */
```

Compared against a scalar the code is correct; otherwise put the
assignment in a function of its own.

## 6. The `libkos` API

Every wrapper keeps its argument block in the low-window scratch and
returns the result or `-errno`.

### 6.1 Console and process (`kos/console.h`)

```c
void exit(int status);                                  /* does not return */
int  reboot(void);       /* does not return; -KOS_EBUSY while the RT interrupt is held */
int  getinfo(struct kos_info_record *record);
int  console_write(const char *buf, unsigned int len);  /* CONSOLE WRITE   */
int  console_render(const void *stream, unsigned int len); /* one render txn */
int  console_info(struct kconsole_info *out);           /* grid, capabilities */
int  console_read(char *buf, unsigned int len);         /* READ, no wait   */
int  console_poll(void);                                /* POLL            */
int  putchar(int ch);                                   /* buffered; returns ch */
int  console_flush(void);                               /* write it out now */
int  getchar(void);                                     /* waits           */
int  console_puts(const char *text);                    /* no newline added */
int  console_readline(char *buffer, unsigned int capacity);
```

The console functions speak the `CONSOLE` protocol through the standard
handle; a process without one gets `-KOS_EINVAL`. `console_readline` edits
one line (backspace, DEL, CR/LF, a bell on overflow; `KOS_LINE_MAX` is 80);
it is the monitor's input loop.

`console_render` is the low-level entry used by `libtui`; its versioned byte
layout is in `kos/console_render.h`. It flushes buffered console bytes first,
then submits exactly one descriptor. A backend without the extension returns
`-KOS_ENOTSUP`. `console_info` returns the console's text grid and
capabilities (`struct kconsole_info`, also in `kos/console_render.h`):
columns, rows, the attribute bits a render record may use and whether
RENDER is served. Render streams contain absolute TEXT spans, in-place INVERT
spans, cursor/attribute STATE, and a full-width one-row SCROLL region; every
record is validated against the reported grid before the backend changes it.

Output is line-buffered: `putchar`, `console_puts` and `printf` collect
into a 128-byte per-program buffer, and it is written out when it fills,
at a `'\n'`, before every console read (`getchar`, `console_read`,
`console_poll`, `console_readline`), before `run`, and at exit. So a
prompt written without a newline still arrives before the input it asks
for, and a child started by `run` never prints ahead of its parent's
pending bytes. `console_write` of more than the free space flushes first
and then sends its bytes directly (one call, not one per buffer). The
error of a write that a flush made is returned by the call that flushed:
`console_write` and `console_flush` return it, `putchar` keeps returning
its byte. A program that faults loses the bytes it has not flushed;
`console_flush` sends them on demand, and `fflush(NULL)` flushes both the
console and every open stream (section 6.10).

### 6.2 Files (`kos/fs.h`)

```c
int  open(const char *path, unsigned char flags);   /* bind + FILE check */
int  close(unsigned int handle);                    /* sync + unbind     */
int  read(unsigned int handle, void *buffer, unsigned int length);
int  write(unsigned int handle, const void *buffer, unsigned int length);
long seek(unsigned int handle, long offset, unsigned char whence);
int  sync(unsigned int handle);
int  truncate(unsigned int handle, unsigned long length);
int  stat(const char *path, struct kfs_stat *out);
int  mkdir(const char *path);
int  rmdir(const char *path);
int  unlink(const char *path);
int  rename(const char *oldpath, const char *newpath);
```

Paths are at most 127 bytes; a longer or empty one is refused locally with
`-KOS_EINVAL`. `docs/filesystem.md` has the semantics.

A `read` that fails (a negative result) leaves the bytes of the requested
range unspecified: a device can deliver a block straight into the buffer
and judge its packet only once the bytes have landed. Bytes outside the
range are never changed, and the file position stays where it was. A
short count means the bytes it names arrived and the rest of the range is
untouched by that read.

### 6.3 Objects and the namespace (`kos/ipc.h`)

```c
int bind(const char *path, unsigned int flags, unsigned char *type);
int call(unsigned char handle, struct kos_ipc_request *req);
int unbind(unsigned char handle);
int list(const char *path, unsigned int *cookie,
         struct kos_ns_entry *out, unsigned int max_entries);
int chdir(const char *path);
int getcwd(char *buffer, unsigned int length);
```

```c
struct kos_ipc_request {
	struct kos_ipc_frame frame;   /* 32 bytes, abi/kos/ipc.h  */
	void *buffer;                 /* the call's one buffer    */
	unsigned int length;          /* 0 = no buffer            */
	unsigned char direction;      /* KOS_IPC_DESC_IN or _OUT  */
};
```

`call` returns the IPC status: the driver's result, or a negated `KOS_E*`
refusal; a request that never reached the IPC layer is mapped to `-errno`
too, so a driver error and a malformed request are never confused. The
buffer may be anywhere in `0100h-DFFFh` or in common memory; the nucleus
picks the copy path. Standard handles 1 and 2 exist before the first
`bind`.

### 6.4 Processes (`kos/process.h`)

```c
#define KOS_ARGV_MAX 16
struct kos_startup *startup(void);
int  splitargs(char *tail, char **argv, int max);
int  run(const char *path, const char *args);
void idle(void);
void idle_input(void);
void idle_input_ready(void);
```

`run` runs a child synchronously with a raw tail (NULL or empty for none)
and returns the child's exit status or `-errno`. A path over 127 bytes or a
tail over 125 is refused locally.

`idle` waits for the next interrupt (`HALT`). A program waiting on input
calls it between empty polls:
- **Why:** the program then polls once per interrupt (the timer's tick at
  least, 156.25 Hz) with the CPU halted in between, instead of spinning
  through system calls. A spinning loop's bus activity falls in the audio
  band, and the sound card picks it up.
- **Events:** they are delivered at the interrupt's return as usual, so
  music driven by timer events keeps playing.
- **When it halts:** only where an interrupt is sure to come, that is
  where the system has the timer (`/dev/timer`, asked once) and
  interrupts are enabled. Otherwise it returns at once.

`idle_input` paces an input wait further: call it between empty input
polls, and `idle_input_ready` when input arrives. `getchar` (and with it
`console_readline`, so the shell's prompt) waits this way:
- **Idle:** it waits 16 interrupts before the next poll, about 10 polls
  a second on the tick. The poll itself is bus activity in the audio
  band; at the per-tick rate (156 a second) it is audible.
- **Typing:** for about a second after input it waits one interrupt, so
  keys respond per tick. A first key after a pause is read within about
  100 ms.
- **Nothing is lost:** keys wait in the IO controller's queue.

### 6.5 Extended memory (`kos/xmem.h`)

```c
int xalloc(unsigned int size, unsigned int flags);
int xfree(unsigned int handle);
int xread(unsigned int handle, unsigned long offset, void *buffer,
          unsigned int length);   /* Mk1: unsigned int offset */
int xwrite(unsigned int handle, unsigned long offset,
           const void *buffer, unsigned int length);
int xinfo(unsigned int handle, struct kos_xmem_info *out);
int xmap(unsigned int handle, unsigned int *address);         /* Mk1 */
unsigned char aperture_open(unsigned char token);             /* Mk1 */
void aperture_close(unsigned char previous);                  /* Mk1 */
int personality(const struct kos_personality_page *pages, unsigned char count,
                unsigned int entry);              /* Mk2; returns only on a refusal */
```

On Zephyr-80 Mk2 `xalloc(units, KOS_XMEM_FLAG_UNITS)` reserves an object
of 1 to `KOS_XMEM_MAX_UNITS` (16) 8 KiB units, up to 128 KiB (a size in
bytes stays at 56 KiB); `xinfo` then reports units. `xread` and `xwrite`
take a 24-bit `unsigned long` offset there, so every byte of such an
object is reachable, and an offset or range outside the object is
`-KOS_EINVAL` before any byte moves. Mk1 refuses `KOS_XMEM_FLAG_UNITS`
(`-KOS_EINVAL`) and keeps the 16-bit offset.

On Zephyr-80 (Mk1) a mappable object (`KOS_XMEM_FLAG_MAPPABLE`) is
opened in the far aperture at 8000h: `xmap` returns its token and
address, and `aperture_open`/`aperture_close`, register-only, write the
latch value to the memory-control port and restore it; both keep `DE`
and `HL`. Zephyr-80 Mk2 has no aperture: `xmap`, `aperture_open`,
`aperture_close` and `KOS_XMEM_FLAG_MAPPABLE` are not in its SDK (the bit
is an unknown flag, `-KOS_EINVAL`), and a program shows an object through
views.

On Zephyr-80 Mk2 a **view** shows a range of an object in one of the
program's data zones (section 7.1):

```c
struct kview { unsigned char id; unsigned char zone; void *ptr; unsigned int length; };
int xview(unsigned int handle, unsigned long offset, unsigned int length,
          unsigned char zone, struct kview *v);   /* prepares v: 0 or -errno */
int vopen(const struct kview *v);                 /* 0 or -errno */
int vclose(const struct kview *v);                /* 0 or -errno */
int vreplace(const struct kview *top, const struct kview *v);   /* 0 or -errno */
int vfree(struct kview *v);                       /* 0 or -errno; clears v->id */
```

`xview` checks the object range once (`SYS_VIEW_PREPARE`, `docs/abi.md`
section 8.3) and fills `v`: `ptr` is where `offset` appears (the zone base
plus `offset % 8 KiB`) and `length` the bytes valid from there, at most
the request, the zone's end and the object's end. A bad handle, an
undeclared zone, an offset outside the object or a zero length is
`-KOS_EINVAL`, and `-KOS_ENOSPC` means every view of the system
(`KOS_VIEW_MAX`) is taken. Nothing is mapped yet. `vopen` shows the view
in its zone and `vclose` restores what the zone showed before: a zone's
views stack, so the last one opened is the one closed (`-KOS_EBUSY`
otherwise, and for opening an open view); `-KOS_EINVAL` is a view that is
not prepared or not open. `vreplace(top, v)` shows `v` in the place of
`top`, the last view opened on their zone, in one operation: the zone's
entries are written once, `top` is closed and the view below it stays
(`v` is checked as `vopen` checks it; `-KOS_EBUSY` when `top` is not the
zone's last opened view, `-KOS_EINVAL` when the zone shows none or `v`
is in another zone). A program paging through an object swaps one view
for the next this way. All three are register-only: `RST 28h` with
`H = 1` (open), `2` (close) or `5` (replace, `E = top->id`) and
`L = v->id`, no syscall. `v->ptr` and
`v->length` hold while `v` is the last view opened on its zone, and a
syscall buffer inside an open view is the object's bytes. A prepared view
opens and closes any number of times until `vfree` releases it
(`-KOS_EBUSY` while it is open), its object is freed or the program exits.
Zones are independent: views on different zones may be open together.
Loading a file into a large object is one pass through a view:

```c
#include "zones.h"                    /* ZONES=story=2+3 */
struct kview v;
int h = xalloc(3, KOS_XMEM_FLAG_UNITS);   /* 24 KiB */
xview(h, 0, 0x6000, ZONE_STORY, &v);
vopen(&v);
read(fd, v.ptr, v.length);
vclose(&v);
```

`personality` hands the Zephyr-80 Mk2 to another machine (`docs/abi.md`
section 8.4): `pages[n]` names the object page (`handle`, `page`, the
8 KiB unit of the object) that becomes `n * 2000h` of the personality's 64 KiB
space, `count` is `KOS_PERSONALITY_PAGES`, and the CPU continues at
`entry` there with interrupts masked and `IM 1`, KonaOS's interrupt and
NMI sources stopped. It does not return; a reset leaves the
personality. A refused list returns `-KOS_EINVAL` with KonaOS intact (a
wrong count, a freed or foreign handle, a page past its object); Mk1
returns `-KOS_ENOSYS`. The program sets the video chip up for that
machine before the call, and nothing draws on the console after that.

### 6.6 Segments and far code (`kos/seg.h`)

```c
int  seginfo(unsigned int segment, struct kos_seg_info *out);
int  blob(unsigned int n);
int  xload(const char *path, unsigned int flags);
/* Zephyr-80 (Mk1) only: */
int  segmap(unsigned int segment);
typedef int (*kos_far_fn)(int, int);
int  farcall(unsigned int segment, kos_far_fn entry, int a, int b);
void *farmap(unsigned int n, unsigned char *prev);
void farunmap(unsigned char prev);
#define KOS_RT_EFARMAP 0x30
```

**Zephyr-80 Mk2.** A program's CODE segments (`OVERLAYS=`, section 3)
run in their CODE zones. A call into one from another segment is either
a placer veneer (any plain C call the placer routes, section 3) or a
`__banked` call:

```c
extern int far_main(int a, int b) __banked;   /* in a PLACE=src=seg source */
result = far_main(a, b);
```

SDCC emits `ld e,#b_<fn>` / `ld hl,#_<fn>` / `call ___sdcc_bcall_ehl`;
the placer gives each CODE segment's sources the segment's bank ordinal,
so `b_<fn>` names the segment, and a `__banked` definition in permanent
code has ordinal 0, a plain call. Both kinds of call activate the CODE
view the loader prepared for the segment (`RST 28h` ENTER, `docs/abi.md`
section 8.3), run the target with the caller's registers and stack
arguments, and end the activation (LEAVE) before the caller resumes:
results come back in `A`, `DE` or `DEHL` with the flags. crt0 fills the
SDK's view cache before `main` (one `SYS_SEG_INFO` per CODE segment,
`kos_vcall_init` through crt0's `kos_seg_start` hook), so a call makes
no syscall. Calls nest up to 16 deep, across zones and back into the
same zone (A -> B -> A). A refused activation or a 17th nested call
cannot return a value of the callee's type: the program ends with
`KOS_EFAULT`, no target run. Segment code may call permanent code
directly and make syscalls; a buffer in a zone is what the zone shows.
`seginfo` gives each segment's object handle, zone, base and, for CODE,
its view. A bound DATA segment (`DATASEGS=`) is shown in its zone by a
view of its handle (`xview`, section 6.5); `blob(n)` is the n-th
`BLOBS` file's handle. A data-only CODE segment (`DATASEGS=` naming a
CODE zone) holds no code: the program shows it with `RST 28h` ENTER of
the view `seginfo` returns and ends the showing with LEAVE; its handle
takes `xwrite`/`xread` at any time. Code that runs in the same zone
cannot see it while it is entered, so permanent code (or code in another
zone) reads and writes it. A `PRIVATE=` source's data and constants
(section 3) live in its CODE segment and are visible only while that
segment is shown. `seginfo` and `blob` are leaf library code, placed with
their callers.

**Zephyr-80 (Mk1).** A function defined `__banked` in a `FARn=` source is
called as plain C; the SDK's trampoline (`src/bcall.asm`) keeps one token
per segment (only the first call of a segment costs a `SYS_SEG_MAP`),
opens the aperture, calls, and restores the caller's mapping. A banked
call that names no far segment reports `KOS_RT_EFARMAP` (an SDK-level
code outside the syscall error range) and does not run. **`farcall`** is
the primitive under it: it maps a segment, calls a far entry by its
linked address and restores the caller's mapping. Far code may call
primary code directly and make syscalls, whose buffers follow the
buffer-identity rule while the aperture is open. `farmap`, `farunmap`,
`blob` and `xload` are section 12.

### 6.7 Diagnostics (`kos/diag.h`)

`diag_mem_read`, `diag_mem_write`, `diag_io_in`, `diag_io_out`,
`diag_bank_info` and `diag_system_info`, with their blocks in
`abi/kos/diag.h`. Recovery tools only; `kos.h` does not include them.

### 6.8 The monotonic clock (`kos/timer.h`)

```c
int  timer_open(void);                       /* bind /dev/timer          */
int  timer_now(int handle, uint32_t *now);   /* 25.6 µs counts           */
uint32_t timer_us(uint32_t counts);          /* counts scaled to µs      */
int  timer_wait_us(int handle, uint32_t us); /* polling wait, bounded    */
```

The clock wraps after about 30.5 hours; elapsed times are unsigned
differences. `timer_us` is exact to the count and valid for elapsed times
under about 71 minutes (its largest partial product is 32 bits).
`timer_wait_us` polls `now`, so its resolution is one call. It returns 0
when the wait was served, the negated error when a reading failed, and
`-KOS_ETIMEDOUT` when the clock stops: a reading has to move by one tick
(250 counts) within 100,000 consecutive readings, so a dead or frozen
clock never hangs the caller. A build without the timer driver answers
`-KOS_ENOENT` or `-KOS_ENODEV` from `timer_open`.

### 6.9 Device events (`kos/event.h`)

```c
typedef void (*kos_event_handler_t)(unsigned int count,
                                    unsigned int missed);
int notify(int handle, kos_event_handler_t handler);
int timer_event(int handle, uint32_t period_counts);
```

`notify` subscribes `handler` to the events of a bound device handle; a
second call replaces the handler, and `notify(handle, 0)` unsubscribes
(`docs/abi.md` section 6.7 has the whole contract). `timer_event` arms
the timer driver's event timer with a period in 25.6 µs counts - 782 is
20 ms - and 0 stops it. A handle that holds `/dev/video` exclusively
(`KOS_BIND_EXCLUSIVE`) receives the V9958's frame interrupt instead: the
program enables it (IE0, R#1 bit 5) and gets one event per frame
(`docs/devices.md`, section 6). Both return 0 or a negated error; a handle that
is not bound to an event-serving endpoint is `-KOS_ENOTSUP`, and the
four subscription slots being taken is `-KOS_ENOSPC`.

The handler runs on the program's own stack, not on an interrupt stack,
and it runs *instead of* the interrupted code: what it leaves on the
stack stays there when the interrupted code resumes. It may call the
SDK - that is what a handler's own console write or clock read is - but
each call and each delivery is one more frame below the 24-byte delivery
frame (22 bytes on Mk2), so the stack reservation (`EXE_STACK` bytes, 384 by default) has
to carry the program's own depth plus the handler's. It must not return
through a setjmp-style escape or long-jump out: the nucleus restores the
state it suspended when the handler returns normally, and a handler that
never returns leaves the delivery open.

Events coalesce: `count` is how many arrived since the last delivery and
`missed` how many were dropped (a child was running, or the subscription
went away), both saturating at `FFFFh`, and both are *since the last
delivery*: a program that wants a running total adds them up.  Nothing
queues, so a handler that is slower than its period simply sees a larger
`count`, and reading the clock in the handler is exact to the count - the
delivery point is the only delay.

The frame is built below the interrupted stack pointer and the handler
runs below it, so the program's stack must not lie in the `8000h-BFFFh`
aperture (the link rule and the SDK's stack reservation already keep it
out).  The trampoline and `EVENT_RETURN` live in `libkos`, which every
program links; a program never writes its own.

The trampoline also saves the SDK's fixed low argument-block area
(`_KOS_SDK_DATA`, 93 bytes, section 7) into a per-program `_DATA` buffer
before it calls the handler and restores it after.  Every SDK wrapper
stages its request there and then does `RST 30h`, and that staging is
exactly what a delivery can land on: without the snapshot a handler that
calls the SDK would clobber the interrupted call's staged request - or
the reply it is about to read.  Two 93-byte LDIRs per delivery, about
1,970 T-states each, or 2% of the CPU at a 50 Hz period.

### 6.10 Streams: measurement, planning and batching (`kos/stream.h`)

A stream never needs the clock. `fmeasure(stream, timer)` opts one in;
from then on every refill (the read that fills its buffer) is timed with
the TIMER driver, and `fstats(stream, &stats)` reports the set: how many
refills, and the fastest, mean and slowest in 25.6 µs counts.

`stream_plan` turns that - or a figure the caller brings, such as a
card's measured block time - into what a consumer needs to read a file
without starving:

```c
struct kos_stream_need {            /* in */
    unsigned long rate;  /* B, bytes per second the consumer needs */
    unsigned int period; /* T, the period it must be served within, counts */
    unsigned int chunk;  /* C, the refill size, bytes (512) */
    unsigned int mean;   /* t_mean, mean refill time, counts */
    unsigned int worst;  /* t_worst, worst-case refill time, counts */
    unsigned int safety; /* factor for the pre-fetch; 0 selects 2 */
};
struct kos_stream_plan {            /* out */
    unsigned long bytes_per_tick_millis;  /* b = B*T, in milli-bytes */
    unsigned int  ticks_per_refill;       /* n = floor(C / b) */
    unsigned long prefetch;               /* P = safety*B*t_worst + C */
    unsigned long startup_ms;             /* P / R, R = C / t_mean */
    unsigned int  utilisation_pct;        /* U = B / R, in percent */
    unsigned char feasible;               /* U < 50 % */
};
int fmeasure(FILE *stream, int timer);
int fstats(FILE *stream, struct kos_stream_stats *stats);
int stream_plan(const struct kos_stream_need *need,
                struct kos_stream_plan *plan);
```

Read the plan as: eat `n` ticks' worth of bytes, then refill in one
`C`-byte read, right after the tick - a refill that runs longer than `T`
makes the next tick late, never lost. `P` is what has to be in hand
before the consumer starts, so the *worst* refill never starves it, and
`startup_ms` is how long getting `P` together takes at the measured mean
rate. A plan that is not feasible is not an error: it says this medium
cannot serve this consumer with the safety asked for.

Two fixtures, with the mean taken from the card benchmark this SDK was
written against (512-byte reads at 18.5 ms mean, 150 ms worst; the TIMER's
20 ms period is 782 counts, and 100 KiB over 180 s or over 30 s is
570 B/s or 3 413 B/s):

| consumer | b (milli-B/tick) | n | P | U | start-up |
|---|---|---|---|---|---|
| 100 KiB / 180 s | 11 370 | 45 | 1 024 B (2 chunks) | 2 % | 37 ms |
| 100 KiB / 30 s | 68 325 | 7 | 1 536 B (3 chunks) | 12 % | 55 ms |

The slower consumer is served a refill every 45 ticks and pre-fetches two
chunks; the faster one needs three chunks in hand and gives the medium 12 %
of its time. Ask for 20 000 B/s on the same card and the same arithmetic
answers U = 72 %, `feasible` = 0, with a pre-fetch of 6 656 B - the honest
answer for a consumer past what the card can do.

**Batch your I/O.** The costs that matter are per *call*, not per byte:
one console write costs about 15 000 T-states however few bytes it
carries, and one card read costs about 30 000 plus the block. That is why
`putchar` and `printf` buffer a line at a time, why a `read` of a block
is worth much more than a byte loop, and why the buffered streams exist:
`tests/bench/iobench.c` (run in the filesystem image by
`tests/test_io_sim.py`'s bench replay, and on a card from the owner's
copy) measures the patterns on the machine. Measured in the simulator,
per byte: `putchar` about 1,330 T-states (one console call per 128-byte
line), a one-byte `read` about 29,000, `getc` on a buffered stream about
2,600, and 512-byte `read`s about 1,170 - a byte-at-a-time `read` pays
the call overhead per byte, while `getc` pays it once per 512.

### 6.11 The sound card (`kos/sound.h`)

```c
int sound_open(unsigned char exclusive);
int sound_close(int handle);
int sound_info(int handle, struct ksound_info *info);
int sound_write(int handle, const struct ksound_write *writes,
                unsigned int count);
int sound_reset(int handle);
void sound_out(unsigned char port, unsigned char value);
```

`/dev/sound` is the sound driver (`kos/ksound.h` has the protocol). Two
ways to use it:

- **Batched writes.** Build a sequence of `struct ksound_write`
  `{target, value}` pairs (target 0-3 a PSG, 4 the DAC; the
  `KSOUND_TARGET_*` names) and send it with `sound_write`: one call into
  the driver for the whole sequence. On the simulator a `sound_write` of
  16 pairs costs 20,111 T-states on Mk2 (Mk1 21,200) and of 128 pairs
  64,973 (Mk1 86,154), against 7,359 (Mk1 4,651) for a null IPC call
  (architecture 2.7.7). A music tick's register writes belong in one
  call. A sequence longer than one descriptor (4 KiB) is split over
  several calls; an unknown target is `-KOS_EINVAL` with nothing of that
  call written. It returns the writes performed.
- **Direct I/O.** `sound_open(1)` takes the card exclusively (a second
  exclusive open is `-KOS_EBUSY`) and resets it. `sound_info` reports the
  ports (`psg_ports[]`, `dac_port`), the PSG clock (`psg_clock_hz`) and
  the capability flags. `sound_out` writes a port the program chose at
  run time. `sound_close`, or the program's exit, resets the card.

`sound_reset` silences the card on any handle. Timing is the program's:
a write happens when it is sent, and the timer's events (6.9) pace music.
A build without the sound driver answers `-KOS_ENOENT` or `-KOS_ENODEV`
from `sound_open`.

### 6.12 The mouse (`kos/mouse.h`)

```c
int  mouse_open(void);                          /* bind /dev/input/mouse */
int  mouse_read(int handle, struct mouse_report *r);
void mouse_init(struct mouse *m, int handle, int width, int height);
int  mouse_track(struct mouse *m);
```

`/dev/input/mouse` is the HID driver's MOUSE endpoint (`docs/devices.md`
section 5.2). Every read returns the motion since the previous read and
the controller clears it, so a report is consumed once.

- `mouse_read` fills `struct mouse_report` `{flags, buttons, pressed, dx,
  dy, wheel}`: `flags` has `MOUSE_MOUNTED` and `MOUSE_PRESENT` (the
  reports decode as a mouse; 0 means no mouse), `buttons` the buttons
  held and `pressed` those that went down since the last read
  (`MOUSE_LEFT`, `MOUSE_RIGHT`, `MOUSE_MIDDLE`), and dx, dy (+dy is down)
  and wheel the signed motion. A controller without a mouse, a down link
  and the driver's backoff after a failed exchange read as an all-zero
  report.
- `struct mouse` is the tracked pointer: `mouse_init` puts it at the
  centre of a `width` x `height` area (both at least 1) with everything
  clear. Each `mouse_track` is one read: it moves the position by the
  deltas and clamps x to `0..width-1` and y to `0..height-1`, adds the
  wheel to `wheel`, ORs the presses into `pressed` (the caller clears it
  once it has acted, so a click between two frames is never lost), and
  sets `buttons` and `present`. It returns 1 when any of them changed, 0
  when none did, or a negative error.

The driver forwards deltas only; the position, the clamp and any scaling
are this client's. A build without the HID driver answers `-KOS_ENOENT`
from `mouse_open`.

**The pointer.** A text-console program shows the mouse as an arrow
sprite the V9958 driver draws (`KVIDEO_OP_POINTER`, `docs/devices.md`
section 6):

```c
int pointer_open(void);                          /* bind /dev/video     */
int pointer_move(int video, int x, int y);       /* show at pixel (x,y) */
int pointer_hide(int video);
```

- `pointer_open` is an ordinary (shared) bind of `/dev/video` with the
  VIDEO type check; `-KOS_EINVAL` when the name is another type.
- Coordinates are pixels of the 510 x 208 text area (`POINTER_WIDTH`,
  `POINTER_HEIGHT`), the arrow's hot spot at its top-left pixel; the
  text cell is `x / 6`, `y / 8`. Track with
  `mouse_init(&m, handle, POINTER_WIDTH, POINTER_HEIGHT)` and pass
  `m.x`, `m.y`. Outside the area is `-KOS_EINVAL`.
- The pointer stays at its screen pixel when the console scrolls and
  stays visible while the console draws. A display reset (the console
  reset before each start of the boot program, the end of an exclusive
  hold on `/dev/video`) hides it; a program hides it before it exits,
  since the shell runs the next program without a reset.
- While a program holds `/dev/video` exclusively (libgfx), both calls
  are `-KOS_EBUSY` and touch no port. A libgfx program shows libgfx's own
  pointer instead: `gfx_pointer_show(x, y)` with the position tracked over
  the mode's area (`docs/gfx-sdk.md` section 15.2, the `gfx_mouse`
  example).

A libtui program gets the mouse and the pointer with one call,
`tui_mouse_enable()`, and reads clicks and the wheel through its key loop
in cell coordinates (`docs/tui.md`, Mouse).

### 6.13 The game controllers (`kos/joy.h`)

```c
int     joy_open(uint8_t pad);                 /* bind /dev/input/joy/<pad> */
int     joy_close(int joy);
uint8_t joy_read(int joy);                     /* the latch byte, direct    */
int     joy_read_call(int joy, uint8_t *raw);  /* the same, via the driver  */
uint8_t joy_dirs(uint8_t raw);                 /* the joystick reading      */
int     joy_key(uint8_t raw);                  /* the keypad reading        */
```

`/dev/input/joy/0` and `/1` are the board's two controller latches
(`docs/devices.md` section 11). The IO controller decodes each USB pad (a
Logitech F310 in DirectInput mode) into a ColecoVision controller byte;
pad 0 is the first pad mounted. A read is that byte exactly as the
controller set it, active low: D0 up, D1 right, D2 down, D3 left, D6 fire
(A or B), D5:D4 high, D7 low (`JOY_UP`, `JOY_RIGHT`, `JOY_DOWN`,
`JOY_LEFT`, `JOY_FIRE`). An idle pad and an absent pad both read
`JOY_IDLE` (`7Fh`).

- `joy_open` binds the pad's name, checks the type (`-KOS_EINVAL` for
  another type, `-KOS_ENOENT` for a pad the board does not have) and asks
  the driver once for the pad's port. A build without the joy driver
  answers `-KOS_ENOENT` or `-KOS_ENODEV`.
- `joy_read` is one `IN` from that port, in assembly, with no call into
  the driver: the every-frame path (about 90 T-states against about
  9,300 for `joy_read_call`). A handle `joy_open` did not return reads
  `JOY_IDLE`.
- `joy_read_call` reads the same byte through the driver
  (`KJOY_OP_READ`).

**Two readings.** X, Y, Back and Start put a ColecoVision keypad code in
D3:D0 (`JOY_KEY_1`, `JOY_KEY_2`, `JOY_KEY_STAR`, `JOY_KEY_POUND`), and a
USB keyboard's digits, `Shift+8` (or keypad `*`) and `Shift+3` put their
code on pad 0; while a code is held it replaces the directions. The board
ignores the ColecoVision mode select (`OUT 80h` keypad, `OUT C0h`
joystick), so the program chooses the reading, as a ColecoVision game
does:

- `joy_dirs(raw)`: the joystick reading, the `JOY_*` bits set for what is
  pressed (active high);
- `joy_key(raw)`: the keypad reading, `'0'-'9'`, `'*'` or `'#'`, or -1
  for `JOY_KEY_NONE` (`0Fh`) and the codes no key has (`00h`, `04h`,
  `08h`); `JOY_KEY_FIRE` (D6, low when pressed) is the keypad's second
  fire.

| key | code | as directions | key | code | as directions |
|---|---|---|---|---|---|
| 0 | `0Ah` | up + down | 6 | `0Eh` | up |
| 1 | `0Dh` | right | 7 | `05h` | right + left |
| 2 | `07h` | left | 8 | `01h` | right + down + left |
| 3 | `0Ch` | up + right | 9 | `0Bh` | down |
| 4 | `02h` | up + down + left | `*` | `09h` | right + down |
| 5 | `03h` | down + left | `#` | `06h` | up + left |

1, 2, 3, 5, 6, 9, `*` and `#` share their nibble with a direction a pad
can report, so a program that takes both readings tells them apart by
context; 0, 4, 7 and 8 are impossible direction combinations. Both
decoders are pure functions of the byte.

### 6.14 The serial port held for direct I/O (`kos/serial.h`)

```c
int  serial_hold(void);                     /* bind /dev/serial/0 exclusively */
int  serial_release(void);
void serial_rts(unsigned char on);          /* WR5: RTS raised or dropped     */
int  serial_getc_wait(unsigned int ticks);  /* a byte, or -1 after `ticks`    */
int  serial_putc(unsigned char ch);         /* 0, or -1                       */
int  serial_write(const void *buffer, unsigned int length);
```

`/dev/serial/0` is SIO0/B at 115,200 baud 8N1 (`docs/devices.md`
section 3). A byte arrives every 868 T-states and the SIO's receive FIFO
holds three, while a call into the driver costs more than a byte: a
program that moves a stream holds the port and moves the bytes itself.

- `serial_hold` binds the name exclusively (a second hold anywhere is
  `-KOS_EBUSY`), checks the type and asks `KSIO_OP_INFO` once for the
  data and control ports. From then on the driver touches neither port,
  and the console's serial rescue scan and tee pause. A build without
  the serial driver answers `-KOS_ENOENT` or `-KOS_ENODEV`.
- `serial_getc_wait(ticks)` polls RR0 and reads the data port: the byte
  (0-255), or -1 after `ticks` ticks without one (`SERIAL_TICKS_PER_SECOND`,
  100: a tick is 10 ms of polling at 10 MHz, longer while interrupts are
  served). 0 ticks checks once. The waiting byte is the first test, so a
  stream costs about 120 T-states per byte here, the call included.
- `serial_putc` and `serial_write` wait for the transmit buffer to empty
  before each byte (a bounded wait); `serial_write` returns the bytes
  sent.
- `serial_rts(on)` writes WR5 with RTS raised or dropped. On this board
  RTS is the USB-serial bridge's CTS, so a PC on RTS/CTS flow control
  sends only while it is raised: raise it while the program waits for
  data, drop it around anything slow - a file call, drawing - and the PC
  holds its output instead of overrunning the FIFO.
- `serial_release`, or the program's exit, ends the hold: the driver
  rewrites the channel's setup, RTS asserted, and drains the receiver.

The byte functions are in assembly and make no OS call; before
`serial_hold` (or after `serial_release`) they send nothing and receive
nothing.

### 6.15 The keyboard (`kos/key.h`)

```c
int        key_pending(void);   /* 1 when a key can be read now */
key_code_t key_poll(void);      /* the next key, or KEY_NONE */
key_code_t key_get(void);       /* the next key, waiting (idle_input pacing) */
void       key_reset(void);     /* drop a partly decoded sequence */
```

The keyboard reaches a program as console bytes: the HID driver translates
each keypress to text, with the editing and function keys as VT100
sequences. `kos/key.h` decodes them back into one key code each: the byte
(1..255) for an ordinary character, `KEY_UP`/`DOWN`/`LEFT`/`RIGHT`,
`KEY_HOME`/`END`/`PGUP`/`PGDN`/`INSERT`/`DELETE`, `KEY_F1`..`KEY_F12` and
`KEY_ESC` for the others. It needs no setup and reads `console_read()` on
demand, so a graphics program or a game reads keys without libtui; libtui's
`tui_getkey()` is the same decoder with its mouse events added, and
`TUI_KEY_*` are these codes.
- **ESC:** a lone ESC is delivered at once when no continuation byte is
  already pending (one immediate look-ahead, no timer).
- **Unknown sequences:** an unknown or malformed sequence comes back as
  `KEY_ESC` followed by its bytes as characters.
- **Text, not key states:** there are no key-up events and no held-key
  state.
- **Placement:** `key.rel` and `key_get.rel` are among the libkos members
  a placed program may move out of the resident zone (`key.rel`,
  `key_get.rel`, `sound.rel`, `rt.rel`, `printf.rel`, `ltoa.rel`,
  `ultoa.rel`, `itoa.rel`, `seg.rel`); the rest of libkos stays resident
  with the runtime.

### 6.16 The real-time interrupt (`kos/rt.h`, included by `kos.h`)

```c
int rt_open(const void *handler, unsigned int rate_hz); /* 1000..32000 Hz */
int rt_gap(unsigned int us);            /* lane gap per tick, 0 = 16 us */
int rt_close(void);
int rt_info(struct kos_rt_info *out);   /* region base/size, held 0/1/2 */
```

One program at a time owns a handler that the IO controller's RT clock
runs through the NMI at a fixed rate (architecture 4.12). Nothing masked
anywhere in the system can delay or drop a tick. The handler and the data it
touches live in the RT region (`KOS_RT_REGION_BASE`, `KOS_RT_REGION_SIZE`:
`F000h-FCFFh`), common memory every mapping shows: the program copies
its handler there and points `rt_open` at it.

```c
memcpy((void *)KOS_RT_REGION_BASE, handler_image, handler_size);
rt_open((void *)KOS_RT_REGION_BASE, 16000u);
...
rt_close();
```

- **The handler** is position-independent assembly ending in `RETN`. It
  preserves every register it uses, pushes at most `KOS_RT_STACK_MAX` (2)
  bytes, makes no syscall, changes no mapping and finishes well inside one
  period.
- **The lane gap.** The IO controller stops its serial lanes shortly
  before each tick and resumes them a gap after it, so the bytes it
  streams cannot overrun the Z80's three-byte receive FIFO while the
  handler runs. The gap must cover the handler's whole time on the board,
  from the NMI to its `RETN`, wait states included; `rt_gap` sets it for
  the next `rt_open` (default 16 us). The SDK asks for a 6 us guard
  before each tick through KIOC_OP_RT_CLOCK payload[0] (zero selects the
  controller's 10 us default). A gap that is too short shows as `-KOS_EIO` on reads while the
  clock runs.
- **Errors:** `-KOS_EBUSY` (another program holds it, or this one already
  does), `-KOS_EINVAL` (a handler outside the region, a rate out of
  range), `-KOS_ENOTSUP` (IO controller firmware without the RT clock).
- **While it is open,** `/system` and `reboot` answer `-KOS_EBUSY`: both
  need the ROM mode, which serves no NMI.
- **Exit closes it:** the registration and the RT clock's hold go with the
  process, so a program that stops without `rt_close` leaves nothing
  running.
- **Example:** libsnd's PCM player (`snd_pcm_*`, snd-sdk.md section 12)
  plays 16 kHz samples from the card through the Afternoon Blend DAC with a
  107 T-state handler; `UserSoftware/PCMPlay` is its client.

## 7. Memory layout

```text
0100h-015Ch     the SDK's fixed low data (_KOS_SDK_DATA, 93 bytes: the
                scratch, the call, namespace and exec blocks)
015Dh           crt0 (kos_entry)
...             the program's code
0100h+image     BSS: crt0's tail copy and argv, then the program's statics
...             free memory
E000h-STACK     the stack, growing down from E000h; a delivered device
                event suspends the program 24 bytes (Mk2: 22) below SP with the
                handler running below that
0100h-1FFFh     the syscall argument window: every gate-visible block is here
8000h-BFFFh     with the aperture open: a far segment or a mapped object
```

A placed program (section 3, architecture 7.2) splits the same bank:

```text
0100h-7FFFh     resident: low data, crt0, the runtime, resident modules
                and their statics (zeros in the image)
8000h-BFFFh     home: home modules and their statics; with the aperture
                open, a far segment or a mapped object instead
C000h-...       resident statics that did not fit below 8000h (the BSS)
...-DFFFh       the stack
```

The runtime object is linked into every program and pins `_KOS_SDK_DATA`
before `_CODE`, so the gate-visible blocks stay in the argument window
however large a program's BSS grows. In a placed program nothing that
runs while a far segment or object is mapped lies in `8000h-BFFFh` (the
link rule, section 3).

Buffering is part of that BSS: every program that writes to the console
carries the 128-byte output buffer (`console_proto`), and a program that
calls `fopen` carries the stream pool - four streams of 512 bytes with
their state, about 2.2 KiB. The pool is fixed, so a program's stream
memory does not depend on how many files it opens; the fifth `fopen`
returns `NULL`.

A program linked with `NO_CRT0=1` still gets the low-data area. The IPC
acceptance probe sets `LOWBASE=0x0300 CODEBASE=0x0344` to leave
`0100h-02FFh` as a plain 512-byte buffer.

### 7.1 Zones (Zephyr-80 Mk2)

`ZONES=story=2+3:work=5+1` declares up to four zones: each a run of
`COUNT` logical pages (8 KiB each) from page `FIRST`, inside pages 1-6
(page 0 holds the syscall window, page 7 is common), no two sharing a
page; an item is a DATA zone, or a CODE zone written `name=F+C/code`
(`/data` spells the default). Ids 1-4 follow the list order, names are
lower-case C identifiers of at most 8 characters. The stack
(`STACK_TOP=`, `E000h` by default) lies on no zone page, so a zone on
page 6 needs a lower stack top. The rule writes
`build/user/NAME/zones.h`, on the program's include path:

```c
#define ZONE_STORY      1u              /* the id xview takes */
#define ZONE_STORY_BASE 0x4000u         /* FIRST * 2000h */
#define ZONE_STORY_SIZE 0x6000u         /* COUNT * 2000h */
#define ZONE_STORY_USE  ZONE_USE_DATA   /* or ZONE_USE_CODE */
#define SEG_LEVELS      2u              /* DATASEGS=levels@story: its id */
```

and the EXE header carries the zones (`docs/exe-format.md`). Until a view
is open a zone page shows the program's own page, whose contents are
undefined; the program's image, BSS and stack never lie there (the packer
refuses it, section 3).

```text
ZONES=exec=4+2/code, STACK_TOP=0xE000:
0100h-7FFFh     permanent run 0: low data, crt0, the runtime, permanent
                modules, their constants and data (zeros in the image)
8000h-BFFFh     zone 1: the program's own pages, or the CODE segment
                entered there (zeros in the image)
C000h-...       permanent run 1, ending with the BSS
...-DFFFh       the stack

ZONES=story=2+5/data, STACK_TOP=0x4000 (16 KiB permanent, 40 KiB data):
0100h-3FFFh     permanent: low data, the program, its BSS, then the stack
4000h-DFFFh     zone 1: 40 KiB of views
```

## 8. What links what

`libkos` is an archive: a member is linked only when a symbol it defines is
needed.

| a program calls | members linked |
|---|---|
| anything | `kos_crt0`, `kos_runtime`, `args` |
| `console_write`, `console_read`, `console_poll`, `putchar`, `console_flush` | `console_proto`, `ipc`, `kos_ipcgate`, `nsgate` |
| `console_render` | `console_render`, plus the above |
| `console_info` | `console_info`, `ipc`, `kos_ipcgate`, `nsgate` |
| `console_puts`, `getchar`, `console_readline` | `console_io`, plus the above |
| `exit`, `getinfo`, `reboot` | `kos_gate` |
| `open`, `read`, ... | `fs`, `ipc`, `kos_ipcgate`, `nsgate` |
| `truncate` | `truncate`, `ipc`, `kos_ipcgate`, `nsgate` |
| `bind`, `call`, `unbind`, `list`, `chdir`, `getcwd` | `ipc`, `kos_ipcgate`, `nsgate` |
| `run` | `exec`, `ipc`, `kos_ipcgate`, `nsgate` |
| `timer_open`, `timer_now`, `timer_us`, `timer_wait_us` | `timer`, `ipc`, `kos_ipcgate`, `nsgate` |
| `mouse_open`, `mouse_read`, `mouse_init`, `mouse_track` | `mouse`, `ipc`, `kos_ipcgate`, `nsgate`, `memcpy` |
| `key_pending`, `key_poll`, `key_reset` | `key`, `console_proto` |
| `key_get` | `key_get`, `key`, `idle_input` |
| `xalloc` and friends | `xmem` (Mk1: `kos_xmemgate` for the aperture) |
| `xview`, `vfree` (Mk2) | `view`, `ipc`, `kos_ipcgate` |
| `vopen`, `vclose`, `vreplace` (Mk2) | `kos_viewgate` |
| `personality` | `personality` |
| `seginfo`, `blob` (Mk1: `segmap`, `farcall`, `farmap`) | `seg` |
| `xload` | `xload` |
| a `__banked` call | `kos_bcall`, and on Mk2 `kos_vcall` (its view cache) |
| a placer veneer (Mk2) | `kos_vcall`; with CODE segments the veneer module's `kos_seg_start`, else `kos_segstart` |
| an indirect call SDCC cannot bind at link time | `kos_sdcc_calls` |
| `diag_*` | `kos_diaggate` |
| `printf` | `printf`, `strlen`, `utoa`, `ultoa`, `itoa`, `ltoa` |
| `/` or `%` on integers | `sdcc_arith` / `sdcc_arith_signed` and their entry stubs |
| a 16-bit product of two variables | `klibc/mul` (`__mulint`) |
| a 32-bit product | nothing: `__mullong`, which no member defines - the link fails (section 5) |
| `strcmp`, `memset`, ... | that one member |
| `fopen`, `fclose` | `stdio`, with `fs`, `timer`, `console_proto` and the IPC gates it calls into |
| `fread`, `fgetc`, `getc`, `fgets` | `fread`, plus the `stdio` group |
| `fwrite`, `fputc`, `putc`, `fputs` | `fwrite`, plus the `stdio` group (`klibc/strlen` for `fputs`) |
| `fseek`, `ftell`, `rewind`, `fflush` | `fseek`, plus the `stdio` group |
| `feof`, `ferror` | `feof` |
| `fmeasure`, `fstats` | `stream`, plus the `stdio` group |
| `stream_plan` | `stream` alone |

`libgfx` follows the same member rule. Every graphics program links the
`hello.exe` set below (`ipc`, `ipcgate`, `nsgate`, `gate`, `console_proto`,
`args`, `runtime`, `crt0`); the table lists the members beyond it, as the
link maps of one-call probe programs show them (the archive members are
the files of `user/sdk/gfx/src/` and `backends/v9958/`):

| a program calls | members linked beyond the hello set |
|---|---|
| `gfx_open`, `gfx_close`, `gfx_get_info` | `gfx`, `gfx_font`, `gfx_cmd`, `v9958_gfx`, `v9958_io`, `memcpy`, `strlen`, `mul` |
| `gfx_set_mode`, `gfx_display_enable`, `gfx_show_page`, `gfx_wait_vblank`, `gfx_wait`, `gfx_timing_mark` | `gfx_mode`, plus the `gfx_open` row |
| `gfx_clear`, `gfx_fill_rect`, `gfx_copy_rect`, `gfx_rect`, `gfx_line`, `gfx_point`, `gfx_begin`, `gfx_end`, `gfx_flush` | `gfx_cmd`, `v9958_io` |
| `gfx_ellipse`, `gfx_fill_ellipse` | `gfx_ellipse`, `gfx_cmd`, `v9958_io` |
| `gfx_set_palette` | `gfx_palette`, plus the `gfx_open` row |
| `gfx_upload_begin`, `gfx_upload_write`, `gfx_upload_end` | `gfx_upload`, `gfx_cmd`, `v9958_io` |
| `gfx_font_set_glyph`, `gfx_font_reset_glyph`, `gfx_font_reset` | `gfx_font4`, plus the `gfx_open` row |
| `gfx_text_atlas` | `gfx_atlas`, `sdcc_arith16`, plus the `gfx_open` row |
| `gfx_text`, `gfx_text_n` | `gfx_text`, `gfx_atlas_draw`, `gfx_atlas`, `gfx_font4`, `sdcc_arith16`, plus the `gfx_open` row |
| `gfx_text_width` | `gfx_font`, `v9958_io`, `strlen`, `mul` |
| `gfx_pointer_show`, `gfx_pointer_hide`, `gfx_pointer_shape` | `gfx_pointer` (both members), `gfx_cmd`, `v9958_io`, `memcpy`, `memset` |

`hello.exe` links exactly crt0, the runtime, `args`, the console client
with its gates, `printf` with its formatters and the arithmetic helpers,
and no filesystem, exec or diagnostic member; `tests/test_sdk.py` checks
the list.

## 9. Tests

`tests/test_sdk.py` and `tests/test_source_layout.py`:

- every program's quoted includes resolve inside its directory,
  `user/sdk/include`, `abi` and its `INCLUDES=`, never into the OS tree,
  far sources included;
- the compile flags are exactly the ones in section 2, and far sources get
  their bank and segment flags;
- `exepack` refuses a far area that is not at `8000h`, over 16 KiB, or a
  program that reaches into `8000h-BFFFh`;
- `libkos` has one member per source and no kernel object;
- `hello.exe`'s manifest matches its map, the container validates, the
  scratch is in the window, and the linked members are exactly the
  expected set;
- the simulator runs `hello.exe`'s bytes: `splitargs` turns a quoted tail
  into the documented `argv`.

`tests/test_bcall.py` checks the banked-call convention on a real SDCC
build and runs the trampoline in the host Z80. `tests/test_far_data.py`
checks the far-data rules and runs the far-data program.
`tests/test_stdio.py` compiles the console client and the stream members
with the SDK's own flags and runs the linked bytes in the host Z80, with
the console driver and the file provider stubbed by the probe: the
console's flush rules (a line at a `'\n'`, a full buffer, a flush before
every read, a failed flush's error), the stream modes and pool, reading
and writing through the buffer, and the plan arithmetic on the fixtures
of section 6.10. `tests/test_io_sim.py` runs the outcome programs in the
filesystem image from the monitor: `/system/iomix.exe` proves the console
transcript is the one an unbuffered program produces, and
`/system/iostream.exe` runs one card-file stream session and reports
every outcome.
`tests/test_mouse.py` runs `/system/mouse.exe stage` in the production
image with the emulated controller scripted: `mouse_track`'s deltas, its
clamp at both edges, the wheel and the press latch, and the pointer's
sprite table through moves, scrolls, renders, holds and resets.
`tests/test_joy.py` compiles `joy_decode.c` for the host and checks
both readings of every latch byte against the IO controller's tables,
then runs `/system/joy.exe stage` in the production image with the
latches scripted: `joy_read` and `joy_read_call` deliver the same raw
bytes, a keypad code and idle `7Fh` among them.
`tests/test_serial.py` runs the card program `tests/serial/serial.c` in
the production image with the console's serial rescue armed: the hold,
direct I/O through `kos/serial.h` with no driver access to the port
meanwhile, and the release's restore.
`tests/test_sdk_package.py` checks the standalone SDK (section 11).
`tests/test_exerun.py` checks `make run`'s helper without an emulator:
the 8.3 card names, the refused names and collisions, and that a missing
image, binary or plugin is named before anything is staged.

## 10. The demo image and the examples

`user/helloworld/Makefile` builds the examples, and

```sh
make helloworld-image
```

builds a separate tree (`build-helloworld/`) from `systems/helloworld.json`,
whose boot program is `/system/hello.exe`. Nothing else differs from
production. On a board the transcript is the demo's greeting once, the
launcher's line and then the monitor the image's acceptance policy hands
the machine to:

```text
Hello, KonaOS!
boot: /system/hello.exe exit 0
KonaOS native monitor
Z80>
```

because an acceptance image's `after_exit` is `monitor` (section 4), while
production's `relaunch` starts the shell again.

The examples:

- **`hello`**: prints a greeting and its arguments.
- **`fardemo`** (`fardemo.c`, `fardemo_far.c` as `FAR1`): the smallest
  far-code program. The primary half maps its segment with `segmap` and
  calls the `__banked` far entry as plain C; the far half prints from a
  literal inside the aperture, calls back into primary code and returns
  `(latch << 8) | value`. Booted as the boot program it prints:

  ```text
  fardemo: begin
  fardemo: token 50
  fardemo: hello from the far bank
  fardemo: far result 502B
  fardemo: PASS
  ```

  The token is the aperture latch for the bank the loader chose (bank 5,
  so P = 2).
- **`fardata`** (`fardata.c`, `levels.c` as `DATA1`, `fardata_far.c` as
  `FAR1`): the smallest far-data program. It maps the data segment, reads a
  4 KiB table and writes a zeroed 2 KiB array, unmaps, and only then makes
  a banked call with values copied out of the table: the one-window rule in
  one program.
- **`files`**: opens, reads and lists files: `files [FILE [DIRECTORY]]`
  (the defaults are `/system/hello.exe` and `/system`).
- **`tui_demo`**: core TUI panels, a nested window, styles, frames, a status
  row and a key loop.
- **`tui_keys`**: prints the symbolic name of every decoded TUI key.
- **`tui_dialog`**: menu, list, input, checkbox, buttons and a modal
  confirmation built on the optional widget archive.
- **`tui_mouse`**: the same widgets driven by the mouse: a clickable menu
  bar, checkbox and button, a list the wheel scrolls, a confirm box and a
  status line showing each event; the keys work alongside.
- **`gfx_mouse`** (`LIBS=gfx`): libgfx's pointer following the mouse in
  the 512 x 212 16-colour mode; the left button paints under it, the
  right button switches to the 256 x 212 256-colour mode and back, a key
  exits. On a card it runs as an 8.3 name, `GFXMOUSE.EXE`.

## 11. The standalone SDK

```sh
make sdk             # build-mk2/sys/kos-sdk-0.2.0-mk2/ and its .tar.gz
```

The SDK targets Zephyr-80 Mk2. Its native mapping members enter and leave
CODE views through the view vector. Libraries and clients are compiled
with `-DKOS_BOARD_MK2`; `mk/board.mk` sets `KOS_BOARD := mk2`, and
`mk/kos.mk` packs format 4, ABI 2, board 1 executables. Explicit
`BOARD=mk2` remains supported. Other board selections are refused.
Named CODE/DATA zones, segments and permanent placement control linking.

The package holds everything a program needs and nothing from the tree it
was built in. Repacking unchanged sources reproduces it byte for byte (the
library is archived with zeroed dates and ids, and the tarball pins its
order, times and ownership).

```text
kos-sdk-<version>/
  VERSION          "<version> abi <n>", n = the loader's EXE_MK2_ABI_VERSION
  include/         kos.h, tui.h, tui_widgets.h, kos/*.h, klibc/*.h,
                   abi/kos/*.h
  lib/             libkos.lib (the runtime object included), libtui.lib,
                   libtui_128x35.lib, libtui_widgets.lib, libgfx.lib,
                   crt0.rel
  tools/           exepack.py, exemanifest.py, exeplace.py, ihx.py,
                   exerun.py (Python standard library only), kimg.py
                   (Pillow for convert and preview; pack and info need only
                   the standard library), pcmconv.py (KonaOS PCM for
                   libsnd: FFmpeg for MP3 and resampling);
                   kres, the KRES container tool (§13), an executable
                   built for the machine that built the SDK
  mk/kos.mk        the program rule
  mk/board.mk      KOS_BOARD, the board the libraries are built for
  template/        Makefile and hello.c
  examples/        hello, fardemo, fardata, files, tui_demo, tui_keys,
                   tui_dialog, tui_mouse, gfx_mouse
  docs/            sdk.md, tui.md, exe-format.md
```

The ABI headers sit under `include/abi/kos/` and the compile line keeps the
tree's order (`-I include/abi -I include`), so every header resolves the
paths its includes name.

From unpacking to running:

1. unpack the tarball and `cd` into `template/` (or any directory whose
   Makefile includes the SDK's `mk/kos.mk` and sets `KOS_SDK_ROOT`);
2. `make`: the rule builds `build/user/<name>.exe` from `lib/`;
3. copy the `.exe` to the card (`/fs`), as an 8.3 name;
4. run it from the monitor with `X /fs/<name>.exe`.

A new program is a copy of `template/` with its name in the `exe_program`
line. A program built for another ABI version is refused by the loader.

### 11.1 Running in the emulator: `make run`

```sh
make run KOS_FLASH=/path/to/konaos.bin
make run KOS_MAME=/path/to/zephyr80-mame
make run KOS_RUN=player KOS_RUN_ARGS=/fs/NIGHT.ZTR \
    KOS_ASSETS="songs/night-market.ztr=NIGHT.ZTR" KOS_FLASH=/path/to/konaos.bin
make run KOS_FLASH=/path/to/konaos.bin KOS_MAME_ARGS=-debug KOS_BREAK=main
```

`make run` builds one program and runs it on the Zephyr-80 emulator (the
`zephyr80` machine of the Zephyr-80 checkout's MAME,
`Code/MODERN/Emulator`). `tools/exerun.py` stages the program and its
assets into the card folder under 8.3 names (the program as
`<NAME>.EXE`: upper case, characters a FAT short name cannot hold
dropped, the base cut to eight and the extension to three; `F=N` stages
`F` as `N`, which must already be a valid 8.3 name; two files under one
name are refused), starts MAME on the image with that folder as the card
and the `konaos` plugin loaded, waits for the shell prompt on the screen,
types `/fs/<NAME>.EXE` and its arguments, and prints the screen lines the
program left once the prompt returns. The window stays open for use until
it is closed, unless `KOS_RUN_EXIT=1`.

| Variable | Meaning | Default |
|---|---|---|
| `KOS_RUN` | the program | the Makefile's only program |
| `KOS_RUN_ARGS` | its arguments | none |
| `KOS_ASSETS` | files staged beside it, `F` or `F=NAME.EXT` | none |
| `KOS_FLASH` | the KonaOS flash image | required, unless `KOS_MAME` names a bundle |
| `KOS_OSMAP` | its link map, for symbols | `konaos.map` beside the image |
| `KOS_MAME` | the MAME binary, or the emulator bundle's directory | `mamepbitz` on `PATH` |
| `KOS_MAME_PLUGINS` | the directory holding `konaos/` | `plugins/` beside the binary |
| `KOS_CARD` | the card folder | `build/card` |
| `KOS_MAME_ARGS` | extra MAME options | none |
| `KOS_BREAK` | symbols to break at (with `-debug`) | none |
| `KOS_RUN_EXIT` | `1`: end MAME when the program returns; fail unless it did | unset |

The emulator bundle (`Code/MODERN/Emulator/docs/bundle.md`) is one archive
with the binary, the plugin and a KonaOS image: when `KOS_MAME` names its
extracted directory, that one setting supplies the binary (`mamepbitz`), the
plugin (`plugins/`), the image (`konaos.bin`) and its map, and `KOS_FLASH`,
`KOS_OSMAP` and `KOS_MAME_PLUGINS` still override each.

Paths may contain spaces. The card folder is created when missing; staged
files replace files of the same name and nothing else in it is touched.
`build/run/` holds the session, `console.txt` (every changed screen with
its emulated time) and `result.txt`.

The emulator is a tool of its own and nothing else needs it: `make`, the
program targets and the packing never look for it, and a missing binary,
image or plugin is an error of `make run` only, naming the variable to
set. The `konaos` plugin ships with the emulator, in the `plugins/`
directory beside its binary (or the bundle's); it reads the program's map,
`place/placement.json`, the EXE manifest and the EXE, so `KOS_BREAK`
names one of the program's symbols (`main`) or another image's as
`image:name` (`konaos:<symbol>` for the OS), and the stop happens only in
the bank the loader put that code in, a far segment and the home zone at
8000h included. The emulator's documentation in `Code/MODERN/Emulator`
describes building MAME, the card and the other options
(`docs/build-and-run.md`) and the plugin's debugger use
(`docs/zephyr80-debugging.md`).

`tests/test_sdk_package.py` builds the tarball, unpacks it outside the
repository, checks the file list, the header closure, the version and the
archive's metadata, builds `template/`, `examples/` and the TUI fixture
with the tree's paths absent, runs the result through the production
image's monitor in the simulator, checks that a copy with a changed
ABI byte is refused, and that `make run` alone looks for the emulator.
The emulator runs of `make run` itself are the Zephyr-80 checkout's
acceptance cases (`Code/MODERN/Emulator/tests`, `sdk-run`).

## 12. Far data

Data that does not fit in the program's 56 KiB. On Zephyr-80 Mk2 there is
no window to share: a program shows an object, a bound DATA segment
(`DATASEGS=`) or a loaded file's object in one of its data zones through
views (section 6.5), with its CODE segments running in their own zones at
the same time; `blob(n)` and `xload(path, KOS_XMEM_FLAG_NONE)` give
handles as below.  The rest of this section is Zephyr-80's.

Four ways in on Zephyr-80:

| kind | declared | reached | costs |
|---|---|---|---|
| `DATAn=` sources | at build time, in C | `farmap(n)`: the sources' symbols work as plain pointers until `farunmap` | one auxiliary bank per segment, for the program's whole life |
| `BLOBS=` files | at build time, binary files | `blob(n)` gives the handle; `xread`/`xwrite` copy | slots only; a copy per access |
| `xalloc` | at run time | `xread`/`xwrite`, or `xmap` + `aperture_open` if mappable | a bank's aperture slice for a mappable object, slots otherwise |
| `xload(path, flags)` | at run time, a file | its handle, as for `xalloc` | one copy of the file |

The costs are Zephyr-80's; on Zephyr-80 Mk2 every segment and object is
whole 8 KiB pages of its own, wherever free pages are, so the bounds are
the free pages and the 32-entry object table (`docs/abi.md` section 8.3).

```c
unsigned char saved;
const unsigned char *table = farmap(1, &saved);   /* the DATA1 segment */

if (table == (const unsigned char *)0) {
	return 1;        /* `saved` holds the negated error */
}
level = table[level_index];   /* a plain access */
farunmap(saved);              /* restore the caller's mapping */
```

- A `DATAn` source holds `const` tables and zeroed objects. The `const`
  objects form the segment's image at `8000h` (`--constseg DATA<n>`); the
  zeroed ones its BSS right after (`--dataseg DATA<n>B`), which the loader
  zeroes. An initialized writable object is refused at build time with its
  name: initialize it at run time.
- `xload` loads a whole file: at most 32 KiB, or 16 KiB when mappable. A
  mappable object is filled by reading straight into the open aperture
  (one copy); a plain one through a 512-byte buffer. A larger file is
  streamed with `open`/`read` instead.

**One window.** There is one far window, and far code shares it with
mapped far data: a `__banked` function and a mapped segment are never
visible together. Primary code maps data and uses pointers; a `__banked`
function reaches far data only by copy (`xread`, or values the primary
copies out first). `farunmap` before a banked call and `farmap` after: each
mapper restores exactly the latch it saved.

**Bank budget.** Each far-code segment and each mappable data segment takes
one auxiliary bank's aperture slice; the program's own bank never counts.
With six application banks, at most five such segments fit, and fewer when
other processes hold banks. A program that asks for more is refused when it
is run (`run` returns `-KOS_ENOSPC`) and nothing is allocated.

**Costs.** A banked call costs about 31 µs. Access through an open window
costs nothing extra. `xread` costs about 21 T-states per byte in the fast
slots and 287 in the slow ones. Walk a large table by mapping it; read a
few bytes from many places by copying.

## 13. KRES (the resource container)

KRES is a small WAD-style named-resource container in one file
(`docs/kres-sdk-design.md` is the specification): any number of named
byte resources (up to 65,535, within the 65,535-record container
limit), each one contiguous run of 512-byte records, listed in one
contiguous catalog sorted by name. The catalog's location and capacity
live in the header; a mutable container's catalog grows by relocating
to the allocation mark, doubling, at the commit that outgrows it. The
commit is crash-safe and compaction is an explicit rebuild. Sealed
containers are built once, their catalog last, and only read.

The portable core lives in `user/sdk/kres/src/` with the public header
`kos/kres.h`. The core reaches storage only through a small adapter,
`struct kres_io` (open/close/size/read/write/seek/sync/truncate/rename/
unlink); the host edition ships a stdio adapter, the KonaOS edition the
SDK file API. A program that does not link libkres pays nothing for it.

The API in one paragraph:

- `kres_install(io, ctx)` installs the adapter and the per-process
  context once, read-only; `kres_install_mut(io, cache, ctx)` also
  installs the catalog store and the read path's mutation-side hooks
  (writable opens, create-on-missing and close-flush).
- `kres_open(c, path, flags)` binds a container (KRES_OPEN_READ/WRITE/
  CREATE), `kres_close` flushes and closes, `kres_flush` commits.
- `kres_get`, `kres_create`, `kres_read`, `kres_write`, `kres_seek`,
  `kres_resize`, `kres_reserve`, `kres_read_records`,
  `kres_write_records` work one resource; `kres_rclose` closes a
  descriptor. Record operations do not touch the cursor; a write past
  the logical EOF is refused, a write at it extends.
- `kres_stat`, `kres_delete`, `kres_rename`, `kres_iter_begin`,
  `kres_iter_next` walk the catalog. Lookups are a binary search over
  the sorted catalog; the iterator returns names in unsigned byte
  order.
- `kres_compact(path, flags)` rebuilds in a temporary file and swaps
  names: by default preserving reservations, KRES_TIGHT dropping slack,
  KRES_SEAL producing a sealed container.
- `kres_extract` copies one resource's bytes into a new file.
- `kres_verify(path, usage)` is the validation pass: it fails closed on
  a malformed file, never follows an unchecked offset, and reports the
  live, catalog and abandoned records in `usage` (may be NULL).
- `kres_build_begin(path)`, then `kres_build_add/write` for any number
  of resources, then `kres_build_end` build a sealed container; the
  count need not be known in advance. An interrupted build is an
  invalid file (`kres_build_abort` closes it).
- `kres_catalog_bytes(c, &bytes)` and `kres_cache_catalog(c, span,
  ctx)` hold a sealed container's catalog in memory the caller
  provides (`kres_span_mem` over plain memory, `kres_span_xmem` over an
  XMEM object at a base offset, `struct kres_xspan`; on Zephyr-80 Mk2
  `kres_span_xview`, the same object also shown through views in the
  span's data zone `zone`): `kres_get`, `kres_stat` and the iterator
  then read no catalog record. The cache is the entries packed to the
  longest name + 9 bytes in name order, then a hash table of 2-byte
  slots (a power of two at least twice the entries); the memory is the
  caller's to free after `kres_close`. Both passes read the catalog in
  one sequential run; a span that maps (`map`/`unmap`: plain memory, a
  view) takes the second pass's records straight into its memory in
  reads of up to 4 KiB and is packed and hashed there in place, a span
  without one goes a record at a time through `get`/`put`.
- `kres_load_begin(l, r, offset, length, dst)`, `kres_load_step(l,
  max)` and `kres_load_cancel(l)` load a resource range into memory in
  steps of at most `max` bytes (1 to 32,767): each step seeks and reads
  straight into the destination and returns, so the caller feeds its
  music between steps. A step returns the bytes it loaded, then 0 once
  complete. The load owns no file position (other reads may run between
  steps) and does not move the resource's cursor; cancel leaves nothing
  open. On Zephyr-80 Mk2 `kres_xload_begin(x, r, offset, length,
  handle, at, zone, flags)` loads into an XMEM object through a view the
  loader prepares in the caller's data zone: each step opens it, reads
  and closes it (a step never crosses the view's end), so the zone shows
  between steps what it showed before; the load holds one system view
  until it ends or is cancelled. Between steps the caller reads what a
  step loaded through the same view - `vopen(&x->view)`, the bytes end
  at `x->load.dst`, `vclose` - to upload it, say; `flags`
  `KRES_XLOAD_KEEP` keeps the view after the step that completes the
  load, so the last step's bytes read the same way, and
  `kres_load_cancel` then frees it. `kres_xload_show(x, max, &data)`
  is that step and the open: `data` points at the step's bytes, shown
  until the caller's `vclose(&x->view)`.
- `kres_xget(c, name, handle, at, max, zone)` (Zephyr-80 Mk2) loads a
  named resource whole into an XMEM object from `at` through a view in
  `zone`: its size, `-KOS_ENOENT` without it, `-KOS_ENOSPC` above `max`
  (at most 32,767).

Errors are negated KOS codes; KRES_E_FULL (the 65,535-resource format
limit), KRES_E_RECLIM (the 65,535-record limit), KRES_E_BAD (not a
valid KRES file, including a torn header) and KRES_E_GROW are the
format's own. A writable container whose catalog store cannot grow
answers KOS_ENOSPC.

The host tool `kres` (`tools/kres` in the SDK; `build/host/kres`, from
`make kres-host`, in the OS tree) implements create,
list, show, import, extract, unpack, pack, verify, compact and seal;
pack takes any number of files and sorts their names, verify prints the
extent accounting.
Names are CP850 bytes converted at the host boundary only; payloads are
byte for byte. Export refuses unsafe paths and case-insensitive
collisions.

The archive member rule applies: the read path, the mutation and flush
machinery, the builder and the compactor are separate members, so a
program that only reads sealed containers links none of the
catalog-commit or compaction code.

The KonaOS edition ships as `libkres.lib`, linked with `LIBS=kres`
(like `LIBS=gfx`). Its members:

| member | holds |
|---|---|
| `kres_util.rel` | the install, header parse, entry codecs, shared buffer, the record cache and binary search |
| `kres_read.rel` | open/close/get, the container read path |
| `kres_adapter.rel` | the KonaOS adapter's read side |
| `kres_stream.rel` | `kres_read`, `kres_read_direct`, `kres_seek`, `kres_rclose` |
| `kres_cache_xmem.rel` | the XMEM catalog store (writable containers, the builder) |
| `kres_mut.rel` | mutation, flush and the growth machinery |
| `kres_adapter_mut.rel` | the adapter's write/truncate/rename/unlink |
| `kres_build.rel` | the sealed builder |
| `kres_compact.rel` | rebuild compaction |
| `kres_extract.rel` | one-resource export |
| `kres_records.rel` | `kres_read_records` |
| `kres_verify.rel` | the validation pass |
| `kres_catalog.rel` | the catalog cache and `kres_span_mem` |
| `kres_load.rel` | the stepwise loader |
| `kres_xmem.rel` | `kres_span_xmem`; on Mk2 `kres_span_xview`, the XMEM loader, `kres_xload_show` and `kres_xget` |

A reader links only the first four members (about 7.1 KiB of code,
1 KiB of static data, no XMEM) and calls
`kres_install(&kres_io_konaos_read, &ctx)` (from `kos/kres_konaos.h`);
a mutating program calls
`kres_install_mut(&kres_io_konaos, &kres_cache_xmem, &ctx)`. The
adapter keeps two file slots keyed by container and the card serves at
most two open files system-wide, so a tool flushes and **closes its
container before `run()`ing the next tool** (design §9.1); compaction
holds both slots. A read-only open reads the catalog through one
512-byte record cache: a lookup in an N-entry catalog reads at most
ceil(log2(N + 1)) catalog records (about 17 ms each on the board), a
walk one record per eight entries. With the catalog cached in XMEM a
lookup reads one run of hash slots and about 1.3 packed entries
(`xread`, about 8,000 T-states each): 3.8-4.6 ms in the simulator for
a 413-entry catalog with names of up to 21 bytes (72-80 ms through the
record cache), a miss about 8 ms. That catalog's cache is 14,438 bytes
(413 entries of 30 bytes and 1,024 slots); building it reads the
catalog twice, about 1.55 s in the simulator through `kres_span_xview`
(once at startup; the two 26 KiB catalog reads are about 1 s of it,
the card's rate), 2.9 s through `kres_span_xmem`. The cache's members
add 5.2 KiB of code and 68 bytes of data; the loader 1.3 KiB, its XMEM
destination and whole-resource load 1.6 KiB, each only when linked.
One file read takes at most one descriptor (4 KiB, `KOS_IPC_DESC_MAX`):
the adapter reads that much of a longer request and the core reads on,
so `kres_read_direct` and a loader step take any length. A
2 KiB loader step costs what one 2 KiB `kres_read_direct` costs. A writable open loads the catalog
into the XMEM store: 2 KiB up to 32 entries, growing in 16 KiB chunks
to at most 4,096 entries, freed at close. A write beyond the
physical end extends the file with zero records; compaction's
temporary and recovery files spell with 8.3 names in the container's
directory. `krestest` (tests/kres) and `tests/test_kres_native.py` are
the native acceptance program and replays.
