#!/usr/bin/env python3
"""The real-time interrupt (architecture 4.12, abi/kos/rt.h).

The production image boots with the emulated IO controller, whose
CMD_RT_CLOCK drives the CPU's NMI (tests/z80sim.py), and runs the card
program tests/rt/rt.c from the shell:

  - boot leaves the common vector idle (JP to a lone RETN), and the
    system/process page-zero NMI entries jump to it;
  - the ABI refuses a handler outside the RT region, a rate out of range,
    a second open and a second program, and an IO controller without the
    RT clock (-KOS_ENOTSUP), leaving nothing held;
  - an open interrupt runs the handler at the rate, from every mapping,
    while native `/system` reads succeed;
  - reboot with the interrupt open resets through the IOC and stops its clock;
  - an exit with the interrupt open releases it: the vector is idle again
    and the IO controller's clock is stopped;
  - extended-memory objects occupy distinct pages, preserving their
    complete patterns and every process page-zero NMI entry.
"""

import os
import re
import sys
import unittest
from tests.required import require

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from test_hwtest_sim import HwtestReplay  # noqa: E402
from replay import SHELL_PROMPT  # noqa: E402
from z80sim import Ctc, IocCommandPeer  # noqa: E402

RT_EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "rt.exe")

RT_VECTOR = 0xEF08
RT_IDLE = 0xEF0B
NMI_ENTRY = 0x0066
JP_VECTOR = bytes([0xC3, RT_VECTOR & 0xFF, RT_VECTOR >> 8])
BUDGET = 2_000_000_000


@require(os.path.exists(RT_EXE), "run make")
class TestRtReplay(HwtestReplay):

    def boot(self, supported=True):
        z = self.make_cpu()
        Ctc().attach(z)
        with open(RT_EXE, "rb") as handle:
            executable = handle.read()
        z.hid = z.ioc_peer = IocCommandPeer(
            fs2_media=True, fs2_files={"RT.EXE": executable})
        z.ioc_peer.rt_clock_supported = supported
        self.boot_to_shell(z, prompt=SHELL_PROMPT)
        return z

    def run_command(self, z, command, done):
        since = len(z.glyphs)
        z.hid.hid_queue.extend(command.encode() + b"\r")
        self.run_to_pattern(z, done, since=since, limit=BUDGET)
        self.run_until_count(z, SHELL_PROMPT, 2)
        return self.trace(z, since)

    def vector(self, z):
        return bytes(z.rd(RT_VECTOR + i) for i in range(5))

    def assert_nmi_entries(self, z):
        for index in (0, 8):
            page = z.mapper.entries[index]
            at = page * 0x2000 + NMI_ENTRY
            self.assertEqual(bytes(z.phys[at:at + 3]), JP_VECTOR, "DAT entry %d" % index)

    def test_boot_routes_both_page_zero_images_to_the_idle_vector(self):
        z = self.boot()
        self.assertEqual(self.vector(z), bytes([0xC3, RT_IDLE & 0xFF,
                                                RT_IDLE >> 8, 0xED, 0x45]))
        self.assert_nmi_entries(z)

    def test_the_abi_end_to_end(self):
        z = self.boot()
        nmis = z.nmi_count
        trace = self.run_command(z, "/fs/rt.exe main", r"rt: PASS")
        self.assertIn("rt: info 0 F000 0D00 0", trace)
        self.assertIn("rt: outside -2", trace)
        self.assertIn("rt: slow -2", trace)
        self.assertIn("rt: fast -2", trace)
        self.assertIn("rt: open 0", trace)
        self.assertIn("rt: held 1", trace)
        self.assertIn("rt: again -4", trace)
        # 50 ms is 800 ticks.  The wait polls the clock and ends at the
        # first reading at or past its deadline, and under this NMI load
        # one reading costs about 23 ticks: the count is 800 plus the
        # first reading's latency plus up to one reading.
        ticked = int(re.search(r"rt: ticked (\d+)", trace).group(1))
        self.assertTrue(780 <= ticked <= 860, ticked)
        self.assertGreater(int(re.search(r"rt: system (-?\d+)", trace).group(1)), 0)
        self.assertIn("rt: child held 2", trace)
        self.assertIn("rt: child open -4", trace)
        self.assertIn("rt: child 7", trace)
        self.assertIn("rt: alive 1", trace)
        # Every tick became an NMI, and each ran the handler.
        self.assertGreater(z.nmi_count - nmis, ticked)
        self.assertEqual(z.nmi_count, z.rt_ticks)
        # The exit released what main left open.
        self.assertEqual(self.vector(z)[:3],
                         bytes([0xC3, RT_IDLE & 0xFF, RT_IDLE >> 8]))
        self.assertEqual(z.rt_hz, 0)
        self.assertEqual(z.ioc_peer.rt_requests[0], (16000, 16))
        clock = next(r for r in z.ioc_peer.requests if r[0] == 0x50)
        self.assertEqual(clock[3], bytes([0x80, 0x3E, 0, 6]))
        self.assertEqual(z.ioc_peer.rt_requests[-1][0], 0)
        # A later program can take it again.
        trace = self.run_command(z, "/fs/rt.exe nosupport",
                                 r"rt: nosupport held \d")
        self.assertIn("rt: nosupport 0", trace)

    def test_reboot_with_the_interrupt_open_resets_through_the_ioc(self):
        z = self.boot()
        since = len(z.glyphs)
        z.hid.hid_queue.extend(b"/fs/rt.exe reboot\r")
        seen = {}

        def reset(_step):
            seen.update(map_enable=z.mapper.map_enable,
                        resets=z.hid.host_resets, rt_hz=z.rt_hz)
            return True

        self.assertIsNotNone(self.drive(z, BUDGET, watch={0x0000}, hook=reset))
        self.assertEqual(seen, {"map_enable": 0, "resets": 1, "rt_hz": 0})
        self.assertIn("rt: reboot open 0", self.trace(z, since))
        since = len(z.glyphs)
        self.run_to_pattern(z, re.escape(SHELL_PROMPT), since=since, limit=BUDGET)
        self.assertIn("console: driver OK", self.trace(z, since))
        self.assertEqual(self.vector(z)[:3], JP_VECTOR[:1] + bytes(
            [RT_IDLE & 0xFF, RT_IDLE >> 8]))
        self.assertEqual(z.rt_hz, 0)

    def test_a_controller_without_the_rt_clock(self):
        z = self.boot(supported=False)
        trace = self.run_command(z, "/fs/rt.exe nosupport",
                                 r"rt: nosupport held \d")
        self.assertIn("rt: nosupport -7", trace)
        self.assertIn("rt: nosupport held 0", trace)
        self.assertEqual(self.vector(z)[:3],
                         bytes([0xC3, RT_IDLE & 0xFF, RT_IDLE >> 8]))
        self.assertEqual(z.rt_hz, 0)
        self.assertEqual(z.nmi_count, 0)

    def test_objects_across_the_nmi_entry(self):
        z = self.boot()
        trace = self.run_command(z, "/fs/rt.exe xmem",
                                 r"rt: xmem objects \d+ bad \d+ ticked \d")
        self.assertIn("rt: xmem open 0", trace)
        # Every byte read back as written, while NMIs were arriving.
        self.assertRegex(trace, r"rt: xmem objects 6 bad 0 ticked 1")
        self.assertGreater(z.nmi_count, 0)
        # Native process page zero is distinct from object pages. All
        # six objects retain their exact pattern, including offset0066h.
        self.assert_nmi_entries(z)
        found = []
        for page in range(0x40, 0x80):
            data = bytes(z.phys[page * 0x2000:(page + 1) * 0x2000])
            for obj in range(6):
                expected = bytes((at ^ (at >> 8) ^ (obj * 0x35)) & 0xFF for at in range(0x2000))
                if data == expected:
                    found.append(obj)
        self.assertEqual(sorted(found), list(range(6)))

    def test_idle_waits_for_an_interrupt_not_a_tick(self):
        z = self.boot()
        trace = self.run_command(z, "/fs/rt.exe idle",
                                 r"rt: idle counts \d+ nmis \d+")
        self.assertIn("rt: idle open 0", trace)
        counts, nmis = (int(v) for v in re.search(
            r"rt: idle counts (\d+) nmis (\d+)", trace).groups())
        # The timer ticks at 156.25 Hz: 250 counts of 25.6 us.  Twenty
        # waits span at least nineteen ticks, through hundreds of NMIs.
        self.assertGreaterEqual(counts, 19 * 250)
        self.assertGreater(nmis, 19 * 100)

    def test_the_last_source_cell_is_the_nucleus_cell(self):
        with open(os.path.join(ROOT, "abi", "kos", "rt.h")) as handle:
            cell = int(re.search(r"KOS_IRQ_LAST_SOURCE\s+0x([0-9A-Fa-f]+)u",
                                 handle.read()).group(1), 16)
        with open(os.path.join(ROOT, "build-mk2", "konaos-mk2.map")) as handle:
            mapped = int(re.search(r"([0-9A-F]{8})\s+_irq_active_source",
                                   handle.read()).group(1), 16)
        self.assertEqual(cell, mapped)

if __name__ == "__main__":
    unittest.main()
