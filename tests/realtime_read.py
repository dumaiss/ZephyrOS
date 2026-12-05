#!/usr/bin/env python3
"""The per-layer cost of a 512-byte card read, with and without the RT clock.

The request is tests/perf_os_sdk.py's interrupt-enabled `service.file.512`:
a raw `CALL` read of 512 bytes from the 64 KiB card file that streams
through the IOC-FAT driver's ring (perf_os_sdk.Runner), on the Mk2
production image.  Two access patterns:

  uncached   each read seeks to a fresh 2 KiB-aligned offset first (the
             ring never holds it: every read fetches from the card)
  stream     consecutive 512-byte reads (the music's pattern: the ring
             serves the reads its fills cover)

Each is run with the RT clock stopped and running at 16,000 and 11,025 Hz.
For the running clock the PCM handler is the real one (libsnd's
snd_pcm_rt image from the WoH build, installed at FC10h and routed from the
RT vector), and the IO controller model holds its lanes around every tick
(guard 10 us, gap 20 us, libsnd's request).  The C core's profiler charges
every T-state of the request to a function and each function to a layer
(realtime_baseline.LAYER_RULES): syscall gate, IPC, VFS, the IOC-FAT
driver, the IOC driver, the lane (its port loops), copies, NMI (handler and
vector), IRQ.

    python3 tests/realtime_read.py --app ../WestOfHouse/app --output read.json
"""
import argparse
import collections
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / 'tools')]
import perf_os_sdk as perf  # noqa: E402
import realtime_baseline as rb  # noqa: E402
from simcore.core import Profile  # noqa: E402

READS = 16
RATES = (0, 16000, 11025)
GAP_US, GUARD_US = 20, 10
VECTOR = 0xEF08


def handler_image(build):
    """libsnd's PCM handler bytes, as linked in the WoH EXE."""
    syms = build.syms
    lo, hi = syms['_snd_pcm_rt_image'], syms['_snd_pcm_rt_image_end']
    at = 40 + lo - 0x100        # the primary payload loads at 0100h
    return build.data[at:at + hi - lo], syms['_snd_pcm_rt_wr'] - lo, syms['_snd_pcm_rt_end'] - lo


class ReadRun:
    def __init__(self, build):
        self.runner = perf.Runner('mk2', profile=False)
        self.z = z = self.runner.boot()
        self.profile = Profile(z, 1).attach()
        self.identity = self.runner.identity
        self.cache = {}
        self.image, self.wr_off, self.end_off = handler_image(build)
        self.saved_vector = bytes(z.rd(VECTOR + i) for i in range(3))
        self.runner.fresh_cache()
        self.runner.open_large()

    def lookup(self, pa):
        hit = self.cache.get(pa)
        if hit is None:
            logical = 0xE000 + (pa & 0x1FFF)
            if pa >> 13 == rb.COMMON_PAGE and rb.RT_AT <= logical < rb.RT_HI:
                hit = ('rt', 'snd_pcm_rt', 'handler')
            elif pa >> 13 == rb.COMMON_PAGE and VECTOR <= logical < VECTOR + 6:
                hit = ('kernel', 'rt_vector', 'KOS_RT_VECTOR')
            else:
                hit = self.identity.lookup(pa)
                if hit[0] == 'unknown' and (pa & 0x1FFF) == (perf.CODE & 0x1FFF):
                    hit = ('probe', 'raw_rst', 'RST30')     # the request's own RST
                elif hit[0] == 'unknown' and (pa & 0x1FFF) in (0x28, 0x30, 0x66):
                    hit = ('kernel', 'page0', 'vector_%04x' % (pa & 0x1FFF))
            self.cache[pa] = hit
        return hit

    def clock(self, hz):
        """Start (hz > 0) or stop the RT clock with the PCM handler."""
        z, peer = self.z, self.z.hid
        if hz:
            for i, b in enumerate(self.image):
                z.wr(rb.RT_AT + i, b)
            z.wr16(rb.RT_AT + 2, 0xF000)                 # rd
            z.wr(rb.RT_AT + self.wr_off + 1, 0xFB)       # wr: 11 pages to play
            z.wr(rb.RT_AT + self.end_off + 1, 0xFC)      # the ring's end
            for at in (rb.PCM_UNDER, rb.PCM_UNDER + 1, rb.PCM_DRAIN, rb.PCM_DRAIN + 1):
                z.wr(at, 0)
            z.wr(VECTOR, 0xC3)
            z.wr16(VECTOR + 1, rb.RT_AT)
        else:
            for i, b in enumerate(self.saved_vector):
                z.wr(VECTOR + i, b)
        peer.rt_hz = hz
        peer.rt_gap_t = GAP_US * 10
        peer.rt_guard_t = GUARD_US * 10
        peer.rt_t0 = z.tstates
        peer.rt_last_k = 0
        z.rt_acc = 0
        z.rt_hz = hz

    def measured(self, fn):
        """T of `fn()` by layer, and its total."""
        z, prof = self.z, self.profile
        t, n, *_ = prof.arrays()
        t[:] = 0
        accept0 = list(prof.state.accept_t)
        nmi0 = z.nmi_count
        prof.state.ctx = 0
        prof.state.enabled = 1
        start = z.tstates
        result = fn()
        prof.state.enabled = 0
        total = z.tstates - start
        layers = collections.Counter()
        functions = collections.Counter()
        names = ('host', 'nmi', 'irq')
        for c in range(t.shape[0]):
            row = t[c]
            for pa in row.nonzero()[0]:
                name = ':'.join(self.lookup(int(pa)))
                functions[name] += int(row[pa])
                layer = rb.layer_of(name)
                layers[('nmi' if layer in ('rt_handler', 'rt_vector') else layer) if c == 0
                       else names[c]] += int(row[pa])
        accept = [a - b for a, b in zip(prof.state.accept_t, accept0)]
        layers['nmi'] += accept[0]
        layers['irq'] += accept[1]
        layers['idle'] += total - sum(layers.values())
        return result, total, layers, z.nmi_count - nmi0, functions

    def read(self, offset, seek=True):
        r = self.runner
        if seek:
            r.seek(r.large, offset)
        return r.call(r.large, 0, 512, 0xA000, 1, enabled=True)

    def pattern(self, name, hz, base):
        self.clock(hz)
        rows = []
        r = self.runner
        if name == 'stream':
            r.seek(r.large, base)
        for k in range(READS):
            offset = base + (k * 2048 if name == 'uncached' else k * 512)
            result, total, layers, nmis, functions = self.measured(
                lambda: self.read(offset, seek=name == 'uncached'))
            assert result['status'] == 512 and not result['carry'], result
            assert perf.get(self.z, 0xA000, 512) == perf.PATTERN[offset:offset + 512], (name, hz, offset)
            rows.append(dict(total=total, layers=layers, nmi=nmis, functions=functions,
                             card=int(result['peer_commands'].get('0x36', 0))))
        self.clock(0)
        n = len(rows)
        layers, functions = collections.Counter(), collections.Counter()
        for row in rows:
            layers.update(row['layers'])
            functions.update(row['functions'])
        return dict(pattern=name, rate=hz, reads=n,
                    mean_tstates=round(sum(r['total'] for r in rows) / n),
                    mean_ms=rb.ms(sum(r['total'] for r in rows) / n),
                    max_tstates=max(r['total'] for r in rows),
                    min_tstates=min(r['total'] for r in rows),
                    card_reads=sum(r['card'] for r in rows), nmi=sum(r['nmi'] for r in rows),
                    layers={k: round(v / n) for k, v in layers.most_common()},
                    functions={k: round(v / n) for k, v in functions.most_common(15)})


def measure(app=None):
    build = rb.WohBuild(app or rb.WOH / 'app')
    out = []
    for hz in RATES:
        run = ReadRun(build)       # a fresh boot: the same driver state for each rate
        for name, base in (('uncached', 16384), ('stream', 49152)):
            out.append(run.pattern(name, hz, base))
    return dict(request='CALL read 512 B from /fs/LARGE.BIN into 0xA000, interrupts enabled',
                gap_us=GAP_US, guard_us=GUARD_US, rows=out)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--app', type=Path, default=rb.WOH / 'app')
    p.add_argument('--output', type=Path, required=True)
    a = p.parse_args()
    out = measure(a.app)
    a.output.write_text(json.dumps(out, indent=1) + '\n')
    for row in out['rows']:
        print('%-8s %5d Hz  %7d T  %6.2f ms  card %2d  %s' % (
            row['pattern'], row['rate'], row['mean_tstates'], row['mean_ms'], row['card_reads'],
            ' '.join('%s=%d' % kv for kv in row['layers'].items())))


if __name__ == '__main__':
    main()
