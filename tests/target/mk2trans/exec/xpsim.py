"""The transitions image's executable-zone pair on the simulator
(test-only).

`make mk2trans` builds the kernel ROM (build-mk2trans/exec/xp_kernel.bin:
the transition sources with the event core, the production view and
activation operations, kernel/memory/mk2/view_ops.asm, and zone state,
view.c) and the separately linked program (xp_prog.ihx,
with the SDK's Mk2 veneer engine and banked-call adapter).  `Proof.boot()`
places the program in SRAM the way the loader does (primary at 0100h on
the process's own pages, each CODE segment on its own object pages, the
view vector exec copies into page 0), boots the kernel through the
low-stack launch, gives the process its zone plan, writes one CODE view
record per CODE segment exactly as kernel/syscall/xmem.c
kos_xmem_code_view builds it (first free record, next generation, OPEN |
CODE, the segment's pages padded with the zone's own pages), arms the
SEG_INFO stand-in and runs the SDK's startup kos_vcall_init: what the
loader and the startup do.  tests/test_mk2_transitions.py and proof.py drive it.
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(HERE))))
sys.path.insert(0, os.path.join(ROOT, "tests"))
sys.path.insert(0, os.path.join(ROOT, "tools"))

import ihx  # noqa: E402
import z80sim  # noqa: E402
from z80sim import StopSet, Z80  # noqa: E402

BUILD = os.path.join(ROOT, "build-mk2trans", "exec")
KERNEL_BIN = os.path.join(BUILD, "xp_kernel.bin")
KERNEL_MAP = os.path.join(BUILD, "xp_kernel.map")
PROG_IHX = os.path.join(BUILD, "xp_prog.ihx")
PROG_MAP = os.path.join(BUILD, "xp_prog.map")
LIMIT = 4000000

PAGE = 0x2000
DAT_STATE = 0xEF10
DAT_CACHED = 0xEF21
KERNEL_PAGES = {1: 0x41, 2: 0x42, 7: 0x7F}
PROCESS_PID = 1
PROCESS_IMAGE = (0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x7F)
CTL_WORKING = 0x03
CTC3_VECTOR = 0x06
NMI_STUB = bytes([0xC3, 0x08, 0xEF])

# Zones (spec A1 encoding: bits 6-7 use, 01 DATA, 10 CODE).
USE_DATA, USE_CODE = 0x40, 0x80


def zone(use, first, count):
    return use | (count << 3) | first


# The executable layout: permanent pages 0-1 with the stack at 4000h,
# "exec" CODE pages 4-5, "aux" CODE page 3, "story" DATA page 2.
EXEC_ZONES = (zone(USE_CODE, 4, 2), zone(USE_CODE, 3, 1),
              zone(USE_DATA, 2, 1), 0)
# The data layout of spec A6: 16 KiB permanent, 40 KiB data, 8 KiB common.
STORY_ZONES = (zone(USE_DATA, 2, 5), 0, 0, 0)

# Program tags (the link's 64 KiB slice) -> (logical base, first page).
SEGMENTS = {1: (0x8000, 0x60), 2: (0x8000, 0x62), 3: (0x6000, 0x64)}
SEGMENT_ZONE = {1: 1, 2: 1, 3: 2}
SEGMENT_OBJECT = {1: 1, 2: 2, 3: 3}
DATA_PAGES = (0x66, 0x67, 0x68, 0x69, 0x6A)

OP_OPEN, OP_CLOSE, OP_ENTER, OP_LEAVE, OP_REPLACE = 1, 2, 3, 4, 5
EINVAL, EBUSY, ENOSPC = 0x02, 0x04, 0x06
SYS_SUM, SYS_SEG_INFO = 0x01, 0x26
KIND_DATA, KIND_CODE = 2, 3
VIEW_SIZE, VIEW_MAX, ACT_SIZE, ACT_MAX = 13, 16, 4, 16
VIEW_CODE, VIEW_HANDLER, VIEW_OPEN = 0x08, 0x40, 0x80
DATA_SEGMENT = 4    # a DATA segment: SEG_INFO kind 2, no CODE view
BLOCK = 0x1F00      # a syscall block in the program's page 0

REGS = ("b", "c", "d", "e", "ix", "iy", "alt_a", "alt_f", "alt_b",
        "alt_c", "alt_d", "alt_e", "alt_h", "alt_l")


def built():
    return all(os.path.isfile(p) for p in (KERNEL_BIN, KERNEL_MAP, PROG_IHX,
                                           PROG_MAP))


def hardware(z):
    m = z.mapper
    return tuple(m.entries) + ((m.map_enable << 1) | m.dat_bank,)


def mirror(z):
    base = 0x7F * PAGE | (DAT_STATE & 0x1FFF)
    return tuple(z.phys[base:base + 17])


def cached(z):
    base = 0x7F * PAGE | (DAT_CACHED & 0x1FFF)
    return z.phys[base] | (z.phys[base + 1] << 8)


class Proof(object):
    def __init__(self):
        with open(KERNEL_BIN, "rb") as handle:
            self.rom = handle.read()
        self.ksyms = z80sim.read_symbols(KERNEL_MAP)
        self.psyms = z80sim.read_symbols(PROG_MAP)
        with open(PROG_IHX) as handle:
            self.prog = ihx.parse_ihx(handle.read(), top=0x1000000)

    # ---- symbols and memory ------------------------------------------------
    def k(self, name):
        return self.ksyms[name]

    def p(self, name):
        return self.psyms[name] & 0xFFFF

    def kphys(self, name, offset=0):
        addr = self.k(name) + offset
        return KERNEL_PAGES[addr >> 13] * PAGE | (addr & 0x1FFF)

    def pphys(self, addr):
        """A permanent program address (pages 0-1) as a physical one."""
        assert addr < 0x4000
        return PROCESS_IMAGE[addr >> 13] * PAGE | (addr & 0x1FFF)

    def pbytes(self, z, name, length, offset=0):
        at = self.pphys(self.p(name) + offset)
        return bytes(z.phys[at:at + length])

    def pword(self, z, name, offset=0):
        b = self.pbytes(z, name, 2, offset)
        return b[0] | b[1] << 8

    def plong(self, z, name):
        b = self.pbytes(z, name, 4)
        return int.from_bytes(b, "little")

    def kbytes(self, z, name, length, offset=0):
        at = self.kphys(name, offset)
        return bytes(z.phys[at:at + length])

    def kword(self, z, name, offset=0):
        b = self.kbytes(z, name, 2, offset)
        return b[0] | b[1] << 8

    def kput(self, z, name, data, offset=0):
        at = self.kphys(name, offset)
        z.phys[at:at + len(data)] = bytes(data)

    # ---- the machine -------------------------------------------------------
    def boot(self, zones=EXEC_ZONES, ctc3=0, launch_top=0x4000,
             entry="_xp_entry", segments=True, rt_hz=0):
        """A board running the program's idle loop with the loader's and
        the startup's work done."""
        rom = bytearray(self.rom)
        rom[self.k("t_ctc3_constant")] = ctc3
        top = self.k("t_launch_top")
        rom[top:top + 2] = launch_top.to_bytes(2, "little")
        start = self.p(entry)
        at = self.k("t_launch_entry")
        rom[at:at + 2] = start.to_bytes(2, "little")
        z = Z80(bytes(rom), b"", board="mk2")
        if ctc3:
            z80sim.Ctc().attach(z)
        self.place(z)
        if rt_hz:
            z.rt_hz = rt_hz
        if entry != "_xp_entry":
            return z
        self.run_to(z, "p_idle", program=True)
        self.kput(z, "_kos_zone_state", bytes(zones), 8 * PROCESS_PID)
        if segments:
            views = {}
            for seg, (base, first) in SEGMENTS.items():
                length = self.psyms["l__XSEG%d" % seg]
                count = (length + PAGE - 1) // PAGE
                views[seg] = self.code_view(
                    z, SEGMENT_ZONE[seg], SEGMENT_OBJECT[seg],
                    [first + i for i in range(count)], zones)
            self.views = views
            self.arm_seginfo(z, {seg: (KIND_CODE, view)
                                 for seg, view in views.items()})
            self.scenario(z, "_kos_vcall_init")
        return z

    def code_view(self, z, zone_id, obj, pages, zones, pid=PROCESS_PID):
        """The CODE view record kernel/syscall/xmem.c kos_xmem_code_view
        writes: the first free record, its next generation | OPEN | CODE,
        the zone's entry and width, the segment's pages then the zone's
        own pages.  Returns the view id."""
        plan = zones[zone_id - 1]
        first, width = plan & 7, (plan >> 3) & 7
        pool = self.views_pool(z)
        index = next(i for i in range(VIEW_MAX)
                     if pool[VIEW_SIZE * i] & 7 == 0)
        gen = ((pool[VIEW_SIZE * index] >> 3) & 7) + 1
        gen = 1 if gen > 7 else gen
        own = PROCESS_IMAGE[first:first + width]
        shown = [pages[i] if i < len(pages) else own[i]
                 for i in range(width)]
        rec = bytes([gen | VIEW_OPEN | VIEW_CODE, pid, zone_id, 0, obj,
                     8 + first, width]) + bytes(shown) + \
            bytes(6 - width)
        self.kput(z, "_kos_views", rec, VIEW_SIZE * index)
        return (index << 3) | gen

    def arm_seginfo(self, z, rows):
        """SEG_INFO's {kind, view} per segment id (the stand-in for
        kernel/syscall/xmem.c kos_seg_info); segment 4 is a DATA one."""
        table = bytearray(18)
        table[2 * DATA_SEGMENT] = KIND_DATA
        for seg, (kind, view) in rows.items():
            table[2 * seg:2 * seg + 2] = bytes([kind, view])
        self.kput(z, "t_seginfo", bytes(table))

    def place(self, z):
        """The program's bytes on the pages the loader would give them,
        and the three vectors exec writes into every page 0."""
        for addr, byte in self.prog.items():
            tag, logical = addr >> 16, addr & 0xFFFF
            if tag == 0:
                z.phys[self.pphys(logical)] = byte
            else:
                base, first = SEGMENTS[tag]
                off = logical - base
                z.phys[(first + (off >> 13)) * PAGE | (off & 0x1FFF)] = byte
        bss = self.psyms["s__DATA"]
        for addr in range(bss, bss + self.psyms["l__DATA"]):
            z.phys[self.pphys(addr)] = 0
        page0 = PROCESS_IMAGE[0] * PAGE
        vec = self.k("_kos_view_vector")
        z.phys[page0 + 0x28:page0 + 0x2B] = self.rom[vec:vec + 3]
        z.phys[page0 + 0x30:page0 + 0x33] = self.rom[0x30:0x33]
        z.phys[page0 + 0x66:page0 + 0x69] = NMI_STUB

    def run_to(self, z, name, program=False, limit=LIMIT):
        """Run to a symbol: a program one only where the program's own
        page shows it (the boot ROM reuses low addresses)."""
        stop = self.p(name) if program else self.k(name)
        while True:
            reason, _ = z.run(limit, stops=StopSet([stop]),
                              check_first=False)
            assert reason == "stop", "%s never reached (%s)" % (name, reason)
            if not program or stop >= 0x4000 or \
                    z.mapper.translate(stop)[1] == self.pphys(stop):
                return
            z.step()

    def push(self, z, value):
        z.sp = (z.sp - 2) & 0xFFFF
        z.wr(z.sp, value & 0xFF)
        z.wr(z.sp + 1, value >> 8)

    def start_scenario(self, z, name, iff=True):
        """PC at a permanent function, returning to p_done."""
        z.pc = self.p("p_idle")
        self.push(z, self.p("p_done"))
        z.pc = self.p(name)
        z.iff1 = z.iff2 = iff
        done = self.p("p_done")
        return lambda m: m.pc == done

    def scenario(self, z, name, iff=True, limit=LIMIT):
        sp = z.sp
        self.start_scenario(z, name, iff)
        self.run_to(z, "p_done", program=True, limit=limit)
        assert z.sp == sp, "the stack moved: %04X -> %04X" % (sp, z.sp)
        z.pc = self.p("p_idle")

    def start_fragment(self, z, name, iff=True, **regs):
        for reg, value in regs.items():
            if reg == "hl":
                z.h, z.l = value >> 8, value & 0xFF
            elif reg == "de":
                z.d, z.e = value >> 8, value & 0xFF
            else:
                setattr(z, reg, value)
        z.pc = self.p(name)
        z.iff1 = z.iff2 = iff
        done = self.p(name + "_done")
        return lambda m: m.pc == done

    def fragment(self, z, name, iff=True, **regs):
        self.start_fragment(z, name, iff, **regs)
        self.run_to(z, name + "_done", program=True)

    def rst28(self, z, op, value, iff=True, e=0):
        """(carry, A, HL) of RST 28h with H = op, L = value, E = e."""
        self.fragment(z, "p_rst", iff, hl=(op << 8) | value, de=e)
        return z.f & 1, z.a, (z.h << 8) | z.l

    def syscall(self, z, number, block=b""):
        at = self.pphys(BLOCK)
        z.phys[at:at + len(block)] = bytes(block)
        self.fragment(z, "p_call", a=number, hl=BLOCK)
        return z.f & 1, z.a, (z.h << 8) | z.l

    # ---- state -------------------------------------------------------------
    def tops(self, z):
        return self.kbytes(z, "_kos_zone_state", 4, 8 * PROCESS_PID + 4)

    def views_pool(self, z):
        return self.kbytes(z, "_kos_views", VIEW_SIZE * VIEW_MAX)

    def acts(self, z):
        return self.kbytes(z, "_kos_acts", ACT_SIZE * ACT_MAX)

    def live_acts(self, z):
        pool = self.acts(z)
        return [tuple(pool[i * 4:i * 4 + 4]) for i in range(ACT_MAX)
                if pool[i * 4] & 7]

    def mapping(self, z):
        return hardware(z), mirror(z), cached(z)

    def kernel_state(self, z):
        return self.mapping(z) + (self.tops(z), self.views_pool(z),
                                  self.acts(z))

    def arm_data_view(self, z, zone_id, entry, pages, index=15, gen=1,
                      pid=PROCESS_PID):
        """A prepared DATA view record, as VIEW_PREPARE leaves it."""
        rec = bytes([gen, pid, zone_id, 0, 0, entry, len(pages)]) + \
            bytes(pages) + bytes(6 - len(pages))
        self.kput(z, "_kos_views", rec, VIEW_SIZE * index)
        return (index << 3) | gen

    def regs(self, z):
        return {name: getattr(z, name) for name in REGS}

    # ---- sequences under injection -----------------------------------------
    def final(self, z):
        """Everything a sequence may leave behind: the registers, the
        mapping, the zone row, both pools and the program's data."""
        regs = tuple(getattr(z, name) for name in
                     REGS + ("a", "f", "h", "l", "pc", "sp", "iff1"))
        data = self.psyms["s__DATA"]
        prog = bytes(z.phys[self.pphys(data):
                            self.pphys(data) + self.psyms["l__DATA"]])
        return regs, self.kernel_state(z), prog

    def reference(self, prepare, **boot):
        """(trace of (hardware, mirror, T, IFF1, SP) per step, final)."""
        z = self.boot(**boot)
        done = prepare(z)
        t0 = z.tstates
        trace = [(hardware(z), mirror(z), 0, z.iff1, z.sp)]
        while not done(z):
            z.step()
            trace.append((hardware(z), mirror(z), z.tstates - t0, z.iff1,
                          z.sp))
            assert len(trace) < 20000
        return trace, self.final(z)

    def nmi_at(self, prepare, k, steps, **boot):
        """An NMI after instruction k: returns (machine, at-NMI mapping,
        took the RT handler, page-0 stub bytes, return address on a RAM
        stack, mapping after the handler)."""
        z = self.boot(**boot)
        done = prepare(z)
        for _ in range(k):
            z.step()
        resume, sp = z.pc, z.sp
        ticks = self.kword(z, "t_rt_count")
        at_nmi = (hardware(z), mirror(z))
        z.nmi_pending = True
        z.step()
        entry = (z.pc, bytes(z.rd(0x66 + i) for i in range(3)),
                 z.mapper.translate(z.sp)[0],
                 z.rd(z.sp) | (z.rd(z.sp + 1) << 8) == resume)
        reached = False
        while not (z.pc == resume and z.sp == sp):
            reached |= z.pc == self.k("t_rt_tick")
            z.step()
        after = (hardware(z), mirror(z))
        tick = self.kword(z, "t_rt_count") == ticks + 1
        for _ in range(steps - k):
            z.step()
        return z, done(z), at_nmi, entry, reached, after, tick

    def irq_at(self, prepare, k, **boot):
        """CTC3's IRQ asserted after instruction k (taken at the next
        unmasked boundary): (machine, done, lowest SP seen)."""
        z = self.boot(**boot)
        done = prepare(z)
        for _ in range(k):
            z.step()
        z.assert_int(CTC3_VECTOR)
        low = z.sp
        count = 0
        while not done(z):
            z.step()
            if z.sp < 0x4000:
                low = min(low, z.sp)
            count += 1
            assert count < 40000
        return z, low
