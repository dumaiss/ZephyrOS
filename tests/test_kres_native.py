#!/usr/bin/env python3
"""The KRES KonaOS edition: native replays on the production image.

Boots the production image with a writable card, runs krestest and
kresread from the shell and checks their printed outcomes, then reads
the containers the runs left on the card back with the host tool:

- host to native: a container packed by `build-mk2/sys/host/kres pack` is read
  by `krestest read`, and its checksums match;
- native build: `krestest build` makes a sealed container the host
  tool verifies, byte for byte;
- native to host: `krestest edit` makes a container the host tool
  verifies; B extracts to the written pattern; the growth moved B to a
  fresh extent (the old one is unreferenced) and the commit advances
  the area and generation;
- the two-slot rule, from the same run: a container opens beside a
  direct file, a second container is refused;
- growth and commit: the same run compacted shortens the file
  (truncate), keeps B intact and leaves no recovery name;
- mid-flush cutoff: an `edit2` replay stopped after the second
  catalog-area write still verifies, with the previous catalog (B
  intact);
- sealed and read-only: writes and creates are refused and the
  container is unchanged;
- the read-only link: kresread's map links only the read path and the
  adapter's read side - no mutation member and no XMEM catalog store;
- a large catalog: a host-packed container of 1,024 resources opens
  read-only, walks in name order and finds every resource by binary
  search; misses are refused;
- catalog growth on the card: 40 resources created across four commits
  relocate the catalog each time, the host tool verifies and reads the
  result, and on-card compaction reclaims the abandoned areas.

- the catalog cache and the stepwise loader (native kresload):
  a host-packed container's catalog cached in an XMEM object, a sorted
  walk, every resource by name with no adapter read during the lookups
  and its bytes checked; one resource loaded in steps of 1 byte to
  4 KiB into memory and into an XMEM object through
  views (byte for byte, no view left), a cancel mid-load leaving nothing
  to step; the cached lookup's cost in a catalog of West of
  House's shape, against the 5 ms target, and the loader's 2 KiB step
  beside kres_read_direct (informational).

The card holds KEEP.TXT untouched in every run, exactly as the
filesystem suite's runs do.

Run with: `python3 -m unittest tests.test_kres_native`.
"""

import os
import re
import subprocess
import sys
import tempfile
import unittest
from tests.required import require

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from replay import SHELL_PROMPT  # noqa: E402
from test_hwtest_sim import HwtestReplay  # noqa: E402
from test_mk2_shell import (CARD_PROMPT, MK2_DIR, MK2_IMAGE,  # noqa: E402
                            MK2_MAP, Mk2ShellReplay)
from z80sim import IocCommandPeer, read_symbols  # noqa: E402

TOOL = os.path.join(ROOT, "build-mk2", "sys", "host", "kres")
KRESTEST_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "krestest.exe")
KRESREAD_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "kresread.exe")
KRESREAD_MAP = os.path.join(ROOT, "build-mk2", "sys", "user", "kresread",
                            "kresread.map")
KRESLOAD_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "kresload.exe")
MK2_USER = os.path.join(ROOT, MK2_DIR, "sys", "user")
KRESLOAD_MK2_EXE = os.path.join(MK2_USER, "kresload.exe")
KRESLOAD_MK2_MAP = os.path.join(MK2_USER, "kresload", "kresload.map")

KEEP_NAME = "KEEP.TXT"
KEEP_CONTENT = b"keep me on the card"

CMD_FS2_WRITE = 0x3E

# The krestest.c patterns and their checksums.
INFO_BYTES = 64
DATA_BYTES = 1500
EDIT_BYTES = 1000


def pattern_info():
    return bytes((i * 3 + 1) & 0xFF for i in range(INFO_BYTES))


def pattern_data(count=DATA_BYTES):
    return bytes((i * 7 + 5) & 0xFF for i in range(count))


INFO_SUM = sum(pattern_info()) & 0xFFFF
DATA_SUM = sum(pattern_data()) & 0xFFFF
EDIT_SUM = sum(pattern_data(EDIT_BYTES)) & 0xFFFF

# The layout facts the host-side assertions parse (kres_layout.h):
# the header fields, and a fresh container's catalog areas (one record
# each, at records 1 and 2), in bytes.
HDR_RES_COUNT = 0x12
HDR_NEXT_RECORD = 0x14
HDR_ACTIVE_AREA = 0x10
HDR_GENERATION = 0x0C
HDR_CAT_B_START = 0x24
ENT_START = 0x30
ENT_ALLOCATED = 0x34
ENT_USED = 0x38
AREA_A_BASE = 1 * 512
AREA_B_BASE = 2 * 512
DATA_BASE_MUT = 3 * 512

# The large catalog: resource i is "R%04d" with (i % 200) bytes, byte
# j being (i * 7 + j) & 0xFF (krestest many).
MANY = 1024


def pattern_many(i):
    return bytes((i * 7 + j) & 0xFF for j in range(i % 200))


def get16(data, offset):
    return int.from_bytes(data[offset:offset + 2], "little")


def get32(data, offset):
    return int.from_bytes(data[offset:offset + 4], "little")


class KresPeer(IocCommandPeer):
    """The card peer, recording every FS2 write's offset so the
    mid-flush cutoff can stop after exactly two catalog records."""

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.fs2_write_offsets = []

    def _fs2_write(self, seq, data):
        self.fs2_write_offsets.append(
            int.from_bytes(bytes(data[2:6]), "little"))
        return super()._fs2_write(seq, data)


class KresReplay(HwtestReplay):
    """The production image and the card with krestest and kresread."""

    def setUp(self):
        self.load_image()
        for path in (KRESTEST_EXE, KRESREAD_EXE):
            if not os.path.exists(path):
                self.fail("%s missing; run make" % path)

    def start(self, files):
        """Boot to the card shell with `files` on the card plus the
        two programs and the keep file."""
        card = {KEEP_NAME: KEEP_CONTENT}
        card.update(files)
        with open(KRESTEST_EXE, "rb") as handle:
            card["KRESTEST.EXE"] = handle.read()
        with open(KRESREAD_EXE, "rb") as handle:
            card["KRESREAD.EXE"] = handle.read()
        z = self.make_cpu()
        z.hid = z.ioc_peer = KresPeer(fs2_media=True, fs2_files=card)
        self.boot_to_shell(z, prompt=SHELL_PROMPT)
        return z

    def run_command(self, z, command, until, since, limit=None):
        z.hid.hid_queue.extend(command.encode("ascii") + b"\r")
        if limit is None:
            self.run_to(z, until, since=since)
        else:
            self.run_to(z, until, since=since, limit=limit)

    def run_krestest(self, z, mode, until, since):
        self.run_command(z, "/fs/krestest.exe " + mode, until, since)

    def card_bytes(self, z, name):
        self.assertIn((name,), z.ioc_peer.fs2_files,
                      "the card holds %s" % name)
        return bytes(z.ioc_peer.fs2_files[(name,)])

    def card_has(self, z, name):
        return (name,) in z.ioc_peer.fs2_files

    # -- host tool wrappers -------------------------------------------
    def run_tool(self, *args, **kwargs):
        return subprocess.run([TOOL] + list(args), check=True,
                              capture_output=True, **kwargs)

    def tool_bytes(self, container, name):
        """The host tool's extract of `name`, byte for byte."""
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "out.bin")
            self.run_tool("extract", container, name, out)
            with open(out, "rb") as handle:
                return handle.read()

    # -- entry-line helpers -------------------------------------------
    @staticmethod
    def entry_lines(trace, prefix):
        """A dict of name -> (length, sum, result) from the printed
        entry lines."""
        entries = {}
        for line in trace.splitlines():
            parts = line.split(" ")
            if len(parts) != 6 or parts[0] != prefix + ":":
                continue
            if parts[1] != "entry":
                continue
            entries[parts[2]] = (int(parts[3]), int(parts[4]))
        return entries

    def line_value(self, trace, label, prefix="krestest"):
        """The integer printed after `label` on its line, or None."""
        for line in trace.splitlines():
            parts = line.split(" ")
            if len(parts) == 3 and parts[0] == prefix + ":" and \
                    parts[1] == label:
                return int(parts[2])
        return None


# kresload's container: CACHE_N resources R0000.. (pattern_many) and
# ZBIG (BIG_BYTES of pattern_big).
CACHE_N = 413
BIG_BYTES = 10000


def pattern_big(start=0, count=BIG_BYTES):
    return bytes((j * 11 + (j >> 8) + 7) & 0xFF
                 for j in range(start, start + count))


def pack(files):
    """A sealed container of `files` (name -> bytes) from the host
    tool."""
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "src")
        os.mkdir(src)
        for name, data in files.items():
            with open(os.path.join(src, name), "wb") as handle:
                handle.write(data)
        packed = os.path.join(tmp, "out.kpr")
        subprocess.run([TOOL, "pack", src, packed], check=True,
                       capture_output=True)
        with open(packed, "rb") as handle:
            return handle.read()


def hash_slots(entries):
    """The catalog cache's hash slots: a power of two at least twice the
    entries."""
    slots = 2
    while slots < 2 * entries:
        slots <<= 1
    return slots


def cache_container():
    files = {"R%04d" % i: pattern_many(i) for i in range(CACHE_N)}
    files["ZBIG"] = pattern_big()
    return pack(files)


class CacheChecks:
    """The native cache mode's memory and view-loader outcomes."""

    def check_cache_trace(self, trace):
        values = {}
        loads = []
        xloads = []
        for line in trace.splitlines():
            parts = line.split(" ")
            if not parts or parts[0] != "kresload:":
                continue
            if parts[1] == "cache-load":
                loads.append(tuple(int(v) for v in parts[2:]))
            elif parts[1] == "cache-xload":
                xloads.append(tuple(int(v) for v in parts[2:]))
            else:
                values[parts[1]] = [int(v) for v in parts[2:]]
        self.assertEqual(values["cache-open"], [0])
        self.assertEqual(values["cache-bytes"],
                         [0, (CACHE_N + 1) * 14 + 2 * hash_slots(CACHE_N + 1)],
                         "every entry packed to 5 + 9 bytes, 2 a slot")
        self.assertEqual(values["cache-catalog"], [0])
        self.assertEqual(values["cache-walk"], [CACHE_N + 1])
        self.assertEqual(values["cache-lookup-reads"], [0],
                         "no adapter read in any lookup")
        self.assertEqual(values["cache-bad"], [0])
        self.assertEqual(values["cache-big"], [0, BIG_BYTES])
        # (step, bytes, steps, last result, mismatches)
        self.assertEqual(loads, [(1, 64, 64, 0, 0), (7, 1000, 143, 0, 0),
                                 (512, 4096, 8, 0, 0),
                                 (4096, 4096, 1, 0, 0),
                                 (4096, 3, 1, 0, 0)])
        # The cancel: the step before it loaded 512 bytes; after it
        # nothing is left to step and nothing is read.
        self.assertEqual(values["cache-cancel"], [512, 0, 0])
        self.assertGreaterEqual(values["cache-xobject"][0], 1)
        # (step, bytes, last result, mismatches, view id left)
        self.assertEqual(xloads, [(4096, BIG_BYTES, 0, 0, 0),
                                  (2048, BIG_BYTES, 0, 0, 0),
                                  (8192, BIG_BYTES, 0, 0, 0),
                                  (7, 700, 0, 0, 0),
                                  (512, 1000, 0, 0, 0)])
        # Kept view: (step, bytes, last result, mismatches read
        # through the view after each step, kept after the last,
        # view id after the cancel).
        self.assertEqual(values["cache-xkeep"],
                         [2048, BIG_BYTES, 0, 0, 1, 0])
        self.assertEqual(values["cache-xcancel"], [4096, 0, 0])
        # A whole resource into the object: its size and bytes;
        # longer than max; missing.
        self.assertEqual(values["cache-xget"],
                         [BIG_BYTES, 0, -6, -5])
        self.assertEqual(values["cache-close"], [0])


class TestKresNative(KresReplay):
    def test_host_to_native_read_readonly_and_read_map(self):
        """Host-packed container -> krestest read; readonly refusals;
        kresread (the read-only link program) on the card."""
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(tmp, "src")
            os.mkdir(src)
            for name, content in (("INFO", pattern_info()),
                                  ("DATA", pattern_data())):
                with open(os.path.join(src, name), "wb") as handle:
                    handle.write(content)
            built = os.path.join(tmp, "BUILT.KPR")
            self.run_tool("pack", src, built)
            with open(built, "rb") as handle:
                packed = handle.read()

        z = self.start({"BUILT.KPR": packed})
        since = len(z.glyphs)
        self.run_krestest(z, "read", "krestest: read-close 0", since)
        trace = self.trace(z, since)
        self.assertNotIn("FAIL", trace)
        self.assertEqual(self.line_value(trace, "read-open"), 0)
        entries = self.entry_lines(trace, "krestest")
        self.assertEqual(entries, {"INFO": (INFO_BYTES, INFO_SUM),
                                   "DATA": (DATA_BYTES, DATA_SUM)})

        since = len(z.glyphs)
        self.run_krestest(z, "readonly", "krestest: readonly-close 0",
                          since)
        trace = self.trace(z, since)
        self.assertEqual(self.line_value(trace, "readonly-open"), 0)
        self.assertEqual(self.line_value(trace, "readonly-get"), 0)
        self.assertEqual(self.line_value(trace, "readonly-sum"), DATA_SUM)
        # The read-opened resource refuses the write (EINVAL), the
        # sealed container refuses the create (EROFS).
        self.assertEqual(self.line_value(trace, "readonly-write"), -2)
        self.assertEqual(self.line_value(trace, "readonly-create"), -20)
        self.assertEqual(self.card_bytes(z, "BUILT.KPR"), packed,
                         "the sealed container is unchanged")

        # The read-only program runs against the same container.
        since = len(z.glyphs)
        self.run_command(z, "/fs/kresread.exe", "kresread: close 0",
                         since)
        trace = self.trace(z, since)
        self.assertEqual(self.line_value(trace, "open", prefix="kresread"),
                         0)
        entries = self.entry_lines(trace, "kresread")
        self.assertEqual(entries, {"INFO": (INFO_BYTES, INFO_SUM),
                                   "DATA": (DATA_BYTES, DATA_SUM)})

        # Back at the shell's prompt.
        self.run_to(z, SHELL_PROMPT, since=since)

    def test_read_only_link_splits_the_members(self):
        """kresread's map carries the read path, the adapter's read
        side and the cache - and nothing mutation-side."""
        with open(KRESREAD_MAP, encoding="latin-1") as handle:
            text = handle.read()
        for module in ("kres_util.rel", "kres_read.rel",
                       "kres_adapter.rel"):
            self.assertIn("[ %s ]" % module, text,
                          "the reader links %s" % module)
        for module in ("kres_cache_xmem.rel", "kres_mut.rel",
                       "kres_build.rel"):
            self.assertNotIn("[ %s ]" % module, text,
                             "the reader links no %s" % module)
        for symbol in ("_kres_install_mut", "_kres_create_container",
                       "_kres_flush", "_kres_compact", "_kres_verify",
                       "_kres_extract", "_kres_build_begin",
                       "_kres_write"):
            self.assertIsNone(re.search(r"\b%s\b" % symbol, text),
                              "the reader links no %s" % symbol)

    def _run_edit_boot(self):
        """Boot, run edit, and return (z, post_edit_bytes)."""
        z = self.start({})
        since = len(z.glyphs)
        self.run_krestest(z, "edit", "krestest: edit-close 0", since)
        trace = self.trace(z, since)
        self.assertNotIn("FAIL", trace)
        self.assertEqual(self.line_value(trace, "edit-open"), 0)
        self.assertGreaterEqual(self.line_value(trace,
                                                "edit-extra-open"), 1)
        for label in ("edit-create", "edit-write", "edit-rename",
                      "edit-create2", "edit-delete", "edit-flush",
                      "edit-close"):
            self.assertEqual(self.line_value(trace, label), 0)
        # The two-slot rule: both card slots were held, so the second
        # container open is refused (KOS_EMFILE).
        self.assertEqual(self.line_value(trace, "edit-second-open"), -23)
        return z, self.card_bytes(z, "EDITED.KPR")

    def test_native_to_host_growth_commit_compact_and_extract(self):
        """The edit run, read back by the host tool, then compact and
        extract on the card."""
        z, edited = self._run_edit_boot()
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "EDITED.KPR")
            with open(path, "wb") as handle:
                handle.write(edited)

            # Native to host: verify passes, B extracts byte for byte.
            self.run_tool("verify", path)
            self.assertEqual(self.tool_bytes(path, "B"),
                             pattern_data(EDIT_BYTES))
            listed = self.run_tool("list", path).stdout.decode()
            self.assertIn("%-28s %6u %6u" % ("B", EDIT_BYTES, 4),
                          listed, listed)
            # Growth and commit: the header switched to area B,
            # generation 1, next_record 10, and B lives at a fresh
            # extent (4) - the old extent (3) is unreferenced.
            self.assertEqual(edited[HDR_ACTIVE_AREA], 1)
            self.assertEqual(get32(edited, HDR_GENERATION), 1)
            self.assertEqual(get16(edited, HDR_RES_COUNT), 1)
            self.assertEqual(get32(edited, HDR_NEXT_RECORD), 10)
            self.assertEqual(get32(edited, HDR_CAT_B_START), 2)
            entry = edited[AREA_B_BASE + ENT_START:
                           AREA_B_BASE + ENT_START + 16]
            self.assertEqual(get32(entry, 0), 4)
            self.assertEqual(get32(entry, 4), 4)
            self.assertEqual(get32(entry, 8), EDIT_BYTES)

        # Compaction on the card: shorter (truncate), B intact, the
        # recovery name gone.
        since = len(z.glyphs)
        self.run_krestest(z, "compact", "krestest: verify 0", since)
        trace = self.trace(z, since)
        self.assertEqual(self.line_value(trace, "compact"), 0)
        compacted = self.card_bytes(z, "EDITED.KPR")
        # B's extent starts at record 3: 3 full records plus the
        # 1,000 live bytes (the tail may end in a partial record).
        self.assertEqual(len(compacted), 3 * 512 + EDIT_BYTES,
                         "compact dropped the unreferenced extents")
        self.assertFalse(self.card_has(z, "EDITED#.KPR"),
                         "no recovery name remains")
        self.assertFalse(self.card_has(z, "EDITED$.KPR"),
                         "no temporary name remains")
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "EDITED.KPR")
            with open(path, "wb") as handle:
                handle.write(compacted)
            self.run_tool("verify", path)
            self.assertEqual(self.tool_bytes(path, "B"),
                             pattern_data(EDIT_BYTES))

        # Extract B to a card file.
        since = len(z.glyphs)
        self.run_krestest(z, "extract", "krestest: extract-size 1000",
                          since)
        trace = self.trace(z, since)
        for label in ("extract-open", "extract", "extract-close"):
            self.assertEqual(self.line_value(trace, label), 0)
        self.assertEqual(self.card_bytes(z, "EXTRACT.BIN"),
                         pattern_data(EDIT_BYTES))
        self.run_to(z, SHELL_PROMPT, since=since)

    def test_midflush_cutoff_keeps_the_previous_catalog(self):
        """A replay stopped after the second catalog-area write still
        verifies, with the previous catalog."""
        _, edited = self._run_edit_boot()
        z = self.start({"EDITED.KPR": edited})
        # The flush's catalog write lands in area A (offsets 512..1024)
        # and the header write at offset 0 is the commit point: stop
        # after the catalog write began and before the header.
        peer = z.ioc_peer

        def cutoff(_step):
            area_a = [o for o in peer.fs2_write_offsets
                      if AREA_A_BASE <= o < AREA_B_BASE]
            return 0 not in peer.fs2_write_offsets and len(area_a) >= 1

        z.hid.hid_queue.extend(b"/fs/krestest.exe edit2\r")
        self.assertIsNotNone(self.drive(z, 4_000_000, tick=cutoff,
                                        every=1),
                             "the run reached no mid-flush window")
        cut = self.card_bytes(z, "EDITED.KPR")
        # The header was not committed: still area B, generation 1,
        # one resource, and B verifies with its full bytes.
        self.assertEqual(cut[HDR_ACTIVE_AREA], 1)
        self.assertEqual(get32(cut, HDR_GENERATION), 1)
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "EDITED.KPR")
            with open(path, "wb") as handle:
                handle.write(cut)
            self.run_tool("verify", path)
            listed = self.run_tool("list", path).stdout.decode()
            self.assertIn("%-28s %6u %6u" % ("B", EDIT_BYTES, 4),
                          listed, listed)
            self.assertEqual(self.tool_bytes(path, "B"),
                             pattern_data(EDIT_BYTES))

    def test_native_build_seals_a_container(self):
        """krestest build's sealed container, verified and read back
        by the host tool and by krestest read."""
        z = self.start({})
        since = len(z.glyphs)
        self.run_krestest(z, "build", "krestest: verify 0", since)
        trace = self.trace(z, since)
        self.assertNotIn("FAIL", trace)
        self.assertEqual(self.line_value(trace, "build-begin"), 0)
        self.assertEqual(self.line_value(trace, "build-add"), 0)
        # kres_build_write reports the bytes it took.
        self.assertEqual(self.line_value(trace, "build-write"),
                         INFO_BYTES)
        self.assertEqual(self.line_value(trace, "build-add2"), 0)
        self.assertEqual(self.line_value(trace, "build-write2"), 0)
        self.assertEqual(self.line_value(trace, "build-end"), 0)
        self.assertEqual(self.line_value(trace, "verify"), 0)
        built = self.card_bytes(z, "BUILT.KPR")
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "BUILT.KPR")
            with open(path, "wb") as handle:
                handle.write(built)
            self.run_tool("verify", path)
            self.assertEqual(self.tool_bytes(path, "INFO"),
                             pattern_info())
            self.assertEqual(self.tool_bytes(path, "DATA"),
                             pattern_data())

        since = len(z.glyphs)
        self.run_krestest(z, "read", "krestest: read-close 0", since)
        trace = self.trace(z, since)
        entries = self.entry_lines(trace, "krestest")
        self.assertEqual(entries, {"INFO": (INFO_BYTES, INFO_SUM),
                                   "DATA": (DATA_BYTES, DATA_SUM)})
        self.run_to(z, SHELL_PROMPT, since=since)

    def test_large_catalog_host_to_native(self):
        """1,024 host-packed resources: opened read-only, walked in
        name order, every one found by name, misses refused."""
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(tmp, "src")
            os.mkdir(src)
            for i in range(MANY):
                with open(os.path.join(src, "R%04d" % i), "wb") as handle:
                    handle.write(pattern_many(i))
            packed = os.path.join(tmp, "MANY.KPR")
            self.run_tool("pack", src, packed)
            self.run_tool("verify", packed)
            with open(packed, "rb") as handle:
                image = handle.read()

        z = self.start({"MANY.KPR": image})
        since = len(z.glyphs)
        self.run_command(z, "/fs/krestest.exe many %d" % MANY,
                         "krestest: many-close 0", since,
                         limit=400_000_000)
        trace = self.trace(z, since)
        self.assertEqual(self.line_value(trace, "many-open"), 0)
        self.assertEqual(self.line_value(trace, "many-walk"), MANY)
        self.assertEqual(self.line_value(trace, "many-unsorted"), 0)
        self.assertEqual(self.line_value(trace, "many-lookup-errors"), 0)
        self.assertEqual(self.line_value(trace, "many-miss"), -5)
        self.assertEqual(self.line_value(trace, "many-miss2"), -5)
        entries = self.entry_lines(trace, "krestest")
        for i in (0, MANY // 2, MANY - 1):
            data = pattern_many(i)
            self.assertEqual(entries["R%04d" % i],
                             (len(data), sum(data) & 0xFFFF))
        self.assertEqual(self.card_bytes(z, "MANY.KPR"), image,
                         "the sealed container is unchanged")

    def test_native_catalog_growth_and_compaction(self):
        """40 resources created on the card across four commits: the
        catalog relocates at each, the host tool reads the result, and
        on-card compaction reclaims the abandoned areas."""
        z = self.start({})
        since = len(z.glyphs)
        self.run_krestest(z, "grow", "krestest: grow-verify2", since)
        trace = self.trace(z, since)
        self.assertEqual(self.line_value(trace, "grow-open"), 0)
        self.assertEqual(self.line_value(trace, "grow-result"), 0)
        self.assertEqual(self.line_value(trace, "grow-close"), 0)
        flushes = [line.split()[2:] for line in trace.splitlines()
                   if line.startswith("krestest: grow-flush ")]
        # count, catalog start, catalog records: each commit moved the
        # inactive area to the allocation mark, doubling as needed.
        counts = [int(f[0]) for f in flushes]
        starts = [int(f[1]) for f in flushes]
        records = [int(f[2]) for f in flushes]
        self.assertEqual(counts, [10, 20, 30, 40])
        self.assertEqual(records, [2, 4, 4, 8])
        self.assertEqual(starts, sorted(starts))
        self.assertGreater(starts[0], 2)
        verify = [line.split()[2:] for line in trace.splitlines()
                  if line.startswith("krestest: grow-verify ")][0]
        self.assertEqual(verify[:2], ["0", "40"])
        self.assertGreater(int(verify[2]), 0, "abandoned catalog areas")
        self.assertEqual(self.line_value(trace, "grow-compact"), 0)
        verify2 = [line.split()[2:] for line in trace.splitlines()
                   if line.startswith("krestest: grow-verify2 ")][0]
        self.assertEqual(verify2, ["0", "40", "0"])
        grown = self.card_bytes(z, "GROWN.KPR")
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "GROWN.KPR")
            with open(path, "wb") as handle:
                handle.write(grown)
            out = self.run_tool("verify", path).stdout.decode()
            self.assertIn("resources 40", out)
            self.assertIn(" 0 abandoned", out)
            listed = self.run_tool("list", path).stdout.decode()
            names = [line.split()[0] for line in listed.splitlines()]
            self.assertEqual(names, ["R%04d" % i for i in range(40)])
            for i in (0, 17, 39):
                self.assertEqual(self.tool_bytes(path, "R%04d" % i),
                                 pattern_data(10 + i)[i:i + 10])
        self.run_to(z, SHELL_PROMPT, since=since)


class TestKresCache(KresReplay, CacheChecks):
    """kresload on the Mk2 production image: the catalog cache in
    XMEM and the memory loader."""

    def test_cached_catalog_and_memory_loads(self):
        if not os.path.exists(KRESLOAD_EXE):
            self.fail("%s missing; run make" % KRESLOAD_EXE)
        with open(KRESLOAD_EXE, "rb") as handle:
            program = handle.read()
        image = cache_container()
        z = self.start({"CACHE.KPR": image, "KRESLOAD.EXE": program})
        since = len(z.glyphs)
        self.run_command(z, "/fs/kresload.exe cache %d" % CACHE_N,
                         "kresload: cache-close", since,
                         limit=400_000_000)
        self.check_cache_trace(self.trace(z, since))
        self.assertEqual(self.card_bytes(z, "CACHE.KPR"), image)


# The cached lookup's target: 5 ms at 10 MHz.
LOOKUP_TARGET = 50_000
# The WoH-shaped catalog cache's build, both passes through views:
# 15,500,239 T measured (two sequential catalog reads of 26 KiB are
# about 9.8 M of it) + 10 %.
BUILD_PIN = 17_050_000


def woh_shape():
    """A catalog of West of House's shape: 413 resources, 410 of them
    room-R-state-S.img/.wht pairs (names of 18-21 bytes), the image
    first in the walk 4 KiB long."""
    files = {}
    room, state = 1, 1
    while len(files) < 410:
        stem = "room-%d-state-%d" % (room, state)
        files[stem + ".img"] = bytes(4096 if not files else 16)
        files[stem + ".wht"] = bytes(8)
        state += 1
        if state > 2:
            room, state = room + 1, 1
    files["WoHTitle.img"] = bytes(16)
    files["advent4.pcm"] = bytes(16)
    files["zork1.z3"] = bytes(16)
    return files


@require(os.path.exists(KRESLOAD_MK2_EXE),
                     "make BOARD=mk2 builds kresload")
class TestKresCacheMk2(Mk2ShellReplay, unittest.TestCase, CacheChecks):
    """kresload on the Zephyr-80 Mk2 production image: the catalog
    cache in XMEM, the memory and view loaders, and the costs."""

    def setUp(self):
        self.load_image(MK2_DIR, MK2_IMAGE, MK2_MAP)

    def boot(self, files):
        z = self.make_cpu(True, files)
        self.run_to(z, CARD_PROMPT)
        return z

    def test_cached_catalog_memory_and_view_loads(self):
        with open(KRESLOAD_MK2_EXE, "rb") as handle:
            program = handle.read()
        image = cache_container()
        z = self.boot({"CACHE.KPR": image, "KRESLOAD.EXE": program})
        since = len(z.glyphs)
        z.hid.hid_queue.extend(b"/fs/kresload.exe cache %d\r" % CACHE_N)
        self.run_to_pattern(z, r"\n/> $", limit=1_500_000_000,
                            since=since)
        self.check_cache_trace(self.trace(z, since))
        pool = self.nucleus(self.syms["_kos_views"])
        self.assertEqual([z.phys[pool + 13 * i] & 7 for i in range(16)],
                         [0] * 16, "no view left prepared")
        self.assertEqual(bytes(z.ioc_peer.fs2_files[("CACHE.KPR",)]),
                         image)

    def time_calls(self, z, names, since):
        """Run the time mode to the prompt with each call of `names`
        (the program's own) timed entry to return: [(name, T-states)]
        in call order, interrupt services included."""
        syms = read_symbols(KRESLOAD_MK2_MAP)
        entries = {syms["_" + name]: name for name in names}
        shell_page0 = z.mapper.entries[8]
        pending = {}
        calls = []

        def mine():
            return (z.mapper.dat_bank == 1 and
                    z.mapper.entries[8] != shell_page0)

        def hook(_step):
            if mine():
                # The callee pops its stack arguments: past the return
                # address, SP is above the entry's.
                if z.pc in pending and z.sp > pending[z.pc][2]:
                    name, start, _sp = pending.pop(z.pc)
                    calls.append((name, z.tstates - start))
                elif z.pc in entries:
                    back = z.rd(z.sp) | (z.rd(z.sp + 1) << 8)
                    pending[back] = (entries[z.pc], z.tstates, z.sp)
            return set(entries) | set(pending)

        def tick(_step):
            self.pump(z)
            return bool(re.search(r"\n/> $", "".join(z.glyphs[since:])))

        self.assertIsNotNone(self.drive(z, 1_500_000_000,
                                        watch=set(entries), hook=hook,
                                        tick=tick))
        return calls

    def test_lookup_and_loader_costs(self):
        """A WoH-shaped catalog (413 entries, 52 catalog records): three
        lookups read the catalog (the cost today), the same three cached
        stay within 5 ms each; the loader's 2 KiB steps beside one
        kres_read_direct of 2 KiB (informational)."""
        with open(KRESLOAD_MK2_EXE, "rb") as handle:
            program = handle.read()
        files = woh_shape()
        shape = pack(files)
        width = max(len(name) for name in files) + 9
        names = ["room-1-state-1.img", "room-100-state-2.wht", "zork1.z3"]
        z = self.boot({"SHAPE.KPR": shape, "KRESLOAD.EXE": program})
        since = len(z.glyphs)
        z.hid.hid_queue.extend(("/fs/kresload.exe time /fs/SHAPE.KPR %s\r"
                                % " ".join(names)).encode("ascii"))
        calls = self.time_calls(z, ("kres_get", "kres_cache_catalog",
                                    "kres_catalog_bytes", "kres_load_step",
                                    "kres_read_direct"), since)
        trace = self.trace(z, since)
        self.assertIn("kresload: time-open 0 413", trace)
        self.assertIn("kresload: time-cache 0 %d %d"
                      % (413 * width + 2 * hash_slots(413), width), trace)
        self.assertIn("kresload: time-load 0 2048 2048 2048", trace)
        for name in names:
            self.assertEqual(trace.count("kresload: time-get %s 0\n"
                                         % name), 2, trace)
        gets = [t for name, t in calls if name == "kres_get"]
        self.assertEqual(len(gets), 7, calls)
        uncached, cached = gets[:3], gets[3:6]
        for name, t in calls:
            print("kres cost: %-18s %9d T" % (name, t))
        for t in cached:
            self.assertLessEqual(t, LOOKUP_TARGET,
                                 "a cached lookup %d T (target 5 ms)" % t)
        self.assertGreater(min(uncached), 4 * max(cached))
        # The cache built in place through views: both catalog passes
        # (the size, then the build) within BUILD_PIN.
        build = sum(t for name, t in calls
                    if name in ("kres_catalog_bytes", "kres_cache_catalog"))
        self.assertLessEqual(build, BUILD_PIN,
                             "the catalog cache built in %d T" % build)


if __name__ == "__main__":
    unittest.main()
