#!/usr/bin/env python3
"""TUI screen-engine replay tests.

`tui_test.exe` runs on both console backends: the production V9958/HID image
and `build-console-serial-selftest`.  The tests decode the visible screen from
each backend and compare it with the same logical model:

* the batch mode draws one 85-column row through 85 `tui_putc` calls.  V9958
  receives one render stream for that row and one state-only stream for the
  marker; serial rejects the extension once and retains the legacy writes.
  The unchanged redraw between the row and the marker emits nothing.
* the screen mode covers cursor placement, full and clipped rows, control
  bytes, everything outside the right and bottom edges, nested transactions,
  an explicit flush inside a transaction, cursor visibility and formatting.

The named native build artifacts are required prerequisites.
"""

import json
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import exepack  # noqa: E402
import pack_image  # noqa: E402
import romfspack  # noqa: E402
from replay import splice_store  # noqa: E402
from replay import (ConsoleReplay, SHELL_PROMPT, STEP_LIMIT,  # noqa: E402
                    v9958_screen, in_driver)
from z80sim import IocCommandPeer, read_symbols  # noqa: E402

TUI_TEST_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_test.exe")
TUI_DEMO_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_demo.exe")
TUI_KEYS_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_keys.exe")
TUI_DIALOG_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_dialog.exe")
TUI_WIDE_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_wide.exe")
TUI_PUTWIDE_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_putwide.exe")
TUI_MPROBE_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_mprobe.exe")
TUI_MOUSE_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_mouse.exe")
PRODUCTION = ("build-mk2", "konaos-mk2.bin")
SERIAL = ("build-console-serial-selftest",
          "konaos-console-serial-selftest.bin")

# The lifecycle byte lengths and the exact batch-mode program output.  The
# init write is 22 bytes (SGR 0, clear, home, wrap off, cursor show).
TUI_INIT = b"\x1b[0m\x1b[2J\x1b[H\x1b[?7l\x1b[?25h"
TUI_SHUTDOWN = b"\x1b[0m\x1b[?7h\x1b[?25h"
TUI_INIT_LENGTH = len(TUI_INIT)
BATCH_COMMAND = b"/system/tui_test.exe batch\r\n"
BATCH_PASS = b"tui: batch pass\r\n"
SCREEN_PASS = "tui: screen pass"

ROWS = 26
COLS = 85
SCREEN_ROWS = 21
RENDER_MAX = 4096

FORMAT_ROW = "str Z -1234 54321 ABCD -123456 123456 BEEF 00042   ab %"
FORMAT_ROW_XY = "0012|ok|!|-7"


def _blank_screen():
    return [[(" ", 0) for _ in range(COLS)] for _ in range(ROWS)]


def _put(screen, row, col, text):
    for offset, ch in enumerate(text):
        if col + offset < COLS:
            screen[row][col + offset] = (ch, 0)


def expected_screen():
    """The model the screen mode must produce."""
    screen = _blank_screen()
    row = ""
    ch = "A"
    for _ in range(COLS):
        row += ch
        ch = chr(ord(ch) + 1)
        if ch > "Z":
            ch = "A"
    _put(screen, 0, 0, row)
    _put(screen, 1, 0, "#" * COLS)
    _put(screen, 2, 0, ("0123456789" * 9)[:COLS])
    _put(screen, 3, 83, "XY")
    screen[4][0] = ("D", 0)
    screen[4][10] = ("A", 0)
    screen[4][11] = ("B", 0)
    screen[4][16] = ("C", 0)
    screen[5][1] = ("E", 0)
    _put(screen, 6, 0, "ABCDE")
    screen[7][0] = ("X", 0)
    screen[7][1] = ("Y", 0)
    screen[7][10] = ("P", 0)
    _put(screen, 8, 0, FORMAT_ROW)
    _put(screen, 9, 0, FORMAT_ROW_XY)
    screen[10][0] = ("Q", 0)
    _put(screen, 11, 0, "inner1")
    _put(screen, 12, 0, "inner2")
    _put(screen, 13, 0, "explicit")
    screen[14][0] = ("Z", 0)
    screen[15][0] = ("B", 0)
    screen[16][84] = ("T", 0)
    screen[17][2] = ("I", 0)
    screen[25][0] = ("W", 0)
    screen[25][83] = ("X", 0)
    screen[25][84] = ("Y", 0)
    return screen


def batch_row():
    text = ""
    ch = "A"
    for _ in range(COLS):
        text += ch
        ch = chr(ord(ch) + 1)
        if ch > "Z":
            ch = "A"
    return text


def shutdown_screen():
    """The cells the shutdown mode draws without an explicit flush."""
    screen = _blank_screen()
    row = ""
    ch = "A"
    for _ in range(COLS):
        row += ch
        ch = chr(ord(ch) + 1)
        if ch > "Z":
            ch = "A"
    _put(screen, 0, 0, row)
    _put(screen, 1, 0, "dirty two")
    _put(screen, 2, 5, "xy")
    return screen



def _cycle(count):
    text = ""
    ch = "A"
    for _ in range(count):
        text += ch
        ch = chr(ord(ch) + 1)
        if ch > "Z":
            ch = "A"
    return text


def invertspan_screen():
    screen = _blank_screen()
    _put(screen, 3, 4, "OLD")
    _put(screen, 3, 20, "NEW")
    return screen


def renderboundary_screen():
    screen = _blank_screen()
    _put(screen, 0, 0, _cycle(52))
    _put(screen, 1, 0, "Z")
    return screen


def renderrows_screen():
    screen = _blank_screen()
    _put(screen, 0, 0, _cycle(COLS))
    _put(screen, 1, 0, _cycle(COLS))
    return screen


def windows_screen():
    screen = _blank_screen()
    _put(screen, 0, 0, "END")
    _put(screen, 1, 0, "S1")
    _put(screen, 2, 2, "ABCDEFGHIJ")
    _put(screen, 2, 12, "R2")
    _put(screen, 3, 2, "KLMNOPQRXY")
    _put(screen, 4, 2, "UVINYZ0123")
    _put(screen, 7, 0, "S7")
    return screen


def _put_attr(screen, row, col, text, attr):
    for offset, ch in enumerate(text):
        if col + offset < COLS:
            screen[row][col + offset] = (ch, attr)


def _frame(screen, x, y, w, h, style, attr):
    glyphs = {
        "single": ("\u00c4", "\u00b3", "\u00da", "\u00bf",
                   "\u00c0", "\u00d9"),
        "double": ("\u00cd", "\u00ba", "\u00c9", "\u00bb",
                   "\u00c8", "\u00bc"),
    }[style]
    hz, vt, tl, tr, bl, br = glyphs
    for column in range(x + 1, x + w - 1):
        _put_attr(screen, y, column, hz, attr)
        _put_attr(screen, y + h - 1, column, hz, attr)
    for row in range(y + 1, y + h - 1):
        _put_attr(screen, row, x, vt, attr)
        _put_attr(screen, row, x + w - 1, vt, attr)
    _put_attr(screen, y, x, tl, attr)
    if w > 1:
        _put_attr(screen, y, x + w - 1, tr, attr)
        _put_attr(screen, y + h - 1, x, bl, attr)
        _put_attr(screen, y + h - 1, x + w - 1, br, attr)


def styles_screen():
    screen = _blank_screen()
    _frame(screen, 2, 1, 20, 7, "single", 1)
    _put_attr(screen, 1, 3, " ", 1)
    _put_attr(screen, 1, 4, "Single", 1)
    _put_attr(screen, 1, 20, " ", 1)
    _frame(screen, 30, 1, 20, 7, "double", 1)
    _put_attr(screen, 1, 31, " ", 1)
    _put_attr(screen, 1, 32, "Double", 1)
    _put_attr(screen, 1, 48, " ", 1)
    _put_attr(screen, 1, 61, " ", 1)
    _put_attr(screen, 1, 62, "LongTi", 1)
    _put_attr(screen, 1, 68, " ", 1)

    _put_attr(screen, 10, 1, "\u00da", 0)
    _put_attr(screen, 10, 3, "\u00da\u00bf", 0)
    _put_attr(screen, 10, 6, "\u00c9", 0)
    _put_attr(screen, 10, 8, "\u00da\u00c4\u00bf", 0)
    _put_attr(screen, 10, 70, "\u00da", 0)
    _put_attr(screen, 11, 3, "\u00c0\u00d9", 0)
    _put_attr(screen, 11, 6, "\u00ba", 0)

    for row in (12, 13):
        _put_attr(screen, row, 2, "#" * 10, 0)
    _put_attr(screen, 15, 2, "\u00c4" * 10, 0)
    _put_attr(screen, 15, 80, "\u00da", 0)
    _put_attr(screen, 15, 82, "TIT", 0)
    for row in range(16, 19):
        _put_attr(screen, row, 2, "\u00ba", 0)
        _put_attr(screen, row, 80, "\u00b3", 0)
    _put_attr(screen, 19, 2, "\u00ba", 0)
    _put_attr(screen, 19, 20, "SENT", 0)
    _put_attr(screen, 19, 80, "\u00c0\u00c4\u00c4\u00c4\u00c4", 0)
    _put_attr(screen, 20, 2, "ATTR", 1)

    for col in range(COLS):
        screen[21][col] = (" ", 1)
    _put_attr(screen, 21, 0, "STATUS", 1)
    _put_attr(screen, 21, 7, "normal", 0)
    _put_attr(screen, 21, 14, "SELECTED", 1)
    return screen


def region_screen():
    screen = _blank_screen()
    for row in range(5, 13):
        _put_attr(screen, row, 10, "." * 20, 0)
    _put_attr(screen, 6, 12, "KEEP", 1)
    _put_attr(screen, 9, 20, "TEXT", 0)
    for row in range(12, 16):
        _put_attr(screen, row, 22, "N" * 10, 0)
    return screen


def widgets_screen():
    screen = _blank_screen()
    _put_attr(screen, 0, 0, "File", 1)
    _put_attr(screen, 0, 5, "Edit Help", 0)
    _put_attr(screen, 2, 2, "Name:", 0)
    _put_attr(screen, 2, 10, "dam", 0)
    _put_attr(screen, 4, 2, "[X] Enabled", 0)
    _frame(screen, 2, 6, 20, 8, "single", 0)
    for col in range(3, 21):
        screen[7][col] = (" ", 1)
    _put_attr(screen, 7, 3, "Red", 1)
    _put_attr(screen, 8, 3, "Green", 0)
    _put_attr(screen, 9, 3, "Blue", 0)
    _put_attr(screen, 15, 2, "[ OK ]", 1)
    _put_attr(screen, 15, 12, "[ Cancel ]", 0)
    _put_attr(screen, 18, 10, "ab", 0)
    _put_attr(screen, 24, 60, "L" * 25, 0)
    for col in range(COLS):
        screen[25][col] = (" ", 1)
    _put_attr(screen, 25, 0, "KonaOS Config", 1)
    return screen


KEYS_INPUT = (
    b"A"
    b"\x1b[A\x1b[B\x1b[C\x1b[D\x1b[H\x1b[F"
    b"\x1b[2~\x1b[3~\x1b[5~\x1b[6~"
    b"\x1bOP\x1bOQ\x1bOR\x1bOS"
    b"\x1b[15~\x1b[17~\x1b[18~\x1b[19~"
    b"\x1b[20~\x1b[21~\x1b[23~\x1b[24~"
    b"\x00"
    b"\x1b[Z"
    b"\x1b[1A"
    b"\x1b[12345678~Y"
    b"\x1bOX"
    b"\x1bX"
)

KEYS_EXPECTED = [
    0x0041, 0x0101, 0x0102, 0x0104, 0x0103, 0x0110, 0x0111, 0x0114,
    0x0115, 0x0112, 0x0113, 0x0121, 0x0122, 0x0123, 0x0124, 0x0125,
    0x0126, 0x0127, 0x0128, 0x0129, 0x012A, 0x012B, 0x012C, 0x001B,
    0x005B, 0x005A, 0x001B, 0x005B, 0x0031, 0x0041,
    0x001B, 0x005B, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036,
    0x0037, 0x0038, 0x007E, 0x0059,
    0x001B, 0x004F, 0x0058,
    0x001B, 0x0058,
]

WIDGET_KEYS = (
    b"\x1b[C\x1b[C\r"
    b"f"
    b"\x1b"
    b"\x1b[Fm\r"
    b"\x1b[H\x1b[3~\r"
    b"\x1b"
    b"\x1b[F\x1b[H\x1b[B\x1b[A\x1b[6~\x1b[5~\r"
    b"\x1b[C\r"
    b"\x1b"
    b"cd\r"
)

def parse_serial_screen(data):
    """Decode the serial lane's ANSI/VT100 bytes into an 85x26 text map."""
    screen = _blank_screen()
    row = 0
    col = 0
    attr = 0
    wrap = True
    index = 0
    while index < len(data):
        byte = data[index]
        if byte == 0x1B and index + 1 < len(data) and data[index + 1] == 0x5B:
            at = index + 2
            private = at < len(data) and data[at] == 0x3F
            if private:
                at += 1
            start = at
            while at < len(data) and not 0x40 <= data[at] <= 0x7E:
                at += 1
            if at >= len(data):
                break
            text = data[start:at].decode("ascii", "ignore")
            final = chr(data[at])
            numbers = [int(part) if part else 0
                       for part in text.split(";")] if text else []
            if final in "Hf" and not private:
                row = (numbers[0] if len(numbers) > 0 and numbers[0] else 1)
                col = (numbers[1] if len(numbers) > 1 and numbers[1] else 1)
                row = max(0, min(ROWS - 1, row - 1))
                col = max(0, min(COLS - 1, col - 1))
            elif final == "J" and not private:
                if numbers and numbers[0] == 2:
                    screen = _blank_screen()
            elif final == "m" and not private:
                for number in numbers or [0]:
                    if number in (0, 27):
                        attr = 0
                    elif number == 7:
                        attr = 1
            elif final == "l" and private and numbers and numbers[0] == 7:
                wrap = False
            elif final == "h" and private and numbers and numbers[0] == 7:
                wrap = True
            index = at + 1
            continue
        if byte == 0x1B:
            index += 2
            continue
        if byte == 0x0D:
            col = 0
        elif byte == 0x0A:
            row = min(row + 1, ROWS - 1)
        elif byte == 0x08:
            col = max(col - 1, 0)
        elif byte >= 0x20:
            if row < ROWS and col < COLS:
                screen[row][col] = (chr(byte), attr)
            if col < COLS - 1:
                col += 1
            elif wrap:
                col = 0
                row = min(row + 1, ROWS - 1)
        index += 1
    return screen


def decode_v9958_screen(z):
    """The 85x26 text map the V9958 shows: the peer's VRAM decoded cell
    by cell through the font (tests/replay.py v9958_screen)."""
    return v9958_screen(z.vdp.vram, z.vdp.regs[23])




class _Replay(ConsoleReplay):
    def __init__(self, image, subdir):
        self.root = ROOT
        self.subdir = subdir
        self.image_name = "tui-replay.bin"
        self.image = image
        self.syms = read_symbols(os.path.join(ROOT, subdir, "konaos-mk2.map" if subdir == "build-mk2" else "konaos.map"))


class TuiSimBase(unittest.TestCase):
    """Shared store packing, boot and WRITE-dispatch accounting."""

    SUBDIR = None
    IMAGE_NAME = None
    SERIAL = False
    # The (store name, path) programs a class adds to the store.
    STORE_FILES = (("tui_test.exe", TUI_TEST_EXE),
                   ("tui_demo.exe", TUI_DEMO_EXE),
                   ("tui_keys.exe", TUI_KEYS_EXE),
                   ("tui_dialog.exe", TUI_DIALOG_EXE),
                   ("tui_wide.exe", TUI_WIDE_EXE),
                   ("tui_putwide.exe", TUI_PUTWIDE_EXE))

    @classmethod
    def setUpClass(cls):
        if not os.path.isfile(TUI_TEST_EXE):
            raise AssertionError(
                "build/user/tui_test.exe has not been built")
        cls.image_path = os.path.join(ROOT, cls.SUBDIR, cls.IMAGE_NAME)
        for path in (cls.image_path,
                     os.path.join(ROOT, cls.SUBDIR, "konaos-mk2.map" if cls.SUBDIR == "build-mk2" else "konaos.map"),
                     os.path.join(ROOT, cls.SUBDIR, "sys", "store.json"),
                     os.path.join(ROOT, cls.SUBDIR, "sys", "modules",
                                  "drivers.plan.json")):
            if not os.path.isfile(path):
                raise AssertionError("%s has not been built" % path)
        cls.tmp = tempfile.mkdtemp(prefix="tui-replay-")
        cls.stream = cls._pack_store()
        cls.dispatch = cls._console_dispatch()
        cls.image = splice_store(Path(cls.image_path).read_bytes(),
                                  cls.stream)

    @classmethod
    def tearDownClass(cls):
        if getattr(cls, "tmp", None):
            import shutil
            shutil.rmtree(cls.tmp, ignore_errors=True)

    # What the replays keep of the image's own store: the driver images,
    # their boot manifest, the shell and the monitor.  The outcome
    # programs the store also carries are never run here, and the TUI
    # programs added on top must fit the store's capacity with them.
    BASE_STORE = ("drivers.man", "shell.exe", "monitor.exe")

    @classmethod
    def _pack_store(cls):
        manifest_path = os.path.join(ROOT, cls.SUBDIR, "sys", "store.json")
        manifest = json.loads(Path(manifest_path).read_text())
        manifest["files"] = [entry for entry in manifest["files"]
                             if entry["type"] == "MOD" or
                             entry["name"].lower() in cls.BASE_STORE]
        for name, path in cls.STORE_FILES:
            manifest["files"] = [entry for entry in manifest["files"]
                                 if entry["name"].lower() != name.lower()]
            if os.path.isfile(path):
                manifest["files"].append({"name": name, "type": "EXE",
                                          "path": path})
        out_json = os.path.join(cls.tmp, "store.json")
        Path(out_json).write_text(json.dumps(manifest))
        stream, _report = romfspack.pack(
            out_json, os.path.join(cls.tmp, "store.romfs"),
            objdir=os.path.join(ROOT, cls.SUBDIR, "sys", "modules"))
        return stream

    @classmethod
    def _console_dispatch(cls):
        path = os.path.join(ROOT, cls.SUBDIR, "sys", "modules",
                            "drivers.plan.json")
        plan = json.loads(Path(path).read_text())
        for driver in plan["drivers"]:
            if driver["name"].startswith("console"):
                return driver["endpoints"][0]["dispatch"]
        raise AssertionError("the plan carries no console driver")

    @classmethod
    def _dispatches(cls):
        """(console, video) endpoint dispatch addresses."""
        path = os.path.join(ROOT, cls.SUBDIR, "sys", "modules",
                            "drivers.plan.json")
        plan = json.loads(Path(path).read_text())
        console = video = None
        for driver in plan["drivers"]:
            for endpoint in driver["endpoints"]:
                if endpoint["class"] == 6:
                    console = endpoint["dispatch"]
                elif endpoint["class"] == 2:
                    video = endpoint["dispatch"]
        assert console and video
        return console, video

    def _render_interval(self, replay, z, console, video, index):
        """The VDP events observed between console RENDER dispatch entry
        `index` (1-based) and the next console dispatch entry: command
        starts, status reads, register writes and SAT VRAM writes, in
        order (consecutive SAT bytes collapse into one write)."""
        seen = 0
        collecting = False
        events = []
        for _step in range(STEP_LIMIT):
            commands = len(z.vdp.commands)
            status = len(z.vdp.status_reads)
            registers = len(z.vdp.reg_writes)
            vram = len(z.vdp.vram_writes)
            z.step()
            if z.pc == console:
                try:
                    if not in_driver(z, self.kernel_symbols, z.pc) or z.rd(z.hl) != 6:
                        continue
                except SystemExit:
                    continue
                seen += 1
                if seen == index:
                    collecting = True
                    continue
                if collecting:
                    break
            if not collecting:
                continue
            if len(z.vdp.commands) > commands:
                events.append(("command",))
            if len(z.vdp.status_reads) > status:
                events.append(("status", z.vdp.status_reads[-1][1]))
            if len(z.vdp.reg_writes) > registers:
                events.append(("reg", z.vdp.reg_writes[-1][0],
                               z.vdp.reg_writes[-1][1]))
            if len(z.vdp.vram_writes) > vram:
                added = [address for address, _value
                         in z.vdp.vram_writes[vram:]]
                # The cursor SAT lives at VRAM 1F200h (the driver's
                # 0xF200 address constant encodes to it through R#14).
                if (any(0x1F200 <= address < 0x1F208
                        for address in added) and
                        (not events or events[-1][0] != "sat")):
                    events.append(("sat",))
        else:
            self.fail("render dispatch %d never completed" % index)
        return events

    def _write_length(self, z):
        """The length of a console WRITE dispatch at the current PC."""
        if z.pc != self.dispatch:
            return None
        try:
            if not in_driver(z, self.kernel_symbols, z.pc):
                return None
        except SystemExit:
            return None
        if z.rd(z.hl) != 0:  # KCONSOLE_OP_WRITE
            return None
        return z.rd16((z.hl + 4) & 0xFFFF)

    def _render_length(self, z):
        """The length of a console RENDER dispatch at the current PC."""
        if z.pc != self.dispatch:
            return None
        try:
            if not in_driver(z, self.kernel_symbols, z.pc):
                return None
        except SystemExit:
            return None
        if z.rd(z.hl) != 6:  # KCONSOLE_OP_RENDER
            return None
        return z.rd16((z.hl + 4) & 0xFFFF)

    def _boot(self):
        replay = _Replay(self.image, self.SUBDIR)
        self.kernel_symbols = replay.syms
        z = replay.make_cpu()
        if self.SERIAL:
            z.hid = z.ioc_peer = IocCommandPeer()
            replay.start_kernel(z, host_sync=b"\xaa\x55")

            def tick(_step):
                replay.pump(z)
                return SHELL_PROMPT.encode("ascii") in bytes(z.sio_tx)

            if replay.drive(z, STEP_LIMIT, tick=tick) is not None:
                return replay, z
            raise AssertionError("the serial shell prompt did not appear")
        replay.boot_to_shell(z)
        return replay, z

    def _grid_hook(self, z, grid):
        """With `grid` = (cols, rows), make the console's INFO answer that
        grid: at a console dispatch of KCONSOLE_OP_INFO the frame and the
        return address are noted, and at the return the reply's first two
        payload bytes (frame + 6) are overwritten.  A test console that
        reports another grid, built from the real one."""
        pending = self._grid_pending
        if pending is None:
            if z.pc != self.dispatch:
                return
            try:
                if not in_driver(z, self.kernel_symbols, z.pc) or z.rd(z.hl) != 7:
                    return
            except SystemExit:
                return
            self._grid_pending = (z.hl, z.rd16(z.sp))
        elif z.pc == pending[1]:
            z.wr((pending[0] + 6) & 0xFFFF, grid[0])
            z.wr((pending[0] + 7) & 0xFFFF, grid[1])
            self._grid_pending = None

    @staticmethod
    def _stream_entry(program):
        """The program's `console_render` entry and the code bytes there
        (an address alone could be another bank's code)."""
        name = os.path.join(ROOT, "build-mk2", "sys", "user", program)
        entry = read_symbols(os.path.join(name, program + ".map"))[
            "_console_render"]
        image = Path(name + ".exe").read_bytes()
        offset = exepack.MK2_HEADER_SIZE + entry - 0x0100
        return entry, image[offset:offset + 16]

    def _run(self, mode, keys=b"", late_keys=b"", late_marker=None,
             program="tui_test", expected=None, snapshot_codes=(),
             grid=None, args="", streams=False):
        """`streams`: also collect each RENDER stream the program submits,
        as bytes, read at its `console_render` entry."""
        replay, z = self._boot()
        stream_at = signature = None
        collected = []
        if streams:
            stream_at, signature = self._stream_entry(program)
        self._grid_pending = None
        if not self.SERIAL:
            z.vdp.snapshot_codes = snapshot_codes
        glyph_start = len(z.glyphs)
        command_start = len(z.vdp.commands)
        serial_start = len(z.sio_tx)
        if program == "tui_test":
            command = ("/system/tui_test.exe %s\r" % mode).encode("ascii")
        else:
            command = ("/system/%s.exe%s\r"
                       % (program, " " + args if args else "")).encode(
                           "ascii")
        command += keys
        if self.SERIAL:
            z.sio_rx.extend(command)
        else:
            z.hid.hid_queue.extend(command)
        writes = []
        renders = []
        armed = False
        init_command_start = command_start
        init_write_start = len(z.vdp.vram_writes) if not self.SERIAL else 0
        late_sent = False
        if expected is None:
            if mode == "foundation":
                expected = b"tui: PASS"
            else:
                expected = ("tui: %s pass" % mode).encode("ascii")
        # A render call is captured once: an interrupt taken at the entry
        # returns to the same PC, so a second hit before the call has
        # returned is the same call, not a new stream.
        state = {"armed": False, "init_command_start": command_start,
                 "init_write_start": init_write_start, "late_sent": False,
                 "render_return": None}

        def watch():
            pcs = {self.dispatch}
            if stream_at is not None:
                pcs.add(stream_at)
                if state["render_return"] is not None:
                    pcs.add(state["render_return"])
            if grid is not None and self._grid_pending is not None:
                pcs.add(self._grid_pending[1])
            return pcs

        def hook(_step):
            # The per-step checks, at the addresses they act on.
            length = self._write_length(z)
            if length is not None:
                if state["armed"]:
                    writes.append(length)
                elif length == TUI_INIT_LENGTH:
                    state["armed"] = True
                    state["init_command_start"] = len(z.vdp.commands)
                    if not self.SERIAL:
                        state["init_write_start"] = len(z.vdp.vram_writes)
            render_length = self._render_length(z)
            if render_length is not None and state["armed"]:
                renders.append(render_length)
            if grid is not None:
                self._grid_hook(z, grid)
            if z.pc == state["render_return"]:
                state["render_return"] = None
            if z.pc == stream_at and state["armed"] and \
                    state["render_return"] is None and bytes(
                    z.rd((stream_at + i) & 0xFFFF)
                    for i in range(len(signature))) == signature:
                collected.append(bytes(z.rd((z.hl + i) & 0xFFFF)
                                       for i in range(z.de)))
                state["render_return"] = (z.rd(z.sp & 0xFFFF) |
                                          (z.rd((z.sp + 1) & 0xFFFF) << 8))
            return watch()

        def tick(_step):
            replay.pump(z)
            if self.SERIAL:
                lane = bytes(z.sio_tx[serial_start:])
                if (late_keys and not state["late_sent"] and
                        late_marker is not None and
                        late_marker.encode("ascii") in lane):
                    z.sio_rx.extend(late_keys)
                    state["late_sent"] = True
                if expected in lane:
                    after = lane[lane.index(expected) + len(expected):]
                    if mode != "batch" or TUI_SHUTDOWN in after:
                        return True
                if b"FAIL" in lane:
                    raise AssertionError(
                        "tui_test %s reported FAIL: %r"
                        % (mode, lane[-200:]))
            else:
                text = "".join(z.glyphs[glyph_start:])
                if (late_keys and not state["late_sent"] and
                        late_marker is not None and
                        late_marker in text):
                    z.hid.hid_queue.extend(late_keys)
                    state["late_sent"] = True
                if expected.decode("ascii") in text:
                    if mode != "batch" or len(TUI_SHUTDOWN) in writes:
                        return True
                if "FAIL" in text:
                    raise AssertionError(
                        "tui_test %s reported FAIL: %r"
                        % (mode, text[-200:]))
            return False

        if replay.drive(z, STEP_LIMIT, watch(), hook, tick=tick) is None:
            tail = (bytes(z.sio_tx[serial_start:]) if self.SERIAL
                    else "".join(z.glyphs[glyph_start:]))
            raise AssertionError("tui_test %s did not finish: %r"
                                 % (mode, tail[-200:]))
        init_command_start = state["init_command_start"]
        init_write_start = state["init_write_start"]
        replay.pump(z)
        return {
            "replay": replay,
            "z": z,
            "writes": writes,
            "renders": renders,
            "lane": bytes(z.sio_tx[serial_start:]),
            "command_start": command_start,
            "init_command_start": init_command_start,
            "init_write_start": init_write_start,
            "glyphs": "".join(z.glyphs[glyph_start:]),
            "streams": collected,
        }



class TuiModeChecks:
    """Shared package-68..72 screen and transcript checks for both lanes."""

    def _screen(self, run):
        if self.SERIAL:
            return parse_serial_screen(run["lane"])
        return decode_v9958_screen(run["z"])

    def _assert_rows(self, mode, expected, keys=b"", rows=21):
        run = self._run(mode, keys)
        screen = self._screen(run)
        for row in range(rows):
            self.assertEqual(screen[row], expected[row],
                             "%s row %d" % (mode, row))
        return run

    def _text(self, run):
        return (run["lane"].decode("latin1") if self.SERIAL
                else run["glyphs"])

    def test_lone_escape_returns_without_a_following_byte(self):
        run = self._run("loneesc", b"\x1b")
        self.assertIn("tui: loneesc pass", self._text(run))

    def test_reinitialization_resets_an_incomplete_parser(self):
        run = self._run("keyreset", b"\x1b[",
                        late_keys=b"A",
                        late_marker="tui: keyreset primed")
        self.assertIn("tui: keyreset primed", self._text(run))
        self.assertIn("tui: keyreset pass", self._text(run))

    def test_scroll_rows_shift_the_logical_model(self):
        """Every full-width region scroll permutes the saved cell map
        exactly like the row permutation (skipped when the console has no
        semantic scroll support)."""
        run = self._run("shift")
        self.assertIn("tui: shift pass", self._text(run))

    def _assert_puttext_streams(self, run):
        self.assertIn("tui: puttext pass", self._text(run))
        if not self.SERIAL:
            streams = run["streams"]
            half = len(streams) // 2
            self.assertTrue(half > 0 and len(streams) == 2 * half,
                            [len(item) for item in streams])
            self.assertEqual(streams[:half], streams[half:])

    def test_put_text_matches_putc_xy_records(self):
        """The same screen drawn with tui_put_text and with tui_puts_xy
        flushes the same render streams, byte for byte, down to the grid's
        last row."""
        self._assert_puttext_streams(self._run("puttext", streams=True))

    def test_put_text_matches_on_the_wide_capacity(self):
        """The same equivalence on the 128-column cell map, drawn on the
        console's own 85 x 26 grid: rows 24 and 25 at stride 128 sit at
        dirty-map bytes 384 and 400, past any one-byte index."""
        self._assert_puttext_streams(self._run(
            "puttext", program="tui_putwide", streams=True))

    def test_pending_rows_skip_clean_flushes(self):
        """No-change flushes emit no span, and after one cell on row 20
        only row 20's span goes out (plus the trailing STATE sync)."""
        run = self._run("pending")
        self.assertIn("tui: pending pass", self._text(run))
        if not self.SERIAL:
            self.assertEqual(run["renders"], [17])

    def _require_example(self, path):
        if not os.path.isfile(path):
            self.fail("%s has not been built" % path)

    def test_demo_example_runs(self):
        self._require_example(TUI_DEMO_EXE)
        run = self._run("demo", b"q", program="tui_demo",
                        expected=b"TUI DEMO PASS")
        self.assertIn("TUI DEMO PASS", self._text(run))

    def test_keys_example_runs(self):
        self._require_example(TUI_KEYS_EXE)
        run = self._run("keys", b"A\x1b", program="tui_keys",
                        expected=b"TUI KEYS PASS")
        self.assertIn("TUI KEYS PASS", self._text(run))
        self.assertIn("0041 BYTE", self._text(run))

    def test_dialog_example_runs(self):
        self._require_example(TUI_DIALOG_EXE)
        keys = (b"f"
                b"\x1b[Fm\r"
                b"\x1b[B\r"
                b"\x1b[C\r")
        expected = (b"TUI DIALOG PASS name=Adam sel=2 checked=1 "
                    b"menu=10 input=1 confirm=4")
        run = self._run("dialog", keys, program="tui_dialog",
                        expected=expected)
        text = self._text(run)
        self.assertIn("TUI DIALOG PASS", text)
        self.assertIn("name=Adam sel=2 checked=1 menu=10 input=1 confirm=4",
                      text)

    def test_widget_form_flush_counts(self):
        full = self._run("flushfull")
        same = self._run("flushsame")
        row = self._run("flushrow")
        if self.SERIAL:
            def strip_tail(writes):
                """Drop the trailing pass printf (20/21 bytes) and any
                shutdown-reset write the faster flush lets the capture
                see; the timing shifts with each build."""
                writes = list(writes)
                while writes and writes[-1] in (15, 20, 21):
                    writes.pop()
                return writes

            full = strip_tail(full["writes"])
            same = strip_tail(same["writes"])
            row = strip_tail(row["writes"])
            self.assertEqual(full, [126, 7, 112, 27, 53, 96, 6])
            self.assertEqual(same, full)
            self.assertEqual(row, full + [17])
        else:
            full = full["renders"]
            same = same["renders"]
            row = row["renders"]
            self.assertEqual(full, [82, 96, 100, 100, 88])
            self.assertEqual(same, full)
            self.assertEqual(row, full + [17])

    def test_windows_clips_clears_and_shifts(self):
        run = self._assert_rows("windows", windows_screen())
        self.assertTrue(all(4 <= length <= 128
                            for length in run["writes"]))

    def test_keys_report_the_exact_vocabulary(self):
        run = self._run("keys", KEYS_INPUT)
        if self.SERIAL:
            lane = run["lane"].decode("ascii", "ignore")
            start = lane.index(TUI_INIT.decode("ascii")) + len(TUI_INIT)
            body = lane[start:lane.index("tui: keys pass", start)]
        else:
            body = run["glyphs"][:run["glyphs"].index("tui: keys pass")]
        codes = re.findall(r"\b[0-9A-F]{4}\b", body)
        self.assertEqual([int(code, 16) for code in codes], KEYS_EXPECTED)

    def test_styles_frames_titles_and_attribute_runs(self):
        run = self._assert_rows("styles", styles_screen())
        self.assertTrue(all(4 <= length <= 128
                            for length in run["writes"]))

    def test_region_restores_the_exact_background(self):
        run = self._assert_rows("region", region_screen())
        self.assertTrue(all(4 <= length <= 128
                            for length in run["writes"]))

    def test_widgets_drive_a_configuration_form(self):
        run = self._assert_rows("widgets", widgets_screen(),
                                WIDGET_KEYS, rows=21)
        text = (run["lane"].decode("latin1") if self.SERIAL
                else run["glyphs"])
        self.assertIn("tui: widgets m=12 f=10 e=0 i=1 c=0 t=1", text)
        self.assertIn("tui: widgets n=dam s=0 cf=4 ms=2", text)
        self.assertIn("tui: widgets pass", text)

    def _grid_rows(self, run, cols, rows):
        """Rows 3.. of the screen (rows 0 and 1 hold the closing lines and
        row 2 may already hold the shell's next prompt): '#' inside the
        grid, nothing outside it."""
        screen = self._screen(run)
        for row in range(3, len(screen)):
            text = "".join(ch for ch, _attr in screen[row])
            if row < rows:
                self.assertEqual(text[:cols], "#" * cols, "row %d" % row)
                self.assertNotIn("#", text[cols:], "row %d" % row)
            else:
                self.assertNotIn("#", text, "row %d" % row)

    def test_the_screen_is_the_reported_grid(self):
        run = self._run("grid")
        text = self._text(run)
        self.assertIn("tui: grid console 85x26 attr 1 flags %d"
                      % (0 if self.SERIAL else 1), text)
        self.assertIn("tui: grid size 85x26", text)
        self._grid_rows(run, 85, 26)

    def test_a_smaller_reported_grid_bounds_the_screen(self):
        run = self._run("grid", grid=(80, 24))
        text = self._text(run)
        self.assertIn("tui: grid console 80x24", text)
        self.assertIn("tui: grid size 80x24", text)
        self._grid_rows(run, 80, 24)

    def test_a_grid_above_the_capacity_is_clamped(self):
        """A 90 x 30 console: the 85 x 26 build uses the top-left 85 x 26
        of it."""
        run = self._run("grid", grid=(90, 30))
        text = self._text(run)
        self.assertIn("tui: grid console 90x30", text)
        self.assertIn("tui: grid size 85x26", text)
        self._grid_rows(run, 85, 26)

    def test_the_wide_build_adopts_a_wide_grid(self):
        """TUI_GRID=128x35 links the 128 x 35 archive: a 128 x 35 console
        is adopted whole, and a 90 x 30 one too (no drawing: no console
        displays 128 columns)."""
        for grid, expected in (((128, 35), "128x35"), ((90, 30), "90x30")):
            run = self._run("gridsize", program="tui_wide",
                            expected=b"tui: gridsize pass", grid=grid,
                            args="gridsize")
            self.assertIn("tui: gridsize console %dx%d screen %s"
                          % (grid[0], grid[1], expected), self._text(run))

    def test_invertspan_keeps_glyphs_and_uses_two_spans(self):
        run = self._assert_rows("invertspan", invertspan_screen())
        if self.SERIAL:
            return
        commands = run["z"].vdp.commands[run["command_start"]:]
        inversions = [command for command in commands
                      if command["code"] == 0x83]
        self.assertEqual(len(inversions), 4)
        self.assertEqual(inversions[0]["writes_at"],
                         inversions[-1]["writes_at"],
                         "an attribute-only transition repainted a glyph")
        for command in inversions:
            block = command["block"]
            self.assertEqual(block[12], 0x0B)
            self.assertEqual(block[10] | (block[11] << 8), 8)
        self.assertEqual(run["renders"], [28, 28, 28, 10])

    def test_record_header_crosses_the_staging_chunk(self):
        run = self._assert_rows("renderboundary", renderboundary_screen())
        if not self.SERIAL:
            self.assertEqual(run["renders"][0], 75)

    def test_two_dirty_rows_split_at_record_boundaries(self):
        run = self._assert_rows("renderrows", renderrows_screen())
        if not self.SERIAL:
            self.assertEqual(run["renders"][:2], [101, 101])

    def test_render_rejects_malformed_streams_before_backend_work(self):
        run = self._run("renderbad")
        self.assertIn("tui: renderbad pass", self._text(run))
        if not self.SERIAL:
            vdp = run["z"].vdp
            commands = vdp.commands[run["init_command_start"]:]
            self.assertFalse(
                [command for command in commands if command["code"] == 0x83],
                "a malformed stream inverted cells")
            self.assertFalse(
                [address for address, _value
                 in vdp.vram_writes[run["init_write_start"]:]
                 if address < 0x10000 and (address >> 8) < 22 * 8],
                "a malformed stream drew glyphs")

    def test_render_accepts_the_maximum_stream_length(self):
        run = self._run("rendermax")
        self.assertIn("tui: rendermax pass", self._text(run))
        self.assertEqual(run["renders"], [RENDER_MAX])

    def test_invert_at_the_circular_boundary_stays_in_page_zero(self):
        """Origin 248 puts logical row zero on scanlines 248..255: the
        split path fires, its one page-zero half is the whole cell, and
        both directions decode correctly.  On the serial console RENDER
        is refused from the first flush, so both directions travel as
        ANSI SGR and must still invert then restore the cell."""
        if self.SERIAL:
            run = self._run("invertwrap")
            self.assertEqual(len(run["renders"]), 1, run["renders"])
            lane = run["lane"]
            self.assertIn(b"\x1b[7mWRAP", lane, "on-state lost SGR 7")
            self.assertIn(b"\x1b[0mWRAP", lane, "off-state kept SGR 7")
            screen = parse_serial_screen(lane)
            for at, ch in enumerate("WRAP"):
                self.assertEqual(screen[0][4 + at], (ch, 0))
            return
        run = self._run("invertwrap", snapshot_codes=(0x83,))
        commands = run["z"].vdp.commands[run["command_start"]:]
        inversions = [command for command in commands
                      if command["code"] == 0x83]
        self.assertEqual(len(inversions), 2)
        for command in inversions:
            block = command["block"]
            self.assertEqual(block[4] | (block[5] << 8), 4 * 6)
            self.assertEqual(block[6], 248)
            self.assertEqual(block[8] | (block[9] << 8), 4 * 6)
            self.assertEqual(block[10] | (block[11] << 8), 8)
            self.assertEqual(block[12], 0x0B)
        # Both directions, decoded from VRAM: after the on-toggle the
        # cells are reverse, after the off-toggle normal.
        for command, attr in zip(inversions, (1, 0)):
            screen = v9958_screen(command["vram"], command["r23"])
            for at, ch in enumerate("WRAP"):
                self.assertEqual(screen[0][4 + at], (ch, attr))

    def test_multi_record_render_syncs_once(self):
        """TEXT + INVERT + a cursor-moving STATE in one RENDER: exactly
        one cursor SAT write and one final command wait.  The serial
        console refuses RENDER outright: the first dispatch is the last,
        and the multi-record flush travels as ANSI."""
        if self.SERIAL:
            run = self._run("rendersync")
            self.assertEqual(len(run["renders"]), 1, run["renders"])
            screen = parse_serial_screen(run["lane"])
            # XY is drawn while the attribute is reverse, so the
            # refused RENDER's later records repaint it inverse.
            self.assertEqual(screen[0][0], ("X", 1))
            self.assertEqual(screen[0][1], ("Y", 1))
            for at, ch in enumerate("CD"):
                self.assertEqual(screen[0][5 + at], (ch, 1))
            return
        replay, z = self._boot()
        console, video = self._dispatches()
        glyph_start = len(z.glyphs)
        z.hid.hid_queue.extend(b"/system/tui_test.exe rendersync\r")
        events = self._render_interval(replay, z, console, video, 2)
        for _step in range(STEP_LIMIT):
            z.step()
            if _step % 0x1FFF == 0:
                replay.pump(z)
                text = "".join(z.glyphs[glyph_start:])
                if "FAIL" in text:
                    self.fail("rendersync reported FAIL: %r" % text[-200:])
                if "tui: rendersync pass" in text:
                    break
        else:
            self.fail("rendersync did not finish")
        sat = [index for index, event in enumerate(events)
               if event[0] == "sat"]
        self.assertEqual(len(sat), 1, events)
        tail = events[sat[0] + 1:]
        self.assertTrue(tail, "nothing followed the SAT write")
        self.assertEqual([event[0] for event in tail[:-1]],
                         ["status"] * (len(tail) - 1),
                         "non-wait activity after the SAT write")
        self.assertEqual(tail[-1][0], "reg", tail)
        self.assertEqual(tail[-1][1], 8, "the trailing write is R#8")
        waits = [event for event in tail if event[0] == "status"]
        self.assertGreaterEqual(len(waits), 1)
        self.assertEqual(waits[-1][1], 0, "the final wait did not settle")
        self.assertTrue(all(event[0] != "command" for event in tail),
                        "a command started after the final sync")

    def test_render_flip_repaints_the_whole_screen_through_ansi(self):
        """One program: RENDER succeeds (support 1), the serial tee arms
        while the program waits for a key, and the next flush falls back
        to a full ANSI repaint on both lanes.  On the serial console the
        very first RENDER is refused, so the fallback repaint happens
        right away and the later flush never dispatches again."""
        if self.SERIAL:
            replay, z = self._boot()
            renders = []
            writes = []
            serial_start = len(z.sio_tx)
            armed = False
            z.sio_rx.extend(b"/system/tui_test.exe renderflip\r")
            for _step in range(STEP_LIMIT):
                render_length = self._render_length(z)
                if render_length is not None and render_length > 0:
                    renders.append(render_length)
                write_length = self._write_length(z)
                if write_length is not None and write_length > 0:
                    writes.append(write_length)
                z.step()
                if _step % 0x1FFF == 0:
                    replay.pump(z)
                    lane = bytes(z.sio_tx[serial_start:])
                    if (not armed and b"FLIP" in lane and
                            len(renders) == 1):
                        z.sio_rx.extend(b"x")
                        armed = True
                    if b"FAIL" in lane:
                        self.fail("renderflip reported FAIL: %r"
                                  % lane[-200:])
                    if b"tui: renderflip pass" in lane:
                        break
            else:
                self.fail("renderflip did not finish")
            replay.pump(z)
            self.assertEqual(len(renders), 1, renders)
            # Support never reached 1 here, so the fallback repaints
            # only the pending cells (the full-screen repaint is the
            # support==1 signature asserted on the V9958 backend).
            lane = bytes(z.sio_tx[serial_start:])
            self.assertIn(b"FLIP", lane)
            self.assertIn(b"TAIL", lane)
            self.assertIn(b"\x1b[", lane)
            screen = parse_serial_screen(lane)
            self.assertEqual(screen[1][4], ("Z", 0))
            return
        replay, z = self._boot()
        console, video = self._dispatches()
        renders = []
        writes = []
        glyph_start = len(z.glyphs)
        serial_start = len(z.sio_tx)
        armed = False
        z.hid.hid_queue.extend(b"/system/tui_test.exe renderflip\r")
        for _step in range(STEP_LIMIT):
            render_length = self._render_length(z)
            if render_length is not None and render_length > 0:
                renders.append(render_length)
            write_length = self._write_length(z)
            if write_length is not None and write_length > 0:
                writes.append(write_length)
            z.step()
            if _step % 0x1FFF == 0:
                replay.pump(z)
                text = "".join(z.glyphs[glyph_start:])
                if not armed and "FLIP" in text and len(renders) == 1:
                    # The first RENDER is done: arm the tee and deliver
                    # the key the program's read waits for.
                    z.sio_rx.extend(b"\x1b\x1b\x1bx")
                    armed = True
                if "FAIL" in text:
                    self.fail("renderflip reported FAIL: %r" % text[-200:])
                if "tui: renderflip pass" in text:
                    break
        else:
            self.fail("renderflip did not finish")
        replay.pump(z)
        # The refused stream is the second (and last) RENDER dispatch;
        # the full ANSI repaint travelled as ordinary WRITEs of whole
        # rows.
        self.assertEqual(len(renders), 2, renders)
        self.assertGreaterEqual(max(writes), 90, writes)
        lane = bytes(z.sio_tx[serial_start:])
        self.assertIn(b"FLIP", lane)
        self.assertIn(b"TAIL", lane)
        self.assertIn(b"\x1b[", lane)
        self.assertIn("Z", "".join(z.glyphs[glyph_start:]))


class TestTuiSerialScreen(TuiModeChecks, TuiSimBase):
    SUBDIR, IMAGE_NAME = SERIAL
    SERIAL = True

    def test_batch_is_one_run_and_the_unchanged_redraw_is_silent(self):
        run = self._run("batch")
        row = batch_row().encode("ascii")
        lane = run["lane"]
        self.assertTrue(lane.startswith(BATCH_COMMAND), lane[:80])
        program = lane[len(BATCH_COMMAND):]
        expected_program = (TUI_INIT + b"\x1b[1;1H" + row +
                            b"\x1b[23;1H" + BATCH_PASS + TUI_SHUTDOWN)
        self.assertTrue(program.startswith(expected_program), program)
        # Only the shell prompt may follow the program's own bytes.
        self.assertNotIn(b"\x1b[", program[len(expected_program):])
        self.assertEqual(program.count(row), 1)
        # One 6-byte cursor position precedes the row; the unchanged
        # redraw contributes no sequence and no cell, and the prompt the
        # shell writes after the program is not part of its dispatch list.
        writes = run["writes"]
        if len(TUI_SHUTDOWN) in writes:
            writes = writes[:writes.index(len(TUI_SHUTDOWN)) + 1]
        self.assertEqual(writes, [91, 7, 17, 15])
        screen = parse_serial_screen(lane)
        self.assertEqual("".join(ch for ch, _attr in screen[0]), batch_row())
        for row_number in range(1, 21):
            self.assertEqual("".join(ch for ch, _attr in screen[row_number]),
                             " " * COLS)

    def test_foundation_still_passes(self):
        run = self._run("foundation")
        self.assertIn(b"tui: PASS", run["lane"])

    def test_screen_matches_the_logical_model(self):
        run = self._run("screen")
        screen = parse_serial_screen(run["lane"])
        expected = expected_screen()
        for row in range(SCREEN_ROWS):
            self.assertEqual(screen[row], expected[row], "row %d" % row)
        hide = run["lane"].rfind(b"\x1b[?25l")
        self.assertGreaterEqual(hide, 0)
        self.assertIn(b"\x1b[?25h", run["lane"][hide + 1:])

    def test_shutdown_flushes_dirty_cells(self):
        run = self._run("shutdown")
        writes = run["writes"]
        self.assertGreaterEqual(len(writes), 3)
        self.assertEqual(writes[:3], [126, 15, 20])
        lane = run["lane"]
        init = lane.index(TUI_INIT)
        body = lane[init + len(TUI_INIT):]
        shutdown = body.rindex(TUI_SHUTDOWN)
        before = body[:shutdown]
        self.assertIn(b"dirty", before)
        self.assertIn(b"two", before)
        self.assertIn(b"tui: shutdown pass", body[shutdown:])
        screen = parse_serial_screen(lane[:init + len(TUI_INIT) + shutdown])
        expected = shutdown_screen()
        for row in range(SCREEN_ROWS):
            self.assertEqual(screen[row], expected[row], "row %d" % row)


class TestTuiV9958Screen(TuiModeChecks, TuiSimBase):
    SUBDIR, IMAGE_NAME = PRODUCTION

    def test_batch_is_one_run_and_the_unchanged_redraw_is_silent(self):
        run = self._run("batch")
        writes = run["writes"]
        if len(TUI_SHUTDOWN) in writes:
            writes = writes[:writes.index(len(TUI_SHUTDOWN)) + 1]
        self.assertEqual(writes, [17, 15])
        self.assertEqual(run["renders"], [101, 10])
        screen = decode_v9958_screen(run["z"])
        self.assertEqual("".join(ch for ch, _attr in screen[0]), batch_row())
        for row in range(1, 21):
            self.assertEqual("".join(ch for ch, _attr in screen[row]),
                             " " * COLS)
        r8 = [value for value, register, _now in run["z"].vdp.reg_writes
              if register == 8]
        sprites_off = r8.index(0x0A)
        self.assertIn(0x08, r8[sprites_off + 1:])

    def test_attribute_only_changes_use_lmmv_eor(self):
        run = self._run("invert")
        commands = run["z"].vdp.commands[run["command_start"]:]
        inversions = [command for command in commands
                      if command["code"] == 0x83]
        self.assertEqual(len(inversions), 2)
        for command in inversions:
            block = command["block"]
            self.assertEqual(block[4] | (block[5] << 8), 4 * 6)
            self.assertEqual(block[8] | (block[9] << 8), 4 * 6)
            self.assertEqual(block[10] | (block[11] << 8), 8)
            self.assertEqual(block[12], 0x0B)
        self.assertEqual(run["renders"], [20, 20, 20, 10])

    def test_foundation_still_passes(self):
        run = self._run("foundation")
        self.assertIn("tui: PASS", run["glyphs"])

    TIMED = ("_tui_put_text", "_tui_flush", "_tui_scroll_rows")

    def _timed_calls(self, mode):
        """Run tui_test `mode` and time every top-level call of TIMED:
        T-states from the entry to the return, counted only while the PC
        is in the program's bank (the console IPC and the driver are
        excluded).  Returns [(name, tstates)] in call order."""
        replay, z = self._boot()
        name = os.path.join(ROOT, "build-mk2", "sys", "user", "tui_test")
        symbols = read_symbols(os.path.join(name, "tui_test.map"))
        image = Path(name + ".exe").read_bytes()
        entries = {}
        for symbol in self.TIMED:
            address = symbols[symbol]
            offset = exepack.MK2_HEADER_SIZE + address - 0x0100
            entries[address] = (symbol, image[offset:offset + 8])
        z.hid.hid_queue.extend(
            ("/system/tui_test.exe %s\r" % mode).encode("ascii"))
        expected = "tui: %s pass" % mode
        glyph_start = len(z.glyphs)
        calls = []
        active = None
        owner = None
        excluded = []

        def app_here(pc):
            return (owner is not None and z.mapper.map_enable and
                    z.mapper.dat_bank == 1 and pc < 0xE000 and
                    z.mapper.physical(pc) ==
                    (owner[pc >> 13] << 13) + (pc & 0x1FFF))

        for step in range(STEP_LIMIT):
            pc = z.pc
            if (active is None and pc in entries and z.mapper.map_enable and
                    z.mapper.dat_bank == 1):
                symbol, signature = entries[pc]
                if bytes(z.rd((pc + i) & 0xFFFF)
                         for i in range(len(signature))) == signature:
                    owner = tuple(z.mapper.entries[8:16])
                    active = [symbol, z.rd16(z.sp), z.sp, 0, 0]
            elif (active is not None and pc == active[1] and
                  z.sp > active[2] and app_here(pc)):
                calls.append((active[0], active[3]))
                excluded.append((active[0], active[4]))
                active = None
            charge = active is not None and app_here(pc)
            before = z.tstates
            z.step()
            if active is not None:
                active[3 if charge else 4] += z.tstates - before
            if step % 0x1FFF == 0:
                replay.pump(z)
                text = "".join(z.glyphs[glyph_start:])
                if expected in text:
                    self.timing_excluded = excluded
                    return calls
                if "FAIL" in text:
                    self.fail("tui_test %s: %r" % (mode, text[-200:]))
        self.fail("tui_test %s did not finish" % mode)

    def test_timing_mode_meets_the_budgets(self):
        """The fast-path budgets, in program-bank T-states: put_text over
        85 equal and 85 new cells, a flush with two rows, with nothing
        and with one cell pending, the 24-row scroll's model work and a
        one-row scroll's."""
        calls = self._timed_calls("timing")
        print("tui timing calls: %r; excluded system/common: %r"
              % (calls, self.timing_excluded))
        puts = [t for name, t in calls if name == "_tui_put_text"]
        scroll = [index for index, (name, _t) in enumerate(calls)
                  if name == "_tui_scroll_rows"]
        self.assertEqual(len(puts), 2, calls)
        self.assertEqual(len(scroll), 2, calls)
        last_put = max(index for index, (name, _t) in enumerate(calls)
                       if name == "_tui_put_text")
        flushes = [t for name, t in calls[last_put + 1:scroll[0]]
                   if name == "_tui_flush"]
        self.assertEqual(len(flushes), 3, calls)
        print("tui timing: put equal %d new %d, flush rows %d none %d "
              "one %d, scroll %d" % (puts[0], puts[1], flushes[0],
                                     flushes[1], flushes[2],
                                     calls[scroll[0]][1]))
        self.assertLessEqual(puts[0], 12000, calls)
        self.assertLessEqual(puts[1], 30000, calls)
        self.assertLessEqual(flushes[1], 8000, calls)
        self.assertLessEqual(flushes[2], 60000, calls)
        self.assertLessEqual(calls[scroll[0]][1], 150000, calls)
        # A one-row region moves no block: an LDIR/LDDR with BC = 0
        # would copy 64 KiB on the board (the simulator charges its
        # cost without the copy, so the cost is what shows it).
        self.assertLessEqual(calls[scroll[1]][1], 40000, calls)

    def test_screen_matches_the_logical_model(self):
        run = self._run("screen")
        screen = decode_v9958_screen(run["z"])
        expected = expected_screen()
        for row in range(SCREEN_ROWS):
            self.assertEqual(screen[row], expected[row], "row %d" % row)
        # Drawing a few hundred cells stays far below one write per cell.
        self.assertLess(len(run["writes"]), 30, run["writes"])

    def test_shutdown_flushes_dirty_cells(self):
        run = self._run("shutdown")
        writes = run["writes"]
        self.assertEqual(writes[:2], [15, 20])
        self.assertTrue(run["renders"])
        screen = decode_v9958_screen(run["z"])
        expected = shutdown_screen()
        for row in range(SCREEN_ROWS):
            self.assertEqual(screen[row], expected[row], "row %d" % row)


# The mouse replays: the scripted controller's reports, one taken per
# CMD_HID_MOUSE, a (flags, buttons, pressed, dx, dy, wheel) tuple.  The
# pointer starts at the centre of the 510 x 208 text area, (255, 104):
# cell 42,13.  tui_mprobe's window for the first phases is 20 x 10 at
# (10, 5).
MPROBE_QUEUED = [(3, 1, 1, 0, 0, 0)]
MPROBE_EVENTS = [
    (3, 1, 0, 0, 0, 0),          # held, nothing changed: no event
    (3, 1, 0, -12, 0, 0),        # drag to x 243: cell 40
    (3, 1, 0, -1, 0, 0),         # x 242: the same cell, no event
    (3, 0, 0, 0, 0, 0),          # release
    (3, 0, 0, -1000, -1000, 0),  # to the top-left edge, no button
    (3, 1, 1, 0, 0, 0),          # press at 0,0
    (3, 0, 0, 0, 0, 0),
    (3, 0, 0, 1000, 1000, 0),    # to the bottom-right edge (509, 207)
    (3, 4, 4, 0, 0, 0),          # middle press at 84,25
    (3, 0, 0, 0, 0, 0),
    (3, 0, 0, -419, -151, 0),    # to (90, 56): cell 15,7, window 5,2
    (3, 0, 0, 0, 0, -2),         # wheel
    (3, 1, 1, 0, 0, 2),          # a press and wheel in one read
    (3, 1, 0, 0, 0, 0),          # held, nothing changed: the pending wheel
    (3, 0, 0, 0, 0, 0),
    (3, 0, 0, 84, 56, 0),        # to (174, 112): the window's last cell
    (3, 1, 1, 0, 0, 0),
    (3, 1, 0, 6, 0, 0),          # drag out of the window
    (3, 0, 0, 0, 0, 0),
    (3, 2, 2, 0, 0, 0),          # right press: the phase ends
]
MPROBE_MOTION = [
    (3, 0, 0, 0, 0, 0),          # the right release
    (3, 0, 0, 6, 0, 0),          # motion with no button: cell 31
    (3, 0, 0, 1, 0, 0),          # the same cell
    (3, 0, 0, -12, 0, 0),        # back into the window
    (3, 2, 2, 0, 0, 0),
]
MPROBE_MENU1 = [
    (3, 0, 0, 0, 0, 0),
    (3, 0, 0, 0, 0, -1),         # wheel towards the user: File -> Edit
    (3, 1, 1, 0, -72, 0),        # a press on row 5: not the bar
    (3, 0, 0, 0, 0, 0),
]
MPROBE_MENU2 = [
    (3, 0, 0, -109, -40, 0),     # to (66, 0): "Help" at cell 11,0
    (3, 1, 1, 0, 0, 0),
]
MPROBE_BOX = [
    (3, 0, 0, 0, 0, 0),
    (3, 0, 0, 54, 80, 0),        # inside the box, off the buttons
    (3, 1, 1, 0, 0, 0),
    (3, 0, 0, 0, 0, 0),
    (3, 0, 0, 144, 72, 0),       # (264, 152): CANCEL at cell 44,19
    (3, 1, 1, 0, 0, 0),
]
# kind col row wcol wrow buttons pressed released wheel
MPROBE_RECORDS = [
    "key 0061", "key 0062",
    "mouse 1 42 13 -1 -1 1 1 0 0",
    "mouse 4 40 13 -1 -1 1 0 0 0",
    "mouse 2 40 13 -1 -1 0 0 1 0",
    "mouse 1 0 0 -1 -1 1 1 0 0",
    "mouse 2 0 0 -1 -1 0 0 1 0",
    "mouse 1 84 25 -1 -1 4 4 0 0",
    "mouse 2 84 25 -1 -1 0 0 4 0",
    "mouse 3 15 7 5 2 0 0 0 -2",
    "mouse 1 15 7 5 2 1 1 0 0",
    "mouse 3 15 7 5 2 1 0 0 2",
    "mouse 2 15 7 5 2 0 0 1 0",
    "mouse 1 29 14 19 9 1 1 0 0",
    "mouse 4 30 14 -1 -1 1 0 0 0",
    "mouse 2 30 14 -1 -1 0 0 1 0",
    "mouse 1 30 14 -1 -1 2 2 0 0",
    "mouse 2 30 14 -1 -1 0 0 2 0",
    "mouse 4 31 14 -1 -1 0 0 0 0",
    "mouse 4 29 14 19 9 0 0 0 0",
    "mouse 1 29 14 19 9 2 2 0 0",
]
MPROBE_RESULT = "mprobe: menu 11 12 box 2"

# The pointer's sprite slot (slot 1 of the table at VRAM 1F200h) and
# its hidden form: the blank pattern at Y 0.
POINTER_SLOT = 0x1F204
POINTER_HIDDEN = (0x00, 0x00, 2, 0)


class _PollProbe:
    """Every `tui_pollkey` call: its T-states from entry to return and
    the IOC mouse commands the controller answered during it."""

    def __init__(self, entry):
        self.entry = entry
        self.calls = []
        self.open = None

    def watch(self):
        if self.open is None:
            return {self.entry}
        return {self.open[0]}

    def __call__(self, z):
        if self.open is None:
            if z.pc == self.entry and (z.mapper.map_enable and z.mapper.dat_bank == 1):
                self.open = (z.rd16(z.sp), z.sp + 2, z.tstates,
                             z.ioc_peer.mouse_commands)
            return
        ret, sp, start, commands = self.open
        if z.pc == ret and z.sp == sp and (z.mapper.map_enable and z.mapper.dat_bank == 1):
            self.calls.append((z.tstates - start,
                               z.ioc_peer.mouse_commands - commands))
            self.open = None


class TestTuiMouse(TuiSimBase):
    """The opt-in mouse on the production image, the controller
    scripted: `tui_mprobe.exe` records the events the key loop returns
    and the runners' answers, and `tui_mouse.exe` (the SDK example) is
    driven by clicks and the wheel."""

    SUBDIR, IMAGE_NAME = PRODUCTION
    STORE_FILES = (("tui_test.exe", TUI_TEST_EXE),
                   ("tui_mprobe.exe", TUI_MPROBE_EXE),
                   ("tui_mouse.exe", TUI_MOUSE_EXE))

    def _drive(self, command, stages, done, probe=None):
        """Type `command`, then run `stages` in order - each a (ready,
        action) pair called on the tick, the action once `ready` holds -
        until `done` is in the trace."""
        replay, z = self._boot()
        self.replay = replay
        peer = z.ioc_peer
        since = len(z.glyphs)
        z.hid.hid_queue.extend(command)
        pending = list(stages)

        def tick(_step):
            replay.pump(z)
            text = "".join(z.glyphs[since:])
            while pending and pending[0][0](z, text):
                pending.pop(0)[1](z)
            if "FAIL" in text:
                raise AssertionError("FAIL: %r" % text[-200:])
            return not pending and done in text

        hook = watch = None
        if probe is not None:
            def hook(_step):
                probe(z)
                return probe.watch()
            watch = probe.watch()
        if replay.drive(z, 4 * STEP_LIMIT, watch, hook, tick=tick) is None:
            self.fail("%r did not finish: %r"
                      % (command, "".join(z.glyphs[since:])[-300:]))
        replay.pump(z)
        return z, peer, "".join(z.glyphs[since:])

    def _pointer_entries(self, z):
        """Every committed slot-1 entry (y, x, pattern, tail)."""
        sat = [0, 0, 0, 0]
        entries = []
        for address, value in z.vdp.vram_writes:
            if POINTER_SLOT <= address < POINTER_SLOT + 4:
                sat[address - POINTER_SLOT] = value
                if address == POINTER_SLOT + 3:
                    entries.append(tuple(sat))
        return entries

    WAIT_WAKES = 30

    def _measure_wait(self, replay, z, stats, probe):
        """Run the CPU through WAIT_WAKES idle wakes of a tui_getkey wait
        with no input: the IOC mouse commands taken and the T-states
        spent outside HALT, then end the wait with a key."""
        peer = z.ioc_peer
        entries = []
        halted = 0
        was = False
        while len(entries) < self.WAIT_WAKES + 2:
            replay.feed(z)
            before = z.tstates
            z.step()
            if z.halted:
                if not was:
                    entries.append((z.tstates, peer.mouse_commands, halted))
                halted += z.tstates - before
            was = z.halted
        first, last = entries[1], entries[-1]
        stats["commands"] = last[1] - first[1]
        stats["wakes"] = len(entries) - 2
        stats["outside"] = (1.0 - float(last[2] - first[2]) /
                            (last[0] - first[0]))
        # The share of each wake spent outside HALT, for the wakes that
        # read the mouse and for those that did not.
        stats["read"] = []
        stats["between"] = []
        for a, b in zip(entries[1:], entries[2:]):
            share = 1.0 - float(b[2] - a[2]) / (b[0] - a[0])
            stats["read" if b[1] != a[1] else "between"].append(share)
        probe.open = None    # a call this loop ran through is not measured
        z.hid.hid_queue.extend(b"q")

    def test_events_runners_and_pacing(self):
        if not os.path.isfile(TUI_MPROBE_EXE):
            self.fail("%s has not been built" % TUI_MPROBE_EXE)
        first = MPROBE_QUEUED + MPROBE_EVENTS + MPROBE_MOTION + MPROBE_MENU1
        symbols = read_symbols(os.path.join(
            ROOT, "build-mk2", "sys", "user", "tui_mprobe", "tui_mprobe.map"))

        def start(z):
            z.ioc_peer.mouse_reports.extend(first)

        def phase(name):
            return lambda _z, text: ("phase=" + name) in text

        wait = {}

        def menu1_waits(z, text):
            # Every scripted read taken and two more: tui_menu_run is
            # back in its key wait after the wheel and the stray press.
            return ("phase=menu1" in text and
                    z.ioc_peer.mouse_commands >= len(first) + 2)

        stages = [
            (lambda _z, _text: True, start),
            (menu1_waits, lambda z: z.hid.hid_queue.extend(b"\r")),
            (phase("menu2"),
             lambda z: z.ioc_peer.mouse_reports.extend(MPROBE_MENU2)),
            (phase("box"),
             lambda z: z.ioc_peer.mouse_reports.extend(MPROBE_BOX)),
            (phase("wait"), lambda z: self._measure_wait(self.replay, z, wait,
                                                         probe)),
        ]
        probe = _PollProbe(symbols["_tui_pollkey"])
        z, peer, text = self._drive(b"/system/tui_mprobe.exe\rab", stages,
                                    "mprobe: done", probe)
        records = re.findall(r"mprobe: ((?:key|mouse)[ 0-9a-f-]*?)\r?\n",
                             text)
        self.assertEqual(records, MPROBE_RECORDS)
        self.assertIn(MPROBE_RESULT, text)

        # Pacing: a poll that found no key read the mouse exactly once.
        reads = [cost for cost, commands in probe.calls if commands]
        self.assertTrue(reads)
        self.assertTrue(all(commands <= 1
                            for _cost, commands in probe.calls))
        print("tui: tui_pollkey with a mouse read %d T-states (mean of %d, "
              "%d..%d)" % (sum(reads) // len(reads), len(reads),
                           min(reads), max(reads)))

        # A tui_getkey wait with no input reads the mouse on every third
        # wake and halts on the others.
        self.assertEqual(wait["wakes"], self.WAIT_WAKES)
        self.assertLessEqual(abs(wait["commands"] - wait["wakes"] // 3), 1)
        self.assertTrue(wait["between"])
        self.assertLess(max(wait["read"] + wait["between"]), 0.9)
        self.assertLess(wait["outside"], 0.7)
        print("tui: a %d-wake tui_getkey wait read the mouse %d times and "
              "spent %.0f%% outside HALT" % (wait["wakes"],
                                            wait["commands"],
                                            100 * wait["outside"]))

        # The pointer followed the mouse to the last click (x 264 is
        # sprite X 132) and is hidden once the program has shut down.
        entries = self._pointer_entries(z)
        shown = [entry for entry in entries if entry[2] == 1]
        self.assertTrue(shown)
        self.assertEqual(shown[-1][1], 264 // 2)
        self.assertEqual(entries[-1], POINTER_HIDDEN)
        self.assertEqual(tuple(z.vdp.vram[POINTER_SLOT:POINTER_SLOT + 4]),
                         POINTER_HIDDEN)

    def test_the_example_answers_clicks_and_the_wheel(self):
        if not os.path.isfile(TUI_MOUSE_EXE):
            self.fail("%s has not been built" % TUI_MOUSE_EXE)
        # From the centre (255, 104): the checkbox at cell 3,3, the
        # button at 4,5, the wheel over the list (cells 30..53, 3..14),
        # then the bar, "Quit" (cells 10..13 of row 0) and YES.
        script = [
            (3, 0, 0, -237, -80, 0),     # (18, 24): cell 3,3
            (3, 1, 1, 0, 0, 0), (3, 0, 0, 0, 0, 0),
            (3, 0, 0, 6, 16, 0),         # (24, 40): cell 4,5
            (3, 1, 1, 0, 0, 0), (3, 0, 0, 0, 0, 0),
            (3, 1, 1, 0, 0, 0), (3, 0, 0, 0, 0, 0),
            (3, 0, 0, 216, 24, 0),       # (240, 64): cell 40,8
            (3, 0, 0, 0, 0, -3),         # three notches down
            (3, 0, 0, 0, 0, 1),          # one back
            (3, 0, 0, -180, -64, 0),     # (60, 0): cell 10,0
            (3, 1, 1, 0, 0, 0), (3, 0, 0, 0, 0, 0),   # opens the menu
            (3, 1, 1, 0, 0, 0), (3, 0, 0, 0, 0, 0),   # chooses Quit
        ]
        # The confirm box (60 x 16 at 12,5): YES at cells 34..40 of
        # row 19, after the menu's click from (60, 0).
        confirm = [(3, 0, 0, 174, 152, 0),   # (234, 152): cell 39,19
                   (3, 1, 1, 0, 0, 0)]
        stages = [
            (lambda _z, _text: True,
             lambda z: z.ioc_peer.mouse_reports.extend(script)),
            (lambda _z, text: "example?" in text,
             lambda z: z.ioc_peer.mouse_reports.extend(confirm)),
        ]
        _z, _peer, text = self._drive(
            b"/system/tui_mouse.exe\r", stages, "TUI MOUSE PASS")
        self.assertIn("TUI MOUSE PASS mouse=1 checked=1 clicks=2 sel=2 "
                      "menu=12", text)


class TestTuiMouseSerial(TuiSimBase):
    """The serial console offers no render path for the pointer (its
    INFO has no KCONSOLE_INFO_RENDER), so the enable call answers
    -KOS_ENOTSUP before binding anything, though the build publishes the
    mouse and the video; the program stays keyboard-only."""

    SUBDIR, IMAGE_NAME = SERIAL
    SERIAL = True
    STORE_FILES = (("tui_test.exe", TUI_TEST_EXE),
                   ("tui_mprobe.exe", TUI_MPROBE_EXE))

    def test_enable_fails_cleanly(self):
        if not os.path.isfile(TUI_MPROBE_EXE):
            self.fail("%s has not been built" % TUI_MPROBE_EXE)
        run = self._run("", b"x", program="tui_mprobe",
                        expected=b"mprobe: enable -7 get -2 key 0078")
        self.assertIn(b"mprobe: enable -7 get -2 key 0078", run["lane"])


if __name__ == "__main__":
    unittest.main()
