"""The simulator core's flags against the Z80 silicon table.

One instruction per case, from a stated register and flag state, with the
expected F written out from the silicon definition (S Z H P/V N C, and
bits 3 and 5 for the accumulator ALU group, which copy the result, or the
operand for CP).  Bits 3 and 5 of every other instruction keep their old
value, so those cases start with them clear.

Run with: `python3 -m unittest tests.test_sim_flags`.
"""

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(__file__))

from z80sim import Z80  # noqa: E402

CODE = 0x8000
DATA = 0x9000

S, Z, H, PV, N, C = 0x80, 0x40, 0x10, 0x04, 0x02, 0x01


from cpu_fixture import flat_machine


def machine():
    """A Mk2 board with SRAM under every address."""
    z = flat_machine(bytes(0x10000))
    z.sp = 0xF000
    return z


def run(code, f=0, **regs):
    """Execute one instruction at CODE; return the machine."""
    z = machine()
    for i, byte in enumerate(code):
        z.wr(CODE + i, byte)
    z.pc = CODE
    z.f = f
    mem = regs.pop("mem", {})
    for name, value in regs.items():
        setattr(z, name, value)
    for addr, value in mem.items():
        z.wr(addr, value)
    z.step()
    return z


class TestAccumulatorGroup(unittest.TestCase):
    def test_xor_a_sets_the_zero_result_flags(self):
        for old in (0x00, 0xFF, 0xD7, 0x28):
            z = run([0xAF], f=old, a=0x5A)
            self.assertEqual(z.a, 0)
            self.assertEqual(z.f, Z | PV, "old F %02X" % old)

    def test_and_sets_h(self):
        z = run([0xA7], a=0x80)                     # AND A
        self.assertEqual(z.f, S | H)
        z = run([0xE6, 0x0F], f=C | N, a=0xFF)      # AND 0Fh
        self.assertEqual(z.a, 0x0F)
        self.assertEqual(z.f, H | PV | 0x08)
        z = run([0xA0], a=0xF0, b=0x0F)             # AND B
        self.assertEqual(z.f, Z | H | PV)

    def test_or_and_xor_clear_h_n_c(self):
        z = run([0xEE, 0xFF], f=H | N | C, a=0x0F)  # XOR FFh
        self.assertEqual(z.a, 0xF0)
        self.assertEqual(z.f, S | PV | 0x20)
        z = run([0xB7], f=H | N | C, a=0x00)        # OR A
        self.assertEqual(z.f, Z | PV)

    def test_result_bits_3_and_5(self):
        z = run([0xC6, 0x01], a=0x27)               # ADD A,1 -> 28h
        self.assertEqual(z.a, 0x28)
        self.assertEqual(z.f, 0x28)
        z = run([0xFE, 0x00], a=0x28)               # CP 0 copies the operand
        self.assertEqual(z.f & 0x28, 0x00)
        z = run([0xFE, 0x28], a=0x10)               # CP 28h
        self.assertEqual(z.a, 0x10)
        self.assertEqual(z.f, S | H | N | C | 0x28)

    def test_cp_indexed_matches_cp_immediate(self):
        z = run([0xDD, 0xBE, 0x00], a=0x10, ix=DATA, mem={DATA: 0x28})
        self.assertEqual(z.f, S | H | N | C | 0x28)
        z = run([0xDD, 0xBE, 0x00], a=0x80, ix=DATA, mem={DATA: 0x01})
        self.assertEqual(z.f, H | PV | N | 0x00)     # 7Fh: overflow

    def test_add_overflow_and_half_carry(self):
        z = run([0xC6, 0x01], a=0x7F)
        self.assertEqual(z.f, S | H | PV)


class TestAccumulatorFlagOps(unittest.TestCase):
    def test_rotates_reset_h_and_n(self):
        z = run([0x07], f=0xD6, a=0x81)             # RLCA
        self.assertEqual((z.a, z.f), (0x03, 0xC5))
        z = run([0x1F], f=0xD6, a=0x01)             # RRA
        self.assertEqual((z.a, z.f), (0x00, 0xC5))

    def test_cpl_scf_ccf(self):
        self.assertEqual(run([0x2F], f=0x01, a=0x0F).f, H | N | C)
        self.assertEqual(run([0x37], f=H | N | S).f, S | C)
        self.assertEqual(run([0x3F], f=C | N).f, H)
        self.assertEqual(run([0x3F], f=S).f, S | C)


class TestSixteenBit(unittest.TestCase):
    def test_add_hl_h_is_the_carry_out_of_bit_11(self):
        z = run([0x09], f=0xC6, h=0x0F, l=0xFF, b=0, c=1)
        self.assertEqual((z.h, z.l), (0x10, 0x00))
        self.assertEqual(z.f, S | Z | PV | H)
        z = run([0x09], f=N, h=0xFF, l=0xFF, b=0, c=1)
        self.assertEqual(z.f, H | C)

    def test_add_hl_sp_and_add_ix(self):
        z = run([0x39], f=N, h=0x0F, l=0xFF, sp=0x0001)
        self.assertEqual(z.f, H)
        z = run([0xDD, 0x09], f=N, ix=0x8000, b=0x80, c=0)
        self.assertEqual((z.ix, z.f), (0x0000, C))
        z = run([0xFD, 0x29], f=0, iy=0x0800)       # ADD IY,IY
        self.assertEqual((z.iy, z.f), (0x1000, H))

    def test_adc_hl(self):
        z = run([0xED, 0x4A], f=C, h=0x7F, l=0xFF, b=0, c=0)
        self.assertEqual((z.h, z.l), (0x80, 0x00))
        self.assertEqual(z.f, S | H | PV)
        z = run([0xED, 0x4A], f=0, h=0xFF, l=0xFF, b=0, c=1)
        self.assertEqual((z.h, z.l), (0, 0))
        self.assertEqual(z.f, Z | H | C)

    def test_sbc_hl(self):
        z = run([0xED, 0x52], f=0, h=0x80, l=0x00, d=0, e=1)
        self.assertEqual((z.h, z.l), (0x7F, 0xFF))
        self.assertEqual(z.f, H | PV | N)
        z = run([0xED, 0x62], f=C, h=0x12, l=0x34)  # SBC HL,HL with carry
        self.assertEqual((z.h, z.l), (0xFF, 0xFF))
        self.assertEqual(z.f, S | H | N | C)
        z = run([0xED, 0x62], f=0, h=0x12, l=0x34)
        self.assertEqual(z.f, Z | N)


class TestEdPage(unittest.TestCase):
    def test_ld_a_i_and_ld_a_r(self):
        z = run([0xED, 0x57], f=H | N | C, i=0x80, iff2=1)
        self.assertEqual((z.a, z.f), (0x80, S | PV | C))
        z = run([0xED, 0x57], f=S | H | N, i=0x00, iff2=0)
        self.assertEqual((z.a, z.f), (0x00, Z))
        z = run([0xED, 0x5F], f=H | N | C, iff2=1)
        self.assertEqual(z.f & ~Z & ~S, PV | C)

    def test_in_r_c(self):
        z = machine()
        z.bc = 0x0020  # peripheral I/O, outside the write-only DAT ports
        z.io_in = lambda port: 0x81
        for i, byte in enumerate([0xED, 0x78]):
            z.wr(CODE + i, byte)
        z.pc, z.f = CODE, H | N | C
        z.step()
        self.assertEqual((z.a, z.f), (0x81, S | PV | C))

    def test_ldir_clears_h_pv_n_and_keeps_s_z_c(self):
        z = run([0xED, 0xB0], f=0xD7, h=DATA >> 8, l=0, d=0xA0, e=0,
                b=0, c=2, mem={DATA: 7, DATA + 1: 9})
        self.assertEqual((z.rd(0xA000), z.rd(0xA001)), (7, 9))
        self.assertEqual(z.f, S | Z | C)

    def test_cpir_s_and_h(self):
        z = run([0xED, 0xB1], f=C, a=0x10, h=DATA >> 8, l=0, b=0, c=1,
                mem={DATA: 0x28})
        self.assertEqual((z.b, z.c), (0, 0))
        self.assertEqual(z.f, S | H | N | C)
        z = run([0xED, 0xB1], f=0, a=0x10, h=DATA >> 8, l=0, b=0, c=2,
                mem={DATA: 0x10})
        self.assertEqual(z.f, Z | PV | N)


class TestCbPage(unittest.TestCase):
    def test_rotates_and_shifts_set_s_z_pv_and_reset_h_n(self):
        z = run([0xCB, 0x00], f=H | N, b=0x81)      # RLC B
        self.assertEqual((z.b, z.f), (0x03, PV | C))
        z = run([0xCB, 0x30], f=H | N, b=0x80)      # SLL B
        self.assertEqual((z.b, z.f), (0x01, C))
        z = run([0xCB, 0x38], f=H | N, b=0x81)      # SRL B
        self.assertEqual((z.b, z.f), (0x40, C))
        z = run([0xCB, 0x30], f=H | N, b=0x7F)      # SLL B -> FFh
        self.assertEqual((z.b, z.f), (0xFF, S | PV))

    def test_bit(self):
        z = run([0xCB, 0x78], f=C, b=0x80)          # BIT 7,B set
        self.assertEqual(z.f, S | H | C)
        z = run([0xCB, 0x40], f=C | N, b=0xFE)      # BIT 0,B clear
        self.assertEqual(z.f, Z | PV | H | C)

    def test_indexed_cb(self):
        z = run([0xDD, 0xCB, 0x00, 0x06], f=H | N, ix=DATA,
                mem={DATA: 0x81})
        self.assertEqual((z.rd(DATA), z.f), (0x03, PV | C))
        z = run([0xDD, 0xCB, 0x00, 0x46], f=N, ix=DATA, mem={DATA: 0x01})
        self.assertEqual(z.f, H)


if __name__ == "__main__":
    unittest.main()
