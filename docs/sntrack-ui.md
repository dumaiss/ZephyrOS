# SN-Track viewer architecture

## Opening a song

`sntview` is a read-only ZTR document viewer with playback/following. It borrows playback tables, decodes the visible pattern rows and prepares the next screen while the current page is displayed. `sntracker` is a separate text playback front end.

## Viewer services

The viewer combines [libgfx](gfx-sdk.md) exclusive VIDEO, [libsnd](snd-sdk.md) SOUND/ZTR, the TIMER event path and a raw-handle reader. [ZTR](ZTR-Format.md) owns file bytes; the viewer borrows already loaded libsnd orders/compact directory instead of duplicating the whole resident song.

## Display and playback components

[sntview](../UserSoftware/SNTracker/sntview.c) owns file/card/timer/playback/navigation state. [ztrdoc](../UserSoftware/SNTracker/ztrdoc.c) owns display metadata and row decoding. [view](../UserSoftware/SNTracker/view.c) owns graphics/palette/text/pages. [Resident tick](../UserSoftware/SNTracker/sntview_tick.c) owns timer-event playback stepping.

## Keys and invocation

Invocation is `sntview FILE.ZTR [ORDER]`, with an optional initial order. P starts playback or toggles pause/resume; Space advances pages only while stopped (not paused); Q/Esc exits. These keys are taken from current consumer dispatch, not a proposed editing model.

The raw FILE handle reader shares a cursor with foreground libsnd/document reads; use is serialized. The document API borrows reader and libsnd table pointers. Public application-local declarations are in [ztrdoc.h](../UserSoftware/SNTracker/ztrdoc.h) and [view.h](../UserSoftware/SNTracker/view.h).

## Screen and order storage

The display is 512×212, 16-colour graphics with 4×6 text and sixteen logical channel columns grouped by four PSGs. Top panels show orders, instruments and song metadata; the pattern grid shows sixteen rows plus status/cursor highlighting. Tone and noise cells have different widths/interpretations. Empty character slots use CP850 middle dot.

The view owns per-page drawn/pending/order/top/transport tracking for two VRAM pages. Spare lines hold row templates. One 1024-byte foreground order buffer contains sixteen-channel cursor bounds plus selected raw streams; document objects retain metadata/instrument summaries and borrowed libsnd orders/six-byte directory.

### Vertical regions

| Region | Y | Height |
|---|---|---:|
| Title bar | 0-8 | 9 |
| Panels | 9-97 | 89 |
| Channel headers | 98-108 | 11 |
| Pattern rows | 109-204 | 96 (16 × 6) |
| Status line | 205-211 | 7 |

### Panels

| Panel | X | Width |
|---|---|---:|
| Orders | 0-215 | 216 |
| Instruments | 216-345 | 130 |
| Song | 346-511 | 166 |

### Palette

Entries 8-15 are the XOR twins of 0-7. Levels are R G B, 0-7.

| Entry | RGB | Use | Twin | RGB |
|---|---|---|---|---|
| 0 | 0 0 1 | pattern ground | 8 | 2 1 4 |
| 1 | 1 1 2 | panels, beat rows | 9 | 3 2 5 |
| 2 | 2 2 3 | rules, empty cells | 10 | 4 3 6 |
| 3 | 4 4 5 | labels, muted | 11 | 5 5 6 |
| 4 | 6 6 6 | note, text | 12 | 7 7 7 |
| 5 | 5 5 7 | accent, instrument | 13 | 6 6 7 |
| 6 | 3 5 5 | volume, play | 14 | 5 7 6 |
| 7 | 6 5 3 | effect, mute | 15 | 7 6 4 |

## Loading, following and refreshing

Open raw file → reader → SOUND session → ZTR load → borrowed tables → document stream/type checks → order load → exclusive graphics mode. Initial page draws with display off, then enables it. A page refresh is split into seven panel pieces, one piece per visible row and final rules/status/cursor work.

Foreground code prepares the next hidden page incrementally between playback cursor deadlines and flips on completion. Transport changes update each page independently. Timer events drive resident playback; foreground services source refills and follows order/row status. Stopped navigation can wrap through pages without changing the song file.

Cleanup disables ticking, stops/releases timer, stops/closes song/session, closes graphics and raw file in that order. Counter diagnostics are printed after cleanup. Many secondary close/status calls are explicitly ignored.

## Borrowed playback state

The raw handle, reader context, loaded libsnd tables and document stay live until playback/document use ends. Source reads/refills/row decode remain foreground; event/tick closure stays permanent. Do not close/reopen the song while borrowed table pointers remain in use. Display page tracking is valid only for this exclusive graphics session.

## Load and drawing errors

Invalid file/order, oversized order stream or an instrument used for both tone/noise can refuse opening. The document checks all streams for display event/type validity but assumes the already admitted libsnd layout/capacities/CRC; it is not an independent full ZTRCheck pass.

Drawing helpers ignore some intermediate primitive returns. Partial page/VRAM output can survive a later failure; cleanup is best effort and counters can report lateness/underrun without repairing it. The message about a 1024-byte order refers to the whole buffer, including its 64-byte cursor table.

## Refresh budgets

Viewport is sixteen rows; order scratch is 1024 bytes; per-page preparation takes a bounded number of pieces, but actual deadlines depend on disk/refill/drawing cost and tick rate. Mean/max diagnostics and late-row/page counts are observations, not physical-board frame-rate guarantees.

## Implementation locator

[Main/follow state](../UserSoftware/SNTracker/sntview.c) · [Tick](../UserSoftware/SNTracker/sntview_tick.c) · [Document](../UserSoftware/SNTracker/ztrdoc.c) · [View rendering](../UserSoftware/SNTracker/view.c) · [Text front end](../UserSoftware/SNTracker/sntracker.c) · [Build placement](../UserSoftware/SNTracker/Makefile)

## Further reading

[ZTR format](ZTR-Format.md) · [CSM notation](csm-language.md) · [Audio](snd-sdk.md) · [Graphics](gfx-sdk.md) · [Files/readers](filesystem.md)
