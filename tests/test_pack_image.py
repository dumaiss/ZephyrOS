#!/usr/bin/env python3
"""Host-side tests for the ROM image packer and layout contract.

Unit tests build synthetic Intel HEX / map inputs; integration tests check
the required native artifacts under build-mk2/ (created by `make`).
Run with: make test
"""

import json
from pathlib import Path
import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import ihx  # noqa: E402
import mapcheck  # noqa: E402
import pack_image  # noqa: E402

BUILD = Path(ROOT) / "build-mk2"
MEMORY = str(Path(ROOT) / "platform/zephyr80mk2/private/memory.inc")


def ihx_record(addr, data, rectype=0x00):
    length = len(data)
    body = bytes([length, (addr >> 8) & 0xFF, addr & 0xFF, rectype]) + bytes(data)
    checksum = (-sum(body)) & 0xFF
    return ":%s%02X" % (body.hex().upper(), checksum)


def make_ihx(segments, eof=True):
    """segments: iterable of (addr, [bytes])"""
    lines = [ihx_record(addr, data) for addr, data in segments]
    if eof:
        lines.append(":00000001FF")
    return "\n".join(lines) + "\n"


class TestCommonSymbolLedger(unittest.TestCase):
    def test_object_boundaries_prefixes_and_aliases_count_each_byte_once(self):
        with tempfile.TemporaryDirectory() as tmp:
            first = os.path.join(tmp, "first.rel")
            second = os.path.join(tmp, "second.rel")
            with open(first, "w") as handle:
                handle.write("A _COMMON size 8 flags 0 addr 0\n"
                             "S entry Def00000002\n"
                             "S alias Def00000002\n"
                             "S end Def00000008\n"
                             "A _COMMON_DATA size 4 flags 0 addr 0\n"
                             "S state Def00000000\n")
            with open(second, "w") as handle:
                handle.write("A _COMMON size 3 flags 0 addr 0\n")
            text = ("0000E000 s__COMMON\n0000000B l__COMMON\n"
                    "0000E00B s__COMMON_DATA\n00000004 l__COMMON_DATA\n"
                    + first + " [ first ]\n" + second + " [ second ]\n")
            rows = pack_image.common_symbol_ledger(text)
            self.assertEqual(sum(row["bytes"] for row in rows), 15)
            self.assertEqual([(r["address"], r["bytes"], r["symbols"])
                              for r in rows],
                             [(0xE000, 2, []), (0xE002, 6, ["alias", "entry"]),
                              (0xE008, 0, ["end"]), (0xE00B, 4, ["state"]),
                              (0xE008, 3, [])])
            with self.assertRaisesRegex(ihx.LayoutError, "sizes disagree"):
                pack_image.common_symbol_ledger(text.replace(
                    "0000000B l__COMMON", "0000000C l__COMMON"))


class MinimalImageCase:
    """A native image with one byte in each linked cold set."""
    def __init__(self):
        self.ihx = make_ihx([(0, [0xF3]), (0x30, [0xC3, 0xF0, 0xE0]),
                             (0x2000, [0xC9]), (0x6000, [0x42]),
                             (0xE0F0, [0xC9]), (0xFDFF, [0x30, 0xE1])])
        self.ihx = self.ihx.replace(':00000001FF',
            ihx_record(0, [0, 1], 4) + '\n' + ihx_record(0x6000, [0x43]) + '\n:00000001FF')
        self.map_text = ('00000030 _kos_rst30_vector\n00000033 _kos_rst30_end\n'
                         '0000E0F0 kos_syscall_entry\n0000FD00 irq_vector_page\n'
                         '0000FE00 irq_vector_guard\n0000E130 irq_ff_unexpected\n')
        self.store = b'KRFS' + bytes(12)

    def pack(self, stream=None):
        return pack_image.pack_mk2(self.ihx, self.map_text,
                                   self.store if stream is None else stream, MEMORY)[0]


class TestSyntheticPacking(unittest.TestCase):
    def setUp(self):
        self.case = MinimalImageCase()

    def test_exact_image_size(self):
        self.assertEqual(len(self.case.pack()), 0x80000)

    def test_fill_bytes(self):
        image = self.case.pack()
        for addr in (0x33, 0x100, 0x5D00, 0x8000, 0xC000, 0xFF00, 0xFFFF,
                     0x10010, 0x57FFF, 0x58000, 0x7FFFF):
            self.assertEqual(image[addr], 0xFF, hex(addr))

    def test_cold_sets_have_distinct_physical_pages(self):
        image = self.case.pack()
        self.assertEqual(image[0x6000], 0x42)
        self.assertEqual(image[0xA000], 0x43)
        self.assertEqual(image[0x16000], 0xFF)

    def test_map_symbols_parsed(self):
        syms = ihx.parse_map_symbols(self.case.map_text)
        self.assertEqual(syms['kos_syscall_entry'], 0xE0F0)
        self.assertEqual(syms['irq_vector_page'], 0xFD00)

    def test_rst30_stub_verified(self):
        self.assertEqual(self.case.pack()[0x30:0x33], b'\xC3\xF0\xE0')

    def test_rst30_stub_bad_target_rejected(self):
        self.case.ihx = self.case.ihx.replace(ihx_record(0x30, [0xC3, 0xF0, 0xE0]),
                                             ihx_record(0x30, [0xC3, 0xF1, 0xE0]))
        with self.assertRaisesRegex(ihx.LayoutError, 'RST 30h vector byte'):
            self.case.pack()

    def test_rst30_stub_wrong_vector_rejected(self):
        self.case.map_text = self.case.map_text.replace('00000030', '00000040')
        with self.assertRaisesRegex(ihx.LayoutError, 'expected 0030h'):
            self.case.pack()

    def test_broken_ff_guard_rejected(self):
        self.case.ihx = self.case.ihx.replace(ihx_record(0xFDFF, [0x30, 0xE1]),
                                             ihx_record(0xFDFF, [0x31, 0xE1]))
        with self.assertRaisesRegex(ihx.LayoutError, r'word_at\(FDFFh\)'):
            self.case.pack()


class TestRecoveryPlacement(unittest.TestCase):
    def make_stream(self, size):
        return b'KRFS' + bytes((i * 7 + 3) & 255 for i in range(size - 4))

    def test_stream_is_placed_across_windows(self):
        stream = self.make_stream(0x48000)
        image = MinimalImageCase().pack(stream)
        self.assertEqual(image[0x10000:0x58000], stream)
        for page in range(8, 0x2C):
            offset = (page - 8) * 0x2000
            self.assertEqual(image[page * 0x2000:(page + 1) * 0x2000],
                             stream[offset:offset + 0x2000])
        self.assertEqual(image[0x58000:], b'\xFF' * 0x28000)

    def test_boot_pages_are_independent_of_the_recovery_stream(self):
        case = MinimalImageCase()
        self.assertEqual(case.pack()[:0x10000],
                         case.pack(self.make_stream(0x3000))[:0x10000])

    def test_empty_or_short_stream_rejected(self):
        for stream, error in ((b'', 'empty'), (b'KRFS', 'shorter')):
            with self.subTest(stream=stream), self.assertRaisesRegex(ihx.LayoutError, error):
                MinimalImageCase().pack(stream)

    def test_capacity_excess_rejected(self):
        with self.assertRaisesRegex(ihx.LayoutError, 'capacity'):
            MinimalImageCase().pack(self.make_stream(0x48001))


class TestOutOfRegionContent(unittest.TestCase):
    def test_copy_window_content_rejected(self):
        for address in (0xA000, 0xBFFF, 0xC000, 0xDFFF):
            case = MinimalImageCase()
            case.ihx = case.ihx.replace(':00000001FF',
                ihx_record(0, [0, 0], 4) + '\n' + ihx_record(address, [0]) + '\n:00000001FF')
            with self.subTest(address=address), self.assertRaisesRegex(ihx.LayoutError, 'does not load'):
                case.pack()

    def test_missing_reset_vector_rejected(self):
        case = MinimalImageCase()
        case.ihx = case.ihx.replace(ihx_record(0, [0xF3]), '')
        with self.assertRaisesRegex(ihx.LayoutError, 'reset vector'):
            case.pack()


class TestRealArtifacts(unittest.TestCase):
    def test_artifacts_exist_and_match(self):
        image, facts = pack_image.pack_mk2((BUILD / 'konaos-mk2.ihx').read_text(),
            (BUILD / 'konaos-mk2.map').read_text(), (BUILD / 'sys/recovery.romfs').read_bytes(), MEMORY)
        self.assertEqual(image, (BUILD / 'konaos-mk2.bin').read_bytes())
        self.assertEqual(len(image), 0x80000)
        self.assertEqual(facts['romfs_first_page'], 8)
        self.assertEqual(facts['romfs_capacity'], 0x48000)

    def test_real_image_regions(self):
        image = (BUILD / 'konaos-mk2.bin').read_bytes()
        linked = ihx.parse_ihx((BUILD / 'konaos-mk2.ihx').read_text(), top=0x20000)
        for addr, byte in linked.items():
            physical = addr if addr < 0x10000 else 0xA000 + (addr - 0x16000)
            self.assertEqual(image[physical], byte, hex(addr))
        stream = (BUILD / 'sys/recovery.romfs').read_bytes()
        self.assertEqual(image[0x10000:0x10000 + len(stream)], stream)
        self.assertEqual(image[0x10000 + len(stream):], b'\xFF' * (0x70000 - len(stream)))
        self.assertEqual(image[0], 0xF3)


def native_ledger():
    return mapcheck.check_mk2((BUILD / 'konaos-mk2.map').read_text(),
        mapcheck.load_mk2_residency(str(Path(ROOT) / 'config/residency-mk2.json')),
        ROOT, str(BUILD), plan_path=str(BUILD / 'sys/modules/drivers.plan.json'))


class TestNucleusLedgers(unittest.TestCase):
    def test_ledger_lines_carry_the_driver_plan(self):
        plan = pack_image.load_driver_plan(str(BUILD / 'sys'))
        self.assertGreater(plan['nucleus']['driver_hot_bytes'], 0)
        self.assertGreater(plan['nucleus']['driver_boot_bytes'], 0)
        self.assertEqual(plan['nucleus']['driver_hot_capacity_bytes'], 0x8000)
        self.assertGreaterEqual(plan['nucleus']['driver_hot_capacity_bytes'] -
                                plan['nucleus']['driver_hot_bytes'], 360)

    def test_ledger_lines_match_the_built_image(self):
        ledger = native_ledger()
        rows = json.loads((BUILD / 'konaos-mk2.common.json').read_text())
        self.assertEqual(sum(row['bytes'] for row in rows), ledger['common_used'])
        self.assertGreaterEqual(ledger['fixed_room'], 0)
        self.assertTrue(all(room >= 0 for room in ledger['set_room']))
        self.assertEqual(ledger['nucleus_stacks'], 6)

    def test_driver_plan_loader_reads_the_build_directory(self):
        self.assertIn('iocfat.mod', pack_image.load_driver_plan(str(BUILD / 'sys'))['order'])
        self.assertIsNone(pack_image.load_driver_plan(None))


class TestCommonCeiling(unittest.TestCase):
    def test_pinned_values(self):
        self.assertEqual(pack_image.COMMON_CEILING, 3072)

    def test_common_usage_rejects_over_the_ceiling(self):
        symbols = {'s__COMMON': 0xE000, 'l__COMMON': 0x700,
                   's__COMMON_DATA': 0xE700, 'l__COMMON_DATA': 0x600}
        with self.assertRaisesRegex(ihx.LayoutError, 'ceiling'):
            pack_image.common_usage(symbols)

    def test_common_usage_accepts_at_the_ceiling(self):
        symbols = {'s__COMMON': 0xE000, 'l__COMMON': 0x600,
                   's__COMMON_DATA': 0xE600, 'l__COMMON_DATA': 0x600}
        self.assertEqual(pack_image.common_usage(symbols)[2], 3072)

    def test_production_ledger_carries_the_ceiling(self):
        ledger = native_ledger()
        self.assertEqual(ledger['common_ceiling'], 3072)
        self.assertLessEqual(ledger['common_used'], ledger['common_ceiling'])
