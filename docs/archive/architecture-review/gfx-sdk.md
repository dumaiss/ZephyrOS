# KonaOS Graphics SDK Architecture — GFX v1

**Status:** Accepted design  
**Target:** KonaOS / Zephyr-80 / V9958  
**Scope:** native graphics SDK: a picture viewer and bitmap text (v1), then lines, transparent text and page flipping for quasi-real-time applications such as a tracker (v1.1)
**Library:** `libgfx`

---

## 1. Purpose

`libgfx` is the user-space graphics SDK for native KonaOS applications.

It provides a small graphics API above the machine's video device while keeping high-level graphics functionality out of the resident operating system.

The first version has two concrete goals:

1. support a picture viewer that can display a host-prepared image and return cleanly to the shell;
2. support simple fixed-width text suitable for labels, status information and the first graphical applications.

It is deliberately **not** a GUI toolkit. Windows, controls, menus, layout, widgets, proportional fonts and desktop policy belong to a later `libui`.

The layering is:

```text
application
    |
    | gfx_*()
    v
libgfx
    |
    | direct hardware I/O while VIDEO is exclusively owned
    v
video hardware
```

KonaOS remains responsible for ownership and recovery:

```text
application
    |
    | exclusive bind / release
    v
/dev/video
    |
    v
VIDEO driver
```

The VIDEO driver is not in the normal drawing path.

---

## 2. Design principles

### 2.1 Graphics policy belongs in the SDK

The resident VIDEO driver owns:

- device discovery/publication;
- exclusive ownership;
- hardware initialization needed by the console;
- recovery when exclusive ownership ends;
- VDP interrupt ownership where required;
- enough hardware description to allow an exclusive SDK client to operate the device.

`libgfx` owns:

- graphics-mode setup while it owns the VDP;
- accelerated drawing operations;
- batching;
- pixel upload;
- palettes;
- VRAM use for SDK resources;
- fonts;
- glyph expansion and caching;
- text rendering.

The application owns:

- its visual design;
- images and other assets;
- redraw policy;
- higher-level UI state.

No font renderer, image decoder, widget toolkit or graphics command queue is added to the nucleus or resident driver.

### 2.2 Exclusive ownership enables the fast path

`gfx_open()` binds `/dev/video` with `KOS_BIND_EXCLUSIVE`.

While the handle is held:

- console output to the VDP is suppressed;
- `libgfx` may operate the VDP directly;
- graphics operations do not cross IPC;
- the application is responsible for the hardware state it establishes.

When the handle is released, the V9958 driver restores its normal console configuration.

Therefore:

```text
gfx_open()
    -> one bind/acquire
    -> one hardware-info call

drawing
    -> direct I/O only

gfx_close()
    -> unbind/release
    -> driver restores console
```

Process teardown also releases the handle, so an application that exits without calling `gfx_close()` still returns the display to a defined OS state.

### 2.3 Operations describe intent, not Yamaha command names

Public API names describe graphics operations:

```text
fill
copy/blit
upload
text
palette
```

They do not expose names such as HMMM, HMMV or LMMC.

The V9958 backend maps these semantic operations to the best available VDP command.

For GFX v1, the normal path intentionally favors the V9958's high-speed commands.

### 2.4 No per-pixel or per-glyph IPC

Graphics calls execute in application space.

A sequence such as:

```c
gfx_begin();

gfx_fill_rect(...);
gfx_text(...);
gfx_fill_rect(...);

gfx_end();
```

is accumulated by `libgfx` and executed through a tight backend command loop.

A string does not cause one OS call per character.

### 2.5 Host-prepared assets are preferred

The Z80 does not decode PNG, JPEG or another compressed desktop format merely to prove graphics operation.

Host tooling converts source images into a simple VDP-ready Kona image representation.

The target viewer performs only:

```text
open
read header
set mode
stream pixels
show display
wait for key
exit
```

### 2.6 Drawing code is assembly

Speed comes before code size. Every routine that draws or moves pixels is Z80 assembly, from the public entry point to the port: the shapes, fills, copies, upload, text, the glyph atlas, the batch and the pointer's show, move and hide. The header's prototype is the assembly entry, with no C wrapper. Setup and rare calls (open/close, mode, display, palette, information, atlas setup, glyph redefinition, the pointer's table install and shape) stay in C.

---

# 3. VIDEO ABI support

## 3.1 Existing VIDEO interface

The existing VIDEO protocol remains responsible for normal console/video service and lifecycle.

Its existing `KVIDEO_OP_INFO` remains the console-oriented geometry/capability operation and is not changed into a graphics-hardware query.

## 3.2 Direct graphics information

GFX requires one new VIDEO operation, `KVIDEO_OP_DIRECT_INFO` (6,
`abi/kos/protocol.h`). Its reply record and constants live in
`abi/kos/kvideo.h`, which the SDK ships, as `kos/ksound.h` does for the
sound card.

It is served only to the exclusive holder of `/dev/video`; any other
caller gets `-KOS_EBUSY`.

A proposed reply is:

```c
struct kvideo_direct_info {
    uint8_t  version;
    uint8_t  backend;
    uint16_t flags;

    uint16_t vram_kib;

    uint8_t  data_port;
    uint8_t  command_port;
    uint8_t  palette_port;
    uint8_t  indirect_port;
    uint8_t  config_port;

    uint8_t  config_initial;
    uint8_t  reserved[7];
};
```

The record fits comfortably inside one IPC reply.

Initial backend identifiers include:

```c
#define KVIDEO_BACKEND_V9958  1
```

Initial capability flags include only properties needed by the backend, for example:

```c
KVIDEO_DIRECT_IO
KVIDEO_HW_WAIT
KVIDEO_PALETTE
KVIDEO_YJK
```

Port numbers are returned individually. `libgfx` does not assume that future hardware places registers at the same addresses or contiguously.

Applications do not normally inspect this structure. It is consumed internally by the `libgfx` backend.

`config_initial` is the configuration-port value the console uses (its
interrupt route in D0, the porch bit in D1); libgfx writes the
configuration port only to keep that value.

---

# 4. SDK organization

The SDK is a separate static library:

```text
libkos.lib
libtui.lib
libgfx.lib
```

An application that does not use graphics pays no code or data cost for `libgfx`.

Internally:

```text
libgfx
 |
 +-- gfx.c, gfx_mode.c     open/close, mode, display, pages (C)
 +-- gfx_font*.c, atlas.c  the fonts' tables and the atlas layout (C)
 +-- gfx_pointer.c         the pointer's tables and shape (C)
 +-- gfx_upload_xmem.c     an upload from an XMEM object (C, Mk2)
 |
 `-- backends/
      `-- v9958/
           +-- gfx_cmd.asm       the command path and the batch
           +-- gfx_ellipse.asm   the ellipses
           +-- gfx_text.asm      text
           +-- gfx_atlas_draw.asm transparent text
           +-- gfx_upload.asm    streaming upload
           +-- gfx_upload_lz.asm the LZ block upload
           +-- gfx_pointer.asm   the pointer's show, move and hide
           `-- v9958_gfx.c, v9958_io.asm  mode setup, palette, port I/O
```

The application's source includes only:

```c
#include <kos/gfx.h>
```

Backend-specific headers are private to the SDK.

---

# 5. Process-local graphics state

GFX v1 has one graphics context per process.

There is no heap allocation and no need for multiple simultaneously opened graphics devices.

Conceptually:

```c
struct gfx_state {
    int video_handle;

    uint8_t backend;
    uint16_t caps;

    enum gfx_mode mode;
    uint16_t width;
    uint16_t height;

    /* private backend state */
    ...

    /* command batch */
    ...

    /* font/cache state */
    ...
};
```

This state is private to `libgfx`.

The public API does not require the application to pass a context pointer to every operation.

---

# 6. Graphics modes

GFX exposes semantic mode names rather than V9958 mode numbers.

Initial modes:

```c
enum gfx_mode {
    GFX_MODE_512x212_16,
    GFX_MODE_256x212_256,
    GFX_MODE_256x212_YJK,
    GFX_MODE_256x212_YJK_YAE
};
```

On Zephyr-80 these map to:

```text
GFX_MODE_512x212_16
    -> V9958 GRAPHIC 6
    -> 4 bpp
    -> programmable 16-color palette

GFX_MODE_256x212_256
    -> V9958 GRAPHIC 7 / 256-color form
    -> 8 bpp

GFX_MODE_256x212_YJK
    -> V9958 GRAPHIC 7 + YJK
    -> host-prepared YJK pixels

GFX_MODE_256x212_YJK_YAE
    -> V9958 GRAPHIC 7 + YJK + YAE
    -> host-prepared YJK pixels mixed with 16-colour palette pixels
```

The intended usage is:

```text
512×212×16
    normal GUI applications
    tracker
    editor
    future GEOS-like desktop

256×212×256 / YJK
    picture viewer
    artwork/media applications

256×212 YJK+YAE
    a picture with a user interface over it: menus, text, frames
```

GFX v1 does not expose interlaced modes: every mode is 212 lines,
non-interlaced (R#9 = `80h`). The release restores the console's own
display timing.

**Coordinates and pages.** Both GRAPHIC 6 and GRAPHIC 7 have two 256-line
VRAM pages. y runs 0-511: lines 0-211 are the visible screen (page 0) and
lines 256-511 the off-screen page, which belongs to the application while
libgfx holds the display, apart from the pointer's band while the pointer
is in use (section 15).

## 6.1 The YJK+YAE mode

`GFX_MODE_256x212_YJK_YAE` sets R#25's YJK and YAE bits. Each byte is one
pixel:

| Bits | Meaning |
|---|---|
| 7-4 | the palette index (A set), or the 4-bit luminance (A clear: Y = bits 7-4 x 2) |
| 3 | A: set, the pixel shows palette entry bits 7-4; clear, a YJK pixel |
| 2-0 | the pixel's share of the J/K colour its four-pixel group shares |

The four pixels at x & ~3 share one J/K pair whatever their A bits, so a
palette pixel's bits 2-0 still colour the YJK pixels of its group. That
gives the mode its one rule: **a drawing never changes bits 2-0 of a group
it covers only in part.** libgfx keeps it:

- **Colour:** every drawing call takes a palette index 0..15 (above 15 is
  `-KOS_EINVAL`); `gfx_set_palette` programs the 16 entries as in the
  16-colour mode.
- **Fills:** `gfx_fill_rect` with COPY draws the groups the rectangle
  covers whole as one HMMV of `(index << 4) | 08h` (`gfx_clear` is one
  such fill), and each partial group at its left and right edges as two
  LMMVs: AND `07h`, then OR `(index << 4) | 08h`. XOR is one LMMV that
  EORs `index << 4`, leaving A and the shares; drawn twice it restores.
- **Per-dot shapes:** lines, points, outlines and ellipses draw each COPY
  command twice (the same AND/OR pair) and each XOR once. The pair costs
  about twice a G7 shape's command time; the CPU builds the block once.
- **Opaque text** writes whole bytes through the G7 expansion tables, so
  the string's cell is widened to its outer four-pixel group edges: up to
  three dots on each side are filled with the background colour (one
  HMMV each). The glyphs stay at x; only the string's edges, not each
  glyph, are aligned. With `GFX_TEXT_CELL` in the style the string is not
  widened: only its glyph cells change, and each group it covers in
  part (at most one at each end) keeps bits 2-0, its bytes read back
  and rewritten around the glyph writes (up to six VRAM reads and
  writes a row). A prompt or a cursor cell then draws exactly beside
  its neighbours.
- **Transparent text** draws each glyph as two LMMMs from the atlas
  (section 14.1): AND from a mask atlas (ink `07h` on `FFh`), then OR from
  the colour's atlas (ink `(index << 4) | 08h` on `00h`). The band must
  hold two atlases.
- **Copies and uploads** move whole bytes: `src_x`, `dst_x`, `width` (and
  an upload's `x` and `width`) are multiples of 4, as in the YJK mode, so
  every group moves with its own J/K shares. A save-under (copy a
  group-aligned rectangle to page 1 before drawing a menu, copy it back
  after) is therefore exact.
- **The pointer** is a sprite and needs nothing: in the YJK modes the
  V9958 shows sprites in its fixed GRAPHIC 7 sprite colours.

A picture for this mode comes from `tools/kimg.py --mode yae`
(section 16): YJK pixels with an even luminance, A clear.

---

# 7. Core lifecycle API

The minimum lifecycle surface is:

```c
int  gfx_open(void);
void gfx_close(void);

int gfx_set_mode(enum gfx_mode mode);

int gfx_display_enable(uint8_t enabled);

int gfx_get_info(struct gfx_info *info);
```

`gfx_open()`:

1. exclusively binds `/dev/video`;
2. verifies the returned object type is VIDEO;
3. requests `KVIDEO_OP_DIRECT_INFO`;
4. selects the appropriate backend;
5. initializes process-local graphics state.

It does not need to enter a display mode immediately.

`gfx_set_mode()` establishes a complete known graphics state from any VDP state.

The SDK does not depend on console register state.

`gfx_close()` flushes pending work and releases the VIDEO handle. The VIDEO driver's release path restores the console.

---

# 8. Basic drawing operations

The primitive set is small: a clear, a block copy, and the shapes of §8.1
(rectangles, lines, points, ellipses).

```c
typedef uint8_t gfx_color_t;

int gfx_clear(gfx_color_t color);

int gfx_copy_rect(
    uint16_t src_x,
    uint16_t src_y,
    uint16_t dst_x,
    uint16_t dst_y,
    uint16_t width,
    uint16_t height);
```

The copy and the clear always overwrite; the shapes take an operation
(§8.1).

On the V9958:

```text
gfx_clear
    -> HMMV

gfx_copy_rect
    -> HMMM, with direction chosen automatically
```

`gfx_copy_rect()` detects overlap and selects a safe copy direction. Applications do not specify VDP direction bits.

**Alignment in GRAPHIC 6.** Two pixels share a byte, and the high-speed
commands and direct writes move whole bytes, so in
`GFX_MODE_512x212_16` every x and width passed to a drawing, upload or
text call must be even; an odd one is `-KOS_EINVAL`. The 256-pixel modes
take any x.

Any operation may use the off-screen page (y 256-511) as its source or
destination, so a program keeps its tiles, sprites and icons in VRAM and
places them with `gfx_copy_rect()`.

## 8.1 Shapes (v1.1)

```c
enum gfx_op { GFX_OP_COPY, GFX_OP_XOR };

int gfx_fill_rect(uint16_t x, uint16_t y, uint16_t width, uint16_t height,
                  gfx_color_t color, enum gfx_op op);
int gfx_rect(uint16_t x, uint16_t y, uint16_t width, uint16_t height,
             gfx_color_t color, enum gfx_op op);
int gfx_line(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,
             gfx_color_t color, enum gfx_op op);
int gfx_point(uint16_t x, uint16_t y, gfx_color_t color, enum gfx_op op);
int gfx_ellipse(uint16_t cx, uint16_t cy, uint16_t rx, uint16_t ry,
                gfx_color_t color, enum gfx_op op);
int gfx_fill_ellipse(uint16_t cx, uint16_t cy, uint16_t rx, uint16_t ry,
                     gfx_color_t color, enum gfx_op op);
```

**Operations:** `GFX_OP_COPY` writes the colour. `GFX_OP_XOR` combines it
with what is there, so a shape drawn twice disappears (a cursor, a play
marker, a selection).

**How each shape is drawn on the V9958:**

| Shape | Commands |
|---|---|
| `gfx_fill_rect` | HMMV (byte fill) for COPY with byte-aligned x and width; LMMV (logical, per pixel) otherwise: any x in GRAPHIC 6, and XOR |
| `gfx_rect` | four LINE commands; the corners are plotted once |
| `gfx_line`, `gfx_point` | LINE and PSET |
| `gfx_fill_ellipse` | one horizontal span per scanline: COPY an HMMV over its whole bytes (an LMMV for an odd GRAPHIC 6 end dot, and for a GRAPHIC 6 span under four dots), XOR an LMMV |
| `gfx_ellipse` | per scanline, the fill's boundary: the outermost rows whole, the others a left and a right piece, as the fill's spans |

**Ellipses** are computed on the CPU and drawn by the VDP.
- **The algorithm:** the midpoint algorithm walks one quadrant and mirrors
  it, incrementally (the second differences are carried; the loop adds and
  never multiplies). The decision terms are 32-bit (511² does not fit 16
  bits); the per-scanline output is 16-bit.
- **The outline** is the fill's boundary: every fill pixel with a
  4-neighbour outside the fill, so it is closed at any flatness.
- **No double plotting:** the outline's pieces never overlap, so an XOR
  ellipse drawn twice restores every pixel.
- **Circles:** `rx == ry`. A zero radius draws the degenerate line or
  point.

**Bounds and modes:**
- every shape lies inside the mode's width and the 512-line space (an
  ellipse's bounding box included); outside is `-KOS_EINVAL`, queueing
  nothing;
- in YJK only `gfx_fill_rect` with COPY and the four-pixel alignment is
  accepted, since a uniform fill keeps the J/K runs. The other shapes are
  `-KOS_ENOTSUP`;
- in YJK+YAE every shape is accepted, in palette indices, and draws
  through the masked commands of section 6.1.

All shapes are batched in order, like the fills and copies (an ellipse
queues one block per span).

---

# 9. Command batching

## 9.1 Purpose

Even though drawing is direct and does not cross IPC, repeatedly setting up and executing VDP commands from independent high-level C calls is unnecessarily expensive.

GFX therefore provides explicit batching:

```c
void gfx_begin(void);
int  gfx_end(void);
int  gfx_flush(void);
```

Inside a batch, drawing operations append ready command blocks to a process-local queue: each call validates and builds the backend's register block (for the V9958, R#32..R#46) exactly as it would issue it, and the queue holds the blocks in 16-byte slots, 32 of them (512 bytes). A flush streams them in order. Outside a batch the same block is issued as the call returns, so a batch costs a copy per command and buys only the deferral.

When the queue becomes full, `libgfx` automatically flushes it.

## 9.2 Execution

The V9958 backend walks the batch in order:

```text
FILL -> wait as required -> program command registers -> HMMV
COPY -> wait as required -> program command registers -> HMMM
...
```

GFX does not reorder commands.

Ordering is part of the API contract.

**Asynchronous execution (v1.1).** The backend waits for the command
engine before it *starts* a command, not after. A batch returns as soon as
its last command is issued, so the CPU works (sound, the next frame's
data) while the VDP fills, copies and draws lines.

- **CPU VRAM access waits:** every call that touches VRAM through the CPU
  (an upload, opaque text, the palette, a page switch) first waits for the
  command engine, so it can never race a command still writing the same
  pixels.
- **`gfx_wait()`:** waits for the last command to finish, for a program
  that reads VRAM or times its frame.

## 9.3 Calls outside a batch

A primitive called outside `gfx_begin()` / `gfx_end()` executes immediately.

A high-level operation such as `gfx_text()` may still construct a temporary internal batch so a string is never rendered as a sequence of unrelated high-level operations.

---

# 10. Streaming pixel upload

Images are too large to place in a graphics command batch.

GFX therefore has a separate streaming path:

```c
int gfx_upload_begin(
    uint16_t x,
    uint16_t y,
    uint16_t width,
    uint16_t height);

int gfx_upload_write(
    const void *data,
    uint16_t length);

int gfx_upload_end(void);
```

Typical viewer code is:

```c
gfx_upload_begin(0, 0, width, height);

while ((n = read(file, buffer, sizeof(buffer))) > 0)
    gfx_upload_write(buffer, n);

gfx_upload_end();
```

The upload is a run of direct VRAM writes through the data port: libgfx
keeps the position inside the rectangle across calls, setting one VRAM
address per row (one for the whole transfer when the rectangle spans the
full width). Chunks may have any length, so a program never needs the
whole image in RAM: it streams from a file, from extended memory (through
`xread` into a small buffer) or from data it generates.

The data-port loop runs each 256-byte block, and the whole 16s of the
remainder, as sixteen `OUTI`s and a `JP NZ` (B counts the bytes): 16.6
T-states a byte, 4,304 a 256-byte block, a 4 KiB write 68,865 in the
simulator; the last 0-15 bytes go one at a time (38 T-states each). On
the board the V9958's WAIT holds an `OUTI` while the VDP is not ready.

A streaming upload:

- flushes any pending drawing batch before it begins;
- cannot be nested;
- must receive exactly the number of bytes implied by its geometry and current mode;
- may target the off-screen page, so assets are loaded once and copied
  to the screen afterwards.

A 4-KiB application file buffer is a sensible default but is not part of the API.

**Compressed payloads.** `int gfx_upload_lz(const void *block, void *buffer)`
streams one block of a KIMG LZ file inside an upload. The host encoder
`tools/kimglz.py` (shipped with the SDK) splits a KIMG payload into
independent 4 KiB blocks behind a header of block offsets; each block is
byte-aligned LZ (a token of literal count and match length, 255
continuations, a 16-bit offset back inside the block, 0 ending it). The
call decodes the block into `buffer` (4,096 bytes, not overlapping the
block) in assembly and streams the result as one `gfx_upload_write`, whose
result it returns; outside an upload it is `-KOS_EINVAL` before decoding.
The decoder is a library member of its own, linked only by a program that
calls it.

**From XMEM (Zephyr-80 Mk2).** `int gfx_upload_xmem(struct gfx_xsrc *src,
uint32_t at, uint16_t length)` streams `length` bytes of the XMEM object
`src->handle` from `at` into the current upload, through a view in the
data zone `src->zone` that it keeps prepared (closed between calls) and
prepares again only when `at` leaves it; `gfx_upload_xmem_free(src)`
releases it. A picture staged in an object in 16-row steps costs one view
per 8 KiB page and no copy.
The encoder takes matches of five bytes or more: about 1.9:1 on YJK+YAE
scenes, 1.64 M T-states of decode a 40,704-byte scene (simulator), against
2 KiB card reads for half the bytes.

The pixel packing is determined by the current mode:

```text
512×212×16
    two 4-bit pixels per byte

256×212×256
    one pixel per byte

256×212 YJK
    one host-encoded V9958 YJK byte per pixel

256×212 YJK+YAE
    one byte per pixel: a YJK pixel (A clear) or a palette pixel (A set)
```

---

# 11. Palette API

Palette modes provide:

```c
struct gfx_rgb {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

int gfx_set_palette(
    uint8_t first,
    uint8_t count,
    const struct gfx_rgb *colors);
```

`r`, `g` and `b` use the portable SDK representation; the backend converts them to the V9958 palette representation.

For `GFX_MODE_512x212_16` and `GFX_MODE_256x212_YJK_YAE`, at most 16
entries exist.

A mode without a programmable application palette returns `-KOS_ENOTSUP`.

Palette programming is direct I/O and does not require a VIDEO protocol call after ownership has been acquired.

---

# 12. Text model

## 12.1 Text belongs to libgfx

Text is an application-facing graphics primitive even though it is implemented from bitmap glyphs and blits.

The application does not need to:

- upload a font;
- reserve VRAM for glyphs;
- calculate glyph coordinates;
- know which VDP command renders a glyph.

A graphical program can immediately call:

```c
gfx_text(8, 8, "KonaOS", &style);
```

after entering a supported graphics mode.

## 12.2 Default font

GFX v1 supplies one built-in font:

```text
6 × 8 pixels
256 glyphs
8 bytes per glyph
CP850-compatible character layout
```

The canonical bitmap therefore occupies:

```text
256 × 8 = 2048 bytes
```

The font belongs to `libgfx`, not the VIDEO driver.

The source font asset is shared at build time with the console font (the
same pinned `font_cp850_6x8.inc`); there is no runtime dependency between
them. `gfx_open()` copies the built-in font into a 2,048-byte RAM font
that the glyph calls below change.

**The 4×6 font (v1.1).** A second built-in font for dense screens: 128
columns by 35 rows in GRAPHIC 6, as a tracker's pattern view needs.

```text
4 × 6 pixels
256 glyphs, CP850 layout
6 bytes per glyph, the pixels in bits 7..4
1,536 bytes
```

- **Source:** `font_cp850_4x6.inc`, generated from the X11 misc-fixed
  4x6 font (public domain), pinned by SHA-256 like the 6×8 asset and
  imported from the same Zephyr-80 reference.
- **Fit:** in GRAPHIC 6 a 4-pixel glyph row is exactly 2 bytes, so every
  character column is byte-aligned.
- **RAM copy:** made at the font's first use. The 4×6 font is its own
  archive member, so a program that never selects it links neither its
  table nor its copy.

```c
enum gfx_font { GFX_FONT_6X8, GFX_FONT_4X6 };
```

## 12.3 Mutable characters

Applications may redefine glyphs, in the same spirit as programmable character sets on machines such as the C64.

The API is:

```c
int gfx_font_set_glyph(
    enum gfx_font font,
    uint8_t code,
    const uint8_t *rows);         /* 8 rows (6x8) or 6 rows (4x6) */

int gfx_font_reset_glyph(enum gfx_font font, uint8_t code);

void gfx_font_reset(enum gfx_font font);
```

Rows are right-aligned: a 6×8 row's six pixels are its low six bits, a
4×6 row's four pixels its low four bits, the leftmost pixel in the
highest of them. libgfx shifts them into the font's internal layout.

This allows applications to reserve character codes for application-specific symbols:

```text
80h   play
81h   stop
82h   pause
83h   record
84h   arrow
...
```

No separate icon subsystem is required for the first applications.

---

# 13. Text styles and rendering

Text is **opaque** by default; transparent text comes from the glyph atlas
(§14.1).

```c
struct gfx_text_style {
    gfx_color_t fg;
    gfx_color_t bg;
    uint8_t flags;              /* GFX_TEXT_TRANSPARENT (§14.1),
                                   GFX_TEXT_CELL (§6.1) */
    uint8_t font;               /* enum gfx_font; 0 is the 6x8 font */
};
```

A zeroed style's last two fields keep the v1 behaviour: opaque, 6×8.

The basic API is:

```c
int gfx_text(
    uint16_t x,
    uint16_t y,
    const char *text,
    const struct gfx_text_style *style);

int gfx_text_n(
    uint16_t x,
    uint16_t y,
    const char *text,
    uint16_t length,
    const struct gfx_text_style *style);

uint16_t gfx_text_width(const char *text, enum gfx_font font);
```

The cell is 6 × 8 in the default font and 4 × 6 in the 4×6 font, so the
width is `character_count × 6` or `× 4`.

`gfx_text()` is single-line and byte-oriented.

It does not interpret:

- newlines;
- tabs;
- ANSI escapes;
- UTF-8;
- markup.

Those are higher-level facilities.

---

# 14. Text rendering path

Text is drawn by the CPU, straight into VRAM, in two stages:

```text
glyph rows (RAM font)
    |
    v
expansion   font row bits -> pixels in the style's colours
    |
    v
pixel sink  places the pixels on the screen
```

**Expansion** turns a glyph's rows into pixels for the requested
foreground/background pair. The RAM fonts are row-major: one 256-byte
page per glyph row, indexed by the character code, each byte the row's
pixel pattern pre-scaled as an offset into the pair's expansion table.
The tables are rebuilt when the pair (or the mode and font) changes:

| Font | GRAPHIC 6 | GRAPHIC 7 |
|---|---|---|
| 6×8 | 3 bytes per row (two pixels each), from a 64-entry table | 6 bytes per row, one per pixel, from a 64-entry table |
| 4×6 | 2 bytes per row, from a 16-entry table | 4 bytes per row, from a 16-entry table |

**The opaque sink** writes those bytes through the data port, scanline by
scanline: one VRAM address per scanline of the string, then every
glyph's bytes for that scanline, with the hardware WAIT pacing the
writes. No command engine, no per-glyph setup.

Opaque text keeps no VRAM cache: redefining a glyph changes its row bytes
in the RAM font, and the next draw uses them.

## 14.1 Transparent text: the glyph atlas (v1.1)

Transparent text draws only the foreground pixels, leaving whatever is
under the background pixels. It comes from a **glyph atlas** in off-screen
VRAM, copied by the VDP.

- **The atlas area:** `gfx_text_atlas(font, y, lines, first, count)` gives
  libgfx an off-screen band (y and line count) and a glyph range (`first`,
  `count`). A program that uses the pointer keeps the band clear of the
  pointer's lines 496-511 (section 15.2). libgfx builds one atlas per
  text colour in that band:
  - each atlas is the range's glyphs in that colour on colour 0, drawn
    with the opaque sink (expansion, then data-port writes);
  - glyphs are packed in rows one cell high: for the 6×8 font, 85 per
    8-line row in GRAPHIC 6 and 42 in GRAPHIC 7; for the 4×6 font, 128
    per 6-line row in GRAPHIC 6 and 64 in GRAPHIC 7;
  - printable ASCII (32-127, 96 glyphs) therefore takes 16 lines per
    colour (6×8) or 6 lines (4×6) in GRAPHIC 6, and 24 or 12 in
    GRAPHIC 7;
  - an atlas belongs to one font; `gfx_text_atlas` takes the font with
    the band.
  - **Colours:** an atlas is built the first time its colour is used. When
    the band is full, the least recently used colour's atlas is rebuilt in
    its place.
- **Drawing:** `gfx_text_style` gains `flags`; `GFX_TEXT_TRANSPARENT` draws
  each glyph as one VDP logical copy (LMMM) from its atlas, with the
  transparency flag (TIMP), so colour-0 pixels leave the screen untouched.
  - **CPU cost:** about 15 register writes per glyph; the VDP moves the
    pixels.
  - **Batching:** the copies join the batch.
- **Limits:**
  - a glyph outside the atlas range draws nothing and is counted in the
    call's result;
  - transparent text without an atlas is `-KOS_EINVAL`;
  - YJK is `-KOS_ENOTSUP`, as for opaque text;
  - YJK+YAE draws each glyph as an LMMM AND from the mask atlas then an
    LMMM OR from its colour's (section 6.1), so `gfx_text_atlas` needs a
    band of two atlases there (`-KOS_EINVAL` otherwise).
- **Redefined glyphs:** redefining a glyph marks it stale in every atlas,
  and it is redrawn into each at its next use.

Measured on the board (6x8 glyph): direct writes about 1,620 T-states, an
HMMM copy from a VRAM atlas about 3,380.

---

# 15. VRAM ownership

While `libgfx` holds the display, the application owns the graphics-mode
VRAM through coordinates: page 0 (y 0-255) and page 1 (y 256-511), each
with 212 visible lines and 44 spare ones. libgfx uses two bands: the one
the application hands it for the glyph atlas (§14.1), and, while the
pointer is in use, page 1's lines 496-511 for the pointer's tables
(§15.2). It needs no allocator, and the application addresses its
off-screen assets by coordinate.

| Lines | Owner |
|---|---|
| 0-211, 256-467 | the application (the visible lines of both pages) |
| 212-255, 468-495 | the application (spare; the atlas band goes here) |
| 496-511 | the pointer, from its first `gfx_pointer_show` until the next `gfx_set_mode`; the application's otherwise |

## 15.1 Page flipping (v1.1)

Both drawing modes hold two complete pages, so a program can draw one
while the other is shown.

```c
int gfx_show_page(uint8_t page);   /* 0 or 1, switched at vertical blank */
int gfx_wait_vblank(void);
```

- **`gfx_show_page`:** waits for the command engine and the next vertical
  blank, then switches the displayed page (R#2). The switch is atomic, so
  there is no tearing. The program draws the hidden page by its absolute
  coordinates (y + 256 for page 1).
- **Partial present:** to update only a band of the screen (a third, a
  quarter, any rectangle), draw it on the hidden page, then
  `gfx_wait_vblank()` and `gfx_copy_rect()` it onto the shown page.
  - **Speed:** the vertical blank (about 3.2 ms) holds a copy of about
    two full-width GRAPHIC 6 rows (512 bytes), measured on the board. A
    larger band still works, with a short tear.
- **In-place update:** for small items that change often (meters,
  counters, a scope), draw them directly on the shown page right after
  `gfx_wait_vblank()`: fills, text and XOR lines are short commands.
  Before a page switch, copy the band onto the hidden page so both
  pages agree.
  - **No OS support:** neither technique needs interrupts or OS support.
- **Vertical blank:** detected by polling the VDP's retrace flag (status
  register 2, VR), already selected for the command-engine polls. IE0
  stays off while libgfx holds the display.
- **Not provided:** independent per-band page switching, by changing R#2
  from a line interrupt mid-frame. It would need interrupt handling in the
  resident V9958 driver.

## 15.2 The pointer

libgfx draws its own mouse pointer while it holds the display: the console's
pointer (`KVIDEO_OP_POINTER`) is refused with `-KOS_EBUSY` during an
exclusive hold.

```c
int gfx_pointer_show(int x, int y);
int gfx_pointer_hide(void);
int gfx_pointer_shape(const uint8_t *pattern, uint8_t color);
```

- **The sprite:** one 16x16 sprite-mode-2 sprite, the same in both drawing
  modes. Slot 0 is the pointer (pattern 0), slot 1 holds the `D8h`
  terminator. The tables sit where the console keeps its own: colours
  `1F000h`, SAT `1F200h`, patterns `1F800h` (R#5 `E4h`, R#11 `03h`, R#6
  `3Fh`), page 1's lines 496-511.
- **`gfx_pointer_show(x, y)`:** places the hot spot (the pattern's
  top-left dot) at a pixel of the current mode (x 0-511 or 0-255, y
  0-211) and shows the pointer. The first show after a mode set installs
  the tables (registers, colours, pattern, SAT). The V9958 draws a sprite
  one line below its SAT Y, so Y is y - 1; a Y of `D8h` would end the
  table, so it is drawn one line higher (`D7h`). With 212 lines and no
  display offset no y reaches it; the rule guards the move path, and an
  assembly-time check fails the build if the screen ever grows into it.
  X is x / 2 in GRAPHIC 6 (a sprite dot is two pixels wide there) and x
  in GRAPHIC 7.
- **Cost:** the SAT is written only when the entry changes (Y and X,
  two data-port bytes after the command engine finishes); an unchanged
  show touches no port, so a frame loop can call it every pass. Between
  `gfx_upload_begin` and `gfx_upload_end` the stream owns the VRAM
  address: a move waits for the next show after the upload.
- **Sprites only while shown:** a show after a hide (or the first) sets
  R#1's SI (16x16) and clears R#8's SPD, after the SAT is written;
  `gfx_pointer_hide` sets SPD first, then clears SI. A program that never
  shows the pointer runs the command engine with sprites off, as without
  the pointer. `gfx_display_enable` keeps SI.
- **The shape:** `gfx_pointer_shape` takes 32 pattern bytes (the left
  eight columns' sixteen rows, then the right eight's; bit 7 the left
  dot) and one colour 0-15: the palette entry in GRAPHIC 6, the V9958's
  fixed sprite colour in GRAPHIC 7. `NULL` is the default arrow. The
  white arrow is the shape until the first call; the shape is kept in RAM
  and outlasts a mode set.
- **The band:** from the first show until the next `gfx_set_mode`, lines
  496-511 hold the tables. `gfx_set_mode` turns the pointer off (sprites
  off, SI clear, the sprite bases zero) and returns the band; the next
  show installs the tables again. A program switching modes shows the
  pointer again after the switch.
- **Errors:** `-KOS_EINVAL` for a position outside the mode, a colour
  above 15, or any call before `gfx_set_mode`.
- **Release:** `gfx_close` (or the exit) re-runs the console's bring-up,
  which rewrites the sprite tables with the console's own, its pointer
  hidden.

A program tracks the mouse with `kos/mouse.h` over the mode's area
(`mouse_init(&m, handle, 512, 212)`) and passes the position each pass;
`user/sdk/examples/gfx_mouse.c` is the example.

There is no kernel VRAM allocator. There is no cross-process VRAM
ownership problem, because the machine is single-tasking and VIDEO is held
exclusively. The release re-runs the console bring-up, which rewrites
every VRAM table the console uses.

---

# 16. Simple image format

The first picture viewer uses a host-prepared `KIMG` format.

It exists to avoid putting PNG/JPEG decoding on the Z80.

A v1 header is:

```text
offset size field

00     4   magic = "KIMG"
04     1   version = 1
05     1   mode
06     1   flags = 0
07     1   palette_count
08     2   width
0A     2   height
0C     4   payload_size
```

All multibyte fields are little-endian.

The header is followed by:

```text
palette_count × RGB triples
pixel payload
```

Mode uses the same semantic values as `enum gfx_mode`.

Initial payload formats are:

```text
512×212×16
    packed 4 bpp, two pixels per byte

256×212×256
    one native 8-bit pixel per byte

256×212 YJK
    one host-generated YJK byte per pixel

256×212 YJK+YAE
    one byte per pixel; palette_count up to 16
```

The host converter is `tools/kimg.py`, shipped in the SDK's `tools/`. Its
`convert` command requires Pillow and accepts the formats Pillow reads
(PNG, JPEG, ...). It performs:

- scaling;
- cropping;
- color reduction;
- palette generation;
- RGB-to-YJK conversion;
- pixel packing.

The target does none of these.

Conversion options (all belong to `convert`, not `pack`):

- `--resample nearest|box|lanczos`: `nearest` remains the default and preserves
  hard pixel edges. `box` averages source pixels and is useful for exact
  integer-ratio reduction. `lanczos` gives smoother high-quality reduction,
  with possible ringing. Center-cropping and aspect-ratio handling are the
  same for all three, in G6, G7 and YJK. Inputs already at the requested size
  are not cropped or resized.
- `--sharpen`: enable Pillow's unsharp mask **after resizing, before encoding**.
  It is off by default. Tune it with `--sharpen-radius` (default `0.8`),
  `--sharpen-percent` (`120`) and `--sharpen-threshold` (`2`). Radius must be
  finite and nonnegative, percent nonnegative, threshold 0..255. It can improve
  typography after downsampling, but can also create halos. Tuning flags alone
  do not enable sharpening.
- `--yjk-quality fast|optimized`: `fast` remains the default, including the
  original RGB888-to-RGB555 truncation and average-colour J/K approximation.
  `optimized` uses nearest-value RGB555 rounding (`(value*31+127)//255`),
  searches J/K within +/-3 of the average estimates, clipped to -32..31,
  and exhaustively searches all 32 Y values for each pixel. It minimizes
  summed squared RGB555 reconstruction error for the four-pixel group within
  that neighborhood. Ties prefer the smallest J, then K, then per-pixel Y.
  This is a local chroma search, not a global search over every J/K pair.

Both YJK paths use the existing decoder: R = clamp(Y+J), G = clamp(Y+K),
B = clamp((5Y-2J-K)//4), all in 0..31. Blue rounding has not changed; it is
pinned by independent decoder tests. On **identical RGB555 input**, optimized
error cannot exceed fast error because its search includes the fast J/K and
every possible Y. Actual RGB888 paths quantize differently, so complete-image
comparisons are measured rather than asserted as a universal invariant.
Bounded decoded-ramp and repeated-group caches reduce host processing time.
These options change asset generation only; KIMG v1 and target rendering are
unchanged, and no additional dependency beyond Pillow is needed.

```sh
# Original defaults:
python3 tools/kimg.py convert title.png title.kimg --mode yjk
# Illustration/typography, with optional sharpening:
python3 tools/kimg.py convert title.png title.kimg --mode yjk \
    --resample lanczos --sharpen --yjk-quality optimized
# Exact integer-ratio reduction (e.g. 1280x1060 -> 256x212):
python3 tools/kimg.py convert title.png title.kimg --mode yjk \
    --resample box --yjk-quality optimized
```

`--mode yae` encodes for `GFX_MODE_256x212_YJK_YAE` (section 6.1): the
same J/K choice as `yjk` (fast or optimized), but each pixel takes the
nearest **even** luminance, so A (bit 3) stays clear and every pixel is a
picture pixel. The mode has 16 luminance levels instead of 32; on painted
artwork the difference is slight, most visible in dark gradients.

```sh
python3 tools/kimg.py convert scene.png scene.kimg --mode yae --size 256x159 \
    --resample lanczos --yjk-quality optimized
```

Run `python3 tools/kimg_compare.py` for a full 256x212 comparison on the
existing parrot image and a generated gradient/lettering fixture. It writes
source/reference/decoded PNGs, IMG files and timing/SSE/size measurements under
`build/kimg-quality/`; it never rewrites the committed golden fixtures. See
[KIMG quality acceptance](kimg-quality.md) for the recorded run and limitations.

For pixels already encoded in the native G6, G7, YJK or YAE packing, use `pack`
instead of `convert`. It adds only the KIMG header and optional palette;
pixel bytes are copied unchanged, without Pillow or image conversion:

```sh
python3 tools/kimg.py pack scene.g7 scene.img --mode g7 --size 256x144
python3 tools/kimg.py pack scene.g6 scene.img --mode g6 --size 512x212 --palette palette.rgb
python3 tools/kimg.py pack scene.yjk scene.img --mode yjk --size 256x212
python3 tools/kimg.py pack scene.yae scene.img --mode yae --size 256x159 --palette ui.rgb
```

Without `--size`, dimensions default to the mode's screen size (512x212 for
G6, 256x212 for G7/YJK/YAE). Dimensions must fit that screen; G6 width must
be even and YJK/YAE width must be a multiple of four. The input must contain
exactly the tightly packed pixels: G6 uses `width * height / 2` bytes and
G7/YJK/YAE use `width * height` bytes. Headers (including MSX BSAVE), row padding and trailing
palettes are not part of the pixel input and are rejected by the length check.

`--palette` is optional, for G6 and YAE. Its binary file contains 1-16 RGB888
triples in R/G/B order, with each component an 8-bit byte, matching KIMG's
palette format. These bytes are copied unchanged; a native VDP register
palette dump is not an RGB888 palette. Omitting it writes `palette_count=0`,
so the picture does not override the mode's palette. G7/YJK reject `--palette`.
A YAE file's palette serves its palette pixels and the program's drawing;
`pview` programs it before the upload.
The output extension may be `.img` or `.kimg`; both contain KIMG v1.

To see a KIMG file as the hardware will show it, render it back to PNG
with `preview` (Pillow required):

```sh
python3 tools/kimg.py preview title.kimg title.png             # one PNG pixel per screen pixel
python3 tools/kimg.py preview title.kimg title.png --display   # screen proportions
```

It decodes the payload with the V9958's own rules:

- **G6:** each nibble through the hardware palette. The file's RGB888
  colours are cut to the V9958's 3 bits per channel (`>> 5`, as
  `gfx_set_palette` writes them); entries the file does not set keep
  the console's palette, which is also what a file without a palette
  shows with.
- **G7:** the fixed GRB 3-3-2 colours, the 2-bit blue at levels 0, 2, 4
  and 7 of 7.
- **YJK:** the YJK decoder above, at 5 bits per channel.
- **YAE:** YJK pixels (A clear) through the same decoder with the even
  luminance of bits 7-4; palette pixels (A set) through the palette as G6.

Levels expand to 8 bits as the emulator's DAC model does (3-bit
`v<<5 | v<<2 | v>>1`, 5-bit `v<<3 | v>>2`). `--display` scales the PNG to
the screen's proportions: a G6 pixel is half as wide as a G7/YJK pixel and
a line is about twice as tall as a G6 pixel is wide, so G6 pixels become
1 x 2 and G7/YJK/YAE pixels 2 x 2, every mode 512 wide. The PNG holds the
picture only; `pview` centres a smaller picture on a cleared screen.

The target format does not depend on the source format. Golden IMG fixtures
are committed pre-converted, so the target build and format-only tests do not
need Pillow. Host conversion/quality tests require Pillow and skip without it.

---

# 17. Picture viewer

The first graphical application is `pview.exe`, a card application built
with the standalone SDK like any other user program
(`UserSoftware/PView/`).

Usage:

```text
pview picture.kimg
```

Its complete lifecycle is:

```text
open KIMG
    |
read/validate header
    |
gfx_open()
    |
gfx_set_mode(image.mode)
    |
disable display
    |
set palette if present
    |
gfx_upload_begin()
    |
read file in useful blocks
    |
gfx_upload_write()
    |
gfx_upload_end()
    |
enable display
    |
wait for key
    |
gfx_close()
    |
return to shell
```

For a full-screen image:

```text
G6: 512 × 212 × 4 bpp = 54,272 bytes
G7: 256 × 212 × 8 bpp = 54,272 bytes
```

Thus the high-color viewer does not inherently require more framebuffer I/O than the high-resolution 16-color mode.

The first viewer SHOULD support:

```text
GFX_MODE_256x212_256
GFX_MODE_256x212_YJK
GFX_MODE_256x212_YJK_YAE
```

G6 image support is useful but is not required to prove the first viewer milestone.

The viewer uses the normal Kona input path to wait for a key; it requires no special graphics-input mechanism.

---

# 18. Error and recovery rules

Every public function returns 0 or a negative Kona error unless it naturally returns a value.

`gfx_open()` is atomic from the application's perspective:

```text
failure before exclusive acquire
    -> no graphics state exists

failure after acquire
    -> release VIDEO before returning the failure
```

`gfx_close()` is safe after any successful `gfx_open()`.

A failed graphics application must never require reboot merely to recover the console.

Because process exit releases handles, the OS remains the final recovery mechanism even when application cleanup is skipped.

---

# 19. Performance rules

The first implementation follows these rules:

1. **No primitive drawing IPC.**
2. **No per-glyph IPC.**
3. **No per-pixel syscall or IPC path.**
4. Repeated drawing operations use a local batch.
5. Large images use one continuous streaming upload, fed from file-sized chunks.
6. Opaque text writes expanded glyph pixels straight to VRAM; transparent text copies from a VRAM glyph atlas.
7. Logical VDP commands are used only where their semantics are required: shapes with XOR or unaligned edges, lines, points and transparent text.
8. The SDK does not clear, copy or rebuild resources unnecessarily.
9. Mode changes establish complete known state rather than depending on what the console previously programmed.
10. Commands run asynchronously: the CPU waits for the command engine only before the next command or a CPU VRAM access.

---

# 20. Explicit non-goals for GFX v1

GFX v1 does not provide:

```text
windows
widgets
menus
buttons
proportional fonts
UTF-8
font files
anti-aliased text
alpha blending
general raster operations (beyond COPY and XOR for shapes)
application-visible VRAM allocation
arbitrary surfaces
image scaling on the Z80
PNG/JPEG decoding on the Z80
interlaced modes
per-band page switching from a line interrupt
compositing
a retained scene graph
```

None of these are requirements for the viewer or basic text.

They are added only when a real application requires them.

---

# 21. Future extension boundary

The intended future stack is:

```text
applications
    |
   libui
    |
   libgfx
    |
direct graphics backend
    |
exclusive /dev/video ownership
```

`libui` may eventually provide:

```text
windows
controls
menus
dialogs
text fields
scrollbars
layout
focus
mouse interaction
```

Those features do not move into `libgfx` or the VIDEO driver.

The future tracker should consume `libgfx` directly first. Reusable UI behavior discovered while implementing real graphical applications may later be extracted into `libui`.

---

# 22. Initial implementation packages

## GFX-1 — exclusive graphics foundation

Implement:

```text
KVIDEO_OP_DIRECT_INFO
gfx_open
gfx_close
V9958 direct-I/O backend
gfx_set_mode
gfx_display_enable
```

Acceptance:

```text
shell
 -> gfx test enters G6
 -> clears screen
 -> waits
 -> exits
 -> normal console is completely restored
```

No graphics draw operation uses VIDEO IPC after initialization.

## GFX-2 — streaming image upload and the picture viewer

Implement:

```text
gfx_upload_begin
gfx_upload_write
gfx_upload_end
gfx_set_palette
KIMG v1
```

Build a host-prepared image fixture.

Acceptance:

```text
pview test.kimg
 -> enters G7
 -> displays the complete image
 -> keypress
 -> returns to a correct shell
```

Add YJK as the high-color acceptance case.

## GFX-3 — accelerated primitives and batching

Implement:

```text
gfx_begin
gfx_end
gfx_flush
gfx_clear
gfx_fill_rect
gfx_copy_rect
```

V9958 mapping:

```text
FILL -> HMMV
COPY -> HMMM
```

Acceptance proves command ordering, overlap-safe copies and automatic batch flushing.

## GFX-4 — simple text

Implement:

```text
built-in 6×8 font (RAM copy)
gfx_text
gfx_text_n
gfx_text_width
gfx_font_set_glyph
gfx_font_reset_glyph
gfx_font_reset
expansion and the opaque pixel sink
```

Text support is initially required in:

```text
GFX_MODE_512x212_16
GFX_MODE_256x212_256
```

Pure YJK text is not required for GFX v1.

Acceptance:

```text
draw several text strings
draw at least two foreground/background pairs
redefine one glyph
draw it
restore it
draw it again
exit and recover the console
```

The renderer writes glyphs directly; the expansion and the sink are separate,
and the glyph atlas (§14.1) is built with them.

## GFX-5 — shapes (v1.1)

```text
enum gfx_op (COPY, XOR) on every shape
gfx_fill_rect (HMMV, or LMMV for unaligned and XOR)
gfx_rect (four LINEs)
gfx_line, gfx_point (LINE, PSET)
gfx_ellipse, gfx_fill_ellipse (CPU midpoint, VDP spans)
```

## GFX-6 — asynchronous execution and page flipping (v1.1)

```text
asynchronous batches (wait before a command, not after), gfx_wait
gfx_show_page (R#2 at vertical blank)
gfx_wait_vblank (status 2 VR polling)
partial present by copy, demonstrated
```

## GFX-7 — the 4×6 font and transparent text (v1.1)

```text
the 4x6 font (its own member), font selection in the text style
gfx_text_atlas (per font)
GFX_TEXT_TRANSPARENT (LMMM + TIMP from per-colour atlases)
stale-glyph rebuild after a redefinition
```

---

# 23. GFX v1 completion criterion

GFX v1 is complete when both of these programs work on physical hardware:

```text
pview
-----
shell -> high-color image -> key -> shell


gfxdemo
-------
shell
 -> G6
 -> fills
 -> copied rectangles
 -> normal text
 -> multiple text colors
 -> application-defined glyph
 -> shell
```

Both must leave the display and console in their normal KonaOS state when they exit.

At that point the platform has enough graphics infrastructure to begin the first real graphical application without adding further resident OS machinery.

**GFX v1.1** is complete when SN-Track (`docs/sntrack-ui.md`) plays a
song on physical hardware through libsnd:
- the 16-colour mode at 128 columns in the 4×6 font: all 16 voices with
  per-row backgrounds and line separators;
- the view is paged: the play cursor moves one row per music step as two
  XOR fills, and at a page's last row the next page, already drawn on the
  hidden page, is shown with `gfx_show_page`;
- the panels change only when their data does, on both pages;
- no audible glitch, and the display and console restored on exit.
