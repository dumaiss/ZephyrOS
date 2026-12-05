"""Opcode unit tests of the Z80 assembly Z-machine core.

Each case is a synthetic V3 story (tests/zvm/zvmcase.py) run through the
same call script by libzvm's C core on the host (the oracle) and by the
assembly core in the Z80 simulator; the result streams (status, error,
PC, fault address and opcode, previous address, memory, output, the
inspection calls) and the internal state (evaluation stack, frames,
locals, random state, pending input) must be equal.

Run with: python3 -m unittest tests.test_zvm_ops -v
"""
import shutil
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "zvm"))
from zvmcase import *  # noqa: E402,F401,F403
import zvmcase as Z  # noqa: E402

EDGES = (0, 1, 2, 0x7FFF, 0x8000, 0x8001, 0xFFFE, 0xFFFF)
CODE = 0x0900


def describe(a, b):
    """The fields of two records that differ."""
    if a[0] != b[0] or len(a) != len(b):
        return "oracle %r, target %r" % (a[:7], b[:7])
    out = []
    for k, (x, y) in enumerate(zip(a, b)):
        if x == y:
            continue
        if isinstance(x, tuple):
            diffs = [(i, x[i], y[i]) for i in range(min(len(x), len(y))) if x[i] != y[i]]
            out.append("%s[%d] memory: %s" % (a[0], k, ", ".join(
                "%04Xh=%d/%d" % (i // 2, p, q) for i, p, q in diffs[:8])))
        else:
            out.append("%s[%d]: oracle %r, target %r" % (a[0], k, x, y))
    return "; ".join(out)


def story(size=4096, **kw):
    st = Z.Story(size=size, **kw)
    st.start(CODE)
    return st


class Core(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for tool in ("sdcc", "sdasz80", "sdldz80", "cc"):
            if not shutil.which(tool):
                raise unittest.SkipTest("%s not found" % tool)
        if not (Z.LIBZVM / "src/z80/zcore.asm").is_file():
            raise AssertionError("libzvm not found: %s" % Z.LIBZVM)
        cls.tmp = tempfile.mkdtemp(prefix="zvm-ops-")
        cls.oracle = Z.build_oracle(cls.tmp)
        cls.target = Z.Target(cls.tmp)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def check(self, st, script, dump=None, resident=0):
        """Run both cores; the result streams must be equal.  `resident`:
        the target's resident area holds the story's first bytes."""
        data = st.bytes() if hasattr(st, "bytes") else st
        sc = script.bytes() if hasattr(script, "bytes") else script
        want = Z.run_oracle(self.oracle, data, sc, self.tmp)
        run = Z.Run(self.target, data, sc, limit=20_000_000, resident=resident)
        self.assertEqual(run.acts, [], "an activation is left")
        if run.records != want:
            for k, (a, b) in enumerate(zip(want, run.records)):
                if a != b:
                    self.fail("record %d differs: %s" % (k, describe(a, b)))
            self.fail("record counts differ: oracle %d, target %d" %
                      (len(want), len(run.records)))
        return run, want

    def flat(self, st, *, n=None, extra=None, budget=50):
        """The usual script: flat init, output, run to the end, dump."""
        sc = Z.Script().init(len(st.m)).output().status()
        if extra:
            extra(sc)
        sc.until(budget).dump(n if n is not None else st.static).internal()
        return self.check(st, sc)

    def last_run(self, want):
        return [r for r in want if r[0] == "U"][-1][1]


class TestArithmetic(Core):
    def test_add_sub_mul_div_mod_edges(self):
        for op in (ADD, SUB, MUL, DIV, MOD):
            st = story()
            a = Z.Asm(st, CODE)
            k = 0
            for x in EDGES:
                for y in EDGES:
                    if op in (DIV, MOD) and y == 0:
                        continue
                    a.op2(op, lg(x), lg(y), store=0x10 + k)
                    k += 1
            a.op0(QUIT)
            with self.subTest(op=op):
                self.flat(st)

    def test_divide_by_zero_faults(self):
        for op in (DIV, MOD):
            st = story()
            Z.Asm(st, CODE).op2(op, s(5), s(0), store=0x10).op0(QUIT)
            with self.subTest(op=op):
                _, want = self.flat(st)
                self.assertEqual(self.last_run(want), FAULT)

    def test_bitwise_and_not(self):
        st = story()
        a = Z.Asm(st, CODE)
        k = 0
        for x in EDGES[:5]:
            for y in EDGES[3:]:
                a.op2(OR, lg(x), lg(y), store=0x10 + k)
                a.op2(AND, lg(x), lg(y), store=0x11 + k)
                k += 2
            a.op1(NOT, lg(x), store=0x10 + k)
            k += 1
        a.op0(QUIT)
        self.flat(st)


def compare_routine(a, op, operands):
    """A routine returning 1 if the branch is taken."""
    p = a.routine([0, 0, 0, 0])
    if op == JZ:
        a.op1(JZ, v(1), branch=(True, 1))
    elif op == "je_var":
        a.var(JE, [v(k) for k in range(1, operands + 1)], branch=(True, 1), two=True)
    elif op == TEST:
        a.op2(TEST, v(1), v(2), branch=(True, 1))
    else:
        a.op2(op, v(1), v(2), branch=(True, 1))
    a.op0(RFALSE)
    return p


class TestCompare(Core):
    def test_conditions_on_signed_edges(self):
        for op in (JE, JL, JG, TEST, JZ):
            st = story()
            a = Z.Asm(st, 0x600)
            r = compare_routine(a, op, 2)
            a.at = CODE
            k = 0
            for x in EDGES:
                for y in EDGES:
                    a.var(CALL, [lg(r), lg(x), lg(y)], store=0x10 + k)
                    k += 1
            a.op0(QUIT)
            with self.subTest(op=op):
                self.flat(st)

    def test_je_with_three_and_four_operands(self):
        st = story()
        a = Z.Asm(st, 0x600)
        r3 = compare_routine(a, "je_var", 3)
        r4 = compare_routine(a, "je_var", 4)
        a.at = CODE
        k = 0
        for vals in ((1, 2, 1), (1, 2, 3), (5, 5, 0), (7, 1, 2, 7), (7, 1, 2, 3), (0, 0, 0, 0)):
            r = r3 if len(vals) == 3 else r4
            a.var(CALL, [lg(r)] + [lg(x) for x in vals], store=0x10 + k)
            k += 1
        a.op0(QUIT)
        self.flat(st)

    def test_je_operand_counts(self):
        for n in (0, 1):
            st = story()
            Z.Asm(st, CODE).var(JE, [s(1)] * n, branch=(True, 1), two=True).op0(QUIT)
            with self.subTest(n=n):
                _, want = self.flat(st)
                self.assertEqual(self.last_run(want), FAULT)

    def test_two_operand_counts_in_the_variable_form(self):
        for n in (1, 3):
            st = story()
            Z.Asm(st, CODE).var(ADD, [s(1)] * n, store=0x10, two=True).op0(QUIT)
            with self.subTest(n=n):
                self.flat(st)


class TestOperands(Core):
    def test_every_operand_kind(self):
        st = story()
        st.glob(0, 0x1234)
        st.glob(200, 0x4321)
        a = Z.Asm(st, 0x600)
        r = a.routine([0x1111, 0x2222])
        a.var(PUSH, [lg(0x7777)])
        for first in (s(3), lg(0x8001), v(0), v(1), v(2), v(0x10), v(0xD8)):
            for second in (s(9), lg(0x0102), v(1), v(0x10)):
                if first == v(0):
                    a.var(PUSH, [lg(0x7777)])
                a.op2(ADD, first, second, store=0)
        a.op1(RET, v(0))
        a.at = CODE
        a.var(CALL, [lg(r), lg(0xAAAA)], store=0x11)
        a.op0(QUIT)
        self.flat(st)

    def test_indirect_rule(self):
        st = story()
        st.glob(5, 100)
        a = Z.Asm(st, 0x600)
        r = a.routine([10, 20])
        a.var(PUSH, [s(7)])
        a.var(PUSH, [s(2)])
        a.op1(INC, v(1))                       # variable operand: the raw number 1
        a.op1(INC, s(1))                       # small operand: variable 1 too
        a.op1(DEC, s(0x15))                    # global 5
        a.op1(INC, s(0))                       # top of stack, in place
        a.op1(LOAD, s(2), store=0x16)
        a.op1(LOAD, s(0), store=0x17)          # peek
        a.op2(STORE, s(0), s(99))              # replace top
        a.op2(STORE, v(1), s(0x33))            # the raw number 1 again: local 1
        a.op1(RET, v(0))
        a.at = CODE
        a.var(CALL, [lg(r)], store=0x18)
        a.op0(QUIT)
        self.flat(st)

    def test_inc_chk_dec_chk(self):
        st = story()
        st.glob(1, 0x7FFF)
        a = Z.Asm(st, 0x600)
        r = a.routine([5])
        a.op2(DEC_CHK, s(1), s(5), branch=(True, 1))
        a.op2(INC_CHK, s(0x11), lg(0x8000), branch=(False, 0))
        a.op2(DEC_CHK, s(1), s(4), branch=(True, 1))
        a.op0(RFALSE)
        a.at = CODE
        a.var(CALL, [lg(r)], store=0x12)
        a.var(CALL, [lg(r)], store=0x13)
        a.op0(QUIT)
        self.flat(st)

    def test_pull_and_pop(self):
        st = story()
        a = Z.Asm(st, 0x600)
        r = a.routine([1, 2])
        a.var(PUSH, [s(11)])
        a.var(PUSH, [s(12)])
        a.var(PUSH, [s(13)])
        a.var(PULL, [s(1)])
        a.var(PULL, [s(0x10)])
        a.op0(POP)
        a.var(PUSH, [s(14)])
        a.var(PUSH, [s(15)])
        a.var(PULL, [s(0)])                      # into variable 0: replaces the top
        a.op0(RET_POPPED)
        a.at = CODE
        a.var(CALL, [lg(r)], store=0x11)
        a.op0(QUIT)
        self.flat(st)


    def test_variable_form_slot_counts(self):
        st = story()
        st.glob(0, 0x0100)
        st.glob(1, 0x8002)
        a = Z.Asm(st, 0x600)
        r = a.routine([5, 6, 7])
        a.op2(ADD, v(1), v(2), store=0)
        a.op2(ADD, v(0), v(3), store=0)
        a.op1(RET, v(0))
        a.at = CODE
        a.op2(STORE, s(0x12), lg(r))
        a.var(PUSH, [lg(0x4444)])
        a.var(CALL, [lg(r)], store=0x13)                           # one operand
        a.var(CALL, [v(0x12), v(0)], store=0x14)                   # two: variable, stack
        a.var(CALL, [lg(r), s(7), v(0x10)], store=0x15)            # three
        a.var(CALL, [v(0x12), v(0x11), lg(0x1234), s(9)], store=0x16)
        a.var(CALL, [lg(r), lg(0x0102), v(0x13), v(0x14)], store=0x17)
        a.var(STOREW, [lg(0x700), s(1), v(0x16)])
        a.op0(QUIT)
        self.flat(st)

    def test_pull_takes_a_variable_operand_raw(self):
        st = story()
        a = Z.Asm(st, 0x600)
        r = a.routine([1, 2])
        a.var(PUSH, [s(21)])
        a.var(PUSH, [s(22)])
        a.var(PUSH, [s(23)])
        a.var(PULL, [v(2)])                      # into local 2
        a.var(PULL, [v(0)])                      # into the stack: replaces the top
        a.op2(ADD, v(2), v(0), store=0x10)
        a.op1(RET, v(0))
        a.at = CODE
        a.var(CALL, [lg(r)], store=0x11)
        a.op0(QUIT)
        self.flat(st)


class TestErrors(Core):
    def expect_fault(self, build, error=None):
        st = story()
        a = Z.Asm(st, 0x600)
        build(a)
        _, want = self.flat(st)
        self.assertEqual(self.last_run(want), FAULT)
        if error is not None:
            d = [r for r in want if r[0] == "D"][-1]
            self.assertEqual(d[2], error)
        return want

    def test_stack_overflow_at_129(self):
        def build(a):
            a.at = CODE
            for k in range(129):
                a.var(PUSH, [s(k)])
            a.op0(QUIT)
        self.expect_fault(build, ESTACK)

    def test_underflow_at_a_frame_base(self):
        def build(a):
            r = a.routine([])
            a.op2(ADD, v(0), s(1), store=0x10)
            a.op0(RTRUE)
            a.at = CODE
            a.var(PUSH, [s(1)])
            a.var(CALL, [lg(r)], store=0x10)
            a.op0(QUIT)
        self.expect_fault(build, ESTACK)

    def test_sixteen_frames(self):
        def build(a):
            r = a.routine([])
            a.var(CALL, [lg(r)], store=0)
            a.op0(RTRUE)
            a.at = CODE
            a.var(CALL, [lg(r)], store=0x10)
            a.op0(QUIT)
        self.expect_fault(build, EFRAME)

    def test_local_beyond_the_count(self):
        for case in ("read", "write", "inc"):
            def build(a, case=case):
                r = a.routine([1])
                if case == "read":
                    a.op2(ADD, v(2), s(1), store=0x10)
                elif case == "write":
                    a.op2(ADD, s(1), s(1), store=3)
                else:
                    a.op1(INC, s(4))
                a.op0(RTRUE)
                a.at = CODE
                a.var(CALL, [lg(r)], store=0x10)
                a.op0(QUIT)
            with self.subTest(case=case):
                self.expect_fault(build, EINVAL)

    def test_local_beyond_the_count_on_each_decode_path(self):
        cases = {
            "long first": lambda a, r: a.op2(ADD, v(2), s(1), store=0x10),
            "long second": lambda a, r: a.op2(SUB, s(1), v(2), store=0x10),
            "short": lambda a, r: a.op1(JZ, v(2), branch=(True, 1)),
            "var slot 0": lambda a, r: a.var(PRINT_NUM, [v(2)]),
            "var slot 1": lambda a, r: a.var(STOREW, [lg(0x700), v(2), s(1)]),
            "var slot 2": lambda a, r: a.var(STOREB, [lg(0x700), s(1), v(2)]),
            "var slot 3": lambda a, r: a.var(CALL, [lg(r), s(1), s(2), v(2)], store=0x10),
            "pull": lambda a, r: a.var(PULL, [v(2)]),
        }
        for name, op in cases.items():
            def build(a, op=op):
                r = a.routine([1])
                a.var(PUSH, [s(1)])
                op(a, r)
                a.op0(RTRUE)
                a.at = CODE
                a.var(CALL, [lg(r)], store=0x10)
                a.op0(QUIT)
            with self.subTest(path=name):
                self.expect_fault(build, EINVAL if name != "pull" else None)

    def test_bad_pair_after_an_omitted_operand(self):
        for types in (0xCF, 0x3B, 0x0E):        # 11 at slot 0, 1, 2; a later pair is not
            def build(a, types=types):
                a.at = CODE
                a.var(STOREW, [lg(0x700), s(1), s(2)], types=types)
                a.op0(QUIT)
            with self.subTest(types=hex(types)):
                self.expect_fault(build, EINVAL)

    def test_long_form_faults_and_yields_report_its_opcode(self):
        st = story()
        a = Z.Asm(st, CODE)
        a.var(PUSH, [s(1)])
        a.op2(ADD, s(1), s(2), store=0x10)       # a long instruction after a VAR one
        a.var(PUSH, [s(0)])
        a.op2(DIV, s(1), v(0), store=0x10)       # divide by zero
        a.op0(QUIT)
        sc = (Z.Script().init(len(st.m)).run(1).dump().run(1).dump()
              .run(1).dump().until(10).dump().internal())
        _, want = self.check(st, sc)
        self.assertEqual([r[5] for r in want if r[0] == "D"], [PUSH + 224, ADD, PUSH + 224, DIV])
        st = story()
        a = Z.Asm(st, CODE)
        a.var(PUSH, [s(1)])
        a.op2(MUL, v(5), s(2), store=0x10)       # no local 5 at the root
        a.op0(QUIT)
        _, want = self.flat(st)
        self.assertEqual([r for r in want if r[0] == "D"][-1][2:6:3], (EINVAL, MUL))

    def test_malformed_types_byte(self):
        for types in (0x5D, 0x7F, 0xF5, 0xD7, 0x37):
            def build(a, types=types):
                a.at = CODE
                a.var(ADD, [s(1), s(2)], store=0x10, two=True, types=types)
                a.op0(QUIT)
            with self.subTest(types=hex(types)):
                self.expect_fault(build)

    def test_unsupported_and_invalid_opcodes(self):
        for raw in [0x00, 0x1A, 0x1B, 0x1F, 0xB7, 0xBE, 0xBF] + list(range(0xEA, 0x100)):
            def build(a, raw=raw):
                a.at = CODE
                if raw < 0x80:
                    a.byte(raw, 1, 2)
                elif raw < 0xC0:
                    a.byte(raw)
                else:
                    a.byte(raw, 0x5F, 1, 2)
                a.op0(QUIT)
            with self.subTest(raw=hex(raw)):
                self.expect_fault(build)

    def test_ret_at_the_root_and_restart(self):
        for build in (lambda a: a.op0(RTRUE), lambda a: a.op1(RET, s(3)),
                      lambda a: a.op1(JZ, s(0), branch=(True, 1)),
                      lambda a: a.op0(PRINT_RET, text="x"),
                      lambda a: a.op0(RESTART), lambda a: a.op0(RET_POPPED)):
            def full(a, build=build):
                a.at = CODE
                build(a)
            self.expect_fault(full)

    def test_store_errors_report_the_store_byte(self):
        st = story(static=0x0200, globals_at=0x0100)
        a = Z.Asm(st, CODE)
        a.op2(ADD, s(1), s(1), store=0xFF)       # global 239: past the static base
        a.op0(QUIT)
        self.flat(st)
        st = story(static=0x01E0, globals_at=0x0100)
        a = Z.Asm(st, CODE)
        a.op2(ADD, s(1), s(1), store=0x7F)       # global 111: 01DEh, its low byte static
        a.op0(QUIT)
        self.flat(st)

    def test_operand_counts_of_var_opcodes(self):
        for num, n in ((CALL, 0), (STOREW, 2), (STOREB, 4), (PUT_PROP, 1), (SREAD, 3),
                       (PRINT_CHAR, 2), (PRINT_NUM, 0), (RANDOM, 2), (PUSH, 0), (PULL, 2)):
            def build(a, num=num, n=n):
                a.at = CODE
                store = 0x10 if num in (CALL, RANDOM) else None
                a.var(num, [s(1)] * n, store=store)
                a.op0(QUIT)
            with self.subTest(num=num, n=n):
                self.expect_fault(build, EINVAL)


class TestBranches(Core):
    def test_forms_senses_and_backward(self):
        st = story()
        a = Z.Asm(st, CODE)
        a.op2(STORE, s(0x10), s(3))
        a.label("loop")
        a.op2(INC_CHK, s(0x11), s(40), branch=(True, "out"))
        a.op1(JZ, s(1), branch=(True, "never", True))
        a.op1(JZ, s(0), branch=(False, "never"))
        a.op2(JE, s(1), s(1), branch=(True, "short", True))
        a.label("never")
        a.op0(QUIT)
        a.label("short")
        a.op2(DEC_CHK, s(0x10), s(0), branch=(False, "loop"))
        a.op1(JUMP, lg(2))
        a.op1(JUMP, lg((a.labels["loop"] - (a.here() + 3) + 2) & 0xFFFF))
        a.label("out")
        a.op0(QUIT)
        a.resolve()
        self.flat(st)

    def test_jump_negative_faults(self):
        st = story()
        Z.Asm(st, CODE).op1(JUMP, lg(0x10000 - 0x0A00)).op0(QUIT)
        _, want = self.flat(st)
        self.assertEqual(self.last_run(want), FAULT)

    def test_jump_by_minus_32768_faults_at_the_jump(self):
        st = story(size=0x6000)
        Z.Asm(st, CODE).op1(JUMP, lg(0x8000)).op0(QUIT)
        _, want = self.flat(st)
        self.assertEqual(self.last_run(want), FAULT)
        self.assertEqual([r for r in want if r[0] == "D"][-1][3], CODE + 3)

    def test_branch_negative_and_past_the_end(self):
        st = story()
        Z.Asm(st, CODE).op1(JZ, s(0), branch=(True, 0x2000)).op0(QUIT)
        self.flat(st)
        st = story()
        Z.Asm(st, CODE).op1(JZ, s(0), branch=(True, 0x1FF0)).op0(QUIT)
        self.flat(st)

    def test_save_restore_verify(self):
        st = story()
        a = Z.Asm(st, CODE)
        a.op0(SAVE, branch=(True, 1))
        a.op0(RESTORE, branch=(True, 1))
        a.op0(VERIFY, branch=(False, "bad"))
        a.op2(ADD, s(1), s(0), store=0x10)
        a.label("bad")
        a.op0(QUIT)
        a.resolve()
        st.checksum()
        self.flat(st)
        st.set16(0x1C, 0x1234)
        self.flat(st)

    def test_across_a_region(self):
        st = story(size=0x4000)
        a = Z.Asm(st, CODE)
        a.op1(JUMP, lg(0x2000 - 0x0900))
        a.at = 0x1FFE
        a.op2(ADD, s(1), s(2), store=0x10)      # straddles 2000h
        a.op1(JZ, s(0), branch=(True, "back"))
        a.op0(QUIT)
        a.at = 0x0A00
        a.label("back")
        a.op2(ADD, s(5), s(2), store=0x11)
        a.op0(QUIT)
        a.at = 0x2001
        a.resolve()
        self.flat(st)
        self.check(st, Z.Script().memory(len(st.m)).output().until(50).dump(st.static).internal())


class TestCalls(Core):
    def test_defaults_arguments_and_packed_zero(self):
        st = story()
        a = Z.Asm(st, 0x600)
        r0 = a.routine([])
        a.op0(RTRUE)
        r3 = a.routine([0x1111, 0x2222, 0x3333])
        a.op2(ADD, v(1), v(2), store=0)
        a.op2(ADD, v(0), v(3), store=0)
        a.op1(RET, v(0))
        r15 = a.routine(list(range(100, 115)))
        a.op2(ADD, v(15), v(1), store=0)
        a.op1(RET, v(0))
        a.at = CODE
        a.var(CALL, [lg(0)], store=0x10)
        a.var(CALL, [lg(r0)], store=0x11)
        a.var(CALL, [lg(r3)], store=0x12)
        a.var(CALL, [lg(r3), s(1)], store=0x13)
        a.var(CALL, [lg(r3), s(1), s(2), s(3)], store=0x14)
        a.var(CALL, [lg(r15), s(9)], store=0x15)
        a.op1(CALL_1S, lg(r0), store=0x16)
        a.op2(CALL_2S, lg(r3), s(4), store=0x17)
        a.var(CALL, [lg(r3)], store=0)
        a.op0(QUIT)
        self.flat(st)

    def test_call_errors(self):
        for header in (16, 0x80):
            st = story()
            st.m[0x600] = header
            Z.Asm(st, CODE).var(CALL, [lg(0x300)], store=0x10).op0(QUIT)
            with self.subTest(header=header):
                self.flat(st)
        st = story()
        st.m[0xFFE] = 3
        Z.Asm(st, CODE).var(CALL, [lg(0x7FF)], store=0x10).op0(QUIT)
        self.flat(st)
        st = story()
        Z.Asm(st, CODE).var(CALL, [lg(0x900)], store=0x10).op0(QUIT)
        self.flat(st)

    def test_nested_frames_and_internal_state(self):
        st = story()
        a = Z.Asm(st, 0x600)
        inner = a.routine([7, 8])
        a.var(PUSH, [s(1)])
        a.op1(RET, lg(0xBEEF))
        outer = a.routine([1, 2, 3])
        a.var(PUSH, [s(9)])
        a.var(CALL, [lg(inner), s(5)], store=2)
        a.op2(ADD, v(0), v(2), store=0x10)
        a.op1(RET, v(1))
        a.at = CODE
        a.var(PUSH, [s(42)])
        a.var(CALL, [lg(outer), lg(0x1234)], store=0x11)
        a.op0(QUIT)
        self.flat(st)


class TestMemory(Core):
    def test_loads_and_stores(self):
        st = story()
        a = Z.Asm(st, CODE)
        a.op2(LOADW, lg(0x0040), s(1), store=0x10)
        a.op2(LOADB, lg(0x0040), s(3), store=0x11)
        a.var(STOREW, [lg(0x0200), s(2), lg(0xA1B2)])
        a.var(STOREB, [lg(0x0210), s(1), lg(0x1C3)])
        a.op2(LOADW, lg(0x0200), s(2), store=0x12)
        a.op2(LOADW, lg(0x07FF), s(0), store=0x13)     # word straddles static memory
        a.var(STOREW, [lg(0x07FE), s(0), s(1)])        # last word below static
        a.op0(QUIT)
        self.flat(st)

    def test_write_and_bounds_errors(self):
        for build in (lambda a: a.var(STOREB, [lg(0x0800), s(0), s(1)]),
                      lambda a: a.var(STOREW, [lg(0x07FF), s(0), s(1)]),
                      lambda a: a.var(STOREB, [lg(0xF000), s(0), s(1)]),
                      lambda a: a.op2(LOADB, lg(0x1000), s(0), store=0x10),
                      lambda a: a.op2(LOADW, lg(0x0FFF), s(0), store=0x10),
                      lambda a: a.op2(LOADW, lg(0xFFFF), s(0), store=0x10),
                      lambda a: a.op2(LOADW, lg(0xFFFE), s(1), store=0x10)):
            st = story()
            a = Z.Asm(st, CODE)
            build(a)
            a.op0(QUIT)
            self.flat(st)

    def test_inspection_calls(self):
        st = story()
        st.glob(0, 0x00B4)
        st.glob(239, 0x1234)
        sc = (Z.Script().read(0).read(0xFFF).read(0x1000).read(0x100000)
              .word(0x0C).word(0xFFF).init(len(st.m)).read(0).read(0xFFF).read(0x1000)
              .read(0x1000000).word(0x0C).word(0xFFF).word(0x1000).write(0x7FF, 9)
              .write(0x800, 9).write(0x1000, 9).glob(0).glob(239).glob(240).room()
              .push(1).push(2).pop().pop().pop().seed(0).seed(7).checksum(0)
              .reset().dump(64).internal().release().read(0).glob(0).push(1).pop()
              .dump(0).reset().links(1).attr(1, 1).prop(1, 1).links(0))
        self.check(st, sc)

    def test_reset_keeps_story_bytes(self):
        st = story()
        a = Z.Asm(st, CODE)
        a.var(STOREB, [lg(0x0300), s(0), s(9)])
        a.var(PUSH, [s(1)])
        a.var(SREAD, [lg(0x0400), lg(0x0440)])
        a.op0(QUIT)
        st.m[0x400] = 10
        st.m[0x440] = 4
        sc = (Z.Script().init(len(st.m)).output().until(50).dump(0x500).internal()
              .reset().dump(0x500).internal().until(50).dump(0x500))
        self.check(st, sc)


class TestText(Core):
    def test_alphabets_shifts_and_escape(self):
        st = story()
        a = Z.Asm(st, CODE)
        a.op0(PRINT, text="lower UPPER 0123456789.,!?_#'\"/\\-:() end\nline")
        a.op0(PRINT, text="\x7f\x01@[")        # escapes: 7Fh (to '?'), 01h, '@', '['
        a.op0(PRINT, text=Z.zwords([5, 6, 31, 31]))    # escape truncated to 8 bits
        a.op0(PRINT, text=Z.zwords([4, 4, 6, 5, 5, 8, 4, 5, 7, 0]))
        a.op0(PRINT_RET, text="ret")
        self.flat(st)

    def test_abbreviations_and_depth(self):
        st = story()
        # abbreviation table at 0040h: 96 entries
        strings = {0: "the ", 1: "abc", 2: Z.zwords([1, 0]), 3: Z.zwords([1, 2]),
                   4: Z.zwords([1, 3]), 5: Z.zwords([1, 4]), 6: Z.zwords([1, 5])}
        at = 0x0500
        for k, text in strings.items():
            data = Z.ztext(text) if isinstance(text, str) else text
            st.set16(0x40 + 2 * k, at // 2)
            st.put(at, data)
            at += len(data) + (len(data) & 1)
        st.set16(0x40 + 64 + 2 * 1, 0x0500 // 2)      # table 2, entry 1
        st.set16(0x40 + 128 + 2 * 31, 0x0500 // 2)    # table 3, entry 31
        cases = ([2, 0, 6, 2, 1, 7], [3, 1, 3, 31, 0], [1, 2], [1, 4], [1, 5], [1, 6],
                 [6, 1])
        for zc in cases:
            st2 = Z.Story(size=4096)
            st2.m[:] = st.m
            st2.start(CODE)
            Z.Asm(st2, CODE).op0(PRINT, text=Z.zwords(zc)).op0(QUIT)
            with self.subTest(z=zc):
                self.flat(st2)

    def test_split_final_word(self):
        for zc in ([1], [5, 6], [5, 6, 1], [1, 2, 3, 1]):
            st = story()
            # word with the end bit, no padding: the abbreviation index is missing
            words = bytearray(Z.zwords(zc, pad=0))
            st.put(0x500, words)
            st.set16(0x40, 0x0600 // 2)
            st.put(0x600, Z.ztext("ab"))
            Z.Asm(st, CODE).op1(PRINT_PADDR, lg(0x500 // 2)).op0(QUIT)
            with self.subTest(z=zc):
                self.flat(st)

    def test_print_forms_and_numbers(self):
        st = story()
        st.put(0x500, Z.ztext("at five hundred"))
        a = Z.Asm(st, CODE)
        a.op1(PRINT_ADDR, lg(0x500))
        a.op1(PRINT_PADDR, lg(0x280))
        a.op0(NEW_LINE)
        for ch in (65, 13, 10, 0, 31, 32, 126, 127, 200, 0x141):
            a.var(PRINT_CHAR, [lg(ch)])
        for n in (0, 1, 9, 10, 12345, 32767, 0x8000, 0xFFFF, 0xFF85):
            a.var(PRINT_NUM, [lg(n)])
        a.op1(PRINT_ADDR, lg(0x0FFE))
        a.op0(QUIT)
        self.flat(st)

    def test_string_across_a_region(self):
        st = story(size=0x4000)
        text = "a long string that crosses the region edge at two thousand"
        data = Z.ztext(text)
        at = 0x2000 - 20
        st.put(at, data)
        a = Z.Asm(st, CODE)
        a.op1(PRINT_ADDR, lg(at))
        a.op1(JUMP, lg(0x1FF0 - CODE - 3 + 2))
        a.at = 0x1FF0
        a.op0(PRINT, text=text)
        a.op0(QUIT)
        self.flat(st)
        self.check(st, Z.Script().memory(len(st.m)).output().until(50).dump(0x800))


def object_story():
    st = story()
    props = 0x0500
    entries = []
    names = ("room", "box", "ball", "lamp", "cup", "self")
    tables = []
    for k, name in enumerate(names):
        tables.append(props)
        props = st.properties(props, name, [(31, b"\x01"), (18, b"\x12\x34"),
                                            (9, b"abcdef"), (2, bytes([k]))])
    tables.append(props)
    props = st.properties(props, "", [])
    tree = [(0x80000001, 0, 0, 2, tables[0]), (0x40000000, 1, 3, 0, tables[1]),
            (0x00010000, 1, 4, 0, tables[2]), (0, 1, 0, 0, tables[3]),
            (0xFFFFFFFF, 0, 0, 0, tables[4]), (0, 0, 0, 0, tables[5]),
            (0, 0, 0, 0, tables[6])]
    st.objects(tree, defaults=[0x100 + k for k in range(31)])
    return st


def paged_objects(build):
    """object_story with its code in the second region: every data access
    moves the window away from the PC's region."""
    st = object_story()
    big = Z.Story(size=0x4000)
    big.m[:0x1000] = st.m
    big.set16(0x1A, 0x4000 // 2)
    big.start(0x2400)
    a = Z.Asm(big, 0x2400)
    build(a)
    a.op0(QUIT)
    return big


class TestPagedObjects(Core):
    def test_paged_object_and_property_opcodes(self):
        def build(a):
            k = 0x10
            for o, p in ((1, 31), (1, 18), (1, 9), (1, 5), (2, 1)):
                a.op2(GET_PROP, s(o), s(p), store=k)
                a.op2(GET_PROP_ADDR, s(o), s(p), store=k + 1)
                a.op1(GET_PROP_LEN, v(k + 1), store=k + 2)
                a.op2(GET_NEXT_PROP, s(o), s(p), store=k + 3)
                k += 4
            for o in (1, 2, 3):
                a.op1(GET_PARENT, s(o), store=k)
                a.op1(GET_SIBLING, s(o), store=k + 1, branch=(True, 2))
                a.op1(GET_CHILD, s(o), store=k + 2, branch=(False, 2))
                a.op2(JIN, s(o), s(1), branch=(True, 2))
                a.op2(TEST_ATTR, s(o), s(1), branch=(True, 2))
                a.op2(SET_ATTR, s(o), s(2))
                a.op2(CLEAR_ATTR, s(o), s(0))
                k += 3
            a.var(PUT_PROP, [s(1), s(18), lg(0x4321)])
            a.op2(INSERT_OBJ, s(3), s(2))
            a.op1(REMOVE_OBJ, s(2))
            a.op1(PRINT_OBJ, s(1))
            a.op2(LOADW, lg(0x0300), s(3), store=k)
            a.op2(LOADB, lg(0x0300), s(3), store=k + 1)
            a.op2(OR, v(k), s(1), store=k + 2)
        st = paged_objects(build)
        self.check(st, Z.Script().memory(len(st.m)).output().until(150).dump(0x800).internal())
        self.check(st, Z.Script().init(len(st.m)).output().until(150).dump(0x800).internal())

class TestObjects(Core):
    def test_tree_reads_and_attributes(self):
        st = object_story()
        a = Z.Asm(st, CODE)
        k = 0x10
        for o in (0, 1, 2, 3, 4, 5):
            a.op1(GET_PARENT, s(o), store=k)
            a.op1(GET_SIBLING, s(o), store=k + 1, branch=(True, 2))
            a.op1(GET_CHILD, s(o), store=k + 2, branch=(False, 2))
            a.op2(JIN, s(o), s(1), branch=(True, 2))
            k += 3
        for o, attr in ((1, 0), (1, 31), (2, 1), (5, 15), (5, 16), (3, 7)):
            a.op2(TEST_ATTR, s(o), s(attr), branch=(True, 2))
            a.op2(SET_ATTR, s(o), s(attr))
            a.op2(CLEAR_ATTR, s(o), s(attr + 1 if attr < 31 else 0))
        a.op0(QUIT)
        self.flat(st)

    def test_attribute_errors(self):
        for build in (lambda a: a.op2(TEST_ATTR, s(1), s(32), branch=(True, 2)),
                      lambda a: a.op2(SET_ATTR, s(0), s(1)),
                      lambda a: a.op2(CLEAR_ATTR, s(1), lg(0x120)),
                      lambda a: a.op2(TEST_ATTR, s(250), s(1), branch=(True, 2))):
            st = object_story()
            a = Z.Asm(st, CODE)
            build(a)
            a.op0(QUIT)
            self.flat(st)

    def test_insert_and_remove(self):
        st = object_story()
        a = Z.Asm(st, CODE)
        a.op2(INSERT_OBJ, s(4), s(2))
        a.op2(INSERT_OBJ, s(3), s(2))
        a.op1(REMOVE_OBJ, s(3))
        a.op1(REMOVE_OBJ, s(3))
        a.op1(REMOVE_OBJ, s(0))
        a.op2(INSERT_OBJ, s(0), s(1))
        a.op2(INSERT_OBJ, s(2), s(5))
        a.op0(QUIT)
        self.flat(st)
        for build in (lambda a: a.op2(INSERT_OBJ, s(1), s(4)),    # cycle: 4 is below 1
                      lambda a: a.op2(INSERT_OBJ, s(2), s(2)),
                      lambda a: a.op2(INSERT_OBJ, s(2), s(0))):
            st = object_story()
            st.m[st.objects_at + 62 + 9 * 3 + 4] = 1   # 4's parent: 1
            st.m[st.objects_at + 62 + 9 * 0 + 6] = 2
            a = Z.Asm(st, CODE)
            build(a)
            a.op0(QUIT)
            self.flat(st)

    def test_remove_not_found(self):
        st = object_story()
        st.m[st.objects_at + 62 + 9 * 5 + 4] = 1        # 6 claims parent 1, not linked
        a = Z.Asm(st, CODE)
        a.op1(REMOVE_OBJ, s(6))
        a.op0(QUIT)
        self.flat(st)

    def test_properties(self):
        st = object_story()
        a = Z.Asm(st, CODE)
        k = 0x10
        for o, p in ((1, 31), (1, 18), (1, 9), (1, 2), (1, 5), (2, 1), (7, 3)):
            a.op2(GET_PROP, s(o), s(p), store=k)
            a.op2(GET_PROP_ADDR, s(o), s(p), store=k + 1)
            a.op1(GET_PROP_LEN, v(k + 1), store=k + 2)
            k += 3
        for o, p in ((1, 0), (1, 31), (1, 18), (1, 9), (1, 2), (7, 0)):
            a.op2(GET_NEXT_PROP, s(o), s(p), store=k)
            k += 1
        a.var(PUT_PROP, [s(1), s(31), lg(0x1FF)])
        a.var(PUT_PROP, [s(1), s(18), lg(0xABCD)])
        a.op2(GET_PROP, s(1), s(31), store=k)
        a.op1(GET_PROP_LEN, s(0), store=k + 1)
        a.op1(PRINT_OBJ, s(1))
        a.op1(PRINT_OBJ, s(7))
        a.op0(QUIT)
        self.flat(st)
        sc = (Z.Script().init(len(st.m)).prop(1, 18).prop(1, 9).prop(1, 9, 3).prop(1, 4)
              .prop(1, 4, 1).prop(1, 0).prop(0, 1).attr(1, 0).attr(1, 32).attr(0, 1)
              .links(2).links(250))
        self.check(st, sc)

    def test_property_errors(self):
        for build in (lambda a: a.op2(GET_PROP, s(1), s(0), store=0x10),
                      lambda a: a.op2(GET_PROP_ADDR, s(1), s(32), store=0x10),
                      lambda a: a.op2(GET_NEXT_PROP, s(1), s(5), store=0x10),
                      lambda a: a.op2(GET_NEXT_PROP, s(1), s(32), store=0x10),
                      lambda a: a.var(PUT_PROP, [s(1), s(9), s(1)]),
                      lambda a: a.var(PUT_PROP, [s(1), s(5), s(1)]),
                      lambda a: a.op1(GET_PROP_LEN, lg(0x1001), store=0x10),
                      lambda a: a.op1(GET_PROP_LEN, lg(0x1000), store=0x10),
                      lambda a: a.op1(PRINT_OBJ, s(0))):
            st = object_story()
            a = Z.Asm(st, CODE)
            build(a)
            a.op0(QUIT)
            self.flat(st)


RES = 0x4000


def resident_story(src=None, size=0x6000, static=0x4400):
    """A story past the resident area: `src`'s first 4 KiB (header,
    objects, properties), dynamic memory across 4000h, globals at 2100h."""
    st = Z.Story(size=size, static=static, globals_at=0x2100)
    if src is not None:
        st.m[:0x1000] = src.m[:0x1000]
        st.objects_at = src.objects_at
        st.set16(0x0C, 0x2100)
        st.set16(0x0E, static)
        st.set16(0x04, static)
        st.set16(0x1A, size // 2)
    st.start(CODE)
    return st


class TestResident(Core):
    """The target's story bytes below 4000h in the resident area."""

    def run_resident(self, st, sc):
        run, want = self.check(st, sc, resident=RES)
        self.assertEqual(run.enters, run.leaves)
        return run, want

    def test_resident_and_windowed_bytes_in_one_run(self):
        st = resident_story()
        st.put(0x3FFF, b"\x12\x34")
        st.glob(0, 0x1111)
        st.glob(200, 0x2222)
        st.set16(0x40, 0x4100 // 2)             # abbreviation 0 windowed
        st.set16(0x42, 0x3FF4 // 2)             # abbreviation 1 resident
        st.put(0x4100, Z.ztext("window"))
        st.put(0x3FF4, Z.ztext("resident edge"))
        st.put(0x3F00, Z.zwords([1, 0, 0, 1, 1, 0]))
        st.put(0x4200, Z.zwords([1, 1, 0, 6, 7, 8]))
        a = Z.Asm(st, 0x4800)
        r = a.routine([3])
        a.op2(ADD, v(16), v(1), store=16)             # resident globals
        a.op2(LOADW, lg(0x3FFF), s(0), store=0x11)    # a word across 4000h
        a.var(STOREW, [lg(0x3FFF), s(0), lg(0xA5C3)])
        a.op2(LOADW, lg(0x3FFF), s(0), store=0x12)
        a.op2(LOADB, lg(0x3FFF), s(1), store=0x13)
        a.var(STOREB, [lg(0x4000), s(1), s(0x77)])
        a.var(STOREB, [lg(0x3FFE), s(0), s(0x66)])
        a.op1(PRINT_PADDR, lg(0x3F00 // 2))           # resident text, both abbreviations
        a.op1(PRINT_PADDR, lg(0x4200 // 2))
        a.op1(PRINT_ADDR, lg(0x3FF4))
        a.op2(STORE, s(216), lg(0x3333))
        a.op1(RET, v(16))
        a = Z.Asm(st, CODE)
        a.var(CALL, [lg(r), s(9)], store=0x14)
        a.op0(QUIT)
        sc = (Z.Script().memory(len(st.m)).resident(RES).output().until(40)
              .dump(0x10, 0x3FF8).dump(0x20, 0x2100).dump(0x1C0, 0x2100).internal())
        run, _ = self.run_resident(st, sc)
        self.assertEqual(run.resident[0x3FFE:0x4000], b"\x66\xA5")
        self.assertEqual(bytes(run.story[0x3FFE:0x4002]), b"\0\x12\xC3\x77")
        self.assertGreater(run.enters, 1)

    def test_cold_handlers_on_resident_bytes(self):
        st = resident_story(object_story())
        a = Z.Asm(st, CODE)
        a.op2(INSERT_OBJ, s(4), s(2))
        a.op2(INSERT_OBJ, s(3), s(2))
        a.op1(REMOVE_OBJ, s(3))
        a.var(PUT_PROP, [s(1), s(18), lg(0x4321)])
        a.var(PUT_PROP, [s(1), s(31), s(9)])
        a.var(PUSH, [lg(0xBEEF)])
        a.var(PULL, [s(17)])
        a.op1(LOAD, s(17), store=0x18)
        a.op1(NOT, v(16), store=0x19)
        a.op1(GET_CHILD, s(2), store=0x1A, branch=(True, 2))
        a.op2(GET_PROP, s(1), s(18), store=0x1B)
        a.op0(QUIT)
        sc = (Z.Script().memory(len(st.m)).resident(RES).output().until(40)
              .dump(0x100, 0x300).dump(0x40, 0x2100).internal())
        self.run_resident(st, sc)

    def test_hot_object_handlers_on_resident_bytes(self):
        def build(a):
            k = 0x10
            for o, p in ((1, 31), (1, 18), (1, 9), (1, 5), (2, 1)):
                a.op2(GET_PROP, s(o), s(p), store=k)
                a.op2(GET_PROP_ADDR, s(o), s(p), store=k + 1)
                a.op1(GET_PROP_LEN, v(k + 1), store=k + 2)
                a.op2(GET_NEXT_PROP, s(o), s(p), store=k + 3)
                k += 4
            for o in (1, 2, 3):
                a.op1(GET_PARENT, s(o), store=k)
                a.op1(GET_SIBLING, s(o), store=k + 1, branch=(True, 2))
                a.op1(GET_CHILD, s(o), store=k + 2, branch=(False, 2))
                a.op2(JIN, s(o), s(1), branch=(True, 2))
                a.op2(TEST_ATTR, s(o), s(1), branch=(True, 2))
                a.op2(SET_ATTR, s(o), s(2))
                a.op2(CLEAR_ATTR, s(o), s(0))
                k += 3
            a.op1(PRINT_OBJ, s(1))
        st = resident_story(object_story())
        st.start(0x4400)
        a = Z.Asm(st, 0x4400)
        build(a)
        a.op0(QUIT)
        sc = Z.Script().memory(len(st.m)).resident(RES).output().until(150).dump(0x300, 0x300)
        self.run_resident(st, sc.internal())

    def test_api_on_resident_bytes_outside_a_run(self):
        st = resident_story(object_story())
        st.put(0x3FFF, b"\x12\x34")
        Z.Asm(st, CODE).op2(STORE, s(16), s(5)).op0(QUIT)
        sc = Z.Script().memory(len(st.m)).resident(RES).output()
        for _ in range(2):
            (sc.read(0x3FFF).read(0x4000).word(0x3FFF).write(0x3FFF, 0x99).write(0x2100, 7)
             .read(0x3FFF).word(0x3FFF).glob(0).glob(1).room().links(2).attr(1, 31)
             .prop(1, 18).prop(1, 9).push(3).pop())
            sc.until(40)
        sc.dump(0x40, 0x3FE0).internal()
        run, _ = self.run_resident(st, sc)
        self.assertEqual(run.resident[0x3FFF], 0x99)

    def test_faults_leave_no_activation(self):
        cases = (lambda a: a.var(STOREB, [lg(0x4400), s(0), s(1)]),   # read-only
                 lambda a: a.op2(DIV, s(1), s(0), store=0x10),         # a cold fault
                 lambda a: a.op1(JUMP, lg(0x6000)))                    # the PC leaves
        for build in cases:
            st = resident_story()
            a = Z.Asm(st, CODE)
            a.op2(STORE, s(16), s(1))
            build(a)
            a.op0(QUIT)
            with self.subTest(case=cases.index(build)):
                sc = Z.Script().memory(len(st.m)).resident(RES).output().until(40)
                _, want = self.run_resident(st, sc.dump(0x10, 0x2100))
                self.assertEqual(self.last_run(want), FAULT)
        st = resident_story()
        a = Z.Asm(st, CODE)
        a.label("top")
        a.op2(ADD, v(16), s(1), store=16)
        a.op1(JUMP, lg(0x10000 - 6))
        sc = Z.Script().memory(len(st.m)).resident(RES).run(7).run(9).dump(0x10, 0x2100)
        run, _ = self.run_resident(st, sc)
        self.assertEqual(run.enters, 2)

    def test_moved_handler_faults(self):
        cases = (lambda a: a.op2(JIN, s(0), s(1), branch=(True, 2)),
                 lambda a: a.op2(TEST_ATTR, s(1), s(32), branch=(True, 2)),
                 lambda a: a.op2(SET_ATTR, s(0), s(1)),
                 lambda a: a.op2(CLEAR_ATTR, s(1), s(32)),
                 lambda a: a.op2(GET_PROP, s(1), s(0), store=0x10),
                 lambda a: a.op2(GET_PROP, s(0), s(1), store=0x10),
                 lambda a: a.op2(GET_PROP_ADDR, s(1), s(32), store=0x10),
                 lambda a: a.op2(GET_PROP_ADDR, s(1), s(0), store=0x10),
                 lambda a: a.op2(GET_NEXT_PROP, s(1), s(32), store=0x10),
                 lambda a: a.op2(GET_NEXT_PROP, s(0), s(1), store=0x10),
                 lambda a: a.op1(GET_PARENT, s(0), store=0x10),
                 lambda a: a.op1(GET_SIBLING, s(0), store=0x10, branch=(True, 2)),
                 lambda a: a.op1(GET_CHILD, s(0), store=0x10, branch=(True, 2)),
                 lambda a: a.op1(GET_PROP_LEN, lg(0x6001), store=0x10),
                 lambda a: a.op1(PRINT_OBJ, s(0)),
                 lambda a: a.op1(PRINT_ADDR, lg(0x6000)),
                 lambda a: a.op1(PRINT_PADDR, lg(0x3000)),
                 lambda a: a.var(SREAD, [lg(0x0300)]))
        for k, build in enumerate(cases):
            st = resident_story(object_story())
            a = Z.Asm(st, CODE)
            build(a)
            a.op0(QUIT)
            with self.subTest(case=k):
                sc = Z.Script().memory(len(st.m)).resident(RES).output().until(40)
                self.run_resident(st, sc.dump(0x10, 0x300).internal())

    def test_input_on_resident_buffers(self):
        st = resident_story(input_story(TestInput.WORDS))
        sc = Z.Script().memory(len(st.m)).resident(RES).output()
        for line in ("take all, mailbox", "open"):
            sc.until(50).dump(0x0100, 0x0300).internal().input(line)
        sc.until(50).dump(0x0100, 0x0300).internal()
        self.run_resident(st, sc)

    def test_globals_with_and_without_the_bound_check(self):
        # 2100h: every global in the area at an even address (no bound
        # check in the slice); 3E80h: the table crosses the area's end;
        # 2101h: odd.  A cold handler and a cold pull run between.
        for at in (0x2100, 0x3E80, 0x2101):
            st = Z.Story(size=0x6000, static=0x4400, globals_at=at)
            st.start(CODE)
            st.glob(0, 0x1111)
            st.glob(239, 0x2222)
            a = Z.Asm(st, CODE)
            a.op2(ADD, v(0x10), v(0xFF), store=0xFF)
            a.op2(OR, v(0xFF), s(1), store=0x80)
            a.var(PUSH, [v(0x80)])
            a.var(PULL, [s(0x90)])
            a.op2(STORE, s(0x20), v(0x90))
            a.op2(ADD, v(0x20), v(0xFF), store=0xFE)
            a.op0(QUIT)
            sc = (Z.Script().memory(len(st.m)).resident(RES).output().until(40)
                  .dump(0xF0, at).internal())
            with self.subTest(globals_at=hex(at)):
                self.run_resident(st, sc)

    def test_binding_rules(self):
        st = resident_story()
        Z.Asm(st, CODE).op0(QUIT)
        run = Z.Run(self.target, st.bytes(), Z.Script().init(len(st.m)).resident(RES)
                    .memory(len(st.m)).resident(0x4001).resident(0x3F80).resident(0)
                    .resident(RES, view=0).resident(RES, base=0x8080)
                    .resident(RES, base=0xC100).resident(RES).bytes(), resident=RES)
        got = [r[1] for r in run.records if r[0] == "V"]
        self.assertEqual(got, [ESTATE, EINVAL, EINVAL, EINVAL, EINVAL, EINVAL, EINVAL, OK])


def input_story(words, separators=" ,.", unsorted=False, text_cap=40, parse_cap=6):
    st = story()
    st.dictionary(0x0A00, separators.replace(" ", ""), words, unsorted=unsorted)
    st.m[0x0300] = text_cap
    st.m[0x0380] = parse_cap
    a = Z.Asm(st, CODE)
    a.label("top")
    a.var(SREAD, [lg(0x0300), lg(0x0380)])
    a.op1(JUMP, lg(0x10000 - 5))
    return st


class TestInput(Core):
    WORDS = ["take", "all", "mailbox", "open", ",", ".", "1234", "abcdefgh", "x"]

    def session(self, st, lines):
        sc = Z.Script().init(len(st.m)).output().status()
        for line in lines:
            sc.until(50).dump(0x0A0, 0x300).internal().input(line)
        sc.until(50).dump(0x0A0, 0x300).internal()
        return self.check(st, sc)

    def test_separators_punctuation_and_long_words(self):
        st = input_story(self.WORDS)
        self.session(st, ["take all, mailbox", "OPEN mailbox.", "1234 abcdefghij x,,x",
                          "   ", "", "take\tall\x01é"])

    def test_capacity_limits(self):
        st = input_story(self.WORDS, text_cap=8, parse_cap=2)
        self.session(st, ["take all mailbox open", "x x x x"])
        st = input_story(self.WORDS, text_cap=0)
        self.session(st, ["take"])
        st = input_story(self.WORDS, parse_cap=0xFF)
        self.session(st, ["take"])

    def test_unsorted_dictionary(self):
        st = input_story(self.WORDS, unsorted=True)
        self.session(st, ["take all, mailbox", "nothing here"])

    def test_no_dictionary(self):
        st = input_story(self.WORDS)
        st.set16(0x08, 0)
        self.session(st, ["take all"])

    def test_submit_outside_input(self):
        st = story()
        Z.Asm(st, CODE).op0(QUIT)
        self.check(st, Z.Script().input("x").init(len(st.m)).input("x").until(50).input("x"))

    def test_status_line(self):
        st = object_story()
        st.glob(0, 2)
        st.glob(1, 0xFFF6)
        st.glob(2, 77)
        st.m[1] = 2
        st.m[0x0300] = 20
        st.m[0x0380] = 4
        a = Z.Asm(st, CODE)
        a.op0(SHOW_STATUS)
        a.var(SREAD, [lg(0x0300), lg(0x0380)])
        a.op0(QUIT)
        self.check(st, Z.Script().init(len(st.m)).output().status().until(50).dump(0x400)
                   .internal().input("go").until(50).dump(0x400))
        self.check(st, Z.Script().init(len(st.m)).status().until(50).input("go").until(50))
        self.check(st, Z.Script().init(len(st.m)).until(50).input("go").until(50))


class TestRandom(Core):
    def test_seeds_and_draws(self):
        st = story()
        a = Z.Asm(st, CODE)
        a.op2(STORE, s(0x10), s(0))
        a.label("loop")
        a.var(RANDOM, [lg(100)], store=0)
        a.op2(ADD, v(0), v(0x11), store=0x11)
        a.var(RANDOM, [lg(0x7FFF)], store=0x12)
        a.op2(INC_CHK, s(0x10), lg(500), branch=(False, "loop"))
        a.var(RANDOM, [lg(0xFFFF - 41)], store=0x13)
        a.var(RANDOM, [lg(1)], store=0x14)
        a.var(RANDOM, [lg(0)], store=0x15)
        a.var(RANDOM, [lg(6)], store=0x16)
        a.op0(QUIT)
        a.resolve()
        for seed in (None, 0, 1, 0x8000, 0xFFFF):
            sc = Z.Script().init(len(st.m))
            if seed is not None:
                sc.seed(seed)
            sc.until(50).dump(st.static).internal()
            with self.subTest(seed=seed):
                self.check(st, sc)


class TestPaging(Core):
    def flat_large(self):
        st = story(size=0x4000, static=0x2400, globals_at=0x2100)
        st.put(0x1FFF, b"\x12\x34")
        st.put(0x3FE0, Z.ztext("tail end of the story text"))
        a = Z.Asm(st, CODE)
        a.op2(LOADW, lg(0x1FFF), s(0), store=0x10)          # a word across the edge
        a.var(STOREW, [lg(0x1FFF), s(0), lg(0xA5A5)])
        a.op2(LOADW, lg(0x1FFF), s(0), store=0x11)
        a.op2(ADD, v(0x10), v(0x11), store=0x12)
        a.op1(PRINT_PADDR, lg(0x3FE0 // 2))
        a.op1(JUMP, lg(0x3F00 - a.here() - 3 + 2))
        a.at = 0x3F00
        a.op2(STORE, s(0xF0), s(1))
        a.op0(QUIT)
        return st

    def test_flat_story_larger_than_a_region(self):
        st = self.flat_large()
        self.check(st, Z.Script().init(len(st.m)).output().until(50).dump(0x100, 0x1F80)
                   .dump(0x300, 0x2100).internal())

    def test_paged_story_switches(self):
        st = self.flat_large()
        st.m[0x2300] = 20
        st.m[0x2340] = 4
        sc = (Z.Script().memory(len(st.m)).output().until(150).dump(0x100, 0x1F80)
              .dump(0x300, 0x2100).internal())
        run, _ = self.check(st, sc)
        self.assertGreater(run.switches, 0)
        self.assertGreater(run.lends, 0)

    def test_paged_input_places_the_buffers(self):
        st = input_story(TestInput.WORDS)
        sc = Z.Script().memory(len(st.m)).output()
        for line in ("take all, mailbox", "open"):
            sc.until(50).dump(0x0400).internal().input(line)
        sc.until(50).dump(0x0400).internal()
        run, _ = self.check(st, sc)

    def test_paged_story_past_64k(self):
        st = story(size=0x12000, static=0x2400, globals_at=0x2100)
        st.put(0xFFFF, b"\x56")
        st.put(0x10000, b"\x78")
        st.put(0x11000, Z.ztext("text in the high half"))
        st.set16(0x40, 0x11100 // 2)          # abbreviation 0 in the high half
        st.put(0x11100, Z.ztext("abbr"))
        a = Z.Asm(st, 0x10100)
        r = a.routine([5])
        a.op1(PRINT_PADDR, lg(0x11000 // 2))
        a.op0(PRINT, text=Z.zwords([1, 0, 0]))
        a.op2(LOADW, lg(0xFFFF), s(0), store=0x10)
        a.op2(LOADB, lg(0xFFFF), s(1), store=0x11)
        a.op1(JUMP, lg((0x11FF0 - (a.here() + 3) + 2) & 0xFFFF))
        a.at = 0x11FF0
        a.op2(ADD, v(1), s(1), store=0)
        a.op1(RET, v(0))
        a = Z.Asm(st, CODE)
        a.var(CALL, [lg(r), s(7)], store=0x12)
        a.op0(QUIT)
        sc = (Z.Script().memory(len(st.m)).output().until(150).dump(0x40, 0x2100)
              .read(0xFFFF).read(0x10000).read(0x11FFF).read(0x12000).word(0xFFFF)
              .word(0x11FFF).internal())
        run, _ = self.check(st, sc)
        self.assertGreater(run.switches, 2)

    def test_byte_callbacks_only_do_not_run(self):
        st = story()
        Z.Asm(st, CODE).op0(QUIT)
        run = Z.Run(self.target, st.bytes(), Z.Script().memory(len(st.m), paged=False)
                    .output().run(50).dump(16).bytes())
        d = [r for r in run.records if r[0] == "D"][0]
        self.assertEqual((d[1], d[2]), (FAULT, EUNSUPPORTED))

    def test_header_validation(self):
        base = story()
        Z.Asm(base, CODE).op0(QUIT)
        for at, value in ((0, 2), (0x1A, 0), (0x0E, 0x20), (0x0E, 0x2000), (0x06, 0x1000),
                          (0x1A, 0x1000), (0x0C, 0x0F00), (0x0A, 0x0FD0)):
            st = Z.Story(size=4096)
            st.m[:] = base.m
            if at == 0:
                st.m[0] = value
            else:
                st.set16(at, value)
            for sc in (Z.Script().init(len(st.m)).dump(0),
                       Z.Script().memory(len(st.m)).dump(0),
                       Z.Script().init(20).dump(0), Z.Script().init(0).dump(0)):
                with self.subTest(at=at, value=value):
                    self.check(st, sc)


class TestControlAndText(Core):
    """Branches against the PC region's bounds, calls of every local and
    argument count, and text instructions yielding inside their text."""

    def test_branches_at_region_edges_and_the_last_region(self):
        st = story(size=0x3F80, static=0x0800)
        a = Z.Asm(st, CODE)
        a.op1(JUMP, lg(0x1FF0 - (a.here() + 3) + 2))
        a.at = 0x1FF0                         # forward across the region edge
        a.op2(ADD, v(0x10), s(1), store=0x10)
        a.op1(JZ, s(0), branch=(True, "r1"))
        a.label("r1")
        a.op1(JUMP, lg(0x2002 - (a.here() + 3) + 2))
        a.at = 0x2002                         # back across it, then into the last region
        a.op2(JL, v(0x10), s(3), branch=(True, "back"))
        a.op1(JUMP, lg(0x3E70 - (a.here() + 3) + 2))
        a.at = 0x3E70                         # the last region's whole lines
        a.op2(ADD, v(0x11), s(1), store=0x11)
        a.op1(JUMP, lg(0x3F70 - (a.here() + 3) + 2))   # its partial last line
        a.at = 0x3F70
        a.op1(JZ, s(0), branch=(True, "end"))
        a.op0(QUIT)
        a.label("end")
        a.op1(JUMP, lg(0x3F80 - (a.here() + 3) + 2))   # the story's end: a fault
        a.at = 0x1FE0
        a.label("back")
        a.op1(JUMP, lg(0x1FF0 - (a.here() + 3) + 2))
        a.resolve()
        for sc in (Z.Script().init(len(st.m)).output().until(50),
                   Z.Script().memory(len(st.m)).output().until(150)):
            sc.dump(0x100, 0x110).internal()
            with self.subTest(paged=sc is not None):
                self.check(st, sc)

    def test_calls_with_every_local_and_argument_count(self):
        st = story(size=0x2000)
        a = Z.Asm(st, 0x1000)
        routines = []
        for n in range(16):
            r = a.routine([0x1100 * k + n for k in range(1, n + 1)])
            for k in range(1, n + 1):
                a.var(PUSH, [v(k)])
            a.op1(RET, lg(0x7700 + n))
            routines.append(r)
        a.routine([1, 2])                      # the caller's own locals are kept
        a = Z.Asm(st, CODE)
        g = 0x10
        for n in range(16):
            for args in range(4):
                ops = [lg(routines[n])] + [lg(0x0A00 + 16 * n + k) for k in range(args)]
                a.var(CALL, ops, store=g)
                g = 0x10 + (g - 0x0F) % 200
        a.op0(QUIT)
        for budget in (1, 150):
            with self.subTest(budget=budget):
                sc = (Z.Script().init(len(st.m)).output().until(budget, 60000)
                      .dump(0x100, 0x200).internal())
                self.check(st, sc)

    def text_story(self, size=0x4000):
        st = story(size=size, static=0x0800)
        st.set16(0x40, 0x0600 // 2)
        st.put(0x0600, Z.zwords(Z.zchars("ab ") + [1, 1]))     # nests abbreviation 1
        st.set16(0x42, 0x0620 // 2)
        st.put(0x0620, Z.zwords(Z.zchars("Cd") + [2, 5]))      # and table 2, entry 5
        st.set16(0x40 + 64 + 10, 0x0640 // 2)
        st.put(0x0640, Z.ztext("~@!"))
        text = (Z.zchars("Every Alphabet: abc XYZ 0123 .,!?_#'/-:() \n") +
                Z.zchars("~{}|") + [1, 0] + Z.zchars(" end"))
        return st, Z.zwords(text)

    def test_text_through_alphabets_escapes_and_abbreviations_with_budgets(self):
        st, data = self.text_story()
        st.put(0x0700, data)
        st.put(0x3F00, data)                      # also in the second region
        a = Z.Asm(st, CODE)
        a.op0(PRINT, text=data)
        a.op0(NEW_LINE)
        a.op1(PRINT_ADDR, lg(0x0700))
        a.op1(PRINT_PADDR, lg(0x3F00 // 2))
        a.op2(ADD, s(1), s(2), store=0x10)
        a.var(CALL, [lg(a.here() // 2 + 4)], store=0x11)
        a.op0(QUIT)
        if a.at & 1:
            a.byte(0)
        a.routine([])
        a.op0(PRINT_RET, text=data)
        for budget in (1, 2, 3, 150):
            for paged in (False, True):
                sc = Z.Script().memory(len(st.m)) if paged else Z.Script().init(len(st.m))
                sc.output().until(budget, 60000).dump(0x100, 0x110).internal()
                with self.subTest(budget=budget, paged=paged):
                    self.check(st, sc)

    def test_a_fault_inside_a_resumed_text(self):
        st, data = self.text_story()
        st.set16(0x44, 0x0660 // 2)
        st.put(0x0660, Z.zwords([1, 2] * 3))       # nests itself past the depth limit
        long = Z.zchars("a long text before the fault ") + [1, 2]
        for op in ("print", "paddr"):
            st2 = Z.Story(size=len(st.m))
            st2.m[:] = st.m
            st2.start(CODE)
            st2.put(0x0700, Z.zwords(long))
            a = Z.Asm(st2, CODE)
            if op == "print":
                a.op0(PRINT, text=Z.zwords(long))
            else:
                a.op1(PRINT_PADDR, lg(0x0700 // 2))
            a.op0(QUIT)
            for budget in (1, 3):
                sc = (Z.Script().init(len(st2.m)).output().until(budget, 60000)
                      .dump(0x100, 0x110).internal())
                with self.subTest(op=op, budget=budget):
                    _, want = self.check(st2, sc)
                    self.assertEqual(self.last_run(want), FAULT)


if __name__ == "__main__":
    unittest.main()
