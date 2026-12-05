"""Executable zones on the Zephyr-80 Mk2 production image.

The ezaccept programs (tests/target/process/ezaccept*.c, ezdyn*.c,
ezlow.c), built by `make BOARD=mk2`, run from the card at the shell:

* ezaccept: a data zone and two CODE zones with three segments.  Overlay
  code doing file I/O into an open view, two CODE zones shown at once
  across nested calls with 8/16/32-bit arguments, A -> B -> A on one zone,
  the program's own pages after the calls, views of a 96 KiB object past
  64 KiB (unaligned, tail, replace) read by overlay code, a card read
  straddling a view's end, a child exec from overlay code, refusals, and
  timer events during veneer calls whose handler leaves a view open.
  Exit gives back every page, view and activation.
* ezaccept deep: 17 nested veneer calls; the fatal exit (KOS_EFAULT) runs
  no target and leaves no activation, view or page behind.
* ezdyn: a data-only CODE segment (DATASEGS= naming a CODE zone):
  permanent code ENTERs its view, reads its image and zeroed storage,
  writes it, LEAVEs, and reads it back by view and by handle; exit gives
  back every page, view and activation.
* ezlow: the 16/40/8 layout (stack top 4000h, a 40 KiB data zone): a
  view of a 40 KiB object, a card read into it and timer events; the
  replay measures the lowest stack pointer.
* The Mk2 SDK and every Mk2 link carry none of the far-window interface
  (the Zephyr-80 one).

The kernel transitions themselves (every instruction under NMI, IRQ and
event delivery, the refusal table, pool exhaustion) are
tests/test_mk2_transitions.py and tests/test_mk2_processes.py.
"""

import os
import re
import subprocess
import sys
import tarfile
import tempfile
import shutil
import unittest
from tests.required import require

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from test_mk2_programs import (BUDGET, MK2_DIR, ROOT, SDK_NAME,  # noqa: E402
                               SDK_TARBALL, USER, Mk2ProgramCase, built,
                               exepack, program)
from z80sim import read_symbols  # noqa: E402

# The card file both programs read: byte i is i & FFh.
EZ_BIN = bytes(i & 0xFF for i in range(0x4000))

EZACCEPT_ROWS = ("tokens-a", "tokens-b", "tokens-c", "view", "overlay-io",
                 "nested", "zones", "aba", "own", "large", "straddle",
                 "child", "refusals", "events-setup", "events")
EZDYN_ROWS = ("info", "enter", "image", "leave", "write", "leave again",
              "handle")
EZLOW_ROWS = ("layout", "view", "read", "events-setup", "events")

# Zephyr-80 only (docs/abi.md 8.3): names no Mk2 SDK header, library
# member or link may carry.
RETIRED = ("xmap", "aperture_open", "aperture_close", "segmap", "farcall",
           "farmap", "farunmap", "KOS_XMEM_FLAG_MAPPABLE",
           "KOS_XMEM_APERTURE_BASE", "KOS_XMEM_APERTURE_SIZE",
           "KOS_XMEM_MAX_MAPPABLE", "KOS_SYSCALL_XMEM_MAP",
           "KOS_SYSCALL_SEG_MAP", "KOS_SEG_KIND_FAR_CODE", "KOS_RT_EFARMAP",
           "kos_xmem_map_args", "kos_seg_map_args")
RETIRED_SYMBOLS = re.compile(
    r"\b_?(xmap|aperture_open|aperture_close|segmap|farcall|farmap|"
    r"farunmap|kos_far_\w+|kos_dat_home|kos_xmem_map|kos_seg_map)\b")


@require(built("ezaccept", "ezlow"),
                     "make BOARD=mk2 builds the ezaccept programs")
class TestExecZones(Mk2ProgramCase):
    def pools(self, z):
        views = self.nucleus(self.syms["_kos_views"])
        acts = self.nucleus(self.syms["_kos_acts"])
        return ([z.phys[views + 13 * i] & 0x87 for i in range(16)],
                [z.phys[acts + 4 * i] & 7 for i in range(16)])

    def test_the_zone_layout(self):
        header = exepack.parse_header(program("ezaccept"))
        self.assertEqual(header["zones"][:3], (
            exepack.zone_byte(1, 2, exepack.ZONE_USE_DATA),
            exepack.zone_byte(3, 1, exepack.ZONE_USE_CODE),
            exepack.zone_byte(4, 2, exepack.ZONE_USE_CODE)))
        syms = read_symbols(os.path.join(USER, "ezaccept", "ezaccept.map"))
        # ova, ovb at 8000h (zone exa), ovc at 6000h (zone exb); the
        # permanent runs and the BSS stay out of every zone.
        self.assertEqual(syms["s__XSEG1"], 0x8000)
        self.assertEqual(syms["s__XSEG2"], 0x8000)
        self.assertEqual(syms["s__XSEG3"], 0x6000)
        for area in ("_CODE", "_DATA"):
            lo = syms["s_" + area]
            hi = lo + syms["l_" + area]
            self.assertFalse(lo < 0xC000 and hi > 0x2000, (area, lo, hi))

    def test_ezaccept_every_case(self):
        z = self.boot({"EZACCEPT.EXE": program("ezaccept"),
                       "EZ.BIN": EZ_BIN})
        self.idle(z)
        free = self.free_pages(z)
        before = self.pools(z)
        fresh = self.run_line(z, "/fs/ezaccept.exe", limit=BUDGET)
        self.assertNotIn("FAIL", fresh)
        for row in EZACCEPT_ROWS:
            self.assertIn("ezaccept: %s OK" % row, fresh, row)
        self.assertIn("ezaccept: child", fresh)
        self.assertIn("ezaccept: PASS", fresh)
        self.assertEqual(self.status(fresh), 0, fresh)
        self.assertEqual(self.free_pages(z), free)
        self.assertEqual(self.pools(z), before)

    def test_a_veneer_past_the_frame_stack_is_the_fatal_exit(self):
        z = self.boot({"EZACCEPT.EXE": program("ezaccept"),
                       "EZ.BIN": EZ_BIN})
        self.idle(z)
        free = self.free_pages(z)
        before = self.pools(z)
        fresh = self.run_line(z, "/fs/ezaccept.exe deep", limit=BUDGET)
        self.assertNotIn("deep returned", fresh)
        self.assertEqual(self.status(fresh), 12, fresh)   # KOS_EFAULT
        self.assertEqual(self.free_pages(z), free)
        self.assertEqual(self.pools(z), before)
        # The shell runs on.
        self.assertIn("ezaccept: PASS",
                      self.run_line(z, "/fs/ezaccept.exe", limit=BUDGET))

    @require(built("ezdyn"), "make BOARD=mk2 builds ezdyn")
    def test_a_data_only_segment_is_entered_by_permanent_code(self):
        header = exepack.parse_header(program("ezdyn"))
        self.assertEqual(header["zones"][0],
                         exepack.zone_byte(4, 2, exepack.ZONE_USE_CODE))
        z = self.boot({"EZDYN.EXE": program("ezdyn")})
        self.idle(z)
        free = self.free_pages(z)
        before = self.pools(z)
        out = self.run_line(z, "/fs/ezdyn.exe", limit=BUDGET)
        self.assertNotIn("FAIL", out)
        for row in EZDYN_ROWS:
            self.assertIn("ezdyn: %s OK" % row, out, row)
        self.assertIn("ezdyn: PASS", out)
        self.assertEqual(self.status(out), 0, out)
        self.assertEqual(self.free_pages(z), free)
        self.assertEqual(self.pools(z), before)

    def test_the_low_stack_layout(self):
        data = program("ezlow")
        header = exepack.parse_header(data)
        self.assertEqual(header["stack_top"], 0x4000)
        self.assertEqual(header["zones"][0],
                         exepack.zone_byte(2, 5, exepack.ZONE_USE_DATA))
        z = self.boot({"EZLOW.EXE": data, "EZ.BIN": EZ_BIN})
        self.idle(z)
        shell = z.mapper.entries[8]
        low = [0x4000]
        ran = [False]

        def tick(_step):
            mine = z.mapper.entries[8] != shell
            if mine and z.sp < 0x4000 and z.mapper.dat_bank == 1:
                low[0] = min(low[0], z.sp)
                ran[0] = True
            # Done once the shell runs again after the program did.
            return ran[0] and not mine

        since = len(z.glyphs)
        z.hid.hid_queue.extend(b"/fs/ezlow.exe\r")
        self.drive(z, BUDGET, tick=tick, every=1,
                   watch={0x0000}, hook=lambda _s: None)
        self.run_to_pattern(z, r"\n/> $", limit=BUDGET, since=since)
        fresh = self.trace(z, since)
        self.assertNotIn("FAIL", fresh)
        for row in EZLOW_ROWS:
            self.assertIn("ezlow: %s OK" % row, fresh, row)
        self.assertIn("ezlow: PASS", fresh)
        used = 0x4000 - low[0]
        sys.stderr.write("\nezlow stack: lowest SP %04Xh, %d of 512 bytes\n"
                         % (low[0], used))
        self.assertGreater(used, 0)
        self.assertLess(used, 512)


def crc16(data, value=0xFFFF):
    """DonkeyKongKos's CRC-16/CCITT (main.c crc16_ccitt)."""
    for byte in data:
        value ^= byte << 8
        for _ in range(8):
            value = ((value << 1) ^ 0x1021 if value & 0x8000
                     else value << 1) & 0xFFFF
    return value


def stand_in_bios():
    """8 KiB of zeros whose last two bytes give the supported BIOS's CRC
    (5351h), so the program goes on to the cartridge."""
    head = crc16(bytes(0x2000 - 2))
    for last in range(0x10000):
        tail = bytes((last >> 8, last & 0xFF))
        if crc16(tail, head) == 0x5351:
            return bytes(0x2000 - 2) + tail
    raise AssertionError("no stand-in BIOS")


DKKOS = os.path.join(ROOT, "UserSoftware", "DonkeyKong", "build", "user",
                     "dkkos.exe")


@require(os.path.isfile(DKKOS),
                     "make -C UserSoftware/DonkeyKong BOARD=mk2 builds dkkos")
class TestDonkeyKongCartridge(Mk2ProgramCase):
    """DonkeyKongKos's cartridge at 8000h-BFFFh is one view of the
    cartridge object in its data zone `cart`: with stand-in ROM images
    (the real ones are not in the tree) the program loads the cartridge,
    shows it and checks its revision over 8000h, refusing the stand-in."""

    def test_the_cartridge_is_shown_in_its_zone(self):
        with open(DKKOS, "rb") as handle:
            data = handle.read()
        self.assertEqual(exepack.parse_header(data)["zones"][0],
                         exepack.zone_byte(4, 2, exepack.ZONE_USE_DATA))
        cart = bytes((i * 13 + 7) & 0xFF for i in range(0x4000))
        z = self.boot({"DKKOS.EXE": data, "DK.ROM": cart,
                       "COLECO.ROM": stand_in_bios()})
        self.idle(z)
        free = self.free_pages(z)
        shell = z.mapper.entries[8]
        shown = []
        syms = read_symbols(os.path.join(os.path.dirname(DKKOS), "dkkos",
                                         "dkkos.map"))
        since = len(z.glyphs)
        z.hid.hid_queue.extend(b"/fs/dkkos.exe /fs/dk.rom /fs/coleco.rom\r")

        back = []

        def at_open(_step):
            # vopen's entry, then its return: the zone shows the view.
            if z.mapper.entries[8] == shell:
                return None
            if z.pc == syms["_vopen"]:
                back.append(z.rd(z.sp) | (z.rd(z.sp + 1) << 8))
                return {back[0]}
            shown.append(bytes(z.rd(0x8000 + i) for i in range(16)))
            return True

        self.assertIsNotNone(self.drive(z, BUDGET, watch={syms["_vopen"]},
                                        hook=at_open))
        self.run_to_pattern(z, r"\n/> $", limit=BUDGET, since=since)
        fresh = self.trace(z, since)
        self.assertEqual(shown, [cart[:16]])
        self.assertIn("DK.ROM is not the supported 16 KiB revision", fresh)
        self.assertNotIn("cannot show", fresh)
        self.assertEqual(self.free_pages(z), free)


class TestRetirement(unittest.TestCase):
    """The Mk2 interface carries one mapping model: no far window."""

    @require(os.path.isfile(SDK_TARBALL),
                         "make sdk BOARD=mk2 builds the Mk2 SDK")
    def test_the_mk2_sdk_has_no_far_window(self):
        tmp = tempfile.mkdtemp(prefix="kos-ez-sdk-")
        self.addCleanup(shutil.rmtree, tmp)
        with tarfile.open(SDK_TARBALL) as tar:
            tar.extractall(tmp, filter="data")
        sdk = os.path.join(tmp, SDK_NAME)
        source = os.path.join(tmp, "all.c")
        with open(source, "w") as handle:
            handle.write('#include "kos.h"\n#include "kos/seg.h"\n'
                         '#include "kos/xmem.h"\n')
        text = subprocess.run(
            ["sdcc", "-mz80", "-E", "--nostdinc", "-DKOS_BOARD_MK2=1",
             "-I", os.path.join(sdk, "include", "abi"),
             "-I", os.path.join(sdk, "include"), source],
            check=True, capture_output=True, text=True).stdout
        text = "\n".join(line for line in text.splitlines()
                         if not line.startswith("#"))
        for name in RETIRED:
            self.assertNotRegex(text, r"\b%s\b" % name, name)
        for name in ("vopen", "vclose", "vreplace", "xview", "seginfo"):
            self.assertRegex(text, r"\b%s\b" % name, name)
        libkos = os.path.join(sdk, "lib", "libkos.lib")
        with open(libkos, "rb") as handle:
            symbols = re.findall(rb"^S (\S+) Def", handle.read(), re.M)
        names = [s.decode() for s in symbols]
        self.assertEqual([n for n in names if RETIRED_SYMBOLS.search(n)], [])
        self.assertIn("_vreplace", names)
        self.assertIn("kos_seg_start", names)

    @require(os.path.isdir(USER), "make BOARD=mk2 builds")
    def test_no_mk2_link_names_the_far_window(self):
        maps = [os.path.join(ROOT, MK2_DIR, "konaos-mk2.map")]
        for name in sorted(os.listdir(USER)):
            path = os.path.join(USER, name, name + ".map")
            if os.path.isfile(path):
                maps.append(path)
        self.assertGreater(len(maps), 10)
        for path in maps:
            with open(path) as handle:
                found = RETIRED_SYMBOLS.findall(handle.read())
            self.assertEqual(found, [], path)


if __name__ == "__main__":
    unittest.main()
