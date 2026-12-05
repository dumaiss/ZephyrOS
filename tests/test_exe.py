#!/usr/bin/env python3
"""Native EXE host tooling: format/header parity, exact validator boundaries,
linked image/CODE/DATA packing, real CLI diagnostics and built artifact identity.
Required production and acceptance artifacts are built before discovery.
"""
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
import shutil

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "tests", "subsys"))

import exemanifest  # noqa: E402
import exepack  # noqa: E402
import gen_exe_fixtures as gen_fixtures  # noqa: E402
import mapcheck  # noqa: E402
import romfspack  # noqa: E402
import systemgen  # noqa: E402
from maptools import evaluate, parse_c_header  # noqa: E402

EXE_H = os.path.join(ROOT, "formats", "include", "exe.h")
EXETEST_JSON = os.path.join(ROOT, "build-mk2", "sys", "user", "exetest",
                             "exetest.json")
PROCESS_SYSTEM = os.path.join(ROOT, "systems", "process.json")
EXE2_SYSTEM = os.path.join(ROOT, "systems", "exe2.json")
EXEPACK = os.path.join(ROOT, "tools", "exepack.py")


class TestExeConstantParity(unittest.TestCase):
    def setUp(self):
        self.env = parse_c_header(EXE_H)

    def test_result_codes_match(self):
        for name, value in exepack.RESULT_CODES:
            self.assertIn(name, self.env,
                          "%s missing from exe.h" % name)
            self.assertEqual(evaluate(self.env[name], self.env), value,
                             "%s mismatch between exe.h and exepack.py"
                             % name)

    def test_format_constants_match(self):
        expected = {
            "EXE_FLAG_NONE": exepack.FLAGS_NONE,
            "EXE_SEGMENT_ENTRY_SIZE": exepack.SEGMENT_ENTRY_SIZE,
            "EXE_LOAD_BASE": exepack.LOAD_BASE,
            "EXE_STACK_TOP": exepack.STACK_TOP,
            "EXE_MIN_STACK_SIZE": exepack.MIN_STACK_SIZE,
            "EXE_MAX_SEGMENTS": exepack.MAX_SEGMENTS,
            "EXE_SEG_SLOT_SIZE": exepack.SEG_SLOT_SIZE,
            "EXE_SEG_KIND_DATA": exepack.KIND_DATA,
            "EXE_ZONES_MAX": exepack.ZONES_MAX,
            "EXE_ZONE_USE_DATA": exepack.ZONE_USE_DATA,
            "EXE_ZONE_USE_CODE": exepack.ZONE_USE_CODE,
            "EXE_MK2_FORMAT_VERSION": exepack.MK2_FORMAT_VERSION,
            "EXE_MK2_ABI_VERSION": exepack.MK2_ABI_VERSION,
            "EXE_MK2_HEADER_SIZE": exepack.MK2_HEADER_SIZE,
            "EXE_SEG_KIND_CODE": exepack.KIND_CODE,
            "EXE_SEG_MAX_BYTES": exepack.SEG_MAX_BYTES,
            "EXE_MAX_SEGMENT_PAGES": exepack.MAX_SEGMENT_PAGES,
        }
        for name, value in expected.items():
            self.assertEqual(evaluate(self.env[name], self.env), value,
                             "%s mismatch between exe.h and exepack.py"
                             % name)
        # Magic characters spelled out as C char literals.
        text = Path(EXE_H).read_text()
        for index, char in enumerate("KEX2"):
            self.assertIn("#define EXE_MAGIC_%d '%s'" % (index, char), text)


class TestFixtureBoundaries(unittest.TestCase):

    def test_every_mk2_fixture_matches_its_declared_boundary(self):
        """The Mk2 set: each container's refusal on the Mk2 loader (the
        target side runs in tests/test_mk2_processes.py), and the Mk2
        format refused by the Zephyr-80 loader before its board."""
        names = set()
        for fixture in gen_fixtures.build_mk2_fixtures():
            names.add(fixture["name"])
            with self.subTest(name=fixture["name"]):
                if fixture["code"] is None:
                    exepack.validate_image(fixture["data"], "mk2")
                else:
                    with self.assertRaises(exepack.ExeError) as caught:
                        exepack.validate_image(fixture["data"], "mk2")
                    self.assertEqual(caught.exception.code, fixture["code"])
        self.assertEqual(len(names), 47)

    def test_one_change_makes_each_row_fixture_valid(self):
        """The row fixtures break one property of the valid layout: the
        valid container is that layout."""
        zones = gen_fixtures.build_mk2_fixtures()[0]
        self.assertEqual(zones["name"], "mk2-zones.exe")
        fields, _geo = exepack.validate_image(zones["data"], "mk2")
        self.assertEqual(fields["zones"], gen_fixtures.MK2_ZONES)
        self.assertEqual([(r["kind"], r["zone"], r["link_base"])
                          for r in fields["rows"]],
                         [(3, 1, 0x2000), (3, 2, 0x8000), (3, 1, 0x2000),
                          (2, 3, 0xA000), (2, 0, 0)])
        self.assertEqual(fields["total_segment_pages"], 8)

    def test_fixture_generation_is_deterministic(self):
        first = gen_fixtures.build_mk2_fixtures()
        second = gen_fixtures.build_mk2_fixtures()
        self.assertEqual([f["data"] for f in first],
                         [f["data"] for f in second])
        self.assertEqual([f["data"] for f in
                          gen_fixtures.build_mk2_fixtures()],
                         [f["data"] for f in
                          gen_fixtures.build_mk2_fixtures()])

    def test_fixture_set_matches_the_system_file(self):
        with tempfile.TemporaryDirectory(prefix="kos-native-fixtures-") as tmp:
            self.assertEqual(gen_fixtures.main([tmp]), 0)
            for fixture in gen_fixtures.build_mk2_fixtures():
                self.assertEqual(Path(tmp, fixture["name"]).read_bytes(), fixture["data"])
                self.assertEqual(systemgen.store_type(fixture["name"]), "EXE")
            self.assertEqual(systemgen.store_type("wrong-type.dat"), "DATA")
            corrupt = Path(tmp, "exe-bad-magic.exe").read_bytes()
            with self.assertRaises(exepack.ExeError) as caught:
                exepack.validate_image(corrupt, "mk2")
            self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_MAGIC")
            self.assertIn("exe-bad-magic.exe", json.loads(Path(ROOT, "systems/boot-corrupt.json").read_text())["store"])


def ihx_record(addr, data):
    length = len(data)
    body = bytes([length, (addr >> 8) & 0xFF, addr & 0xFF, 0x00]) + bytes(data)
    checksum = (-sum(body)) & 0xFF
    return ":%s%02X" % (body.hex().upper(), checksum)


class SyntheticProgram:
    """A controlled linked program plus manifest, packed on demand."""

    def __init__(self):
        self.tmp = tempfile.mkdtemp(prefix="kosexe-")
        self.image_size = 0x20
        self.bss_size = 0x20
        self.stack_size = 0x10
        self.mem = {0x100: 0xC9, 0x101: 0x00, 0x102: 0xAA}
        self.symbols = {
            "zt_entry": 0x0100,
            "s__CODE": 0x0100,
            "l__CODE": 3,
            "s__DATA": 0x0120,
            "l__DATA": 0x08,
            "l__INITIALIZER": 0,
            "l__INITIALIZED": 0,
            "kos_runtime_scratch": 0x0120,
        }

    def write_manifest(self, mem=None, symbols=None, segments=None,
                       **manifest_overrides):
        mem = dict(self.mem if mem is None else mem)
        symbols = dict(self.symbols if symbols is None else symbols)
        ihx_lines = []
        for addr, value in sorted(mem.items()):
            values = value if isinstance(value, (list, tuple)) else [value]
            for byte in values:
                ihx_lines.append(ihx_record(addr, [byte]))
        ihx_lines.append(":00000001FF")
        with open(os.path.join(self.tmp, "prog.ihx"), "w") as fh:
            fh.write("\n".join(ihx_lines) + "\n")
        with open(os.path.join(self.tmp, "prog.map"), "w") as fh:
            for name, addr in sorted(symbols.items()):
                fh.write("     %08X  %-32s fixture\n" % (addr, name))
        manifest = {
            "format": "exe-v2",
            "name": "prog.exe",
            "input": "prog.ihx",
            "map": "prog.map",
            "entry": "zt_entry",
            "entry_offset": 0,
            "image_size": self.image_size,
            "bss_size": self.bss_size,
            "stack_size": self.stack_size,
            "stack_top": 0xE000,
            "scratch": {"symbol": "kos_runtime_scratch", "size": 8},
        }
        if segments is not None:
            manifest["segments"] = segments
        manifest.update(manifest_overrides)
        manifest_path = os.path.join(self.tmp, "prog.json")
        with open(manifest_path, "w") as fh:
            json.dump(manifest, fh)
        return manifest_path

    def write_payload(self, name, data):
        path = os.path.join(self.tmp, name)
        with open(path, "wb") as fh:
            fh.write(data)
        return path

    def pack(self, **kw):
        manifest_path = self.write_manifest(**kw)
        out_path = os.path.join(self.tmp, "prog.exe")
        result = exepack.pack(manifest_path, out_path, board="mk2")
        return out_path, result


class TestSyntheticPacking(unittest.TestCase):
    """Packing behavior on controlled linked inputs."""

    def setUp(self):
        self.program = SyntheticProgram()
        self.addCleanup(shutil.rmtree, self.program.tmp, ignore_errors=True)

    def test_valid_pack_produces_the_header_and_image(self):
        out_path, result = self.program.pack()
        data = Path(out_path).read_bytes()
        fields, geo = exepack.validate_image(data, "mk2")
        self.assertEqual(fields["image_size"], self.program.image_size)
        self.assertEqual(fields["bss_size"], self.program.bss_size)
        self.assertEqual(fields["stack_size"], self.program.stack_size)
        self.assertEqual(fields["segment_count"], 0)
        self.assertEqual(fields["total_segment_pages"], 0)
        self.assertEqual(fields["primary_payload_offset"],
                         exepack.MK2_HEADER_SIZE)
        self.assertEqual(fields["segment_table_offset"],
                         exepack.MK2_HEADER_SIZE + self.program.image_size)
        self.assertEqual(geo["entry"], 0x0100)
        self.assertEqual(data[40:43], bytes((0xC9, 0x00, 0xAA)))
        self.assertEqual(len(data), 40 + self.program.image_size)
        self.assertEqual(result["sha256"], hashlib.sha256(data).hexdigest())

    def test_pack_is_byte_and_report_deterministic(self):
        out_a, _ = self.program.pack()
        out_b, _ = self.program.pack()
        self.assertEqual(Path(out_a).read_bytes(), Path(out_b).read_bytes())
        report_a = os.path.join(self.program.tmp, "a.report.json")
        report_b = os.path.join(self.program.tmp, "b.report.json")
        manifest = self.program.write_manifest()
        exepack.pack(manifest, out_a, board="mk2", report_path=report_a)
        exepack.pack(manifest, out_b, board="mk2", report_path=report_b)
        self.assertEqual(Path(report_a).read_bytes(),
                         Path(report_b).read_bytes())

    def test_content_outside_declared_image_rejected(self):
        mem = dict(self.program.mem)
        mem[0x100 + self.program.image_size] = 0x55
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(mem=mem)
        self.assertIn("outside the declared image", str(caught.exception))

    def test_entry_mismatch_rejected(self):
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(entry_offset=1)
        self.assertIn("declared offset", str(caught.exception))

    def test_bss_base_mismatch_rejected(self):
        symbols = dict(self.program.symbols)
        symbols["s__DATA"] = 0x0130
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(symbols=symbols)
        self.assertIn("BSS base", str(caught.exception))

    def test_bss_overflow_rejected(self):
        symbols = dict(self.program.symbols)
        symbols["l__DATA"] = self.program.bss_size + 1
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(symbols=symbols)
        self.assertIn("bss_size", str(caught.exception))

    def test_initialized_data_rejected(self):
        symbols = dict(self.program.symbols)
        symbols["l__INITIALIZER"] = 4
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(symbols=symbols)
        self.assertIn("initialized writable data", str(caught.exception))

    def test_scratch_outside_window_rejected(self):
        symbols = dict(self.program.symbols)
        symbols["kos_runtime_scratch"] = 0x2000
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(symbols=symbols)
        self.assertIn("argument window", str(caught.exception))

    def test_declared_geometry_rejected(self):
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(stack_top=0xE002)
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_STACK")

    def test_unknown_and_missing_manifest_keys_rejected(self):
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(mystery=1)
        self.assertIn("unknown manifest keys", str(caught.exception))
        manifest_path = self.program.write_manifest()
        manifest = json.loads(Path(manifest_path).read_text())
        del manifest["bss_size"]
        with open(manifest_path, "w") as fh:
            json.dump(manifest, fh)
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.pack(manifest_path,
                         os.path.join(self.program.tmp, "out.exe"), board="mk2")
        self.assertIn("missing 'bss_size'", str(caught.exception))


def zoned(*zones, **overrides):
    """Header fields of a Mk2 (format 4) program with the given zone
    bytes."""
    fields = exepack.base_fields_mk2()
    fields["zones"] = tuple(zones) + (0,) * (4 - len(zones))
    fields.update(overrides)
    return fields


CODE, DATA = exepack.ZONE_USE_CODE, exepack.ZONE_USE_DATA


class TestZones(unittest.TestCase):
    """The Mk2 header's zone bytes and its zone, stack and entry checks
    (formats/include/exe.h, kernel/process/exec.c); the loader's own
    refusals run on the Mk2 processes image (tests/test_mk2_processes.py,
    the build_mk2_fixtures set)."""

    def code(self, fields):
        return exepack.validate_fields(fields, fields["file_size"], "mk2")

    def test_a_zone_byte_is_first_count_use(self):
        self.assertEqual(exepack.zone_byte(2, 3), 0x5A)
        self.assertEqual(exepack.zone_byte(6, 1), 0x4E)
        self.assertEqual(exepack.zone_byte(4, 2, CODE), 0x94)
        # Pages 1..5 of either use: page 6 holds the stack (test_z3).
        for use in (DATA, CODE):
            for first in range(1, 6):
                for count in range(1, 7 - first):
                    fields = zoned(exepack.zone_byte(first, count, use))
                    self.assertIsNone(self.code(fields),
                                      (use, first, count))

    def test_four_disjoint_zones_and_no_zone_pass(self):
        self.assertIsNone(self.code(zoned()))
        fields = zoned(*(exepack.zone_byte(page, 1, CODE if page & 1
                                           else DATA)
                         for page in (1, 2, 4, 5)))
        self.assertIsNone(self.code(fields))
        # Ids may be sparse: a zero byte is no zone.
        self.assertIsNone(self.code(zoned(0, exepack.zone_byte(1, 5))))

    def test_each_byte_is_a_data_or_code_zone_inside_pages_1_to_6(self):
        for byte in (
                exepack.zone_byte(1, 1, 0),      # use 00 with a page run
                exepack.zone_byte(1, 1, 3),      # invalid use
                exepack.zone_byte(0, 1),         # page 0
                exepack.zone_byte(7, 1, CODE),   # page 7
                exepack.zone_byte(1, 0),         # no pages
                exepack.zone_byte(1, 7),         # reaches page 7
                exepack.zone_byte(6, 2, CODE),
                exepack.zone_byte(4, 4),
                0x40, 0x80,                      # page 0, none
                0x07, 0x38):                     # no use
            self.assertEqual(self.code(zoned(byte)), "EXE_EXEC_ERR_ZONE",
                             hex(byte))

    def test_zones_are_pairwise_disjoint_whatever_their_use(self):
        for pair in ((exepack.zone_byte(1, 3), exepack.zone_byte(3, 2)),
                     (exepack.zone_byte(2, 1, CODE),
                      exepack.zone_byte(2, 1)),
                     (exepack.zone_byte(5, 1, CODE),
                      exepack.zone_byte(1, 5, CODE))):
            self.assertEqual(self.code(zoned(*pair)), "EXE_EXEC_ERR_ZONE",
                             pair)
        # Touching is not overlapping.
        self.assertIsNone(self.code(zoned(exepack.zone_byte(1, 2, CODE),
                                          exepack.zone_byte(3, 3))))

    def test_no_zone_page_holds_a_stack_byte(self):
        # The stack [top - size, top): below E000h it reaches page 6 from
        # 2 bytes, page 5 from 2001h bytes; with its top lower it may lie
        # under zones, which may then hold page 6.
        for top, size, pages, bad in (
                (0xE000, 2, 6, True), (0xE000, 2, 5, False),
                (0xE000, 0x2001, 5, True), (0xE000, 0x4000, 4, False),
                (0xE000, 0x4001, 4, True), (0xE000, 0xB000, 1, True),
                (0x4000, 0x100, 6, False), (0x4000, 0x100, 1, True),
                (0x4000, 0x2000, 1, True), (0x4000, 0x1F00, 2, False),
                (0x4001, 0x100, 2, True), (0x2000, 0x100, 1, False)):
            fields = zoned(exepack.zone_byte(pages, 1), stack_top=top,
                           stack_size=size)
            self.assertEqual(self.code(fields),
                             "EXE_EXEC_ERR_ZONE" if bad else None,
                             (hex(top), size, pages))

    def test_the_entry_is_on_no_zone_page(self):
        image = 0x2100
        for entry, zone, code in ((0x1EFF, exepack.zone_byte(1, 2, CODE),
                                   None),
                                  (0x1F00, exepack.zone_byte(1, 2, CODE),
                                   "EXE_EXEC_ERR_ENTRY"),
                                  (0x1F00, exepack.zone_byte(1, 1),
                                   "EXE_EXEC_ERR_ENTRY"),
                                  (0x1F00, exepack.zone_byte(2, 1), None)):
            fields = zoned(zone, image_size=image, entry_offset=entry,
                           segment_table_offset=40 + image,
                           file_size=40 + image)
            self.assertEqual(self.code(fields), code, (hex(entry), zone))

    def test_the_stack_bounds_come_before_the_zones(self):
        for overrides, code in (
                ({"stack_top": 0xE001}, "EXE_EXEC_ERR_STACK"),
                ({"stack_top": 0x10, "stack_size": 0x20},
                 "EXE_EXEC_ERR_COLLISION"),
                ({"stack_top": 0x0180, "stack_size": 0x100},
                 "EXE_EXEC_ERR_COLLISION"),
                ({"stack_top": 0x0203, "stack_size": 0x100},
                 "EXE_EXEC_ERR_IMAGE_END"),
                ({"stack_top": 0x0207, "stack_size": 0x100},
                 "EXE_EXEC_ERR_BSS_END"),
                ({"stack_top": 0x0208, "stack_size": 0x100}, None)):
            fields = zoned(exepack.zone_byte(0, 1), **overrides)
            if code is None:
                code = "EXE_EXEC_ERR_ZONE"      # then the zone byte
            self.assertEqual(self.code(fields), code, overrides)


    def test_format_and_board_are_checked_in_order(self):
        native = exepack.base_fields_mk2()
        self.assertIsNone(exepack.validate_fields(native, native["file_size"], "mk2"))
        other = dict(native, board=0)
        self.assertEqual(exepack.validate_fields(other, other["file_size"], "mk2"), "EXE_EXEC_ERR_BOARD")
        foreign = dict(other, format_version=3)
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.validate_image(exepack.build_header(foreign) + bytes(4), "mk2")
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_FORMAT")

    def test_the_header_carries_zones_at_20h_and_the_stack_top_at_24h(self):
        header = exepack.build_header(zoned(0x5A, 0, 0x4E, 0x94,
                                            stack_top=0x4000))
        self.assertEqual(len(header), 40)
        self.assertEqual(header[0x20:0x28],
                         bytes((0x5A, 0, 0x4E, 0x94, 0x00, 0x40, 0, 0)))
        fields = exepack.parse_header(header + bytes(4))
        self.assertEqual((fields["zones"], fields["stack_top"],
                          fields["reserved"]),
                         ((0x5A, 0, 0x4E, 0x94), 0x4000, 0))
        self.assertEqual(exepack.geometry(fields)["stack_base"],
                         0x4000 - fields["stack_size"])
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.parse_header(header[:39])
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_FILESIZE")


class TestZonePacking(unittest.TestCase):
    """The manifest's `zones`: declared, encoded, gated by board."""

    ZONES = [{"id": 1, "name": "story", "first": 2, "pages": 3,
              "use": "data"},
             {"id": 2, "name": "work", "first": 5, "pages": 1,
              "use": "data"}]

    def setUp(self):
        self.program = SyntheticProgram()
        self.addCleanup(shutil.rmtree, self.program.tmp, ignore_errors=True)

    def pack(self, board="mk2", **kw):
        manifest = self.program.write_manifest(**kw)
        out = os.path.join(self.program.tmp, "prog.exe")
        return out, exepack.pack(manifest, out, board=board)

    def test_declared_zones_become_header_bytes(self):
        out, result = self.pack(zones=self.ZONES)
        with open(out, "rb") as fh:
            data = fh.read()
        fields, _geo = exepack.validate_image(data, "mk2")
        self.assertEqual(data[0x20:0x24], bytes((0x5A, 0x4D, 0, 0)))
        self.assertEqual(fields["zones"], (0x5A, 0x4D, 0, 0))
        self.assertEqual(fields["board"], exepack.BOARDS["mk2"])
        self.assertEqual(result["zones"], self.ZONES)
        self.assertIn("zones 2+3/data 5+1/data - -", exepack.dump(out))

    def test_no_declaration_is_four_zero_bytes(self):
        out, _result = self.pack()
        with open(out, "rb") as fh:
            self.assertEqual(fh.read()[0x20:0x24], bytes(4))


    def test_each_check_refuses_before_a_file_is_written(self):
        def zone(first, pages, ident=1, **kw):
            row = {"id": ident, "name": "z%d" % ident, "first": first,
                   "pages": pages, "use": "data"}
            row.update(kw)
            return row

        cases = {
            "Z1 page 0": [zone(0, 1)],
            "Z1 past page 6": [zone(5, 3)],
            "Z1 empty": [zone(1, 0)],
            "Z1 unencodable": [zone(9, 1)],
            "Z1 use": [zone(1, 1, use="exec")],
            "five zones": [zone(1, 1, i + 1) for i in range(5)],
            "Z2": [zone(1, 3), zone(3, 1, 2)],
        }
        for label, zones in cases.items():
            with self.assertRaises(exepack.ExeError, msg=label) as caught:
                self.pack(zones=zones)
            self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_ZONE",
                             label)
            self.assertFalse(os.path.exists(
                os.path.join(self.program.tmp, "prog.exe")), label)
        # Z3: a 24 KiB stack holds page 4.
        with self.assertRaises(exepack.ExeError) as caught:
            self.pack(zones=[zone(4, 1)], stack_size=0x6000)
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_ZONE")

    def test_malformed_declarations_are_argument_errors(self):
        for zones in ("story", [3], [{"id": 2, "name": "a", "first": 1,
                                       "pages": 1, "use": "data"}],
                      [{"id": 1, "name": "Story", "first": 1, "pages": 1,
                        "use": "data"}],
                      [{"id": 1, "name": "toolongname", "first": 1,
                        "pages": 1, "use": "data"}],
                      [{"id": 1, "name": "a", "first": 1, "pages": 1}]):
            with self.assertRaises(exepack.ExeError) as caught:
                self.pack(zones=zones)
            self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_ARG",
                             zones)


class TestZoneLinkRule(unittest.TestCase):
    """No linked area, linked byte, syscall scratch or stack byte in a
    zone page: the packer refuses, naming the zone and what lies in it."""

    def setUp(self):
        self.program = SyntheticProgram()
        self.addCleanup(shutil.rmtree, self.program.tmp, ignore_errors=True)

    def refusal(self, zones, **kw):
        manifest = self.program.write_manifest(
            zones=exepack.parse_zones(zones), **kw)
        out = os.path.join(self.program.tmp, "prog.exe")
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.pack(manifest, out, board="mk2")
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_ZONE")
        self.assertFalse(os.path.exists(out))
        return str(caught.exception)

    def test_a_linked_area_in_a_zone_is_refused_by_name(self):
        symbols = dict(self.program.symbols, s__RDATA=0x4010, l__RDATA=0x20)
        message = self.refusal("story=2+3", symbols=symbols)
        self.assertIn("zone 1 'story' (pages 2-4, 4000h-9FFFh)", message)
        self.assertIn("area _RDATA (4010h-402Fh)", message)

    def test_an_empty_area_in_a_zone_is_no_byte(self):
        symbols = dict(self.program.symbols, s__RDATA=0x4010, l__RDATA=0)
        manifest = self.program.write_manifest(
            zones=exepack.parse_zones("story=2+3"), symbols=symbols)
        out = os.path.join(self.program.tmp, "prog.exe")
        exepack.pack(manifest, out, board="mk2")
        with open(out, "rb") as fh:
            self.assertEqual(fh.read()[0x20], exepack.zone_byte(2, 3))

    def test_a_linked_byte_in_a_zone_is_refused_by_address(self):
        self.program.image_size = 0x4000
        mem = dict(self.program.mem)
        mem[0x4050] = 0x77
        symbols = dict(self.program.symbols, s__DATA=0x4100, l__DATA=0)
        message = self.refusal("buf=2+1", mem=mem, symbols=symbols)
        self.assertIn("zone 1 'buf' (page 2, 4000h-5FFFh)", message)
        self.assertIn("linked content at 4050h", message)

    def test_the_scratch_in_a_zone_is_refused_by_name(self):
        symbols = dict(self.program.symbols, kos_runtime_scratch=0x2000)
        message = self.refusal("low=1+1", symbols=symbols)
        self.assertIn("zone 1 'low'", message)
        self.assertIn("scratch kos_runtime_scratch at 2000h", message)

    def test_a_stack_byte_in_a_zone_is_refused(self):
        message = self.refusal("a=1+1:b=5+1", stack_size=0x4001)
        self.assertIn("zone 2 'b' (page 5, A000h-BFFFh)", message)
        self.assertIn("stack bytes (16385-byte stack, 9FFFh-DFFFh)",
                      message)

    def test_a_segment_area_is_its_own_bank(self):
        """The packer skips the declared segments' areas (their bytes are
        the segment's bank, not the program's pages)."""
        exepack.check_zone_link(
            exepack.parse_zones("buf=4+1"), {"s__DATA1": 0x8000,
                                             "l__DATA1": 0x40},
            {0x8000: [1]}, {"_DATA1"}, [(0x8000, 0x40)], None, 16)
        with self.assertRaises(exepack.ExeError):
            exepack.check_zone_link(
                exepack.parse_zones("buf=4+1"), {"s__ZHOME": 0x8000,
                                                 "l__ZHOME": 0x40},
                {0x8000: [1]}, set(), [], None, 16)


class TestZonesOption(unittest.TestCase):
    """The build option ZONES=name=FIRST+COUNT:... and its zones.h."""

    def test_items_become_the_manifest_list_in_order(self):
        self.assertEqual(exepack.parse_zones("story=2+3:work=5+1"),
                         TestZonePacking.ZONES)
        self.assertEqual(exepack.parse_zones(""), [])

    def test_bad_items_are_refused_naming_them(self):
        cases = {
            "story=7+1": "FIRST is a page 1-6",
            "story=5+3": "page 7",
            "story=2+3/exec": "'story=2+3/exec'",
            "a=1+1:b=2+1:c=3+1:d=4+1:e=5+1": "at most 4",
            "Story=1+1": "'Story=1+1'",
            "toolongname=1+1": "'toolongname=1+1'",
            "story=2": "'story=2'",
            "a=1+1:a=2+1": "zone 'a' twice",
            "a=0+1": "FIRST is a page 1-6",
            "a=1+0": "COUNT",
            "a=1+2:b=2+1": "zone 2 'b' (page 2, 4000h-5FFFh) overlaps "
                           "zone 1 'a' (pages 1-2, 2000h-5FFFh)",
        }
        for text, words in cases.items():
            with self.assertRaises(exepack.ExeError, msg=text) as caught:
                exepack.parse_zones(text)
            self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_ZONE")
            self.assertIn(words, str(caught.exception), text)
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.parse_zones("story=6+2")
        self.assertIn("which is common", str(caught.exception))
        self.assertEqual(exepack.parse_zones("story=6+1/code"), [
            {"id": 1, "name": "story", "first": 6, "pages": 1,
             "use": "code"}])

    def test_the_header_gives_id_base_and_size(self):
        text = exepack.zones_header(exepack.parse_zones("story=2+3:work=5+1"))
        defines = dict(re.findall(r"#define (ZONE_\w+)\s+(\S+)", text))
        self.assertEqual(defines, {
            "ZONE_USE_DATA": "1u", "ZONE_USE_CODE": "2u",
            "ZONE_STORY": "1u", "ZONE_STORY_BASE": "0x4000u",
            "ZONE_STORY_SIZE": "0x6000u", "ZONE_STORY_USE": "ZONE_USE_DATA",
            "ZONE_WORK": "2u", "ZONE_WORK_BASE": "0xA000u",
            "ZONE_WORK_SIZE": "0x2000u", "ZONE_WORK_USE": "ZONE_USE_DATA"})

    def test_the_command_writes_the_header_only_when_it_changes(self):
        tmp = tempfile.mkdtemp(prefix="koszones-")
        header = os.path.join(tmp, "zones.h")
        tool = os.path.join(ROOT, "tools", "exepack.py")
        subprocess.run([sys.executable, tool, "zones", "buf=3+1", header],
                       check=True)
        os.utime(header, (1, 1))
        subprocess.run([sys.executable, tool, "zones", "buf=3+1", header],
                       check=True)
        self.assertEqual(os.stat(header).st_mtime, 1)
        subprocess.run([sys.executable, tool, "zones", "buf=2+1", header],
                       check=True)
        self.assertNotEqual(os.stat(header).st_mtime, 1)
        with open(header) as fh:
            self.assertIn("ZONE_BUF_BASE", fh.read())
        bad = subprocess.run([sys.executable, tool, "zones", "buf=6+2",
                              header], capture_output=True, text=True)
        self.assertEqual(bad.returncode, 1)
        self.assertIn("page 7", bad.stderr)

    def test_the_manifest_tool_declares_the_option(self):
        program = SyntheticProgram()
        program.write_manifest(symbols=dict(program.symbols, l__CODE=4))
        manifest = exemanifest.build_manifest(
            os.path.join(program.tmp, "prog.map"), "prog.exe", "zt_entry",
            16, None, zones="buf=3+1")
        self.assertEqual(manifest["zones"], [
            {"id": 1, "name": "buf", "first": 3, "pages": 1,
             "use": "data"}])
        with self.assertRaises(exemanifest.ManifestError):
            exemanifest.build_manifest(
                os.path.join(program.tmp, "prog.map"), "prog.exe",
                "zt_entry", 16, None, zones="buf=6+2")


class TestSegmentPacking(unittest.TestCase):
    """The EXE v2 DATA-segment path."""

    def setUp(self):
        self.program = SyntheticProgram()
        self.addCleanup(shutil.rmtree, self.program.tmp, ignore_errors=True)
        self.payload1 = bytes(range(64))
        self.payload2 = bytes([0xA5] * 96)

    def _segments(self, **overrides):
        first = {"id": 1, "kind": "DATA", "input": "seg1.bin",
                 "bss_size": 4}
        second = {"id": 2, "kind": "DATA", "input": "seg2.bin",
                  "bss_size": 96}
        first.update(overrides)
        return [first, second], second

    def _pack_two(self, **overrides):
        segments, _second = self._segments(**overrides)
        self.program.write_payload("seg1.bin", self.payload1)
        self.program.write_payload("seg2.bin", self.payload2)
        return self.program.pack(segments=segments)

    def test_table_rows_offsets_and_page_total(self):
        out_path, result = self._pack_two()
        data = Path(out_path).read_bytes()
        fields, _geo = exepack.validate_image(data, "mk2")
        self.assertEqual(fields["segment_count"], 2)
        self.assertEqual(fields["total_segment_pages"], 2)
        rows = [
            exepack.parse_segment_row(
                data, fields["segment_table_offset"] +
                i * exepack.SEGMENT_ENTRY_SIZE)
            for i in range(2)
        ]
        self.assertEqual([row["id"] for row in rows], [1, 2])
        self.assertEqual([row["kind"] for row in rows],
                         [exepack.KIND_DATA, exepack.KIND_DATA])
        self.assertEqual([row["image_size"] for row in rows],
                         [len(self.payload1), len(self.payload2)])
        self.assertEqual([row["bss_size"] for row in rows], [4, 96])
        # Payloads lie inside the file, 4-byte aligned, and match the
        # input files byte for byte.
        self.assertEqual(
            data[rows[0]["payload_offset"]:
                 rows[0]["payload_offset"] + len(self.payload1)],
            self.payload1)
        self.assertEqual(
            data[rows[1]["payload_offset"]:
                 rows[1]["payload_offset"] + len(self.payload2)],
            self.payload2)
        self.assertEqual(rows[0]["payload_offset"] % 4, 0)
        self.assertEqual(len(data), fields["file_size"])
        self.assertEqual(result["segments"][0]["sha256"],
                         hashlib.sha256(self.payload1).hexdigest())

    def test_container_over_64_kib(self):
        big = bytes(((i * 7 + 0x13) & 0xFF) for i in range(32768 - 8))
        segments = [
            {"id": 1, "kind": "DATA", "input": "big1.bin", "bss_size": 8},
            {"id": 2, "kind": "DATA", "input": "big2.bin", "bss_size": 8},
        ]
        self.program.write_payload("big1.bin", big)
        self.program.write_payload("big2.bin", big)
        out_path, result = self.program.pack(segments=segments)
        data = Path(out_path).read_bytes()
        self.assertGreater(len(data), 0x10000)
        fields, _geo = exepack.validate_image(data, "mk2")
        self.assertEqual(fields["file_size"], len(data))
        self.assertEqual(fields["total_segment_pages"], 8)
        # The second payload starts before 64 KiB and ends after it.
        row2 = exepack.parse_segment_row(
            data, fields["segment_table_offset"] +
            exepack.SEGMENT_ENTRY_SIZE)
        self.assertLess(row2["payload_offset"], 0x10000)
        self.assertGreater(row2["payload_offset"] + row2["image_size"],
                           0x10000)
        self.assertEqual(result["size"], len(data))

    def test_code_without_an_area_refused(self):
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(segments=[
                {"id": 1, "kind": "CODE", "input": "seg1.bin",
                 "bss_size": 0}])
        self.assertIn("'area'", str(caught.exception))
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_ARG")

    def test_data_with_an_area_refused(self):
        self.program.write_payload("seg1.bin", self.payload1)
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(segments=[
                {"id": 1, "kind": "DATA", "input": "seg1.bin",
                 "area": "_FAR_CODE", "bss_size": 0}])
        self.assertIn("needs its linked 'bss_area'", str(caught.exception))
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_ARG")

    def test_unknown_kind_refused(self):
        self.program.write_payload("seg1.bin", self.payload1)
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(segments=[
                {"id": 1, "kind": "VECTOR", "input": "seg1.bin",
                 "bss_size": 0}])
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_SEG_KIND")

    def test_ids_must_be_one_through_n(self):
        self.program.write_payload("seg1.bin", self.payload1)
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(segments=[
                {"id": 2, "kind": "DATA", "input": "seg1.bin",
                 "bss_size": 0}])
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_SEGMENT")

    def test_empty_payload_refused(self):
        self.program.write_payload("seg1.bin", b"")
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(segments=[
                {"id": 1, "kind": "DATA", "input": "seg1.bin",
                 "bss_size": 0}])
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_SEGMENT")

    def test_missing_payload_refused(self):
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(segments=[
                {"id": 1, "kind": "DATA", "input": "absent.bin",
                 "bss_size": 0}])
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_ARG")

    def test_image_plus_bss_limit_enforced(self):
        self.program.write_payload("seg1.bin", b"\x00" * 64)
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(segments=[
                {"id": 1, "kind": "DATA", "input": "seg1.bin",
                 "bss_size": exepack.SEG_MAX_BYTES - 63}])
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_SEGMENT")


    def test_segment_count_limit_enforced(self):
        segments = []
        for index in range(exepack.MAX_SEGMENTS + 1):
            name = "tiny%d.bin" % index
            self.program.write_payload(name, b"\x01")
            segments.append({"id": index + 1, "kind": "DATA",
                             "input": name, "bss_size": 0})
        with self.assertRaises(exepack.ExeError) as caught:
            self.program.pack(segments=segments)
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_SEG_SLOTS")

    def test_round_trip_through_validate_and_dump(self):
        out_path, _result = self._pack_two()
        data = Path(out_path).read_bytes()
        exepack.validate_image(data, "mk2")
        text = exepack.dump(out_path, board="mk2")
        self.assertIn("segments 2/2 pages", text)
        self.assertIn("segment 1  kind DATA  zone 0  base 0000h  image 64  bss 4",
                      text)
        self.assertIn("segment 2  kind DATA  zone 0  base 0000h  image 96  bss 96",
                      text)


class TestCodePacking(unittest.TestCase):
    def setUp(self):
        self.program = SyntheticProgram()
        self.addCleanup(shutil.rmtree, self.program.tmp, ignore_errors=True)
        self.payloads = [bytes([0x3E, 0x5A, 0xC9]), bytes([0x3E, 0x3C, 0xC9])]

    def inputs(self, count=1, base=0x8000, length=3, bss=0):
        mem = dict(self.program.mem)
        symbols = dict(self.program.symbols)
        rows = []
        for index in range(count):
            area = "_OVERLAY%d" % index
            symbols.update({"s_" + area: base, "l_" + area: length,
                            "s_" + area + "B": base + length,
                            "l_" + area + "B": bss})
            rows.append({"id": index + 1, "kind": "CODE", "zone": 1,
                         "area": area, "bss_area": area + "B"})
            for offset, byte in enumerate(self.payloads[index]):
                address = base + offset
                if address not in mem:
                    mem[address] = byte
                else:
                    prior = mem[address]
                    mem[address] = (prior if isinstance(prior, list) else [prior]) + [byte]
        return {"mem": mem, "symbols": symbols, "segments": rows,
                "zones": exepack.parse_zones("exec=4+2/code")}

    def check_payloads(self, count):
        path, result = self.program.pack(**self.inputs(count))
        data = Path(path).read_bytes()
        fields, _ = exepack.validate_image(data, "mk2")
        self.assertEqual(fields["segment_count"], count)
        self.assertEqual(fields["total_segment_pages"], count)
        for index, row in enumerate(fields["rows"]):
            payload = self.payloads[index]
            self.assertEqual((row["kind"], row["zone"], row["link_base"], row["bss_size"]), (exepack.KIND_CODE, 1, 0x8000, 0))
            self.assertEqual(data[row["payload_offset"]:row["payload_offset"] + row["image_size"]], payload)
            self.assertEqual(result["segments"][index]["sha256"], hashlib.sha256(payload).hexdigest())

    def test_code_segment_packs_from_the_linked_area(self):
        self.check_payloads(1)



    def test_code_area_must_be_linked_at_its_zone_base(self):
        with self.assertRaisesRegex(exepack.ExeError, "zone base") as caught:
            self.program.pack(**self.inputs(base=0x8100))
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_SEGMENT")

    def test_code_image_and_bss_must_fit_the_zone(self):
        for length, bss in ((0x4001, 0), (0x4000, 1)):
            with self.subTest(length=length, bss=bss):
                with self.assertRaises(exepack.ExeError) as caught:
                    self.program.pack(**self.inputs(length=length, bss=bss))
                self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_SEGMENT")

    def test_linked_bytes_outside_declared_segments_are_refused(self):
        inputs = self.inputs()
        inputs["mem"][0x8040] = 0x77
        with self.assertRaisesRegex(exepack.ExeError, "outside the declared image"):
            self.program.pack(**inputs)


class TestExepackCLI(unittest.TestCase):
    def _run(self, *args):
        return subprocess.run([sys.executable, EXEPACK] + list(args),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True)

    def test_validate_rejects_each_boundary_with_its_name(self):
        with tempfile.TemporaryDirectory(prefix="kosexe-") as tmp:
            for fixture in gen_fixtures.build_mk2_fixtures():
                if fixture["code"] is None:
                    continue
                path = os.path.join(tmp, fixture["name"])
                with open(path, "wb") as fh:
                    fh.write(fixture["data"])
                result = self._run("validate", path, "--board", "mk2")
                self.assertEqual(result.returncode, 1,
                                 "%s accepted by the CLI" % fixture["name"])
                self.assertIn(fixture["code"], result.stderr,
                              "%s: boundary name missing from %r"
                              % (fixture["name"], result.stderr))

    def test_validate_accepts_the_control_files(self):
        with tempfile.TemporaryDirectory(prefix="kosexe-") as tmp:
            for fixture in gen_fixtures.build_mk2_fixtures():
                if fixture["code"] is not None:
                    continue
                path = os.path.join(tmp, fixture["name"])
                with open(path, "wb") as fh:
                    fh.write(fixture["data"])
                result = self._run("validate", path, "--board", "mk2")
                self.assertEqual(result.returncode, 0, result.stderr)
                dump = self._run("dump", path, "--board", "mk2")
                self.assertEqual(dump.returncode, 0, dump.stderr)
                self.assertIn("entry", dump.stdout)

    def test_validate_and_dump_judge_the_native_format(self):
        fixture = gen_fixtures.build_mk2_fixtures()[0]
        with tempfile.TemporaryDirectory(prefix="kosexe-") as tmp:
            path = Path(tmp, fixture["name"])
            path.write_bytes(fixture["data"])
            valid = self._run("validate", str(path), "--board", "mk2")
            self.assertEqual(valid.returncode, 0, valid.stderr)
            dump = self._run("dump", str(path), "--board", "mk2")
            self.assertEqual(dump.returncode, 0, dump.stderr)
            for text in ("format 4  abi 2", "zones 1+3/code 4+1/code 5+1/data -", "segment 2  kind CODE  zone 2  base 8000h", "segment 5  kind DATA  zone 0  base 0000h"):
                self.assertIn(text, dump.stdout)
            foreign = bytearray(fixture["data"])
            foreign[4] = 3
            path.write_bytes(foreign)
            for command in ("validate", "dump"):
                refused = self._run(command, str(path), "--board", "mk2")
                self.assertEqual(refused.returncode, 1)
                self.assertIn("EXE_EXEC_ERR_FORMAT", refused.stderr)

    def test_get_reads_layout_fields(self):
        manifest = json.loads(Path(EXETEST_JSON).read_text())
        self.assertIn("stack_top", manifest)
        for field in ("image_size", "bss_size", "stack_size"):
            self.assertEqual(exepack.get_field(EXETEST_JSON, field, board="mk2"), manifest[field])
            for args in ((), ("--board", "mk2")):
                result = self._run("get", EXETEST_JSON, field, *args)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, "%d\n" % manifest[field])
        bad = self._run("get", EXETEST_JSON, "stack_top", "--board", "mk2")
        self.assertEqual(bad.returncode, 1)
        self.assertIn("get supports image_size, bss_size, stack_size", bad.stderr)
        with self.assertRaisesRegex(exepack.ExeError, "get supports image_size, bss_size, stack_size"):
            exepack.get_field(EXETEST_JSON, "stack_top", board="mk2")




class TestSubsystemArtifacts(unittest.TestCase):
    def read(self, relative):
        return Path(ROOT, relative).read_bytes()

    def test_packed_exetest_matches_report_and_manifest(self):
        data = self.read("build-mk2/sys/user/exetest.exe")
        report = json.loads(self.read("build-mk2/sys/user/exetest/exetest.report.json"))
        manifest = json.loads(Path(EXETEST_JSON).read_text())
        fields, geo = exepack.validate_image(data, "mk2")
        for key in ("image_size", "bss_size", "stack_size"):
            self.assertEqual(fields[key], manifest[key])
        self.assertEqual(geo["entry"], exepack.LOAD_BASE + manifest["entry_offset"])
        self.assertEqual(report["sha256"], hashlib.sha256(data).hexdigest())
        self.assertEqual(report["format"], "exe-v2")
        self.assertEqual(report["board"], "mk2")

    def test_outcome_programs_pack_and_carry_their_segments(self):
        probe = self.read("build-mk2/sys/user/exe2probe.exe")
        fields, _ = exepack.validate_image(probe, "mk2")
        self.assertEqual(fields["segment_count"], 0)
        data = self.read("build-mk2/sys/user/exe2seg.exe")
        fields, _ = exepack.validate_image(data, "mk2")
        self.assertEqual((fields["segment_count"], fields["total_segment_pages"]), (1, 1))
        row = fields["rows"][0]
        self.assertEqual((row["kind"], row["image_size"], row["bss_size"]), (exepack.KIND_DATA, 1024, 64))
        big = self.read("build-mk2/sys/user/exe2big.exe")
        fields, _ = exepack.validate_image(big, "mk2")
        self.assertEqual((fields["segment_count"], fields["total_segment_pages"]), (2, 8))
        self.assertGreater(len(big), 0x10000)

    def test_acceptance_romfs_carries_the_same_native_program_bytes(self):
        _, entries = romfspack.parse_image(self.read("build-fs-selftest/sys/recovery.romfs"))
        files = json.loads(self.read("build-fs-selftest/sys/store.json"))["files"]
        names = {entry["name"]: entry for entry in entries}
        for file in files:
            self.assertEqual(names[file["name"]]["payload"], Path(ROOT, "build-fs-selftest/sys/modules", file["path"]).read_bytes())
        self.assertEqual(names["fs_selftest.exe"]["payload"], self.read("build-fs-selftest/sys/modules/fs_selftest.exe"))
        self.assertEqual(names["fs_selftest.exe"]["flags"], romfspack.FLAG_EXE)

    def test_recovery_store_carries_the_corrupt_entry_fixture(self):
        _, entries = romfspack.parse_image(self.read("build-boot-corrupt-selftest/sys/recovery.romfs"))
        names = {entry["name"]: entry for entry in entries}
        data = self.read("build-boot-corrupt-selftest/sys/modules/exe-bad-magic.exe")
        self.assertEqual(names["exe-bad-magic.exe"]["payload"], data)
        self.assertEqual(data[4], exepack.MK2_FORMAT_VERSION)
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.validate_image(data, "mk2")
        self.assertEqual(caught.exception.code, "EXE_EXEC_ERR_MAGIC")


if __name__ == "__main__":
    unittest.main()
