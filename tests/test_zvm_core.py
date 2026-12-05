"""Differential test of the Z80 assembly Z-machine core in West of House.

West of House (../WestOfHouse/app, built against the current Mk2 SDK)
runs on the Mk2 production image in the simulator through the acceptance
walkthrough (`/fs/woh.exe /fs/WOH.KPR`, space, look, inventory, north) and
then libzvm's 21-command list (libzvm/tests/test_compact_story.c).
libzvm's C core plays the same story through the same inputs on the host
(tests/zvm/zvmcase.py, the oracle).  At every input the core's state is
read from the map's symbols and the bound context (status, error, PC,
fault and previous address, fault opcode, evaluation stack, frames,
locals, random state, pending input), the dynamic memory from the
resident area's segment object below its end and from the story object's
pages above it (through the views' page lists in kos_views), and the
output from a tap on the output callback's entry;
every field must equal the oracle's.

Run with: python3 -m unittest tests.test_zvm_core -v
"""
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE / "zvm"))
from replay import board_replay, process_here, shell_process  # noqa: E402
from z80sim import SoundPeer, read_symbols  # noqa: E402
import zvmcase as Z  # noqa: E402
import test_woh_acceptance as W  # noqa: E402

STORY = Path(os.environ.get("WOH_STORY", Z.LIBZVM / "build/ZORK1.Z3"))
WALK = ("look", "inventory", "north")
COMMANDS = ("look", "open mailbox", "read leaflet", "north", "east", "open window",
            "enter window", "west", "take lamp", "turn on lamp", "look", "inventory",
            "south", "east", "west", "score", "diagnose", "wait", "xyzzy", "quit", "yes")
PG_LOG, PG_BAD = 0xFD, 0xFE
GAME_MAPPED = 1105          # offsetof(game_t, mapped): the vm, reader, source, file, ...
MS_VIEWS, MS_PAGE_VIEW, MS_COUNT = 4, 81, 97
LIMIT = 1_500_000_000


def story_checksum(data):
    end = (data[0x1A] << 9) | (data[0x1B] << 1)
    return sum(data[64:end]) & 0xFFFF


def oracle_epochs(tmp, data, inputs):
    """The oracle's (dump, internal, output) at every input wait."""
    static = (data[0x0E] << 8) | data[0x0F]
    sc = Z.Script().memory(len(data)).checksum(story_checksum(data)).output()
    for line in inputs:
        sc.until(500, 4000).dump(static).internal().input(line)
    sc.until(500, 4000).dump(static).internal()
    records = Z.run_oracle(Z.build_oracle(tmp), data, sc.bytes(), tmp)
    epochs, out = [], []
    k = 0
    while k < len(records):
        r = records[k]
        if r[0] == "o":
            out.append((r[1], r[2]))
        elif r[0] == "D":
            epochs.append(dict(dump=r, internal=records[k + 1][1], output=out))
            out = []
            k += 1
        k += 1
    return epochs


class TargetState:
    """The core's state read from West of House's memory in the simulator."""

    def __init__(self, z, syms, nucleus, kos_views):
        self.z, self.s, self.nucleus, self.kos_views = z, syms, nucleus, kos_views

    def rd(self, a):
        return self.z.rd(a)

    def rd16(self, a):
        return self.z.rd(a) | self.z.rd(a + 1) << 8

    def logical(self, pg, native, log):
        if pg >= PG_LOG:
            return self.rd16(log) | self.rd(log + 2) << 16
        win = self.rd(self.s["zc_pcwin"])
        return pg << 13 | ((native >> 8) - win & 0x1F) << 8 | native & 0xFF

    def opcode(self):
        raw = self.rd(self.s["zc_raw"])
        if raw < 0x80:
            return raw & 0x1F
        if raw < 0xC0:
            return (raw & 0x0F) + (176 if raw & 0x30 == 0x30 else 128)
        return (raw & 0x1F) + (224 if raw & 0x20 else 0)

    def dump(self, static):
        s = self.s
        pc = self.logical(self.rd(s["zc_pcpg"]), self.rd16(s["zc_pc"]), s["zc_badpc"])
        fault = self.logical(self.rd(s["zc_ipg"]), self.rd16(s["zc_istart"]), s["zc_ilog"])
        prev = self.logical(self.rd(s["zc_ppg"]), self.rd16(s["zc_iprev"]), s["zc_plog"])
        mem = []
        for a in range(static):
            mem += [0, self.byte(a)]
        return ("D", self.rd(s["zc_status"]), self.rd(s["zc_error"]), pc, fault,
                self.opcode(), prev, tuple(mem))

    def byte(self, a):
        """Dynamic byte `a`: the resident area's segment object (its CODE
        view's pages) below the area's end, else the story object's page."""
        s = self.s
        if a >> 8 < self.rd(s["zc_reshi"]):
            view = self.rd(s["zc_resview"])
            page = a >> 13
        else:
            game = s["_game"]
            slot = self.rd(game + GAME_MAPPED + MS_PAGE_VIEW + (a >> 13))
            view = self.rd(game + GAME_MAPPED + MS_VIEWS + 6 * slot)
            page = 0
        record = self.nucleus(self.kos_views + 13 * (view >> 3), 13)
        physical = record[7 + page]
        return self.z.phys[physical * 0x2000 + (a & 0x1FFF)]

    def internal(self):
        s = self.s
        rd, rd16 = self.rd, self.rd16
        stk = rd16(s["zc_stk"])
        spn = (rd16(s["zc_sp"]) - stk) // 2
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
        return dict(stack=[rd16(stk + 2 * k) for k in range(spn)], frames=out,
                    random=rd16(vm + 7), text=rd16(vm + 9), parse=rd16(vm + 11),
                    pending=rd(vm + 13))


class TestZvmCore(unittest.TestCase):
    def test_walkthrough_and_command_list_equal_the_oracle(self):
        for path in (W.IMAGE, W.EXE, W.MAP, W.ARCHIVE, STORY):
            if not path.is_file():
                self.fail("build Mk2 and WestOfHouse/app first: %s" % path)
        data = STORY.read_bytes()
        static = (data[0x0E] << 8) | data[0x0F]
        inputs = WALK + COMMANDS
        with tempfile.TemporaryDirectory(prefix="zvm-core-") as tmp:
            want = oracle_epochs(tmp, data, inputs)
            got, stalled = self.target_epochs(tmp, static, inputs, len(want))
        for k, (w, g) in enumerate(zip(want, got)):
            turn = "startup" if k == 0 else inputs[k - 1]
            text = bytes(b for c, b in w["output"] if c == 0).decode("latin-1")
            for field in ("output", "internal"):
                if w[field] != g[field]:
                    self.fail("turn %d (%s): %s differs\n oracle %r\n target %r\n oracle "
                              "transcript:\n%s" % (k, turn, field, w[field], g[field], text))
            if w["dump"] != g["dump"]:
                self.fail("turn %d (%s): %s\n oracle transcript:\n%s" % (
                    k, turn, describe(w["dump"], g["dump"]), text))
        if stalled:
            k = len(got)
            w = want[k]
            self.fail("West of House did not reach input %d (after %s): the core stopped "
                      "%s\n oracle output:\n%s\n target output:\n%s" % (
                          k, inputs[k - 1], stalled, bytes(b for c, b in w["output"]
                                                           if c == 0).decode("latin-1"),
                          bytes(b for c, b in self.partial if c == 0).decode("latin-1")))

    def target_epochs(self, tmp, static, inputs, count):
        replay = board_replay("mk2", {}, tmp)
        z = replay.make_cpu()
        z.vdp_peer.frame_period = 10_000_000 // 60
        z.sound_peer = SoundPeer()
        z.hid.fs2_add("WOH.EXE", W.EXE.read_bytes())
        z.hid.fs2_add("WOH.KPR", W.ARCHIVE.read_bytes())
        replay.run_to_pattern(z, r"\n/> $")
        shell = shell_process(replay, z)
        syms = read_symbols(str(W.MAP))
        probe = syms["_woh_probe"]

        def nucleus(name_or_at, size=1):
            at = replay.syms[name_or_at] if isinstance(name_or_at, str) else name_or_at
            base = (z.mapper.entries[at >> 13] << 13) | (at & 0x1FFF)
            return bytes(z.phys[base:base + size])

        signatures = W.segment_signatures(["_key_pending"])

        def mine():
            pid = process_here(replay, z)
            if pid is None or pid == shell:
                return False
            if z.pc in signatures:
                want = signatures[z.pc]
                return bytes(z.rd(z.pc + i) for i in range(len(want))) == want
            if 0x8000 <= z.pc < 0xC000:
                return True
            at = replay.syms["_kos_dat_images"] + 8 * pid + (z.pc >> 13)
            return z.mapper.entries[8 + (z.pc >> 13)] == nucleus(at)[0]

        state = TargetState(z, syms, nucleus, replay.syms["_kos_views"])
        tap, key = syms["_game_output"], syms["_key_pending"]
        output = []
        epochs = []

        def waiting():
            b = bytes(z.rd(probe + i) for i in range(8))
            return b[4], b[5] | b[6] << 8, z.rd(probe + 31)

        def phase(until_epoch=None, title=False):
            def hook(_step):
                if not mine():
                    return None
                if z.pc == tap:
                    channel, byte = z.rd(z.sp + 2), z.rd(z.sp + 3)
                    z.step()
                    if tap < z.pc <= tap + 4:  # its first instruction ran: not an interrupt
                        output.append((channel, byte))
                    return None
                wait, epoch, shown = waiting()
                if title and shown:
                    return True
                if not title and wait and epoch >= until_epoch:
                    return True
                return None
            return replay.drive(z, LIMIT, {tap, key}, hook) is not None

        z.hid.hid_queue.extend(b"/fs/woh.exe /fs/WOH.KPR\r")
        self.assertTrue(phase(title=True), "West of House did not show its title")
        z.hid.hid_queue.extend(b" ")
        for k in range(count):
            if not phase(until_epoch=k + 1):
                self.partial = list(output)
                return epochs, "with status %d, error %d (PC %05Xh)" % (
                    z.rd(syms["zc_status"]), z.rd(syms["zc_error"]),
                    state.dump(0)[3])
            epochs.append(dict(dump=state.dump(static), internal=state.internal(),
                               output=list(output)))
            del output[:]
            if k < len(inputs):
                z.hid.hid_queue.extend(inputs[k].encode("ascii") + b"\r")
        return epochs, None


def describe(a, b):
    out = []
    names = ("op", "status", "error", "pc", "fault", "opcode", "previous")
    for k, (x, y) in enumerate(zip(a, b)):
        if x == y:
            continue
        if isinstance(x, tuple):
            diffs = [(i // 2, x[i], y[i]) for i in range(len(x)) if x[i] != y[i]]
            out.append("memory: " + ", ".join("%04Xh=%d/%d" % d for d in diffs[:12]) +
                       " (%d bytes)" % len(diffs))
        else:
            out.append("%s: oracle %r, target %r" % (names[k], x, y))
    return "; ".join(out)


if __name__ == "__main__":
    unittest.main()
