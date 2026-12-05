# Text UI architecture

## Using a text surface

libtui owns a logical text surface and output batching above the SDK console/key interfaces. libtui_widgets adds lightweight caller-owned widgets. [tui.h](../user/sdk/include/tui.h) and [tui_widgets.h](../user/sdk/include/tui_widgets.h) own exact API contracts; this is the single TUI architecture explanation.

A text user interface is more than a stream of characters. A file manager needs to know which cells belong to its file list, which row is selected and what was beneath a temporary dialog. A program that only writes escape sequences to a terminal must reconstruct those details itself. libtui supplies the missing application-side model: a surface of logical character cells and their attributes, with a small set of operations that modify that surface.

The distinction between a logical text UI and the hardware display matters on the Zephyr-80. The local V9958 console is rendered into a bitmap, while another system configuration can provide an ANSI serial console. Both can present character cells, but they do not have the same efficient drawing operations. A TUI application can express changes to its logical surface without implementing a separate renderer for each console.

This is not a graphical desktop manager. It has rectangular text windows, cell coordinates and procedural controls rather than an arbitrary pixel canvas, overlapping window compositor or graphical application scheduler. A true graphical interface should instead build its presentation on [libgfx](gfx-sdk.md). The two libraries are complementary ways to use the hardware.

## Console rendering

IOC/HID produces keyboard reports/VT100 input; console transports bytes or semantic RENDER requests. TUI maintains cells and UI state, selects RENDER or ANSI output and delegates key parsing to the SDK. Applications own UI policy and avoid mixing independent terminal/model writers.

### Logical state and physical state

There are three layers involved in displaying a TUI screen:

```text
 application
   list contents, selected item, dialog values, event loop
                    |
                  widgets
   procedural drawing and bounded interaction helpers
                    |
                  libtui
   cell map, attributes, dirty spans, windows, cursor state
                    |
             console transport
             /              \
   semantic RENDER        ANSI byte stream
       V9958                 serial terminal
```

The application decides which object is selected or what an input field means. The widget library translates such values into changes to cells. The core remembers those cells, detects which parts need output and selects the appropriate console path. The console and device drivers determine how the output actually reaches a display. None of these layers needs to store the application's directory entries or document content inside the nucleus.

For a V9958 console, the semantic RENDER interface can express an operation at the same level as the cell model. A change in selected row can become an inversion of existing cells rather than transmitting every glyph again. A full-width line scroll can use the video driver's circular scroll machinery. ANSI output expresses the same desired surface through positioned runs of characters and supported terminal controls. The two routes are selected using reported capabilities, not by assuming a particular driver from the machine name.

The logical cell map is authoritative for the application's intended screen. A physical terminal can have already displayed some bytes of a request even if the request ultimately fails. Keeping separate dirty state and physical tracking allows the library to retain work that needs repainting without pretending that terminal output can be rolled back.

## Core and widget layers

Lifecycle initializes console/model state. Screen/region/window/style code owns logical geometry and cells. Flush owns dirty/invert maps and physical tracking. Key/mouse members translate input; widgets draw controls and borrow labels/value buffers. The library uses static singleton storage without heap allocation.

### Core and widget responsibilities

A window, a frame or a literal string are operations on a text surface. The core does not need to know whether the rectangle being drawn is a file selection dialog, a menu or a status display. The widgets library composes those operations into reusable controls. A render-only widget accepts application-owned values and draws the corresponding cells; a bounded interaction helper such as a menu or input loop additionally consumes keys and returns a result.

This is a deliberately small programming model. There is no need to allocate a permanent object tree for every button, label or field. A file manager can retain its own selection and list state, draw them through the widgets, process a key, update its state and redraw only the affected regions. Applications that do not need widgets can link and use the core independently.

## Drawing and input interfaces

Calls query actual geometry, install windows, write/interpret text, draw/fill/frame, save/restore cells, control cursor/style, transact/flush and poll/block for input. Return counts describe consumed/formatted input as declared, even if clipping prevents cell changes. [Console RENDER ABI](../abi/kos/console_render.h) owns the wire format; [key API](../user/sdk/include/kos/key.h) owns VT100 parsing.

Ordinary text interprets BS/TAB/LF/CR without implicit wrapping/scrolling. Literal-row assembly stores glyphs including controls and masks attributes to the low nibble; caller must supply supported binary 0/1 attributes. Windows use absolute screen rectangles; drawing/save rectangles are relative to the current window.

### Coordinates, clipping and cell representation

A drawing operation uses cell coordinates, not pixels. A window establishes an origin and a clipping rectangle in the logical screen. Positions passed to a widget are relative to that origin. Moving the window changes the placement of its children without requiring each widget to know the screen's absolute coordinates.

```text
 screen origin (0,0)
 +----------------------------------+
 |                                  |
 |   window origin (x,y)            |
 |   +--------------------------+   |
 |   | (0,0) local              |   |
 |   |    label                 |   |
 |   |    [ OK ]    [Cancel]    |   |
 |   +--------------------------+   |
 |                                  |
 +----------------------------------+
```

A cell contains a glyph byte and an attribute. CP850 includes box-drawing glyphs, so a frame can be represented in exactly the same cell map as ordinary text. The display backend determines how those glyphs are rendered. Semantic styles describe the role of a cell, such as normal text or selection; on the current console they resolve to the supported attributes rather than a general-purpose colour palette. Literal cell output is appropriate for glyphs whose byte values would otherwise be interpreted as controls.

Clipping prevents an operation relative to a window from modifying another part of the surface, within the documented representable coordinate range. It does not imply that the library's returned string count equals the number of cells actually changed. That count may describe the consumed text even when part of it was clipped. Keep the application's layout geometry within the linked surface capacity and actual console grid.

## Surface and window storage

The model has byte glyphs, two packed attribute nibbles per byte, dirty/invert bitmaps and row-pending hints. Even capacity stride indexes rows independently of the smaller actual grid. Init clamps console geometry to the linked archive capacity; SDK builds supply 85×26 or 128×35 grids.

There are four saved window rectangles and a transaction depth capped at eight. Push/pop saves rectangles only and homes the cursor; it does not snapshot style/cursor history. Saved-cell records contain glyph/attribute only, with no geometry. Caller retains nonaliasing storage and the matching clipped rectangle/window for restore.

Semantic styles resolve to normal/reverse attributes. Setting raw attr does not update semantic style. Physical cursor/attr/visibility tracking is separate from logical state and commits according to the selected transport.

### Memory cost is determined by the surface, not the number of widgets

The library keeps a complete logical model so it can repaint, invert or restore cells without asking a remote terminal what it previously displayed. Glyphs take one byte per cell; packed attribute nibbles take approximately half a byte each. Dirty and inversion tracking add bitmaps and row-level hints. The linked capacity determines the size of these arrays, even when the actual console reports a smaller screen.

For example, an 85×26 grid has 2,210 logical cells. The glyph array alone accounts for 2,210 bytes and the packed attribute array for 1,105 bytes, before stride padding, dirty tracking and other state. This arithmetic illustrates why an application should choose a suitable linked surface rather than assume a larger capacity has no cost. It is not a complete linked library budget.

A saved rectangle is a separate resource. It records the glyph and attribute of each covered cell, not the meaning of the widgets or the window's cursor/style history. The caller owns the matching geometry and save buffer. Push/pop changes the active clipping rectangle but does not automatically save the cells underneath a dialog. Those operations are separate so a simple subregion can be drawn without always allocating a saved screen image.

## From initialization to shutdown

Init queries geometry, resets model before output and publishes initialized only after the final setup flush succeeds. Shutdown attempts mouse disable, pending output and terminal restoration, then clears initialized/depth regardless of transport errors.

Drawing marks pending cells; automatic flush occurs outside a transaction. Begin silently saturates at eight unmatched calls. End decrements before outer flush, so a failed flush does not restore depth. Explicit flush is allowed inside a transaction.

ANSI emits each dirty run with an explicit cursor sequence, conditional SGR and bytes, parks even a hidden cursor and syncs visibility. Only the final successful `console_flush` commits maps/global physical tracking; earlier physical effects persist on error. RENDER requires an exact acknowledged request length and commits that request's cells/tracking immediately; later requests can fail after earlier commits. ENOTSUP permanently selects ANSI, marking all cells for repaint if RENDER had worked.

Semantic one-row scroll flushes first, requires exact acknowledgment, then updates the clean model and blanks the exposed row. Keyboard polling prioritizes ready keys over mouse. Blocking getkey samples mouse initially and every third idle wake, not at a guaranteed frequency. Mouse uses fixed 6×8 conversion and cached console capability flags.

Widgets draw from borrowed arrays/NUL strings and mutate caller values only as their contracts specify. Input_run edits in place; ESC/error retains edits. Listbox renders/normalizes selection/top but does not contain an arrow/page navigation loop. Modal code uses one 60×16 static saved-cell buffer, refuses reentrancy and attempts restoration on every post-save exit.

### Rendering transactions and dirty cells

Changing one cell and immediately emitting its full positioning sequence would be an expensive way to update a screen. The core marks cells or runs as pending, groups related changes inside an explicit transaction and flushes them in a suitable order. A transaction is a batching boundary, not an atomic display transaction.

```text
 begin
   change title cells
   draw file rows
   invert selected row
 end
   gather pending changes
   send semantic render requests or positioned ANSI runs
   update tracking according to acknowledgements
```

Nested transactions allow a widget to batch internal operations without forcing the entire application to repaint at each step, within the depth limit. An explicit flush can still submit work before an outer transaction ends. The ANSI path commits its global tracking after a successful final flush; the semantic path can commit acknowledged requests one at a time. A failure after one successful request cannot undo that earlier output. The application can deliberately retry pending cells or rebuild the desired surface if the terminal's physical state is uncertain.

A scroll also needs consistency between logical state and physical output. If the console successfully performs a semantic one-row scroll, the model must shift the same logical rows and mark the exposed row appropriately. Updating only the display would make subsequent dirty tracking and save/restore operate on stale cells.

### Input and the application event loop

Keyboard input arrives as text bytes or terminal-style sequences. The SDK's key decoder translates these into the application's key vocabulary. The TUI does not need to change IOC firmware to implement arrow keys. Escape is an example of why input decoding is a stateful operation: the same initial byte can be a standalone Escape or the beginning of a longer sequence.

Mouse input comes from a separate relative-report service. TUI tracks position in the coordinate system of its text cells and turns suitable changes into UI input. A physical movement and a keyboard event are not guaranteed to arrive at the same rate; polling and blocking helpers have their documented priorities and sampling behavior.

The application retains the higher-level state. For example, the listbox knows how to draw a selection and normalize visible top/selection values, but the caller's event loop decides whether an arrow changes the selected file, whether Enter opens it or whether a mouse press triggers a different operation. A modal helper implements a particular bounded interaction; it is not a general message dispatch or window manager. This keeps the application responsive to other foreground work, such as servicing a music stream, when it chooses its own polling loop.

### Drawing and restoring a dialog

Query the screen once after successful `tui_init`. Push a window for the dialog so its child controls use local coordinates and clip at the same edge. Save the covered cells before drawing. Begin a transaction, draw the frame and widgets, then end it to flush the outermost transaction. On a failed outer flush the depth has already decreased. Inspect the error and deliberately flush/redraw the pending cells. Pop the window and restore the saved region before releasing its storage.

A selection change can use an INVERT record rather than retransmitting two labels. On the serial route, runs of dirty cells are positioned with ANSI sequences. Its emitted prefix may already be visible on error. Keep application selection and input state in caller-owned storage through retries.

### Calling the widget library

Include `tui_widgets.h` and link `LIBS=tui_widgets:tui`.  All widget
coordinates are relative to the active window.

```c
tui_statusbar("status");                 /* bottom row of the window */
tui_menubar(items, count, &selected);    /* top row; selected is an item ID */
tui_label(x, y, "label");
tui_button(x, y, "OK", TUI_ID_OK, focused);
tui_input(x, y, width, buffer, buffer_size);
tui_checkbox(x, y, "Enabled", &checked);
tui_listbox(&rect, &list);
tui_id_t id = tui_menu_run(items, count);
int committed = tui_input_run(x, y, width, buffer, buffer_size);
tui_id_t answer = tui_message_box(title, message, buttons);
tui_id_t answer = tui_confirm(title, message);
```

Render-only calls leave input policy to the application and redraw only the
cells they own.  `tui_menu_run()` starts on the first item and returns its ID,
or `TUI_ID_NONE` on ESC.  `tui_input_run()` accepts printable bytes, arrows,
HOME/END, BS/DELETE and returns 1 on ENTER, 0 on ESC, or a negative error.

### A modal overlay is saved surface state

A dialog typically occupies a rectangle over existing text. Before drawing it, the library or application saves the cells under that rectangle. Drawing occurs in a window whose local coordinates and clipping correspond to the dialog. When the interaction finishes, restoring the saved cells reconstructs the earlier logical surface; flushing makes the physical screen agree where output succeeds.

```text
 main surface --> save covered cells --> dialog drawn
                                        |
                                   input / result
                                        |
 main surface <-- restore cells <-------+
```

The saved data does not contain the application's file list or the dialog's backing value. It is only a representation of what was visible. If a background application operation changes the meaning of that region while the dialog is active, the caller must reconcile its application state and redraw rather than assume that a saved image is a complete snapshot. Modal helpers also have a bounded shared save buffer and do not support arbitrary reentrancy.

## Ownership and clipping

Foreground singleton state and scratch are nonreentrant; event handlers must not mutate them. Literal-row assembly uses alternate BC/DE/HL, requiring interrupt entry to preserve those registers, and consumes four stacked argument bytes. Its private struct offsets match [tui_internal.h](../user/sdk/tui/src/tui_internal.h).

Keep unmatched begins within eight. Keep endpoints/request offsets/stride and cell capacity representable despite public byte coordinates. Save/restore buffers must not alias model/scratch; region clip output must not alias input because output is zeroed first. Caller-owned strings must terminate within representable scans.

## Partial rendering and cleanup

Init/flush failure can leave model/terminal bytes changed. RENDER failure preserves earlier acknowledged commits; ANSI retry retains pending maps but cannot retract emitted bytes, and underlying console buffering can discard unsent data/ignore short counts. A return value does not certify a screen rollback.

Byte endpoint arithmetic can wrap (including scroll top+height), literal nonbinary attrs can violate model assumptions, and widget NUL scans are unbounded with uint16 wrap unless callers prevent it. Mouse pointer move/hide/unbind statuses are ignored. Poll can update position without a new event while retaining prior event kind/payload; cached get does not consume it. Persistent swallowed input errors can keep a blocking wait alive.

Modal restore/final flush is best effort; the returned choice does not prove visible restoration, and no cursor/style snapshot is retained. These are actual implementation limits rather than stronger transactional semantics.

## Memory and output costs

Capacity arrays, per-row scratch and RENDER request byte offsets bound linked grids. Dirty spans and semantic requests reduce output relative to full repaint but no fixed latency, 52 Hz mouse service or lossless transport guarantee follows. Four-window/eight-transaction bounds are state capacities, not recursion guarantees.

## Implementation locator

[Lifecycle](../user/sdk/tui/src/tui_lifecycle.c) · [Private model](../user/sdk/tui/src/tui_internal.h) · [Screen](../user/sdk/tui/src/tui_screen.c) · [Regions](../user/sdk/tui/src/tui_region.c) · [Windows](../user/sdk/tui/src/tui_window.c) · [Flush](../user/sdk/tui/src/tui_flush.c) · [Literal text](../user/sdk/tui/src/tui_text.asm) · [Scroll](../user/sdk/tui/src/tui_scroll.asm) · [Keys](../user/sdk/tui/src/tui_key.c) · [Mouse](../user/sdk/tui/src/tui_mouse.c) · [Widgets](../user/sdk/widgets/src/widget_common.c) · [Modal](../user/sdk/widgets/src/widget_modal.c)

## Further reading

[SDK](sdk.md) · [Devices/console](devices.md) · [ABI](abi.md) · [Graphics](gfx-sdk.md)
