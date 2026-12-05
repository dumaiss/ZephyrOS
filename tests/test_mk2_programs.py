#!/usr/bin/env python3
"""Placed programs on the Zephyr-80 Mk2 board.

The Mk2 production image (`make BOARD=mk2`, build-mk2/konaos-mk2.bin)
boots to the shell on the simulator's Mk2 board, and the programs run
from the card: the SDK demo, the process and EXE v2 outcome programs and
the placement probe as the Mk2 build makes them (build-mk2/sys/user),
and PCMPlay and the SDK's far-data example built out of tree with the
standalone Mk2 SDK (`make sdk BOARD=mk2`), as a developer builds them.

What the tests pin (architecture 2.7.6, docs/abi.md section 8.3,
docs/exe-format.md):

* every program returns its status: exetest as the launcher's child,
  the EXE v2 programs over pages the test dirtied first (BSS and segment
  BSS zeroed, nothing else cleared), the far-code and data segments as
  page-list objects (SEG_INFO, SEG_MAP, XMEM_MAP);
* far calls across segments (home, far 1, far 2, resident), a syscall
  made from far code returning with its window, and a timer event
  delivered while far code runs: the handler runs with the far window
  closed, and the window the handler leaves open is replaced by the
  interrupted one on return;
* the far-window vector's cost (informational);
* PCMPlay: the real-time interrupt and the PCM ring in common memory,
  byte for byte, released at the end;
* the store's exerciser (hwtest) and the SDK's far-code example with
  their Mk2 expectations;
* data zones: a zoned program runs on the pages it was given (its zone
  plan in the nucleus, every zone page the program's own, the page count
  of an unzoned run), and each zone check Z1-Z4 refuses with
  EXE_EXEC_ERR_ZONE before a slot or a page is taken; a placed program
  built with ZONES= keeps its resident zone below the zone and runs the
  SDK view API;
* an EXE built for one board is refused on the other;
* a card file too short for its header is refused with the header's
  error code, and the refusal leaves no page or slot held.

The named native build artifacts are required prerequisites.
"""

import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from tests.required import require

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(HERE, "subsys"))

import exepack  # noqa: E402
import gen_exe_fixtures as fixtures  # noqa: E402
import pcmconv  # noqa: E402
from replay import STEP_LIMIT  # noqa: E402
from test_mk2_shell import (CARD_PROMPT, MK2_DIR, MK2_IMAGE,  # noqa: E402
                            MK2_MAP, Mk2ShellReplay)
from z80sim import IocCommandPeer, SoundPeer, read_symbols  # noqa: E402

USER = os.path.join(ROOT, MK2_DIR, "sys", "user")
SDK_TARBALL = os.path.join(ROOT, MK2_DIR, "sys", "kos-sdk-0.2.0-mk2.tar.gz")
SDK_NAME = "kos-sdk-0.2.0-mk2"
PCMPLAY = os.path.join(ROOT, "UserSoftware", "PCMPlay")

PAGE = 0x2000
SRAM_FIRST, SRAM_PAGES = 0x40, 0x40
COMMON_PAGE = 0x7F
VIEW_VECTOR = 0x0028
WINDOW = range(0x8000, 0xC000)
RT_VECTOR, RT_IDLE = 0xEF08, 0xEF0B     # memory.inc KOS_RT_VECTOR, _IDLE
DAC = 0xE4
BUDGET = 400_000_000
BOOT_PATH = b"/system/shell.exe"

# tests/target/include/process_selftest.h
EXETEST_PASS, EXE2_PASS = 0xA500, 0xB500
MARK = bytes([0x5A, 0x69, 0xA5, 0xC3])  # KOS_PCST_EXE2_MARK_0..3 at D000h


def program(name, root=USER):
    with open(os.path.join(root, name + ".exe"), "rb") as handle:
        return handle.read()


def built(*names):
    return all(os.path.isfile(os.path.join(USER, name + ".exe"))
               for name in names)


def common(addr):
    """A common-page address as a physical one."""
    return COMMON_PAGE * PAGE + (addr - 0xE000)


class Mk2ProgramReplay(Mk2ShellReplay):
    """The Mk2 production image with the card's files and the sound
    card."""

    def make_cpu(self, card=True, files=None):
        z = super().make_cpu(card, files)
        z.sound_peer = SoundPeer()
        return z

    def boot(self, files):
        z = self.make_cpu(True, files)
        self.run_to(z, CARD_PROMPT)
        return z

    def run_line(self, z, line, limit=STEP_LIMIT):
        """Type `line` at the shell; the transcript up to the next
        prompt."""
        since = len(z.glyphs)
        z.hid.hid_queue.extend(line.encode("ascii") + b"\r")
        self.run_to_pattern(z, r"\n/> $", limit=limit, since=since)
        return self.trace(z, since)

    def status(self, transcript):
        """The child's exit status the shell reported (0: none).  The
        shell takes a status from 8000h up for a negative run result and
        prints the negated code."""
        match = re.search(r"\[exit (\d+)\]", transcript)
        if match:
            return int(match.group(1))
        match = re.search(r": error ([0-9A-Fa-f]+)\n", transcript)
        return 0x10000 - int(match.group(1), 16) if match else 0

    def kword(self, z, name):
        addr = self.syms[name]
        if addr >= 0xE000:
            at = common(addr)
        else:
            at = self.nucleus(addr)
        return z.phys[at] | (z.phys[at + 1] << 8)

    def window(self, z):
        """The working entries of pages 4-5 (the CODE zone `exec`)."""
        return tuple(z.mapper.entries[12:14])

    def running_image(self, z):
        at = self.nucleus(self.kword(z, "_kos_dat_running"))
        return bytes(z.phys[at:at + 8])

    def dirty_free_pages(self, z):
        """Every free SRAM page full of the exe2 mark: a child's BSS and
        segment BSS read zero only if the loader zeroed them, and its
        D000h keeps the mark only if nothing else was cleared."""
        owner = self.nucleus(self.syms["_kos_page_owner"])
        free = [SRAM_FIRST + i for i in range(SRAM_PAGES)
                if z.phys[owner + i] == 0]
        for page in free:
            z.phys[page * PAGE:(page + 1) * PAGE] = MARK * (PAGE // 4)
        return free


@require(os.path.isfile(os.path.join(ROOT, MK2_DIR, MK2_IMAGE)),
                     "make BOARD=mk2 builds the image")
class Mk2ProgramCase(Mk2ProgramReplay, unittest.TestCase):
    def setUp(self):
        self.load_image(MK2_DIR, MK2_IMAGE, MK2_MAP)


@require(built("hello", "exetest", "exe2probe", "exe2seg",
                           "exe2big"), "make BOARD=mk2 builds the programs")
class TestPrograms(Mk2ProgramCase):
    def test_hello_prints_and_exits_zero(self):
        z = self.boot({"HELLO.EXE": program("hello")})
        fresh = self.run_line(z, "/fs/hello.exe one two")
        self.assertIn("Hello, KonaOS!\none\ntwo\n", fresh)
        self.assertNotIn("[exit", fresh)

    def test_exetest_as_the_launchers_child(self):
        """The launcher runs exetest (the boot path patched to the
        card): BSS, image, stack window, GETINFO with the kernel-parent
        flag, console output, PASS with its page-0 page."""
        self.assertEqual(self.image.count(BOOT_PATH + b"\0"), 1)
        at = self.image.index(BOOT_PATH + b"\0")
        path = b"/fs/ZT.EXE"
        image = bytearray(self.image)
        image[at:at + len(BOOT_PATH) + 1] = path.ljust(len(BOOT_PATH) + 1,
                                                       b"\0")
        self.image = bytes(image)
        z = self.make_cpu(True, {"ZT.EXE": program("exetest")})
        self.run_to_pattern(z, r"boot: /fs/ZT\.EXE exit \d+\n")
        trace = self.trace(z)
        self.assertIn("exetest: OK", trace)
        status = int(re.search(r"boot: /fs/ZT\.EXE exit (\d+)",
                               trace).group(1))
        self.assertEqual(status & 0xFF00, EXETEST_PASS)
        self.assertGreaterEqual(status & 0xFF, SRAM_FIRST)

    def test_exe2probe_bss_zeroed_and_nothing_else_cleared(self):
        z = self.boot({"PROBE.EXE": program("exe2probe")})
        self.dirty_free_pages(z)
        fresh = self.run_line(z, "/fs/probe.exe")
        self.assertIn("exe2probe: OK", fresh)
        self.assertEqual(self.status(fresh) & 0xFF00, EXE2_PASS, fresh)

    def test_exe2seg_data_segment_contents_and_bss(self):
        """A DATA segment is a page-list object: its payload, its zeroed
        BSS (over a dirtied page), XMEM_WRITE back, FREE refused, no
        second segment."""
        z = self.boot({"SEG.EXE": program("exe2seg")})
        self.dirty_free_pages(z)
        fresh = self.run_line(z, "/fs/seg.exe")
        self.assertIn("exe2seg: OK", fresh)
        self.assertEqual(self.status(fresh) & 0xFF00, EXE2_PASS, fresh)

    def test_exe2big_two_32k_segments_past_64k(self):
        z = self.boot({"BIG.EXE": program("exe2big")})
        free = len(self.dirty_free_pages(z))
        fresh = self.run_line(z, "/fs/big.exe")
        self.assertIn("exe2big: OK", fresh)
        self.assertEqual(self.status(fresh) & 0xFF00, EXE2_PASS, fresh)
        # Exit releases the image's and both segments' pages.
        self.idle(z)
        owner = self.nucleus(self.syms["_kos_page_owner"])
        self.assertEqual(sum(1 for i in range(SRAM_PAGES)
                             if z.phys[owner + i] == 0), free)


XOBJECT_CHECKS = (
    "units-alloc", "units-info", "whole-fill", "whole-verify", "at-64k",
    "across-64k", "across-page", "across-pages", "to-the-end",
    "whole-again", "empty-at-end", "past-end-one", "straddle-end",
    "straddle-end-wide", "far-past-end", "empty-past-end",
    "offset-high-byte", "offset-over-24-bits", "untouched",
    "units-info-after", "units-free", "units-stale", "units-16",
    "units-16-last-byte", "units-16-past-end", "units-17", "units-0",
    "flag-unknown", "units-1", "bytes-56k",
    "bytes-56k-end", "bytes-over-56k")


@require(built("xobject"), "make BOARD=mk2 builds the programs")
class TestLargeObjects(Mk2ProgramCase):
    def test_a_96k_object_moves_bytes_past_64k_and_refuses_overruns(self):
        """A 12-unit object: INFO in units, a whole fill and read back
        at 24-bit offsets, the 64 KiB line and page edges, every
        out-of-range request refused before a byte moves; the unit limits
        and the byte-counted forms keep their rules."""
        z = self.boot({"XOBJECT.EXE": program("xobject")})
        free = len(self.dirty_free_pages(z))
        fresh = self.run_line(z, "/fs/xobject.exe", limit=BUDGET)
        self.assertNotIn("FAIL", fresh)
        for label in XOBJECT_CHECKS:
            self.assertIn("xobject: %s OK\r\n" % label,
                          fresh.replace("\n", "\r\n").replace("\r\r", "\r"),
                          label)
        self.assertIn("xobject: PASS", fresh)
        self.assertEqual(self.status(fresh), 0, fresh)
        # Exit releases the image's and every object's pages.
        self.idle(z)
        owner = self.nucleus(self.syms["_kos_page_owner"])
        self.assertEqual(sum(1 for i in range(SRAM_PAGES)
                             if z.phys[owner + i] == 0), free)


ZONE_ERR = 0x43                 # EXE_EXEC_ERR_ZONE, negated
HELLO_ZONES = (exepack.zone_byte(1, 2), 0, exepack.zone_byte(4, 2),
               exepack.zone_byte(3, 1))


def zoned_hello(zones):
    """The Mk2 `hello` with `zones` in its header (the loader reads the
    bytes; the program does not look at them)."""
    data = bytearray(program("hello"))
    data[0x20:0x24] = bytes(zones)
    return bytes(data)


def zone_container(zones, **fields):
    """A well-formed Mk2 container (a 4-byte image, never run) with
    `zones`."""
    return fixtures.mk2_container(fixtures._image(4), zones, **fields)


# One container per zone check, each valid in every other respect.
ZONE_REFUSALS = {
    "Z1": zone_container((exepack.zone_byte(1, 1, 3), 0, 0, 0)),
    "Z2": zone_container((exepack.zone_byte(1, 3), exepack.zone_byte(3, 1),
                          0, 0)),
    "Z3": zone_container((0, 0, exepack.zone_byte(5, 1), 0),
                         stack_size=0x2001),
}


# xzone's zones (tests/target/process/xzone.c): pages 2-3 and page 5.
XZONE_ZONES = (exepack.zone_byte(2, 2), exepack.zone_byte(5, 1), 0, 0)
XZONE_CHECKS = (
    "prepare", "open", "view-shows", "read-edge-below", "read-across-pages",
    "read-edge-above", "read-default-backing", "seen-in-view", "write-edge",
    "close", "own-pages", "object-pages", "written")

# zview's checks (tests/target/process/zview.c).
ZVIEW_CHECKS = (
    "zone-constants", "bulk", "object", "xview", "xview-clipped",
    "xview-refusals", "vopen", "vopen-again", "resident-reads",
    "home-reads", "vclose", "vclose-again", "own-page", "written", "reopen",
    "vfree")


@require(built("hello"), "make BOARD=mk2 builds the programs")
class TestZones(Mk2ProgramCase):
    """Data zones in the EXE header (docs/exe-format.md): the loader's
    checks and the plan it records."""

    def pages_owned(self, z, pid):
        owner = self.nucleus(self.syms["_kos_page_owner"])
        return [SRAM_FIRST + i for i in range(SRAM_PAGES)
                if z.phys[owner + i] == pid + 1]

    def at_launch(self, z, line):
        """Type `line`; stop where the loaded child is about to be
        entered.  Returns the child's pid."""
        since = len(z.glyphs)
        z.hid.hid_queue.extend(line.encode("ascii") + b"\r")
        launch = self.syms["_kos_process_launch"]
        step = self.drive(z, STEP_LIMIT, watch={launch},
                          hook=lambda _step: True)
        self.assertIsNotNone(step, self.trace(z, since))
        return self.kword(z, "_process_running_pid") & 0xFF, since

    def test_a_zoned_program_runs_on_its_own_default_pages(self):
        z = self.boot({"PLAIN.EXE": program("hello"),
                       "ZONED.EXE": zoned_hello(HELLO_ZONES)})
        free = self.free_pages(z)
        pid, since = self.at_launch(z, "/fs/plain.exe")
        plain = self.pages_owned(z, pid)
        row = self.nucleus(self.syms["_kos_zone_state"]) + 8 * pid
        self.assertEqual(bytes(z.phys[row:row + 8]), bytes(8))
        self.run_to_pattern(z, r"\n/> $", since=since)
        self.assertIn("Hello, KonaOS!", self.trace(z, since))
        self.assertEqual(self.free_pages(z), free)

        pid, since = self.at_launch(z, "/fs/zoned.exe")
        row = self.nucleus(self.syms["_kos_zone_state"]) + 8 * pid
        # The plan is the header's four bytes; every zone is on its
        # default backing.
        self.assertEqual(bytes(z.phys[row:row + 8]),
                         bytes(HELLO_ZONES) + bytes(4))
        # No page beyond the unzoned program's seven: every page of every
        # zone is one of the process's own, at the entry it names.
        owned = self.pages_owned(z, pid)
        self.assertEqual(len(owned), len(plain))
        images = self.nucleus(self.syms["_kos_dat_images"]) + 8 * pid
        working = list(z.phys[images:images + 8])
        self.assertEqual(working[:7], owned)
        for byte in HELLO_ZONES:
            for page in range(byte & 7, (byte & 7) + ((byte >> 3) & 7)):
                self.assertIn(working[page], owned)
        self.run_to_pattern(z, r"\n/> $", since=since)
        self.assertIn("Hello, KonaOS!", self.trace(z, since))
        self.assertEqual(self.free_pages(z), free)

    def test_a_plan_is_replaced_by_the_next_program(self):
        z = self.boot({"ZONED.EXE": zoned_hello(HELLO_ZONES),
                       "PLAIN.EXE": program("hello")})
        pid, since = self.at_launch(z, "/fs/zoned.exe")
        self.run_to_pattern(z, r"\n/> $", since=since)
        again, since = self.at_launch(z, "/fs/plain.exe")
        self.assertEqual(again, pid)
        row = self.nucleus(self.syms["_kos_zone_state"]) + 8 * pid
        self.assertEqual(bytes(z.phys[row:row + 8]), bytes(8))

    def test_every_check_refuses_before_a_slot_or_a_page_is_taken(self):
        files = {"%s.EXE" % name: data
                 for name, data in ZONE_REFUSALS.items()}
        files["HELLO.EXE"] = program("hello")
        z = self.boot(files)
        free = self.free_pages(z)
        row = self.nucleus(self.syms["_kos_zone_state"])
        plans = bytes(z.phys[row:row + 56])
        for name in ZONE_REFUSALS:
            fresh = self.run_line(z, "/fs/%s.exe" % name.lower())
            self.assertIn("invalid argument", fresh, name)
            self.assertEqual(self.free_pages(z), free, name)
            self.assertEqual(bytes(z.phys[row:row + 56]), plans, name)
        self.assertIn("Hello, KonaOS!", self.run_line(z, "/fs/hello.exe"))

    def refusal(self, name):
        """The code the boot launcher reports for the card file `name`."""
        self.assertEqual(self.image.count(BOOT_PATH + b"\0"), 1)
        at = self.image.index(BOOT_PATH + b"\0")
        path = b"/fs/ZT.EXE"
        image = bytearray(self.image)
        image[at:at + len(BOOT_PATH) + 1] = path.ljust(len(BOOT_PATH) + 1,
                                                       b"\0")
        self.image = bytes(image)
        z = self.make_cpu(True, {"ZT.EXE": ZONE_REFUSALS[name]})
        self.run_to_pattern(z, r"boot: /fs/ZT\.EXE failed \d+\n")
        return self.trace(z)

    def test_z1_a_zone_byte_must_describe_a_data_zone(self):
        self.assertIn("boot: /fs/ZT.EXE failed %d\n" % ZONE_ERR,
                      self.refusal("Z1"))

    def test_z2_zones_must_not_share_a_page(self):
        self.assertIn("boot: /fs/ZT.EXE failed %d\n" % ZONE_ERR,
                      self.refusal("Z2"))

    def test_z3_a_zone_must_not_reach_the_stack(self):
        self.assertIn("boot: /fs/ZT.EXE failed %d\n" % ZONE_ERR,
                      self.refusal("Z3"))

    @require(built("xzone"), "make BOARD=mk2 builds xzone")
    def test_file_io_resolves_buffers_through_an_open_view(self):
        """xzone: with a view open on zone 1, card reads and a card write
        (driver IPC) move the bytes the program addresses - in the view,
        across its edges, on zone 2's default backing; exit frees the
        view record and the zone row."""
        data = bytearray(program("xzone"))
        data[0x20:0x24] = bytes(XZONE_ZONES)
        z = self.boot({"XZONE.EXE": bytes(data),
                       "ZDATA.BIN": bytes((i * 7 + (i >> 8) + 1) & 0xFF
                                          for i in range(0x800))})
        free = self.free_pages(z)
        fresh = self.run_line(z, "/fs/xzone.exe", limit=BUDGET)
        self.assertNotIn("FAIL", fresh)
        for label in XZONE_CHECKS:
            self.assertIn("xzone: %s OK" % label, fresh, label)
        self.assertIn("xzone: PASS", fresh)
        self.assertEqual(self.status(fresh), 0, fresh)
        self.assertEqual(self.free_pages(z), free)
        pool = self.nucleus(self.syms["_kos_views"])
        self.assertEqual([z.phys[pool + 13 * i] & 7 for i in range(16)],
                         [0] * 16)
        rows = self.nucleus(self.syms["_kos_zone_state"])
        self.assertNotIn(bytes(XZONE_ZONES),
                         bytes(z.phys[rows:rows + 56]))

    @require(built("zview"), "make BOARD=mk2 builds zview")
    def test_a_placed_program_with_a_zone_links_and_runs(self):
        """zview (ZONES=buf=2+1:exec=4+2/code, its helpers the CODE
        segment `home`): the first permanent run ends below the data zone,
        the segment is linked at the CODE zone's base 8000h, and the SDK
        view API (xview, vopen, vclose, vfree) shows an object in the
        zone to permanent and segment code."""
        syms = read_symbols(os.path.join(USER, "zview", "zview.map"))
        run0_end = max(syms["s_" + area] + syms["l_" + area]
                       for area in ("_CODE", "_RCONST", "_RDATA")
                       if "s_" + area in syms)
        self.assertLessEqual(run0_end, 0x4000)
        self.assertEqual(syms["s__XSEG1"], 0x8000)
        self.assertGreater(syms["l__XSEG1"], 0)
        bss = (syms["s__DATA"], syms["s__DATA"] + syms["l__DATA"])
        for zone in ((0x4000, 0x6000), (0x8000, 0xC000)):
            self.assertFalse(bss[0] < zone[1] and bss[1] > zone[0], bss)
        data = program("zview")
        self.assertEqual(data[0x20:0x24],
                         bytes((exepack.zone_byte(2, 1),
                                exepack.zone_byte(4, 2,
                                                  exepack.ZONE_USE_CODE),
                                0, 0)))
        z = self.boot({"ZVIEW.EXE": data})
        free = self.free_pages(z)
        fresh = self.run_line(z, "/fs/zview.exe", limit=BUDGET)
        self.assertNotIn("FAIL", fresh)
        for label in ZVIEW_CHECKS:
            self.assertIn("zview: %s OK" % label, fresh, label)
        self.assertIn("zview: PASS", fresh)
        self.assertEqual(self.status(fresh), 0, fresh)
        self.assertEqual(self.free_pages(z), free)
        pool = self.nucleus(self.syms["_kos_views"])
        self.assertEqual([z.phys[pool + 13 * i] & 7 for i in range(16)],
                         [0] * 16)

    @require(built("zview"), "make BOARD=mk2 builds zview")
    def test_vopen_and_vclose_are_register_only_vector_calls(self):
        """The SDK's vopen and vclose reach RST 28h with H = the operation
        and L = the view id, and return without any syscall (RST 30h)."""
        syms = read_symbols(os.path.join(USER, "zview", "zview.map"))
        z = self.boot({"ZVIEW.EXE": program("zview")})
        self.idle(z)
        shell_page0 = z.mapper.entries[8]

        def mine():
            return (z.mapper.dat_bank == 1 and
                    z.mapper.entries[8] != shell_page0)

        since = len(z.glyphs)
        z.hid.hid_queue.extend(b"/fs/zview.exe\r")
        ids = []
        for entry, op in (("_vopen", 1), ("_vclose", 2)):
            self.assertIsNotNone(self.drive(
                z, BUDGET, watch={syms[entry]},
                hook=lambda _s: True if mine() else None), entry)
            back = z.rd(z.sp) | (z.rd(z.sp + 1) << 8)
            seen = []

            def at(_step):
                if not mine():
                    return None
                seen.append((z.pc, z.hl))
                return True if z.pc == back else None

            self.assertIsNotNone(self.drive(
                z, 100_000, watch={VIEW_VECTOR, 0x0030, back}, hook=at), entry)
            self.assertEqual([pc for pc, _hl in seen], [VIEW_VECTOR, back],
                             entry)
            hl = seen[0][1]
            self.assertEqual(hl >> 8, op, entry)
            self.assertNotEqual(hl & 0xFF, 0, entry)
            ids.append(hl & 0xFF)
            self.assertEqual(z.de, 0, entry)
        self.assertEqual(ids[0], ids[1])
        self.run_to_pattern(z, r"\n/> $", limit=BUDGET, since=since)
        self.assertIn("zview: PASS", self.trace(z, since))


@require(built("zaccept"), "make BOARD=mk2 builds zaccept")
class TestZoneWorkload(Mk2ProgramCase):
    def test_two_widths_share_a_96k_object_and_restore_nested_views(self):
        """Two SDK-declared zones, direct accesses, nested views and file
        IPC on a 96 KiB object; each vector restores exactly its zone."""
        data = program("zaccept")
        self.assertEqual(data[0x20:0x24], bytes((
            exepack.zone_byte(2, 2), exepack.zone_byte(5, 1), 0, 0)))
        z = self.boot({"ZACCEPT.EXE": data,
                       "ZDATA.BIN": bytes((i * 7 + 1) & 255
                                          for i in range(0x200))})
        free = self.free_pages(z)
        self.idle(z)
        shell_page = z.mapper.entries[8]
        syms = read_symbols(os.path.join(USER, "zaccept", "zaccept.map"))
        pool = self.nucleus(self.syms["_kos_views"])
        rows = self.nucleus(self.syms["_kos_zone_state"])
        entries = {syms[name]: name for name in
                   ("_xview", "_vopen", "_vclose", "_xinfo")}
        base_watch = set(entries) | {VIEW_VECTOR, 0x0030}
        sdk, vector, gate, costs, operations = {}, {}, {}, {}, []
        since = len(z.glyphs)
        z.hid.hid_queue.extend(b"/fs/zaccept.exe\r")

        def mine():
            return (z.mapper.dat_bank == 1 and
                    z.mapper.entries[8] != shell_page)

        def hook(_step):
            if not mine():
                return None
            if sdk and z.pc == sdk["back"] and z.sp == sdk["sp"]:
                label = sdk["label"]
                if label == "vclose" and z.de != 0:
                    label += "-refused"
                costs.setdefault(label, z.tstates - sdk["start"])
                sdk.clear()
            if gate and z.pc == gate["back"] and z.sp == gate["sp"]:
                costs.setdefault("syscall-views-open",
                                 z.tstates - gate["start"] + 11)
                gate.clear()
            if vector and z.pc == vector["back"] and z.sp == vector["sp"]:
                self.assertEqual(z.f & 1, vector["carry"])
                self.assertEqual(list(z.mapper.entries[8:16]),
                                 vector["want"])
                operations.append(vector["op"])
                # Entry at 0028h follows the 11-T RST instruction.
                if not vector["carry"]:
                    costs.setdefault("rst-" + vector["op"],
                                     z.tstates - vector["start"] + 11)
                vector.clear()
            if z.pc in entries and not sdk:
                name = entries[z.pc][1:]
                pid = self.kword(z, "_process_running_pid") & 255
                if name == "xinfo" and any(z.phys[rows + 8 * pid + 4:
                                                       rows + 8 * pid + 8]):
                    name += "-views-open"
                # SDCC xview pops its nine stack-argument bytes; the
                # other measured SDK calls take register arguments.
                popped = 9 if name == "xview" else 0
                sdk.update(label=name, back=z.rd16(z.sp),
                           sp=(z.sp + 2 + popped) & 0xFFFF,
                           start=z.tstates)
            if (z.pc == 0x0030 and sdk and
                    sdk["label"] == "xinfo-views-open"):
                gate.update(back=z.rd16(z.sp), sp=(z.sp + 2) & 0xFFFF,
                            start=z.tstates)
            if z.pc == VIEW_VECTOR and not vector:
                view, op = z.hl & 255, z.hl >> 8
                at = pool + 13 * (view >> 3)
                zone, below = z.phys[at + 2], z.phys[at + 3]
                first, count = z.phys[at + 5], z.phys[at + 6]
                pid = self.kword(z, "_process_running_pid") & 255
                top = z.phys[rows + 8 * pid + 3 + zone]
                carry = int(op == 2 and top != view)
                want = list(z.mapper.entries[8:16])
                if not carry:
                    if op == 1:
                        pages = z.phys[at + 7:at + 7 + count]
                    elif below:
                        a = pool + 13 * (below >> 3) + 7
                        pages = z.phys[a:a + count]
                    else:
                        pages = self.running_image(z)[first - 8:
                                                      first - 8 + count]
                    want[first - 8:first - 8 + count] = pages
                vector.update(back=z.rd16(z.sp), sp=(z.sp + 2) & 0xFFFF,
                              start=z.tstates, want=want, carry=carry,
                              op="open" if op == 1 else "close")
            watch = base_watch | {f["back"] for f in (sdk, vector, gate) if f}
            if len(operations) == 11:
                return True
            return watch

        self.assertIsNotNone(self.drive(z, BUDGET, watch=base_watch,
                                        hook=hook))
        self.run_to_pattern(z, r"\n/> $", limit=BUDGET, since=since)
        fresh = self.trace(z, since)
        self.assertNotIn("FAIL", fresh)
        labels = (
            "zones", "96k", "object-seed", "prepare-wide", "prepare-narrow",
            "prepare-nested", "prepare-tail", "open-wide", "open-narrow",
            "syscall-open", "direct-access", "file-into-view", "file-visible",
            "nested-open", "independent", "lifo", "nested-close", "tail-open",
            "tail-close", "close-wide", "close-narrow", "file-in-object",
            "nested-in-object", "tail-in-object", "reusable", "release")
        for label in labels:
            self.assertIn("zaccept: %s OK" % label, fresh)
        self.assertIn("zaccept: PASS", fresh)
        self.assertEqual(self.status(fresh), 0)
        self.assertEqual(self.free_pages(z), free)
        self.assertEqual([z.phys[pool + 13 * i] & 7 for i in range(16)],
                         [0] * 16)
        for key in ("xview", "vopen", "vclose", "xinfo-views-open",
                    "rst-open", "rst-close", "syscall-views-open"):
            self.assertIn(key, costs)
        sys.stderr.write("\nzone workload (T): %s\n" % ", ".join(
            "%s %d" % item for item in sorted(costs.items())))


class TestExerciser(Mk2ProgramCase):
    def test_hwtest_passes_with_mk2_expectations(self):
        """The store's exerciser at the shell, with a card: every stage
        passes, the extended-memory and far-code programs with their Mk2
        rows (pages, views in a data zone, CODE segments entered through
        veneers and __banked calls), and
        the card keeps no trace of the files stage."""
        z = self.boot({})
        fresh = self.run_line(z, "hwtest", limit=BUDGET)
        for line in ("xmem-selftest: 56 checks, 0 failures",
                     "xmem-selftest: view-replace OK",
                     "xmem-far: 33 checks, 0 failures",
                     "xmem-far: bk-recursion OK", "xmem-far: bk-2-bank OK",
                     "xmem-child: own memory", "hwtest: xmem+far PASS",
                     "hwtest: files PASS", "hwtest: timer PASS",
                     "hwtest: namespace+handles PASS", "hwtest: 4/4 PASS"):
            self.assertIn(line, fresh)
        self.assertNotIn("FAIL", fresh)
        self.assertEqual(self.status(fresh), 0)
        listing = self.run_line(z, "ls /fs")
        self.assertNotIn("HWTEST", listing.upper())


@require(os.path.isfile(SDK_TARBALL) and
                     shutil.which("make") is not None,
                     "make sdk BOARD=mk2 builds the Mk2 SDK")
class TestStandaloneSdk(Mk2ProgramCase):
    """Programs a developer builds with the Mk2 SDK tarball, out of the
    OS tree: PCMPlay (UserSoftware/PCMPlay, unchanged) and the SDK's
    far-data and far-code examples."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="kos-mk2-sdk-")
        with tarfile.open(SDK_TARBALL) as tar:
            tar.extractall(cls.tmp, filter="data")
        sdk = os.path.join(cls.tmp, SDK_NAME)
        player = os.path.join(cls.tmp, "PCMPlay")
        os.makedirs(player)
        shutil.copy(os.path.join(PCMPLAY, "Makefile"), player)
        shutil.copy(os.path.join(PCMPLAY, "..", "sdk.mk"), cls.tmp)
        shutil.copytree(os.path.join(PCMPLAY, "src"),
                        os.path.join(player, "src"))
        for directory, args in (
                (player, ["KOS_SDK_ARCHIVE=" + SDK_TARBALL,
                          "KOS_SDK_ROOT=build/" + SDK_NAME, "all"]),
                (os.path.join(sdk, "examples"), ["fardata", "fardemo"])):
            subprocess.run(["make", "-C", directory, "KOS_JOBS=1"] + args,
                           check=True, stdout=subprocess.DEVNULL,
                           stderr=subprocess.PIPE)
        with open(os.path.join(player, "build", "user", "pcmplay.exe"),
                  "rb") as handle:
            cls.pcmplay = handle.read()
        with open(os.path.join(sdk, "examples", "build", "user",
                               "fardata.exe"), "rb") as handle:
            cls.fardata = handle.read()
        with open(os.path.join(sdk, "examples", "build", "user",
                               "fardemo.exe"), "rb") as handle:
            cls.fardemo = handle.read()

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_the_sdk_packs_for_mk2(self):
        for data in (self.pcmplay, self.fardata, self.fardemo):
            self.assertEqual(exepack.parse_header(data)["board"],
                             exepack.BOARDS["mk2"])

    def test_fardata_maps_its_data_segment_and_calls_far_code(self):
        z = self.boot({"FARDATA.EXE": self.fardata})
        fresh = self.run_line(z, "/fs/fardata.exe")
        self.assertIn("fardata: window 4000", fresh)   # the zone `lv`
        self.assertIn("fardata: table and history OK", fresh)
        self.assertIn("fardata: far sum 0030", fresh)   # 10h + 20h
        self.assertIn("fardata: done", fresh)
        self.assertNotIn("[exit", fresh)

    def test_fardemo_reports_the_handle_its_far_code_ran_under(self):
        """The far half returns the token in force while it runs: the
        CODE zone's first byte, its segment's first code byte (the
        primary half read it from the segment's object), and the zone
        shows the program's own page again after the call."""
        z = self.boot({"FARDEMO.EXE": self.fardemo})
        fresh = self.run_line(z, "/fs/fardemo.exe")
        token = re.search(r"fardemo: token ([0-9A-Fa-f]{2})\n", fresh)
        self.assertIsNotNone(token, fresh)
        self.assertNotEqual(int(token.group(1), 16), 0)
        self.assertRegex(fresh, r"fardemo: view [0-9a-f]{2}\n")
        self.assertIn("fardemo: hello from the far bank", fresh)
        self.assertIn(("fardemo: far result %s2b" % token.group(1)).lower(),
                      fresh.lower())
        self.assertIn("fardemo: PASS", fresh)
        self.assertNotIn("[exit", fresh)
        self.assertEqual(self.window(z), tuple(self.running_image(z)[4:6]))

    def test_pcmplay_plays_on_the_rt_interrupt(self):
        samples = 20000
        payload = bytes(((i * 7) ^ (i >> 8)) & 0xFF for i in range(samples))
        pcm = pcmconv.pack_header(16000, samples, "Mk2 tone") + payload
        z = self.boot({"PCMPLAY.EXE": self.pcmplay, "T.PCM": pcm})
        since = len(z.sound_peer.writes)
        fresh = self.run_line(z, "/fs/pcmplay.exe /fs/t.pcm", limit=BUDGET)
        self.assertIn("Title: Mk2 tone", fresh)
        self.assertIn("Playback complete.", fresh)
        self.assertIn("Samples 20000  underruns 0", fresh)
        dac = bytes(v for p, v, _t in z.sound_peer.writes[since:]
                    if p == DAC)
        start = dac.find(payload[:256])
        self.assertGreaterEqual(start, 0)
        self.assertEqual(dac[start:start + samples], payload)
        self.assertEqual(dac[-1], 0x80)
        # Every tick was an NMI on the common-page handler, and the
        # interrupt is released: the vector idle, the clock stopped.
        self.assertEqual(z.nmi_count, z.rt_ticks)
        self.assertGreater(z.rt_ticks, samples)
        self.assertEqual(z.ioc_peer.rt_requests[0], (16000, 16))
        self.assertEqual(z.ioc_peer.rt_requests[-1][0], 0)
        at = common(RT_VECTOR + 1)
        self.assertEqual(z.phys[at] | (z.phys[at + 1] << 8), RT_IDLE)
        self.assertEqual(z.rt_hz, 0)


@require(built("hello"), "make BOARD=mk2 builds the programs")
class TestShortFile(Mk2ProgramCase):
    """The header read of a card file shorter than the header."""

    SHORT = 20

    def test_the_launcher_reports_the_header_error(self):
        self.assertEqual(self.image.count(BOOT_PATH + b"\0"), 1)
        at = self.image.index(BOOT_PATH + b"\0")
        path = b"/fs/ZT.EXE"
        image = bytearray(self.image)
        image[at:at + len(BOOT_PATH) + 1] = path.ljust(len(BOOT_PATH) + 1,
                                                       b"\0")
        self.image = bytes(image)
        z = self.make_cpu(True, {"ZT.EXE": program("hello")[:self.SHORT]})
        self.run_to_pattern(z, r"boot: /fs/ZT\.EXE failed \d+\n")
        # EXE_EXEC_ERR_FILESIZE (formats/include/exe.h), negated.
        self.assertIn("boot: /fs/ZT.EXE failed 57\n", self.trace(z))

    def test_the_refusal_holds_nothing(self):
        z = self.boot({"SHORT.EXE": program("hello")[:self.SHORT],
                       "HELLO.EXE": program("hello")})
        owner = self.nucleus(self.syms["_kos_page_owner"])

        def free():
            return sum(1 for i in range(SRAM_PAGES)
                       if z.phys[owner + i] == 0)

        before = free()
        fresh = self.run_line(z, "/fs/short.exe")
        self.assertIn("/fs/short.exe: invalid argument", fresh)
        self.assertEqual(free(), before)
        fresh = self.run_line(z, "/fs/hello.exe")
        self.assertIn("Hello, KonaOS!", fresh)



def other_board(data):
    """`data` with its header's board byte (offset 07h) naming the other
    board: the same format, the wrong board."""
    data = bytearray(data)
    data[7] ^= 1
    return bytes(data)


class TestBoardCheck(unittest.TestCase):
    """The header's board field: the packer sets it.  Each loader checks
    the format before the board, so the other board's format is
    KOS_EINVAL, and its own format naming the other board KOS_EBOARD."""

    def test_the_header_names_the_board(self):
        self.assertEqual(exepack.parse_header(program("hello"))["board"], 1)

    def test_foreign_format_and_board_are_refused_on_mk2(self):
        foreign = bytearray(program("hello"))
        foreign[4] = 3
        replay = Mk2ProgramReplay.open(MK2_DIR, MK2_IMAGE, MK2_MAP)
        z = replay.boot({"HELLO.EXE": bytes(foreign),
                         "WRONG.EXE": other_board(program("hello"))})
        fresh = replay.run_line(z, "/fs/hello.exe")
        self.assertIn("/fs/hello.exe: invalid argument", fresh)
        self.assertNotIn("Hello", fresh)
        fresh = replay.run_line(z, "/fs/wrong.exe")
        self.assertIn("/fs/wrong.exe: built for another board", fresh)
        self.assertNotIn("Hello", fresh)


if __name__ == "__main__":
    unittest.main()
