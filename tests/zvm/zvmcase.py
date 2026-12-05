"""Shared machinery of the Z-machine core tests.

Two builds of one script interpreter (tests/zvm/harness.c):

* the oracle: libzvm's C core compiled for the host (as `make -C libzvm
  test` does), run as a process;
* the target: the Z80 assembly core (libzvm/src/z80/*.asm) linked with
  the interpreter and tests/zvm/target_rt.asm at fixed addresses, run in
  tests/z80sim.py with an explicit Mk2 SRAM map.  The test performs the story
  backend's byte and page callbacks at their stops: the page callback
  lends 8 KiB regions of the story at C000h (one window, like West of
  House's story zone) and counts the switches.  The view vector (RST 28h
  at 0028h, a stop) keeps a stack of CODE activations in the 8000h zone:
  the resident area (view RES_VIEW, the story's first bytes, filled as
  West of House's setup fills its segment) shows at RES_BASE only while
  its activation is the top; the banked adapter (target_rt.asm) ENTERs
  view COLD_VIEW over it for every cold call, which shows junk there.

Script: a byte stream of calls (`Script` writes it).  Result stream, per
call: its letter, then its results (see `parse`); the output callback adds
('o', channel, byte) and the status callback ('s', location, value1,
value2, mode) as they happen.  'N' adds the core's internal state: the
oracle writes it, the target's is read from memory at the hb_dump stop.

Stories are built in Python (`Story`, `Asm`): a V3 header, code, text,
objects, properties and a dictionary.
"""
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tests"))
sys.path.insert(0, str(ROOT / "tools"))
import ihx  # noqa: E402
from cpu_fixture import flat_machine, flat_memory
from z80sim import StopSet  # noqa: E402

LIBZVM = Path(os.environ.get("WOH_LIBZVM", ROOT.parent / "WestOfHouse/libzvm"))
SDCC_LIB = Path(os.environ.get("SDCC_Z80_LIB", "/usr/share/sdcc/lib/z80"))

SCRIPT_AT = 0x4800
RESULT_AT = 0x5000
STORY_AT = 0x8000
WINDOW = 0xC000
REGION = 0x2000
RES_BASE = 0x8000
RES_VIEW = 1
COLD_VIEW = 2
JUNK = 0xC7

READY, NEED_INPUT, NEED_SAVE, NEED_RESTORE, YIELDED, FINISHED, FAULT = range(7)
(OK, EINVAL, EVERSION, EHEADER, EBOUNDS, EREADONLY, ESTACK, ESTATE,
 EUNSUPPORTED, EDIVZERO, EFRAME) = range(11)


def _run(argv, cwd=None):
    result = subprocess.run(argv, cwd=cwd, capture_output=True, text=True)
    if result.returncode:
        raise AssertionError("%s failed:\n%s%s" % (" ".join(map(str, argv)),
                                                   result.stdout, result.stderr))
    return result


def build_oracle(tmp):
    """The host oracle: libzvm's C sources and the interpreter."""
    exe = Path(tmp) / "oracle"
    sources = sorted(str(p) for p in (LIBZVM / "src").glob("*.c"))
    _run(["cc", "-std=c99", "-O1", "-w",
          "-I", str(LIBZVM / "tests/host/include"), "-I", str(LIBZVM / "include"),
          "-I", str(LIBZVM / "src"), str(HERE / "harness.c")] + sources +
         ["-o", str(exe)])
    return exe


class Target:
    """The Z80 build: the image and its symbols."""

    def __init__(self, tmp):
        tmp = Path(tmp)
        rels = []
        for name in ("zcore", "zcold", "zcoldb", "zstate"):
            rel = tmp / (name + ".rel")
            _run(["sdasz80", "-a", "-o", str(rel), str(LIBZVM / "src/z80" / (name + ".asm"))])
            rels.append(rel)
        rel = tmp / "target_rt.rel"
        _run(["sdasz80", "-o", str(rel), str(HERE / "target_rt.asm")])
        rels.insert(0, rel)
        rel = tmp / "harness.rel"
        _run(["sdcc", "-mz80", "-c", "--nostdinc", "-I", str(ROOT / "abi"),
              "-I", str(LIBZVM / "include"), "-o", str(rel), str(HERE / "harness.c")])
        rels.insert(1, rel)
        lk = tmp / "core.lk"
        lk.write_text("\n".join(
            ["-n", "-m", "-w", "-i " + str(tmp / "core.ihx"),
             "-b _CODE = 0x0100", "-b _DATA = 0xE000",
             "-k " + str(SDCC_LIB), "-l z80"] + [str(r) for r in rels] + ["-e", ""]))
        _run(["sdldz80", "-f", str(lk)])
        self.map = (tmp / "core.map").read_text()
        self.syms = ihx.parse_map_symbols(self.map)
        self.image = ihx.parse_ihx((tmp / "core.ihx").read_text())
        top = max(self.image)
        if top >= SCRIPT_AT:
            raise AssertionError("the test image (to %04Xh) overlaps the script" % top)
        end = self.syms.get("s__DATA", 0xE000) + self.syms.get("l__DATA", 0)
        if end > 0xF000:
            raise AssertionError("the test data (to %04Xh) overlaps the stack" % end)

    def area(self, name):
        return self.syms["l_" + name]


class Run:
    """One target run: results, internal states and the window's switches."""

    def __init__(self, target, story, script, limit=400_000_000, resident=0):
        s = target.syms
        mem = bytearray(0x10000)
        for addr, byte in target.image.items():
            mem[addr] = byte
        mem[SCRIPT_AT:SCRIPT_AT + len(script)] = script
        flat = story[:WINDOW - STORY_AT]
        mem[STORY_AT:STORY_AT + len(flat)] = flat
        z = flat_machine(mem)
        z.pc = s["_start"]
        self.z = z
        self.story = bytearray(story)
        self.shown = None
        self.switches = 0
        self.lends = 0
        self.internal = []
        self.tstates = 0
        self.resident = bytearray(story[:resident]) if resident else None
        self.acts = []          # the 8000h zone's activations: (cookie, view)
        self.enters = self.leaves = 0
        self.cookie = 0x80
        if resident:
            flat_memory(z)[RES_BASE:RES_BASE + resident] = bytes([JUNK]) * resident
        stops = StopSet([s["_hb_read"], s["_hb_write"], s["_hb_page"],
                         s["_hb_close"], s["_hb_dump"], 0x0028])
        gen, scope = s["_hb_gen"], s["_hb_scope"]
        again = False   # continue at a stop that returns by itself
        while True:
            reason, _ = z.run(limit, stops, check_first=not again, halt=True)
            again = False
            if reason == "halt" or z.halted:
                break
            if reason != "stop":
                raise AssertionError("target run: %s at %04Xh" % (reason, z.pc))
            pc = z.pc
            if pc == s["_hb_close"]:
                self._writeback()
                self.shown = None
                again = True
                continue
            if pc == s["_hb_dump"]:
                self.internal.append(self.read_internal(target))
                again = True
                continue
            if pc == 0x0028:
                self._view(z)
                z.pc = z.rd16(z.sp)
                z.sp = (z.sp + 2) & 0xFFFF
                continue
            address = z.rd16(z.sp + 2) | (z.rd16(z.sp + 4) << 16)
            if pc == s["_hb_read"]:
                out = z.rd16(z.sp + 6)
                if address < len(self.story):
                    z.wr(out, self.story[address])
                    z.a = OK
                else:
                    z.a = EBOUNDS
                pop = 6
            elif pc == s["_hb_write"]:
                value = z.rd(z.sp + 6)
                if address < len(self.story):
                    self.story[address] = value
                    z.a = OK
                else:
                    z.a = EREADONLY
                pop = 5
            else:
                region = address >> 13
                self.lends += 1
                if not z.rd(scope) or region * REGION >= len(self.story):
                    z.de = 0
                else:
                    if region != self.shown:
                        self._writeback()
                        data = bytes(self.story[region * REGION:(region + 1) * REGION])
                        flat_memory(z)[WINDOW:WINDOW + REGION] = data.ljust(REGION, b"\0")
                        self.shown = region
                        self.switches += 1
                    z.wr(gen, region)
                    z.de = WINDOW
                pop = 5
            z.pc = z.rd16(z.sp)
            z.sp = (z.sp + 2 + pop) & 0xFFFF
        self.tstates = z.tstates
        n = z.rd16(s["_result_n"])
        self.raw = bytes(flat_memory(z)[RESULT_AT:RESULT_AT + n])
        self.records = parse(self.raw, self.internal)
        if self.shown is not None:
            self._writeback()

    def _shown(self):
        return bool(self.acts) and self.acts[-1][1] == RES_VIEW

    def _view(self, z):
        """RST 28h ENTER (H = 3) and LEAVE (H = 4) of a CODE view; the
        resident area is copied out of and into the zone as the top
        changes (kernel/memory/mk2/view_ops.asm: CODE views stack per
        zone; a LEAVE names the top's cookie).  Not modelled: other
        operations, zones and the pool's limits."""
        h, l = z.hl >> 8, z.hl & 0xFF
        n = len(self.resident or b"")
        was = self._shown()
        if was and n:
            self.resident[:] = flat_memory(z)[RES_BASE:RES_BASE + n]
        if h == 3:
            if l not in (RES_VIEW, COLD_VIEW):
                raise AssertionError("ENTER of view %d" % l)
            self.cookie = 0x80 | (self.cookie + 1) & 0x7F
            self.acts.append((self.cookie, l))
            self.enters += 1
            z.hl = self.cookie
        elif h == 4:
            if not self.acts or self.acts[-1][0] != l:
                raise AssertionError("LEAVE of %02Xh, activations %r" % (l, self.acts))
            self.acts.pop()
            self.leaves += 1
            z.hl = 0
        else:
            raise AssertionError("view operation %d" % h)
        if n:
            flat_memory(z)[RES_BASE:RES_BASE + n] = (bytes(self.resident) if self._shown()
                                              else bytes([JUNK]) * n)
        z.f &= ~1

    def _writeback(self):
        if self.shown is None:
            return
        base = self.shown * REGION
        n = min(REGION, len(self.story) - base)
        self.story[base:base + n] = bytes(flat_memory(self.z)[WINDOW:WINDOW + n])

    def read_internal(self, target):
        """The core's state in the oracle's form."""
        s = target.syms
        z = self.z
        rd, rd16 = z.rd, z.rd16
        stk = rd16(s["zc_stk"])
        spn = (rd16(s["zc_sp"]) - stk) // 2
        stack = [rd16(stk + 2 * k) for k in range(spn)]
        fc = rd(s["zc_fc"])
        frames = rd16(s["zc_frames"])
        rec = lambda k: frames + 38 * (k - 1)  # noqa: E731
        out = []
        for f in range(fc):
            if f == fc - 1:
                base, nloc = (rd16(s["zc_sbase"]) - stk) // 2, rd(s["zc_nloc"])
                locals_ = [rd16(s["zc_loc"] + 2 + 2 * i) for i in range(nloc)]
            else:
                r = rec(f + 1)
                base, nloc = rd(r + 3), rd(r + 4)
                locals_ = [rd16(r + 7 + 2 * i) for i in range(nloc)]
            if f == 0:
                ret = store = has = argc = 0
            else:
                r = rec(f)
                ret = rd(r) | rd(r + 1) << 8 | rd(r + 2) << 16
                store, flags = rd(r + 5), rd(r + 6)
                has, argc = flags >> 7, flags & 3
            out.append(dict(ret=ret, base=base, locals=locals_, store=store,
                            has_store=has, argc=argc))
        vm = rd16(s["zc_vm"])
        return dict(stack=stack, frames=out, random=rd16(vm + 7),
                    text=rd16(vm + 9), parse=rd16(vm + 11), pending=rd(vm + 13))


def run_oracle(exe, story, script, tmp):
    sp = Path(tmp) / "story.bin"
    cp = Path(tmp) / "script.bin"
    sp.write_bytes(bytes(story))
    cp.write_bytes(bytes(script))
    result = subprocess.run([str(exe), str(sp), str(cp)], capture_output=True)
    if result.returncode:
        raise AssertionError("oracle failed: %r" % result.stderr)
    return parse(result.stdout, None)


def parse(raw, internal):
    """The result stream as a list of tuples."""
    out = []
    i = 0
    it = iter(internal or ())

    def take(fmt):
        nonlocal i
        v = struct.unpack_from("<" + fmt, raw, i)
        i += struct.calcsize("<" + fmt)
        return v

    while i < len(raw):
        op = chr(raw[i])
        i += 1
        if op in "IOSRUTXPZCEV":
            out.append((op,) + take("B"))
        elif op == "M":
            out.append((op,) + take("BB"))
        elif op == "F":
            out.append((op,))
        elif op == "D":
            n, st, err, pc, fault, opc, prev = take("HBBIIBI")
            mem = take("%dB" % (2 * n))
            out.append((op, st, err, pc, fault, opc, prev, tuple(mem)))
        elif op == "B":
            out.append((op,) + take("BB"))
        elif op in "WQGK":
            out.append((op,) + take("BH"))
        elif op == "L":
            out.append((op,) + take("BBBB"))
        elif op == "A":
            out.append((op,) + take("BB"))
        elif op == "Y":
            err, n = take("BB")
            data = take("%dB" % n) if err == 0 else ()
            out.append((op, err, n, tuple(data)))
        elif op == "o":
            out.append((op,) + take("BB"))
        elif op == "s":
            out.append((op,) + take("HHHB"))
        elif op == "N":
            if internal is not None:
                out.append(("N", next(it)))
            else:
                sp, = take("H")
                stack = list(take("%dH" % sp))
                fc, = take("B")
                frames = []
                for _ in range(fc):
                    ret, base, nloc = take("IHB")
                    locals_ = list(take("%dH" % nloc))
                    store, has, argc = take("BBB")
                    frames.append(dict(ret=ret, base=base, locals=locals_, store=store,
                                       has_store=has, argc=argc))
                rnd, text, prs, pend = take("HHHB")
                out.append(("N", dict(stack=stack, frames=frames, random=rnd, text=text,
                                      parse=prs, pending=pend)))
        else:
            raise AssertionError("bad result stream at %d: %r" % (i - 1, op))
    return out


class Script:
    """A call script for the interpreter."""

    def __init__(self):
        self.b = bytearray()

    def _(self, fmt, *v):
        self.b += struct.pack("<" + fmt, *v)
        return self

    def init(self, size):
        return self._("cI", b"I", size)

    def memory(self, size, paged=True):
        return self._("cIB", b"M", size, int(paged))

    def output(self, on=True):
        return self._("cB", b"O", int(on))

    def status(self, on=True):
        return self._("cB", b"S", int(on))

    def run(self, budget=50):
        return self._("cH", b"R", budget)

    def until(self, budget=50, tries=5000):
        return self._("cHH", b"U", budget, tries)

    def input(self, text):
        self.b += b"T" + text.encode("latin-1") + b"\0"
        return self

    def dump(self, n=0, start=0):
        return self._("cHH", b"D", start, n)

    def read(self, address):
        return self._("cI", b"B", address)

    def word(self, address):
        return self._("cI", b"W", address)

    def write(self, address, value):
        return self._("cIB", b"X", address, value)

    def push(self, value):
        return self._("cH", b"P", value)

    def pop(self):
        return self._("c", b"Q")

    def glob(self, index):
        return self._("cB", b"G", index)

    def room(self):
        return self._("c", b"K")

    def links(self, obj):
        return self._("cB", b"L", obj)

    def attr(self, obj, attr):
        return self._("cBB", b"A", obj, attr)

    def prop(self, obj, prop, cap=64):
        return self._("cBBB", b"Y", obj, prop, cap)

    def seed(self, value):
        return self._("cH", b"Z", value)

    def checksum(self, value):
        return self._("cH", b"C", value)

    def reset(self):
        return self._("c", b"E")

    def release(self):
        return self._("c", b"F")

    def internal(self):
        return self._("c", b"N")

    def resident(self, length, view=RES_VIEW, base=RES_BASE):
        return self._("cBHH", b"V", view, base, length)

    def bytes(self):
        return bytes(self.b) + b"."


# --- Stories -----------------------------------------------------------------

A0 = "abcdefghijklmnopqrstuvwxyz"
A1 = A0.upper()
A2 = " \n0123456789.,!?_#'\"/\\-:()"


def zchars(text):
    """Z-characters of `text` (shifts and escapes; no abbreviations)."""
    out = []
    for ch in text:
        if ch == " ":
            out.append(0)
        elif ch in A0:
            out.append(6 + A0.index(ch))
        elif ch in A1:
            out += [4, 6 + A1.index(ch)]
        elif ch in A2[2:] or ch == "\n":
            out += [5, A2.index(ch) + 6 if ch != "\n" else 7]
        else:
            c = ord(ch)
            out += [5, 6, c >> 5, c & 31]
    return out


def zwords(chars, pad=5):
    """Pack Z-characters into big-endian words, the last with bit 15."""
    chars = list(chars)
    while len(chars) % 3 or not chars:
        chars.append(pad)
    out = bytearray()
    for k in range(0, len(chars), 3):
        w = chars[k] << 10 | chars[k + 1] << 5 | chars[k + 2]
        if k + 3 == len(chars):
            w |= 0x8000
        out += struct.pack(">H", w)
    return bytes(out)


def ztext(text):
    return zwords(zchars(text))


class Story:
    """A synthetic V3 story: header, then the regions the case fills."""

    def __init__(self, size=4096, static=0x0800, globals_at=0x0100, objects_at=0x0300,
                 dictionary=0, abbreviations=0x0040, high=None):
        self.m = bytearray(size)
        self.m[0] = 3
        self.static = static
        self.set16(0x04, high if high is not None else static)
        self.set16(0x08, dictionary)
        self.set16(0x0A, objects_at)
        self.set16(0x0C, globals_at)
        self.set16(0x0E, static)
        self.set16(0x18, abbreviations)
        self.set16(0x1A, size // 2)
        self.globals_at = globals_at
        self.objects_at = objects_at

    def set16(self, at, v):
        self.m[at:at + 2] = struct.pack(">H", v & 0xFFFF)

    def put(self, at, data):
        if at + len(data) > len(self.m):
            raise ValueError("data past the story's end at %04Xh" % at)
        self.m[at:at + len(data)] = data

    def start(self, at):
        self.set16(0x06, at)

    def glob(self, index, value):
        self.set16(self.globals_at + 2 * index, value)

    def checksum(self):
        end = (self.m[0x1A] << 9) | (self.m[0x1B] << 1)
        total = sum(self.m[64:end]) & 0xFFFF
        self.set16(0x1C, total)
        return total

    def objects(self, entries, defaults=()):
        """entries: [(attrs32, parent, sibling, child, prop_address)]."""
        at = self.objects_at
        for k in range(31):
            self.set16(at + 2 * k, defaults[k] if k < len(defaults) else 0)
        at += 62
        for attrs, parent, sibling, child, props in entries:
            self.m[at:at + 9] = struct.pack(">IBBBH", attrs, parent, sibling, child, props)
            at += 9
        return at

    def properties(self, at, name, props):
        """name: text; props: [(number, bytes)] in descending order."""
        words = ztext(name) if name else b""
        data = bytearray([len(words) // 2]) + words
        for number, value in props:
            data.append(((len(value) - 1) << 5) | number)
            data += value
        data.append(0)
        self.put(at, data)
        return at + len(data)

    def dictionary(self, at, separators, words, entry_length=7, unsorted=False):
        """words: [text]; keys encoded as the Z-machine standard says."""
        keys = sorted(dict_key(w) for w in words)
        if unsorted:
            keys = list(reversed(keys))
        data = bytearray([len(separators)]) + separators.encode("latin-1")
        data.append(entry_length)
        count = -len(keys) if unsorted else len(keys)
        data += struct.pack(">h", count)
        for key in keys:
            data += key + bytes(entry_length - 4)
        self.put(at, data)
        self.set16(0x08, at)
        return at + len(data)

    def bytes(self):
        return bytes(self.m)


def dict_key(word):
    """The standard V3 dictionary key: six Z-characters padded with 5."""
    chars = []
    for ch in word:
        z = zchars(ch)
        if len(chars) + len(z) > 6:
            break
        chars += z
        if len(chars) >= 6:
            break
    chars = (chars + [5] * 6)[:6]
    w1 = chars[0] << 10 | chars[1] << 5 | chars[2]
    w2 = chars[3] << 10 | chars[4] << 5 | chars[5] | 0x8000
    return struct.pack(">HH", w1, w2)


SMALL, VARIABLE, LARGE = "s", "v", "l"


def s(v):
    return (SMALL, v)


def v(n):
    return (VARIABLE, n)


def lg(x):
    return (LARGE, x)


class Asm:
    """A V3 assembler for the cases: instructions by form, labels for
    branches (two-byte form unless a return form or `short`)."""

    def __init__(self, story, at):
        self.story = story
        self.at = at
        self.labels = {}
        self.fixups = []

    def here(self):
        return self.at

    def label(self, name):
        self.labels[name] = self.at
        return self

    def byte(self, *data):
        self.story.put(self.at, bytes(data))
        self.at += len(data)
        return self

    def routine(self, defaults=()):
        """A routine header at an even address; its packed address."""
        if self.at & 1:
            self.byte(0)
        start = self.at
        self.byte(len(defaults))
        for d in defaults:
            self.byte(d >> 8 & 0xFF, d & 0xFF)
        return start // 2

    def _tail(self, store, branch):
        if store is not None:
            self.byte(store)
        if branch is not None:
            sense, target = branch[0], branch[1]
            short = len(branch) > 2 and branch[2]
            if target in (0, 1) and not isinstance(target, str):
                self.byte((0x80 if sense else 0) | 0x40 | target)
            elif isinstance(target, str):
                self.fixups.append((self.at, sense, target, short))
                self.byte(0, 0) if not short else self.byte(0)
            else:
                off = target  # a raw offset
                if short:
                    self.byte((0x80 if sense else 0) | 0x40 | (off & 0x3F))
                else:
                    self.byte((0x80 if sense else 0) | (off >> 8 & 0x3F), off & 0xFF)
        return self

    def _operand(self, op):
        kind, val = op
        if kind == LARGE:
            self.byte(val >> 8 & 0xFF, val & 0xFF)
        else:
            self.byte(val & 0xFF)

    def op2(self, num, a, b, store=None, branch=None, form="auto"):
        if form == "auto":
            form = "long" if a[0] != LARGE and b[0] != LARGE else "var"
        if form == "long":
            self.byte((0x40 if a[0] == VARIABLE else 0) | (0x20 if b[0] == VARIABLE else 0) | num)
            self._operand(a)
            self._operand(b)
            return self._tail(store, branch)
        return self.var(num, [a, b], store, branch, two=True)

    def var(self, num, operands, store=None, branch=None, two=False, types=None):
        self.byte((0xC0 if two else 0xE0) | num)
        if types is None:
            t = 0
            for k in range(4):
                code = {LARGE: 0, SMALL: 1, VARIABLE: 2}[operands[k][0]] if k < len(operands) else 3
                t |= code << (6 - 2 * k)
        else:
            t = types
        self.byte(t)
        for op in operands:
            self._operand(op)
        return self._tail(store, branch)

    def op1(self, num, a, store=None, branch=None):
        code = {LARGE: 0, SMALL: 1, VARIABLE: 2}[a[0]]
        self.byte(0x80 | code << 4 | num)
        self._operand(a)
        return self._tail(store, branch)

    def op0(self, num, branch=None, text=None):
        self.byte(0xB0 | num)
        if text is not None:
            data = ztext(text) if isinstance(text, str) else text
            self.byte(*data)
        return self._tail(None, branch)

    def resolve(self):
        for at, sense, name, short in self.fixups:
            after = at + (1 if short else 2)
            off = self.labels[name] - after + 2
            if short:
                assert 2 <= off < 64, off
                self.story.m[at] = (0x80 if sense else 0) | 0x40 | off
            else:
                off &= 0x3FFF
                self.story.m[at] = (0x80 if sense else 0) | off >> 8
                self.story.m[at + 1] = off & 0xFF
        return self


# Opcode numbers.
JE, JL, JG, DEC_CHK, INC_CHK, JIN, TEST, OR, AND, TEST_ATTR, SET_ATTR, CLEAR_ATTR, \
    STORE, INSERT_OBJ, LOADW, LOADB, GET_PROP, GET_PROP_ADDR, GET_NEXT_PROP, ADD, SUB, \
    MUL, DIV, MOD, CALL_2S = range(1, 26)
JZ, GET_SIBLING, GET_CHILD, GET_PARENT, GET_PROP_LEN, INC, DEC, PRINT_ADDR, CALL_1S, \
    REMOVE_OBJ, PRINT_OBJ, RET, JUMP, PRINT_PADDR, LOAD, NOT = range(16)
RTRUE, RFALSE, PRINT, PRINT_RET, NOP, SAVE, RESTORE, RESTART, RET_POPPED, POP, QUIT, \
    NEW_LINE, SHOW_STATUS, VERIFY = range(14)
CALL, STOREW, STOREB, PUT_PROP, SREAD, PRINT_CHAR, PRINT_NUM, RANDOM, PUSH, PULL = range(10)
