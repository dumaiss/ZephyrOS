# Text UI architecture

## 1. Purpose and scope

libtui owns a logical text surface and output batching above the SDK console/key interfaces. libtui_widgets adds lightweight caller-owned widgets. [tui.h](../user/sdk/include/tui.h) and [tui_widgets.h](../user/sdk/include/tui_widgets.h) own exact API contracts; this is the single TUI architecture explanation.

## 2. Architectural context

IOC/HID produces keyboard reports/VT100 input; console transports bytes or semantic RENDER requests. TUI maintains cells and UI state, selects RENDER or ANSI output and delegates key parsing to the SDK. Applications own UI policy and avoid mixing independent terminal/model writers.

## 3. Components and responsibilities

Lifecycle initializes console/model state. Screen/region/window/style code owns logical geometry and cells. Flush owns dirty/invert maps and physical tracking. Key/mouse members translate input; widgets draw controls and borrow labels/value buffers. The library uses static singleton storage without heap allocation.

## 4. Interfaces and contracts

Calls query actual geometry, install windows, write/interpret text, draw/fill/frame, save/restore cells, control cursor/style, transact/flush and poll/block for input. Return counts describe consumed/formatted input as declared, even if clipping prevents cell changes. [Console RENDER ABI](../abi/kos/console_render.h) owns the wire format; [key API](../user/sdk/include/kos/key.h) owns VT100 parsing.

Ordinary text interprets BS/TAB/LF/CR without implicit wrapping/scrolling. Literal-row assembly stores glyphs including controls and masks attributes to the low nibble; caller must supply supported binary 0/1 attributes. Windows use absolute screen rectangles; drawing/save rectangles are relative to the current window.

## 5. Data and memory model

The model has byte glyphs, two packed attribute nibbles per byte, dirty/invert bitmaps and row-pending hints. Even capacity stride indexes rows independently of the smaller actual grid. Init clamps console geometry to the linked archive capacity; SDK builds supply 85×26 or 128×35 grids.

There are four saved window rectangles and a transaction depth capped at eight. Push/pop saves rectangles only and homes the cursor; it does not snapshot style/cursor history. Saved-cell records contain glyph/attribute only, with no geometry. Caller retains nonaliasing storage and the matching clipped rectangle/window for restore.

Semantic styles resolve to normal/reverse attributes. Setting raw attr does not update semantic style. Physical cursor/attr/visibility tracking is separate from logical state and commits according to the selected transport.

## 6. Operation and lifecycle

Init queries geometry, resets model before output and publishes initialized only after the final setup flush succeeds. Shutdown attempts mouse disable, pending output and terminal restoration, then clears initialized/depth regardless of transport errors.

Drawing marks pending cells; automatic flush occurs outside a transaction. Begin silently saturates at eight unmatched calls. End decrements before outer flush, so a failed flush does not restore depth. Explicit flush is allowed inside a transaction.

ANSI emits each dirty run with an explicit cursor sequence, conditional SGR and bytes, parks even a hidden cursor and syncs visibility. Only the final successful `console_flush` commits maps/global physical tracking; earlier physical effects persist on error. RENDER requires an exact acknowledged request length and commits that request's cells/tracking immediately; later requests can fail after earlier commits. ENOTSUP permanently selects ANSI, marking all cells for repaint if RENDER had worked.

Semantic one-row scroll flushes first, requires exact acknowledgment, then updates the clean model and blanks the exposed row. Keyboard polling prioritizes ready keys over mouse. Blocking getkey samples mouse initially and every third idle wake, not at a guaranteed frequency. Mouse uses fixed 6×8 conversion and cached console capability flags.

Widgets draw from borrowed arrays/NUL strings and mutate caller values only as their contracts specify. Input_run edits in place; ESC/error retains edits. Listbox renders/normalizes selection/top but does not contain an arrow/page navigation loop. Modal code uses one 60×16 static saved-cell buffer, refuses reentrancy and attempts restoration on every post-save exit.

## 7. Invariants and constraints

Foreground singleton state and scratch are nonreentrant; event handlers must not mutate them. Literal-row assembly uses alternate BC/DE/HL, requiring interrupt entry to preserve those registers, and consumes four stacked argument bytes. Its private struct offsets match [tui_internal.h](../user/sdk/tui/src/tui_internal.h).

Keep unmatched begins within eight. Keep endpoints/request offsets/stride and cell capacity representable despite public byte coordinates. Save/restore buffers must not alias model/scratch; region clip output must not alias input because output is zeroed first. Caller-owned strings must terminate within representable scans.

## 8. Errors, cleanup and recovery

Init/flush failure can leave model/terminal bytes changed. RENDER failure preserves earlier acknowledged commits; ANSI retry retains pending maps but cannot retract emitted bytes, and underlying console buffering can discard unsent data/ignore short counts. A return value does not certify a screen rollback.

Byte endpoint arithmetic can wrap (including scroll top+height), literal nonbinary attrs can violate model assumptions, and widget NUL scans are unbounded with uint16 wrap unless callers prevent it. Mouse pointer move/hide/unbind statuses are ignored. Poll can update position without a new event while retaining prior event kind/payload; cached get does not consume it. Persistent swallowed input errors can keep a blocking wait alive.

Modal restore/final flush is best effort; the returned choice does not prove visible restoration, and no cursor/style snapshot is retained. These are actual implementation limits rather than stronger transactional semantics.

## 9. Performance and resource constraints

Capacity arrays, per-row scratch and RENDER request byte offsets bound linked grids. Dirty spans and semantic requests reduce output relative to full repaint but no fixed latency, 52 Hz mouse service or lossless transport guarantee follows. Four-window/eight-transaction bounds are state capacities, not recursion guarantees.

## 10. Implementation map

[Lifecycle](../user/sdk/tui/src/tui_lifecycle.c) · [Private model](../user/sdk/tui/src/tui_internal.h) · [Screen](../user/sdk/tui/src/tui_screen.c) · [Regions](../user/sdk/tui/src/tui_region.c) · [Windows](../user/sdk/tui/src/tui_window.c) · [Flush](../user/sdk/tui/src/tui_flush.c) · [Literal text](../user/sdk/tui/src/tui_text.asm) · [Scroll](../user/sdk/tui/src/tui_scroll.asm) · [Keys](../user/sdk/tui/src/tui_key.c) · [Mouse](../user/sdk/tui/src/tui_mouse.c) · [Widgets](../user/sdk/widgets/src/widget_common.c) · [Modal](../user/sdk/widgets/src/widget_modal.c)

## 11. Validation and acceptance evidence

[Audio/TUI source review](validation/2026-12-04-docs-audio-tui.md) and [architecture review](validation/2026-12-04-docs-architecture.md) distinguish logical commits from physical effects and inspect capacities/cleanup. No new UI acceptance run or physical-board result is implied; hardware remains PENDING.

## 12. Related documentation

[SDK](sdk.md) · [Devices/console](devices.md) · [ABI](abi.md) · [Graphics](gfx-sdk.md)
