"""libsnd PCM playback (snd_pcm_*) on the production image.

Runs tests/snd/sndpcm.c from the card with the emulated Afternoon Blend
card, the CTC and the IOC card peer (tests/snd_harness.py), and checks the
DAC's byte stream against the stream's samples for both codecs, looping,
an early stop and the smallest staging buffer, plus the state every exit
leaves: the RT interrupt released and the DAC at its midpoint.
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

import pcmconv  # noqa: E402
from snd_harness import SndReplay  # noqa: E402

EXE = os.path.join(ROOT, "build-mk2", "sys", "user", "sndpcm.exe")
DAC = 0xE4
RT_VECTOR = 0xEF08
RT_IDLE = 0xEF0B
BUDGET = 2_000_000_000
END = r"pcm: (end|open|snd_open|pcm_open -)[^\n]*\n"


def samples(count):
    """Every decoder path: smooth runs (nibbles), jumps (escapes in both
    nibble positions), a noisy stretch (raw blocks), and a count that is
    not a multiple of 256."""
    out = bytearray()
    value = 0x80
    i = 0
    while len(out) < count:
        if (i // 700) % 3 == 2:
            value = (i * 89 + (i >> 3) * 31) & 0xFF        # noise
        elif i % 97 == 0:
            value = (value + 0x55) & 0xFF                   # a jump
        else:
            value = (value + ((i * 5) % 15) - 7) & 0xFF     # small steps
        out.append(value)
        i += 1
    return bytes(out)


def mixed_blocks(count):
    """Whole blocks of each decoder path in turn: smooth (every delta a
    nibble: a 128-byte body, the escape-free loop), jumpy (escapes in both
    nibble positions) and noise (a raw block); `count` samples, cut inside
    a block."""
    out = bytearray()
    value = 0x80
    i = 0
    while len(out) < count:
        kind = (i // 256) % 3
        if kind == 0:
            value = (value + ((i * 7) % 15) - 7) & 0xFF
        elif kind == 1:
            value = (value + (0x41 if i % 37 == 0 else 3)) & 0xFF
        else:
            value = (i * 89 + (i >> 3) * 31) & 0xFF
        out.append(value)
        i += 1
    return bytes(out)


def decoded(payload):
    """The payload's samples through pcmconv.decode_block, and the kinds
    seen: 0 raw, 127 an escape-free body, 1 any other DPCM4 body."""
    out = bytearray()
    kinds = set()
    at = 0
    pred = 0x80
    while at < len(payload):
        kinds.add(0 if payload[at] == 0 else
                  127 if payload[at + 1] == 127 else 1)
        block, at = pcmconv.decode_block(payload, at, pred)
        out += block
        pred = block[-1]
    return bytes(out), kinds


def reads_of(payload, size):
    """The reads a staging buffer of `size` takes for one pass: a read
    whenever staging is short of the next block, the rest moved to its
    start and the room behind it in whole 512-byte units, never past the
    payload."""
    head = tail = reads = at = 0
    unread = len(payload)
    while at < len(payload):
        need = 257 if payload[at] == 0 else payload[at + 1] + 3
        while tail - head < need:
            tail -= head
            head = 0
            want = min((size - tail) & ~511, unread)
            reads += 1
            tail += want
            unread -= want
        head += need
        at += need
    return reads


def stream(data, codec, rate=16000):
    if codec == pcmconv.CODEC_U8:
        return pcmconv.pack_header(rate, len(data), "T") + data
    blocks = []
    pred = 0x80
    for at in range(0, len(data), pcmconv.BLOCK):
        block = data[at:at + pcmconv.BLOCK]
        block += bytes([block[-1]]) * (pcmconv.BLOCK - len(block))
        blocks.append(pcmconv.encode_block(block, pred))
        pred = block[-1]
    payload = b"".join(blocks)
    return pcmconv.pack_header(rate, len(data), "T", codec,
                               len(payload)) + payload


from cpu_fixture import flat_machine, flat_memory


@require(os.path.isfile(EXE), "run make")
class TestPcmHandler(unittest.TestCase):
    def machine(self):
        from z80sim import read_symbols
        syms = read_symbols(os.path.join(ROOT, 'build-mk2/sys/user/sndpcm/sndpcm.map'))
        import exepack
        with open(EXE, 'rb') as source:
            image = source.read()
        header = exepack.parse_header(image)
        at = header['primary_payload_offset']
        payload = image[at:at + header['image_size']]
        z = flat_machine(bytes(65536))
        flat_memory(z)[0x100:0x100 + len(payload)] = payload
        lo, hi = syms['_snd_pcm_rt_image'], syms['_snd_pcm_rt_image_end']
        flat_memory(z)[0xFC10:0xFC10 + hi - lo] = flat_memory(z)[lo:hi]
        return z, syms

    def invoke(self, z, pc):
        z.pc, z.sp = pc, 0x9000
        z.push16(0x4000)
        start = z.tstates
        untaken = 0
        for _ in range(1000):
            if z.pc == 0x4000:
                break
            op = z.rd(z.pc)
            # The core charges the 12 T taken cost to every conditional
            # JR. This fragment's hardware count removes the extra 5 T.
            condition = {0x20: not (z.f & 0x40), 0x28: bool(z.f & 0x40),
                         0x30: not (z.f & 1), 0x38: bool(z.f & 1)}
            if op in condition and not condition[op]:
                untaken += 1
            z.step()
        self.assertEqual(z.pc, 0x4000)
        self.assertEqual(z.sp, 0x9000)
        return z.tstates - start - 5 * untaken

    def test_sample_page_and_replay_preserve_registers_and_have_bounded_cost(self):
        for low, wr, expected in ((0, 0xFB, 107), (255, 0xFB, 175),
                                  (255, 0xF1, 197)):
            with self.subTest(low=low, wr=wr):
                z, syms = self.machine()
                flat_memory(z)[0xFC12:0xFC14] = bytes([low, 0xF0])
                at = 0xFC10 + syms['_snd_pcm_rt_wr'] - syms['_snd_pcm_rt_image'] + 1
                flat_memory(z)[at] = wr
                flat_memory(z)[0xFC04] = 255
                z.a, z.f, z.bc, z.de, z.hl = 0x12, 0x93, 0x3456, 0x789A, 0xBCDE
                z.alt_a, z.alt_f = 0xA7, 0xB8
                elapsed = self.invoke(z, 0xFC10)
                self.assertEqual(elapsed + 11, expected)
                self.assertEqual((z.a, z.f, z.bc, z.de, z.hl, z.alt_a, z.alt_f),
                                 (0x12, 0x93, 0x3456, 0x789A, 0xBCDE, 0xA7, 0xB8))
                self.assertEqual(flat_memory(z)[0xFC04], 0 if wr == 0xF1 else 255)

    def test_foreground_widens_replay_wrap_and_separates_drain(self):
        z, syms = self.machine()
        flat_memory(z)[0xFC13] = 0xF0
        flat_memory(z)[syms['_snd_pcm_seen_rd']] = 0xF0
        flat_memory(z)[syms['_snd_pcm_ring_end']] = 0xFC
        flat_memory(z)[syms['_snd_pcm_seen_under']] = 250
        flat_memory(z)[0xFC04:0xFC08] = bytes([3, 0, 0, 0])
        self.invoke(z, syms['_snd_pcm_count'])
        self.assertEqual(flat_memory(z)[0xFC05], 1)
        report = syms['_snd_pcm_report']
        self.assertEqual(int.from_bytes(flat_memory(z)[report + 5:report + 9], 'little'), 9 * 256)
        flat_memory(z)[syms['_snd_pcm_closed']] = 1
        flat_memory(z)[0xFC04] = 5
        self.invoke(z, syms['_snd_pcm_count'])
        self.assertEqual(int.from_bytes(flat_memory(z)[report + 5:report + 9], 'little'), 9 * 256)
        self.assertEqual(int.from_bytes(flat_memory(z)[0xFC06:0xFC08], 'little'), 2)


@require(os.path.isfile(EXE), "run make")
class TestSndPcm(SndReplay):

    def play(self, pcm, mode=""):
        with open(EXE, "rb") as handle:
            files = {"SNDPCM.EXE": handle.read(), "T.PCM": pcm}
        command = "/fs/sndpcm.exe /fs/t.pcm %s\r" % mode
        z, since = self.start(files, command.encode())
        self.run_to_pattern(z, END, budget=BUDGET)
        self.run_to_pattern(z, r"/> $", budget=BUDGET)
        text = "".join(z.glyphs)
        dac = bytes(v for p, v, _t in z.sound_peer.writes[since:]
                    if p == DAC)
        return z, text, dac

    def end(self, text):
        found = re.search(r"pcm: end state (\d+) played (\d+) under (\d+) "
                          r"loops (\d+) reads (\d+) error (-?\d+)", text)
        self.assertIsNotNone(found, text[-400:])
        return [int(v) for v in found.groups()]

    def assert_released(self, z, dac):
        self.assertEqual(z.rd(RT_VECTOR + 1) |
                         (z.rd(RT_VECTOR + 2) << 8), RT_IDLE)
        self.assertEqual(z.rt_hz, 0)
        self.assertEqual(dac[-1], 0x80)
        # The lane never lost a byte, and the player asked for the gap that
        # covers its handler's page end.
        self.assertEqual(z.ioc_peer.a_overruns, 0)
        self.assertEqual(z.ioc_peer.rt_requests[0], (16000, 16))

    def assert_plays(self, data, codec, mode=""):
        z, text, dac = self.play(stream(data, codec), mode)
        self.assertIn("pcm: info codec %d rate 16000 samples %d"
                      % (codec, len(data)), text)
        state, played, under, _loops, _reads, error = self.end(text)
        self.assertEqual((state, under, error), (4, 0, 0))
        self.assertGreaterEqual(played, len(data))
        start = dac.find(data[:64])
        self.assertGreaterEqual(start, 0)
        self.assertEqual(dac[start:start + len(data)], data)
        self.assert_released(z, dac)
        return z, text

    def test_u8_byte_for_byte(self):
        self.assert_plays(samples(9000), pcmconv.CODEC_U8)

    def test_dpcm4_decodes_byte_for_byte(self):
        data = samples(9000)
        payload = stream(data, pcmconv.CODEC_DPCM4)[512:]
        # The fixture holds both block kinds.
        kinds = set()
        at = 0
        while at < len(payload):
            kinds.add(payload[at])
            at += 257 if payload[at] == 0 else payload[at + 1] + 3
        self.assertEqual(kinds, {0, 1})
        self.assert_plays(data, pcmconv.CODEC_DPCM4)

    def test_every_block_kind_decodes_as_pcmconv(self):
        data = mixed_blocks(9000)
        pcm = stream(data, pcmconv.CODEC_DPCM4)
        want, kinds = decoded(pcm[512:])
        self.assertEqual(kinds, {0, 1, 127})
        z, text, dac = self.play(pcm)
        state, _played, under, _loops, _reads, error = self.end(text)
        self.assertEqual((state, under, error), (4, 0, 0))
        start = dac.find(want[:64])
        self.assertGreaterEqual(start, 0)
        # Every block, the last page's padding included.
        self.assertEqual(dac[start:start + len(want)], want)
        self.assert_released(z, dac)

    def test_the_counters_across_the_rewind_and_the_end(self):
        data = mixed_blocks(2000)
        pcm = stream(data, pcmconv.CODEC_DPCM4)
        want, _kinds = decoded(pcm[512:])
        pages = len(want)
        # Looped: each pass one read of the whole payload, a rewind each.
        z, text, dac = self.play(pcm, "loop")
        state, played, under, loops, reads, error = self.end(text)
        self.assertEqual((state, under, error), (4, 0, 0))
        self.assertGreaterEqual(played, 3 * len(data))
        self.assertLess(played, 3 * len(data) + 12 * 256)
        self.assertGreaterEqual(loops, 3)
        self.assertIn(reads, (loops, loops + 1))
        start = dac.find(want[:64])
        self.assertEqual(dac[start:start + 2 * pages], want * 2)
        self.assert_released(z, dac)
        # To the end: every page played once, then the closing silence
        # page drains.
        z, text, dac = self.play(pcm)
        state, played, under, loops, reads, error = self.end(text)
        self.assertEqual((state, under, loops, reads, error), (4, 0, 0, 1, 0))
        self.assertGreaterEqual(played, pages)
        self.assertLessEqual(played, pages + 256)
        start = dac.find(want[:64])
        self.assertEqual(dac[start:start + pages], want)
        self.assertEqual(set(dac[start + pages:]), {0x80})
        self.assert_released(z, dac)

    def test_staging_runs_short_inside_a_run_of_pages(self):
        # The smallest staging buffer holds a few blocks a read, so a
        # service's run of pages stops on a block staging does not hold,
        # reads, and goes on: every page as pcmconv decodes it, one read
        # each time staging runs short.
        data = mixed_blocks(9000)
        pcm = stream(data, pcmconv.CODEC_DPCM4)
        want, _kinds = decoded(pcm[512:])
        z, text, dac = self.play(pcm, "small")
        state, played, under, loops, reads, error = self.end(text)
        self.assertEqual((state, under, loops, error), (4, 0, 0, 0))
        self.assertEqual(reads, reads_of(pcm[512:], 1024))
        self.assertGreater(len(want) // 256, reads)
        self.assertGreaterEqual(played, len(want))
        start = dac.find(want[:64])
        self.assertGreaterEqual(start, 0)
        self.assertEqual(dac[start:start + len(want)], want)
        self.assert_released(z, dac)

    def test_the_smallest_staging_buffer(self):
        self.assert_plays(samples(6000), pcmconv.CODEC_DPCM4, "small")

    def test_without_a_session_the_player_holds_the_card(self):
        self.assert_plays(samples(6000), pcmconv.CODEC_DPCM4, "bare")

    def test_staging_in_the_rt_region(self):
        self.assert_plays(samples(9000), pcmconv.CODEC_DPCM4, "rtstage")
        self.assert_plays(samples(9000), pcmconv.CODEC_U8, "rtstage")

    def test_pause_and_resume_keep_the_stream_whole(self):
        data = samples(16000)
        z, text, dac = self.play(stream(data, pcmconv.CODEC_DPCM4), "pause")
        self.assertIn("pcm: pause 0", text)
        self.assertIn("pcm: resume 0", text)
        at, state = (int(v) for v in re.search(
            r"pcm: paused at (\d+) state (\d+)", text).groups())
        self.assertEqual(state, 6)
        state, played, under, _loops, _reads, error = self.end(text)
        self.assertEqual((state, under, error), (4, 0, 0))
        # The samples before the pause, then (after the glides down and up)
        # every sample from the pause on, nothing lost or repeated.
        start = dac.find(data[:64])
        self.assertEqual(dac[start:start + at], data[:at])
        rest = dac.find(data[at:at + 64], start + at)
        self.assertGreater(rest, start + at)
        self.assertEqual(dac[rest:rest + len(data) - at], data[at:])
        # The clock stopped for the pause and started again with the
        # interrupt held throughout (one open), then the close stops it
        # (and the hold's release once more).
        rates = [hz for hz, _gap in z.ioc_peer.rt_requests]
        runs = [hz for i, hz in enumerate(rates) if i == 0 or hz != rates[i - 1]]
        self.assertEqual(runs, [16000, 0, 16000, 0])
        self.assertEqual(rates[:3], [16000, 0, 16000])
        self.assert_released(z, dac)

    def test_loop_restarts_at_the_start(self):
        data = samples(1500)
        z, text, dac = self.play(stream(data, pcmconv.CODEC_DPCM4), "loop")
        _state, _played, under, loops, _reads, error = self.end(text)
        self.assertEqual((under, error), (0, 0))
        self.assertGreaterEqual(loops, 2)
        # Page-granular: each pass is the stream padded to whole pages.
        pages = (len(data) + 255) // 256 * 256
        one = data + bytes([data[-1]]) * (pages - len(data))
        start = dac.find(one[:64])
        self.assertEqual(dac[start:start + 2 * pages], one + one)
        self.assert_released(z, dac)

    def test_an_early_stop(self):
        data = samples(32000)
        z, text, dac = self.play(stream(data, pcmconv.CODEC_U8), "stop")
        state, played, _under, _loops, _reads, error = self.end(text)
        self.assertEqual((state, error), (4, 0))
        self.assertLess(played, len(data) // 2)
        self.assert_released(z, dac)

    def test_an_unknown_codec_is_refused(self):
        pcm = bytearray(stream(samples(300), pcmconv.CODEC_U8))
        pcm[5] = 2
        z, text, _dac = self.play(bytes(pcm))
        self.assertIn("pcm: pcm_open -7", text)
        self.assertEqual(z.ioc_peer.rt_requests, [])


if __name__ == "__main__":
    unittest.main()
