#!/usr/bin/env python3
"""The real-time workload on MAME's zephyr80mk2, with DAC capture.

The same walkthrough as tests/realtime_baseline.py (title, startup, look,
inventory, north, Ctrl-Q) with WoH's build, on the Mk2
production image in MAME (Zephyr-80 Code/MODERN/Emulator, its debug build
`mame/mamepbitzd` by default), the card a host folder holding WOH.EXE and
WOH.KPR, the IO controller at its paced lane timing.  The emulator's
harness.lua runs tests/realtime_mame.lua, which types the keys, follows
WoH's probe in physical memory, and captures every DAC write with its
emulated time and the ring's level; MAME's -wavwrite records the mixed
output.  The emulator is used as built: nothing here builds or changes it.

Reported per phase: emulated duration (and against the simulator's, from a
realtime_baseline.py JSON), the handler's underrun pages, DAC writes, the
ring's minimum; for each stretch of playback the DAC intervals against the
rate's period (its jitter, and ticks missing against the elapsed time).

    python3 tests/realtime_mame.py --app ../WestOfHouse/app \\
        --sim baseline.json --output mame.json [--music STREAM.pcm]
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import wave

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path[:0] = [str(HERE), str(ROOT / 'tools')]
import realtime_baseline as rb  # noqa: E402
from z80sim import read_symbols  # noqa: E402

EMULATOR = ROOT.parent / 'Zephyr-80/Code/MODERN/Emulator'
DEADLINE = 300          # emulated seconds
WALL = 3600


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(mame, emulator, build, archive, out, commands):
    sys.path.insert(0, str(emulator / 'tests'))
    import guest_font
    import mame_args
    out.mkdir(parents=True, exist_ok=True)
    card = out / 'card'
    if card.exists():
        shutil.rmtree(card)
    card.mkdir()
    shutil.copy(build.exe, card / 'WOH.EXE')
    shutil.copy(archive, card / 'WOH.KPR')
    run_dir = out / 'run'
    if run_dir.exists():
        shutil.rmtree(run_dir)
    run_dir.mkdir()
    font = guest_font.write('konaos-mk2', rb.IMAGE, run_dir / 'font.bin')
    kernel = read_symbols(str(ROOT / 'build-mk2/konaos-mk2.map'))
    syms = build.syms
    wav = run_dir / 'capture.wav'
    command = [str(mame.resolve()), 'zephyr80mk2', '-noreadconfig', '-skip_gameinfo', '-video', 'none',
               '-sound', 'none', '-nothrottle', '-seconds_to_run', str(DEADLINE + 2),
               '-samplerate', '48000', '-wavwrite', str(wav),
               '-cfg_directory', str(run_dir / 'cfg'), '-nvram_directory', str(run_dir / 'nvram'),
               '-state_directory', str(run_dir / 'sta'), '-snapshot_directory', str(run_dir / 'snap'),
               '-flash', str(rb.IMAGE), '-carddir', str(card),
               '-autoboot_script', str(emulator / 'tests/harness.lua'), '-autoboot_delay', '0',
               *mame_args.EXTRA]
    env = dict(os.environ, HARNESS_CASE='realtime', HARNESS_SCRIPT=str(HERE / 'realtime_mame.lua'),
               HARNESS_DIR=str(run_dir), HARNESS_DEADLINE=str(DEADLINE), HARNESS_PROMPT='/> ',
               HARNESS_FONT=str(run_dir / 'font.bin'),
               RT_PROBE=str(syms['_woh_probe']), RT_DAT_IMAGES=str(kernel['_kos_dat_images']),
               RT_WR_AT=str(rb.RT_AT + syms['_snd_pcm_rt_wr'] - syms['_snd_pcm_rt_image'] + 1),
               RT_END_AT=str(rb.RT_AT + syms['_snd_pcm_rt_end'] - syms['_snd_pcm_rt_image'] + 1),
               RT_COMMANDS=' '.join(commands))
    start = time.monotonic()
    result = subprocess.run(command, env=env, capture_output=True, text=True, timeout=WALL, cwd=run_dir)
    wall = time.monotonic() - start
    log = result.stdout + result.stderr
    (run_dir / 'mame.log').write_text(log)
    verdict = [line for line in log.splitlines() if line.startswith(('PASS harness', 'FAIL harness', 'DIAG'))]
    return dict(command=command, exit=result.returncode, wall_seconds=round(wall, 1), verdict=verdict,
                font=font, run_dir=str(run_dir), wav=str(wav))


def analyse(run_dir, rate):
    rows = []
    lines = (run_dir / 'phases.tsv').read_text().splitlines()
    header = lines[0].split('\t')
    for line in lines[1:]:
        values = line.split('\t')
        row = dict(zip(header, values))
        rows.append({k: (float(v) if k.endswith('_s') else v if k == 'phase' else int(v))
                     for k, v in row.items()})
    for row in rows:
        # Before the handler is installed its counters start at 0.
        row['under'], row['drain'] = max(row['under'], 0), max(row['drain'], 0)
    data = (run_dir / 'dac.bin').read_bytes()
    size = struct.calcsize('<dBH')
    samples = [struct.unpack_from('<dBH', data, i) for i in range(0, len(data) - size + 1, size)]
    period = 1.0 / rate
    # Stretches of playback: DAC writes no more than 4 periods apart.
    runs, current = [], [samples[0]] if samples else []
    for s in samples[1:]:
        if s[0] - current[-1][0] > 4 * period:
            runs.append(current)
            current = []
        current.append(s)
    if current:
        runs.append(current)
    stretches = []
    for r in runs:
        if len(r) < rate // 10:
            continue                       # a glide or a stray write, not playback
        gaps = [b[0] - a[0] for a, b in zip(r, r[1:])]
        span = r[-1][0] - r[0][0]
        expected = int(round(span / period)) + 1
        stretches.append(dict(start=round(r[0][0], 6), seconds=round(span, 6), writes=len(r),
                              expected=expected, missing=expected - len(r),
                              interval_min_us=round(min(gaps) * 1e6, 2),
                              interval_max_us=round(max(gaps) * 1e6, 2),
                              ring_min=min(x[2] for x in r)))
    phases = []
    for prev, row in zip(rows, rows[1:]):
        phases.append(dict(name=row['phase'], seconds=round(row['emulated_s'] - prev['emulated_s'], 4),
                           from_last_key=round(row['emulated_s'] - row['last_key_s'], 4),
                           underrun_pages=(row['under'] - prev['under']) & 0xFFFF,
                           drain_pages=(row['drain'] - prev['drain']) & 0xFFFF,
                           dac_writes=row['dac_writes'] - prev['dac_writes'],
                           ring_min=row['ring_min'] if row['ring_min'] < (1 << 30) else None,
                           room=row['room'], commands=row['commands'], output_hash=row['hash']))
    return dict(phases=phases, stretches=stretches, dac_writes=len(samples), period_us=round(period * 1e6, 3))


def analyse_lane(run_dir):
    """Account for every guest request against a CRC-valid reply read."""
    import csv
    path = run_dir / 'lane.tsv'
    if not path.is_file():
        return None
    with path.open() as source:
        rows = list(csv.DictReader(source, delimiter='\t'))
    pending, delays, bad, orphan = [], [], [], []
    requests = replies = 0
    for row in rows:
        row = dict(event=row['event'], time_s=float(row['time_s']),
                   type=int(row['type'], 16), seq=int(row['seq'], 16),
                   crc_ok=int(row['crc_ok']))
        if not row['crc_ok']:
            bad.append(row)
        if row['event'] == 'request':
            requests += 1
            pending.append(row)
        else:
            replies += 1
            matches = [r for r in pending if r['seq'] == row['seq'] and
                       row['type'] in (r['type'] | 0x80, 0xFE)]
            if not row['crc_ok'] or not matches:
                orphan.append(row)
                continue
            request = matches[0]
            pending.remove(request)
            delays.append(row['time_s'] - request['time_s'])
    return dict(path=str(path), requests=requests, replies=replies,
                unmatched=pending, bad_crc=bad, orphan_replies=orphan,
                max_reply_ms=round(max(delays, default=0) * 1000, 4))


def compare(phases, sim):
    out = []
    by = {p['name']: p for p in sim['phases']}
    for p in phases:
        s = by.get(p['name'])
        if not s:
            continue
        out.append(dict(name=p['name'], sim_ms=s['ms'], mame_ms=round(p['seconds'] * 1000, 1),
                        mame_from_last_key_ms=round(p['from_last_key'] * 1000, 1),
                        mame_over_sim=round(p['from_last_key'] * 1000 / s['ms'], 3),
                        sim_underrun_pages=s['underrun_pages'], mame_underrun_pages=p['underrun_pages'],
                        sim_nmi=s['nmi'], mame_dac_writes=p['dac_writes'],
                        sim_ring_min=s['ring_min'], mame_ring_min=p['ring_min']))
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--mame', type=Path, default=EMULATOR / 'mame/mamepbitzd')
    p.add_argument('--emulator', type=Path, default=EMULATOR)
    p.add_argument('--app', type=Path, default=rb.WOH / 'app')
    p.add_argument('--archive', type=Path)
    p.add_argument('--music', type=Path, help='a KPCM stream to put in a copy of the archive')
    p.add_argument('--sim', type=Path, help='realtime_baseline.py JSON of the same inputs')
    p.add_argument('--work', type=Path, help='run directory (default: a temporary one)')
    p.add_argument('--output', type=Path, required=True)
    a = p.parse_args()
    build = rb.WohBuild(a.app, a.archive)
    work = a.work or Path(tempfile.mkdtemp(prefix='rt-mame-'))
    work.mkdir(parents=True, exist_ok=True)
    archive = build.archive
    if a.music:
        archive = rb.music_variant(archive, a.music, work / 'WOH.KPR')
    info = rb.music_info(archive)
    result = run(a.mame, a.emulator, build, archive, work, rb.COMMANDS)
    out = dict(schema='kos-realtime-mame/1', machine='zephyr80mk2',
               inputs=dict(mame=str(a.mame), mame_sha256=sha(a.mame), image_sha256=sha(rb.IMAGE),
                           exe_sha256=sha(build.exe), archive_sha256=sha(archive), music=info),
               run=result)
    run_dir = Path(result['run_dir'])
    if (run_dir / 'phases.tsv').is_file() and (run_dir / 'dac.bin').is_file():
        out.update(analyse(run_dir, info['rate']))
        out['lane'] = analyse_lane(run_dir)
        wav = Path(result['wav'])
        if wav.is_file():
            with wave.open(str(wav)) as w:
                out['wav'] = dict(path=str(wav), sha256=sha(wav), rate=w.getframerate(),
                                  seconds=round(w.getnframes() / w.getframerate(), 3))
        if a.sim:
            out['against_sim'] = compare(out['phases'], json.loads(a.sim.read_text()))
    a.output.write_text(json.dumps(out, indent=1) + '\n')
    print('\n'.join(result['verdict']))
    for row in out.get('against_sim', []):
        print(row)


if __name__ == '__main__':
    main()
