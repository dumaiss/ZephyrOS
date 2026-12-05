"""West of House on the Mk2 production image, with disjoint turn timings.

Build ../WestOfHouse/app against the current Mk2 SDK first. The existing
read-only woh_probe telemetry supplies input boundaries; guarded calls to
its real game_step/render functions supply inclusive VM/render intervals.
Overall includes command echo, OS work and all residual controller work.
The transcript (the probe's narrative byte count and hash after each turn)
equals libzvm's C core playing the same story through the same inputs
(tests/zvm/zvmcase.py).  WOH_ACCEPTANCE_OUTPUT selects an optional JSON
result path.
"""
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from replay import board_replay, process_here, shell_process  # noqa: E402
from z80sim import SoundPeer, read_symbols  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent / "zvm"))
import exepack  # noqa: E402
import zvmcase  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
APP = Path(os.environ.get("WOH_APP", ROOT.parent / "WestOfHouse/app"))
EXE = APP / "build/target/user/woh.exe"
MAP = APP / "build/target/user/woh/woh.map"
PLACEMENT = APP / "build/target/user/woh/place/placement.json"
ARCHIVE = APP / "build/WestOfHouse/WOH.KPR"
SCENES = APP.parent / "build/assets/runtime/scenes"
IMAGE = ROOT / "build-mk2/konaos-mk2.bin"
PAGE = 0x2000
LIMIT = 400_000_000


def segment_signatures(names, size=16):
    """{address: bytes} for the functions `names` the placer put in a
    CODE segment: their first `size` bytes from the segment's payload in
    the EXE (16: SDCC's frame prologues alone match other functions at
    the same address in another segment).  Every overlay of a CODE zone is linked at the zone's base,
    so a PC there names a function only while the zone shows its
    segment."""
    data = EXE.read_bytes()
    header = exepack.parse_header(data)
    rows = {}
    table = header["segment_table_offset"]
    for i in range(header["segment_count"]):
        row = data[table + 16 * i:table + 16 * (i + 1)]
        rows[row[0]] = (int.from_bytes(row[8:12], "little"),
                        int.from_bytes(row[12:14], "little"))
    placement = json.loads(PLACEMENT.read_text())
    ids = {seg["name"]: seg["id"] for seg in placement["segments"]}
    where = {Path(path).name.split("_", 1)[-1][:-4]: segment
             for path, segment in placement["units"].items()}
    out = {}
    for line in MAP.read_text().splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in names:
            address, module = int(parts[0], 16), parts[2]
            segment = where.get(module, "permanent")
            if segment != "permanent":
                offset, base = rows[ids[segment]]
                at = offset + address - base
                out[address] = data[at:at + size]
    return out


def oracle_transcripts(tmp, commands):
    """libzvm's (narrative byte count, djb2 hash) at the startup input and
    after each command, for the story West of House plays."""
    data = zvmcase.LIBZVM.joinpath("build/ZORK1.Z3").read_bytes()
    end = (data[0x1A] << 9) | (data[0x1B] << 1)
    sc = zvmcase.Script().memory(len(data)).checksum(sum(data[64:end]) & 0xFFFF)
    sc.output()
    for command in commands:
        sc.until(500, 4000).input(command)
    sc.until(500, 4000)
    out, count, value = [], 0, 5381
    for record in zvmcase.run_oracle(zvmcase.build_oracle(tmp), data, sc.bytes(), tmp):
        if record[0] == "o" and record[1] == 0:
            count += 1
            value = (value * 33 + record[2]) & 0xFFFFFFFF
        elif record[0] == "U":
            out.append((count, value))
    return out


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class TestWoH(unittest.TestCase):
    def test_turns_report_vm_render_and_overall(self):
        for path in (IMAGE, EXE, MAP, ARCHIVE):
            if not path.is_file():
                self.fail("build Mk2 and WestOfHouse/app first: %s" % path)
        with tempfile.TemporaryDirectory(prefix="woh-acceptance-") as tmp:
            replay = board_replay("mk2", {}, tmp)
            z = replay.make_cpu()
            z.sound_peer = SoundPeer()
            vdp = z.vdp_peer
            # The frame clock is off: S#2's VR toggles on each read, so a
            # wait for the vertical blank (gfx_show_page) returns.
            status, vr = vdp.status_read, [0]

            def status_read():
                value = status()
                if (vdp.regs[15] & 0x0F) == vdp.STATUS2_SELECT:
                    vr[0] ^= 1
                    value = (value & ~0x40) | (0x40 if vr[0] else 0)
                return value
            vdp.status_read = status_read

            def check_screen(s):
                """The shown page holds the pair's scene (or the
                background without artwork) and the divider under it."""
                page = vdp.vram[vdp.shown_page << 16:(vdp.shown_page << 16) + 160 * 256]
                art = SCENES / ("room-%d-state-%d.img" % (s["room"], s["scene_state"]))
                want = art.read_bytes()[16:] if art.is_file() else bytes([0x18]) * 40704
                self.assertEqual(page[:40704], want, "the shown scene")
                self.assertEqual(set(page[40704:]), {0x38}, "the divider")
            z.hid.fs2_add("WOH.EXE", EXE.read_bytes())
            z.hid.fs2_add("WOH.KPR", ARCHIVE.read_bytes())
            replay.run_to_pattern(z, r"\n/> $")
            shell = shell_process(replay, z)
            syms = read_symbols(str(MAP))
            probe = syms["_woh_probe"]

            def nucleus(name, size=1):
                at = replay.syms[name] if isinstance(name, str) else name
                base = (z.mapper.entries[at >> 13] << 13) | (at & 0x1FFF)
                return bytes(z.phys[base:base + size])

            measured = ["_game_step", "_key_pending"] + [
                "_render_" + name for name in
                ("title", "game_screen", "scene", "panel", "prompt")]
            signatures = segment_signatures(measured)

            def mine():
                pid = process_here(replay, z)
                if pid is None or pid == shell:
                    return False
                # A measured function in a CODE segment is the PC only
                # while the zone shows that segment: its own bytes.
                if z.pc in signatures:
                    want = signatures[z.pc]
                    return bytes(z.rd(z.pc + i)
                                 for i in range(len(want))) == want
                if 0x8000 <= z.pc < 0xC000:
                    return True
                # Elsewhere the PC is the app's own permanent page.
                at = replay.syms["_kos_dat_images"] + 8 * pid + (z.pc >> 13)
                return z.mapper.entries[8 + (z.pc >> 13)] == nucleus(at)[0]

            def state():
                b = bytes(z.rd(probe + i) for i in range(32))
                self.assertEqual(b[:4], b"WOH0")
                word = lambda n: int.from_bytes(b[n:n + 2], "little")
                return dict(waiting=b[4], epoch=word(5), room=word(7),
                            scene_state=word(9), commands=word(17),
                            output_bytes=int.from_bytes(b[19:23], "little"),
                            output_hash=int.from_bytes(b[23:27], "little"),
                            title=b[31])

            # SDCC callees pop stack arguments: panel/prompt take one
            # stack byte; the other measured calls use registers only.
            functions = {syms["_game_step"]: ("vm", 0)}
            functions.update({syms["_render_" + name]:
                              ("render", int(name in ("panel", "prompt")))
                              for name in ("title", "game_screen", "scene",
                                           "panel", "prompt")})
            key = syms["_key_pending"]
            frames = []
            totals = {"vm": 0, "render": 0}
            calls = {"vm": 0, "render": 0}

            def phase(epoch=None, title=False):
                start = z.tstates
                before = dict(totals)
                before_calls = dict(calls)

                def hook(_step):
                    if not mine():
                        return None
                    if frames and (z.pc, z.sp) == frames[-1][:2]:
                        _, _, kind, began = frames.pop()
                        if not frames:
                            totals[kind] += z.tstates - began
                            calls[kind] += 1
                    # IRQ return to an entry PC is still the same call.
                    if z.pc in functions and not (
                            frames and frames[-1][0] == z.rd16(z.sp) and
                            frames[-1][1] == ((z.sp + 2 +
                                functions[z.pc][1]) & 0xFFFF)):
                        kind, popped = functions[z.pc]
                        frames.append((z.rd16(z.sp),
                                       (z.sp + 2 + popped) & 0xFFFF,
                                       kind, z.tstates))
                    if z.pc == key and not frames:
                        s = state()
                        if (s["title"] if title else
                                s["waiting"] and s["epoch"] >= epoch):
                            return True
                    return set(functions) | {key} | {f[0] for f in frames}

                self.assertIsNotNone(replay.drive(
                    z, LIMIT, set(functions) | {key}, hook),
                    "WoH did not reach an input boundary: " +
                    "".join(z.glyphs)[-200:] + repr((hex(z.pc), hex(z.sp), frames)))
                overall = z.tstates - start
                vm = totals["vm"] - before["vm"]
                render = totals["render"] - before["render"]
                self.assertLessEqual(vm + render, overall)
                return dict(vm=vm, render=render, overall=overall,
                            other=overall - vm - render,
                            vm_calls=calls["vm"] - before_calls["vm"],
                            render_calls=calls["render"] - before_calls["render"],
                            state=state())

            free = sum(b == 0 for b in nucleus("_kos_page_owner", 64))
            z.hid.hid_queue.extend(b"/fs/woh.exe /fs/WOH.KPR\r")
            title = phase(title=True)
            z.hid.hid_queue.extend(b" ")
            startup = phase(epoch=1)
            self.assertEqual(startup["state"]["room"], 180)
            check_screen(startup["state"])
            commands = ("look", "inventory", "north")
            transcripts = oracle_transcripts(tmp, commands)
            self.assertEqual((startup["state"]["output_bytes"],
                              startup["state"]["output_hash"]), transcripts[0])
            rows = []
            for index, command in enumerate(commands, 1):
                z.hid.hid_queue.extend(command.encode("ascii") + b"\r")
                result = phase(epoch=index + 1)
                self.assertEqual(result["state"]["commands"], index)
                self.assertFalse(z.hid.hid_queue)
                self.assertGreater(result["vm"], 0)
                self.assertGreater(result["render"], 0)
                if index < 3:
                    self.assertEqual(result["state"]["room"], 180)
                else:
                    self.assertNotEqual(result["state"]["room"], 180)
                self.assertEqual((result["state"]["output_bytes"],
                                  result["state"]["output_hash"]),
                                 transcripts[index], "the transcript after " + command)
                check_screen(result["state"])
                rows.append(dict(command=command, **result))
            z.hid.hid_queue.extend(b"\x11")  # Ctrl-Q, not a story command.
            since = len(z.glyphs)
            replay.run_to_pattern(z, r"\n/> $", limit=LIMIT, since=since)
            trace = "".join(z.glyphs[since:])
            self.assertIn("woh: finished", trace)
            self.assertNotIn("[exit", trace)
            self.assertEqual(sum(b == 0 for b in nucleus("_kos_page_owner", 64)),
                             free)
            result = dict(board="mk2", image_sha256=digest(IMAGE),
                          exe_sha256=digest(EXE), archive_sha256=digest(ARCHIVE),
                          boundaries="game_step inclusive; render title/game_screen/scene/panel/prompt inclusive; overall input enqueue to next waiting epoch",
                          title=title, startup=startup, turns=rows)
            output = os.environ.get("WOH_ACCEPTANCE_OUTPUT")
            if output:
                Path(output).write_text(json.dumps(result, indent=2) + "\n")
            for row in rows:
                sys.stderr.write("\nWoH %s: VM %d T, render %d T, overall %d T\n" %
                                 (row["command"], row["vm"], row["render"],
                                  row["overall"]))
