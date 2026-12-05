# Graphics and image architecture

## A graphics session

libgfx owns process-local drawing policy for an exclusively held V9958 VIDEO device. [gfx.h](../user/sdk/include/kos/gfx.h) is the API contract; [kvideo.h](../abi/kos/kvideo.h) owns provider/direct-info records. This explains capabilities, VRAM ownership, submission/completion and upload lifetime.

A graphics application needs more than a way to put a pixel on the screen. It needs to decide what stays in video memory, when to submit a drawing operation, which parts of the screen to redraw, and when a new image becomes visible. A picture viewer and a text editor may use the same hardware while making very different decisions about all four. KonaOS places those decisions in the application and its libraries rather than in a permanent graphics subsystem in the nucleus.

The V9958 has its own video memory and a command engine. A program can ask that engine to fill or copy a rectangle while the CPU performs other work. It can also write packed image data directly through the video ports. The cost of invoking a kernel service for every drawing operation would obscure much of the advantage of those mechanisms. Instead, libgfx acquires the right to operate the device, then executes its rendering path in the application's address space.

The architectural distinction is important: the driver owns the transition between users of VIDEO; the SDK owns the rendering machinery during a session; the application owns its presentation. An exclusive device handle is not a hardware-enforced barrier on a trusted Z80. It is a system-wide ownership agreement that allows the console and the graphics program to coexist without independently changing the same VDP registers.

## The VIDEO contract

The SDK negotiates VIDEO type/backend/version through IPC, then draws through reported direct ports. The driver retains device ownership/reset/console restoration policy. There is no per-pixel or per-glyph IPC. CPU buffers/XMEM views and VRAM are different address spaces with different lifetime rules.

### From the console to an exclusive graphics session

A normal native application can write text to a console without knowing the display hardware. The console provider composes the appropriate device services and the VIDEO driver maintains the corresponding hardware state. A graphics application needs a different arrangement because its rendering may depend on an uninterrupted sequence of VDP register, command and address operations.

```text
 normal console         exclusive acquisition          graphics session
 CONSOLE -> VIDEO   --> bind / negotiate backend  --> application + libgfx
                                                       |       |
                                                 direct ports  VRAM layout
                                                       |
 console restored   <-- unbind / device release  <-----+
```

At acquisition the SDK binds the VIDEO publication and asks for its direct-access capabilities. It checks that it understands the backend before using the returned ports. This is the point at which the kernel and provider participate in the session. A fill, a text string or an image upload does not subsequently make an IPC request for each unit of drawing. The backend translates those operations into hardware commands and port sequences itself.

Releasing the exclusive handle returns ownership to the driver, which is responsible for console restoration. Process teardown also releases process-owned handles. This gives the system a recovery path when an application exits without explicitly closing the graphics session, but it is not a promise that arbitrary hardware failures or an unacknowledged release can always be recovered. The application should explicitly finish its drawing and close the session on its normal exit path.

### The portability boundary

The API describes operations such as rectangle fill, copy, line and text rather than using the V9958's command mnemonics as its public vocabulary. This allows the backend to choose the most suitable implementation for an operation. It also prevents the application from having to repeat register-level code every time it draws.

That abstraction does not make every graphics mode or asset portable to every conceivable device. Capabilities, pixel packing and video-memory geometry remain significant. A program that uses a mode-specific encoded image or reserves particular VRAM scanlines depends on those properties. A backend with different hardware would have to implement the SDK contract and report compatible capabilities; applications would still need to respect the modes they actually use.

## Rendering components

Lifecycle/mode code owns the exclusive handle and dimensions; V9958 assembly owns port sequences and commands; font/atlas code owns text preparation; pointer code owns sprite tables; upload code owns the CPU VRAM-address stream. Host tools encode KIMG/KIMGLZ/font assets. Applications coordinate VRAM regions and presentation.

The components cooperate around a single graphics session:

```text
  Application
    presentation, layout, redraw, resource lifetimes
       |
       v
  libgfx
    session/mode state -- drawing primitives -- command queue
          |                    |                 |
          |             font/atlas/pointer      |
          |                    |                 |
    image upload -------------------------------+
                              |
                              v
                     V9958 hardware backend
                     registers / command engine / CPU VRAM writes
                              |
                              v
                             VRAM

  Host artwork --> KIMG encoder --> file / KRES / XMEM --> upload
```

A font atlas, for example, belongs to the text subsystem but uses the same video memory as application images and the same command engine as rectangle operations. A pointer update also writes hardware state. Even though each component has a separate responsibility, the application must give them compatible allocations and arrange operations so that no subsystem steals the VRAM address from another in mid-transfer.

## Modes, commands and image sources

Supported modes are 512×212 with 16 palette colours, 256×212 with 256 colours, host-encoded YJK, and YJK+YAE. Exact mode enum/capabilities and drawing restrictions are in [gfx.h](../user/sdk/include/kos/gfx.h).

Primitive operations include fill/copy/line/shapes, logical operations, text, palette, pages and pointer support. `gfx_begin/end/flush` manage queued commands; submitting a command and waiting for engine completion are distinct. `gfx_wait` does not submit pending records; callers flush queued work before relying on its completion. Page selection, vblank wait and display enable are separate operations.

[KIMG](../user/sdk/include/kos/kimg.h) is a 16-byte header (`KIMG`, version/mode/flags/palette count, width/height, 32-bit payload size), RGB palette triples, then packed pixels. The header owns exact offsets; [the encoder](../tools/kimg.py) owns host conversion. KIMGLZ carries trusted compressed input for the upload decoder, not a bounds-checking general decompressor.

### Choosing a pixel representation

The four modes represent two different choices: how many logical pixels fit on a line and how a pixel's colour is encoded. The 512-column palette mode (GRAPHIC 6) stores two four-bit pixels per byte. It suits interfaces that need horizontal text and widget resolution. The 256-column modes use one byte per pixel and offer different colour representations. The ordinary indexed/direct-colour drawing path should not be confused with YJK, where colour information is distributed among neighbouring pixel bytes.

| Mode | Packed bytes per full row | Useful application design |
|---|---:|---|
| 512×212, 16 palette colours | 256 | Text, editors, tracker and graphical interface chrome |
| 256×212, 256 colours | 256 | Pictures and applications using ordinary byte-sized pixel values |
| 256×212, YJK | 256 | Host-prepared artwork |
| 256×212, YJK+YAE | 256 | Artwork with palette-colour text, menus and other graphics |

All four have the same full-width row byte count despite their different horizontal resolutions. The uncompressed visible payload of a full 212-line screen is therefore 256 × 212 = 54,272 bytes, before a KIMG header or palette. A program can stream that payload instead of attempting to keep a full-screen image in ordinary primary memory alongside its own code and stack.

### YJK+YAE: drawing over a shared chroma representation

YJK encodes luminance and chroma differently from an ordinary indexed bitmap. Four adjacent bytes contribute to a shared J/K chroma pair. YAE adds an attribute bit that allows individual pixels to display one of sixteen palette colours rather than their YJK colour. It is especially useful when an application wants a richly coloured picture with a crisp, limited-palette user interface over it.

The important detail is that the attribute does not remove the byte from its four-pixel chroma group. In YJK+YAE each byte has this structure:

```text
   bits 7..4         bit 3        bits 2..0
 +----------------+-------------+-------------+
 | Y or palette   | A attribute | J/K share   |
 +----------------+-------------+-------------+

 A = 0: upper nibble encodes luminance (Y = nibble × 2)
 A = 1: upper nibble selects the palette entry
 lower three bits contribute to group chroma in both cases
```

All bytes at x coordinates in the same group, starting at a multiple of four, contribute their lower bits to the shared chroma. Even if the second pixel is displayed as a palette colour, changing its lower three bits may change the colour of the first, third or fourth pixel when those are still YJK pixels.

Suppose a picture occupies a four-pixel group and a menu border must replace only pixel 1:

```text
 before:    YJK pixel 0 | YJK pixel 1 | YJK pixel 2 | YJK pixel 3
 low bits:      j0      |      j1     |      k0     |      k1

 after:     YJK pixel 0 | palette  1  | YJK pixel 2 | YJK pixel 3
 low bits:      j0      |      j1     |      k0     |      k1
```

The names j0, j1, k0 and k1 here merely illustrate the four contributions; they are not a wire-format ordering specification. The correct change is to replace the attribute and palette/luminance bits of the chosen byte while preserving its low bits. Replacing the entire byte with a literal palette value would corrupt chroma for the group.

This yields two rendering cases. A fill covering a complete group can replace all four bytes, since none of the original YJK pixels in that group remains visible. A fill or shape covering only part of a group must preserve the lower three bits. The backend can express the latter as a logical AND with `07h` followed by a logical OR with `(palette_index << 4) | 08h`. In contrast, an XOR operation on the upper colour bits can leave the shared contributions unchanged. A whole-group copy or upload moves all four chroma contributions together, which is why source and destination alignment matter for YJK image rectangles.

Text introduces the same issue at glyph boundaries. The ink and background of an opaque string may cover part of a group at its two ends. Widening the rendered cell to group boundaries allows a whole-byte rendering path where appropriate, but an exact cell update must instead preserve the chroma contributions at those edges. Transparent text has a more demanding constraint: the background pixels are not to be modified at all. A mask atlas can retain the low bits for an ink pixel and leave the untouched background intact; a second colour atlas sets the palette and attribute bits without overwriting the group's chroma. Two logical copies realize that composition. This is why a YAE transparent text atlas needs room for both mask and colour material.

The same rule applies when saving the screen behind a popup. If a menu occupies x=11 through x=30, its saved-under region should cover x=8 through x=31 so that the backing copy consists of complete four-pixel groups. Restore that aligned region when dismissing the menu. The additional pixels in the saved area are not necessarily part of the menu; they ensure the colour representation can be restored as a unit. Ordinary arbitrary byte copies of only the menu's exact horizontal extent are not equivalent.

In pure YJK, a pixel is not independently selectable from the palette in this way. Choose YAE when drawing a palette interface over a picture. Keep the source artwork in host-encoded form; libgfx is a drawing library, not a general RGB-to-YJK converter. Mode-specific operation restrictions remain in the API contract.

## Drawing state and VRAM layout

The singleton graphics state retains mode metadata across close/reopen. A successful `gfx_open` therefore does not certify mode initialization for that session: set a mode after every open. The RAM font is process-owned; text fonts include 6×8 and 4×6 variants. An atlas uses spare VRAM scanlines, shared colour slots and per-glyph cell tables.

Two visible pages use 256-line spacing within VRAM where the mode supports them. Atlas bands, pointer tables and application images must not overlap. The pointer's deferred table/address updates cannot interfere with an active upload stream. YJK is host-encoded; operations that assume indexed pixels have mode restrictions rather than arbitrary RGB conversion.

### Layout is a graphics-memory resource

VRAM is not an extension of the CPU's primary heap. The processor reaches it using VDP operations, and an XMEM handle cannot name a region of VRAM. Conversely, a video coordinate is not an ordinary C pointer. The SDK makes use of this distinction by letting the hardware copy pixels between regions without first transferring them to the Z80.

A typical two-page arrangement uses the first 212 lines of each 256-line page for visible content and the remaining lines for working storage. The second page can hold a frame under construction while the first remains visible. Spare regions may contain glyph atlases, application assets or pointer tables, but only if the allocations do not overlap.

```text
       VRAM coordinates (two 256-line pages)
   0   +------------------------------------+
       | page 0 visible image, 212 lines    |
 212   +------------------------------------+
       | spare / application or atlas       |
 256   +------------------------------------+
       | page 1 visible image, 212 lines    |
 468   +------------------------------------+
       | spare / application or atlas       |
       | reserved pointer tables when used |
 512   +------------------------------------+
```

The active screen and hidden screen have separate content, but the command engine and CPU VRAM address machinery are shared. The application needs to coordinate both the spatial allocation (which rectangles belong to which purpose) and the temporal allocation (which operation currently controls the address/command sequence). Changing display mode changes the interpretation of coordinates and can invalidate the arrangement. Reestablish it when setting a mode, rather than assuming the preceding session's configuration is still suitable.

### Text: expansion versus copying

A bitmap font is compact in CPU memory: each glyph is represented by rows of foreground/background bits. To render opaque text, the backend expands those bits to the packed pixel representation of the selected mode and writes the resulting pixels. This is useful when the text cell is intended to replace the background.

Transparent text instead needs to preserve arbitrary artwork behind the glyph. The off-screen atlas approach builds glyph cells in video memory and uses the command engine to copy only the ink pixels. It trades off-screen storage and initial glyph preparation for reuse. Colour-specific atlas material and glyph ranges are important because the cached pixels are already encoded for a particular font, mode and colour. The application supplies a band sufficiently large for the required atlas; it should not let an image upload subsequently overwrite that band. The YAE mask/colour case described above needs additional space because it cannot use a simple transparent copy of an ordinary indexed glyph.

For an application with a frequent status display, opaque text on a known background may be the simpler choice. For captions over changing artwork or text on a patterned background, an atlas avoids reconstructing the background every time a glyph is drawn. These are rendering policy choices rather than new console or nucleus services.

## Open, draw, upload and close

Open binds `/dev/video` exclusively, validates type/direct-info/backend and installs ports/font state before publishing drawing ownership. Mode selection waits/configures the VDP, resets relevant drawing state and leaves presentation/display policy to the caller. Close waits already submitted work when mode metadata says it exists, attempts release, discards queued records and clears local ownership; release failure is ignored.

Batching retains command records until submission. Assembly serializes VDP register/address sequences with the documented IFF behavior and waits where command/address ownership requires it. Text can use opaque glyph expansion or a transparent atlas, with YJK+YAE mask/colour-slot requirements.

Upload begin checks geometry/pixel packing, attempts a flush (ignoring its result) and publishes one active stream. Writes consume complete admitted chunks, split rows/address programming and preserve bytes already output. End clears active before checking completeness; incomplete end is cancellation with an error, not rollback.

An XMEM upload borrows an object/zone plus caller-owned reusable prepared view. It prepares without mapping, opens around each clipped upload, attempts close and reuses the closed descriptor. Caller closes/retires it before freeing the object. LZ decode requires separate adequate source/output storage and valid terminated match history before upload admission.

### The three stages of drawing

Batching does not mean the VDP runs several commands simultaneously. It allows the SDK to collect command descriptions and submit them in order through the backend. Before the next hardware command can use the engine, the previous one must have reached the appropriate completion state. After the last command is submitted, the CPU need not always wait for it before returning to other work.

```text
 CPU       build A   build B   flush: issue A   wait/issue B     other work
 queue     [A]       [A B]                    drains
 VDP                              execute A     execute B ------ done
 display  ----------------------- currently selected page ----------------
```

There are consequently three different milestones: a primitive has been accepted into the software queue; the primitive has been submitted and completed by the device; and the page containing the result has become visible. Confusing those stages is a common way to get incomplete frames. A wait on the command engine cannot submit a record that is still in the software queue. Flush first, then wait if the next operation depends on completed pixels. Presentation is a separate choice, as is synchronization with vertical blank.

The software queue is valuable when an application is composing a number of drawing operations, but it is not a place to put the bytes of a full image. Large CPU-to-VRAM transfers use the streaming path instead.

### An upload is a continuing operation

An upload begins by establishing rectangle geometry and a position in the packed stream. Each subsequent write consumes bytes from that stream. A caller can read an image in bounded chunks without allocating the entire rectangle in conventional memory. The upload machinery advances across rows and programs the video address as needed, with a simpler continuous case for a full-width rectangle.

```text
 file or KRES entry --> bounded CPU buffer --+
                                             |
 XMEM object --> prepare/open view ----------+--> upload write --> VRAM
                  close view afterward       |
 generated packed pixels -------------------+
```

The bytes are already in the destination mode's representation. If the mode packs two pixels per byte, the caller supplies packed bytes, not one byte for each logical pixel. If the destination is YJK/YAE, the source must preserve the complete group representation and the rectangle alignment rules.

XMEM avoids an intermediate buffer when the object can be displayed through an appropriate DATA zone. Prepare the view, open it around the portion being consumed, and close it before reusing its logical addresses. For a large object, the usable span returned by view preparation determines how far the upload can advance on that mapping. The SDK's reusable prepared view can reduce repeated setup but does not extend the lifetime of a pointer after the view is closed. The object remains owned by the caller, and view retirement must precede releasing it.

Compressed KIMGLZ material uses a different path: decode a trusted block into suitable separate CPU storage, then send the unpacked representation to the same streaming interface. Compression is an asset-delivery choice, not a different graphics mode. The host does the expensive conversion of artwork and palette into native bytes. The application does not need to implement a desktop-format PNG or JPEG decoder merely to display a prepared picture.

During the upload, another operation that independently programs the CPU VRAM address can destroy the stream's state. Complete or cancel the upload before proceeding with such operations. Incomplete output is a partially drawn rectangle, not an atomic transaction. If it must never be shown, target an off-screen region and present it only after completion.

### Presenting one image without showing a partial upload

Bind VIDEO with `gfx_open`, check acquisition and call `gfx_set_mode` for this session. Choose the destination page and reserve any atlas or pointer bands before setting the VRAM write address. Read the KIMG palette and geometry, then feed complete packed pixel chunks that fit both the source span and the upload's remaining count. An upload can span many XMEM views. Finish using the current pointer before replacing the view.

Keep the display on the existing page until the image has arrived. If drawing commands add a caption, flush their queue before waiting for hardware completion. Then select the display page, synchronizing with vertical blank as required. A failure half-way through upload requires a redraw or discarding the partially filled page. Merely closing the upload cannot retract bytes in VRAM.

For interactive drawing, track the mouse in logical screen coordinates and convert to mode coordinates before clipping the brush rectangle. In a switch from 512 to 256 columns, a point halfway across the screen moves from x=256 to x=128. Mode setup also changes offscreen allocations. Reestablish the pointer before displaying it in the new mode.

## Port and buffer ownership

Live exclusive ownership, explicit mode setup, resident code/data/stack and serialized singleton use are required. Keep VRAM upload address ownership exclusive until end; ordinary drawing/CPU VRAM operations cannot independently steal it. Direct OUT sequences are not protected from arbitrary competing native code.

Caller arithmetic must keep packed row-bytes × height representable: the assembly remaining count is modulo 65536, even for geometrically valid rectangles. Signed count results at least 32768 can look negative without being errno. Atlas `first+count` and `y+lines` checks narrow to 16 bits; callers prevent wrap before table/band admission.

## Partial drawing and release

A failed draw/upload can follow earlier VRAM output. Oversized upload chunks are refused whole, but prior writes remain. Null data is accepted only for zero length, and even zero length can still program/wait on the full-width path. End cannot retract pixels.

Ignored `vclose/vfree` results can retain a prepared id; failed retirement followed by descriptor reuse can produce an out-of-range view calculation. Callers own exclusive closed-view state and error handling. Trusted LZ input has no general source/output/offset/history validation. Atlas wrap can bypass range checks and overrun its fixed cell tables. These are source limitations, not guarantees of defensive admission.

## Rendering budgets

Command batching amortizes setup; direct port access avoids repeated IPC. Text atlases consume spare scanlines and need explicit allocation against pointer/image use. Queue/table capacities, mode-specific pitch and upload count width are source constraints. No unmeasured frame-rate, command-latency or stack bound is promised.

## Implementation locator

| Source | Responsibility |
|---|---|
| [Lifecycle](../user/sdk/gfx/src/gfx.c), [mode](../user/sdk/gfx/src/gfx_mode.c) | Session and presentation state |
| [Backend](../user/sdk/gfx/src/backends/v9958/v9958_gfx.c), [commands](../user/sdk/gfx/src/backends/v9958/gfx_cmd.asm) | VDP capability/queue and command execution |
| [Atlas](../user/sdk/gfx/src/gfx_atlas.c), [text](../user/sdk/gfx/src/backends/v9958/gfx_text.asm) | Glyph geometry and rendering |
| [Pointer](../user/sdk/gfx/src/gfx_pointer.c) | Sprite/table ownership |
| [Upload](../user/sdk/gfx/src/backends/v9958/gfx_upload.asm), [XMEM upload](../user/sdk/gfx/src/gfx_upload_xmem.c), [LZ](../user/sdk/gfx/src/backends/v9958/gfx_upload_lz.asm) | Stream and borrowed mappings |
| [KIMG encoder](../tools/kimg.py), [LZ tool](../tools/kimglz.py) | Host asset encoding |

## Further reading

[SDK](sdk.md) · [Devices](devices.md) · [XMEM](memory.md) · [KRES](kres-sdk.md) · [TUI](tui-sdk.md) · [SN-Track display](sntrack-ui.md)
