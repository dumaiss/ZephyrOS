#!/usr/bin/env python3
"""One replay helper for the Z80 image replays.

Image replays boot the Mk2 physical image from reset, run to a marker,
read linked state through physical mappings and capture the transcript.
This module owns that scaffolding; each replay supplies its peers,
step limits and assertions.

`Replay` is the base machine.  `ConsoleReplay` adds the V9958 visible
lane: the positioned glyph model the monitor sessions are asserted
against.
"""

import json
import os
import re
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
if HERE not in sys.path:
    sys.path.insert(0, HERE)
if os.path.join(ROOT, "tools") not in sys.path:
    sys.path.insert(0, os.path.join(ROOT, "tools"))

import exepack  # noqa: E402
import fontpack  # noqa: E402
import pack_image  # noqa: E402
import romfspack  # noqa: E402
from z80sim import (Ctc, IocCommandPeer, V9958Peer,  # noqa: E402
                    SoundPeer, StopSet, Z80,
                    read_symbols)

RET = 0x1234
COMMON_BASE = 0xE000    # the permanently mapped common region
CRT0_STEP_LIMIT = 2000000
STEP_LIMIT = 60000000
MARKER_SETTLE_STEPS = 64  # steps of quiet after a matched marker

# The monitor's visible lane, shared by every console replay.  The shell
# is the boot program of every production system, so its prompt is what a
# reboot lands on: the displayed CWD (the card's root reads as `/`) then
# `> `.
BANNER = "KonaOS 0.0"
PROMPT = "Z80>"
MONITOR_EXIT = "monitor: exit"
SHELL_PROMPT = "/> "


# --- the V9958 text screen, read back from VRAM ----------------------------
#
# The renderer writes each glyph straight into VRAM (drivers/v9958/
# v9958_io.asm:_v9958_out_flush): a cell is 3 bytes on each of 8 scanlines,
# 256 bytes apart, the six pixels of a font row through the console's pair
# table (two pixels per byte, the left one in the high nibble; normal 44/4F/
# F4/FF, reverse swapped).  A cell's 24 bytes therefore name its character
# and attribute; this table maps them back.
V9958_COLS = 85
V9958_ROWS = 26
V9958_DISPLAY_OFFSET = 4
_V9958_PAIRS = ((0x44, 0x4F, 0xF4, 0xFF), (0xFF, 0xF4, 0x4F, 0x44))
_V9958_CELLS = None


def v9958_cell_table():
    """{24-byte cell pattern: (character, attribute)} from the pinned
    font.  Printable ASCII is entered first in both attributes, so it wins
    over a later code with the same pixels (a reverse space and a normal
    full block, DBh, are the same 24 bytes)."""
    global _V9958_CELLS
    if _V9958_CELLS is None:
        font = fontpack.parse_font(os.path.join(
            ROOT, "drivers", "v9958", "assets", "font_cp850_6x8.inc"))
        table = {}
        order = list(range(0x20, 0x7F)) + [code for code in range(256)
                                            if not 0x20 <= code < 0x7F]
        for code in order:
            for attr, pairs in enumerate(_V9958_PAIRS):
                cell = bytearray()
                for row in range(8):
                    bits = font[code * 8 + row]
                    for shift in (6, 4, 2):
                        cell.append(pairs[(bits >> shift) & 3])
                table.setdefault(bytes(cell), (chr(code), attr))
        _V9958_CELLS = table
    return _V9958_CELLS


def v9958_cell_bytes(vram, top, col):
    """The 24 bytes of the cell whose first scanline is VRAM line
    `top` (page zero) at column `col`."""
    return bytes(vram[((top + line) & 0xFF) * 256 + col * 3 + offset]
                 for line in range(8) for offset in range(3))


def v9958_screen(vram, r23):
    """The visible 85x26 screen as rows of (character, attribute) from a
    VRAM image and its R#23 origin (the peer's `vram` and `regs[23]`, or
    a command's snapshot); a cell that is no glyph of the font reads as
    ('?', 0)."""
    table = v9958_cell_table()
    origin = (r23 + V9958_DISPLAY_OFFSET) & 0xFF
    screen = []
    for row in range(V9958_ROWS):
        top = (origin + row * 8) & 0xFF
        screen.append([table.get(v9958_cell_bytes(vram, top, col),
                                 ("?", 0))
                       for col in range(V9958_COLS)])
    return screen


def _load_image(root, subdir, image_name, map_name):
    """Read one packed image and its symbol map; a missing image fails
    the test."""
    bin_path = os.path.join(root, subdir, image_name)
    if not os.path.exists(bin_path):
        raise AssertionError(
            "%s missing; build the image first" % bin_path)
    with open(bin_path, "rb") as handle:
        image = handle.read()
    return image, read_symbols(os.path.join(root, subdir, map_name))


def driver_physical(z, syms, address):
    """Physical identity from the production driver's eight-page domain."""
    at = 0x80000 + syms["_kos_driver_domain"]
    page = z.phys[at + (address >> 13)]
    return (page << 13) | (address & 0x1FFF)


def in_driver(z, syms, address):
    return (z.mapper.map_enable and z.mapper.dat_bank == 0 and
            z.mapper.physical(address) == driver_physical(z, syms, address))


class Replay:
    """An image and its symbol map, reusable across boots.

    Methods only: use it alone (`Replay.open(...)`) or as a mixin
    beside `unittest.TestCase`, where `IMAGE_SUBDIR`/`IMAGE_NAME`
    select the image and `setUp` calls `load_image`.
    """

    IMAGE_SUBDIR = None
    IMAGE_NAME = None
    root = ROOT
    # Optional per-instruction hook the stepping helpers call before
    # every step; None for images that need none.
    input_driver = None

    @classmethod
    def open(cls, subdir, image_name, map_name=None, root=ROOT):
        """Load `<root>/<subdir>/<image_name>` and its map; a missing
        missing image fails the test (acceptance images build in their own
        targets only)."""
        instance = cls.__new__(cls)
        instance.root = root
        instance.subdir = subdir
        instance.image, instance.syms = _load_image(
            root, subdir, image_name,
            map_name or ("konaos-mk2.map" if image_name == "konaos-mk2.bin" else "konaos.map"))
        return instance

    def load_image(self, subdir=None, image_name=None,
                   map_name=None):
        """In-place `open` for a test base that declares IMAGE_SUBDIR
        and IMAGE_NAME.  Returns self."""
        self.subdir = subdir or self.IMAGE_SUBDIR
        self.image_name = image_name or self.IMAGE_NAME
        self.image, self.syms = _load_image(
            self.root, self.subdir, self.image_name,
            map_name or ("konaos-mk2.map" if self.image_name == "konaos-mk2.bin" else "konaos.map"))
        return self

    # -- machine ---------------------------------------------------------
    def make_cpu(self):
        """Boot the production Mk2 mapping from its real reset vector."""
        z = Z80(self.image, b"", board="mk2")
        z.vdp_peer = V9958Peer()
        Ctc().attach(z)
        return z

    def drive(self, z, limit, watch=None, hook=None, every=0x1FFF,
              tick=None):
        """The replay loop, run by the core in chunks.  The same as

            for step in range(limit):
                if watch and z.pc in watch:
                    result = hook(step)   # True: return step; an
                                          # iterable: the new watch
                self.feed(z)
                z.step()
                if tick and step % every == 0 and tick(step):
                    return step
            return None

        `hook` and `tick` see exactly the states that loop shows them.
        An input driver needs every step, so with one attached the plain
        loop runs."""
        if self.input_driver is not None:
            for step in range(limit):
                if watch and z.pc in watch:
                    result = hook(step)
                    if result is True:
                        return step
                    if result is not None:
                        watch = set(result)
                self.feed(z)
                z.step()
                if tick is not None and step % every == 0 and tick(step):
                    return step
            return None
        stops = StopSet(watch) if watch else None
        step = 0
        check_first = True
        while step < limit:
            if tick is None:
                target = limit - 1
            elif step % every == 0:
                target = step
            else:
                target = min((step // every + 1) * every, limit - 1)
            reason, done = z.run(target - step + 1, stops,
                                 check_first=check_first)
            step += done
            if reason == "stop":
                result = hook(step)
                if result is True:
                    return step
                if result is not None:
                    stops = StopSet(result) if result else None
                check_first = False
                continue
            check_first = True
            last = step - 1
            if tick is not None and last % every == 0 and tick(last):
                return last
        return None

    def crt0(self, z, limit=CRT0_STEP_LIMIT):
        """Run reset initialization up to the production C entry."""
        entry = self.syms["_kernel_main"]
        z.run(limit, StopSet((entry,)), check_first=False)
        if z.pc != entry:
            raise AssertionError("reset did not reach kernel_main")

    def start_kernel(self, z, host_sync=b""):
        if host_sync:
            z.sio_rx.extend(host_sync)
        return z

    def feed(self, z):
        """Call the attached input driver for this step, if any."""
        if self.input_driver is not None:
            self.input_driver(z)

    def run_until(self, z, stops=(), limit=STEP_LIMIT, on_step=None,
                  since=0, halt_ok=False, panic=b"PANIC"):
        """Step until one of the `stops`
        appears in the fresh transcript, the CPU halts (`halt_ok`), or
        the budget ends.  Returns the step count; a `panic` in the
        transcript tail raises.

        A matched marker settles first: the replay returns once its line
        is complete (the transcript ends in a newline) or the transcript
        that carried it has gone quiet, so a caller can assert the whole
        line (not just the prefix that matched)."""
        needles = [s.encode("ascii") if isinstance(s, str) else s
                   for s in stops]
        tx_len = len(z.sio_tx)
        matched = False
        quiet = 0
        if on_step is None and self.input_driver is None:
            return self._run_until_chunked(z, stops, needles, limit, since,
                                           halt_ok, panic)
        for step in range(limit):
            self.feed(z)
            if on_step is not None:
                on_step(z)
            z.step()
            tx = bytes(z.sio_tx)
            grew = len(tx) != tx_len
            if grew:
                tx_len = len(tx)
                if panic is not None and panic in tx[-96:]:
                    raise AssertionError("panic during boot: %r"
                                         % tx[-300:])
                quiet = 0
            if matched:
                if tx.endswith(b"\n"):
                    return step
                quiet = quiet + 1 if not grew else 0
                if quiet >= MARKER_SETTLE_STEPS:
                    return step
                continue
            if any(needle in tx[since:] for needle in needles):
                matched = True
                continue
            if halt_ok and z.halted:
                return step
        raise AssertionError(
            "did not reach %r (PC=%04X, tail=%r)"
            % ([s.decode("ascii", "replace") if isinstance(s, bytes)
                else s for s in stops], z.pc, bytes(z.sio_tx)[-200:]))

    def _run_until_chunked(self, z, stops, needles, limit, since, halt_ok,
                           panic):
        """`run_until` without a per-step callback, by the core: the
        transcript changes only on a step that writes the SIO data port,
        so the run stops after such a step (and on a halt when
        `halt_ok`), and the quiet count after a match advances by whole
        chunks.  The same returns as the per-step loop."""
        tx_len = len(z.sio_tx)
        matched = False
        quiet = 0
        step = 0
        while step < limit:
            if matched:
                if bytes(z.sio_tx).endswith(b"\n"):
                    # The per-step loop returns after the next step.
                    z.run(1)
                    return step
                chunk = min(limit - step, MARKER_SETTLE_STEPS - quiet)
                reason, done = z.run(chunk, out_port=0x22)
            else:
                reason, done = z.run(limit - step,
                                     out_port=0x22, halt=halt_ok)
            last = step + done - 1
            step += done
            tx = bytes(z.sio_tx)
            grew = len(tx) != tx_len
            if matched:
                if reason == "out" and grew:
                    tx_len = len(tx)
                    if panic is not None and panic in tx[-96:]:
                        raise AssertionError("panic during boot: %r"
                                             % tx[-300:])
                    quiet = 0
                    if tx.endswith(b"\n"):
                        return last
                    continue
                quiet += done
                if quiet >= MARKER_SETTLE_STEPS:
                    return last
                continue
            if grew:
                tx_len = len(tx)
                if panic is not None and panic in tx[-96:]:
                    raise AssertionError("panic during boot: %r"
                                         % tx[-300:])
                if any(needle in tx[since:] for needle in needles):
                    matched = True
                    quiet = 0
                    continue
            if halt_ok and z.halted:
                return last
        raise AssertionError(
            "did not reach %r (PC=%04X, tail=%r)"
            % ([s.decode("ascii", "replace") if isinstance(s, bytes)
                else s for s in stops], z.pc, bytes(z.sio_tx)[-200:]))

    def boot(self, z, stops=(), **kwargs):
        """`start_kernel` then `run_until`."""
        self.start_kernel(z)
        return self.run_until(z, stops, **kwargs)

    def call(self, z, address, limit=STEP_LIMIT, on_step=None):
        """Call the function at `address` and run until it returns."""
        z.push16(RET)
        z.pc = address
        if on_step is None:
            z.run(limit, StopSet((RET,)), check_first=False)
            if z.pc == RET:
                return
        else:
            for _ in range(limit):
                on_step(z)
                z.step()
                if z.pc == RET:
                    return
        raise AssertionError("function at %04X did not return (PC=%04X)"
                             % (address, z.pc))

    # -- readers ---------------------------------------------------------
    def transcript(self, z):
        return bytes(z.sio_tx).decode("ascii", "replace")

    def nucleus_address(self, address):
        """Physical SRAM identity of a linked nucleus address, including tags."""
        if address >= 0x16000:
            return 0x8A000 + address - 0x16000
        if address >= COMMON_BASE:
            return 0xFE000 + address - COMMON_BASE
        return 0x80000 + address

    def nucleus_bytes(self, z, address, count):
        at = self.nucleus_address(address)
        return bytes(z.phys[at:at + count])

    def driver_physical(self, z, address):
        domain = self.nucleus_bytes(z, self.syms["_kos_driver_domain"], 8)
        return (domain[address >> 13] << 13) | (address & 0x1FFF)

    def driver_here(self, z, address):
        return (z.mapper.map_enable and z.mapper.dat_bank == 0 and
                z.mapper.physical(address) == self.driver_physical(z, address))

    def read(self, z, symbol):
        return self.nucleus_bytes(z, self.syms[symbol], 1)[0]

    def read16(self, z, symbol):
        return int.from_bytes(self.nucleus_bytes(z, self.syms[symbol], 2), "little")

    def geometry(self):
        return romfspack.load_geometry(MK2_MEMORY_INC)

    def reserved_stacks(self):
        """The kernel's reserved stack regions as named half-open byte
        ranges: the driver stack ends where the ISR stack starts."""
        return (
            ("driver", self.syms["kos_driver_stack"],
             self.syms["kos_driver_stack_top"] - 1),
            ("isr", self.syms["irq_isr_stack"] + 1,
             self.syms["irq_isr_stack_top"] - 1),
            ("gate", self.syms["kos_gate_stack"],
             self.syms["kos_gate_stack_top"] - 1),
        )

    def romfs_entries(self):
        """The image's packed recovery store, by name."""
        with open(os.path.join(self.root, self.subdir, "sys",
                               "recovery.romfs"), "rb") as handle:
            _header, entries = romfspack.parse_image(handle.read())
        return {entry["name"]: entry for entry in entries}

    def report(self, path):
        """One packer report (JSON) from the build tree."""
        with open(os.path.join(self.root, path)) as handle:
            return json.load(handle)


class ConsoleReplay(Replay):
    """A replay that reads the visible V9958 lane.

    The console images drive the monitor through the V9958 command
    trace; `pump` decodes the trace into a positioned glyph model and
    the wait helpers assert against it.  The serial transcript (early
    SIO) stays available through `Replay.transcript`.
    """

    def make_cpu(self, serial_console=False):
        z = super().make_cpu()
        if not serial_console:
            z.hid = IocCommandPeer()
            z.ioc_peer = z.hid
        z.vdp = V9958Peer()
        z.vdp_peer = z.vdp
        self.reset_glyphs(z)
        return z

    @staticmethod
    def reset_glyphs(z):
        """The positioned-glyph model's state on a fresh machine."""
        z.glyphs = []
        z.glyph_pos = 0
        z.glyph_last = None
        z.glyph_cells = {}
        z.glyph_next = None
        z.glyph_burst = False

    def pump(self, z):
        """Decode newly drawn glyphs into a positioned text model.

        The renderer writes a print run scanline by scanline through the
        data port; a cell's 24 bytes are collected from the write stream
        (not read back from VRAM, which later drawing may already have
        changed) and decoded when its last byte, scanline 7's third, is
        written.  Only write bursts that start on a cell boundary are the
        renderer's (it sets the address to column * 3 for every scanline of
        a run); a program's own VRAM writes (the shell's logo) start
        elsewhere and are not text.  A cell that does not continue the
        previous one starts a new model line.  CR/LF and scrolling are handled by the renderer
        itself, so the model only needs the printed characters."""
        table = v9958_cell_table()
        writes = z.vdp.vram_writes
        cells = z.glyph_cells
        while z.glyph_pos < len(writes):
            address, value = writes[z.glyph_pos]
            z.glyph_pos += 1
            if address != z.glyph_next:
                z.glyph_burst = (address & 0xFF) % 3 == 0
            z.glyph_next = (address + 1) & 0x1FFFF
            if address >= 0x10000 or not z.glyph_burst:
                continue
            line = address >> 8
            col, offset = divmod(address & 0xFF, 3)
            if col >= V9958_COLS:
                continue
            key = (line & 0xF8, col)
            cell = cells.setdefault(key, bytearray(24))
            cell[(line & 7) * 3 + offset] = value
            if (line & 7) != 7 or offset != 2:
                continue
            del cells[key]
            glyph, _attr = table.get(bytes(cell), ("\x00", 0))
            if not " " <= glyph < "\x7f":
                continue
            if z.glyph_last == [key[0], col - 1]:
                z.glyphs.append(glyph)
            else:
                z.glyphs.append("\n" + glyph)
            z.glyph_last = [key[0], col]

    def trace(self, z, since=0):
        self.pump(z)
        return "".join(z.glyphs[since:])

    def run_to(self, z, expect, limit=STEP_LIMIT, since=0):
        """Step until `expect` appears in the visible trace."""
        def tick(_step):
            self.pump(z)
            return bool(expect in "".join(z.glyphs[since:]))

        if self.drive(z, limit, tick=tick) is not None:
            return
        self.pump(z)
        raise AssertionError(
            "did not reach %r (PC=%04X, tail=%r)"
            % (expect, z.pc, "".join(z.glyphs)[-160:]))

    def run_until_count(self, z, marker, count, limit=STEP_LIMIT):
        """Step until `marker` occurs at least `count` times in the
        whole trace (used for relaunch detection)."""
        def tick(_step):
            self.pump(z)
            return bool("".join(z.glyphs).count(marker) >= count)

        if self.drive(z, limit, tick=tick) is not None:
            return
        self.pump(z)
        raise AssertionError(
            "%r occurred %d times, wanted %d (PC=%04X)"
            % (marker, "".join(z.glyphs).count(marker), count, z.pc))

    def run_to_pattern(self, z, pattern, limit=STEP_LIMIT, since=0):
        """Step until `pattern` matches the fresh trace (for output whose
        end is not a fixed marker, e.g. a rendered hex value)."""
        def tick(_step):
            self.pump(z)
            return bool(re.search(pattern, "".join(z.glyphs[since:])))

        if self.drive(z, limit, tick=tick) is not None:
            return
        self.pump(z)
        raise AssertionError(
            "did not match %r (PC=%04X, tail=%r)"
            % (pattern, z.pc, "".join(z.glyphs)[-160:]))

    def send_line(self, z, line, expect, limit=STEP_LIMIT):
        """Type one monitor line through the HID input lane and wait
        for the fresh output it produces."""
        start = len(z.glyphs)
        z.hid.hid_queue.extend(line.encode("ascii") + b"\r")
        self.run_to(z, expect, limit, since=start)

    def send_raw(self, z, data, expect, limit=STEP_LIMIT):
        start = len(z.glyphs)
        z.hid.hid_queue.extend(data)
        self.run_to(z, expect, limit, since=start)

    def boot_to_prompt(self, z, limit=STEP_LIMIT):
        self.start_kernel(z)
        self.run_to(z, PROMPT, limit)
        return self.trace(z)

    def boot_to_shell(self, z, limit=STEP_LIMIT, prompt=SHELL_PROMPT):
        """Boot to the shell's displayed prompt (the boot program of the
        production systems).  `prompt` is the card-less `/system> ` where
        a replay starts without one."""
        self.start_kernel(z)
        self.run_to(z, prompt, limit)
        return self.trace(z)


# --- the boards ------------------------------------------------------------
#
# The applications' replays use the Mk2 production image. `BOARD=mk2`
# is accepted explicitly, as in the applications' Makefiles.

BOARDS = {
    "mk2": {"subdir": "build-mk2", "image": "konaos-mk2.bin",
            "map": "konaos-mk2.map", "store": "sys/store.json",
            "modules": "sys/modules", "sdk": "kos-sdk-0.2.0-mk2"},
}
MK2_MEMORY_INC = os.path.join(ROOT, "platform", "zephyr80mk2", "private",
                              "memory.inc")


def app_board(board=None):
    """The board to replay: `board`, else $BOARD, else mk2."""
    board = board or os.environ.get("BOARD") or "mk2"
    if board not in BOARDS:
        raise ValueError("BOARD must be mk2, not %r" % board)
    return board


class Mk2Board:
    """The Mk2 production image on the simulator's Mk2 board, as a mixin
    for a `ConsoleReplay`: booted from reset (the ROM bootstrap runs, so
    the serial-connect delay runs too and `start_kernel` has nothing to
    call), with the V9958 console, the IOC (keyboard, the card behind
    IOC-FAT, the reset command) and the CTC."""

    def make_cpu(self, card=True, files=None):
        z = Z80(self.image, b"", board="mk2")
        z.vdp = z.vdp_peer = V9958Peer()
        z.hid = z.ioc_peer = IocCommandPeer(fs2_media=card, fs2_files=files)
        Ctc().attach(z)
        self.reset_glyphs(z)
        return z

    def start_kernel(self, z, host_sync=b""):
        return z


class Mk2ConsoleReplay(Mk2Board, ConsoleReplay):
    """The Mk2 image with the console lane, `ConsoleReplay`'s interface."""


def splice_store(image, stream, board=None):
    """`image` with the recovery store `stream` in its store pages."""
    board = app_board(board)
    data = bytearray(image)
    lay = pack_image.mk2_layout(MK2_MEMORY_INC)
    window = lay["KOS_ROMFS_WINDOW_SIZE"]
    first = lay["KOS_ROMFS_FIRST_PAGE"]
    count = lay["KOS_ROMFS_PAGE_COUNT"]
    page_size = pack_image.MK2_PAGE
    if len(stream) > window * count:
        raise AssertionError("the store is %d bytes, over its %d"
                             % (len(stream), window * count))
    for page in range(first, first + count):
        base = page * page_size
        data[base:base + window] = bytes([pack_image.FILL]) * window
    logical = 0
    while logical < len(stream):
        page = first + logical // window
        offset = logical % window
        chunk = min(window - offset, len(stream) - logical)
        base = page * page_size + offset
        data[base:base + chunk] = stream[logical:logical + chunk]
        logical += chunk
    return bytes(data)


def board_replay(board=None, programs=None, tmp=None):
    """The production replay of `board` (see `app_board`).  `programs`
    ({store name: EXE path}) are put in its recovery store, so the shell
    runs them as /system/<name>; `tmp` is a scratch directory for that.
    The replay carries `board`, `modules` (the drivers' build directory)
    and `sdk` (the SDK directory name an application builds against)."""
    board = app_board(board)
    spec = BOARDS[board]
    cls = Mk2ConsoleReplay
    replay = cls.open(spec["subdir"], spec["image"], spec["map"])
    replay.board = board
    replay.modules = os.path.join(ROOT, spec["subdir"], spec["modules"])
    replay.sdk = spec["sdk"]
    if programs:
        manifest_path = os.path.join(ROOT, spec["subdir"], spec["store"])
        with open(manifest_path) as handle:
            manifest = json.load(handle)
        names = {name.lower() for name in programs}
        manifest["files"] = [item for item in manifest["files"]
                             if item["name"].lower() not in names]
        for name, path in programs.items():
            manifest["files"].append({"name": name, "type": "EXE",
                                      "path": os.path.abspath(path)})
        new_manifest = os.path.join(tmp, "store.json")
        with open(new_manifest, "w") as handle:
            json.dump(manifest, handle)
        stream, _report = romfspack.pack(
            new_manifest, os.path.join(tmp, "store.romfs"),
            objdir=replay.modules)
        replay.image = splice_store(replay.image, stream, board)
    return replay



def exe_board(path):
    """The declared board of the EXE at `path`, or None
    when there is no such file."""
    if not os.path.isfile(path):
        return None
    with open(path, "rb") as handle:
        return exepack.BOARD_NAMES[exepack.parse_header(handle.read())
                                   ["board"]]


def not_built_for(path, board, make):
    """Why the EXE at `path` cannot run on `board`'s image, or None: the
    application tree (`make` builds it) is not built, or is built for the
    other board."""
    built = exe_board(path)
    if built == board:
        return None
    if built is None:
        return "%s is not built: %s" % (path, make)
    return "%s is built for %s, this test boots %s" % (path, built, board)


def require_built_for(path, board, make):
    """Require the native EXE before running the decorated suite."""
    def decorate(target):
        original = target.setUpClass.__func__ if isinstance(target, type) else None
        if original is not None:
            @classmethod
            def set_up(cls):
                reason = not_built_for(path, board, make)
                if reason:
                    raise AssertionError(reason)
                original(cls)
            target.setUpClass = set_up
            return target
        import functools
        @functools.wraps(target)
        def checked(*args, **kwargs):
            reason = not_built_for(path, board, make)
            if reason:
                raise AssertionError(reason)
            return target(*args, **kwargs)
        return checked
    return decorate


# --- where the CPU is --------------------------------------------------------
#
# An application's EXE has fixed addresses, so a stop on one of its symbols
# also checks that the code running is the program's: other code runs at
# the same addresses (the shell, the nucleus, the drivers).  These helpers
# identify the current Mk2 process through the working DAT bank and
# the nucleus's running pid. The system DAT bank names nucleus and
# driver execution.


def _nucleus_bytes(replay, z, name, count):
    """`count` bytes of a nucleus symbol in the fixed region (system
    entries 1-2 never remap, so the system entry is the page)."""
    at = replay.syms[name]
    base = (z.mapper.entries[at >> 13] << 13) | (at & 0x1FFF)
    return bytes(z.phys[base:base + count])


def shell_process(replay, z):
    """The pid of the process at the shell's prompt."""
    return _nucleus_bytes(replay, z, "_process_running_pid", 1)[0]


def process_here(replay, z):
    """The pid whose working mapping holds the PC, or None in the OS."""
    if z.mapper.dat_bank != 1:
        return None
    return _nucleus_bytes(replay, z, "_process_running_pid", 1)[0]


def in_driver_domain(replay, z):
    """True in the system DAT bank with driver domain entries 3-6."""
    domain = _nucleus_bytes(replay, z, "_kos_driver_domain", 8)
    return (z.mapper.dat_bank == 0 and
            tuple(z.mapper.entries[3:7]) == tuple(domain[3:7]))


if __name__ == "__main__":  # pragma: no cover - manual smoke check
    print(__doc__)
