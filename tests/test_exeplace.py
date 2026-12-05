#!/usr/bin/env python3
"""The Kona Executable placer (tools/exeplace.py, architecture 7.2).

The placement probe (tests/place/) pins its sources to every zone -
resident, home, far 1 and far 2 - so each kind of crossing goes through a
veneer; run on the production image it checks every result and that a
timer handler keeps running while far code does.  The rule itself is
checked on the probe's placed objects: they verify, and an object moved
into another zone without its veneer does not.  A program that fits its
bank links as written.  Code whose address is stored in data is resident
(a program's tables are found in the relocations, an SDK library's are
declared by kos.mk), and a pin elsewhere is refused.

Run with: `python3 -m unittest tests.test_exeplace`.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import exemanifest  # noqa: E402
import exepack  # noqa: E402
import exeplace  # noqa: E402
import ihx  # noqa: E402
from test_hwtest_sim import HwtestReplay  # noqa: E402

BUILD = os.path.join(ROOT, "build-mk2", "sys", "user")
PLACETEST = os.path.join(BUILD, "placetest.exe")
PLACED = os.path.join(BUILD, "placetest", "place")
CHECKS = ("home to far1", "home to far1, stack arguments",
          "home to far2, 8 bits", "far1 to far2 and home",
          "far2 through a resident pointer", "handler while far1 runs")






def module(name, areas, symbols, words=()):
    """A relocatable module as text.  areas: [(name, size, T bytes)];
    symbols: [(name, area index or None for a reference)]; words: [(area
    index, offset, symbol name, or target area index)] address words."""
    out = ["XL4", "H %X areas %X global symbols" % (len(areas), len(symbols)),
           "M %s" % name]
    refs = [s for s, area in symbols if area is None]
    index = {}
    for symbol in refs:
        index[symbol] = len(index)
        out.append("S %s Ref0000" % symbol)
    for number, (area, size, _code) in enumerate(areas):
        out.append("A %s size %X flags 0 addr 0" % (area, size))
        for symbol, owner in symbols:
            if owner == number:
                index[symbol] = len(index)
                out.append("S %s Def0000" % symbol)
    for number, (area, size, code) in enumerate(areas):
        mine = [w for w in words if w[0] == number]
        if not mine:
            continue
        out.append("T 00 00 00 00 " + " ".join("%02X" % b for b in code))
        items = []
        for _area, offset, target in mine:
            if isinstance(target, str):
                items += [2, offset + 4, index[target] & 255, index[target] >> 8]
            else:
                items += [0, offset + 4, target, 0]
        out.append("R 00 00 %02X 00 " % number +
                   " ".join("%02X" % i for i in items))
    return exeplace.Module(name, name, "\n".join(out) + "\n")









def caller(name, size, targets):
    """A module whose code calls each symbol of `targets` once."""
    code = [0xCD, 0, 0] * len(targets)
    words = [(0, 1 + 3 * i, t) for i, t in enumerate(targets)]
    mod = module(name, [("_CODE", size, code)],
                 [("_" + name, 0)] + [(t, None) for t in targets], words)
    mod.origin = name + ".rel"
    return mod


def leaf(name, size):
    mod = module(name, [("_CODE", size, [0])], [("_" + name, 0)])
    mod.origin = name + ".rel"
    return mod











# --- Zephyr-80 Mk2: permanent runs and named segments -----------------------

FIXTURES = os.path.join(HERE, "target", "execplace")
MK2_TOOLS = os.path.join(ROOT, "tools")
P1 = {"zones": "aux=3+1/code:exec=4+2/code:story=6+1/data",
      "overlays": "ova@exec:ovb@exec:ovc@aux", "datasegs": "lvl@story",
      "stack_top": 0x6000,
      "pins": {"ova.rel": "ova", "ova_asm.rel": "ova", "ovb.rel": "ovb",
               "ovc.rel": "ovc", "lvl.rel": "lvl"}}
P1_SOURCES = ("crt0.asm", "bcall.asm", "main.c", "ova.c", "ova_asm.asm",
              "ovb.c", "ovc.c", "lvl.c")


class Mk2Program(object):
    """A fixture program built with the real SDCC, placer, linker, manifest
    tool and packer: sources from tests/target/execplace or generated text
    ({name: text}), compiled the way mk/kos.mk compiles a program."""

    def __init__(self, sources=P1_SOURCES, generated=None):
        self.dir = tempfile.mkdtemp(prefix="kosplace-")
        self.objects = []
        for name, text in (generated or {}).items():
            with open(os.path.join(self.dir, name), "w") as handle:
                handle.write(text)
        for name in list(sources) + list(generated or ()):
            src = (os.path.join(self.dir, name) if name in (generated or {})
                   else os.path.join(FIXTURES, name))
            obj = os.path.join(self.dir, os.path.splitext(name)[0] + ".rel")
            if name.endswith(".asm"):
                cmd = ["sdasz80", "-o", obj, src]
            else:
                cmd = ["sdcc", "-mz80", "-c", "--nostdinc", "--constseg",
                       "RCONST", "-I", FIXTURES, src, "-o", obj]
            subprocess.run(cmd, check=True, cwd=self.dir,
                           stdout=subprocess.DEVNULL)
            self.objects.append(obj)
        self.lk = os.path.join(self.dir, "prog.lk")
        with open(self.lk, "w") as handle:
            handle.write("\n".join(
                ["-n", "-m", "-w", "-i %s" % os.path.join(self.dir,
                                                          "prog.ihx"),
                 "-b _KOS_SDK_DATA = 0x0100", "-b _CODE = 0x015D"] +
                self.objects + ["-e"]) + "\n")
        self.place = os.path.join(self.dir, "place")

    def obj(self, name):
        return os.path.join(self.dir, name)

    def placed(self, stack=256, zones="", overlays="", datasegs="",
               stack_top=0xE000, pins=None, permanent=(), declared=(),
               private=()):
        """exeplace's Mk2 placed link; the placement (or None)."""
        return exeplace.placed_link_mk2(
            self.lk, self.place, stack, set(self.obj(p) for p in permanent),
            {self.obj(k): v for k, v in (pins or {}).items()},
            set(self.obj(d) for d in declared), exeplace.HEADROOM,
            exepack.parse_zones(zones), overlays, datasegs, stack_top,
            [self.obj(p) for p in private])

    def build(self, stack=256, **kw):
        """Place, link, write the manifest and pack: (placement, report)."""
        placement = self.placed(stack, **kw)
        subprocess.run(["sdldz80", "-f", os.path.join(self.place,
                                                      "placed.lk")],
                       check=True, cwd=self.dir, stdout=subprocess.DEVNULL)
        manifest = exemanifest.build_manifest(
            os.path.join(self.dir, "prog.map"), "prog.exe", "kos_entry",
            stack, "kos_scratch:16", None, None,
            os.path.join(self.place, "placement.json"),
            kw.get("zones") or None, kw.get("stack_top", 0xE000))
        self.manifest = os.path.join(self.dir, "prog.json")
        with open(self.manifest, "w") as handle:
            json.dump(manifest, handle)
        self.exe = os.path.join(self.dir, "prog.exe")
        report = exepack.pack(self.manifest, self.exe, board="mk2")
        return placement, report

    def symbols(self):
        with open(os.path.join(self.dir, "prog.map")) as handle:
            return ihx.parse_map_symbols(handle.read())

    def payload(self, report, segment_id):
        with open(self.exe, "rb") as handle:
            data = handle.read()
        row = [r for r in report["segments"] if r["id"] == segment_id][0]
        return data[row["payload_offset"]:
                    row["payload_offset"] + row["image_size"]]


def mk2_program(test, *args, **kw):
    program = Mk2Program(*args, **kw)
    test.addCleanup(shutil.rmtree, program.dir)
    return program


class TestMk2Segments(unittest.TestCase):
    """Two overlays sharing an 8000h CODE zone, a third in a 6000h CODE
    zone of another width, a bound DATA segment at C000h and the stack low
    at 6000h, linked with no relocation: each segment at its zone base,
    every crossing through a veneer."""

    @classmethod
    def setUpClass(cls):
        cls.program = Mk2Program()
        cls.placement, cls.report = cls.program.build(**P1)
        cls.sym = cls.program.symbols()

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.program.dir)

    def test_segments_take_their_declared_ids_zones_and_bases(self):
        rows = [(s["id"], s["name"], s["kind"], s["zone_name"], s["base"],
                 s["width"]) for s in self.placement["segments"]]
        self.assertEqual(rows, [
            (1, "ova", "CODE", "exec", 0x8000, 0x4000),
            (2, "ovb", "CODE", "exec", 0x8000, 0x4000),
            (3, "ovc", "CODE", "aux", 0x6000, 0x2000),
            (4, "lvl", "DATA", "story", 0xC000, 0x2000)])
        for segment in self.placement["segments"]:
            self.assertEqual(self.sym["s_" + segment["area"]],
                             segment["base"], segment["name"])
        out = [(r["id"], r["kind"], r["zone"], r["link_base"])
               for r in self.report["segments"]]
        self.assertEqual(out, [(1, "CODE", 2, 0x8000), (2, "CODE", 2, 0x8000),
                               (3, "CODE", 1, 0x6000), (4, "DATA", 3, 0xC000)])
        self.assertEqual(self.report["header"]["stack_top"], 0x6000)
        self.assertEqual(self.report["header"]["format_version"], 4)
        dump = exepack.dump(self.program.exe)
        self.assertIn("zones 3+1/code 4+2/code 6+1/data -", dump)

    def test_permanent_code_and_the_stack_stay_below_the_zones(self):
        self.assertEqual([(r["start"], r["end"])
                          for r in self.placement["runs"]],
                         [(0x0100, 0x5F00)])
        stack = self.report["stack"]
        self.assertEqual((stack["base"], stack["top"]), (0x5F00, 0x6000))
        end = 0x100 + self.report["image"]["size"] + self.report["bss"]["size"]
        self.assertLessEqual(end, stack["base"])

    def word(self, payload, base, address):
        return payload[address - base] | (payload[address - base + 1] << 8)

    def test_every_crossing_takes_a_veneer_and_permanent_calls_are_direct(self):
        veneers = {v["target"]: v["segment"]
                   for v in self.placement["veneers"]}
        self.assertEqual(veneers, {"_a_entry": 1, "_b_entry": 2,
                                   "_c_entry": 3, "_a_back": 1})
        a = self.program.payload(self.report, 1)
        b = self.program.payload(self.report, 2)
        c = self.program.payload(self.report, 3)
        calls_a = [self.word(a, 0x8000, 0x8000 + i + 1)
                   for i in range(len(a) - 2) if a[i] == 0xCD]
        self.assertIn(self.sym["__vn_b_entry"], calls_a)   # same zone
        self.assertIn(self.sym["__vn_c_entry"], calls_a)   # other zone
        self.assertIn(self.sym["_perm_add"], calls_a)      # permanent
        self.assertNotIn(self.sym["_b_entry"], calls_a)
        cond = self.sym["_a_cond"] - 0x8000
        self.assertEqual(a[cond + 1], 0xCC)                # CALL Z
        self.assertEqual(self.word(a, 0x8000, self.sym["_a_cond"] + 2),
                         self.sym["__vn_b_entry"])
        self.assertEqual(a[cond + 4], 0xD2)                # JP NC
        self.assertEqual(self.word(a, 0x8000, self.sym["_a_cond"] + 5),
                         self.sym["__vn_b_entry"])
        self.assertEqual(a[cond + 7], 0xC3)                # tail JP
        self.assertEqual(self.word(a, 0x8000, self.sym["_a_cond"] + 8),
                         self.sym["__vn_c_entry"])
        for payload, base in ((b, 0x8000), (c, 0x6000)):
            calls = [self.word(payload, base, base + i + 1)
                     for i in range(len(payload) - 2) if payload[i] in
                     (0xCD, 0xC3)]
            self.assertIn(self.sym["__vn_a_back"], calls)
        for veneer in self.placement["veneers"]:
            self.assertLess(self.sym[veneer["veneer"]], 0x2000)

    def test_the_veneer_descriptors_are_segment_and_target(self):
        with open(self.program.exe, "rb") as handle:
            data = handle.read()
        image = data[40:40 + self.report["image"]["size"]]
        for veneer in self.placement["veneers"]:
            at = self.sym[veneer["veneer"]] - 0x100
            self.assertEqual(image[at], 0xCD)
            self.assertEqual(image[at + 1] | (image[at + 2] << 8),
                             self.sym["kos_vcall"])
            self.assertEqual(image[at + 3], veneer["segment"])
            self.assertEqual(image[at + 4] | (image[at + 5] << 8),
                             self.sym[veneer["target"]])
        fixed = self.placement["fixed"]
        # The SDK area, four veneers, the bank table and the segment
        # start hook (JP kos_vcall_init).
        self.assertEqual(fixed["run0"], 0x5D + 6 * 4 + 8 + 3)
        self.assertEqual(self.sym["kos_seg_start"] + 3,
                         self.sym["_kos_bank_segments"] + 8 + 3)

    def test_banked_entries_take_their_segment_ordinal(self):
        """The bank symbol b_<fn> of a __banked definition is its CODE
        segment's ordinal; the table maps each ordinal to its segment id;
        the banked call names no veneer and roots nothing."""
        self.assertEqual(self.sym["b_c_banked"], 3)
        table = self.placement["bank_table"]
        self.assertEqual(table["ordinal_to_segment"], [1, 2, 3, 0, 0, 0, 0, 0])
        at = self.sym[table["symbol"]] - 0x100
        with open(self.program.exe, "rb") as handle:
            image = handle.read()[40:]
        self.assertEqual(list(image[at:at + 8]), [1, 2, 3, 0, 0, 0, 0, 0])
        self.assertNotIn("_c_banked", [v["target"]
                                       for v in self.placement["veneers"]])

    def test_the_bound_data_segment_carries_its_table_and_zeroed_tail(self):
        lvl = self.program.payload(self.report, 4)
        self.assertEqual(lvl[:8], bytes(range(1, 9)))
        row = self.report["segments"][3]
        self.assertEqual((row["image_size"], row["bss_size"]), (256, 64))

    def test_the_generated_rule_holds_on_the_placed_objects(self):
        self.assertEqual(exeplace.verify(self.placement["objects"], "mk2"), [])
        moved = []
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp)
        for path in self.placement["objects"]:
            with open(path, "rb") as handle:
                text = handle.read().decode("latin-1")
            text = text.replace("S __vn_b_entry Ref", "S _b_entry Ref")
            target = os.path.join(tmp, os.path.basename(path))
            with open(target, "wb") as handle:
                handle.write(text.encode("latin-1"))
            moved.append(target)
        problems = exeplace.verify(moved, "mk2")
        self.assertTrue(any("_b_entry from CODE segment 1 into CODE "
                            "segment 2" in p for p in problems), problems)

    def test_the_report_and_declaration_name_every_segment(self):
        with open(os.path.join(self.program.place, "placement.txt")) as h:
            text = h.read()
        self.assertIn("declaration: ZONES=aux=3+1/code:exec=4+2/code:"
                      "story=6+1/data OVERLAYS=ova@exec:ovb@exec:ovc@aux "
                      "DATASEGS=lvl@story PLACE=ova.rel=ova:ova_asm.rel=ova:"
                      "ovb.rel=ovb:ovc.rel=ovc:lvl.rel=lvl STACK=256 "
                      "STACK_TOP=0x6000", text)
        self.assertIn("segment 2 'ovb' CODE in zone 2 at 8000h", text)
        self.assertIn("_a_back -> 1 'ova'", text)


class TestMk2Streams(unittest.TestCase):
    """The packer separates the record streams of the areas sharing a zone
    by the modules that wrote them, not by address."""

    def setUp(self):
        self.program = mk2_program(self)
        self.placement, self.report = self.program.build(**P1)

    def relink(self, edit):
        lk = os.path.join(self.program.place, "placed.lk")
        with open(lk) as handle:
            lines = handle.read().splitlines()
        with open(lk, "w") as handle:
            handle.write("\n".join(edit(lines)) + "\n")
        subprocess.run(["sdldz80", "-f", lk], check=True,
                       cwd=self.program.dir, stdout=subprocess.DEVNULL)
        return edit

    def test_a_different_link_order_gives_the_same_segment_payloads(self):
        digests = {s["id"]: s["sha256"] for s in self.report["segments"]}
        with open(os.path.join(self.program.dir, "prog.ihx")) as handle:
            before = handle.read()

        def swap(lines):
            a = [i for i, l in enumerate(lines) if l.endswith("_ovb.rel")][0]
            b = [i for i, l in enumerate(lines) if l.endswith("_ovc.rel")][0]
            lines[a], lines[b] = lines[b], lines[a]
            return lines
        self.relink(swap)
        with open(self.program.manifest) as handle:
            manifest = json.load(handle)
        manifest["placement"]["objects"] = swap(
            manifest["placement"]["objects"])
        with open(self.program.manifest, "w") as handle:
            json.dump(manifest, handle)
        with open(os.path.join(self.program.dir, "prog.ihx")) as handle:
            self.assertNotEqual(handle.read(), before)
        report = exepack.pack(self.program.manifest, self.program.exe,
                              board="mk2")
        self.assertEqual({s["id"]: s["sha256"] for s in report["segments"]},
                         digests)

    def test_a_missing_stream_byte_is_refused_naming_its_address(self):
        ihx_path = os.path.join(self.program.dir, "prog.ihx")
        with open(ihx_path) as handle:
            records = handle.read().splitlines()
        kept = [r for r in records if not r.startswith(":") or
                int(r[3:7], 16) != 0x8000 or records.index(r) !=
                [i for i, x in enumerate(records)
                 if x[3:7] == "8000"][-1]]
        with open(ihx_path, "w") as handle:
            handle.write("\n".join(kept) + "\n")
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.pack(self.program.manifest, self.program.exe, board="mk2")
        self.assertIn("at 8000h, the placed objects own 2", str(caught.exception))

    def test_without_the_placed_objects_overlapping_areas_are_refused(self):
        with open(self.program.manifest) as handle:
            manifest = json.load(handle)
        del manifest["placement"]
        with open(self.program.manifest, "w") as handle:
            json.dump(manifest, handle)
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.pack(self.program.manifest, self.program.exe, board="mk2")
        self.assertIn("overlapping areas need the placed objects",
                      str(caught.exception))

    def test_a_hand_manifest_with_the_same_fields_packs_the_same_file(self):
        with open(self.program.exe, "rb") as handle:
            generated = handle.read()
        sym = self.program.symbols()
        zones = exepack.parse_zones(P1["zones"])
        hand = {
            "format": "exe-v2", "name": "prog.exe", "input": "prog.ihx",
            "map": "prog.map", "entry": "kos_entry",
            "entry_offset": sym["kos_entry"] - 0x100,
            "image_size": sym["s__DATA"] - 0x100,
            "bss_size": sym["l__DATA"], "stack_size": 256,
            "stack_top": 0x6000,
            "scratch": {"symbol": "kos_scratch", "size": 16},
            "zones": zones,
            "segments": [
                {"id": 1, "kind": "CODE", "zone": 2, "area": "_XSEG1",
                 "bss_area": "_XSEG1B"},
                {"id": 2, "kind": "CODE", "zone": 2, "area": "_XSEG2",
                 "bss_area": "_XSEG2B"},
                {"id": 3, "kind": "CODE", "zone": 1, "area": "_XSEG3",
                 "bss_area": "_XSEG3B"},
                {"id": 4, "kind": "DATA", "zone": 3, "area": "_DSEG4",
                 "bss_area": "_DSEG4B"}],
            "placement": {"objects": self.placement["objects"]}}
        path = os.path.join(self.program.dir, "hand.json")
        with open(path, "w") as handle:
            json.dump(hand, handle)
        out = os.path.join(self.program.dir, "hand.exe")
        exepack.pack(path, out, board="mk2")
        with open(out, "rb") as handle:
            self.assertEqual(handle.read(), generated)
        for row, error in (({"kind": "FAR_CODE"}, "EXE_EXEC_ERR_SEG_KIND"),
                           ({"zone": 3}, "EXE_EXEC_ERR_ZONE"),
                           ({"zone": 1}, "EXE_EXEC_ERR_SEGMENT"),
                           ({"zone": 0}, "EXE_EXEC_ERR_ZONE"),
                           ({"id": 3}, "EXE_EXEC_ERR_SEGMENT"),
                           ({"area": "_XSEG2"}, "EXE_EXEC_ERR_ARG"),
                           ({"bss_size": 4}, "EXE_EXEC_ERR_ARG"),
                           ({"flags": 1}, "EXE_EXEC_ERR_ARG")):
            bad = json.loads(json.dumps(hand))
            bad["segments"][0].update(row)
            with open(path, "w") as handle:
                json.dump(bad, handle)
            with self.assertRaises(exepack.ExeError, msg=row) as caught:
                exepack.pack(path, out, board="mk2")
            self.assertEqual(caught.exception.code, error, row)


class TestMk2Determinism(unittest.TestCase):
    def test_a_repeated_build_gives_the_same_container(self):
        program = mk2_program(self)
        _placement, first = program.build(**P1)
        _placement, second = program.build(**P1)
        self.assertEqual(first, second)

    def test_a_repeated_placement_writes_nothing(self):
        program = mk2_program(self)
        first = program.placed(**P1)
        files = []
        for root, _dirs, names in os.walk(program.place):
            files += [os.path.join(root, n) for n in names]
        for path in files:
            os.utime(path, (1, 1))
        second = program.placed(**P1)
        self.assertEqual(first, second)
        for path in files:
            self.assertEqual(os.stat(path).st_mtime, 1, path)


def big(name, size, calls=()):
    """A generated C module whose code is `size` bytes of reserved space
    plus calls to `calls`."""
    lines = ["int %s(int x);" % c for c in calls]
    body = "".join("    x += %s(x);\n" % c for c in calls)
    lines.append("int %s(int x)\n{\n%s    __asm\n    .ds %d\n    __endasm;\n"
                 "    return x;\n}\n" % (name, body, size))
    return "\n".join(lines)


class TestMk2Layouts(unittest.TestCase):
    """Flexible stack and permanent runs."""

    def test_16k_permanent_40k_data_8k_common_with_the_stack_at_4000h(self):
        program = mk2_program(self, ("crt0.asm",), {
            "main.c": "extern const unsigned char tab[30000];\n"
                      "extern unsigned char work[2048];\n"
                      "int perm(int x);\nint main(void)\n{\n"
                      "    return tab[1] + work[2] + perm(3);\n}\n",
            "perm.c": big("perm", 12000) + "unsigned char work[2048];\n",
            "tab.c": "const unsigned char tab[30000] = { 9, 8, 7 };\n"})
        placement, report = program.build(
            stack=768, zones="story=2+5/data", datasegs="tab@story",
            stack_top=0x4000, pins={"tab.rel": "tab"})
        self.assertEqual([(r["start"], r["end"]) for r in placement["runs"]],
                         [(0x0100, 0x3D00)])
        self.assertEqual(report["header"]["stack_top"], 0x4000)
        self.assertEqual(list(report["header"]["zones"]), [0x6A, 0, 0, 0])
        self.assertEqual(report["stack"], {"size": 768, "base": 0x3D00,
                                           "top": 0x4000})
        end = 0x100 + report["image"]["size"] + report["bss"]["size"]
        self.assertGreater(end, 0x3000)
        self.assertLessEqual(end, 0x3D00)
        row = report["segments"][0]
        self.assertEqual((row["kind"], row["link_base"], row["image_size"]),
                         ("DATA", 0x4000, 30000))
        self.assertEqual(program.payload(report, 1)[:3], bytes((9, 8, 7)))

    def test_a_low_stack_with_two_code_zones(self):
        program = mk2_program(self, ("crt0.asm",), {
            "main.c": "int f1(int x);\nint f2(int x);\nint main(void)\n"
                      "{\n    return f1(1) + f2(2);\n}\n",
            "f1.c": big("f1", 9000, ["f2"]), "f2.c": big("f2", 5000)})
        placement, report = program.build(
            stack=512, zones="exec=2+2/code:aux=5+1/code:story=6+1/data",
            overlays="one@exec:two@aux", stack_top=0x4000,
            pins={"f1.rel": "one", "f2.rel": "two"})
        self.assertEqual([(r["start"], r["end"]) for r in placement["runs"]],
                         [(0x0100, 0x3E00)])
        self.assertEqual([(r["zone"], r["link_base"], r["image_size"] > 9000)
                          for r in report["segments"]],
                         [(1, 0x4000, True), (2, 0xA000, False)])

    def test_the_conventional_stack_splits_permanent_around_a_code_zone(self):
        """Permanent fills 0100h-7FFFh and C000h up to the stack: an
        internal BSS area is zero payload, the last run ends with the BSS
        tail."""
        program = mk2_program(self, ("crt0.asm",), {
            "main.c": "int f1(int x);\nextern unsigned char low[20000];\n"
                      "extern unsigned char high[3000];\nint main(void)\n"
                      "{\n    return f1(low[0] + high[1]);\n}\n",
            "big.c": big("p1", 9000) + "unsigned char low[20000];\n",
            "hi.c": big("p2", 5000) + "unsigned char high[3000];\n",
            "f1.c": big("f1", 4000)})
        placement, report = program.build(
            zones="exec=4+2/code", overlays="one@exec",
            pins={"f1.rel": "one"})
        runs = [(r["start"], r["end"], r["data_area"])
                for r in placement["runs"]]
        self.assertEqual(runs, [(0x0100, 0x8000, "_RDATA"),
                                (0xC000, 0xDF00, "_DATA")])
        sym = program.symbols()
        self.assertGreaterEqual(sym["s__DATA"], 0xC000)
        self.assertEqual(report["image"]["size"], sym["s__DATA"] - 0x100)
        self.assertLess(sym["s__RDATA"], 0x8000)
        with open(program.exe, "rb") as handle:
            data = handle.read()
        image = data[40:40 + report["image"]["size"]]
        self.assertEqual(image[0x8000 - 0x100:0xC000 - 0x100], bytes(0x4000))

    def test_a_plain_program_that_fits_links_as_written(self):
        program = mk2_program(self, ("crt0.asm",), {
            "main.c": "int main(void)\n{\n    return 0;\n}\n"})
        self.assertIsNone(program.placed())
        with open(program.lk) as a, open(os.path.join(program.place,
                                                      "placed.lk")) as b:
            self.assertEqual(a.read(), b.read())

    def test_a_plain_program_with_permanent_banked_code_gets_the_table(self):
        """Every __banked definition permanent (ordinal 0) and no CODE
        segment: the program links as written plus an all-zero bank
        table, which the adapter's archive member reads."""
        program = mk2_program(self, ("crt0.asm", "bcall.asm"), {
            "main.c": "int f(int x) __banked;\n"
                      "int f(int x) __banked\n{\n    return x;\n}\n"
                      "int main(void)\n{\n    return f(1);\n}\n"})
        self.assertIsNone(program.placed())
        with open(program.lk) as a, open(os.path.join(program.place,
                                                      "placed.lk")) as b:
            written, placed = a.read().splitlines(), b.read().splitlines()
        self.assertEqual([line for line in placed
                          if not line.endswith("banktable.rel")], written)
        subprocess.run(["sdldz80", "-f", os.path.join(program.place,
                                                      "placed.lk")],
                       check=True, cwd=program.dir, stdout=subprocess.DEVNULL)
        sym = program.symbols()
        self.assertIn("_kos_bank_segments", sym)
        self.assertNotIn("kos_seg_start", sym)

    def test_archive_members_of_one_name_are_two_modules(self):
        members = exeplace.unique_members(
            [("a.rel", "x"), ("b.rel", "y"), ("a.rel", "z")])
        self.assertEqual(members, [("a.rel", "x"), ("b.rel", "y"),
                                   ("a.rel#2", "z")])

    def test_an_oversized_plain_program_gets_a_complete_plan(self):
        program = mk2_program(self, ("crt0.asm",), {
            "main.c": "int m1(int x);\nint m2(int x);\nint m3(int x);\n"
                      "int m4(int x);\nint main(void)\n{\n    return "
                      "m1(1) + m2(2) + m3(3) + m4(4);\n}\n",
            "m1.c": big("m1", 15000), "m2.c": big("m2", 15000),
            "m3.c": big("m3", 15000), "m4.c": big("m4", 15000)})
        placement, report = program.build()
        self.assertTrue(placement["auto"])
        decl = placement["declaration"]
        self.assertEqual(decl["ZONES"], "exec=4+2/code")
        self.assertEqual(decl["OVERLAYS"], "ovl1@exec:ovl2@exec")
        self.assertEqual(len(decl["PLACE"].split(":")), 2)
        self.assertEqual([r["kind"] for r in report["segments"]],
                         ["CODE", "CODE"])
        self.assertEqual(report["zones"], exepack.parse_zones("exec=4+2/code"))
        where = sorted(w for u, w in placement["units"].items()
                       if re.search(r"_m\d\.rel$", u))
        self.assertEqual(where, ["ovl1", "ovl2", "permanent", "permanent"])

    def test_an_explicit_layout_gains_no_implicit_zone(self):
        program = mk2_program(self, ("crt0.asm",), {
            "main.c": "int m1(int x);\nint m2(int x);\nint main(void)\n"
                      "{\n    return m1(1) + m2(2);\n}\n",
            "m1.c": big("m1", 20000), "m2.c": big("m2", 20000)})
        with self.assertRaises(exeplace.PlaceError) as caught:
            program.placed(zones="story=1+3/data")
        self.assertIn("declares no CODE segment", str(caught.exception))
        self.assertIn("an explicit layout gains no implicit zone",
                      str(caught.exception))


class TestMk2Refusals(unittest.TestCase):
    """Every unsafe edge and geometry is refused with its module, symbol,
    segment and zone."""

    def refusal(self, error=exeplace.PlaceError, generated=None, **kw):
        sources = P1_SOURCES if generated is None else ("crt0.asm",)
        program = mk2_program(self, sources, generated)
        args = dict(P1)
        args.update(kw)
        with self.assertRaises(error) as caught:
            program.placed(**args)
        return str(caught.exception)

    def test_a_static_function_address_keeps_its_module_permanent(self):
        message = self.refusal(generated={
            "main.c": "void *hook(void);\nint main(void)\n{\n    return "
                      "hook() != 0;\n}\n",
            "ova.c": "static int cb(void)\n{\n    return 1;\n}\n"
                     "void *hook(void)\n{\n    return (void *)cb;\n}\n"},
            zones="exec=4+2/code", overlays="ova@exec", datasegs="",
            stack_top=0xE000, pins={"ova.rel": "ova"})
        self.assertIn("ova.rel: pinned to segment 'ova', but its code is "
                      "permanent: its code loads the address of its own "
                      "label _CODE", message)

    def test_an_address_taken_by_other_code_keeps_the_target_permanent(self):
        message = self.refusal(generated={
            "main.c": "int a_back(int x);\nvoid *grab(void)\n{\n    return "
                      "(void *)a_back;\n}\nint main(void)\n{\n    return "
                      "grab() != 0;\n}\n",
            "ova.c": "int a_back(int x)\n{\n    return x;\n}\n"},
            zones="exec=4+2/code", overlays="ova@exec", datasegs="",
            stack_top=0xE000, pins={"ova.rel": "ova"})
        self.assertIn("main.rel takes the address of _a_back", message)

    def test_a_function_pointer_table_keeps_its_target_permanent(self):
        message = self.refusal(generated={
            "main.c": "int a_back(int x);\nint (*const tab[1])(int) = "
                      "{ a_back };\nint main(void)\n{\n    return "
                      "tab[0](1);\n}\n",
            "ova.c": "int a_back(int x)\n{\n    return x;\n}\n"},
            zones="exec=4+2/code", overlays="ova@exec", datasegs="",
            stack_top=0xE000, pins={"ova.rel": "ova"})
        self.assertIn("function pointers in the constants of", message)
        self.assertIn("name _a_back", message)

    def test_a_declared_library_callback_cannot_leave_permanent(self):
        message = self.refusal(declared=("ovb.rel",))
        self.assertIn("ovb.rel: pinned to segment 'ovb'", message)
        self.assertIn("the SDK declares it reached through function "
                      "pointers", message)

    def test_a_permanent_source_and_its_closure_stay_permanent(self):
        message = self.refusal(permanent=("main.rel",))
        self.assertIn("pinned to segment", message)
        self.assertIn("reached from", message)
        self.assertIn("main.rel (PERMANENT= source)", message)

    def test_a_constant_pointer_into_a_data_segment_is_refused(self):
        message = self.refusal(generated={
            "main.c": "extern const unsigned char lvl_table[256];\n"
                      "const unsigned char *const where = lvl_table;\n"
                      "int main(void)\n{\n    return *where;\n}\n",
            "lvl.c": "const unsigned char lvl_table[256] = { 1 };\n"},
            zones="story=6+1/data", overlays="", datasegs="lvl@story",
            stack_top=0xC000, pins={"lvl.rel": "lvl"})
        self.assertIn("main.rel (const, permanent): addr _lvl_table from "
                      "permanent into lvl: a data address into segment "
                      "'lvl'", message)

    def test_a_data_segment_source_holds_no_code(self):
        message = self.refusal(pins=dict(P1["pins"], **{"ovc.rel": "lvl"}))
        self.assertIn("ovc.rel: pinned to DATA segment 'lvl', but it holds",
                      message)

    def test_an_overlay_larger_than_its_zone_is_refused(self):
        message = self.refusal(generated={
            "main.c": "int f1(int x);\nint main(void)\n{\n    return "
                      "f1(1);\n}\n",
            "f1.c": big("f1", 9000)},
            zones="aux=3+1/code", overlays="one@aux", datasegs="",
            stack_top=0xE000, pins={"f1.rel": "one"})
        self.assertIn("segment 'one' holds 9", message)
        self.assertIn("over its 8192-byte zone aux", message)

    def test_the_stack_on_a_zone_page_is_refused(self):
        message = self.refusal(exepack.ExeError, stack_top=0xE000)
        self.assertIn("zone 3 'story' (page 6, C000h-DFFFh) holds stack "
                      "bytes (256-byte stack, DF00h-DFFFh)", message)
        message = self.refusal(exepack.ExeError, stack_top=0xE001)
        self.assertIn("stack top E001h", message)

    def test_segment_declarations_name_their_zone_and_use(self):
        for overlays, words in (("ova@story", "a DATA zone"),
                                ("ova@nowhere", "names no zone"),
                                ("ova@exec:ova@aux", "twice"),
                                ("Ova@exec", "is not name@zone")):
            message = self.refusal(exepack.ExeError, overlays=overlays)
            self.assertIn(words, message, overlays)
        message = self.refusal(pins=dict(P1["pins"], **{"ovb.rel": "ovz"}))
        self.assertIn("ovb.rel=ovz names no declared segment", message)

    def test_more_than_eight_rows_are_refused(self):
        with self.assertRaises(exepack.ExeError) as caught:
            exepack.parse_segments(":".join("s%d@exec" % i for i in range(7)),
                                   "d@story",
                                   exepack.parse_zones(P1["zones"]), blobs=1)
        self.assertIn("8 segments and 1 BLOBS rows exceed the 8-row table",
                      str(caught.exception))

    def test_the_zephyr_80_layout_names_its_migration(self):
        message = self.refusal(pins=dict(P1["pins"], **{"ovb.rel": "far1"}))
        self.assertIn("ovb.rel=far1 is the Zephyr-80 layout", message)
        self.assertIn("OVERLAYS=far1@exec PLACE=", message)
        message = self.refusal(pins=dict(P1["pins"], **{"ovb.rel":
                                                         "resident"}))
        self.assertIn("PLACE=", message)
        self.assertIn("=permanent", message)
        message = self.refusal(generated={
            "main.c": "int main(void)\n{\n    return 0;\n}\n",
            "far.asm": "\t.module far\n\t.area _FAR1\n\tret\n"},
            zones="", overlays="", datasegs="", stack_top=0xE000, pins={})
        self.assertIn("area _FAR1 is the Zephyr-80 far layout", message)

    def test_a_relative_branch_into_another_segment_is_refused(self):
        message = self.refusal(generated={
            "main.c": "int a_entry(int x);\nint main(void)\n{\n    return "
                      "a_entry(1);\n}\n",
            "ova.c": "int a_entry(int x)\n{\n    return x;\n}\n",
            "ovb.asm": "\t.module ovb\n\t.globl _a_entry\n\t.area _CODE\n"
                       "_b_hop::\n\tjr _a_entry\n"},
            zones="exec=4+2/code", overlays="ova@exec:ovb@exec",
            datasegs="", stack_top=0xE000,
            pins={"ova.rel": "ova", "ovb.rel": "ovb"})
        self.assertIn("ovb.rel (code, ovb): relative _a_entry from ovb into "
                      "ova: a relative branch (JR/DJNZ) cannot go through a "
                      "veneer", message)

    def test_an_unresolved_reference_is_refused(self):
        message = self.refusal(generated={
            "main.c": "int missing(void);\nint main(void)\n{\n    return "
                      "missing();\n}\n"},
            zones="", overlays="", datasegs="", stack_top=0xE000, pins={})
        self.assertIn("unresolved references", message)
        self.assertIn("_missing", message)


DYN = {
    "main.c": "extern unsigned char dyn_buf[8];\n"
              "extern const unsigned char dyn_tab[4];\n"
              "int ova_f(int x);\nint main(void)\n{\n"
              "    dyn_buf[0] = dyn_tab[1];\n"
              "    return dyn_buf[0] + ova_f(1);\n}\n",
    "ova.c": "int ova_f(int x)\n{\n    return x + 1;\n}\n",
    "dyn1.c": "const unsigned char dyn_tab[4] = { 1, 2, 3, 4 };\n",
    "dyn2.asm": "\t.module dyn2\n\t.area _DATA\n_dyn_buf::\n\t.ds 8\n"
                "\t.area _RCONST\n_dyn_k::\n\t.db 0x55, 0xAA\n"}
DYN_ARGS = {"zones": "exec=4+2/code:story=6+1/data",
            "overlays": "ova@exec", "datasegs": "lvl@story:zdyn@exec",
            "stack_top": 0x8000,
            "pins": {"ova.rel": "ova", "dyn2.rel": "zdyn",
                     "dyn1.rel": "zdyn", "lvl.rel": "lvl"}}


class TestMk2DataOnly(unittest.TestCase):
    """A DATASEGS item naming a CODE zone: a data-only CODE segment whose
    image is its sources' areas in PLACE= order, zeroed storage
    included, between the overlays and the DATA segments."""

    @classmethod
    def setUpClass(cls):
        cls.program = Mk2Program(("crt0.asm", "lvl.c"), DYN)
        cls.placement, cls.report = cls.program.build(**DYN_ARGS)
        cls.sym = cls.program.symbols()

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.program.dir)

    def test_it_is_an_ordinary_code_row_after_the_overlays(self):
        rows = [(s["id"], s["name"], s["kind"], s["data_only"], s["base"])
                for s in self.placement["segments"]]
        self.assertEqual(rows, [(1, "ova", "CODE", False, 0x8000),
                                (2, "zdyn", "CODE", True, 0x8000),
                                (3, "lvl", "DATA", False, 0xC000)])
        out = [(r["id"], r["kind"], r["zone"], r["link_base"], r["bss_size"])
               for r in self.report["segments"]]
        self.assertEqual(out[1], (2, "CODE", 1, 0x8000, 0))
        self.assertEqual(self.placement["bank_table"]
                         ["ordinal_to_segment"][:3], [1, 0, 0])

    def test_the_image_is_its_areas_in_place_order_with_zero_storage(self):
        payload = self.program.payload(self.report, 2)
        self.assertEqual(payload, bytes(8) + bytes((0x55, 0xAA, 1, 2, 3, 4)))
        self.assertEqual(self.sym["_dyn_buf"], 0x8000)
        self.assertEqual(self.sym["_dyn_tab"], 0x800A)

    def test_permanent_references_hold_the_rule(self):
        self.assertEqual(exeplace.verify(
            self.placement["objects"], "mk2", data_only=[2]), [])

    def test_the_report_and_declaration_name_it(self):
        with open(os.path.join(self.program.place, "placement.txt")) as h:
            text = h.read()
        self.assertIn("OVERLAYS=ova@exec DATASEGS=zdyn@exec:lvl@story "
                      "PLACE=ova.rel=ova:dyn2.rel=zdyn:dyn1.rel=zdyn:"
                      "lvl.rel=lvl", text)
        self.assertIn("segment 2 'zdyn' CODE data-only in zone 1 at 8000h: "
                      "14 of 16384 bytes", text)

    def test_zones_h_names_it(self):
        zones = exepack.parse_zones(DYN_ARGS["zones"])
        text = exepack.zones_header(zones, exepack.parse_segments(
            DYN_ARGS["overlays"], DYN_ARGS["datasegs"], zones))
        self.assertIn("SEG_ZDYN", text)
        self.assertRegex(text, r"#define SEG_ZDYN\s+2u")
        self.assertRegex(text, r"#define SEG_LVL\s+3u")


class TestMk2DataOnlyRefusals(unittest.TestCase):
    def refusal(self, generated, **kw):
        program = mk2_program(self, ("crt0.asm", "lvl.c"), generated)
        args = dict(DYN_ARGS)
        args.update(kw)
        with self.assertRaises(exeplace.PlaceError) as caught:
            program.placed(**args)
        return str(caught.exception)

    def test_code_in_it_is_refused_naming_the_source(self):
        message = self.refusal(dict(DYN, **{
            "dyn1.c": "int dyn_f(void)\n{\n    return 3;\n}\n"
                      "const unsigned char dyn_tab[4] = { 1 };\n"}))
        self.assertIn("dyn1.rel: pinned to data-only segment 'zdyn', but "
                      "it holds", message)

    def test_a_call_into_it_is_refused(self):
        message = self.refusal(dict(DYN, **{
            "main.c": "extern unsigned char dyn_buf[8];\n"
                      "int main(void)\n{\n    __asm\n    call _dyn_buf\n"
                      "    __endasm;\n    return dyn_buf[0];\n}\n"}))
        self.assertIn("call _dyn_buf from permanent into zdyn: a call into "
                      "data-only segment 'zdyn'", message)

    def test_over_its_zone_is_refused_naming_the_units(self):
        message = self.refusal(dict(DYN, **{
            "dyn2.asm": "\t.module dyn2\n\t.area _DATA\n_dyn_buf::\n"
                        "\t.ds 17000\n"}))
        self.assertIn("segment 'zdyn' holds 17004 bytes, over its "
                      "16384-byte zone exec", message)
        self.assertIn("dyn2.rel data (17000)", message)


PRIV = {
    "main.c": "int ova_f(int x);\nint main(void)\n{\n"
              "    return ova_f(1);\n}\n",
    "ova.c": "static unsigned char buf[40];\n"
             "const unsigned char ova_tab[4] = { 9, 8, 7, 6 };\n"
             "int ova_f(int x)\n{\n    buf[x] = ova_tab[x];\n"
             "    return buf[x];\n}\n"}
PRIV_ARGS = {"zones": "exec=4+2/code", "overlays": "ova@exec",
             "datasegs": "", "stack_top": 0xE000, "pins": {"ova.rel": "ova"}}


class TestMk2Private(unittest.TestCase):
    """PRIVATE=: a source pinned to a CODE segment keeps its data and
    constants in that segment."""

    def built(self, generated=PRIV, **kw):
        program = mk2_program(self, ("crt0.asm",), generated)
        args = dict(PRIV_ARGS)
        args.update(kw)
        placement, report = program.build(**args)
        return program, placement, report

    def test_its_data_and_constants_link_in_its_segment(self):
        program, placement, report = self.built(private=("ova.rel",))
        sym = program.symbols()
        self.assertTrue(0x8000 <= sym["_ova_tab"] < 0xC000)
        ova = placement["segments"][0]
        self.assertEqual((ova["name"], ova["bss"]), ("ova", 40))
        self.assertEqual(sum(r["const"] + r["data"]
                             for r in placement["runs"]), 0)
        self.assertEqual(exeplace.verify(placement["objects"], "mk2"), [])
        self.assertEqual(self.payload_tab(program, report, sym),
                         bytes((9, 8, 7, 6)))

    def payload_tab(self, program, report, sym):
        payload = program.payload(report, 1)
        at = sym["_ova_tab"] - 0x8000
        return payload[at:at + 4]

    def test_without_it_the_declaration_places_as_before(self):
        program, placement, _report = self.built()
        self.assertLess(program.symbols()["_ova_tab"], 0x8000)
        self.assertEqual(placement["segments"][0]["bss"], 0)
        self.assertEqual(sum(r["const"] + r["data"]
                             for r in placement["runs"]), 44)

    def test_a_reference_from_another_segment_is_refused(self):
        program = mk2_program(self, ("crt0.asm",), dict(PRIV, **{
            "main.c": "extern const unsigned char ova_tab[4];\n"
                      "int ova_f(int x);\nint main(void)\n{\n"
                      "    return ova_tab[0] + ova_f(1);\n}\n"}))
        with self.assertRaises(exeplace.PlaceError) as caught:
            program.placed(private=("ova.rel",), **PRIV_ARGS)
        message = str(caught.exception)
        self.assertIn("refers to its const symbol _ova_tab, outside "
                      "segment 'ova' (permanent)", message)
        self.assertIn("main.rel code", message)

    def test_an_unpinned_source_is_refused(self):
        program = mk2_program(self, ("crt0.asm",), PRIV)
        with self.assertRaises(exeplace.PlaceError) as caught:
            program.placed(private=("main.rel",), **PRIV_ARGS)
        self.assertIn("is not pinned to a CODE segment", str(caught.exception))


HELD_LIB = {
    # The member reached through a pointer: it installs its static
    # function as the library's hook (as kres_catalog.rel does).
    "hk.c": "extern int (*lib_hook)(int);\n"
            "static int hk_cb(int x)\n{\n    return x + 1;\n}\n"
            "int hk_install(void)\n{\n    lib_hook = hk_cb;\n"
            "    return 0;\n}\n",
    # The member that calls through the hook (as kres_util.rel does).
    "ut.c": "int (*lib_hook)(int);\n"
            "int ut_call(int x)\n{\n    return lib_hook(x);\n}\n"}
HELD_MAIN = ("int hk_install(void);\nint ut_call(int x);\n"
             "int main(void)\n{\n    hk_install();\n"
             "    return ut_call(1);\n}\n")
HK, UT = "libh.lib(hk.rel)", "libh.lib(ut.rel)"
HELD_ARGS = {"zones": "exec=4+2/code", "overlays": "ova@exec:ovb@exec",
             "stack_top": 0xE000}


class LibProgram(Mk2Program):
    """A placed program linking the library libh.lib (HELD_LIB): pins and
    declarations name its members as lib<name>.lib(<member>.rel)."""

    def __init__(self, main=HELD_MAIN):
        call_hl = "\t.module callhl\n\t.area _CODE\n___sdcc_call_hl::\n" \
                  "\tjp\t(hl)\n"
        Mk2Program.__init__(self, ("crt0.asm",), {
            "main.c": main, "callhl.asm": call_hl})
        members = []
        for name, text in HELD_LIB.items():
            src = os.path.join(self.dir, name)
            with open(src, "w") as handle:
                handle.write(text)
            members.append(os.path.splitext(src)[0] + ".rel")
            subprocess.run(["sdcc", "-mz80", "-c", "--nostdinc", src, "-o",
                            members[-1]], check=True, cwd=self.dir,
                           stdout=subprocess.DEVNULL)
        lib = os.path.join(self.dir, "libh.lib")
        subprocess.run(["sdar", "-rc", lib] + members, check=True,
                       cwd=self.dir)
        with open(self.lk) as handle:
            lines = handle.read().splitlines()
        lines.insert(lines.index("-e"), "-l " + lib)
        with open(self.lk, "w") as handle:
            handle.write("\n".join(lines) + "\n")

    def name(self, unit):
        return unit if ".lib(" in unit else self.obj(unit)

    def placed(self, stack=256, zones="", overlays="", datasegs="",
               stack_top=0xE000, pins=None, permanent=(), declared=None,
               private=()):
        return exeplace.placed_link_mk2(
            self.lk, self.place, stack,
            set(self.obj(p) for p in permanent),
            {self.name(k): v for k, v in (pins or {}).items()},
            dict(declared or {}), exeplace.HEADROOM,
            exepack.parse_zones(zones), overlays, datasegs, stack_top, [])


class TestMk2HeldMembers(unittest.TestCase):
    """A pointer member the SDK declares with the members that call
    through its pointers (MEMBER@CALLER+CALLER, mk/kos.mk) may be pinned
    to a CODE segment: its callers go with it, and the placer refuses a
    caller or an address of it anywhere else."""

    def program(self, main=HELD_MAIN):
        program = LibProgram(main)
        self.addCleanup(shutil.rmtree, program.dir)
        return program

    def refusal(self, program=None, **kw):
        program = program or self.program()
        args = dict(HELD_ARGS)
        args.update(kw)
        with self.assertRaises(exeplace.PlaceError) as caught:
            program.placed(**args)
        return str(caught.exception)

    @staticmethod
    def where(placement, module):
        return [w for p, w in placement["units"].items()
                if p.endswith("_%s.rel" % module)][0]

    def test_the_member_and_its_callers_share_the_pinned_segment(self):
        program = self.program()
        placement, report = program.build(
            pins={HK: "ova"}, declared={HK: (UT,)},
            **dict(HELD_ARGS, overlays="ova@exec"))
        self.assertEqual((self.where(placement, "hk"),
                          self.where(placement, "ut")), ("ova", "ova"))
        self.assertEqual(exeplace.verify(placement["objects"], "mk2"), [])
        self.assertEqual([r["id"] for r in report["segments"]], [1])
        with open(os.path.join(program.place, "placement.txt")) as handle:
            text = handle.read()
        self.assertRegex(text, r"code +libh\.lib\(ut\.rel\) +calls "
                         r"through the pointers of libh\.lib\(hk\.rel\)")

    def test_unpinned_it_is_permanent_as_without_callers(self):
        program = self.program()
        with_callers = program.placed(pins={"main.rel": "ova"},
                                      declared={HK: (UT,)}, **HELD_ARGS)
        without = program.placed(pins={"main.rel": "ova"},
                                 declared={HK: ()}, **HELD_ARGS)
        self.assertEqual(with_callers, without)
        self.assertEqual(self.where(with_callers, "hk"), "permanent")

    def test_a_caller_in_another_segment_is_refused(self):
        message = self.refusal(pins={HK: "ova", UT: "ovb"},
                               declared={HK: (UT,)})
        self.assertIn("libh.lib(hk.rel): pinned to segment 'ova', but "
                      "libh.lib(ut.rel) calls through its pointers from "
                      "ovb (pin)", message)

    def test_a_permanent_caller_is_refused(self):
        message = self.refusal(pins={HK: "ova", UT: "permanent"},
                               declared={HK: (UT,)})
        self.assertIn("libh.lib(ut.rel) calls through its pointers from "
                      "permanent (pinned permanent)", message)

    def test_an_address_taken_outside_the_segment_is_refused(self):
        program = self.program(HELD_MAIN.replace(
            "int main(void)", "void *grab(void)\n{\n    return "
            "(void *)hk_install;\n}\nint main(void)"))
        message = self.refusal(program, pins={HK: "ova", "main.rel": "ovb"},
                               declared={HK: (UT,)})
        self.assertIn("addr _hk_install from ovb into ova: an address of "
                      "code in a segment", message)

    def test_a_member_declared_without_callers_stays_refused(self):
        message = self.refusal(pins={HK: "ova"}, declared={HK: ()})
        self.assertIn("libh.lib(hk.rel): pinned to segment 'ova', but its "
                      "code is permanent: the SDK declares it reached "
                      "through function pointers", message)

    def test_the_declaration_names_the_callers_in_the_library(self):
        _res, _pins, declared, _head = exeplace.split_args([
            "--declared=libkres.lib(kres_reader.rel)",
            "--declared=libkres.lib(kres_xmem.rel@kres_load.rel+"
            "kres_catalog.rel)"])
        self.assertEqual(declared, {
            "libkres.lib(kres_reader.rel)": (),
            "libkres.lib(kres_xmem.rel)": ("libkres.lib(kres_load.rel)",
                                           "libkres.lib(kres_catalog.rel)")})


class TestMk2Options(unittest.TestCase):
    def test_the_options_reach_the_placer(self):
        opts, rest = exeplace.option_args(
            ["a.rel", "--zones=exec=4+2/code", "--overlays=vm@exec",
             "--datasegs=", "--stack-top=0x4000", "--board=mk2", "b.rel=vm",
             "--private=b.rel", "--private=c.rel"])
        self.assertEqual(rest, ["a.rel", "b.rel=vm"])
        self.assertEqual(opts, {"zones": "exec=4+2/code", "overlays":
                                "vm@exec", "datasegs": "", "stack-top":
                                "0x4000", "board": "mk2",
                                "private": "b.rel:c.rel"})

    def test_the_permanent_runs_avoid_every_zone_and_the_stack(self):
        runs = exeplace.permanent_runs
        self.assertEqual(runs((), 0xDF00), [(0x0100, 0xDF00)])
        self.assertEqual(runs(exepack.parse_zones("exec=4+2/code"), 0xDF00),
                         [(0x0100, 0x8000), (0xC000, 0xDF00)])
        self.assertEqual(runs(exepack.parse_zones("lo=1+1:hi=3+1/code"),
                              0xA000),
                         [(0x0100, 0x2000), (0x4000, 0x6000),
                          (0x8000, 0xA000)])
        self.assertEqual(runs(exepack.parse_zones("story=2+5"), 0x3D00),
                         [(0x0100, 0x3D00)])

    def test_zones_h_names_the_segment_ids(self):
        zones = exepack.parse_zones(P1["zones"])
        text = exepack.zones_header(zones, exepack.parse_segments(
            P1["overlays"], P1["datasegs"], zones))
        defines = dict(re.findall(r"#define (\w+)\s+(\S+)", text))
        self.assertEqual(defines["ZONE_EXEC_USE"], "ZONE_USE_CODE")
        self.assertEqual(defines["ZONE_STORY_USE"], "ZONE_USE_DATA")
        self.assertEqual({k: v for k, v in defines.items()
                          if k.startswith("SEG_")},
                         {"SEG_OVA": "1u", "SEG_OVB": "2u", "SEG_OVC": "3u",
                          "SEG_LVL": "4u"})


KOS_MK = os.path.join(ROOT, "mk", "kos.mk")


class TestLibraryPointers(unittest.TestCase):
    """The SDK declares the library members reached through function
    pointers (mk/kos.mk): their tables sit in the library's code, where
    the relocations do not show them."""

    def declared(self):
        """{library: {member: [callers]}} of KOS_POINTER_MEMBERS_*."""
        with open(KOS_MK) as handle:
            text = handle.read().replace("\\\n", " ")
        out = {}
        for m in re.finditer(r"^KOS_POINTER_MEMBERS_(\w+)\s*:=(.*)$",
                             text, re.M):
            out[m.group(1)] = {}
            for item in m.group(2).split():
                member, _at, callers = item.partition("@")
                out[m.group(1)][member] = [c for c in callers.split("+")
                                           if c]
        return out

    def test_every_declared_member_is_in_its_library(self):
        libs = os.path.join(BUILD, "sdk")
        if not os.path.exists(os.path.join(libs, "libtui.lib")):
            self.fail("required native artifact missing; run make")
        declared = self.declared()
        self.assertIn("tui_mouse.rel", declared["tui"])
        for name, members in declared.items():
            have = [m for m, _t in exeplace.read_archive(
                os.path.join(libs, "lib%s.lib" % name))]
            for member, callers in members.items():
                self.assertIn(member, have)
                for caller in callers:
                    self.assertIn(caller, have)

    def test_libkres_names_the_callers_of_its_placeable_members(self):
        kres = self.declared()["kres"]
        self.assertEqual(kres["kres_catalog.rel"], ["kres_util.rel"])
        self.assertEqual(kres["kres_xmem.rel"],
                         ["kres_load.rel", "kres_catalog.rel"])
        self.assertEqual(kres["kres_reader.rel"], [])

    def zones(self, program):
        path = os.path.join(BUILD, program, "place", "placement.json")
        if not os.path.exists(path):
            self.fail("required native artifact missing; run make")
        with open(path) as handle:
            placement = json.load(handle)
        with open(os.path.join(BUILD, program, "place",
                               "placement.txt")) as handle:
            report = handle.read()
        zones = {os.path.basename(p)[4:]: z
                 for p, z in placement["units"].items()}
        return zones, report

    def test_a_pin_written_with_its_parentheses_links(self):
        """tui_mplaced pins libtui.lib(tui_mouse.rel)=permanent, unquoted
        in the Makefile."""
        zones, _report = self.zones("tui_mplaced")
        self.assertEqual(zones["tui_mouse.rel"], "permanent")

    def test_a_placed_program_gets_the_mouse_member_resident_unpinned(self):
        """tui_mdeclared pins only its own source: the mouse member is
        permanent because the SDK declares it."""
        zones, report = self.zones("tui_mdeclared")
        self.assertEqual(zones["tui_mouse.rel"], "permanent")
        self.assertRegex(report, r"code +libtui\.lib\(tui_mouse\.rel\) +"
                         r"the SDK declares it reached through function pointers")


class TestMk2Headroom(unittest.TestCase):
    def layout(self):
        zones = exepack.parse_zones("exec=4+2/code")
        return zones, exepack.parse_segments("one@exec:two@exec", "", zones)

    def test_headroom_accounts_for_every_generated_veneer(self):
        zones = exepack.parse_zones("exec=4+3/code")
        segments = exepack.parse_segments("one@exec:two@exec", "", zones)
        expected = {
            0: ({"aa", "bb", "cc", "dd", "ee"}, 0),
            64: ({"aa", "bb", "dd", "ee"}, 64),
            200: ({"aa", "dd", "ff"}, 204),
        }
        sizes = {"aa": 3896, "bb": 128, "cc": 64, "dd": 32, "ee": 20, "ff": 8}
        for headroom, (kept, slack) in expected.items():
            with self.subTest(headroom=headroom):
                modules = [leaf("main", 28000), caller("a", 7000, ["_b"]),
                           caller("b", 7000, ["_a"])]
                modules.extend(leaf(name, size) for name, size in sizes.items())
                plan, edges = exeplace.mk2_place(modules, 256, 0x8000, zones, segments,
                    set(), {"main.rel": "permanent", "a.rel": "one", "b.rel": "two"}, headroom=headroom)
                need, bad = exeplace.mk2_veneers(plan, edges)
                self.assertFalse(bad)
                self.assertEqual(dict(need), {"_b": "two", "_a": "one"})
                self.assertEqual(plan.runs, [(0x0100, 0x7F00)])
                self.assertEqual(exeplace.fixed_bytes(plan, 0), 104)
                actual = {name for name in sizes if plan.where[(name + ".rel", "code")] == "permanent"}
                self.assertEqual(actual, kept)
                used = 28000 + sum(sizes[name] for name in actual)
                self.assertEqual(0x7F00 - 0x0100 - 104 - 2 * 6 - used, slack)
                self.assertIsNotNone(exeplace.pack_runs(plan, 2, slack))
                self.assertIsNone(exeplace.pack_runs(plan, 2, slack + 1))
                self.assertIsNotNone(exeplace.pack_runs(plan, 0, slack + 12))
                for name in set(sizes) - kept:
                    self.assertIn(plan.where[(name + ".rel", "code")], ("one", "two"))

    def test_the_headroom_option_reaches_the_native_placer(self):
        self.assertEqual(exeplace.HEADROOM, 64)
        self.assertEqual(exeplace.split_args(["a.rel", "--headroom=200"])[3], 200)
        self.assertEqual(exeplace.split_args(["a.rel"])[3], 64)

    def test_permanent_pins_that_overflow_name_their_units(self):
        zones, segments = self.layout()
        with self.assertRaises(exeplace.PlaceError) as caught:
            exeplace.mk2_place([leaf("alpha", 30000), leaf("beta", 30000)], 256,
                0xE000, zones, segments, set(), {"alpha.rel": "permanent", "beta.rel": "permanent"})
        for name in ("alpha.rel", "beta.rel"):
            self.assertIn(name, str(caught.exception))


class TestUnplaced(unittest.TestCase):
    def test_a_program_that_fits_links_as_written(self):
        lk = os.path.join(BUILD, "gfxtest", "gfxtest.lk")
        if not os.path.exists(lk):
            self.fail("required native artifact missing; run make")
        with open(os.path.join(BUILD, "gfxtest", "place",
                               "placed.lk")) as handle:
            placed = handle.read()
        with open(lk) as handle:
            self.assertEqual(handle.read(), placed)
        with open(os.path.join(BUILD, "gfxtest", "place",
                               "placement.json")) as handle:
            self.assertIsNone(json.load(handle))


if __name__ == "__main__":
    unittest.main()
