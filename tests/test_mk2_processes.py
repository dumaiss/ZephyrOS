#!/usr/bin/env python3
"""Processes and extended-memory objects on Zephyr-80 Mk2 pages.

The image (tests/target/mk2proc/, `make mk2proc`) is the nucleus's page
allocator, page copy, view and activation operations, launch gate,
process lifecycle, page loader, extended-memory family and event syscalls
built for Mk2 (architecture 2.7.6), with the syscall gate, the IRQ
executive and the event core, around a bootstrap, a C syscall dispatcher
(EXIT, EXEC, EVENT_RETURN, XMEM_*) and one program.  The kernel launcher
runs the program at depth 1; the tests drive every process through the
program's fragments - a syscall, the view vector, a copy through plain
pointers - and read the machine back: registers, SP,
both DAT banks, the mirrors, the cached-image identity, the page owners.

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

sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "tests", "subsys"))

import exepack  # noqa: E402
import gen_exe_fixtures as fixtures  # noqa: E402
import z80sim  # noqa: E402
from z80sim import StopSet, Z80  # noqa: E402

BUILD = os.path.join(ROOT, "build-mk2proc")
IMAGE = os.path.join(BUILD, "mk2proc.bin")
MAP = os.path.join(BUILD, "mk2proc.map")
LIMIT = 6000000

PAGE = 0x2000
KERNEL_PAGES = {1: 0x41, 2: 0x42, 3: 0x43, 7: 0x7F}
NUCLEUS = (0x40, 0x41, 0x42, 0x43, 0x44, 0x7F)
SYSTEM_PAGE0 = 0x40
COMMON_PAGE = 0x7F
OWNER_FREE, OWNER_NUCLEUS = 0x00, 0x80
DAT_STATE = 0xEF10                    # memory.inc KOS_DAT_STATE_BASE
DAT_CACHED = 0xEF21
CTL_SYSTEM, CTL_WORKING = 0x02, 0x03
ARGS = 0x0400                         # argument blocks, process page 0
NMI_STUB = bytes([0xC3, 0x08, 0xEF])  # JP KOS_RT_VECTOR
PROGRAM_BSS = 0x100

EXIT, EXEC = 0x00, 0x05
ALLOC, FREE, READ, WRITE, INFO = 0x20, 0x21, 0x22, 0x23, 0x24
SEG_INFO = 0x26
XMEM_MAP, SEG_MAP = 0x25, 0x27        # Mk1 only: KOS_ENOSYS here
MAPPABLE = 0x0001                     # Mk1 only: an unknown flag here
EINVAL, EBUSY, ENOSPC, ENOSYS, EFAULT = 0x02, 0x04, 0x06, 0x01, 0x0C
PREPARE, RELEASE = 0x2E, 0x2F
EVENT_RETURN = 0x0E
CTC3_VECTOR = 0x06                    # IM 2 vector byte of CTC channel 3
OPEN, CLOSE, REPLACE = 0x01, 0x02, 0x05  # RST 28h: H = the view operation
ENOTSUP, EIO = 0x07, 0x0A
UNITS = 0x0002
# The program's zones (formats/include/exe.h): zone 1 pages 1-2 (working
# entries 9-10), zone 2 page 3 (entry 11); clear of page 0 (the program
# and its blocks) and the stack (page 6).
ZONE1 = 0x40 | (2 << 3) | 1
ZONE2 = 0x40 | (1 << 3) | 3
VIEW_SIZE, VIEW_MAX = 13, 16
UNKNOWN_FLAG = 0x0004
HIGH = bytes(2)                       # offset_high, reserved: the 10-byte block

REGS = ("b", "c", "d", "e", "ix", "iy", "alt_a", "alt_f", "alt_b",
        "alt_c", "alt_d", "alt_e", "alt_h", "alt_l")
ABI_REGS = ("b", "c", "d", "e", "ix", "iy", "sp")   # docs/abi.md 1
COPY_WINDOWS = (5, 6)                 # memory.inc KOS_DAT_COPY_*_ENTRY


def kphys(addr):
    """A nucleus address (kernel data, common) as a physical address."""
    return KERNEL_PAGES[addr >> 13] * PAGE | (addr & 0x1FFF)


def hardware(z):
    m = z.mapper
    return tuple(m.entries) + ((m.map_enable << 1) | m.dat_bank,)


def mirror(z):
    base = kphys(DAT_STATE)
    return tuple(z.phys[base:base + 17])


def cached(z):
    base = kphys(DAT_CACHED)
    return z.phys[base] | (z.phys[base + 1] << 8)


def le16(value):
    return bytes([value & 0xFF, value >> 8])


def pattern(seed, length):
    return bytes((seed + i * 7 + (i >> 8)) & 0xFF for i in range(length))


@require(os.path.isfile(IMAGE), "make mk2proc builds the image")
class Mk2ProcCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(IMAGE, "rb") as handle:
            cls.rom = handle.read()
        cls.syms = z80sim.read_symbols(MAP)

    def sym(self, name):
        return self.syms[name]

    # ---- the machine ---------------------------------------------------
    def boot(self):
        z = Z80(self.rom, b"", board="mk2")
        self.run_to(z, ("p_idle",))
        self.assertEqual(self.running(z), 0)
        return z

    def run_to(self, z, names, limit=LIMIT):
        stops = [self.sym(name) for name in names]
        reason, _ = z.run(limit, stops=StopSet(stops), check_first=False)
        self.assertEqual(reason, "stop", "none of %s reached" % (names,))
        return z.pc

    def kbytes(self, z, name, length, offset=0):
        base = kphys(self.sym(name) + offset)
        return bytes(z.phys[base:base + length])

    def kword(self, z, name, offset=0):
        data = self.kbytes(z, name, 2, offset)
        return data[0] | (data[1] << 8)

    def running(self, z):
        return self.kbytes(z, "_process_running_pid", 1)[0]

    def image(self, z, pid):
        return self.kbytes(z, "_kos_dat_images", 8, 8 * pid)

    def image_addr(self, pid):
        return self.sym("_kos_dat_images") + 8 * pid

    def owners(self, z):
        return self.kbytes(z, "_kos_page_owner", 64)

    def free_pages(self, z):
        return self.owners(z).count(OWNER_FREE)

    def owned(self, z, pid):
        return [0x40 + i for i, o in enumerate(self.owners(z))
                if o == pid + 1]

    # ---- the running program's view (its working bank) ----------------
    def view(self, z, addr):
        return z.mapper.entries[8 + (addr >> 13)] * PAGE | (addr & 0x1FFF)

    def put(self, z, addr, data):
        for i, byte in enumerate(data):
            z.phys[self.view(z, addr + i)] = byte

    def get(self, z, addr, length):
        return bytes(z.phys[self.view(z, addr + i)] for i in range(length))

    def set_regs(self, z, seed):
        for i, name in enumerate(REGS):
            width = 0xFFFF if name in ("ix", "iy") else 0xFF
            setattr(z, name, (seed * 37 + i * 91 + 0x5A) & width)

    def call(self, z, number, block=b"", seed=1, stops=("p_return",)):
        """One syscall from p_call with `block` at ARGS.  Returns the
        registers the gate preserves, as they were before the call."""
        self.put(z, ARGS, block)
        self.set_regs(z, seed)
        z.a = number
        z.h, z.l = ARGS >> 8, ARGS & 0xFF
        z.pc = self.sym("p_call")
        z.iff1 = z.iff2 = True
        before = {name: getattr(z, name) for name in REGS + ("sp",)}
        self.run_to(z, stops)
        return before

    def ok(self, z, number, block=b"", seed=1):
        self.call(z, number, block, seed)
        self.assertEqual(z.f & 1, 0, "syscall %02Xh failed: %02Xh"
                         % (number, z.a))
        return z.h << 8 | z.l

    def fails(self, z, number, block, error):
        state = (hardware(z), self.owners(z))
        self.call(z, number, block)
        self.assertEqual((z.f & 1, z.a, z.h << 8 | z.l), (1, error, 0))
        self.assertEqual((hardware(z), self.owners(z)), state)

    def exec_child(self, z, tail=b"", seed=2):
        """EXEC from the running program; returns at the child's idle."""
        parent = self.running(z)
        tail_at = 0x0500
        self.put(z, tail_at, tail)
        block = le16(0x0600) + le16(1) + le16(tail_at) + le16(len(tail))
        before = self.call(z, EXEC, block, seed, stops=("p_idle",))
        self.assertNotEqual(self.running(z), parent)
        # The child's run leaves the parent what the ABI preserves.
        return {name: before[name] for name in ABI_REGS}

    def exit(self, z, status):
        self.put(z, ARGS, le16(status))
        z.a = EXIT
        z.h, z.l = ARGS >> 8, ARGS & 0xFF
        z.pc = self.sym("p_call")
        self.run_to(z, ("p_return",))

    def alloc(self, z, size, flags=0):
        return self.ok(z, ALLOC, le16(size) + le16(flags))

    def write(self, z, handle, offset, buffer, data):
        self.put(z, buffer, data)
        moved = self.ok(z, WRITE, le16(handle) + le16(offset) +
                        le16(buffer) + le16(len(data)) + HIGH)
        self.assertEqual(moved, len(data))

    def read(self, z, handle, offset, buffer, length):
        moved = self.ok(z, READ, le16(handle) + le16(offset) +
                        le16(buffer) + le16(length) + HIGH)
        self.assertEqual(moved, length)
        return self.get(z, buffer, length)

    def copy(self, z, src, dst, length):
        """LDIR in the program's own mapping (plain pointers)."""
        z.h, z.l = src >> 8, src & 0xFF
        z.d, z.e = dst >> 8, dst & 0xFF
        z.b, z.c = length >> 8, length & 0xFF
        z.pc = self.sym("p_copy")
        self.run_to(z, ("p_copy_done",))

    def assert_preserved(self, z, before):
        for name, value in before.items():
            self.assertEqual(getattr(z, name), value, name)

    def assert_program_context(self, z, pid):
        image = self.image(z, pid)
        self.assertEqual(self.running(z), pid)
        self.assertEqual(hardware(z)[8:16], tuple(image))
        self.assertEqual(hardware(z)[16], CTL_WORKING)
        self.assertEqual(hardware(z)[0], SYSTEM_PAGE0)
        self.assertEqual(mirror(z), hardware(z))
        self.assertEqual(self.kbytes(z, "kos_gate_open", 1)[0], 0)

    def state(self, z):
        """The mapping a program sees and the nucleus restores: both
        banks but the copy windows (the nucleus's own, undefined between
        calls), the control register, the mirrors and the cached image."""
        def program(regs):
            return tuple(v for r, v in enumerate(regs)
                         if r not in COPY_WINDOWS)
        return (program(hardware(z)), program(mirror(z)), cached(z))


class TestPages(Mk2ProcCase):
    def test_the_program_runs_on_its_own_pages(self):
        z = self.boot()
        owners = self.owners(z)
        for page in NUCLEUS:
            self.assertEqual(owners[page - 0x40], OWNER_NUCLEUS)
        image = self.image(z, 0)
        self.assertEqual(sorted(image[:7]), self.owned(z, 0))
        self.assertEqual(image[7], COMMON_PAGE)
        self.assertEqual(self.free_pages(z), 64 - len(NUCLEUS) - 7)
        self.assert_program_context(z, 0)
        self.assertEqual(cached(z), self.image_addr(0))
        self.assertEqual(self.kword(z, "_kos_dat_running"),
                         self.image_addr(0))
        # Page zero: the three entry stubs, the startup block, zeroes.
        entry = self.sym("kos_syscall_entry")
        views = self.sym("kos_view_entry")
        page0 = bytes(z.phys[image[0] * PAGE:image[0] * PAGE + 0x100])
        self.assertEqual(page0[0x28:0x2B],
                         bytes([0xC3, views & 0xFF, views >> 8]))
        self.assertEqual(page0[0x30:0x33],
                         bytes([0xC3, entry & 0xFF, entry >> 8]))
        self.assertEqual(page0[0x66:0x69], NMI_STUB)
        self.assertEqual(page0[0x80:0x83], bytes([1, 0, 0]))
        rest = (page0[:0x28] + page0[0x2B:0x30] + page0[0x33:0x66] +
                page0[0x69:0x80])
        self.assertEqual(rest, bytes(len(rest)))
        # The image from ROM, then its BSS.
        size = self.sym("p_end") - self.sym("p_entry")
        self.assertEqual(self.get(z, 0x0100, size),
                         self.rom[0x0100:0x0100 + size])
        self.assertEqual(self.get(z, 0x0100 + size, PROGRAM_BSS),
                         bytes(PROGRAM_BSS))


class TestExec(Mk2ProcCase):
    def test_exec_and_exit_return_the_parents_exact_state(self):
        z = self.boot()
        owners = self.owners(z)
        state = self.state(z)
        before = self.exec_child(z, b"hello, child")
        child = self.running(z)
        self.assertEqual(child, 1)
        self.assert_program_context(z, child)
        self.assertEqual(self.kword(z, "_kos_dat_running"),
                         self.image_addr(child))
        self.assertEqual(self.get(z, 0x80, 15),
                         bytes([1, 12]) + b"hello, child\x00")
        self.assertTrue(set(self.image(z, child)[:7]).isdisjoint(
            self.image(z, 0)))
        self.assertEqual(self.free_pages(z), owners.count(OWNER_FREE) - 7)
        self.exit(z, 0x1234)
        self.assert_preserved(z, before)
        self.assertEqual((z.h << 8 | z.l, z.f & 1), (0x1234, 0))
        self.assertTrue(z.iff1)
        self.assertEqual(self.state(z), state)
        self.assertEqual(self.owners(z), owners)
        self.assert_program_context(z, 0)

    def test_a_child_without_zones_gets_an_empty_zone_row(self):
        """Every exec writes the child's zone row (the program loader's
        EXE zone bytes, none here), whatever the slot held before."""
        z = self.boot()
        row = kphys(self.sym("_kos_zone_state"))
        z.phys[row:row + 56] = bytes([0xFF]) * 56
        self.exec_child(z)
        child = self.running(z)
        self.assertEqual(bytes(z.phys[row + 8 * child:row + 8 * child + 8]),
                         bytes(8))
        # The parent's row is not the child's to touch.
        self.assertEqual(bytes(z.phys[row:row + 8]), bytes([0xFF]) * 8)

    def test_a_child_that_returns_from_its_entry_exits_with_efault(self):
        z = self.boot()
        owners = self.owners(z)
        state = self.state(z)
        before = self.exec_child(z)
        self.assertEqual(z.sp, 0xDFFE)                 # the trap on top
        z.pc = self.sym("p_ret")
        self.run_to(z, ("p_return",))
        self.assert_preserved(z, before)
        self.assertEqual((z.h << 8 | z.l, z.f & 1), (EFAULT, 0))
        self.assertEqual(self.state(z), state)
        self.assertEqual(self.owners(z), owners)
        self.assert_program_context(z, 0)

    def test_page_counts_return_after_100_cycles(self):
        z = self.boot()
        owners = self.owners(z)
        handles = set()
        for i in range(100):
            self.exec_child(z, seed=i)
            a = self.alloc(z, 0x4800)                  # three pages
            b = self.alloc(z, 0x2000)
            self.write(z, b, 0x10, 0x1000, pattern(i, 64))
            self.ok(z, FREE, le16(a))
            self.exit(z, i)                            # b left to exit
            self.assertEqual(z.h << 8 | z.l, i)
            self.assertEqual(self.owners(z), owners)
            h = self.alloc(z, 0x2001)                  # two pages
            handles.add(h)
            self.ok(z, FREE, le16(h))
            self.assertEqual(self.owners(z), owners)
        self.assertGreater(len(handles), 1)            # generations move
        self.assert_program_context(z, 0)

    def test_nested_children_keep_every_open_crossing(self):
        """Three levels of EXEC: every parent's suspended crossing (its
        gate DAT block, kept per depth) comes back with its exact bank,
        its objects and its registers; the fourth level is refused.  The
        zones' part is TestViewBoundaries'."""
        z = self.boot()
        b = self.alloc(z, 0x4000)
        self.write(z, b, 0, 0x2000, pattern(1, 0x400))
        parent_bank = hardware(z)[8:16]
        before = self.exec_child(z, b"child", seed=3)
        child = self.running(z)
        c = self.alloc(z, 0x2000)
        self.write(z, c, 0x100, 0x3000, pattern(2, 0x80))
        child_bank = hardware(z)[8:16]
        child_before = self.exec_child(z, b"grandchild", seed=4)
        grandchild = self.running(z)
        d = self.alloc(z, 0x6000)
        self.write(z, d, 0x1FF0, 0x1F00, pattern(3, 0x40))
        self.assertEqual(self.read(z, d, 0x1FF0, 0x4000, 0x40),
                         pattern(3, 0x40))
        # Depth 4 is the last one: its EXEC is refused, nothing allocated.
        self.exec_child(z, seed=5)
        self.assertEqual(self.running(z), 3)
        owners = self.owners(z)
        self.fails(z, EXEC, le16(0x0600) + le16(1) + le16(0) + le16(0),
                   EBUSY)
        self.assertEqual(self.owners(z), owners)
        self.exit(z, 0x4444)
        self.assertEqual(self.running(z), grandchild)
        self.exit(z, 0x3333)
        self.assertEqual(self.running(z), child)
        self.assert_preserved(z, child_before)
        self.assertEqual(z.h << 8 | z.l, 0x3333)
        self.assertEqual(hardware(z)[8:16], child_bank)
        self.assertEqual(mirror(z), hardware(z))
        self.assertEqual(self.read(z, c, 0x100, 0x3000, 0x80),
                         pattern(2, 0x80))
        self.exit(z, 0x2222)
        self.assertEqual(self.running(z), 0)
        self.assert_preserved(z, before)
        self.assertEqual(z.h << 8 | z.l, 0x2222)
        self.assertEqual(hardware(z)[8:16], parent_bank)
        self.assertEqual(hardware(z)[16], CTL_WORKING)
        self.assertEqual(hardware(z)[0], SYSTEM_PAGE0)
        self.assertEqual(mirror(z), hardware(z))
        self.assertEqual(self.read(z, b, 0, 0x2000, 0x400), pattern(1, 0x400))
        # Every page of the three children is free again: the parent
        # owns its seven and b's two.
        self.assertEqual(len(self.owned(z, 0)), 9)
        self.assertTrue(set(self.image(z, 0)[:7]) <= set(self.owned(z, 0)))
        self.assertEqual(cached(z), self.image_addr(0))

    def test_exec_without_pages_is_refused_whole(self):
        z = self.boot()
        while self.free_pages(z) >= 7:
            self.alloc(z, 0xE000)
        owners = self.owners(z)
        states = self.kbytes(z, "_process_table", 7 * PROCESS_SIZE)[
            0::PROCESS_SIZE]
        self.fails(z, EXEC, le16(0x0600) + le16(1) + le16(0) + le16(0),
                   ENOSPC)
        self.assertEqual(self.owners(z), owners)
        self.assertEqual(self.kbytes(z, "_process_table", 7 * PROCESS_SIZE)[
            0::PROCESS_SIZE], states)
        # All or none: a larger object than what is free takes nothing.
        free = self.free_pages(z)
        self.fails(z, ALLOC, le16((free + 1) * PAGE) + le16(0), ENOSPC)
        self.assertEqual(self.free_pages(z), free)


class TestObjects(Mk2ProcCase):
    def test_data_survives_and_is_correct_through_read_and_write(self):
        z = self.boot()
        a = self.alloc(z, 20000)                       # three pages
        record = 0x0700
        self.ok(z, INFO, le16(a) + le16(record))
        self.assertEqual(self.get(z, record, 8),
                         le16(20000) + le16(0x6000) + bytes([0, 0, 1, 0]))
        # Across a caller page boundary (3000h) and an object page
        # boundary (offset 2000h).
        data = pattern(5, 0x400)
        self.write(z, a, 0x1F00, 0x2F00, data)
        self.write(z, a, 0x5C00, 0x6000, pattern(6, 0x400))   # last page
        b = self.alloc(z, 0x3000)
        self.write(z, b, 0, 0x1000, pattern(7, 0x3000))
        self.assertEqual(self.read(z, a, 0x1F00, 0x5000, 0x400), data)
        self.assertEqual(self.read(z, a, 0x5C00, 0x7000, 0x400),
                         pattern(6, 0x400))
        self.assertEqual(self.read(z, b, 0, 0x1000, 0x3000),
                         pattern(7, 0x3000))
        self.assert_program_context(z, 0)
        self.assertEqual(cached(z), self.image_addr(0))

    def test_invalid_handles_and_ranges_are_refused(self):
        z = self.boot()
        a = self.alloc(z, 0x2000)
        for handle in (0, 0x1FF, 0x200, a ^ 0x0F):
            with self.subTest(handle=handle):
                self.fails(z, FREE, le16(handle), EINVAL)
                self.fails(z, READ, le16(handle) + le16(0) + le16(0x1000)
                           + le16(1) + HIGH, EINVAL)
        io = le16(a)
        for offset, buffer, length in ((0, 0x1000, 0x2001),
                                       (0x2000, 0x1000, 1),
                                       (0x2001, 0x1000, 0),
                                       (0x1FFF, 0x1000, 2),
                                       (0, 0xDF00, 0x101),
                                       (0, 0x0080, 1),
                                       (0, 0xFFF0, 0x20)):
            with self.subTest(offset=offset, buffer=buffer, length=length):
                self.fails(z, READ, io + le16(offset) + le16(buffer) +
                           le16(length) + HIGH, EINVAL)
                self.fails(z, WRITE, io + le16(offset) + le16(buffer) +
                           le16(length) + HIGH, EINVAL)
        self.fails(z, INFO, le16(a) + le16(0xDFFC), EINVAL)
        for size, flags, error in ((0, 0, EINVAL), (0x100, UNKNOWN_FLAG, EINVAL),
                                   (0x2000, MAPPABLE, EINVAL),
                                   (0xE001, 0, ENOSPC)):
            with self.subTest(size=size, flags=flags):
                self.fails(z, ALLOC, le16(size) + le16(flags), error)
        self.fails(z, SEG_INFO, bytes(4), EINVAL)        # no segment 0
        # The single-window calls do not exist on this board.
        for number in (XMEM_MAP, SEG_MAP):
            with self.subTest(number=number):
                self.fails(z, number, le16(a) + le16(0), ENOSYS)
        # A foreign handle: the parent's object is not the child's.
        self.exec_child(z)
        self.fails(z, FREE, le16(a), EINVAL)
        self.fails(z, READ, le16(a) + le16(0) + le16(0x1000) + le16(1) + HIGH,
                   EINVAL)
        self.exit(z, 0)
        self.ok(z, FREE, le16(a))


class ViewCase(Mk2ProcCase):
    """Zones and views from the program's side."""

    def plan(self, z, pid, zones=(ZONE1, ZONE2, 0, 0)):
        """Give `pid` a zone plan (the loader's row, written here)."""
        row = kphys(self.sym("_kos_zone_state") + 8 * pid)
        z.phys[row:row + 4] = bytes(zones)

    def zoned(self):
        z = self.boot()
        self.plan(z, 0)
        return z

    def prepare_block(self, handle, offset, zone, length):
        return (le16(handle) + le16(offset & 0xFFFF) +
                bytes([offset >> 16, zone]) + le16(length) + bytes(4))

    def prepare(self, z, handle, offset, zone, length):
        """(view id, address, span)."""
        view = self.ok(z, PREPARE,
                       self.prepare_block(handle, offset, zone, length))
        out = self.get(z, ARGS + 8, 4)
        self.assertTrue(0 < view < 0x80)
        return view, out[0] | out[1] << 8, out[2] | out[3] << 8

    def pool(self, z):
        return self.kbytes(z, "_kos_views", VIEW_SIZE * VIEW_MAX)

    def record(self, z, view):
        return self.kbytes(z, "_kos_views", VIEW_SIZE, VIEW_SIZE * (view >> 3))

    def vector(self, z, op, view):
        """RST 28h with H = op, L = view: (carry, A, HL)."""
        z.h, z.l = op, view
        z.pc = self.sym("p_rst")
        z.iff1 = z.iff2 = True
        self.run_to(z, ("p_rst_done",))
        self.assertTrue(z.iff1)
        return z.f & 1, z.a, z.h << 8 | z.l

    def shows(self, z, op, view, entries):
        """The operation succeeds and changes only `entries`."""
        before = hardware(z)
        self.assertEqual(self.vector(z, op, view)[::2], (0, 0))
        changed = {r for r in range(17) if hardware(z)[r] != before[r]}
        self.assertTrue(changed <= set(entries), changed)
        self.assertEqual(mirror(z), hardware(z))

    def refused(self, z, op, view, error):
        state = (hardware(z), mirror(z), cached(z), self.pool(z))
        self.assertEqual(self.vector(z, op, view), (1, error, 0))
        self.assertEqual((hardware(z), mirror(z), cached(z), self.pool(z)),
                         state)

    def write_at(self, z, handle, offset, buffer, data):
        self.put(z, buffer, data)
        self.ok(z, WRITE, le16(handle) + le16(offset & 0xFFFF) +
                le16(buffer) + le16(len(data)) + bytes([offset >> 16, 0]))

    def tops(self, z, pid):
        return self.kbytes(z, "_kos_zone_state", 4, 8 * pid + 4)

    def live(self, z, pid):
        """The live records of `pid`: {index: generation and flags}."""
        pool = self.pool(z)
        return {i: pool[i * VIEW_SIZE] for i in range(VIEW_MAX)
                if pool[i * VIEW_SIZE] & 7 and
                pool[i * VIEW_SIZE + 1] == pid}

    def bank(self, z):
        """The working bank as the program sees it, and its mirrors."""
        return hardware(z)[8:17], mirror(z)[8:17]

    def take_irq(self, z):
        """CTC3's interrupt while the program idles (an RT tick taken
        first runs its whole handler, nine instructions)."""
        z.pc = self.sym("p_idle")
        z.iff1 = z.iff2 = True
        z.assert_int(CTC3_VECTOR)
        for _ in range(16):
            z.step()
            if not z.int_pending:
                return
        self.fail("the interrupt was not accepted")

    def arm_event(self, z, pid):
        """One pending event for `pid` (a subscription row as NOTIFY
        leaves it) delivered to p_event."""
        row = kphys(self.sym("_kos_event_table"))
        t = self.sym("p_event")
        z.phys[row:row + 12] = bytes([pid, self.image(z, pid)[0], 1, 0, 0, 0,
                                      t & 0xFF, t >> 8, 0, 0, 0, 0])
        z.phys[kphys(self.sym("_kos_event_maybe"))] = 1

    def event_return(self, z, stops):
        z.a = EVENT_RETURN
        z.pc = self.sym("p_call")
        z.iff1 = z.iff2 = True
        return self.run_to(z, stops)


class TestMappingRules(ViewCase):
    """The NMI rule (architecture 2.7.6) on the page paths - exec, exit,
    the copy windows, a zone's view: the mirrors are written before each
    mapper OUT, and RT ticks across them change nothing."""

    def trace(self, z, start, done):
        start(z)
        trace = [(hardware(z), mirror(z))]
        while not done(z):
            z.step()
            trace.append((hardware(z), mirror(z)))
            self.assertLess(len(trace), 400000)
        return trace

    def assert_ordering(self, name, trace):
        changes = [i for i in range(1, len(trace))
                   if trace[i][0] != trace[i - 1][0]]
        self.assertTrue(changes, "%s changes no mapping" % name)
        nxt = iter(changes + [None])
        upcoming = next(nxt)
        for b, (hw, mir) in enumerate(trace):
            while upcoming is not None and upcoming <= b:
                upcoming = next(nxt)
            diff = [r for r in range(17) if hw[r] != mir[r]]
            if upcoming is None:
                self.assertEqual(diff, [], "%s: boundary %d" % (name, b))
                continue
            new = trace[upcoming][0]
            for r in diff:
                self.assertEqual(mir[r], new[r],
                                 "%s: boundary %d register %d"
                                 % (name, b, r))

    def start_call(self, number, block, stop):
        def start(z):
            self.put(z, ARGS, block)
            z.a = number
            z.h, z.l = ARGS >> 8, ARGS & 0xFF
            z.pc = self.sym("p_call")
            z.iff1 = z.iff2 = True
        target = self.sym(stop)
        return start, lambda z: z.pc == target

    def test_every_page_path_orders_mirror_before_out(self):
        z = self.zoned()
        b = self.alloc(z, 0x4000)
        view = self.prepare(z, b, 0, 1, 0x4000)[0]
        exec_block = le16(0x0600) + le16(1) + le16(0) + le16(0)
        rst_done = self.sym("p_rst_done")

        def view_start(op):
            def start(z):
                z.h, z.l = op, view
                z.pc = self.sym("p_rst")
            return start

        sequences = (
            ("view open", view_start(OPEN), lambda z: z.pc == rst_done),
            ("read through both copy windows and the view", ) +
            self.start_call(READ, le16(b) + le16(0x1F00) + le16(0x2F00) +
                            le16(0x200) + HIGH, "p_return"),
            ("exec", ) + self.start_call(EXEC, exec_block, "p_idle"),
            ("exit", ) + self.start_call(EXIT, le16(7), "p_return"),
            ("view close", view_start(CLOSE), lambda z: z.pc == rst_done),
        )
        for name, start, done in sequences:
            with self.subTest(sequence=name):
                self.assert_ordering(name, self.trace(z, start, done))
        self.assert_program_context(z, 0)

    def test_an_unchanged_image_is_not_reloaded(self):
        z = self.boot()
        start, done = self.start_call(FREE, le16(0), "p_return")
        trace = self.trace(z, start, done)
        self.assertEqual({hw[8:16] for hw, _ in trace},
                         {tuple(self.image(z, 0))})
        self.assertEqual(cached(z), self.image_addr(0))

    def test_rt_ticks_change_nothing(self):
        z = self.boot()
        z.rt_hz = 20000
        owners = self.owners(z)
        state = self.state(z)
        for i in range(6):
            before = self.exec_child(z, b"tick", seed=i)
            self.plan(z, self.running(z))
            m = self.alloc(z, 0x4000)
            self.write(z, m, 0x1F80, 0x1F00, pattern(i, 0x100))
            view = self.prepare(z, m, 0, 1, 0x4000)[0]
            self.shows(z, OPEN, view, (9, 10))
            self.assertEqual(self.get(z, 0x3F80, 0x100), pattern(i, 0x100))
            self.shows(z, CLOSE, view, (9, 10))
            self.exit(z, i)
            self.assert_preserved(z, before)
            self.assertEqual(self.state(z), state)
            self.assertEqual(self.owners(z), owners)
        self.assertGreater(z.nmi_count, 20)
        self.assertEqual(self.kword(z, "t_rt_count"), z.nmi_count)

    def test_a_large_copy_is_exact_under_dense_rt_ticks(self):
        z = self.boot()
        z.rt_hz = 40000
        before = z.nmi_count
        a = self.alloc(z, 0x4000)
        data = pattern(9, 0x2000)
        self.write(z, a, 0x1000, 0x2000, data)
        self.assertEqual(self.read(z, a, 0x1000, 0x4000, 0x2000), data)
        self.assertGreater(z.nmi_count - before, 50)
        self.assertEqual(mirror(z), hardware(z))
        self.assertEqual(self.kword(z, "t_rt_count"), z.nmi_count)


class TestViews(ViewCase):
    """VIEW_PREPARE / VIEW_RELEASE and the vector's OPEN / CLOSE: the
    syscalls check once, the vector writes exactly the zone's entries."""

    def test_open_and_close_write_exactly_the_zone_entries(self):
        z = self.zoned()
        a = self.alloc(z, 0x8000)                       # four pages
        for page in range(4):
            self.write(z, a, page * PAGE + 0x100, 0x1000,
                       pattern(page, 0x100))
        own = hardware(z)
        view, address, span = self.prepare(z, a, 0x2100, 1, 0x5000)
        self.assertEqual((address, span), (0x2100, 0x3F00))
        self.assertEqual(hardware(z)[8:], own[8:])              # nothing mapped
        self.shows(z, OPEN, view, (9, 10))
        self.assertEqual(hardware(z)[9:11], tuple(self.record(z, view)[7:9]))
        self.assertEqual(self.get(z, 0x2100, 0x100), pattern(1, 0x100))
        self.assertEqual(self.get(z, 0x4100, 0x100), pattern(2, 0x100))
        self.assertEqual(cached(z) >> 8, 0)
        self.shows(z, CLOSE, view, (9, 10))
        self.assertEqual(hardware(z)[8:], own[8:])
        self.assertEqual(cached(z), self.image_addr(0))

    def test_views_stack_per_zone_and_two_zones_show_together(self):
        z = self.zoned()
        own = hardware(z)
        a = self.alloc(z, 0x8000)
        b = self.alloc(z, 0x4000)
        for page in range(4):
            self.write(z, a, page * PAGE, 0x1000, pattern(page, 0x40))
        self.write(z, b, PAGE, 0x1000, pattern(9, 0x40))
        v1 = self.prepare(z, a, 0, 1, 0x4000)[0]
        v2, _, span = self.prepare(z, b, PAGE, 1, 0x4000)
        self.assertEqual(span, PAGE)                    # the object ends
        v3 = self.prepare(z, a, 3 * PAGE, 2, 1)[0]
        self.shows(z, OPEN, v1, (9, 10))
        self.shows(z, OPEN, v3, (11,))
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(0, 0x40))
        self.assertEqual(self.get(z, 0x4000, 0x40), pattern(1, 0x40))
        self.assertEqual(self.get(z, 0x6000, 0x40), pattern(3, 0x40))
        self.shows(z, OPEN, v2, (9, 10))
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(9, 0x40))
        self.assertEqual(hardware(z)[10], own[10])      # past b's end
        self.refused(z, CLOSE, v1, EBUSY)               # out of order
        self.refused(z, OPEN, v1, EBUSY)                # already open
        self.shows(z, CLOSE, v3, (11,))                 # its own stack
        self.assertEqual(hardware(z)[11], own[11])
        self.shows(z, CLOSE, v2, (9, 10))
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(0, 0x40))
        self.assertEqual(cached(z) >> 8, 0)
        self.shows(z, CLOSE, v1, (9, 10))
        self.assertEqual(hardware(z)[8:], own[8:])
        self.assertEqual(cached(z), self.image_addr(0))
        self.refused(z, CLOSE, v1, EINVAL)              # not open

    def test_a_prepared_view_opens_and_closes_repeatedly(self):
        z = self.zoned()
        own = hardware(z)
        a = self.alloc(z, 0x2000)
        self.write(z, a, 0x80, 0x1000, pattern(5, 0x80))
        view = self.prepare(z, a, 0x80, 2, 0x80)[0]
        pool = self.pool(z)
        for _ in range(5):
            self.shows(z, OPEN, view, (11,))
            self.assertEqual(self.get(z, 0x6080, 0x80), pattern(5, 0x80))
            self.shows(z, CLOSE, view, (11,))
            self.assertEqual(hardware(z)[8:], own[8:])
        self.assertEqual(self.pool(z), pool)
        self.ok(z, RELEASE, bytes([view, 0]))
        self.refused(z, OPEN, view, EINVAL)

    def test_unaligned_offsets_and_spans(self):
        z = self.zoned()
        own = hardware(z)
        one = self.alloc(z, 0x2000)
        view, address, span = self.prepare(z, one, 0x1F00, 1, 0x400)
        self.assertEqual((address, span), (0x3F00, 0x100))
        self.shows(z, OPEN, view, (9, 10))
        self.assertEqual(hardware(z)[10], own[10])      # default backing
        self.shows(z, CLOSE, view, (9, 10))
        # A 96 KiB object past 64 KiB, at an unaligned offset.
        big = self.alloc(z, 12, UNITS)
        self.write_at(z, big, 0x10123, 0x1000, pattern(7, 0x40))
        self.write_at(z, big, 0x12000, 0x1000, pattern(8, 0x40))
        view, address, span = self.prepare(z, big, 0x10123, 1, 0xFFFF)
        self.assertEqual((address, span), (0x2123, 0x4000 - 0x123))
        self.shows(z, OPEN, view, (9, 10))
        self.assertEqual(self.get(z, 0x2123, 0x40), pattern(7, 0x40))
        self.assertEqual(self.get(z, 0x4000, 0x40), pattern(8, 0x40))
        self.shows(z, CLOSE, view, (9, 10))
        # The object's last byte: one byte of span.
        view, address, span = self.prepare(z, big, 12 * PAGE - 1, 2, 5)
        self.assertEqual((address, span), (0x7FFF, 1))

    def test_prepare_and_release_refuse_before_anything_changes(self):
        z = self.zoned()
        a = self.alloc(z, 0x8000)
        stale = self.alloc(z, 0x2000)
        self.ok(z, FREE, le16(stale))
        pool = self.pool(z)
        for handle, offset, zone, length in (
                (a, 0, 0, 1), (a, 0, 5, 1), (a, 0, 3, 1),   # zones
                (a, 0x8000, 1, 1), (a, 0x40000, 1, 1),        # offsets
                (a, 0, 1, 0), (stale, 0, 1, 1), (0, 0, 1, 1)):
            with self.subTest(handle=handle, offset=offset, zone=zone,
                              length=length):
                self.fails(z, PREPARE,
                           self.prepare_block(handle, offset, zone, length),
                           EINVAL)
                self.assertEqual(self.pool(z), pool)
        views = [self.prepare(z, a, 0, 1, 1)[0] for _ in range(VIEW_MAX)]
        self.assertEqual(len(set(views)), VIEW_MAX)
        pool = self.pool(z)
        self.fails(z, PREPARE, self.prepare_block(a, 0, 1, 1), ENOSPC)
        self.assertEqual(self.pool(z), pool)
        self.shows(z, OPEN, views[0], (9, 10))
        opened = self.pool(z)
        self.fails(z, RELEASE, bytes([views[0], 0]), EBUSY)
        self.fails(z, RELEASE, bytes([views[1], 1]), EINVAL)
        self.assertEqual(self.pool(z), opened)
        self.shows(z, CLOSE, views[0], (9, 10))
        for view in views:
            self.ok(z, RELEASE, bytes([view, 0]))
        self.fails(z, RELEASE, bytes([views[0], 0]), EINVAL)
        # A released record comes back with another generation.
        again = self.prepare(z, a, 0, 1, 1)[0]
        self.assertEqual(again >> 3, views[0] >> 3)
        self.assertNotEqual(again, views[0])
        self.refused(z, OPEN, views[0], EINVAL)
        # A child cannot use, release or prepare against the parent's.
        self.exec_child(z)
        self.refused(z, OPEN, again, EINVAL)
        self.fails(z, RELEASE, bytes([again, 0]), EINVAL)
        self.fails(z, PREPARE, self.prepare_block(a, 0, 1, 1), EINVAL)

class TestViewBoundaries(ViewCase):
    """Views across the paths that save, restore or edit a mapping
    (spec: syscalls, IRQs and events, exec, exit, rollback, free): the
    caller's exact map comes back, a body edits only the entries it
    names, and no record outlives its object or its process.  The RT
    clock ticks densely through every test."""

    def boot(self):
        z = super().boot()
        z.rt_hz = 40000
        return z

    def test_a_syscall_resolves_buffers_through_open_views(self):
        """XMEM_READ and XMEM_WRITE with the caller's buffer in an open
        view, across the zone's edges and on a zone's default backing:
        each byte is the one the program addresses."""
        z = self.zoned()
        a = self.alloc(z, 0x8000)
        b = self.alloc(z, 0x2000)
        c = self.alloc(z, 0x2000)
        src = pattern(11, 0x400)
        self.write(z, b, 0, 0x1000, src)
        own = self.get(z, 0x1000, 0x7000)          # pages 0 (part) to 3
        view = self.prepare(z, a, PAGE, 1, 0x4000)[0]
        self.shows(z, OPEN, view, (9, 10))
        shown = self.get(z, 0x2000, 0x4000)         # a's pages 1 and 2
        # In the zone, straddling page 0 and the zone, straddling the two
        # zones (zone 2 on its default backing), and on that backing.
        reads = ((0x3000, 0, 0x100), (0x1F80, 0x100, 0x100),
                 (0x5F80, 0x200, 0x100), (0x6100, 0x300, 0x100))
        for buffer, offset, length in reads:
            with self.subTest(buffer=buffer):
                self.assertEqual(self.read(z, b, offset, buffer, length),
                                 src[offset:offset + length])
        # The other direction: the bytes the program sees there.
        span = self.get(z, 0x5F00, 0x200)
        self.write(z, c, 0, 0x5F00, span)
        self.assertEqual(self.read(z, c, 0, 0x0800, 0x200), span)
        # A view above it: the caller's map is the top view.
        upper = self.prepare(z, c, 0, 1, 1)[0]
        self.shows(z, OPEN, upper, (9, 10))
        self.assertEqual(self.read(z, b, 0, 0x2000, 0x80), src[:0x80])
        self.shows(z, CLOSE, upper, (9, 10))
        self.assertEqual(self.read(z, c, 0, 0x0800, 0x80), src[:0x80])
        self.shows(z, CLOSE, view, (9, 10))
        self.assertEqual(cached(z), self.image_addr(0))
        # Where each byte went: a's pages, the program's own pages.
        expect = bytearray(shown)
        expect[0x1000:0x1100] = src[:0x100]
        expect[0x0000:0x0080] = src[0x180:0x200]
        expect[0x3F80:0x4000] = src[0x200:0x280]
        self.assertEqual(self.read(z, a, PAGE, 0x0800, 0x400),
                         bytes(expect[:0x400]))
        self.assertEqual(self.read(z, a, PAGE + 0x1000, 0x0800, 0x100),
                         bytes(expect[0x1000:0x1100]))
        self.assertEqual(self.read(z, a, 3 * PAGE - 0x80, 0x0800, 0x80),
                         bytes(expect[0x3F80:0x4000]))
        mine = bytearray(own)
        mine[0x0F80:0x1000] = src[0x100:0x180]      # 1F80h-1FFFh
        mine[0x5000:0x5080] = src[0x280:0x300]      # 6000h-607Fh
        mine[0x5100:0x5200] = src[0x300:0x400]      # 6100h-61FFh
        got = self.get(z, 0x1000, 0x7000)
        mine[0:0x0F80] = got[0:0x0F80]              # page 0: the blocks
        self.assertEqual(got, bytes(mine))

    def test_an_event_inside_views_gets_its_views_back(self):
        """An IRQ and then an event delivered while the interrupted code
        has a view open: the handler opens, stacks and closes its own
        views, cannot close the interrupted one, and leaves two open;
        EVENT_RETURN closes those, a second delivery through the same
        frame sees the interrupted views, and the interrupted code gets
        its exact bank, registers and views back."""
        z = self.boot()
        self.exec_child(z)
        pid = self.running(z)
        self.plan(z, pid)
        a = self.alloc(z, 0x4000)
        b = self.alloc(z, 0x4000)
        c = self.alloc(z, 0x2000)
        for handle, seed in ((a, 1), (b, 2), (c, 3)):
            self.write(z, handle, 0, 0x1000, pattern(seed, 0x40))
        ours = self.prepare(z, a, 0, 1, 1)[0]
        stacked = self.prepare(z, b, 0, 1, 1)[0]
        other = self.prepare(z, c, 0, 2, 1)[0]
        left = self.prepare(z, b, 0, 2, 1)[0]
        self.shows(z, OPEN, ours, (9, 10))
        # An IRQ with nothing to deliver.
        bank, tops = self.bank(z), self.tops(z, pid)
        self.set_regs(z, 7)
        self.take_irq(z)
        self.run_to(z, ("p_idle",))
        self.assertEqual((self.bank(z), self.tops(z, pid)), (bank, tops))
        # The event.
        self.arm_event(z, pid)
        self.set_regs(z, 8)
        regs = {name: getattr(z, name) for name in REGS + ("sp",)}
        self.take_irq(z)
        self.run_to(z, ("p_event",))
        frame = z.sp
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(1, 0x40))
        self.shows(z, OPEN, stacked, (9, 10))
        self.shows(z, OPEN, other, (11,))
        self.refused(z, CLOSE, ours, EINVAL)        # not the handler's
        self.refused(z, OPEN, ours, EBUSY)
        self.shows(z, CLOSE, other, (11,))
        self.shows(z, OPEN, left, (11,))
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(2, 0x40))
        self.assertEqual(self.get(z, 0x6000, 0x40), pattern(2, 0x40))
        flags = self.live(z, pid)
        self.assertEqual({flags[v >> 3] & 0xC0 for v in (stacked, left)},
                         {0xC0})
        self.assertEqual(flags[ours >> 3] & 0xC0, 0x80)
        self.assertEqual(z.sp, frame)
        # A second event is pending: the return delivers it through the
        # same frame, with the handler's views closed.
        self.arm_event(z, pid)
        self.assertEqual(self.event_return(z, ("p_event", "p_idle")),
                         self.sym("p_event"))
        self.assertEqual(z.sp, frame)
        self.assertEqual(self.bank(z), bank)
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(1, 0x40))
        self.shows(z, OPEN, left, (11,))
        self.assertEqual(self.event_return(z, ("p_event", "p_idle")),
                         self.sym("p_idle"))
        self.assert_preserved(z, regs)
        self.assertEqual((self.bank(z), self.tops(z, pid)), (bank, tops))
        flags = self.live(z, pid)
        self.assertEqual(flags[ours >> 3] & 0xC0, 0x80)
        for view in (stacked, other, left):
            self.assertEqual(flags[view >> 3] & 0xC0, 0, view)
        self.assertEqual(self.kbytes(z, "_kos_event_in_handler", 1, pid)[0],
                         0)
        self.assertNotEqual(cached(z), self.image_addr(pid))  # ours shows
        self.shows(z, CLOSE, ours, (9, 10))
        self.assertEqual(cached(z), self.image_addr(pid))
        self.assertGreater(z.nmi_count, 10)
        self.assertEqual(self.kword(z, "t_rt_count"), z.nmi_count)

    def test_nested_exec_keeps_the_parents_views(self):
        """The parent has views open in both zones across EXEC; the
        child opens views of its own and exits with them open: the
        parent's exact bank comes back and the child's records are free.
        A later child on the same pid cannot open or release them."""
        z = self.zoned()
        a = self.alloc(z, 0x4000)
        self.write(z, a, 0, 0x1000, pattern(4, 0x40))
        m = self.alloc(z, 0x2000)
        self.write(z, m, 0, 0x1000, pattern(5, 0x40))
        view = self.prepare(z, a, 0, 1, 1)[0]
        second = self.prepare(z, m, 0, 2, 1)[0]
        self.shows(z, OPEN, view, (9, 10))
        self.shows(z, OPEN, second, (11,))
        bank, tops = self.bank(z), self.tops(z, 0)
        pool = self.pool(z)
        before = self.exec_child(z)
        child = self.running(z)
        self.assertEqual(self.kbytes(z, "_kos_zone_state", 8, 8 * child),
                         bytes(8))
        self.plan(z, child)
        c = self.alloc(z, 0x2000)
        ids = [self.prepare(z, c, 0, zone, 1)[0] for zone in (1, 2, 2)]
        self.shows(z, OPEN, ids[0], (9, 10))
        self.shows(z, OPEN, ids[1], (11,))
        self.refused(z, OPEN, view, EINVAL)         # the parent's
        self.assertEqual(len(self.live(z, child)), 3)
        self.exit(z, 0x5151)
        self.assert_preserved(z, before)
        self.assertEqual(z.h << 8 | z.l, 0x5151)
        self.assertEqual((self.bank(z), self.tops(z, 0)), (bank, tops))
        self.assertEqual(self.live(z, child), {})
        self.assertEqual(self.kbytes(z, "_kos_zone_state", 8, 8 * child),
                         bytes(8))
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(4, 0x40))
        self.assertEqual(self.get(z, 0x6000, 0x40), pattern(5, 0x40))
        self.assertNotEqual(cached(z), self.image_addr(0))
        # The parent's records are as they were; the child's are free.
        pool_now = self.pool(z)
        for i in range(VIEW_MAX):
            record = pool[i * VIEW_SIZE:(i + 1) * VIEW_SIZE]
            if record[1] == 0 and record[0] & 7:
                self.assertEqual(pool_now[i * VIEW_SIZE:(i + 1) * VIEW_SIZE],
                                 record)
        # The next child on that pid: the old ids are dead.
        self.exec_child(z)
        self.assertEqual(self.running(z), child)
        self.plan(z, child)
        for old in ids:
            with self.subTest(view=old):
                self.refused(z, OPEN, old, EINVAL)
                self.fails(z, RELEASE, bytes([old, 0]), EINVAL)
        self.exit(z, 0)
        self.shows(z, CLOSE, second, (11,))
        self.shows(z, CLOSE, view, (9, 10))
        self.assertEqual(cached(z), self.image_addr(0))
        self.assert_program_context(z, 0)

    def test_free_refuses_an_open_view_and_releases_prepared_ones(self):
        z = self.zoned()
        a = self.alloc(z, 0x4000)
        b = self.alloc(z, 0x2000)
        shown = self.prepare(z, a, 0, 1, 1)[0]
        spare = self.prepare(z, a, PAGE, 2, 1)[0]
        keep = self.prepare(z, b, 0, 2, 1)[0]
        self.shows(z, OPEN, shown, (9, 10))
        pool = self.pool(z)
        self.fails(z, FREE, le16(a), EBUSY)
        self.assertEqual(self.pool(z), pool)
        self.shows(z, CLOSE, shown, (9, 10))
        self.ok(z, FREE, le16(a))
        self.assertEqual(set(self.live(z, 0)), {keep >> 3})
        for stale in (shown, spare):
            with self.subTest(view=stale):
                self.refused(z, OPEN, stale, EINVAL)
                self.fails(z, RELEASE, bytes([stale, 0]), EINVAL)
        self.shows(z, OPEN, keep, (11,))
        self.shows(z, CLOSE, keep, (11,))

    def test_rollback_releases_the_slots_views(self):
        """A failed EXEC rolls the child's slot back: views left on that
        pid's records and its zone row are released with it."""
        z = self.boot()
        while self.free_pages(z) >= 7:
            self.alloc(z, 0xE000)
        pid = 1
        record = bytes([0x83, pid, 1, 0, 0, 9, 2, 0x50, 0x51, 0, 0, 0, 0])
        at = kphys(self.sym("_kos_views"))
        z.phys[at:at + VIEW_SIZE] = record
        self.plan(z, pid)
        self.fails(z, EXEC, le16(0x0600) + le16(1) + le16(0) + le16(0),
                   ENOSPC)
        self.assertEqual(self.live(z, pid), {})
        self.assertEqual(self.kbytes(z, "_kos_zone_state", 8, 8 * pid),
                         bytes(8))


class TestViewPrepareRange(ViewCase):
    """SYS_VIEW_PREPARE's 24-bit offset: every high byte of 2 or more is
    past 128 KiB and refused before it becomes a page index, and a high
    byte of 0 or 1 is checked against the object's own length."""

    def test_offsets_are_checked_in_every_high_byte_class(self):
        z = self.zoned()
        for units in (4, 12, 16):
            handle = self.alloc(z, units, UNITS)
            end = units * PAGE
            for offset in (0, end - 1, 0x10000 - 1, 0x10000, 0x17FFF,
                           0x18000, 0x1FFFF, 0x20000, 0x2FFFF, 0x30000,
                           0x40000, 0x5A000, 0x7E000, 0x80000, 0xF0000,
                           0xFF0000, 0xFFFFFF):
                with self.subTest(units=units, offset=hex(offset)):
                    block = self.prepare_block(handle, offset, 1, 1)
                    if offset < end:
                        view, _addr, _span = self.prepare(z, handle,
                                                          offset, 1, 1)
                        record = self.record(z, view)
                        page = offset >> 13
                        self.assertEqual(record[7], self.object_page(
                            z, handle, page))
                        self.ok(z, RELEASE, bytes([view, 0]))
                    else:
                        pool = self.pool(z)
                        self.fails(z, PREPARE, block, EINVAL)
                        self.assertEqual(self.pool(z), pool)

    def object_page(self, z, handle, page):
        """The SRAM page behind `page` of `handle` (read back through a
        one-byte XMEM_READ of a marked page)."""
        marker = bytes([0xA5, page]) + le16(handle)
        self.write_at(z, handle, page * PAGE, 0x0800, marker)
        for phys in range(0x40, 0x80):
            if bytes(z.phys[phys * PAGE:phys * PAGE + 4]) == marker and \
                    self.owners(z)[phys - 0x40] == 1:
                return phys
        self.fail("page %d of %04Xh not found" % (page, handle))

    def test_a_code_zone_takes_no_prepared_view(self):
        z = self.boot()
        self.plan(z, 0, (0x80 | (2 << 3) | 1, ZONE2, 0, 0))
        handle = self.alloc(z, 0x4000)
        pool = self.pool(z)
        self.fails(z, PREPARE, self.prepare_block(handle, 0, 1, 1), EINVAL)
        self.assertEqual(self.pool(z), pool)
        self.prepare(z, handle, 0, 2, 1)


class TestViewReplace(ViewCase):
    """RST 28h REPLACE (H = 5, L = the new view, E = the replaced one):
    one operation swaps a zone's top view for another of the same zone."""

    def replace(self, z, new, old):
        z.e = old
        return self.vector(z, REPLACE, new)

    def test_replace_swaps_the_top_over_the_same_view_below(self):
        z = self.zoned()
        a, b, c = (self.alloc(z, 0x4000) for _ in range(3))
        for handle, seed in ((a, 1), (b, 2), (c, 3)):
            self.write_at(z, handle, 0, 0x0800, pattern(seed, 0x40))
        va, vb, vc = (self.prepare(z, h, 0, 1, 1)[0] for h in (a, b, c))
        own = self.get(z, 0x2000, 0x40)
        self.shows(z, OPEN, va, (9, 10))
        before = hardware(z)
        z.e = va
        self.shows(z, REPLACE, vb, (9, 10))
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(2, 0x40))
        changed = {r for r in range(17) if hardware(z)[r] != before[r]}
        self.assertEqual(changed, {9, 10})
        self.assertEqual(self.record(z, va)[0], va & 7)          # closed
        self.assertEqual(self.record(z, vb)[0], 0x80 | (vb & 7))
        self.assertEqual(self.record(z, vb)[3], 0)               # below
        self.assertEqual(self.kbytes(z, "_kos_zone_state", 1, 4)[0], vb)
        self.assertEqual(cached(z) >> 8, 0)
        # Over a view below: the below link is the replaced view's.
        self.shows(z, OPEN, va, (9, 10))
        z.e = va
        self.shows(z, REPLACE, vc, (9, 10))
        self.assertEqual(self.record(z, vc)[3], vb)
        self.shows(z, CLOSE, vc, (9, 10))
        self.assertEqual(self.get(z, 0x2000, 0x40), pattern(2, 0x40))
        self.shows(z, CLOSE, vb, (9, 10))
        self.assertEqual(self.get(z, 0x2000, 0x40), own)
        self.assertEqual(cached(z), self.image_addr(0))

    def test_replace_refuses_before_anything_changes(self):
        z = self.zoned()
        a, b, c = (self.alloc(z, 0x2000) for _ in range(3))
        va, vb, vc = (self.prepare(z, h, 0, 1, 1)[0] for h in (a, b, c))
        other = self.prepare(z, c, 0, 2, 1)[0]
        stale = self.prepare(z, c, 0, 1, 1)[0]
        self.ok(z, RELEASE, bytes([stale, 0]))
        self.shows(z, OPEN, va, (9, 10))
        self.shows(z, OPEN, vb, (9, 10))
        for new, old, error in (
                (vc, va, EBUSY),          # the replaced view is not the top
                (va, vb, EBUSY),          # the new view is open
                (stale, vb, EINVAL),      # a stale new view
                (0, vb, EINVAL),
                (other, vb, EINVAL),      # the new view's zone shows none
                (vc, stale, EBUSY),       # not the top of the new view's
                (vc, other, EBUSY),       # zone: stale, closed, another
                (vc, 0, EBUSY),           # zone's or no view at all
                (vc, 0x80 | vb, EBUSY)):
            with self.subTest(new=new, old=old):
                z.e = old
                self.refused(z, REPLACE, new, error)
        for op in (3, 4, 6, 0xFF):
            with self.subTest(op=op):
                z.e = vb
                self.refused(z, op, vc, EINVAL)
        # Another process's views.
        self.exec_child(z)
        self.plan(z, self.running(z))
        z.e = vb
        self.refused(z, REPLACE, vc, EINVAL)

    def test_a_handler_replaces_only_its_own_views(self):
        z = self.boot()
        z.rt_hz = 40000
        self.exec_child(z)
        pid = self.running(z)
        self.plan(z, pid)
        a, b, c = (self.alloc(z, 0x2000) for _ in range(3))
        va, vb, vc = (self.prepare(z, h, 0, 1, 1)[0] for h in (a, b, c))
        self.shows(z, OPEN, va, (9, 10))
        bank = self.bank(z)
        self.arm_event(z, pid)
        self.take_irq(z)
        self.run_to(z, ("p_event",))
        z.e = va
        self.refused(z, REPLACE, vb, EINVAL)      # opened outside
        self.shows(z, OPEN, vb, (9, 10))
        z.e = vb
        self.shows(z, REPLACE, vc, (9, 10))
        self.assertEqual(self.record(z, vc)[0] & 0xC0, 0xC0)
        self.assertEqual(self.record(z, vc)[3], va)
        self.assertEqual(self.event_return(z, ("p_event", "p_idle")),
                         self.sym("p_idle"))
        self.assertEqual(self.bank(z), bank)
        self.assertEqual(self.record(z, vc)[0] & 0xC0, 0)
        self.assertEqual(self.record(z, va)[0] & 0xC0, 0x80)


PROCESS_SIZE = 5                      # kernel/include/process.h struct process
XMEM_ENTRY, XMEM_OBJECTS = 26, 32     # kernel/syscall/xmem.c
SEG_INFO_SIZE = 12                    # abi/kos/seg.h, Mk2
VIEW_CODE = 0x08                      # view.h KOS_VIEW_CODE
STORE_PAGES = 4


class LoaderCase(ViewCase):
    """The container loader (process_prepare) on the image's FILE store:
    the test writes a format-4 container into SRAM pages it reserves and
    EXEC loads it."""

    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.image_bytes = bytes(cls.rom[0x0100:cls.syms["p_end"]])
        cls.fixtures = {f["name"]: f for f in
                        fixtures.build_mk2_fixtures(cls.image_bytes)}
        cls.xmem_table = cls.data_base("kernel_syscall_xmem.rel")

    @classmethod
    def data_base(cls, module):
        """A module's _DATA start: s__DATA plus the _DATA of every module
        linked before it (the map's file list, each .rel's area size)."""
        with open(MAP) as handle:
            text = handle.read()
        base = cls.syms["s__DATA"]
        for name in re.findall(r"build-mk2proc/(\S+\.rel)", text):
            if name == module:
                return base
            with open(os.path.join(BUILD, name)) as rel:
                sizes = re.findall(r"^A _DATA size ([0-9A-F]+)", rel.read(),
                                   re.M)
            base += int(sizes[0], 16) if sizes else 0
        raise AssertionError(module)

    def boot(self):
        z = super().boot()
        # The store's pages: an object of the depth-1 program's.
        handle = self.alloc(z, STORE_PAGES, UNITS)
        self.store = [o for o in self.objects(z)
                      if o[0] == handle >> 4][0][7]
        at = kphys(self.sym("_mk2proc_store_pages"))
        z.phys[at:at + len(self.store)] = bytes(self.store)
        return z

    def install(self, z, data):
        self.assertLessEqual(len(data), STORE_PAGES * PAGE)
        for i in range(0, len(data), PAGE):
            base = self.store[i // PAGE] * PAGE
            chunk = data[i:i + PAGE]
            z.phys[base:base + len(chunk)] = chunk
        at = kphys(self.sym("_mk2proc_store_size"))
        z.phys[at:at + 4] = len(data).to_bytes(4, "little")
        self.poke(z, "_mk2proc_calls", 0)
        self.poke(z, "_mk2proc_fail_at", 0)

    def poke(self, z, name, *values):
        at = kphys(self.sym(name))
        z.phys[at:at + len(values)] = bytes(values)

    def objects(self, z):
        """The live xmem entries: (pid, count, type, seg, zone, pages)."""
        out = []
        for i in range(XMEM_OBJECTS):
            at = kphys(self.xmem_table + XMEM_ENTRY * i)
            e = bytes(z.phys[at:at + XMEM_ENTRY])
            if e[0]:
                out.append((i, e[1], e[2], e[3], e[5], e[24], e[25],
                            e[8:8 + e[3]]))
        return out

    def everything(self, z, exact=True):
        """What a refused load leaves as it was: the slots, page owners,
        objects, views, zone rows, CWD slots, bound handles, DAT images and
        the parent's mapping (self.state).  `exact`: the process table, the
        view pool and every DAT image byte for byte (a load refused before
        it reserved anything); else the slot states, the running process's
        table entry and image and the live view records (a released record
        keeps its generation, a free slot its last image)."""
        table = self.kbytes(z, "_process_table", PROCESS_SIZE * 7)
        pool = self.pool(z)
        images = self.kbytes(z, "_kos_dat_images", 56)
        if not exact:
            images = self.image(z, self.running(z))
            running = self.running(z)
            table = (bytes(table[i * PROCESS_SIZE] for i in range(7)),
                     table[running * PROCESS_SIZE:
                           (running + 1) * PROCESS_SIZE])
            pool = [pool[i * VIEW_SIZE:(i + 1) * VIEW_SIZE]
                    for i in range(VIEW_MAX) if pool[i * VIEW_SIZE] & 7]
        return (table, self.owners(z), self.objects(z), pool,
                self.kbytes(z, "_kos_zone_state", 56),
                self.kbytes(z, "_mk2proc_cwd_live", 1),
                self.kbytes(z, "_mk2proc_bound", 1), images, self.state(z))

    def exec_block(self):
        return le16(0x0600) + le16(1) + le16(0) + le16(0)

    def load(self, z, name):
        """EXEC of fixture `name`; the child at its idle loop."""
        self.install(z, self.fixtures[name]["data"])
        parent = self.running(z)
        self.call(z, EXEC, self.exec_block(), stops=("p_idle", "p_return"))
        self.assertEqual(z.pc, self.sym("p_idle"),
                         "EXEC refused: %02Xh" % z.a)
        self.assertNotEqual(self.running(z), parent)
        return self.running(z)

    def refuse(self, z, data, error, exact=True):
        """EXEC of `data` is refused with `error` and changes nothing."""
        self.install(z, data)
        before = self.everything(z, exact)
        self.call(z, EXEC, self.exec_block())
        self.assertEqual((z.f & 1, z.a), (1, error))
        self.assertEqual(self.everything(z, exact), before)

    def seg_info(self, z, ident):
        self.ok(z, SEG_INFO, bytes([ident, 0]) + le16(0x0700))
        r = self.get(z, 0x0700, SEG_INFO_SIZE)
        return {"size": r[0] | r[1] << 8, "kind": r[2], "state": r[3],
                "handle": r[4] | r[5] << 8, "zone": r[6], "view": r[7],
                "base": r[8] | r[9] << 8, "flags": r[10] | r[11] << 8}


def code_of(name):
    """An EXE_EXEC_ERR_* name as the error byte EXEC returns."""
    return (-exepack.CODE_BY_NAME[name]) & 0xFF


class TestExeLoader(LoaderCase):
    def test_every_mk2_container_is_judged_as_the_host_judges_it(self):
        """Host/target parity: each fixture's refusal code (or a clean
        load) on the loader, with nothing changed by a refusal."""
        z = self.boot()
        for name, fixture in sorted(self.fixtures.items()):
            with self.subTest(name=name):
                try:
                    exepack.validate_image(fixture["data"], "mk2")
                    host = None
                except exepack.ExeError as exc:
                    host = exc.code
                self.assertEqual(host, fixture["code"])
                if fixture["code"] is not None:
                    self.refuse(z, fixture["data"], code_of(fixture["code"]))
                    self.assertEqual(self.kword(z, "_mk2proc_exec_result"),
                                     exepack.CODE_BY_NAME[fixture["code"]]
                                     & 0xFFFF)
                else:
                    before = self.everything(z, False)
                    self.load(z, name)
                    self.exit(z, 0x1234)
                    self.assertEqual(z.h << 8 | z.l, 0x1234)
                    self.assertEqual(self.everything(z, False), before)

    def test_segments_load_at_their_bytes_with_one_code_view_each(self):
        z = self.boot()
        free = self.free_pages(z)
        pid = self.load(z, "mk2-zones.exe")
        image = self.image(z, pid)
        rows = fixtures.MK2_SEGMENTS
        # 7 own pages and 3 + 1 + 1 + 1 + 2 segment pages.
        self.assertEqual(free - self.free_pages(z), 7 + 8)
        objects = [o for o in self.objects(z) if o[1] == pid]
        self.assertEqual(len(objects), 5)
        views = {}
        for ident, (row, payload) in enumerate(rows, 1):
            with self.subTest(segment=ident):
                info = self.seg_info(z, ident)
                kind = row.get("kind", exepack.KIND_DATA)
                zone = row.get("zone", 0)
                bss = row.get("bss_size", 0)
                index = info["handle"] >> 4
                obj = [o for o in objects if o[0] == index][0]
                pages = obj[7]
                self.assertEqual(info["size"], len(payload) + bss)
                self.assertEqual((info["kind"], info["state"], info["zone"],
                                  info["base"], info["flags"]),
                                 (kind, 1, zone, row.get("link_base", 0), 0))
                self.assertEqual(obj[6], zone)
                self.assertEqual(len(pages), -(-(len(payload) + bss) // PAGE))
                # The payload byte for byte at object offset 0, then BSS 0.
                data = b"".join(bytes(z.phys[p * PAGE:(p + 1) * PAGE])
                                for p in pages)
                self.assertEqual(data[:len(payload)], payload)
                self.assertEqual(data[len(payload):len(payload) + bss],
                                 bytes(bss))
                if kind == exepack.KIND_DATA:
                    self.assertEqual(info["view"], 0)
                    continue
                view = info["view"]
                record = self.record(z, view)
                byte = fixtures.MK2_ZONES[zone - 1]
                first, width = byte & 7, (byte >> 3) & 7
                own = list(image[first:first + width])
                self.assertEqual(record[0], 0x80 | VIEW_CODE | (view & 7))
                self.assertEqual(record[1:7], bytes(
                    [pid, zone, 0, index, 8 + first, width]))
                self.assertEqual(list(record[7:7 + width]),
                                 list(pages) + own[len(pages):])
                views[ident] = view
                # Reusable: the same id every time it is asked for.
                self.assertEqual(self.seg_info(z, ident)["view"], view)
        self.assertEqual(len(set(views.values())), 3)
        # No CODE segment shows by default: the zones hold the own pages.
        self.assertEqual(hardware(z)[8:15], tuple(image[:7]))
        self.exit(z, 0)
        self.assertEqual(self.free_pages(z), free)
        self.assertEqual([o for o in self.objects(z) if o[1] == pid], [])
        for view in views.values():
            self.assertEqual(self.record(z, view)[0] & 0xC7, 0)

    def test_code_views_and_segment_handles_refuse_the_data_operations(self):
        z = self.boot()
        pid = self.load(z, "mk2-zones.exe")
        code = self.seg_info(z, 1)
        data = self.seg_info(z, 4)
        blob = self.seg_info(z, 5)
        view = code["view"]
        state = self.everything(z)
        self.refused(z, OPEN, view, EBUSY)
        self.refused(z, CLOSE, view, EBUSY)
        z.e = 0
        self.refused(z, REPLACE, view, EBUSY)
        self.fails(z, RELEASE, bytes([view, 0]), EBUSY)
        for info in (code, data, blob):
            self.fails(z, FREE, le16(info["handle"]), EINVAL)
        # A CODE zone takes no prepared view, of any object.
        mine = self.alloc(z, 0x2000)
        state = self.everything(z)
        for zone in (1, 2):
            self.fails(z, PREPARE, self.prepare_block(code["handle"], 0,
                                                      zone, 1), EINVAL)
            self.fails(z, PREPARE, self.prepare_block(mine, 0, zone, 1),
                       EINVAL)
        self.assertEqual(self.everything(z), state)
        # The segments are memory the program may read by handle, and its
        # DATA zone takes views of them.
        payload = fixtures.MK2_SEGMENTS[0][1]
        self.assertEqual(self.read(z, code["handle"], 0x1230, 0x0800, 16),
                         payload[0x1230:0x1240])
        v = self.prepare(z, data["handle"], 0, 3, 0x40)[0]
        self.shows(z, OPEN, v, (13,))
        self.assertEqual(self.get(z, 0xA000, 0x40),
                         fixtures.MK2_SEGMENTS[3][1])
        z.e = v
        self.refused(z, REPLACE, view, EBUSY)
        self.shows(z, CLOSE, v, (13,))
        self.assertEqual(self.record(z, view)[0] & 0xF8, 0x80 | VIEW_CODE)
        self.assertEqual(pid, self.running(z))

    def test_a_low_stack_launches_at_its_top(self):
        """A stack_top below E000h: the launch sets SP to it, the entry
        sees top - 2 with the raw-return trap above it, the program's
        crossings return on that stack, and a raw RET exits KOS_EFAULT."""
        z = self.boot()
        data = self.fixtures["mk2-low-stack.exe"]["data"]
        fields, geometry = exepack.validate_image(data, "mk2")
        self.assertEqual((geometry["stack_top"], geometry["stack_base"]),
                         (0x4000, 0x3E00))
        state = self.state(z)
        owners = self.owners(z)
        pid = self.load(z, "mk2-low-stack.exe")
        self.assertEqual(z.sp, 0x3FFE)
        trap = self.sym("kos_process_return_trap")
        self.assertEqual(self.get(z, 0x3FFE, 2), le16(trap))
        # The stack is the child's page 1, no zone's (zone 1: pages 2-5).
        self.assertEqual(self.tops(z, pid), bytes(4))
        before = self.call(z, SEG_INFO, bytes([1, 0]) + le16(0x0700))
        self.assertEqual((z.f & 1, z.a), (1, EINVAL))
        self.assert_preserved(z, before)
        self.assertEqual(z.sp, 0x3FFE)
        z.pc = self.sym("p_ret")
        self.run_to(z, ("p_return",))
        self.assertEqual((z.h << 8 | z.l, z.f & 1), (EFAULT, 0))
        self.assertEqual(self.state(z), state)
        self.assertEqual(self.owners(z), owners)
        self.assertEqual(self.running(z), 0)

    def test_old_mk2_containers_and_other_boards_are_refused(self):
        z = self.boot()
        old = self.fixtures["mk2-format-3.exe"]["data"]
        self.assertEqual(old[4],
                         3)
        self.refuse(z, old, code_of("EXE_EXEC_ERR_FORMAT"))
        self.refuse(z, self.fixtures["mk2-board-mk1.exe"]["data"],
                    code_of("EXE_EXEC_ERR_BOARD"))


class TestExeLoaderRollback(LoaderCase):
    """Every acquisition of a load fails in turn; each refusal leaves the
    slot, pages, objects, views, CWD slots, source handle and the parent's
    mapping exactly as they were, before the child ever runs."""

    NAME = "mk2-zones.exe"

    def test_a_failed_file_call_at_every_step_rolls_back(self):
        z = self.boot()
        self.load(z, self.NAME)
        calls = self.kbytes(z, "_mk2proc_calls", 1)[0]
        ops = self.kbytes(z, "_mk2proc_ops", calls)
        self.exit(z, 0)
        self.assertGreater(calls, 10)
        data = self.fixtures[self.NAME]["data"]
        for n in range(1, calls + 1):
            results = [(0x10000 - EIO, EIO)]
            if ops[n - 1] == 0:                  # KFILE_OP_READ: short
                results.append((1, code_of("EXE_EXEC_ERR_READ")))
            for value, error in results:
                with self.subTest(call=n, op=ops[n - 1], value=value):
                    self.install(z, data)
                    self.poke(z, "_mk2proc_fail_at", n)
                    at = kphys(self.sym("_mk2proc_fail_result"))
                    z.phys[at:at + 2] = le16(value)
                    before = self.everything(z, False)
                    self.call(z, EXEC, self.exec_block())
                    # The header's short read is a short file.
                    if value == 1 and n - 1 == ops.index(0):
                        error = code_of("EXE_EXEC_ERR_FILESIZE")
                    self.assertEqual((z.f & 1, z.a), (1, error))
                    self.assertEqual(self.everything(z, False), before)

    def test_a_refused_cwd_slot_rolls_back(self):
        """The slot comes first; with KOS_EXEC_MAX_DEPTH below the table
        size the EXEC preflight (EBUSY) keeps a slot free for it."""
        z = self.boot()
        data = self.fixtures[self.NAME]["data"]
        self.poke(z, "_mk2proc_cwd_fail", 1)
        self.refuse(z, data, ENOSPC, False)
        self.poke(z, "_mk2proc_cwd_fail", 0)
        self.load(z, self.NAME)

    def test_page_exhaustion_at_every_page_rolls_back(self):
        """With k free pages the load needs 7 for the program, then 3, 1,
        1, 1 and 2 for the segments: below 7 the pages are refused
        (ENOSPC), below 15 a segment (EXE_EXEC_ERR_NOSPACE)."""
        data = self.fixtures[self.NAME]["data"]
        for k in range(0, 16):
            with self.subTest(free=k):
                z = self.boot()
                while self.free_pages(z) > k:
                    take = min(16, self.free_pages(z) - k)
                    self.alloc(z, take, UNITS)
                if k < 7:
                    self.refuse(z, data, ENOSPC, False)
                elif k < 15:
                    self.refuse(z, data, code_of("EXE_EXEC_ERR_NOSPACE"),
                                False)
                else:
                    self.install(z, data)
                    self.load(z, self.NAME)

    def test_object_table_exhaustion_at_every_segment_rolls_back(self):
        data = self.fixtures[self.NAME]["data"]
        for spare in range(0, 6):
            with self.subTest(spare=spare):
                z = self.boot()
                while XMEM_OBJECTS - len(self.objects(z)) > spare:
                    self.alloc(z, 1)
                if spare < 5:
                    self.refuse(z, data, code_of("EXE_EXEC_ERR_NOSPACE"),
                                False)
                else:
                    self.load(z, self.NAME)

    def test_view_pool_exhaustion_at_every_code_view_rolls_back(self):
        data = self.fixtures[self.NAME]["data"]
        for spare in range(0, 4):
            with self.subTest(spare=spare):
                z = self.zoned()
                handle = self.alloc(z, 0x2000)
                while sum(1 for i in range(VIEW_MAX)
                          if self.pool(z)[i * VIEW_SIZE] & 7) < \
                        VIEW_MAX - spare:
                    self.prepare(z, handle, 0, 1, 1)
                if spare < 3:
                    self.refuse(z, data, ENOSPC, False)
                else:
                    self.load(z, self.NAME)


ENTER, LEAVE = 0x03, 0x04             # RST 28h: EXEC ENTER / LEAVE
FRAME_SIZE = 22                       # event_common.asm EVENT_FRAME_SIZE, Mk2


class TestExecBoundaries(LoaderCase):
    """CODE activations across the kernel's boundaries (spec A6): an
    event delivered over a live activation and a DATA view, the handler's
    own views and its refused ENTER/LEAVE, EXEC and exit with activations
    live in parent and child, stale cookies after pid reuse, rollback.
    The RT clock ticks densely through every test."""

    def boot(self):
        z = super().boot()
        z.rt_hz = 40000
        return z

    def acts(self, z):
        return self.kbytes(z, "_kos_acts", 4 * 16)

    def live_acts(self, z, pid):
        pool = self.acts(z)
        return [pool[i:i + 4] for i in range(0, 64, 4)
                if pool[i] & 7 and pool[i + 1] == pid]

    def enter(self, z, view):
        carry, a, cookie = self.vector(z, ENTER, view)
        self.assertEqual(carry, 0, "ENTER refused: %02Xh" % a)
        self.assertTrue(cookie & 0x80)
        return cookie

    def leave(self, z, cookie):
        self.assertEqual(self.vector(z, LEAVE, cookie)[::2], (0, 0))

    def code_pages(self, z, view, width):
        return tuple(self.record(z, view)[7:7 + width])

    def test_an_event_over_a_live_activation_and_view(self):
        """The interrupted code runs inside a CODE activation (zone 1)
        with a DATA view open (zone 3).  The handler runs with both still
        shown, in the 22-byte frame; it cannot ENTER or LEAVE, opens a
        view of its own and returns without closing it: EVENT_RETURN
        closes it and the interrupted code gets its exact registers, SP,
        bank, activation and view back, and can LEAVE."""
        z = self.boot()
        pid = self.load(z, "mk2-zones.exe")
        code = self.seg_info(z, 1)["view"]
        other = self.seg_info(z, 2)["view"]
        a = self.alloc(z, 0x2000)
        b = self.alloc(z, 0x2000)
        self.write(z, a, 0, 0x1000, pattern(1, 0x40))
        self.write(z, b, 0, 0x1000, pattern(2, 0x40))
        ours = self.prepare(z, a, 0, 3, 1)[0]
        theirs = self.prepare(z, b, 0, 3, 1)[0]
        cookie = self.enter(z, code)
        self.shows(z, OPEN, ours, (13,))
        bank, tops = self.bank(z), self.tops(z, pid)
        self.assertEqual(tops, bytes([cookie, 0, ours, 0]))
        self.assertEqual(hardware(z)[9:12], self.code_pages(z, code, 3))
        self.arm_event(z, pid)
        self.set_regs(z, 9)
        z.a, z.f, z.h, z.l = 0x5A, 0x81, 0x12, 0x34
        regs = {name: getattr(z, name)
                for name in REGS + ("a", "f", "h", "l", "sp")}
        sp = z.sp
        self.take_irq(z)
        self.run_to(z, ("p_event",))
        # The handler: the 22-byte frame, the interrupted map in force.
        self.assertEqual(sp - z.sp, FRAME_SIZE)
        frame = z.sp
        self.assertEqual(self.get(z, frame + 20, 2),
                         le16(self.sym("p_idle")))
        self.assertEqual(self.get(z, frame + 18, 2), bytes([0x81, 0x5A]))
        self.assertEqual(self.get(z, frame + 12, 2), bytes([0x34, 0x12]))
        self.assertEqual(self.bank(z), bank)
        self.assertEqual(self.get(z, 0xA000, 0x40), pattern(1, 0x40))
        self.refused(z, ENTER, other, EBUSY)
        self.refused(z, ENTER, code, EBUSY)
        self.refused(z, LEAVE, cookie, EBUSY)
        self.refused(z, CLOSE, ours, EINVAL)            # not the handler's
        self.shows(z, OPEN, theirs, (13,))
        self.assertEqual(self.get(z, 0xA000, 0x40), pattern(2, 0x40))
        self.assertEqual(self.acts(z)[(cookie >> 3 & 15) * 4:][:4],
                         bytes([cookie & 7, pid, code, 0]))
        self.assertEqual(z.sp, frame)
        self.assertEqual(self.event_return(z, ("p_event", "p_idle")),
                         self.sym("p_idle"))
        self.assert_preserved(z, regs)
        self.assertEqual((self.bank(z), self.tops(z, pid)), (bank, tops))
        self.assertEqual(self.live(z, pid)[theirs >> 3] & 0xC0, 0)
        self.assertEqual(self.kbytes(z, "_kos_event_in_handler", 1, pid)[0],
                         0)
        self.assertEqual(self.get(z, 0xA000, 0x40), pattern(1, 0x40))
        self.shows(z, CLOSE, ours, (13,))
        self.leave(z, cookie)
        image = self.image(z, pid)
        self.assertEqual(hardware(z)[8:15], tuple(image[:7]))
        self.assertEqual(cached(z), self.image_addr(pid))
        self.assertEqual(self.live_acts(z, pid), [])
        self.assertGreater(z.nmi_count, 10)
        self.assertEqual(self.kword(z, "t_rt_count"), z.nmi_count)

    def test_exec_and_exit_inside_activations(self):
        """A parent inside two activations (both CODE zones) runs a child
        that enters its own and exits inside them: the parent's exact
        bank, tops and records come back, the child's are free, and a
        later child on the same pid cannot LEAVE the dead cookies."""
        z = self.boot()
        parent = self.load(z, "mk2-zones.exe")
        first = self.enter(z, self.seg_info(z, 1)["view"])
        second = self.enter(z, self.seg_info(z, 2)["view"])
        nested = self.enter(z, self.seg_info(z, 3)["view"])
        bank, tops = self.bank(z), self.tops(z, parent)
        records = self.live_acts(z, parent)
        self.assertEqual(len(records), 3)
        self.assertEqual(records[2][3], first)          # below: zone 1's
        child = self.load(z, "mk2-zones.exe")
        self.assertEqual(self.tops(z, child), bytes(4))
        self.assertEqual(hardware(z)[8:15], tuple(self.image(z, child)[:7]))
        dead = [self.enter(z, self.seg_info(z, 1)["view"]),
                self.enter(z, self.seg_info(z, 2)["view"])]
        self.refused(z, LEAVE, first, EINVAL)           # the parent's
        self.exit(z, 0x6161)
        self.assertEqual(z.h << 8 | z.l, 0x6161)
        self.assertEqual(self.running(z), parent)
        self.assertEqual((self.bank(z), self.tops(z, parent)), (bank, tops))
        self.assertEqual(self.live_acts(z, parent), records)
        self.assertEqual(self.live_acts(z, child), [])
        self.assertEqual(mirror(z), hardware(z))
        # The next child on that pid: the old cookies are dead.
        again = self.load(z, "mk2-zones.exe")
        self.assertEqual(again, child)
        for cookie in dead:
            with self.subTest(cookie=cookie):
                self.refused(z, LEAVE, cookie, EINVAL)
        self.exit(z, 0)
        self.leave(z, nested)
        self.leave(z, second)
        self.leave(z, first)
        self.assertEqual(hardware(z)[8:15],
                         tuple(self.image(z, parent)[:7]))
        self.assertEqual(cached(z), self.image_addr(parent))

    def test_a_refused_exec_inside_an_activation_changes_nothing(self):
        z = self.boot()
        self.load(z, "mk2-zones.exe")
        cookie = self.enter(z, self.seg_info(z, 1)["view"])
        data = self.fixtures["mk2-zones.exe"]["data"]
        self.poke(z, "_mk2proc_cwd_fail", 1)
        self.install(z, data)
        # The identity is the gate's copy of the remapped bank after any
        # syscall; the map itself is compared.
        def kept(z):
            return self.everything(z, False)[:-1] + (self.state(z)[:2],
                                                     self.acts(z))
        before = kept(z)
        self.call(z, EXEC, self.exec_block())
        self.assertEqual((z.f & 1, z.a), (1, ENOSPC))
        self.assertEqual(kept(z), before)
        self.poke(z, "_mk2proc_cwd_fail", 0)
        self.leave(z, cookie)

    def test_an_nmi_at_every_launch_and_resume_instruction(self):
        """The common launch gate entering the low-stack child (SP to its
        stack_top while the child's mapping is in force) and the resume
        gate restoring the parent's frame: an NMI after each of their
        instructions finds its stub and a RAM stack, returns to the
        interrupted instruction with the mapping it found, and the run
        ends exactly as without it."""
        data = self.fixtures["mk2-low-stack.exe"]["data"]
        launch = self.sym("_kos_process_launch")
        trap = self.sym("kos_process_return_trap")
        resume = self.sym("_kos_process_resume")
        resume_end = self.sym("_kos_process_continuation_size")

        def start(z, phase):
            if phase == "exec":
                self.install(z, data)
                self.put(z, ARGS, self.exec_block())
                z.a = EXEC
                stops, entry = ("p_idle",), launch
            else:
                self.load(z, "mk2-low-stack.exe")
                self.put(z, ARGS, le16(0x0707))
                z.a = EXIT
                stops, entry = ("p_return",), resume
            z.h, z.l = ARGS >> 8, ARGS & 0xFF
            z.pc = self.sym("p_call")
            z.iff1 = z.iff2 = True
            reason, _ = z.run(LIMIT, stops=StopSet([entry]),
                              check_first=False)
            self.assertEqual(reason, "stop")
            return [self.sym(n) for n in stops]

        def finish(z, stops):
            reason, _ = z.run(LIMIT, stops=StopSet(stops), check_first=False)
            self.assertEqual(reason, "stop")
            regs = tuple(getattr(z, n) for n in
                         REGS + ("a", "h", "l", "pc", "sp", "iff1"))
            return regs, self.state(z), self.running(z), self.owners(z)

        counts = {}
        for phase, lo, hi in (("exec", launch, trap),
                              ("exit", resume, resume_end)):
            z = super().boot()
            stops = start(z, phase)
            # The gate and the common routines it calls, up to its RET
            # into the child's entry or the launcher's call site.
            self.assertTrue(lo <= z.pc < hi)
            gate = 0
            while z.pc >= 0xE000:
                gate += 1
                z.step()
                self.assertLess(gate, 1000)
            expect = finish(z, stops)
            counts[phase] = gate
            for k in range(gate):
                with self.subTest(phase=phase, step=k):
                    z = super().boot()
                    stops = start(z, phase)
                    for _ in range(k):
                        z.step()
                    at, sp = z.pc, z.sp
                    mapping = (hardware(z), mirror(z))
                    ticks = self.kword(z, "t_rt_count")
                    z.nmi_pending = True
                    z.step()
                    self.assertEqual(z.pc, 0x0066)
                    self.assertEqual(bytes(z.rd(0x66 + i) for i in range(3)),
                                     NMI_STUB)
                    self.assertEqual(z.mapper.translate(z.sp)[0], "sram")
                    self.assertEqual(z.rd(z.sp) | z.rd(z.sp + 1) << 8, at)
                    while not (z.pc == at and z.sp == sp):
                        z.step()
                    self.assertEqual((hardware(z), mirror(z)), mapping)
                    self.assertEqual(self.kword(z, "t_rt_count"), ticks + 1)
                    self.assertEqual(finish(z, stops), expect)
        sys.stderr.write("\nNMI injected at %d launch and %d resume "
                         "instructions\n" % (counts["exec"], counts["exit"]))

    def test_the_low_stack_holds_an_event_and_rt_ticks(self):
        """The 4000h stack (512 bytes, 3E00h-3FFFh): an event delivered
        at the idle loop, its handler making a syscall and returning, the
        RT clock ticking through it.  The lowest SP stays inside the
        reservation with the frame, the gate's and the NMI's pushes, and
        nothing below it changes."""
        z = self.boot()
        pid = self.load(z, "mk2-low-stack.exe")
        self.assertEqual(z.sp, 0x3FFE)
        guard = self.get(z, 0x3C00, 0x200)              # below the base
        self.arm_event(z, pid)
        low = [z.sp]

        def hook(z):
            if z.mapper.dat_bank and 0x2000 <= z.sp <= 0x4000:
                low.append(z.sp)
        self.take_irq(z)
        while z.pc != self.sym("p_event"):
            z.step()
            hook(z)
        self.assertEqual(0x3FFE - z.sp, FRAME_SIZE)
        z.a = SEG_INFO
        z.h, z.l = ARGS >> 8, ARGS & 0xFF
        self.put(z, ARGS, bytes([9, 0]) + le16(0x0700))
        z.pc = self.sym("p_call")
        while z.pc != self.sym("p_return"):
            z.step()
            hook(z)
        self.event_return(z, ("p_idle",))
        self.assertEqual(z.sp, 0x3FFE)
        lowest = min(low)
        self.assertGreaterEqual(lowest, 0x3E00)
        self.assertEqual(self.get(z, 0x3C00, 0x200), guard)
        sys.stderr.write("\nlow stack: lowest SP %04Xh, %d bytes used of "
                         "512\n" % (lowest, 0x4000 - lowest))


if __name__ == "__main__":
    unittest.main()
