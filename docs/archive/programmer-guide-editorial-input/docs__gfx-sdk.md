# Graphics and image architecture

## 1. Purpose and scope

libgfx owns process-local drawing policy for an exclusively held V9958 VIDEO device. [gfx.h](../user/sdk/include/kos/gfx.h) is the API contract; [kvideo.h](../abi/kos/kvideo.h) owns provider/direct-info records. This explains capabilities, VRAM ownership, submission/completion and upload lifetime.

## 2. Architectural context

The SDK negotiates VIDEO type/backend/version through IPC, then draws through reported direct ports. The driver retains device ownership/reset/console restoration policy. There is no per-pixel or per-glyph IPC. CPU buffers/XMEM views and VRAM are different address spaces with different lifetime rules.

## 3. Components and responsibilities

Lifecycle/mode code owns the exclusive handle and dimensions; V9958 assembly owns port sequences and commands; font/atlas code owns text preparation; pointer code owns sprite tables; upload code owns the CPU VRAM-address stream. Host tools encode KIMG/KIMGLZ/font assets. Applications coordinate VRAM regions and presentation.

## 4. Interfaces and contracts

Supported modes are 512×212 with 16 palette colours, 256×212 with 256 colours, host-encoded YJK, and YJK+YAE. Exact mode enum/capabilities and drawing restrictions are in [gfx.h](../user/sdk/include/kos/gfx.h).

Primitive operations include fill/copy/line/shapes, logical operations, text, palette, pages and pointer support. `gfx_begin/end/flush` manage queued commands; submitting a command and waiting for engine completion are distinct. `gfx_wait` does not submit pending records; callers flush queued work before relying on its completion. Page selection, vblank wait and display enable are separate operations.

[KIMG](../user/sdk/include/kos/kimg.h) is a 16-byte header (`KIMG`, version/mode/flags/palette count, width/height, 32-bit payload size), RGB palette triples, then packed pixels. The header owns exact offsets; [the encoder](../tools/kimg.py) owns host conversion. KIMGLZ carries trusted compressed input for the upload decoder, not a bounds-checking general decompressor.

## 5. Data and memory model

The singleton graphics state retains mode metadata across close/reopen. A successful `gfx_open` therefore does not certify mode initialization for that session: set a mode after every open. The RAM font is process-owned; text fonts include 6×8 and 4×6 variants. An atlas uses spare VRAM scanlines, shared colour slots and per-glyph cell tables.

Two visible pages use 256-line spacing within VRAM where the mode supports them. Atlas bands, pointer tables and application images must not overlap. The pointer's deferred table/address updates cannot interfere with an active upload stream. YJK is host-encoded; operations that assume indexed pixels have mode restrictions rather than arbitrary RGB conversion.

## 6. Operation and lifecycle

Open binds `/dev/video` exclusively, validates type/direct-info/backend and installs ports/font state before publishing drawing ownership. Mode selection waits/configures the VDP, resets relevant drawing state and leaves presentation/display policy to the caller. Close waits already submitted work when mode metadata says it exists, attempts release, discards queued records and clears local ownership; release failure is ignored.

Batching retains command records until submission. Assembly serializes VDP register/address sequences with the documented IFF behavior and waits where command/address ownership requires it. Text can use opaque glyph expansion or a transparent atlas, with YJK+YAE mask/colour-slot requirements.

Upload begin checks geometry/pixel packing, attempts a flush (ignoring its result) and publishes one active stream. Writes consume complete admitted chunks, split rows/address programming and preserve bytes already output. End clears active before checking completeness; incomplete end is cancellation with an error, not rollback.

An XMEM upload borrows an object/zone plus caller-owned reusable prepared view. It prepares without mapping, opens around each clipped upload, attempts close and reuses the closed descriptor. Caller closes/retires it before freeing the object. LZ decode requires separate adequate source/output storage and valid terminated match history before upload admission.

## 7. Invariants and constraints

Live exclusive ownership, explicit mode setup, resident code/data/stack and serialized singleton use are required. Keep VRAM upload address ownership exclusive until end; ordinary drawing/CPU VRAM operations cannot independently steal it. Direct OUT sequences are not protected from arbitrary competing native code.

Caller arithmetic must keep packed row-bytes × height representable: the assembly remaining count is modulo 65536, even for geometrically valid rectangles. Signed count results at least 32768 can look negative without being errno. Atlas `first+count` and `y+lines` checks narrow to 16 bits; callers prevent wrap before table/band admission.

## 8. Errors, cleanup and recovery

A failed draw/upload can follow earlier VRAM output. Oversized upload chunks are refused whole, but prior writes remain. Null data is accepted only for zero length, and even zero length can still program/wait on the full-width path. End cannot retract pixels.

Ignored `vclose/vfree` results can retain a prepared id; failed retirement followed by descriptor reuse can produce an out-of-range view calculation. Callers own exclusive closed-view state and error handling. Trusted LZ input has no general source/output/offset/history validation. Atlas wrap can bypass range checks and overrun its fixed cell tables. These are source limitations, not guarantees of defensive admission.

## 9. Performance and resource constraints

Command batching amortizes setup; direct port access avoids repeated IPC. Text atlases consume spare scanlines and need explicit allocation against pointer/image use. Queue/table capacities, mode-specific pitch and upload count width are source constraints. No unmeasured frame-rate, command-latency or stack bound is promised.

## 10. Implementation map

| Source | Responsibility |
|---|---|
| [Lifecycle](../user/sdk/gfx/src/gfx.c), [mode](../user/sdk/gfx/src/gfx_mode.c) | Session and presentation state |
| [Backend](../user/sdk/gfx/src/backends/v9958/v9958_gfx.c), [commands](../user/sdk/gfx/src/backends/v9958/gfx_cmd.asm) | VDP capability/queue and command execution |
| [Atlas](../user/sdk/gfx/src/gfx_atlas.c), [text](../user/sdk/gfx/src/backends/v9958/gfx_text.asm) | Glyph geometry and rendering |
| [Pointer](../user/sdk/gfx/src/gfx_pointer.c) | Sprite/table ownership |
| [Upload](../user/sdk/gfx/src/backends/v9958/gfx_upload.asm), [XMEM upload](../user/sdk/gfx/src/gfx_upload_xmem.c), [LZ](../user/sdk/gfx/src/backends/v9958/gfx_upload_lz.asm) | Stream and borrowed mappings |
| [KIMG encoder](../tools/kimg.py), [LZ tool](../tools/kimglz.py) | Host asset encoding |

## 11. Validation and acceptance evidence

[Graphics/resource source review](validation/2026-12-04-docs-graphics-resources.md) and [architecture review](validation/2026-12-04-docs-architecture.md) check mode lifetime, partial errors and arithmetic limits. Image-quality snapshots are immutable evidence, not current tool instructions. No fresh speed or hardware result is claimed; board validation remains PENDING.

## 12. Related documentation

[SDK](sdk.md) · [Devices](devices.md) · [XMEM](memory.md) · [KRES](kres-sdk-design.md) · [TUI](tui.md) · [SN-Track display](sntrack-ui.md)
