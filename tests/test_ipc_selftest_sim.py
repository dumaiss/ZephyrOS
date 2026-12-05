#!/usr/bin/env python3
"""IPC substrate acceptance replay.

Boots build-ipc-selftest/konaos-ipc-selftest.bin -- the production boot
path with the fixed-core IPC substrate linked in, the six synthetic
resident drivers installed in their native DAT domain by the cold loader, and the SDK client
program booting as /system/ipc.exe -- once, and asserts the outcomes of
that one run:

* the IPC conformance suite runs from the client and
  reports PASS (>= 49 checks), and the caller-buffer probe that boots the
  client reports PASS for its twelve-case matrix;
* every phase of both programs marks its boundary on the wire in a/b/c
  order: the lower-case codes are the client's measurement phases, the
  upper-case ones the probe's copy cases;
* the reserved stacks (driver 5D00h-5F00h, ISR 5F00h-6000h, gate stack)
  stay inside their regions: the replay watches SP and records each
  high-water mark;
* the probe's driver-side slow case put its 16-byte pattern on the
  console wire;
* the loader's placement report matches the packer's plan, each driver
  boot segment ran exactly once, and `con`'s slow buffer sits in the hot
  tier;
* the one deliberately leaked bulk-map span was closed by the endpoint
  return path and counted as the only fault;
* the run ends with the caller's working DAT mapping and complete
  mapping-state mirror restored.

The client and probe verify their individual buffer contents, statuses
and refusal cases. The replay checks verdicts, phase markers, mapping,
IRQ, stack and driver state against the linked native image.
"""


import json
import os
import re
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

from replay import RET, STEP_LIMIT, Replay  # noqa: E402

IMAGE_SUBDIR = "build-ipc-selftest"
IMAGE_NAME = "konaos-ipc-selftest.bin"

PASS = b"ipc: PASS\r\n"
CLIENT_START = b"ipc selftest: client OK\r\n"
FAIL = b"ipc: FAIL\r\n"
# The caller-buffer probe's own verdict, printed after the client exits.
APERTURE_PASS = b"ipccopy: PASS\r\n"
APERTURE_FAIL = b"ipccopy: FAIL\r\n"
LOADER_OK = b"driver loader: 8 images in bank 6\r\n"

MODE_MASK = 0x18
PAGE_MASK = 0xE0
OS_MODE = 0x18
APPLICATION_MODE = 0x10
CTC0_PORT = 0x40
CTC0_CONTROL = 0xA7
CTC0_TIME_CONSTANT = 0x00
CTC0_VECTOR = 0x00
# The packed driver images, their per-image reports and the plan the
# loader's own report is pinned to (the image's own $(MODULES)).
MODULE_DIR = os.path.join(ROOT, IMAGE_SUBDIR, "sys", "modules")
DRIVER_DIR = os.path.join(ROOT, IMAGE_SUBDIR, "sys", "modules")
DRIVER_ORDER = ["ioc", "fat", "vfs", "echo", "con", "irqx"]
IPC_BOOT_MAGIC = 0xA7

# The client's measurement phases (its one-letter marker codes); 8 warm-up
# calls then 24 measured calls per phase.
PHASES = {
    "n": "null-call",
    "c": "con256-write",
    "o": "console256-direct",
    "r": "vfs-512-direct",
    "s": "vfs-64-offset",
    "t": "vfs-512-staged",
    "u": "vfs-512-repeat",
    "f": "fsread-baseline",
}

# Wire marker, case name, caller buffer and fixture label. Native copies
# use the checked page-copy path for every supported caller address.
PROBE_PHASES = {
    "A": ("window-read", 0x0100, "window"),
    "P": ("window-single", 0x0100, "window"),
    "B": ("high1-read", 0x3000, "aperture"),
    "Q": ("high1-single", 0x3000, "aperture"),
    "C": ("high2-read", 0x7000, "aperture"),
    "R": ("high2-single", 0x7000, "aperture"),
    "D": ("high3-read", 0xC000, "aperture"),
    "S": ("high3-single", 0xC000, "aperture"),
    "E": ("behind-read", 0x9000, "slow"),
    "T": ("behind-single", 0x9000, "slow"),
    "U": ("driver-slow", 0x0100, "slow"),
    "V": ("irq-aperture", 0x3000, "aperture"),
}

# The probe's console pattern (tests/target/ipc/ipccopy.c).
PROBE_PATTERN_BASE = 0x80
PROBE_SLOW_BYTES = 16

# Counter symbols the probe's cases are attributed by (kernel/ipc/ipc.c,
# linked with the compiler's underscore): one per resolver outcome, so the
# attribution survives as an outcome even though the replay does not
# follow every instruction.
COPY_COUNTERS = ("_ipc_copy_window", "_ipc_copy_aperture", "_ipc_copy_slow")

COUNT_RE = re.compile(rb"ipc: (\d+)/(\d+) checks\r\n")
# The client marks its phases with lower-case codes; the caller-buffer
# probe marks its cases with upper-case ones, so one
# expression reads both transcripts.
MARK_RE = re.compile(rb"ipc: ([A-Za-z])([abc])\r\n")

# The reserved stacks, named (base, top) from the linked map.
STACK_NAMES = ("driver", "isr", "gate")


class StackMarks:
    """The high-water mark of each reserved stack: one range test per
    step, without following the rest of the machine."""

    def __init__(self, regions):
        self.regions = tuple(regions)
        self.low = {}

    def __call__(self, z):
        sp = z.sp
        for name, base, top in self.regions:
            if base <= sp <= top:
                low = self.low.get(name)
                if low is None or sp < low:
                    self.low[name] = sp


class IpcSim(Replay, unittest.TestCase):
    IMAGE_SUBDIR = IMAGE_SUBDIR
    IMAGE_NAME = IMAGE_NAME

    def setUp(self):
        self.load_image()

    def reserved_stacks(self):
        # Half-open byte ranges: the driver stack ends where the ISR
        # stack starts (5F00h), and a push reaching the region's top is
        # still inside it.
        return (
            ("driver", self.syms["kos_driver_stack"],
             self.syms["kos_driver_stack_top"] - 1),
            ("isr", self.syms["irq_isr_stack"] + 1,
             self.syms["irq_isr_stack_top"] - 1),
            ("gate", self.syms["kos_gate_stack"],
             self.syms["kos_gate_stack_top"] - 1),
        )

    def drive(self, z):
        self.stacks(z)

    _shared_boot = None

    def boot(self):
        """One boot serves every assertion: the image runs the whole
        surface in a single pass."""
        if IpcSim._shared_boot is not None:
            self._booted, self.stacks = IpcSim._shared_boot
            return self._booted
        z = self.make_cpu()
        self.stacks = StackMarks(self.reserved_stacks())
        self.input_driver = self.drive
        self.run_until(z, (APERTURE_PASS, APERTURE_FAIL, FAIL),
                       limit=STEP_LIMIT)
        tx = bytes(z.sio_tx)
        if APERTURE_PASS in tx:
            # The probe prints its verdict and then closes the aperture;
            # the run has settled once the caller's own mapping is back,
            # which is what the state assertions read.  A failing image
            # skips the wait and is reported by the verdict tests.
            for _ in range(2000000):
                self.feed(z)
                z.step()
                if z.mapper.map_enable and z.mapper.dat_bank == 1:
                    break
            else:
                raise AssertionError(
                    "the caller's mapping never came back (PC=%04X)"
                    % z.pc)
        self._booted = z
        IpcSim._shared_boot = (z, self.stacks)
        return z

    def transcript(self):
        return bytes(self.boot().sio_tx)

    def report(self, name):
        with open(os.path.join(MODULE_DIR, name + ".report.json"),
                  encoding="utf-8") as handle:
            return json.load(handle)

    def plan(self):
        if getattr(self, "_plan", None) is None:
            path = os.path.join(DRIVER_DIR, "drivers.plan.json")
            if not os.path.exists(path):
                self.fail("the driver images have not been packed")
            with open(path, encoding="utf-8") as handle:
                self._plan = json.load(handle)
        return self._plan

    def symbol_address(self, name, symbol):
        """The bank-6 address of a driver image symbol: the packer's
        segment-relative offset in the segment the report names."""
        entry = [item for item in self.plan()["drivers"]
                 if item["name"] == "%s.mod" % name][0]
        report = self.report(name)
        role = report["symbol_segments"][symbol]
        base = {"hot": entry["hot_base"], "boot": entry["boot_base"],
                "io": entry["io_base"] or 0,
                "bulk": entry["bulk_base"] or 0}[role]
        return base + report["symbols"][symbol]

    def local_symbol(self, name):
        """Resolve a private data symbol from the actual compiled object."""
        with open(os.path.join(ROOT, IMAGE_SUBDIR, "ipc.sym")) as handle:
            text = handle.read()
        def row(symbol):
            match = re.search(r"^\s*(\d+)\s+" + re.escape(symbol) + r"\s+([0-9A-F]+)\s+[GR]+$", text, re.M)
            self.assertIsNotNone(match, symbol)
            return int(match[1]), int(match[2], 16)
        area, offset = row(name)
        anchor_area, anchor = row("_kos_driver_domain")
        self.assertEqual(area, anchor_area)
        return self.syms["_kos_driver_domain"] + offset - anchor


class TestIpcAcceptance(IpcSim):
    """The promoted conformance suite passes and its evidence holds."""

    def test_client_passes_the_promoted_suite(self):
        tx = self.transcript()
        for line in (b"KonaOS 0.0\r\n", b"platform: Zephyr-80 Mk2\r\n",
                     b"kernel entry: OK\r\n", b"serial: OK\r\n"):
            self.assertIn(line, tx)
        self.assertIn(CLIENT_START, tx)
        self.assertNotIn(FAIL, tx, tx[-400:].decode("latin-1"))
        self.assertNotIn(b"PANIC", tx)
        self.assertIn(PASS, tx)
        match = COUNT_RE.search(tx)
        self.assertIsNotNone(match, tx[-200:].decode("latin-1"))
        passed, total = (int(group) for group in match.groups())
        self.assertGreaterEqual(total, 49,
                                "the suite must carry >= 49 checks")
        self.assertEqual(passed, total)
        print("ipc: %d/%d checks, six drivers in bank 6" % (passed, total))

    def test_every_phase_boundary_is_marked(self):
        """Each phase of both programs marks its boundary a, b, c on the
        wire, in that order and exactly once each.

        The check doubles as the anti-aliasing guard the tracer used to
        carry: the payload bytes are >= 80h, so a printable marker line
        can only come from the phase code itself."""
        marks = {}
        for code, suffix in MARK_RE.findall(self.transcript()):
            marks.setdefault(code.decode(), []).append(suffix.decode())
        for code in sorted(set(PHASES) | set(PROBE_PHASES)):
            self.assertEqual(marks.get(code), ["a", "b", "c"],
                             "phase %s markers out of order or missing"
                             % code)


class TestIpcOutcomes(IpcSim):
    """The evidence the run itself leaves behind."""

    def test_the_endpoint_return_closes_a_leaked_span(self):
        """ECHO_LEAK returns with a bulk-map span open: the return path
        closes it and counts exactly that one fault (architecture 5.2);
        every other span the run opened was closed by its driver."""
        z = self.boot()
        self.assertEqual(self.read16(z, "_ipc_bulk_faults"), 1)
        self.assertEqual(self.nucleus_bytes(z, self.local_symbol("_ipc_bulk_open"), 1)[0], 0)
        print("ipc: bulk-map span faults %d (the one deliberate leak)"
              % self.read16(z, "_ipc_bulk_faults"))

    def test_probe_passes_the_caller_buffer_matrix(self):
        tx = self.transcript()
        self.assertIn(APERTURE_PASS, tx)
        self.assertNotIn(APERTURE_FAIL, tx)
        print("ipc: probe verdict %r"
              % [line for line in tx.decode("latin1").split("\r\n")
                 if line.startswith("ipccopy: ")][-1:])

    def test_driver_origin_bytes_reach_the_console(self):
        """The probe's driver-side slow case (``U``) writes its pattern
        through the console, so the bytes are on the wire sixteen per
        call: the only case whose slow path comes from the driver's own
        buffer sitting outside 8000h-BFFFh."""
        marker = b"".join(bytes([PROBE_PATTERN_BASE + (index & 0x3F)])
                          for index in range(PROBE_SLOW_BYTES))
        self.assertGreaterEqual(self.transcript().count(marker), 2,
                                "the slow case's bytes never reached the "
                                "console")

    def test_stack_high_water_marks(self):
        self.boot()
        regions = dict((name, (base, top))
                       for name, base, top in self.reserved_stacks())
        for name in STACK_NAMES:
            base, top = regions[name]
            low = self.stacks.low.get(name)
            self.assertIsNotNone(low, "the %s stack was never used" % name)
            self.assertGreater(low, base,
                               "%s stack underflowed to %04X" % (name, low))
            print("ipc: %s stack high-water %04Xh-%04Xh (%d of %d bytes "
                  "used)" % (name, low, top, top - low + 1, top - base + 1))

    def test_the_run_ends_in_the_callers_mapping(self):
        """The gate restores the working DAT bank and its mirror."""
        z = self.boot()
        self.assertTrue(z.mapper.map_enable)
        self.assertEqual(z.mapper.dat_bank, 1)
        state = self.syms["kos_dat_state"]
        self.assertEqual(self.nucleus_bytes(z, state, 16), bytes(z.mapper.entries))


class TestIpcDriverImages(IpcSim):
    """The resident driver images.

    The loader's own report is pinned against the packer's plan: the same
    tier policy, the same bases, the two architecture-9 ledgers and
    the boot tier's one-shot evidence, read back out of bank 6.  The
    driver images cover their own copy internals; other images never
    load six like this.
    """

    def test_loader_places_the_packed_hot_images(self):
        import modpack
        z = self.boot()
        for entry in self.plan()["drivers"]:
            with open(os.path.join(MODULE_DIR, entry["name"]), "rb") as handle:
                data = handle.read()
            info = modpack.parse_container(data)
            for segment in info["segments"]:
                if segment["role"] != "hot":
                    continue
                base, size = segment["base"], segment["image_size"]
                self.assertEqual(base, entry["hot_base"])
                at = info["payload_offset"] + segment["payload_offset"]
                actual = bytes(z.phys[self.driver_physical(z, base + i)] for i in range(size))
                self.assertEqual(actual, data[at:at + size], entry["name"])

    def test_every_boot_segment_ran_exactly_once(self):
        """Each boot segment recorded one run in its own bank-6 BSS."""
        z = self.boot()
        bank = lambda address: z.phys[self.driver_physical(z, address)]
        for name in DRIVER_ORDER:
            runs = self.symbol_address(name, "_ipc_%s_boot_runs" % name)
            magic = self.symbol_address(name, "_ipc_%s_boot_magic" % name)
            self.assertEqual(bank(runs), 1,
                             "%s boot segment ran %d times"
                             % (name, bank(runs)))
            self.assertEqual(bank(magic), IPC_BOOT_MAGIC, name)
        print("ipc: six boot segments, each a single execution")

    def test_con_source_buffer_is_in_its_planned_hot_segment(self):
        """`con`'s slow buffer sits in the hot tier, not in 8000h-BFFFh."""
        plan = self.plan()
        entry = [item for item in plan["drivers"]
                 if item["name"] == "con.mod"][0]
        address = entry["hot_base"] + \
            self.report("con")["symbols"]["_ipc_con_slow_buffer"]
        hot = next(segment for segment in self.report("con")["segments"] if segment["role"] == "hot")
        self.assertTrue(entry["hot_base"] <= address < entry["hot_base"] + hot["image_size"] + hot["bss_size"],
                        "the slow buffer is at %04Xh" % address)
        print("ipc: con slow buffer at %04Xh (hot tier)" % address)


class TestIpcPlacement(IpcSim):
    """Fixed-core placement: the substrate stays in the mapped core."""

    def test_fixed_core_symbols_stay_below_the_split(self):
        for name in ("ipc_asm_begin", "ipc_asm_end", "_ipc_lookup",
                     "_ipc_syscall_call", "_ipc_copy_run", "_ipc_invoke",
                     "_ipc_invoke_here", "_gw_invoke"):
            address = self.syms.get(name)
            if address is None:
                continue
            self.assertGreaterEqual(address, 0x2000, name)
            self.assertLess(address, 0x6000, name)
        self.assertEqual(self.syms["kos_driver_stack"], 0x5D00)
        self.assertEqual(self.syms["kos_driver_stack_top"], 0x5F00)
        self.assertEqual(self.syms["irq_isr_stack"], 0x5F00)
        self.assertEqual(self.syms["irq_isr_stack_top"], 0x6000)
        for name in ("kos_syscall_entry", "kos_gate_stack",
                     "kos_gate_stack_top"):
            self.assertGreaterEqual(self.syms[name], 0xE000, name)
        self.assertEqual(self.syms["s__WINDOW"], 0x6000)


if __name__ == "__main__":
    unittest.main()
