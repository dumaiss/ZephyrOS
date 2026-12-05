#!/usr/bin/env python3
"""The kernel's transitions on the Zephyr-80 Mk2 board.

The image (tests/target/mk2trans/mk2trans.asm, `make mk2trans`) is the
syscall gate, page zero, the IRQ executive, the event core and the Mk2
mapping state assembled for Mk2 (architecture 2.7.3-2.7.6), around a
bootstrap, stub dispatchers and a process running in the working bank.
The tests drive the process from the simulator and check that every
crossing returns to the exact context: registers, SP, the DAT entries and
control register, and their software mirrors.

The NMI-injection tests replay each switch sequence (the gate in and out,
an IRQ in and out, a remap, a working-bank load, an event delivery) with
an NMI taken after every instruction: the RT tick finds its stub and a
RAM stack, changes no mapping, and the sequence ends in the state it ends
in without the NMI.  Every boundary of every sequence also satisfies the
NMI rule's ordering: a mirror differs from the hardware only by the value
the next mapper write installs.

The executable-zone pair (build-mk2trans/exec, the Exec classes) is the
same kernel sources around the production view and activation operations
with an SDCC-compiled program, the SDK's veneer engine and three CODE
overlays: conventions, nesting, refusals, lifetimes, NMI, IRQ and event
injection at every instruction, the low-stack layouts and the owner's R1
limits (proof.json, written by `make mk2trans`).

The named native build artifacts are required prerequisites.
"""

import os
import re
import sys
import unittest
from tests.required import require

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "target", "mk2trans", "exec"))

import proof  # noqa: E402
import xpsim  # noqa: E402
import z80sim  # noqa: E402
from xpsim import ENOSPC, OP_ENTER, OP_LEAVE, OP_REPLACE  # noqa: E402
from z80sim import Ctc, StopSet, Z80  # noqa: E402

BUILD = os.path.join(ROOT, "build-mk2trans")
IMAGE = os.path.join(BUILD, "mk2trans.bin")
MAP = os.path.join(BUILD, "mk2trans.map")
LIMIT = 4000000

PAGE = 0x2000
COMMON = 0x7F * PAGE                  # physical base of the common page
PROCESS_PAGE0 = 0x50
PROCESS_PID = 1                       # mk2trans.asm PROCESS_PID
SYSTEM_PAGE0 = 0x40
PROCESS_IMAGE = [0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x7F]
SYSTEM_IMAGE = [0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x7F]
DAT_STATE = 0xEF10                    # memory.inc KOS_DAT_STATE_BASE
DAT_CACHED = 0xEF21
CTL_SYSTEM, CTL_WORKING = 0x02, 0x03
ARGS = 0x0100                         # the argument block, process page 0
P_TALLY = 0x0180
CTC3_VECTOR = 0x06
NMI_STUB = bytes([0xC3, 0x08, 0xEF])  # JP KOS_RT_VECTOR

KERNEL_DATA_PAGE = 0x42              # _DATA at 4000h, system entry 2
# Views (kernel/memory/mk2/view.h): zone 1 of the process is pages 4-5
# (working entries 12-13), clear of its code (page 3) and stack (page 2).
ZONE_PLAN = 0x40 | (2 << 3) | 4
ZONE_ENTRY = 12
VIEW_SIZE = 13
VIEW_A, VIEW_B = (2 << 3) | 3, (5 << 3) | 1
PAGES_A, PAGES_B = (0x60, 0x61), (0x62, 0x63)
OP_OPEN, OP_CLOSE = 1, 2
EINVAL, EBUSY = 0x02, 0x04
VIEW_OPEN = 0x80

# The Mk2 event frame (kernel/event/event_common.asm EVENT_FRAME_SIZE;
# tests/test_events.py).
FRAME_SIZE = 22
SYS_SUM, SYS_FAIL, SYS_LOAD, SYS_EVENT_RETURN = 1, 2, 3, 4
SYS_SPIN, SYS_REMAP, SYS_POST, SYS_NOP = 5, 6, 7, 8

REGS = ("b", "c", "d", "e", "ix", "iy", "alt_a", "alt_f", "alt_b",
        "alt_c", "alt_d", "alt_e", "alt_h", "alt_l")
ALL_REGS = REGS + ("a", "f", "h", "l", "pc", "sp", "iff1", "iff2")


def common(addr):
    return COMMON | (addr & 0x1FFF)


def hardware(z):
    """The mapper: 16 entries and the control byte."""
    m = z.mapper
    return tuple(m.entries) + ((m.map_enable << 1) | m.dat_bank,)


def mirror(z):
    """The software mirrors: 16 entries and the control byte."""
    base = common(DAT_STATE)
    return tuple(z.phys[base:base + 17])


def cached(z):
    base = common(DAT_CACHED)
    return z.phys[base] | (z.phys[base + 1] << 8)


def snapshot(z):
    regs = tuple(getattr(z, name) for name in ALL_REGS)
    return regs, hardware(z), mirror(z), cached(z)


@require(os.path.isfile(IMAGE), "make mk2trans builds the image")
class Mk2Case(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(IMAGE, "rb") as handle:
            cls.rom = handle.read()
        cls.syms = z80sim.read_symbols(MAP)

    def sym(self, name):
        return self.syms[name]

    def boot(self, ctc3=0):
        """A board booted into the process's idle loop.  `ctc3` = the CTC3
        time constant the boot programs (0: the CTC stays off)."""
        rom = bytearray(self.rom)
        rom[self.sym("t_ctc3_constant")] = ctc3
        z = Z80(bytes(rom), b"", board="mk2")
        if ctc3:
            Ctc().attach(z)
        self.run_to(z, "p_idle")
        self.assertEqual(hardware(z), tuple(SYSTEM_IMAGE + PROCESS_IMAGE) +
                         (CTL_WORKING,))
        self.assertEqual(mirror(z), hardware(z))
        self.assertEqual(cached(z), self.sym("t_process_image"))
        return z

    def run_to(self, z, name, limit=LIMIT):
        reason, _ = z.run(limit, stops=StopSet([self.sym(name)]),
                          check_first=False)
        self.assertEqual(reason, "stop", "%s never reached" % name)

    def cell(self, z, name, size=1):
        base = common(self.sym(name))
        if size == 1:
            return z.phys[base]
        return z.phys[base] | (z.phys[base + 1] << 8)

    def set_cell(self, z, name, value):
        z.phys[common(self.sym(name))] = value

    def page0(self, addr):
        return PROCESS_PAGE0 * PAGE | addr

    def set_regs(self, z, seed):
        """Distinct values in every register the gate preserves."""
        for i, name in enumerate(REGS):
            width = 0xFFFF if name in ("ix", "iy") else 0xFF
            setattr(z, name, (seed * 37 + i * 91 + 0x5A) & width)

    def call(self, z, number, hl=ARGS, iff=True, seed=1):
        """One syscall from p_call; returns the register snapshot before."""
        self.set_regs(z, seed)
        z.a = number
        z.h, z.l = hl >> 8, hl & 0xFF
        z.pc = self.sym("p_call")
        z.iff1 = z.iff2 = iff
        before = {name: getattr(z, name) for name in REGS + ("sp",)}
        self.run_to(z, "p_return")
        return before

    def assert_preserved(self, z, before):
        for name, value in before.items():
            self.assertEqual(getattr(z, name), value, name)

    def take_irq(self, z):
        """Assert CTC3's vector and step until the CPU accepts it."""
        z.assert_int(CTC3_VECTOR)
        for _ in range(4):
            z.step()
            if not z.int_pending:
                return
        self.fail("the interrupt was not accepted")

    # ---- views ---------------------------------------------------------
    def kdata(self, name, offset=0):
        """The physical address of a kernel _DATA symbol."""
        addr = self.sym(name) + offset
        self.assertEqual(addr >> 13, 2)
        return KERNEL_DATA_PAGE * PAGE | (addr & 0x1FFF)

    def view_state(self, z):
        """The process's zone row and the view pool."""
        row = self.kdata("_kos_zone_state", 8 * PROCESS_PID)
        pool = self.kdata("_kos_views")
        return (bytes(z.phys[row:row + 8]),
                bytes(z.phys[pool:pool + 16 * VIEW_SIZE]))

    def arm_views(self, z):
        """Zone 1 declared, two prepared views of it: A and B."""
        row = self.kdata("_kos_zone_state", 8 * PROCESS_PID)
        z.phys[row:row + 8] = bytes([ZONE_PLAN, 0, 0, 0, 0, 0, 0, 0])
        for view, pages in ((VIEW_A, PAGES_A), (VIEW_B, PAGES_B)):
            at = self.kdata("_kos_views", (view >> 3) * VIEW_SIZE)
            z.phys[at:at + VIEW_SIZE] = (
                bytes([view & 7, PROCESS_PID, 1, 0, 0, ZONE_ENTRY, 2]) +
                bytes(pages) + bytes(4))

    def view_op(self, z, op, view, iff=True):
        """RST 28h with H = op, L = view: (carry, A, HL)."""
        z.h, z.l = op, view
        z.pc = self.sym("p_view")
        z.iff1 = z.iff2 = iff
        self.run_to(z, "p_view_done")
        return z.f & 1, z.a, z.hl

    def arm_event(self, z):
        """Row 0 of the event table: process 1, its page 0, the process's
        trampoline and handler."""
        row = common(self.sym("_kos_event_table"))
        t, h = self.sym("p_trampoline"), self.sym("p_handler")
        z.phys[row:row + 12] = bytes([1, PROCESS_PAGE0, 0, 0, 0, 0,
                                      t & 0xFF, t >> 8, h & 0xFF, h >> 8,
                                      0, 0])
        z.phys[self.page0(P_TALLY):self.page0(P_TALLY) + 2] = bytes(2)


class TestGate(Mk2Case):
    def test_round_trips_return_the_exact_context(self):
        z = self.boot()
        state = (hardware(z), mirror(z), cached(z))
        z.phys[self.page0(ARGS):self.page0(ARGS) + 4] = \
            bytes([0x34, 0x12, 0x11, 0x11])
        before = self.call(z, SYS_SUM)
        self.assert_preserved(z, before)
        self.assertEqual((z.h << 8 | z.l, z.f & 1), (0x2345, 0))
        self.assertEqual(z.phys[self.page0(ARGS + 4):self.page0(ARGS + 6)],
                         bytes([0x45, 0x23]))
        self.assertTrue(z.iff1)
        self.assertEqual((hardware(z), mirror(z), cached(z)), state)

        before = self.call(z, SYS_FAIL, seed=2)
        self.assert_preserved(z, before)
        self.assertEqual((z.f & 1, z.a, z.h << 8 | z.l), (1, 5, 0x1234))
        self.assertEqual((hardware(z), mirror(z), cached(z)), state)

    def test_the_body_runs_in_the_system_bank_over_the_callers_page0(self):
        z = self.boot()
        self.call(z, SYS_NOP)
        self.assertEqual(self.cell(z, "t_body_control"), CTL_SYSTEM)
        self.assertEqual(self.cell(z, "t_body_page0"), PROCESS_PAGE0)
        # System entry 0 is the system page-0 image again, and the
        # crossing is closed.
        self.assertEqual(z.mapper.entries[0], SYSTEM_PAGE0)
        self.assertEqual(mirror(z)[0], SYSTEM_PAGE0)
        self.assertEqual(self.cell(z, "kos_gate_open"), 0)

    def test_a_masked_caller_returns_masked(self):
        z = self.boot()
        before = self.call(z, SYS_NOP, iff=False)
        self.assert_preserved(z, before)
        self.assertFalse(z.iff1)

    def test_a_body_that_loads_another_image_returns_the_callers(self):
        z = self.boot()
        state = (hardware(z), mirror(z), cached(z))
        before = self.call(z, SYS_LOAD)
        self.assert_preserved(z, before)
        self.assertEqual((hardware(z), mirror(z), cached(z)), state)

    def test_a_remapped_working_entry_survives_the_call(self):
        z = self.boot()
        z.a = 0x5A
        z.pc = self.sym("p_remap")
        self.run_to(z, "p_remap_done")
        remapped = list(PROCESS_IMAGE)
        remapped[5] = 0x5A
        self.assertEqual(list(hardware(z)[8:16]), remapped)
        self.assertEqual(cached(z) >> 8, 0)      # no image matches it
        for number in (SYS_LOAD, SYS_NOP, SYS_LOAD):
            before = self.call(z, number)
            self.assert_preserved(z, before)
            self.assertEqual(list(hardware(z)[8:16]), remapped)
            self.assertEqual(mirror(z), hardware(z))
            self.assertEqual(cached(z), self.sym("kos_gate_image"))

    def test_a_call_from_the_system_bank_faults(self):
        z = self.boot()
        z.mapper.dat_bank = 0
        z.phys[common(DAT_STATE + 16)] = CTL_SYSTEM
        z.sp = 0x0000
        z.pc = self.sym("t_system_call")
        reason, _ = z.run(LIMIT, halt=True)
        self.assertEqual(reason, "halt")
        text = common(self.cell(z, "t_panic", 2))
        self.assertEqual(bytes(z.phys[text:text + 24]),
                         b"mapping assertion failed")


class TestIrq(Mk2Case):
    def test_an_irq_in_the_program_returns_to_it(self):
        z = self.boot()
        self.set_regs(z, 3)
        z.a, z.f, z.h, z.l = 0x11, 0x22, 0x33, 0x44
        before = snapshot(z)
        self.take_irq(z)
        self.run_to(z, "p_idle")
        self.assertEqual(snapshot(z), before)
        self.assertEqual(self.cell(z, "t_irq_count"), 0)
        self.assertEqual(z.phys[common(self.sym("t_irq_count")) + 3], 1)
        self.assertEqual(self.cell(z, "t_irq_control"), CTL_SYSTEM)
        self.assertEqual(self.cell(z, "t_irq_value"), PROCESS_PAGE0)

    def test_an_irq_in_a_body_returns_to_the_body(self):
        z = self.boot()
        z.phys[self.page0(ARGS):self.page0(ARGS) + 2] = bytes([40, 0])
        self.set_regs(z, 4)
        z.a, z.h, z.l = SYS_SPIN, ARGS >> 8, ARGS & 0xFF
        z.pc = self.sym("p_call")
        z.iff1 = z.iff2 = True
        before = {name: getattr(z, name) for name in REGS + ("sp",)}
        self.run_to(z, "sys_spin_loop")
        body = snapshot(z)
        self.take_irq(z)                           # accepted in the body
        self.assertNotEqual(z.pc, self.sym("sys_spin_loop"))
        self.run_to(z, "sys_spin_loop")
        self.assertEqual(snapshot(z)[1:], body[1:])
        self.assertEqual(self.cell(z, "t_irq_value"), 0)   # system bank
        self.run_to(z, "p_return")
        self.assert_preserved(z, before)
        self.assertEqual(z.mapper.entries[0], SYSTEM_PAGE0)

    def test_an_irq_in_a_remapped_body_keeps_the_remap(self):
        # The nested system context: the caller has a working entry
        # remapped, the body system entry 4; the IRQ returns into both.
        z = self.boot()
        z.a = 0x5A
        z.pc = self.sym("p_remap")
        self.run_to(z, "p_remap_done")
        z.phys[0x48 * PAGE] = 0xC4
        z.phys[self.page0(ARGS)] = 0x48
        self.set_regs(z, 5)
        z.a, z.h, z.l = SYS_REMAP, ARGS >> 8, ARGS & 0xFF
        z.pc = self.sym("p_call")
        z.iff1 = z.iff2 = True
        before = {name: getattr(z, name) for name in REGS + ("sp",)}
        working = hardware(z)[8:16]
        self.run_to(z, "sys_remap_mapped")
        inside = snapshot(z)
        self.assertEqual(z.mapper.entries[4], 0x48)
        self.take_irq(z)
        self.run_to(z, "sys_remap_mapped")
        self.assertEqual(snapshot(z)[1:], inside[1:])
        self.run_to(z, "p_return")
        self.assert_preserved(z, before)
        self.assertEqual((z.h << 8 | z.l), 0xC4)
        self.assertEqual(hardware(z)[8:16], working)
        self.assertEqual(z.mapper.entries[4], 0x44)
        self.assertEqual(mirror(z), hardware(z))


class TestEvents(Mk2Case):
    def assert_frame(self, z, sp, regs, pc):
        """The Mk2 frame at the trampoline (SP = the frame): 22 bytes up
        to the interrupted SP, HL' DE' BC' AF' at +0, IY IX HL DE BC AF
        at +8, the resume PC at +20; no handle or latch word."""
        frame = z.sp
        self.assertEqual(sp - frame, FRAME_SIZE)
        named = dict(zip(ALL_REGS, regs))
        words = [z.rd(frame + i) | z.rd(frame + i + 1) << 8
                 for i in range(0, FRAME_SIZE, 2)]
        pair = lambda hi, lo: named[hi] << 8 | named[lo]  # noqa: E731
        self.assertEqual(words, [
            pair("alt_h", "alt_l"), pair("alt_d", "alt_e"),
            pair("alt_b", "alt_c"), pair("alt_a", "alt_f"),
            named["iy"], named["ix"], pair("h", "l"), pair("d", "e"),
            pair("b", "c"), pair("a", "f"), pc])

    def test_an_event_at_irq_exit_returns_to_the_exact_context(self):
        z = self.boot()
        self.arm_event(z)
        self.set_cell(z, "t_post_on_irq", 1)
        self.set_regs(z, 6)
        z.a, z.f, z.h, z.l = 0x66, 0x41, 0x12, 0x34
        before = snapshot(z)
        sp = z.sp
        self.take_irq(z)
        self.run_to(z, "p_trampoline")
        self.assert_frame(z, sp, before[0], self.sym("p_idle"))
        self.assertEqual(hardware(z), tuple(SYSTEM_IMAGE + PROCESS_IMAGE) +
                         (CTL_WORKING,))
        self.run_to(z, "p_idle")
        self.assertEqual(snapshot(z), before)
        self.assertEqual(z.rd(P_TALLY), 1)
        self.assertEqual(self.cell(z, "kos_gate_open"), 0)
        self.assertEqual(z.phys[common(self.sym("_kos_event_in_handler"))
                                + 1], 0)

    def test_an_event_at_syscall_exit_carries_the_result(self):
        z = self.boot()
        self.arm_event(z)
        before = self.call(z, SYS_POST)
        self.assert_preserved(z, before)
        self.assertEqual((z.h << 8 | z.l, z.f & 1), (0x0777, 0))
        self.assertEqual(z.rd(P_TALLY), 1)
        self.assertEqual(hardware(z), tuple(SYSTEM_IMAGE + PROCESS_IMAGE) +
                         (CTL_WORKING,))
        self.assertEqual(mirror(z), hardware(z))


class TestRtClock(Mk2Case):
    def test_rt_ticks_land_across_every_switch(self):
        # 20 kHz RT clock and CTC3 every 256 * 64 T-states, events armed:
        # a run of calls of every kind returns exactly and every NMI ran
        # the handler.
        z = self.boot(ctc3=64)
        self.arm_event(z)
        self.set_cell(z, "t_post_on_irq", 1)
        z.rt_hz = 20000
        z.phys[self.page0(ARGS):self.page0(ARGS) + 4] = bytes([3, 0, 4, 0])
        numbers = (SYS_SUM, SYS_NOP, SYS_LOAD, SYS_POST, SYS_SPIN,
                   SYS_FAIL)
        for i in range(120):
            number = numbers[i % len(numbers)]
            before = self.call(z, number, seed=i)
            self.assert_preserved(z, before)
            self.assertEqual(hardware(z),
                             tuple(SYSTEM_IMAGE + PROCESS_IMAGE) +
                             (CTL_WORKING,))
            self.assertEqual(mirror(z), hardware(z))
            if number == SYS_SUM:
                self.assertEqual(z.h << 8 | z.l, 7)
        self.assertGreater(z.nmi_count, 100)
        self.assertEqual(self.cell(z, "t_rt_count", 2), z.nmi_count)
        self.assertGreater(z.rd(P_TALLY), 10)
        self.assertGreater(z.ctc.delivered[3], 10)


class TestViews(Mk2Case):
    """RST 28h's view operations (H = 1 OPEN, 2 CLOSE) on records the
    tests write: the zone's two entries and nothing else change, mirror
    and hardware agree, the caller's context comes back."""

    def zone(self, z):
        return hardware(z)[ZONE_ENTRY:ZONE_ENTRY + 2]

    def test_open_and_close_change_only_the_zone_entries(self):
        z = self.boot()
        self.arm_views(z)
        own = self.zone(z)
        for op, view, shown in ((OP_OPEN, VIEW_A, PAGES_A),
                                (OP_OPEN, VIEW_B, PAGES_B),
                                (OP_CLOSE, VIEW_B, PAGES_A),
                                (OP_CLOSE, VIEW_A, own)):
            with self.subTest(op=op, view=view):
                before = hardware(z)
                self.set_regs(z, op + view)
                kept = {name: getattr(z, name)
                        for name in ("ix", "iy", "sp") + REGS[4:]}
                for iff in (True, False):
                    if iff is False:
                        # The masked caller repeats the operation's
                        # inverse first, then the operation itself.
                        self.view_op(z, OP_CLOSE if op == OP_OPEN
                                     else OP_OPEN, view)
                        self.assertEqual(hardware(z), before)
                    carry, _, hl = self.view_op(z, op, view, iff)
                    self.assertEqual((carry, hl), (0, 0))
                    self.assertEqual(z.iff1, iff)
                    self.assertEqual(self.zone(z), tuple(shown))
                    changed = [r for r in range(17)
                               if hardware(z)[r] != before[r]]
                    self.assertTrue(set(changed) <=
                                    {ZONE_ENTRY, ZONE_ENTRY + 1})
                    self.assertEqual(mirror(z), hardware(z))
                    self.assert_preserved(z, kept)
        # Nothing shows: the identity is the running image again.
        self.assertEqual(cached(z), self.sym("t_process_image"))

    def test_a_shown_view_drops_the_identity(self):
        """A one-page zone 2 at page 1: while it shows a view the
        identity is dropped, and closing it gives the image back."""
        z = self.boot()
        self.arm_views(z)
        row = self.kdata("_kos_zone_state", 8 * PROCESS_PID)
        z.phys[row + 1] = 0x40 | (1 << 3) | 1
        view = (7 << 3) | 2
        at = self.kdata("_kos_views", 7 * VIEW_SIZE)
        z.phys[at:at + VIEW_SIZE] = (bytes([2, PROCESS_PID, 2, 0, 0, 9, 1,
                                            0x64]) + bytes(5))
        self.view_op(z, OP_OPEN, view)
        self.assertEqual(hardware(z)[9], 0x64)
        self.assertEqual(cached(z) >> 8, 0)
        self.view_op(z, OP_CLOSE, view)
        self.assertEqual(hardware(z)[9], PROCESS_IMAGE[1])
        self.assertEqual(cached(z), self.sym("t_process_image"))

    def test_refusals_change_nothing(self):
        z = self.boot()
        self.arm_views(z)
        self.view_op(z, OP_OPEN, VIEW_A)
        self.view_op(z, OP_OPEN, VIEW_B)
        stale = (VIEW_A & 0xF8) | ((VIEW_A + 1) & 7)
        for op, view, error in ((OP_OPEN, VIEW_A, EBUSY),
                                (OP_CLOSE, VIEW_A, EBUSY),
                                (OP_OPEN, stale, EINVAL),
                                (OP_CLOSE, VIEW_A & 0xF8, EINVAL),
                                (OP_OPEN, 0x80 | VIEW_A, EINVAL),
                                (3, VIEW_B, EINVAL)):
            with self.subTest(op=op, view=view):
                state = (hardware(z), mirror(z), cached(z),
                         self.view_state(z))
                carry, a, hl = self.view_op(z, op, view)
                self.assertEqual((carry, a, hl), (1, error, 0))
                self.assertTrue(z.iff1)
                self.assertEqual((hardware(z), mirror(z), cached(z),
                                  self.view_state(z)), state)

    def test_view_operation_cost(self):
        """Informational: the T-states of OPEN and CLOSE of a two-page
        zone, the RST included (the target is 800 each)."""
        z = self.boot()
        self.arm_views(z)
        costs = {}
        for name, op, view in (("open", OP_OPEN, VIEW_A),
                               ("open over a view", OP_OPEN, VIEW_B),
                               ("close to a view", OP_CLOSE, VIEW_B),
                               ("close to own pages", OP_CLOSE, VIEW_A)):
            start = z.tstates
            carry, _, _ = self.view_op(z, op, view)
            self.assertEqual(carry, 0)
            costs[name] = z.tstates - start
        sys.stderr.write("\nview operations (T): %s\n" % ", ".join(
            "%s %d" % item for item in costs.items()))


class TestNmiInjection(Mk2Case):
    """An NMI after every instruction of each switch sequence."""

    # ---- the sequences: (prepare, done) on a booted board -------------
    def seq_gate(self, z, number):
        z.phys[self.page0(ARGS):self.page0(ARGS) + 4] = bytes([1, 2, 3, 4])
        self.set_regs(z, 7)
        z.a, z.h, z.l = number, ARGS >> 8, ARGS & 0xFF
        z.pc = self.sym("p_call")
        z.iff1 = z.iff2 = True
        end = self.sym("p_return")
        return lambda z: z.pc == end

    def seq_remap_load(self, z):
        z.a = 0x5A
        z.pc = self.sym("p_remap")
        self.run_to(z, "p_remap_done")
        return self.seq_gate(z, SYS_LOAD)

    def seq_remap(self, z):
        z.phys[self.page0(ARGS)] = 0x48
        return self.seq_gate(z, SYS_REMAP)

    def seq_working_remap(self, z):
        z.a = 0x5B
        z.pc = self.sym("p_remap")
        end = self.sym("p_remap_done")
        return lambda z: z.pc == end

    def seq_irq(self, z):
        self.set_regs(z, 8)
        z.assert_int(CTC3_VECTOR)
        idle = self.sym("p_idle")
        return lambda z: z.pc == idle and not z.int_pending

    def seq_event(self, z):
        self.arm_event(z)
        self.set_cell(z, "t_post_on_irq", 1)
        self.set_regs(z, 9)
        z.assert_int(CTC3_VECTOR)
        idle = self.sym("p_idle")
        return lambda z: (z.pc == idle and not z.int_pending and
                          z.rd(P_TALLY) == 1)

    def seq_view(self, z, opened, op, view):
        self.arm_views(z)
        for first in opened:
            self.view_op(z, OP_OPEN, first)
        self.set_regs(z, 10)
        z.h, z.l = op, view
        z.pc = self.sym("p_view")
        z.iff1 = z.iff2 = True
        end = self.sym("p_view_done")
        return lambda z: z.pc == end

    def sequences(self):
        return (("gate in and out", lambda z: self.seq_gate(z, SYS_SUM)),
                ("gate out reloading a remapped bank", self.seq_remap_load),
                ("system remap", self.seq_remap),
                ("working remap", self.seq_working_remap),
                ("irq in and out", self.seq_irq),
                ("event delivery and return", self.seq_event),
                ("view open", lambda z: self.seq_view(z, (), OP_OPEN,
                                                      VIEW_A)),
                ("view close to the view below",
                 lambda z: self.seq_view(z, (VIEW_A, VIEW_B), OP_CLOSE,
                                         VIEW_B)),
                ("view close to the own pages",
                 lambda z: self.seq_view(z, (VIEW_A,), OP_CLOSE, VIEW_A)))

    def reference(self, prepare):
        z = self.boot()
        done = prepare(z)
        trace = [(hardware(z), mirror(z))]
        while not done(z):
            z.step()
            trace.append((hardware(z), mirror(z)))
            self.assertLess(len(trace), 5000)
        return trace, self.final(z)

    def final(self, z):
        return (snapshot(z), z.rd(P_TALLY),
                bytes(z.phys[self.page0(ARGS):self.page0(ARGS) + 6]),
                self.view_state(z))

    def assert_ordering(self, name, trace):
        """Mirror before OUT: at every boundary a mirror differs from the
        hardware only in what the next mapper write installs."""
        for b, (hw, mir) in enumerate(trace):
            diff = {r for r in range(17) if hw[r] != mir[r]}
            nxt = next((j for j in range(b + 1, len(trace))
                        if trace[j][0] != trace[j - 1][0]), None)
            if nxt is None:
                self.assertEqual(diff, set(), "%s: boundary %d" % (name, b))
                continue
            new = trace[nxt][0]
            for r in diff:
                self.assertEqual(mir[r], new[r],
                                 "%s: boundary %d register %d" % (name, b, r))
                self.assertNotEqual(trace[nxt - 1][0][r], new[r])

    def test_every_sequence_orders_mirror_before_out(self):
        for name, prepare in self.sequences():
            with self.subTest(sequence=name):
                trace, _ = self.reference(prepare)
                self.assertTrue(any(trace[i][0] != trace[i + 1][0]
                                    for i in range(len(trace) - 1)),
                                "%s changes no mapping" % name)
                self.assert_ordering(name, trace)

    def test_an_nmi_after_every_instruction(self):
        rt_vector = self.sym("t_rt_tick")
        for name, prepare in self.sequences():
            trace, expect = self.reference(prepare)
            steps = len(trace) - 1
            for k in range(steps):
                with self.subTest(sequence=name, step=k):
                    z = self.boot()
                    done = prepare(z)
                    for _ in range(k):
                        z.step()
                    resume, sp = z.pc, z.sp
                    ticks = self.cell(z, "t_rt_count", 2)
                    z.nmi_pending = True
                    z.step()
                    self.assertEqual(z.pc, 0x0066)
                    # The stub is in whichever page 0 is mapped, and the
                    # return address went to RAM.
                    self.assertEqual(bytes(z.rd(0x66 + i) for i in range(3)),
                                     NMI_STUB)
                    self.assertEqual(z.mapper.translate(z.sp)[0], "sram")
                    self.assertEqual(z.rd(z.sp) | (z.rd(z.sp + 1) << 8),
                                     resume)
                    at_nmi = (hardware(z), mirror(z))
                    self.assertEqual(at_nmi, trace[k])
                    reached = False
                    while not (z.pc == resume and z.sp == sp):
                        reached |= z.pc == rt_vector
                        z.step()
                    self.assertTrue(reached)
                    self.assertEqual((hardware(z), mirror(z)), at_nmi)
                    self.assertEqual(self.cell(z, "t_rt_count", 2),
                                     ticks + 1)
                    for _ in range(steps - k):
                        z.step()
                    self.assertTrue(done(z))
                    self.assertEqual(self.final(z), expect)


class TestGateCost(Mk2Case):
    """The native null call's round trip: the
    T-states from the caller's RST 30h to its next instruction, less the
    dispatcher body (the stub dispatcher).  Informational numbers; the
    test checks that the gate returns exactly."""

    def body_and_total(self, z, call, back, syms):
        dispatch = syms["_kernel_syscall_dispatch"]
        resume = syms["kos_syscall_dispatch"] + 9   # after its CALL
        z.pc = call
        start = z.tstates
        z.run(LIMIT, stops=StopSet([dispatch]), check_first=False)
        enter = z.tstates
        z.run(LIMIT, stops=StopSet([resume]), check_first=False)
        body = z.tstates - enter
        z.run(LIMIT, stops=StopSet([back]), check_first=False)
        self.assertEqual(z.pc, back)
        return z.tstates - start - body

    def test_gate_round_trip(self):
        z = self.boot()
        self.set_regs(z, 1)
        z.a, z.h, z.l = SYS_NOP, ARGS >> 8, ARGS & 0xFF
        z.iff1 = z.iff2 = True
        caller_sp = z.sp
        mk2 = self.body_and_total(z, self.sym("p_call"),
                                  self.sym("p_return"), self.syms)
        self.assertGreater(mk2, 0)
        self.assertEqual(z.sp, caller_sp)
        self.assertEqual((z.mapper.dat_bank, z.mapper.map_enable), (1, 1))


# ---- the executable-zone pair (build-mk2trans/exec) -----------------------
#
# The kernel's transition sources (the event core included) around the
# production RST 28h body, kernel/memory/mk2/view_ops.asm (DATA OPEN /
# CLOSE / REPLACE, EXEC ENTER / LEAVE, the activation pool) and
# kernel/memory/mk2/view.c, and a program compiled by SDCC with the SDK's
# user/sdk/src/mk2/vcall.asm (veneer engine, startup view cache, fatal
# exit) and mk2/bcall.asm (__banked adapter) and three CODE overlays in
# two zones; tests/target/mk2trans/exec/xpsim.py places and boots it as
# the loader would and writes the CODE view records the loader prepares.
# The Exec classes prove the SDCC conventions the veneers keep and their
# results; A->B->A, A->A, A->C->A, a syscall from an overlay, nesting to
# the bounds and the refusal past them; every refusal of ENTER, LEAVE and
# REPLACE; lifetimes; an NMI after every instruction, an IRQ at every
# instruction and an IRQ delivering an event at every instruction of each
# sequence; the low-stack launch and the 16/40/8 layout; the owner's R1
# limits.

PROG = os.path.join(xpsim.BUILD, "prog")
EFAULT = 0x0C
FAULT_SEGMENT, FAULT_DEPTH, FAULT_ENTER, FAULT_LEAVE = 1, 2, 3, 4
RAN_A, RAN_B, RAN_C, RAN_BANKED = 1, 2, 4, 8
OTHER_PID = 2
STORY = 3           # the "story" DATA zone: page 2, entry 10


def asm(name):
    with open(os.path.join(PROG, "tests_target_mk2trans_exec_%s.asm" % name)) as f:
        return f.read()


def function(text, name):
    match = re.search(r"^_%s::\n(.*?)(?=^_\w+::|\Z)" % name, text, re.S | re.M)
    return match.group(1)


@require(xpsim.built(), "make mk2trans builds the images")
class ExecCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.P = xpsim.Proof()

    def byte(self, z, name):
        return self.P.pbytes(z, name, 1)[0]

    def set_byte(self, z, name, value):
        z.phys[self.P.pphys(self.P.p(name))] = value

    def assert_clean(self, z):
        """No activation left, every zone on its default, the identity
        back: the state a round trip must restore."""
        self.assertEqual(self.P.live_acts(z), [])
        self.assertEqual(self.P.tops(z), bytes(4))
        self.assertEqual(hardware(z)[8:16], xpsim.PROCESS_IMAGE)
        self.assertEqual(mirror(z), hardware(z))
        self.assertEqual(xpsim.cached(z), self.P.k("_kos_dat_images") + 8)

    def fatal(self, z, name):
        """Run a scenario that must end in the fatal exit: (reason,
        error)."""
        self.P.start_scenario(z, name)
        self.P.run_to(z, "t_exited")
        self.assertEqual(self.P.kbytes(z, "t_exit_count", 1)[0], 1)
        self.assertEqual(self.P.kword(z, "t_exit_status"), EFAULT)
        fault = self.P.pbytes(z, "_kos_vcall_fault", 2)
        return fault[0], fault[1]

    def refused(self, z, op, value, error, e=0):
        """RST 28h refused with `error` and the kernel state unchanged."""
        before = self.P.kernel_state(z)
        self.assertEqual(self.P.rst28(z, op, value, e=e), (1, error, 0))
        self.assertEqual(self.P.kernel_state(z), before)

    def story_view(self, z, pages=(0x66,), index=15, gen=1):
        """A prepared DATA view of the story zone (page 2)."""
        return self.P.arm_data_view(z, STORY, 10, list(pages), index, gen)


class TestExecConventions(ExecCase):
    """What SDCC 4.5.0 emits, which the veneers must keep."""

    def test_ordinary_calls_use_registers_then_the_stack(self):
        main = asm("xp_main")
        # sdcccall(1): A / L, HL / DE, then the stack; 32-bit in HLDE.
        self.assertRegex(main, r"ld\s+de, #0x2233\n\s+ld\s+a, #0x11\n\s+call\s+_xv_a8")
        ova = asm("xp_ova")
        # astk cleans its own stack arguments; a32 leaves them to its caller.
        self.assertRegex(function(ova, "astk"), r"pop\s+hl\n(.|\n)*jp\s+\(hl\)")
        self.assertRegex(function(ova, "a32"), r"\n\s+ret\s*\n")
        self.assertRegex(main, r"call\s+_xv_a32\n\s+pop\s+af\n\s+inc\s+sp")

    def test_banked_calls_name_the_ordinal_of_the_segment_area(self):
        """The bank SDCC gives a __banked definition is the trailing
        number of its code segment's name (_XSEG<n>), 0 in permanent code;
        the call loads E with it and HL with the entry, and the callee
        reads SP+5."""
        main = asm("xp_main")
        self.assertRegex(main, r"ld\s+e, #b_bk_a32\n\s+ld\s+hl, #_bk_a32\n"
                               r"\s+call\s+___sdcc_bcall_ehl")
        for seg, name in ((1, "bk_a32"), (2, "bk_b16"), (3, "bk_c8"),
                          (0, "pk_add")):
            self.assertEqual(self.P.psyms["b_" + name], seg)
        self.assertIn("ld\thl, #5", function(asm("xp_ovc"), "bk_c8"))


class TestExecVeneers(ExecCase):
    def test_results_arguments_and_the_exact_return(self):
        z = self.P.boot()
        before = self.P.regs(z)
        sp = z.sp
        self.P.scenario(z, "_s_basic")
        self.assertEqual(z.sp, sp)
        # IX and the alternate set survive; IY is SDCC's scratch.
        for name in ("ix", "alt_a", "alt_b", "alt_c", "alt_d", "alt_e",
                     "alt_h", "alt_l"):
            self.assertEqual(getattr(z, name), before[name], name)
        self.assertEqual(self.byte(z, "_r8"), 0x66)
        self.assertEqual(self.P.pword(z, "_r16"), 0x1234)
        self.assertEqual(self.P.plong(z, "_r32"), 0x1122349A)
        self.assertEqual(self.P.pword(z, "_r16b"), 0x1006)
        self.assertEqual(self.byte(z, "_xp_ran"), RAN_A)
        self.assert_clean(z)

    def test_banked_calls_in_both_zones(self):
        z = self.P.boot()
        self.P.scenario(z, "_s_banked")
        self.assertEqual(self.P.plong(z, "_r32b"), 0x01020314)
        self.assertEqual(self.P.pword(z, "_r16c"), 0x3333)
        self.assertEqual(self.byte(z, "_r8"), 0x42)
        self.assertEqual(self.byte(z, "_xp_ran"), RAN_BANKED)
        self.assert_clean(z)

    def test_ordinal_zero_is_a_plain_call(self):
        """A __banked definition in permanent code (ordinal 0): no RST 28h,
        no bank table read, the SP+5 shape and the result."""
        z = self.P.boot()
        done = self.P.start_scenario(z, "_s_bplain")
        seen = []
        while not done(z):
            if z.pc in (0x0028, 0x0030):
                seen.append(z.pc)
            z.step()
        self.assertEqual(seen, [])
        self.assertEqual(self.P.pword(z, "_r16b"), 0x1234)
        self.assert_clean(z)

    def frame_stack(self, z):
        """The veneer engine's frame stack (vcall.asm _DATA: vc_fp follows
        kos_vc_target, vc_frames follows kos_vc_banks)."""
        fp = self.P.pword(z, "kos_vc_target", 2)
        base = self.P.p("kos_vc_banks") + 8
        return self.P.pbytes(z, "kos_vc_banks", fp - base, 8)

    def test_the_frames_the_target_sees(self):
        """Ordinary: the target's return is the epilogue and the frame
        stack holds {caller's return, cookie}.  __banked: SP+0 is the
        adapter's return, SP+2 the cookie, SP+3 the caller's return and
        the first argument at SP+5 - the three bytes SDCC reserves."""
        z = self.P.boot()
        self.P.start_fragment(z, "p_v16")
        while not (z.pc == self.P.p("_a16") and
                   z.mapper.entries[12] == 0x60):
            z.step()
        frame = self.frame_stack(z)
        self.assertEqual(len(frame), 3)
        self.assertEqual(frame[0] | frame[1] << 8, self.P.p("p_v16_done"))
        self.assertEqual(frame[2], self.P.tops(z)[0])
        self.assertEqual(frame[2] & 0x80, 0x80)
        ret = z.rd(z.sp) | (z.rd(z.sp + 1) << 8)
        self.assertTrue(self.P.p("kos_vcall") < ret <
                        self.P.p("kos_vc_bad_segment"))
        z = self.P.boot()
        sp = z.sp
        self.P.start_scenario(z, "_s_banked")
        while not (z.pc == self.P.p("_bk_a32") and
                   z.mapper.entries[12] == 0x60):
            z.step()
        caller_sp = z.sp + 5
        self.assertEqual(z.rd(z.sp + 2), self.P.tops(z)[0])
        ret = z.rd(z.sp + 3) | (z.rd(z.sp + 4) << 8)
        self.assertTrue(self.P.p("_s_banked") < ret < self.P.p("_s_aba"))
        arg = sum(z.rd(caller_sp + i) << (8 * i) for i in range(4))
        self.assertEqual(arg, 0x01020304)
        self.assertLess(caller_sp, sp)

    def test_a_cached_call_makes_no_syscall(self):
        """After startup a veneer call reaches RST 28h twice (ENTER,
        LEAVE) and never RST 30h."""
        z = self.P.boot()
        done = self.P.start_fragment(z, "p_v16")
        seen = []
        while not done(z):
            if z.pc in (0x0028, 0x0030):
                seen.append(z.pc)
            z.step()
        self.assertEqual(seen, [0x0028, 0x0028])
        self.assertEqual((z.d << 8) | z.e, 0x1234)

    def test_startup_asks_seg_info_once_per_code_segment(self):
        """kos_vcall_init: one SEG_INFO for each nonzero bank-table entry
        (segments 1-3), none for the DATA segment, and both caches."""
        z = self.P.boot(segments=False)
        views = {seg: self.P.code_view(z, xpsim.SEGMENT_ZONE[seg],
                                       xpsim.SEGMENT_OBJECT[seg],
                                       [first], xpsim.EXEC_ZONES)
                 for seg, (_b, first) in xpsim.SEGMENTS.items()}
        self.P.arm_seginfo(z, {seg: (xpsim.KIND_CODE, view)
                               for seg, view in views.items()})
        done = self.P.start_scenario(z, "_kos_vcall_init")
        asked = []
        while not done(z):
            if z.pc == 0x0030:
                asked.append(z.rd(self.P.p("_kos_scratch")))
            z.step()
        self.assertEqual(asked, [1, 2, 3])
        cache = [views[1], views[2], views[3], 0, 0, 0, 0, 0]
        self.assertEqual(list(self.P.pbytes(z, "kos_vc_banks", 8)), cache)
        self.assertEqual(list(self.P.pbytes(z, "kos_vc_target", 8, 4)), cache)


class TestExecRecursion(ExecCase):
    def pages_run(self, z, done):
        """The physical pages code ran from in the exec zone, in order of
        change: a hidden caller's code would show as a wrong page."""
        seq = []
        while not done(z):
            if 0x8000 <= z.pc < 0xC000:
                page = z.mapper.entries[8 + (z.pc >> 13)]
                if not seq or seq[-1] != page:
                    seq.append(page)
            z.step()
        return seq

    def test_a_b_a_on_one_zone(self):
        z = self.P.boot()
        done = self.P.start_scenario(z, "_s_aba")
        self.assertEqual(self.pages_run(z, done),
                         [0x60, 0x62, 0x60, 0x62, 0x60])
        self.assertEqual(self.P.pword(z, "_r16"), 0x1111)
        self.assertEqual(self.byte(z, "_xp_ran"), RAN_A | RAN_B)
        self.assert_clean(z)

    def test_a_to_a_on_its_own_top(self):
        z = self.P.boot()
        acts = []
        self.P.start_scenario(z, "_s_self")
        while z.pc != self.P.p("p_done"):
            if z.pc == self.P.p("_a_self"):
                acts.append(len(self.P.live_acts(z)))
            z.step()
        self.assertEqual(acts, [1, 2, 3, 4])   # one record per invocation
        self.assertEqual(self.P.pword(z, "_r16"), 0x43)
        self.assert_clean(z)

    def test_a_c_a_across_zones(self):
        z = self.P.boot()
        self.P.start_scenario(z, "_s_cross")
        both = False
        while z.pc != self.P.p("p_done"):
            if z.pc == self.P.p("_a_leaf"):
                # C (zone 2) stays shown while A runs again in zone 1.
                both = (z.mapper.entries[11] == 0x64 and
                        z.mapper.entries[12] == 0x60)
            z.step()
        self.assertTrue(both)
        self.assertEqual(self.P.pword(z, "_r16"), 0x2111)
        self.assert_clean(z)

    def test_a_syscall_from_an_overlay_returns_into_it(self):
        z = self.P.boot()
        self.P.scenario(z, "_s_sys")
        self.assertEqual(self.P.pword(z, "_r16"), 0x057A)
        self.assert_clean(z)

    def test_sixteen_frames_nest_and_the_seventeenth_runs_nothing(self):
        z = self.P.boot()
        self.set_byte(z, "_s_depth", 15)
        self.P.scenario(z, "_s_rec")
        self.assertEqual(self.P.pword(z, "_r16"), 15)
        self.assertEqual(self.byte(z, "_xp_rec_entries"), 16)
        self.assert_clean(z)
        z = self.P.boot()
        self.set_byte(z, "_s_depth", 16)
        self.assertEqual(self.fatal(z, "_s_rec")[0], FAULT_DEPTH)
        self.assertEqual(self.byte(z, "_xp_rec_entries"), 16)
        self.assertEqual(self.P.live_acts(z), [])   # the exit released them

    def test_banked_nesting_meets_the_pool_bound(self):
        z = self.P.boot()
        self.set_byte(z, "_s_depth", 15)
        self.P.scenario(z, "_s_brec")
        self.assertEqual(self.P.pword(z, "_r16"), 15)
        self.assert_clean(z)
        z = self.P.boot()
        self.set_byte(z, "_s_depth", 16)
        self.assertEqual(self.fatal(z, "_s_brec"), (FAULT_ENTER, ENOSPC))
        self.assertEqual(self.byte(z, "_xp_rec_entries"), 16)
        self.assertEqual(self.P.live_acts(z), [])


class TestExecRefusals(ExecCase):
    def test_enter_refusals_change_nothing(self):
        z = self.P.boot()
        a = self.P.views[1]
        data = self.story_view(z)
        for value in (0x00, a & 0xF8, (a & 0xF8) | ((a + 1) & 7) or 1,
                      0x80 | 1, data):
            with self.subTest(view=value):
                self.refused(z, OP_ENTER, value, EINVAL)
        foreign = self.P.arm_data_view(z, 1, 12, [0x60, 0x55], index=14,
                                       pid=OTHER_PID)
        self.P.kput(z, "_kos_views", bytes([(foreign & 7) | 0x88]),
                    13 * (foreign >> 3))
        self.refused(z, OP_ENTER, foreign, EINVAL)
        self.P.kput(z, "_kos_event_in_handler", b"\x01", xpsim.PROCESS_PID)
        self.refused(z, OP_ENTER, a, EBUSY)

    def test_every_other_operation_is_refused(self):
        """H = 0 (no far window) and H >= 6 are EINVAL, whatever L and E."""
        z = self.P.boot()
        for op in (0, 6, 7, 0x80, 0xFF):
            for value in (0, self.P.views[1], 0x81):
                with self.subTest(op=op, value=value):
                    self.refused(z, op, value, EINVAL, e=self.P.views[2])

    def test_a_full_pool_refuses_enter_and_a_suspended_parent_keeps_it(self):
        z = self.P.boot()
        parent = bytes([1, OTHER_PID, 0x09, 0]) * 16
        self.P.kput(z, "_kos_acts", parent)
        self.refused(z, OP_ENTER, self.P.views[1], ENOSPC)
        self.P.start_scenario(z, "_s_basic")
        self.P.run_to(z, "t_exited")
        self.assertEqual(self.P.pbytes(z, "_kos_vcall_fault", 2),
                         bytes([FAULT_ENTER, ENOSPC]))
        self.assertEqual(self.byte(z, "_xp_ran"), 0)   # no target ran
        self.assertEqual(self.P.acts(z), parent)       # the parent's kept

    def test_leave_refusals_change_nothing(self):
        z = self.P.boot()
        _c, _a, outer = self.P.rst28(z, OP_ENTER, self.P.views[1])
        _c, _a, inner = self.P.rst28(z, OP_ENTER, self.P.views[2])
        self.refused(z, OP_LEAVE, outer, EBUSY)            # not the top
        self.refused(z, OP_LEAVE, inner & 0x7F, EINVAL)    # a view id
        self.refused(z, OP_LEAVE, inner ^ 0x03, EINVAL)    # stale generation
        self.refused(z, OP_LEAVE, 0x80, EINVAL)            # generation 0
        self.refused(z, OP_LEAVE, 0x80 | (15 << 3) | 1, EINVAL)  # free slot
        self.P.kput(z, "_kos_event_in_handler", b"\x01", xpsim.PROCESS_PID)
        self.refused(z, OP_LEAVE, inner, EBUSY)            # in a handler
        self.P.kput(z, "_kos_event_in_handler", b"\x00", xpsim.PROCESS_PID)
        self.assertEqual(self.P.rst28(z, OP_LEAVE, inner)[0], 0)
        self.assertEqual(hardware(z)[12:14], (0x60, 0x55))  # A again
        self.assertEqual(self.P.rst28(z, OP_LEAVE, outer)[0], 0)
        self.refused(z, OP_LEAVE, outer, EINVAL)           # left already
        self.assert_clean(z)

    def test_a_foreign_cookie_is_refused(self):
        """An activation record of another process (a suspended parent's)
        is not the running process's, even on top of a zone."""
        z = self.P.boot()
        self.P.kput(z, "_kos_acts", bytes([2, OTHER_PID, self.P.views[1], 0]),
                    4 * 5)
        cookie = 0x80 | (5 << 3) | 2
        top = 8 * xpsim.PROCESS_PID + 4
        self.P.kput(z, "_kos_zone_state", bytes([cookie]), top)
        self.refused(z, OP_LEAVE, cookie, EINVAL)

    def test_data_operations_refuse_a_code_view(self):
        z = self.P.boot()
        a = self.P.views[1]
        self.refused(z, OP_OPEN, a, EBUSY)
        self.refused(z, OP_CLOSE, a, EBUSY)
        self.refused(z, OP_REPLACE, a, EBUSY, e=self.story_view(z))
        _c, _a, cookie = self.P.rst28(z, OP_ENTER, a)
        self.refused(z, OP_OPEN, a, EBUSY)
        self.refused(z, OP_CLOSE, a, EBUSY)    # no top equals a view id
        self.refused(z, OP_CLOSE, cookie, EINVAL)
        self.P.rst28(z, OP_OPEN, self.story_view(z, index=14))
        self.refused(z, OP_REPLACE, self.story_view(z), EBUSY, e=cookie)

    def test_bad_segment_ids_run_nothing(self):
        for name in ("_s_bad_data", "_s_bad_id"):
            with self.subTest(scenario=name):
                z = self.P.boot()
                self.assertEqual(self.fatal(z, name)[0], FAULT_SEGMENT)
                self.assertEqual(self.byte(z, "_xp_ran"), 0)
                self.assertEqual(self.P.live_acts(z), [])

    def test_a_refused_leave_exits_with_efault(self):
        """The epilogue's LEAVE refused (a handler state the program could
        never reach legally): the fatal exit, nothing returned."""
        z = self.P.boot()
        self.P.start_fragment(z, "p_v16")
        while z.pc != self.P.p("_a16"):
            z.step()
        self.P.kput(z, "_kos_event_in_handler", b"\x01", xpsim.PROCESS_PID)
        self.P.run_to(z, "t_exited")
        self.assertEqual(self.P.kword(z, "t_exit_status"), EFAULT)
        self.assertEqual(self.P.pbytes(z, "_kos_vcall_fault", 2),
                         bytes([FAULT_LEAVE, EBUSY]))
        self.assertEqual(self.P.live_acts(z), [])


class TestExecViews(ExecCase):
    """The production body (view_ops.asm) with DATA views and CODE
    activations together."""

    def writes(self, z, op, value, e=0):
        """The mapper entries one RST 28h writes (every OUT (C),A or
        OUT (n),A to an entry port, an unchanged page included), and its
        carry and HL."""
        written = []
        done = self.P.start_fragment(z, "p_rst", hl=(op << 8) | value, de=e)
        while not done(z):
            first, second = z.rd(z.pc), z.rd(z.pc + 1)
            if first == 0xED and second == 0x79 and z.c < 16 and \
                    not z.b & 0x80:
                written.append(z.c)
            elif first == 0xD3 and second < 16 and not z.a & 0x80:
                written.append(second)
            z.step()
        return written, (z.f & 1, (z.h << 8) | z.l)

    def test_enter_and_leave_write_exactly_their_zone(self):
        z = self.P.boot()
        self.P.rst28(z, OP_OPEN, self.story_view(z))
        written, (carry, cookie) = self.writes(z, OP_ENTER,
                                               self.P.views[1])
        self.assertEqual((carry, written), (0, [12, 13]))
        self.assertEqual(hardware(z)[10:14], (0x66, 0x53, 0x60, 0x55))
        written, result = self.writes(z, OP_ENTER, self.P.views[3])
        self.assertEqual(written, [11])
        self.assertEqual(hardware(z)[10:14], (0x66, 0x64, 0x60, 0x55))
        written, result = self.writes(z, OP_LEAVE, result[1])
        self.assertEqual(written, [11])
        written, result = self.writes(z, OP_LEAVE, cookie)
        self.assertEqual((result, written), ((0, 0), [12, 13]))
        self.assertEqual(hardware(z)[10:14], (0x66, 0x53, 0x54, 0x55))

    def test_a_data_view_keeps_the_identity_dropped_across_activations(self):
        """Identity is the running image only when no zone has a top: a
        LEAVE to the own pages with a DATA view open leaves it dropped,
        and the last CLOSE brings it back."""
        z = self.P.boot()
        view = self.story_view(z)
        self.P.rst28(z, OP_OPEN, view)
        _c, _a, cookie = self.P.rst28(z, OP_ENTER, self.P.views[1])
        self.P.rst28(z, OP_LEAVE, cookie)
        self.assertEqual(self.P.tops(z), bytes([0, 0, view, 0]))
        self.assertEqual(xpsim.cached(z) >> 8, 0)
        self.P.rst28(z, OP_CLOSE, view)
        self.assert_clean(z)

    def test_an_overlay_reads_a_data_view_and_makes_a_syscall(self):
        z = self.P.boot()
        z.phys[0x66 * xpsim.PAGE] = 0x5A
        view = self.story_view(z)
        self.P.rst28(z, OP_OPEN, view)
        self.P.scenario(z, "_s_data")
        self.assertEqual(self.P.pword(z, "_r16"), 0x015A)
        self.assertEqual(self.P.tops(z), bytes([0, 0, view, 0]))
        self.assertEqual(hardware(z)[10:14], (0x66, 0x53, 0x54, 0x55))
        self.P.rst28(z, OP_CLOSE, view)
        self.assert_clean(z)

    def test_cookies_cycle_their_generations_and_never_equal_a_view(self):
        z = self.P.boot()
        cookies = []
        for _ in range(8):
            _c, _a, cookie = self.P.rst28(z, OP_ENTER, self.P.views[1])
            cookies.append(cookie)
            self.P.rst28(z, OP_LEAVE, cookie)
        self.assertEqual([c & 7 for c in cookies], [1, 2, 3, 4, 5, 6, 7, 1])
        self.assertTrue(all(c & 0xF8 == 0x80 for c in cookies))
        self.assert_clean(z)

    def test_replace_swaps_the_top_and_writes_its_zone_once(self):
        z = self.P.boot()
        below = self.story_view(z, (0x67,), index=13)
        old = self.story_view(z, (0x68,), index=14)
        new = self.story_view(z, (0x69,), index=15)
        self.P.rst28(z, OP_OPEN, below)
        self.P.rst28(z, OP_OPEN, old)
        before = hardware(z)
        written, result = self.writes(z, OP_REPLACE, new, e=old)
        self.assertEqual((result, written), ((0, 0), [10]))
        changed = [r for r in range(17) if hardware(z)[r] != before[r]]
        self.assertEqual(changed, [10])
        self.assertEqual(hardware(z)[10], 0x69)
        pool = self.P.views_pool(z)
        rec = lambda v: pool[13 * (v >> 3):13 * (v >> 3) + 13]
        self.assertEqual(rec(old)[0], old & 7)               # closed
        self.assertEqual(rec(new)[0], 0x80 | (new & 7))       # open
        self.assertEqual(rec(new)[3], below)                  # below kept
        self.assertEqual(self.P.tops(z)[2], new)
        self.assertEqual(self.P.rst28(z, OP_CLOSE, new)[0], 0)
        self.assertEqual(hardware(z)[10], 0x67)
        self.assertEqual(self.P.rst28(z, OP_CLOSE, below)[0], 0)
        self.assert_clean(z)

    def test_replace_refuses_before_anything_changes(self):
        z = self.P.boot()
        va = self.story_view(z, (0x67,), index=12)
        vb = self.story_view(z, (0x68,), index=13)
        vc = self.story_view(z, (0x69,), index=14)
        foreign = self.P.arm_data_view(z, STORY, 10, [0x6A], index=11,
                                       pid=OTHER_PID)
        self.P.rst28(z, OP_OPEN, va)
        self.P.rst28(z, OP_OPEN, vb)
        for new, old, error in (
                (vc, va, EBUSY),          # the replaced view is not the top
                (va, vb, EBUSY),          # the new view is open
                (vc ^ 3, vb, EINVAL),     # a stale new view
                (0, vb, EINVAL),
                (foreign, vb, EINVAL),    # another process's
                (self.P.views[1], vb, EBUSY),   # a CODE view (always open)
                (vc, 0, EBUSY),
                (vc, 0x80 | vb, EBUSY)):
            with self.subTest(new=new, old=old):
                self.refused(z, OP_REPLACE, new, error, e=old)
        # A zone that shows no view.
        z = self.P.boot()
        vc = self.story_view(z)
        self.refused(z, OP_REPLACE, vc, EINVAL, e=vc)

    def test_a_handler_replaces_only_its_own_views(self):
        z = self.P.boot()
        va = self.story_view(z, (0x67,), index=12)
        vb = self.story_view(z, (0x68,), index=13)
        vc = self.story_view(z, (0x69,), index=14)
        self.P.rst28(z, OP_OPEN, va)
        self.P.kput(z, "_kos_event_in_handler", b"\x01", xpsim.PROCESS_PID)
        self.refused(z, OP_REPLACE, vb, EINVAL, e=va)
        self.assertEqual(self.P.rst28(z, OP_OPEN, vb)[0], 0)
        self.assertEqual(self.P.rst28(z, OP_REPLACE, vc, e=vb)[0], 0)
        pool = self.P.views_pool(z)
        self.assertEqual(pool[13 * (vc >> 3)] & 0xC0, 0xC0)
        self.assertEqual(pool[13 * (vc >> 3) + 3], va)
        self.assertEqual(hardware(z)[10], 0x69)


class TestExecLifetime(ExecCase):
    def test_a_hundred_cycles_leave_the_pool_empty(self):
        z = self.P.boot()
        cookies = set()
        for _ in range(100):
            carry, _a, cookie = self.P.rst28(z, OP_ENTER, self.P.views[1])
            self.assertEqual(carry, 0)
            cookies.add(cookie)
            self.assertEqual(self.P.rst28(z, OP_LEAVE, cookie)[0], 0)
        self.assertEqual(len(cookies), 7)     # generations 1-7 of slot 0
        self.assert_clean(z)

    def test_exit_inside_an_overlay_frees_only_its_activations(self):
        """The teardown's first step (view.c kos_act_release_process):
        the process's records free with their generation kept, a
        suspended parent's untouched."""
        z = self.P.boot()
        parent = bytes([3, OTHER_PID, 0x09, 0])
        self.P.kput(z, "_kos_acts", parent, 4 * 15)
        _c, _a, cookie = self.P.rst28(z, OP_ENTER, self.P.views[1])
        self.P.rst28(z, OP_ENTER, self.P.views[3])
        at = self.P.pphys(xpsim.BLOCK)
        z.phys[at:at + 2] = bytes([0x2A, 0])
        self.P.start_fragment(z, "p_call", a=0x00, hl=xpsim.BLOCK)
        self.P.run_to(z, "t_exited")                 # exit, overlays shown
        self.assertEqual(self.P.kword(z, "t_exit_status"), 0x2A)
        self.assertEqual(self.P.live_acts(z), [tuple(parent)])
        # The released record's generation stays, so the cookie is stale
        # for a process reusing the pid.
        self.assertEqual(self.P.acts(z)[0], (cookie & 7) << 3)


class ExecInjectionCase(ExecCase):
    def sequences(self):
        P = self.P
        enter = lambda z: P.start_fragment(z, "p_rst",
                                           hl=(OP_ENTER << 8) | P.views[1])

        def leave_below(z):
            P.rst28(z, OP_ENTER, P.views[1])
            _c, _a, c = P.rst28(z, OP_ENTER, P.views[2])
            return P.start_fragment(z, "p_rst", hl=(OP_LEAVE << 8) | c)

        def leave_own(z):
            _c, _a, c = P.rst28(z, OP_ENTER, P.views[1])
            return P.start_fragment(z, "p_rst", hl=(OP_LEAVE << 8) | c)

        def replace(z):
            old = self.story_view(z, (0x67,), index=14)
            new = self.story_view(z, (0x68,), index=15)
            P.rst28(z, OP_OPEN, old)
            return P.start_fragment(z, "p_rst", hl=(OP_REPLACE << 8) | new,
                                    de=old)

        def overlay_data(z):
            P.rst28(z, OP_OPEN, self.story_view(z))
            return P.start_scenario(z, "_s_data")
        return (("enter", enter), ("leave to the view below", leave_below),
                ("leave to the own pages", leave_own),
                ("replace", replace),
                ("veneer", lambda z: P.start_fragment(z, "p_v16")),
                ("banked", lambda z: P.start_fragment(z, "p_bnop")),
                ("a b a", lambda z: P.start_scenario(z, "_s_aba")),
                ("a c a", lambda z: P.start_scenario(z, "_s_cross")),
                ("overlay with a data view", overlay_data))


class TestExecNmiInjection(ExecInjectionCase):
    def assert_ordering(self, name, trace):
        """Mirror before OUT: at every boundary a mirror differs from the
        mapper only in what the next mapper write installs."""
        for b, step in enumerate(trace):
            hw, mir = step[0], step[1]
            diff = {r for r in range(17) if hw[r] != mir[r]}
            nxt = next((j for j in range(b + 1, len(trace))
                        if trace[j][0] != trace[j - 1][0]), None)
            if nxt is None:
                self.assertEqual(diff, set(), "%s: boundary %d" % (name, b))
                continue
            for r in diff:
                self.assertEqual(mir[r], trace[nxt][0][r],
                                 "%s: boundary %d register %d" % (name, b, r))

    def test_every_sequence_orders_mirror_before_out(self):
        for name, prepare in self.sequences():
            with self.subTest(sequence=name):
                trace, _ = self.P.reference(prepare)
                self.assertTrue(any(trace[i][0] != trace[i + 1][0]
                                    for i in range(len(trace) - 1)))
                self.assert_ordering(name, trace)

    def test_an_nmi_after_every_instruction(self):
        for name, prepare in self.sequences():
            trace, expect = self.P.reference(prepare)
            steps = len(trace) - 1
            for k in range(steps):
                with self.subTest(sequence=name, step=k):
                    z, done, at_nmi, entry, reached, after, tick = \
                        self.P.nmi_at(prepare, k, steps)
                    self.assertEqual(entry, (0x66, NMI_STUB, "sram",
                                             True))
                    self.assertEqual(at_nmi, trace[k][:2])
                    self.assertTrue(reached and tick)
                    self.assertEqual(after, at_nmi)
                    self.assertTrue(done)
                    self.assertEqual(self.P.final(z), expect)


    def test_the_map_stack_holds_an_nmi_at_every_body_instruction(self):
        """The body pushes nothing: an NMI taken while SP is on the
        8-byte kos_map_stack (the RT handler's pushes included) stays
        inside it."""
        low_bound, top = self.P.k("kos_map_stack"), \
            self.P.k("kos_map_stack_top")
        for name, prepare in self.sequences():
            trace, _ = self.P.reference(prepare)
            body = [k for k, step in enumerate(trace)
                    if low_bound <= step[4] <= top]
            self.assertTrue(body, name)
            for k in body:
                with self.subTest(sequence=name, step=k):
                    z = self.P.boot()
                    prepare(z)
                    for _ in range(k):
                        z.step()
                    resume, sp = z.pc, z.sp
                    # Adjacent reservations can share this address: an
                    # empty gate stack has SP at the map stack's base.
                    # Keep a genuine map-body SP at its base in the test.
                    if (sp == low_bound == self.P.k("kos_gate_stack_top")
                            and self.P.k("kos_syscall_entry") <= resume
                            < self.P.k("irq_ctc0_stub")):
                        continue
                    z.nmi_pending = True
                    low = sp
                    while True:
                        z.step()
                        low = min(low, z.sp)
                        if z.pc == resume and z.sp == sp:
                            break
                    self.assertGreaterEqual(low, low_bound)


class TestExecIrqInjection(ExecInjectionCase):
    def test_an_irq_at_every_instruction(self):
        for name, prepare in self.sequences():
            trace, expect = self.P.reference(prepare)
            for k in range(len(trace) - 1):
                with self.subTest(sequence=name, step=k):
                    z, _low = self.P.irq_at(prepare, k)
                    self.assertEqual(self.P.kbytes(z, "t_irq_count", 7)[3], 1)
                    self.assertEqual(self.P.final(z), expect)


class TestExecEventInjection(ExecInjectionCase):
    """CTC3's IRQ at every instruction of each sequence with an event
    pending for the program: wherever the IRQ exit finds program code
    (permanent or an overlay inside an activation) the event is
    delivered there; the handler (permanent code) runs with the
    interrupted zones shown, makes a syscall and returns through
    EVENT_RETURN; the sequence then ends exactly as without it."""

    def arm(self, z):
        row = xpsim.PROCESS_IMAGE[0]
        t, h = self.P.p("p_trampoline"), self.P.p("p_handler")
        self.P.kput(z, "_kos_event_table",
                    bytes([xpsim.PROCESS_PID, row, 0, 0, 0, 0,
                           t & 0xFF, t >> 8, h & 0xFF, h >> 8, 0, 0]))
        self.P.kput(z, "t_post_on_irq", b"\x01")

    def settled(self, z):
        """final() with the handler's own traces cleared, and the
        identity read as the mapping it names (after a syscall over a
        remapped bank it is the gate's copy of that bank)."""
        events = self.P.pword(z, "_xp_events")
        for name, length in (("_xp_events", 2), ("_xp_event_block", 6)):
            at = self.P.pphys(self.P.p(name))
            z.phys[at:at + length] = bytes(length)
        regs, kernel, data = self.P.final(z)
        hw, mir, ident = kernel[:3]
        if ident == self.P.k("kos_gate_image"):
            gate = self.P.kbytes(z, "kos_gate_image", 8)
            self.assertEqual(tuple(gate), hw[8:16])
            ident = None
        elif ident >> 8 == 0:
            ident = None
        return events, (regs, (hw, mir, ident) + kernel[3:], data)

    def test_an_event_at_every_instruction(self):
        self.inject(self.sequences(), {})

    def test_an_event_at_every_instruction_of_the_story_layout(self):
        """The 16 KiB permanent / 40 KiB data / 8 KiB common layout: the
        stack ends at 4000h; the event's frame, the handler and its
        syscall stay on page 1."""
        story = TestExecLowStack.story
        low = self.inject([("story %s" % op, story(self, op))
                           for op in (OP_OPEN, OP_CLOSE, OP_REPLACE)],
                          {"segments": False})
        self.assertGreaterEqual(min(low.values()), 0x2000)

    def inject(self, sequences, boot):
        delivered = {}
        low = {}
        for name, prepare in sequences:
            trace, expect = self.P.reference(prepare, **boot)
            expect = self.settled_expect(expect)
            delivered[name] = 0
            low[name] = 0x4000
            for k in range(len(trace) - 1):
                with self.subTest(sequence=name, step=k):
                    def armed(z, prepare=prepare):
                        self.arm(z)
                        return prepare(z)
                    z, sp, via_syscall = self.event_at(armed, k, **boot)
                    low[name] = min(low[name], sp)
                    self.assertEqual(self.P.kbytes(z, "t_irq_count", 7)[3], 1)
                    events, final = self.settled(z)
                    if via_syscall:
                        # Delivered at a syscall's exit: the frame holds
                        # the syscall's result, whose flags other than
                        # carry are unspecified (docs/abi.md 1).
                        final = self.carry_only(final)
                        exp = self.carry_only(expect)
                    else:
                        exp = expect
                    pending = self.P.kword(z, "_kos_event_table", 2)
                    self.assertEqual(events + pending, 1)
                    self.assertEqual(self.P.kbytes(
                        z, "_kos_event_in_handler", 1,
                        xpsim.PROCESS_PID)[0], 0)
                    delivered[name] += events
                    self.assertEqual(final, exp)
        for name in delivered:
            self.assertGreater(delivered[name], 0, name)
        sys.stderr.write("\nevents delivered per sequence (lowest SP): %s\n"
                         % ", ".join("%s %d (%04Xh)" % (n, delivered[n],
                                                        low[n])
                                     for n in delivered))
        return low

    F = REGS.index("alt_l") + 2           # final(): REGS, then a, f, ...

    def carry_only(self, final):
        regs = list(final[0])
        regs[self.F] &= 0x01
        return (tuple(regs),) + final[1:]

    def event_at(self, prepare, k, **boot):
        """xpsim irq_at, also telling whether the delivery was the
        syscall exit's: (machine, lowest program SP, via syscall)."""
        P = self.P
        z = P.boot(**boot)
        done = prepare(z)
        for _ in range(k):
            z.step()
        z.assert_int(xpsim.CTC3_VECTOR)
        low, via, count = z.sp, False, 0
        sys_exit = P.k("_kos_event_syscall_exit")
        irq_exit = P.k("_kos_event_irq_exit")
        enter = P.k("_kos_event_enter")
        last = None
        while not done(z):
            if z.pc in (sys_exit, irq_exit):
                last = z.pc
            if z.pc == enter:
                via = last == sys_exit
            z.step()
            if z.sp < 0x4000:
                low = min(low, z.sp)
            count += 1
            self.assertLess(count, 60000)
        return z, low, via

    def settled_expect(self, expect):
        regs, kernel, data = expect
        hw, mir, ident = kernel[:3]
        if ident >> 8 == 0 or ident == self.P.k("kos_gate_image"):
            ident = None
        return regs, (hw, mir, ident) + kernel[3:], data


class TestExecLowStack(ExecCase):
    def test_the_launch_enters_with_sp_at_top_minus_two(self):
        z = self.P.boot()
        self.assertEqual(self.P.pword(z, "_xp_entry_sp"), 0x3FFE)
        self.assertEqual(self.P.pword(z, "_xp_entry_hl"), 0x0080)
        self.assertEqual(z.rd(0x3FFE) | (z.rd(0x3FFF) << 8),
                         self.P.k("t_return_trap"))

    def test_a_raw_entry_return_takes_the_trap(self):
        z = self.P.boot(entry="_xp_raw_return")
        self.P.run_to(z, "t_exited")
        self.assertEqual(self.P.kbytes(z, "t_trap_count", 1)[0], 1)
        self.assertEqual(self.P.kword(z, "t_trap_sp"), 0x4000)

    def story(self, op):
        """A five-page DATA view over pages 2-6 from the low stack."""
        P = self.P

        def prepare(z):
            P.kput(z, "_kos_zone_state", bytes(xpsim.STORY_ZONES),
                   8 * xpsim.PROCESS_PID)
            view = P.arm_data_view(z, 1, 10, xpsim.DATA_PAGES)
            if op == OP_OPEN:
                return P.start_fragment(z, "p_rst", hl=(op << 8) | view)
            P.rst28(z, OP_OPEN, view)
            if op == OP_CLOSE:
                return P.start_fragment(z, "p_rst", hl=(op << 8) | view)
            new = P.arm_data_view(z, 1, 10, xpsim.DATA_PAGES[::-1], index=14)
            return P.start_fragment(z, "p_rst", hl=(op << 8) | new, de=view)
        return prepare

    def test_the_story_layout_under_nmi_and_irq(self):
        for op in (OP_OPEN, OP_CLOSE, OP_REPLACE):
            prepare = self.story(op)
            trace, expect = self.P.reference(prepare, segments=False)
            if op == OP_OPEN:
                self.assertEqual(trace[-1][0][10:15], xpsim.DATA_PAGES)
            if op == OP_REPLACE:
                self.assertEqual(trace[-1][0][10:15], xpsim.DATA_PAGES[::-1])
            steps = len(trace) - 1
            for k in range(steps):
                with self.subTest(op=op, step=k):
                    z, done, at_nmi, entry, reached, after, tick = \
                        self.P.nmi_at(prepare, k, steps, segments=False)
                    self.assertEqual(entry[0], 0x66)
                    self.assertTrue(done and reached and tick)
                    self.assertEqual(self.P.final(z), expect)
                    z, low = self.P.irq_at(prepare, k, segments=False)
                    self.assertEqual(self.P.final(z), expect)
                    self.assertGreaterEqual(low, 0x2000)   # page 1 only


class TestExecCosts(ExecCase):
    """The owner's R1 budget on the named operations: total and masked
    T."""

    def test_the_r1_limits_hold(self):
        measured = proof.rows(self.P)
        for row, result in sorted(proof.r1(measured).items()):
            with self.subTest(row=row):
                self.assertTrue(result["ok"], result)

    def test_a_cached_call_costs_no_more_than_its_first(self):
        """The cache is filled at startup: the first and a repeated call
        of a segment cost the same."""
        z = self.P.boot()
        costs = []
        for _ in range(2):
            done = self.P.start_fragment(z, "p_vnop")
            t0 = z.tstates
            while not done(z):
                z.step()
            costs.append(z.tstates - t0)
        self.assertEqual(costs[0], costs[1])


if __name__ == "__main__":
    unittest.main()
