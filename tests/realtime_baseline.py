#!/usr/bin/env python3
"""Real-time baseline: West of House with its music playing through turns.

The workload is the WoH acceptance walkthrough (tests/test_woh_acceptance.py:
title, startup, look, inventory, north, Ctrl-Q) on the Mk2 production image
in the simulator, with WoH's build (`make -C WestOfHouse/app`): its music
plays through each turn and is fed at every VM slice and between
scene-load steps.
Everything is counted on the simulator's side (the C core's profiler,
tests/simcore/z80core.h `struct core_prof`, and PC stops), so the target
pays nothing:

  ring       underruns (the handler's page replays), the ring's level at
             every RT tick (minimum, by phase), NMIs accepted against the
             ticks the RT clock's rate and running time give
  service    snd_pcm_service entry-to-entry gaps while the clock runs:
             maximum, p99, histogram, and for each long gap its phase, the
             call sites on both ends and what ran in between
  masked     IFF1-clear time: total, worst section, by owner
  buckets    every T-state of the WoH run in one bucket: VM, story I/O
             (the story's view callbacks), graphics, scene I/O, music
             decode (snd_pcm_* outside its reads), music I/O (its reads),
             zone and veneer crossings, NMI, IRQ, idle, application
  profile    T per target function (kernel, drivers, WoH and its libraries)
  ledger     every OS crossing of a phase by kind: syscalls (CALL split by
             the bound path and operation), view-vector operations (OPEN,
             CLOSE, REPLACE, ENTER, LEAVE), veneers and the kernel layers
             under them (IPC, copies, VFS, FAT, drivers), each with its
             count, T each, total and share

`--read-layers` adds the per-layer cost of one 512-byte card read (the
interrupt-enabled `service.file.512` request of tests/perf_os_sdk.py), with
the RT clock stopped and running.

Prerequisites: make BOARD=mk2 (the image and the simulator core),
make BOARD=mk2 sdk, and the WoH build (its `build/` tree at
--app).  Output is versioned JSON ("kos-realtime/1").

    python3 tests/realtime_baseline.py --app ../WestOfHouse/app \\
        --output baseline.json [--archive WOH.KPR] [--read-layers]
"""
import argparse
import bisect
import collections
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path[:0] = [str(HERE), str(ROOT / 'tools')]
import numpy  # noqa: E402
import exepack  # noqa: E402
import modpack  # noqa: E402
import perf_os_sdk as perf  # noqa: E402
from replay import board_replay, process_here, shell_process  # noqa: E402
from simcore.core import Profile, MASK_OWNER_NMI  # noqa: E402
from z80sim import SoundPeer, read_symbols  # noqa: E402

SCHEMA = 'kos-realtime/1'
PAGE = 0x2000
LIMIT = 400_000_000
CPU_HZ = 10_000_000
IMAGE = ROOT / 'build-mk2/konaos-mk2.bin'
SDK = ROOT / 'build-mk2/sys/kos-sdk-0.2.0-mk2'
WOH = ROOT.parent / 'WestOfHouse'
COMMANDS = ('look', 'inventory', 'north')
# Host contexts (the profiler adds 'nmi' and 'irq' after them).
CONTEXTS = ('app', 'vm', 'story', 'gfx', 'scene_io', 'music', 'music_io', 'story_load')
CTX = {name: i for i, name in enumerate(CONTEXTS)}
NMI, IRQ = len(CONTEXTS), len(CONTEXTS) + 1
ALL_CONTEXTS = CONTEXTS + ('nmi', 'irq')
# The functions whose calls select a context, and the bytes their callee
# pops (SDCC: a callee pops its stack arguments).
ENTRIES = {
    '_game_step': 'vm',
    '_mapped_story_read': 'story', '_mapped_story_write': 'story',
    '_mapped_story_page': 'story',
    '_render_title': 'gfx', '_render_game_screen': 'gfx', '_render_scene': 'gfx',
    '_render_panel': 'gfx', '_render_prompt': 'gfx', '_render_menu': 'gfx',
    '_render_menu_close': 'gfx', '_render_pointer': 'gfx', '_render_present': 'gfx',
    '_resources_title': 'scene_io', '_resources_scene': 'scene_io',
    '_resources_step': 'scene_io', '_resources_catalog': 'scene_io',
    '_scene_step': 'scene_io', '_scene_change': 'gfx',
    '_music_service': 'music', '_woh_music_feed': 'music',
    '_snd_pcm_open': 'music', '_snd_pcm_play': 'music', '_snd_pcm_service': 'music',
    '_snd_pcm_pause': 'music', '_snd_pcm_resume': 'music', '_snd_pcm_close': 'music',
    '_kres_read_at_direct': 'music_io',
    '_game_open_reader': 'story_load',
}
MUSIC_WRAPPERS = ('_music_service', '_woh_music_feed')
# Physical-address classes (the core's class byte).
CLASS_PLAIN, CLASS_CROSSING = 0, 1
# Application modules whose code is the zone/veneer crossing itself.
APP_CROSSING_MODULES = ('kos_vcall', 'kos_veneers', 'kos_viewgate')
KERNEL_CROSSING_MODULES = ('view_ops_mk2',)
SYSCALLS = {0x00: 'EXIT', 0x04: 'GETINFO', 0x05: 'EXEC', 0x06: 'BIND', 0x07: 'CALL',
            0x08: 'UNBIND', 0x09: 'NS_ENUM', 0x0A: 'CHDIR', 0x0B: 'GETCWD', 0x0C: 'REBOOT',
            0x0D: 'NOTIFY', 0x0E: 'EVENT_RETURN', 0x0F: 'PERSONALITY', 0x10: 'RT_REGISTER',
            0x11: 'RT_RELEASE', 0x12: 'RT_INFO', 0x20: 'XMEM_ALLOC', 0x21: 'XMEM_FREE',
            0x22: 'XMEM_READ', 0x23: 'XMEM_WRITE', 0x24: 'XMEM_INFO', 0x26: 'SEG_INFO',
            0x2E: 'VIEW_PREPARE', 0x2F: 'VIEW_RELEASE'}
VIEW_OPS = {1: 'OPEN', 2: 'CLOSE', 3: 'ENTER', 4: 'LEAVE', 5: 'REPLACE'}
# The RT region (kernel common page 7Fh): the ring and the handler.
COMMON_PAGE = 0x7F
RT_LO, RT_HI = 0xF000, 0xFD00
RING_FIRST = 0xF0
PCM_UNDER, PCM_DRAIN = 0xFC04, 0xFC06
RT_AT = 0xFC10
GAP_EDGES_MS = (1, 2, 5, 10, 20, 40, 60, 80, 100, 120, 140, 160, 180, 200, 250, 280, 400)
LONG_GAP_MS = 60


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def ms(tstates):
    return round(tstates / (CPU_HZ / 1000), 3)


# --- the WoH build ------------------------------------------------------------

class WohBuild:
    """The WoH build's artifacts and its link identity: every
    global of the map and every static C function of a listing found for
    its module, by segment ('permanent' or a CODE segment's name) and
    logical address."""

    def __init__(self, app, archive=None):
        self.app = Path(app)
        user = self.app / 'build/target/user'
        self.exe = user / 'woh.exe'
        self.map = user / 'woh/woh.map'
        self.placement_path = user / 'woh/place/placement.json'
        self.archive = Path(archive) if archive else self.app / 'build/WestOfHouse/WOH.KPR'
        for path in (self.exe, self.map, self.placement_path, self.archive):
            if not path.is_file():
                raise FileNotFoundError(path)
        self.syms = read_symbols(str(self.map))
        self.placement = json.loads(self.placement_path.read_text())
        self.segments = {s['name']: s for s in self.placement['segments']}
        self.segment_of_module = {}
        for path, segment in self.placement['units'].items():
            module = re.sub(r'^\d+_', '', Path(path).stem)
            self.segment_of_module[module] = segment
        self.data = self.exe.read_bytes()
        header = exepack.parse_header(self.data)
        self.payload = {}
        table = header['segment_table_offset']
        for i in range(header['segment_count']):
            row = self.data[table + 16 * i:table + 16 * (i + 1)]
            self.payload[row[0]] = (int.from_bytes(row[8:12], 'little'),
                                    int.from_bytes(row[12:14], 'little'))
        self.functions = self._functions()
        self.starts = {seg: sorted(rows) for seg, rows in self.functions.items()}
        self.keys = {seg: [r[0] for r in rows] for seg, rows in self.starts.items()}

    def area_segment(self, area):
        m = re.match(r'_XSEG(\d+)$', area)
        if m:
            ids = {s['id']: s['name'] for s in self.placement['segments']}
            return ids.get(int(m.group(1)))
        if area in ('_CODE', '_HOME', '_GSINIT', '_GSFINAL', '_KOS_SDK_CODE'):
            return 'permanent'
        return None

    def _listings(self, module):
        # libzvm's beside the app tree, else the WoH checkout's (a copied
        # build's objects are checked against them, _listing_for).
        roots = [self.app / 'build/target/user/woh', SDK.parent / 'user/sdk',
                 self.app.parent / 'libzvm/build/target/libzvm', WOH / 'libzvm/build/target/libzvm']
        for root in roots:
            if root.is_dir():
                yield from sorted(root.rglob(module + '.lst'))

    def _listing_for(self, module, obj):
        """The listing of `obj`: the first whose functions sit at the
        offsets the object gives its globals."""
        defined = {sym.name: sym.value for sym in obj.symbols if sym.kind == 'def'}
        for listing in self._listings(module):
            funcs = perf.lst_functions(listing)
            shared = [(off, defined[name]) for _, off, name in funcs if name in defined]
            if shared and all(a == b for a, b in shared):
                return funcs
        return []

    def _functions(self):
        """{segment: {(start, name, module)}}: each placed module's code
        areas (their extents from its .rel, the bases from the map), its
        globals and its listing's static functions; an area's end starts
        a gap, so code no area claims is never charged to a neighbour."""
        rows = collections.defaultdict(set)
        for unit, segment in self.placement['units'].items():
            rel = self.app / unit
            module = re.sub(r'^\d+_', '', rel.stem)
            obj = modpack.parse_rel(rel.read_text(), str(rel))
            funcs = self._listing_for(module, obj)
            for area in obj.areas:
                if not area.size or self.area_segment(area.name) is None:
                    continue
                labels = [(sym.value, sym.name) for sym in obj.symbols
                          if sym.kind == 'def' and sym.area == area.index and not sym.name.startswith('.')]
                bases = {self.syms[name] - value for value, name in labels if name in self.syms}
                if len(bases) != 1:
                    continue
                base = bases.pop()
                # The listing names the area as compiled (_CODE); the
                # placer renamed a segment's.
                listed = area.name if not area.name.startswith('_XSEG') else '_CODE'
                labels += [(offset, name) for where, offset, name in funcs if where == listed]
                labels = sorted(set(labels))
                if labels[0][0] != 0:
                    labels.insert(0, (0, '<' + module + '>'))
                seg = self.area_segment(area.name)
                for offset, name in labels:
                    rows[seg].add((base + offset, name, module))
                rows[seg].add((base + area.size, '<gap>', ''))
        # An area's end that is another's start names the other.
        for seg in rows:
            starts = {a for a, n, m in rows[seg] if n != '<gap>'}
            rows[seg] = {r for r in rows[seg] if r[1] != '<gap>' or r[0] not in starts}
        return rows

    def name(self, segment, address):
        keys = self.keys.get(segment)
        if not keys:
            return (segment, '?', '%04x' % address)
        i = bisect.bisect_right(keys, address) - 1
        if i < 0:
            return (segment, '?', '%04x' % address)
        _, name, module = self.starts[segment][i]
        return (segment, module, name)

    def address(self, name):
        """(segment, address) of a global or a listed static function."""
        hits = [(seg, a) for seg, rows in self.functions.items()
                for a, n, _ in rows if n == name]
        if len(set(hits)) != 1:
            raise KeyError((name, hits))
        return hits[0]

    def signature(self, segment, address, size=16):
        """The first `size` bytes of the code at a CODE segment's address
        (16: SDCC's frame prologues alone match other functions at the
        same address in another segment)."""
        seg = self.segments[segment]
        offset, base = self.payload[seg['id']]
        at = offset + address - base
        return self.data[at:at + size]

    def segment_image(self, segment):
        seg = self.segments[segment]
        offset, base = self.payload[seg['id']]
        return base, self.data[offset:offset + seg['image']]

    def module_ranges(self, modules):
        """[(segment, lo, hi)] of the named modules' code."""
        out = []
        for seg, rows in self.starts.items():
            for i, (address, name, module) in enumerate(rows):
                if module in modules:
                    end = rows[i + 1][0] if i + 1 < len(rows) else address + 1
                    out.append((seg, address, end))
        return out


# --- the run --------------------------------------------------------------------

class Stops:
    """A mutable PC stop map for Z80.run (the StopSet interface)."""

    def __init__(self):
        self.count = collections.Counter()
        self._bits = bytearray(8192)
        self._cached = None

    def add(self, address):
        address &= 0xFFFF
        self.count[address] += 1
        if self.count[address] == 1:
            self._bits[address >> 3] |= 1 << (address & 7)
            self._cached = None

    def remove(self, address):
        address &= 0xFFFF
        self.count[address] -= 1
        if self.count[address] <= 0:
            del self.count[address]
            self._bits[address >> 3] &= ~(1 << (address & 7)) & 0xFF
            self._cached = None

    @property
    def bits(self):
        if self._cached is None:
            self._cached = bytes(self._bits)
        return self._cached

    def __contains__(self, pc):
        return pc in self.count

    def __bool__(self):
        return bool(self.count)


# MAME's v9938 command timings (src/devices/video/v9938.cpp, the
# per-command cycle tables with the display on), in VDP clocks a byte
# (HMMV, HMMM) or a dot (LMMV, LMMM, LINE), sprites on / off.
MAME_VDP = {0xC0: (54.9, 53.1), 0xD0: (111.1, 85.4), 0x80: (113.5, 105.6),
            0x90: (159.9, 117.2), 0x70: (125.9, 116.1)}


def vdp_model(vdp, mode):
    """The V9958 peer's timing for --vdp: `mame-on`/`mame-off` time each
    command by MAME_VDP (sprites on/off; the issue overhead and the
    display's slot pattern are inside MAME's averages); `fixed` keeps the
    peer's default window.  In every mode, with the frame clock off, S#2's
    VR toggles on each read, so a wait for the vertical blank
    (gfx_show_page) returns after two reads.  Not modelled: the retrace's
    length (0-16.7 ms a flip), PSET and the logical operations' cost
    beyond the copy's."""
    status = vdp.status_read
    vr = [0]

    def status_read():
        value = status()
        if not vdp.frame_period and (vdp.regs[15] & 0x0F) == vdp.STATUS2_SELECT:
            vr[0] ^= 1
            value = (value & ~0x40) | (0x40 if vr[0] else 0)
        return value
    vdp.status_read = status_read
    if mode == 'fixed':
        return
    column = 0 if mode == 'mame-on' else 1
    from z80sim import CPU_HZ, VDP_HZ
    duration = vdp._command_duration

    def mame(code, block):
        kind = code & 0xF0
        nx = block[8] | (block[9] << 8)
        ny = block[10] | (block[11] << 8)
        if kind not in MAME_VDP:
            return duration(code, block)
        if kind in (0xC0, 0xD0):
            dots = vdp._dots_per_byte()
            units = (nx + dots - 1) // dots * ny
        elif kind == 0x70:
            units = nx
        else:
            units = nx * ny
        return int(MAME_VDP[kind][column] * units * CPU_HZ / VDP_HZ)
    vdp.duration_model = True
    vdp._command_duration = mame


class Workload:
    """One run of the walkthrough with every counter."""

    def __init__(self, build, short=False, vdp='fixed', commands=None, idle=0.0):
        self.build = build
        self.short = short
        self.commands = tuple(commands) if commands else COMMANDS[:1] if short else COMMANDS
        self.idle = idle
        # The turns' phase names: the command, with #n from its second use.
        seen = collections.Counter()
        self.turn_names = []
        for command in self.commands:
            seen[command] += 1
            self.turn_names.append(command if seen[command] == 1 else '%s#%d' % (command, seen[command]))
        self.replay = board_replay('mk2', {}, None)
        self.replay.STORE = os.path.join('build-mk2', 'sys', 'modules')
        self.z = z = self.replay.make_cpu()
        z.sound_peer = SoundPeer()
        z.hid.fs2_add('WOH.EXE', build.exe.read_bytes())
        z.hid.fs2_add('WOH.KPR', build.archive.read_bytes())
        self.rt_events = []
        self.hold_t = 0
        self._wrap_peer()
        vdp_model(z.vdp_peer, vdp)

    # -- the IO controller's RT clock and lane holds --------------------------
    def _wrap_peer(self):
        peer, z, run = self.z.hid, self.z, self
        reply, hold = peer._build_rt_clock_reply, peer._rt_hold

        def rt_reply(seq, data):
            out = reply(seq, data)
            run.rt_events.append((z.tstates, peer.rt_hz, peer.rt_gap_t, peer.rt_guard_t))
            return out

        def rt_hold(tstates):
            at = hold(tstates)
            run.hold_t += at - tstates
            return at
        peer._build_rt_clock_reply = rt_reply
        peer._rt_hold = rt_hold

    # -- where the PC is --------------------------------------------------------
    def nucleus(self, name, size=1):
        z = self.z
        at = self.replay.syms[name] if isinstance(name, str) else name
        base = (z.mapper.entries[at >> 13] << 13) | (at & 0x1FFF)
        return bytes(z.phys[base:base + size])

    def woh_here(self):
        """The PC is WoH's own (its pid and its working bank)."""
        return self.pid is not None and process_here(self.replay, self.z) == self.pid

    def dat_image(self):
        at = self.replay.syms['_kos_dat_images'] + 8 * self.pid
        return list(self.nucleus(at, 8))

    def shows(self, entry):
        """Entry `entry` (segment, address, signature) is what the PC sees."""
        segment, address, sig = entry
        z = self.z
        if not self.woh_here():
            return False
        if segment == 'permanent':
            return z.mapper.entries[8 + (address >> 13)] == self.image[address >> 13]
        return bytes(z.rd(address + i) for i in range(len(sig))) == sig

    # -- the application's physical identity -------------------------------
    def locate_app(self):
        """Physical pages of WoH: its permanent pages from its DAT image,
        each CODE segment's pages by content (a data-only segment holds no
        code and its image changes as the program runs)."""
        z, b = self.z, self.build
        self.image = self.dat_image()
        self.phys_map = {}
        for page in range(4):
            self.phys_map[self.image[page]] = ('permanent', page * PAGE)
        sram = bytes(z.phys[0x80000:0x100000])
        for name in b.segments:
            if b.segments[name].get('data_only'):
                continue
            base, image = b.segment_image(name)
            for k in range(0, len(image), PAGE):
                chunk = image[k:k + PAGE]
                hits = [p for p in range(64) if sram[p * PAGE:p * PAGE + len(chunk)] == chunk]
                hits = [0x40 + p for p in hits if 0x40 + p not in self.phys_map]
                if len(hits) != 1:
                    raise AssertionError(('segment page not found once', name, k, hits))
                self.phys_map[hits[0]] = (name, base + k)

    def app_name(self, pa):
        where = self.phys_map.get(pa >> 13)
        if where is None:
            return None
        segment, base = where
        address = base + (pa & 0x1FFF)
        if segment == 'permanent' and address < 0x100:
            return ('woh', 'page0', 'vector_%04x' % address)
        seg, module, name = self.build.name(segment, address)
        return ('woh' if segment == 'permanent' else 'woh:' + segment, module, name)

    def lookup(self, pa):
        hit = self.cache.get(pa)
        if hit is None:
            hit = self.app_name(pa)
            if hit is None:
                logical = 0xE000 + (pa & 0x1FFF)
                if pa >> 13 == COMMON_PAGE and RT_LO <= logical < RT_HI:
                    hit = ('rt', 'snd_pcm_rt', 'handler' if logical >= RT_AT else 'ring')
                else:
                    hit = self.identity.lookup(pa)
                    if hit[0] == 'unknown' and pa >> 13 == COMMON_PAGE and \
                            self.rt_vector <= logical < self.rt_vector + 6:
                        hit = ('kernel', 'rt_vector', 'KOS_RT_VECTOR')
                    elif hit[0] == 'unknown' and (pa & 0x1FFF) in (0x28, 0x30, 0x66):
                        hit = ('kernel', 'page0', 'vector_%04x' % (pa & 0x1FFF))
            self.cache[pa] = hit
        return hit

    def classify(self):
        """The crossing class: the veneer engine, its stubs and the view
        gate in WoH, the view vector in page zero, the kernel's view ops."""
        cls = self.profile.cls
        for seg, lo, hi in self.build.module_ranges(APP_CROSSING_MODULES):
            for page, (s, base) in self.phys_map.items():
                if s != seg:
                    continue
                a, b = max(lo, base), min(hi, base + PAGE)
                for addr in range(a, b):
                    cls[page * PAGE + (addr - base)] = CLASS_CROSSING
        page0 = self.image[0] * PAGE
        for addr in range(0x28, 0x2B):
            cls[page0 + addr] = CLASS_CROSSING
        for lo, hi, owner, module, function, _ in self.identity.ranges:
            if owner == 'kernel' and module in KERNEL_CROSSING_MODULES:
                for pa in range(lo, hi):
                    cls[pa] = CLASS_CROSSING

    # -- ring ------------------------------------------------------------------
    def ring_level(self):
        z = self.z
        rd_lo, rd_hi = z.rd(RT_AT + 2), z.rd(RT_AT + 3)
        wr, end = z.rd(self.wr_at), z.rd(self.end_at)
        pages = end - RING_FIRST
        return (256 - rd_lo) + 256 * ((wr - rd_hi - 1) % pages)

    def counters(self):
        z = self.z
        drain = z.rd16(PCM_DRAIN)
        return dict(under=(z.rd16(PCM_UNDER) - drain) & 0xFFFF,
                    drain=drain)

    # -- run ---------------------------------------------------------------------
    def run(self):
        z, r, b = self.z, self.replay, self.build
        started = time.monotonic()
        r.run_to_pattern(z, r"\n/> $")
        self.shell = shell_process(r, z)
        self.pid = None
        self.identity = perf.Identity('mk2', r, z)
        self.rt_vector = self.replay.syms.get('KOS_RT_VECTOR', 0xEF08)
        self.cache = {}
        self.profile = Profile(z, len(CONTEXTS)).attach()
        self.state = self.profile.state
        self.cls_t = numpy.ctypeslib.as_array(self.state.cls_t)
        self.idle_t = numpy.ctypeslib.as_array(self.state.idle_t)
        self.accept_t = numpy.ctypeslib.as_array(self.state.accept_t)
        rt = b.syms
        self.wr_at = RT_AT + rt['_snd_pcm_rt_wr'] - rt['_snd_pcm_rt_image'] + 1
        self.end_at = RT_AT + rt['_snd_pcm_rt_end'] - rt['_snd_pcm_rt_image'] + 1
        # Stops: the context entries, the vectors, the RT handler, the
        # input boundary.
        self.entries = {}
        for name, ctx in ENTRIES.items():
            segment, address = b.address(name)
            sig = b.signature(segment, address) if segment != 'permanent' else b''
            self.entries.setdefault(address, []).append((segment, address, sig, ctx, name))
        key_seg, key_at = b.address('_key_pending')
        self.key = (key_seg, key_at, b.signature(key_seg, key_at) if key_seg != 'permanent' else b'')
        self.stops = Stops()
        for address in list(self.entries) + [0x0028, 0x0030, RT_AT, key_at]:
            self.stops.add(address)
        self.frames = []
        self.ctx_stack = [CTX['app']]
        self.phase = 'shell'
        self.phases = []
        self.services = []
        self.gaps = []
        self.ledger = []
        self.levels = collections.defaultdict(lambda: [1 << 30, 0, 0])  # min, sum, n
        self.handles = {}
        self.calls = collections.defaultdict(lambda: [0, 0, 0, []])   # count, total, max, each
        self.anomalies = collections.Counter()
        self.last_service = None
        self.located = False
        probe = b.syms['_woh_probe']

        def state():
            data = bytes(z.rd(probe + i) for i in range(32))
            if data[:4] != b'WOH0':
                return None
            word = lambda n: int.from_bytes(data[n:n + 2], 'little')
            return dict(waiting=data[4], epoch=word(5), room=word(7), scene_state=word(9), commands=word(17),
                        output_bytes=int.from_bytes(data[19:23], 'little'),
                        output_hash=int.from_bytes(data[23:27], 'little'), title=data[31])

        self.probe_state = state
        z.hid.hid_queue.extend(b'/fs/woh.exe /fs/WOH.KPR\r')
        self.state.enabled = 1
        self.phase_run('title', lambda s: s['title'])
        z.hid.hid_queue.extend(b' ')
        self.phase_run('startup', lambda s: s['waiting'] and s['epoch'] >= 1)
        for index, (command, name) in enumerate(zip(self.commands, self.turn_names), 1):
            if self.idle:
                # The input wait before the command: the scene loader's
                # idle steps.
                until = z.tstates + int(self.idle * CPU_HZ)
                self.phase_run('idle-' + name, lambda s, t=until: z.tstates >= t)
            z.hid.hid_queue.extend(command.encode('ascii') + b'\r')
            self.phase_run(name, lambda s, e=index + 1: s['waiting'] and s['epoch'] >= e)
        self.state.enabled = 0
        z.hid.hid_queue.extend(b'\x11')
        since = len(z.glyphs)
        self.drive_to_exit(since)
        self.wall = time.monotonic() - started

    def phase_run(self, name, done):
        z, s = self.z, self.state
        self.phase = name
        before = dict(t=z.tstates, nmi=z.nmi_count, peer=dict(z.hid.fs2_counts), ticks=z.rt_ticks, hold=self.hold_t,
                      counters=self.counters() if self.located else None,
                      cls=self.cls_t.copy(), idle=self.idle_t.copy(), accept=self.accept_t.copy(),
                      mask_total=s.mask_total, mask_sections=s.mask_sections,
                      mask_nmi=self.mask_nmi(), events=len(self.rt_events), ledger=len(self.ledger), gaps=len(self.gaps))
        s.mask_worst = 0
        self.drive(done)
        after_counters = self.counters()
        st = self.probe_state()
        row = dict(name=name, tstates=z.tstates - before['t'],
                   nmi=z.nmi_count - before['nmi'], rt_ticks=z.rt_ticks - before['ticks'],
                   expected_ticks=self.expected_ticks(before['t'], z.tstates),
                   lane_hold_t=self.hold_t - before['hold'],
                   card_commands={'0x%02x' % k: v - before['peer'].get(k, 0)
                                  for k, v in z.hid.fs2_counts.items() if v != before['peer'].get(k, 0)},
                   mask_total=s.mask_total - before['mask_total'],
                   mask_sections=s.mask_sections - before['mask_sections'],
                   mask_nmi=self.mask_nmi() - before['mask_nmi'],
                   mask_worst=dict(tstates=s.mask_worst, owner=self.owner_name(s.mask_worst_owner),
                                   at=s.mask_worst_start),
                   cls=(self.cls_t - before['cls']).tolist(),
                   idle=(self.idle_t - before['idle']).tolist(),
                   accept=(self.accept_t - before['accept']).tolist(),
                   ledger=(before['ledger'], len(self.ledger)),
                   gaps=(before['gaps'], len(self.gaps)),
                   state=st)
        if self.located:
            # The handler is installed (its counters zeroed) inside the
            # title phase: before it, its counters start at 0.
            start = before['counters'] or dict(under=0, drain=0)
            row['underrun_pages'] = (after_counters['under'] - start['under']) & 0xFFFF
            row['drain_pages'] = (after_counters['drain'] - start['drain']) & 0xFFFF
        row['profile'] = self.phase_profile()
        self.phases.append(row)

    def phase_profile(self):
        """The phase's T by function and context, and each function's
        entries (executions of its lowest address); the arrays restart."""
        t, n, _mt, _mn, _mx = self.profile.arrays()
        functions = collections.defaultdict(lambda: [0] * len(ALL_CONTEXTS))
        lowest = {}
        for pa in numpy.nonzero(t.sum(axis=0))[0]:
            who = ':'.join(self.lookup(int(pa)))
            row = functions[who]
            for c in range(len(ALL_CONTEXTS)):
                row[c] += int(t[c, pa])
        for pa in numpy.nonzero(n)[0]:
            who = ':'.join(self.lookup(int(pa)))
            if who not in lowest or pa < lowest[who][0]:
                lowest[who] = (int(pa), int(n[pa]))
        t[:] = 0
        n[:] = 0
        return dict(functions=dict(functions),
                    entries={k: v[1] for k, v in lowest.items()})

    def mask_nmi(self):
        """Masked T so far in sections the NMI opened (its handlers)."""
        return int(self.profile.arrays()[2][MASK_OWNER_NMI])

    def expected_ticks(self, t0, t1):
        """RT ticks the clock's rate gives over [t0, t1): its running
        intervals, each from the reply that started it."""
        total, events = 0, self.rt_events
        for i, (at, hz, _gap, _guard) in enumerate(events):
            end = events[i + 1][0] if i + 1 < len(events) else t1
            lo, hi = max(at, t0), min(end, t1)
            if hz and hi > lo:
                total += (hi - at) * hz // CPU_HZ - (lo - at) * hz // CPU_HZ
        return total

    def owner_name(self, owner):
        if owner == MASK_OWNER_NMI:
            return 'nmi'
        return ':'.join(self.lookup(owner)) if self.located else '%05x' % owner

    def drive(self, done):
        z, stops = self.z, self.stops
        check_first = True
        for _ in range(LIMIT):
            reason, _n = z.run(LIMIT, stops, check_first=check_first)
            if reason != 'stop':
                raise AssertionError(('run ended', reason, hex(z.pc), self.phase))
            check_first = False
            if self.at_stop(done):
                return
        raise AssertionError('stop limit')

    def drive_to_exit(self, since):
        r, z = self.replay, self.z
        # The profile is off; the stops would only slow the exit.
        r.run_to_pattern(z, r"\n/> $", limit=LIMIT, since=since)
        trace = ''.join(z.glyphs[since:])
        if 'woh: finished' not in trace:
            raise AssertionError(('WoH did not finish', trace[-300:]))
        self.exit_trace = trace

    # -- the stop handler ------------------------------------------------------
    def set_ctx(self):
        self.state.ctx = self.ctx_stack[-1]

    def at_stop(self, done):
        z = self.z
        pc = z.pc
        # Returns first: a frame's return address.
        while self.frames and self.frames[-1]['ret'] == pc and z.sp > self.frames[-1]['sp']:
            self.close_frame(self.frames.pop())
        if pc == RT_AT and self.located and z.rt_hz:
            level = self.ring_level()
            row = self.levels[self.phase]
            row[0] = min(row[0], level)
            row[1] += level
            row[2] += 1
            if level < self.level_min[0]:
                self.level_min = (level, self.phase, z.tstates)
            return False
        if self.pid is None and z.mapper.dat_bank == 1:
            pid = process_here(self.replay, z)
            if pid is not None and pid != self.shell and pc in (0x0028, 0x0030):
                self.pid = pid
        if pc in (0x0028, 0x0030) and self.woh_here():
            if not self.located:
                self.locate_app()
                self.classify()
                self.located = True
                self.level_min = (1 << 30, None, 0)
            self.open_crossing(pc)
            return False
        if pc in self.entries:
            for segment, address, sig, ctx, name in self.entries[pc]:
                if self.located and self.shows((segment, address, sig)):
                    self.open_ctx(name, ctx)
                    break
        if pc == self.key[1] and self.located and self.shows(self.key) and \
                not any(f['kind'] == 'ctx' for f in self.frames):
            st = self.probe_state()
            if st and done(st):
                return True
        return False

    def snapshot(self):
        return (self.z.tstates, float(self.cls_t[NMI].sum() + self.cls_t[IRQ].sum()),
                float(self.idle_t.sum()))

    def push(self, frame):
        z = self.z
        frame.update(ret=z.rd16(z.sp), sp=z.sp, phase=self.phase, start=self.snapshot())
        self.frames.append(frame)
        self.stops.add(frame['ret'])

    def open_ctx(self, name, ctx):
        z = self.z
        top = self.frames[-1] if self.frames else None
        # An interrupt that returns to the entry is the same call.
        if top and top.get('name') == name and top['ret'] == z.rd16(z.sp) and top['sp'] == z.sp:
            return
        if name == '_snd_pcm_service' and z.rt_hz:
            self.service_entry()
        self.push(dict(kind='ctx', name=name, ctx=CTX[ctx]))
        self.ctx_stack.append(CTX[ctx])
        self.set_ctx()

    def open_crossing(self, pc):
        z = self.z
        if pc == 0x0030:
            number = z.a
            label = SYSCALLS.get(number, 'SYS_%02X' % number)
            frame = dict(kind='syscall', number=number, label=label, hl=z.hl)
            if number == 0x07:
                handle, op = z.rd(z.hl), z.rd(z.hl + 1)
                frame['label'] = 'CALL %s op%d' % (self.handles.get(handle, 'h%d' % handle), op)
                frame['handle'], frame['op'] = handle, op
                frame['length'] = z.rd16(z.hl + 6)
            elif number == 0x06:
                path, length = z.rd16(z.hl), z.rd16(z.hl + 2)
                frame['path'] = bytes(z.rd(path + i) for i in range(min(length, 64))).decode('latin-1')
        else:
            op = z.h
            frame = dict(kind='view', label='VIEW %s' % VIEW_OPS.get(op, 'op%d' % op))
        self.push(frame)

    def close_frame(self, frame):
        z = self.z
        self.stops.remove(frame['ret'])
        t0, inter0, idle0 = frame['start']
        t1, inter1, idle1 = self.snapshot()
        if frame['kind'] == 'ctx':
            self.ctx_stack.pop()
            self.set_ctx()
            row = self.calls[frame['phase'], frame['name']]
            row[0] += 1
            row[1] += t1 - t0
            row[2] = max(row[2], t1 - t0)
            row[3].append(t1 - t0)
            if frame['name'] == '_snd_pcm_service' and self.services:
                self.services[-1]['exit'] = t1
            return
        if frame['kind'] == 'syscall' and frame['number'] == 0x06 and not z.f & 1:
            self.handles[z.hl & 0xFF] = frame.get('path', '?')
        self.ledger.append((frame['label'], frame['phase'], t1 - t0, inter1 - inter0,
                            idle1 - idle0, self.ctx_stack[-1], frame.get('length', 0)))

    def service_site(self):
        """The call site that asked for this service: the return address
        below the music wrappers, as function+offset, and whether the game
        waits for input."""
        z = self.z
        ret = z.rd16(z.sp)
        for frame in reversed(self.frames):
            if frame['kind'] != 'ctx' or frame['name'] not in MUSIC_WRAPPERS:
                break
            ret = frame['ret']
        segment, module, name = self.build.name('home', ret)
        try:
            start = self.build.address(name)[1] if name != '?' else 0
        except KeyError:
            return name        # a veneer's return (a caller in another segment)
        return '%s+%d' % (name, ret - start)

    def service_entry(self):
        z = self.z
        now = z.tstates
        caller = self.service_site()
        mark = dict(t=now, phase=self.phase, caller=caller, cls=self.cls_t.copy(),
                    idle=float(self.idle_t.sum()), level=self.ring_level())
        last = self.last_service
        if last is not None and last['clock'] == self.rt_events[-1][0]:
            gap = dict(tstates=now - last['t'], phase=self.phase, from_phase=last['phase'],
                       from_caller=last['caller'], to_caller=caller,
                       level_at_end=mark['level'],
                       ctx=(mark['cls'] - last['cls'])[:len(ALL_CONTEXTS)].sum(axis=1).tolist(),
                       crossing=float((mark['cls'] - last['cls'])[:, CLASS_CROSSING].sum()),
                       idle=mark['idle'] - last['idle'])
            self.gaps.append(gap)
        mark['clock'] = self.rt_events[-1][0]
        self.last_service = mark
        self.services.append(mark)


# --- results --------------------------------------------------------------------

def percentile(values, p):
    """The nearest-rank percentile."""
    if not values:
        return 0
    values = sorted(values)
    return values[min(len(values) - 1, max(0, -(-len(values) * p // 100) - 1))]


def buckets_of(cls, idle):
    """{bucket: T} from a phase's class-by-context and idle deltas."""
    cls = numpy.array(cls)
    out = collections.OrderedDict()
    for name in CONTEXTS:
        out[name] = int(cls[CTX[name], CLASS_PLAIN])
    out['crossings'] = int(cls[:len(CONTEXTS), CLASS_CROSSING].sum())
    out['nmi'] = int(cls[NMI].sum())
    out['irq'] = int(cls[IRQ].sum())
    out['idle'] = int(sum(idle))
    return out


# OS layers of the profile, first match wins: (layer, rule(owner, module, function)).
LAYER_RULES = (
    ('crossing', lambda o, m, f: (o == 'kernel' and m in KERNEL_CROSSING_MODULES) or
     (o.startswith('woh') and m in APP_CROSSING_MODULES) or m == 'page0' and f.startswith('vector_002')),
    ('rt_handler', lambda o, m, f: o == 'rt'),
    ('syscall', lambda o, m, f: m == 'page0' and f == 'vector_0030'),
    ('rt_vector', lambda o, m, f: m == 'rt_vector' or (m == 'page0' and f == 'vector_0066')),
    ('syscall', lambda o, m, f: o == 'kernel' and any(x in m for x in ('gate', 'syscall', 'dispatch'))),
    ('ipc', lambda o, m, f: o == 'kernel' and m.startswith('ipc')),
    ('copy', lambda o, m, f: o == 'kernel' and 'copy' in m),
    ('vfs', lambda o, m, f: o == 'kernel' and any(x in m for x in ('vfs', 'router', 'handles', 'path',
                                                                    'object', 'ns', 'workspace'))),
    ('fat', lambda o, m, f: o == 'driver:iocfat'),
    ('lane', lambda o, m, f: o == 'driver:ioc' and m == 'ioc_io' and f != '_ioc_crc16'),
    ('driver', lambda o, m, f: o.startswith('driver:')),
    ('kernel', lambda o, m, f: o == 'kernel'),
    ('app', lambda o, m, f: o.startswith('woh')),
    ('caller', lambda o, m, f: o == 'probe'),
    ('unknown', lambda o, m, f: True),
)


def layer_of(name):
    owner, module, function = (name.split(':', 2) + ['', ''])[:3]
    if owner == 'woh' and ':' in function:   # woh:<segment>:module:function
        module, function = function.split(':', 1)
    if owner.startswith('driver'):           # driver:<name>:module:function
        parts = name.split(':')
        owner, module, function = ':'.join(parts[:2]), parts[2], ':'.join(parts[3:])
    for layer, rule in LAYER_RULES:
        if rule(owner, module, function):
            return layer
    return 'unknown'


def merge_profiles(phases):
    functions = collections.defaultdict(lambda: [0] * len(ALL_CONTEXTS))
    entries = collections.Counter()
    for p in phases:
        for name, row in p['profile']['functions'].items():
            acc = functions[name]
            for i, v in enumerate(row):
                acc[i] += v
        entries.update(p['profile']['entries'])
    return functions, entries


def profile_rows(functions, entries, total, top=40):
    rows = sorted(functions.items(), key=lambda kv: -sum(kv[1]))[:top]
    return [dict(function=name, tstates=sum(row), share=round(sum(row) / total, 4),
                 entries=entries.get(name, 0), layer=layer_of(name),
                 contexts={ALL_CONTEXTS[i]: v for i, v in enumerate(row) if v})
            for name, row in rows]


def layers_by_context(functions):
    out = collections.defaultdict(collections.Counter)
    for name, row in functions.items():
        layer = layer_of(name)
        for i, v in enumerate(row):
            if v:
                out[ALL_CONTEXTS[i]][layer] += v
    return {k: dict(v.most_common()) for k, v in out.items()}


def crossing_ledger(w, phases, functions, entries, span):
    """Every crossing of the phases by kind: the syscalls and view-vector
    operations (inclusive T, counted at their RST), then the layers
    under them and the veneer engine (exclusive T of their code, counted
    at their entry functions)."""
    rows = collections.defaultdict(lambda: [0, 0, 0, 0, 0, 0])
    for label, phase, total, inter, idle, ctx, length in w.ledger:
        if phase not in phases:
            continue
        r = rows[label]
        r[0] += 1
        r[1] += total
        r[2] += inter
        r[3] += idle
        r[4] = max(r[4], total)
        r[5] += length
    out = []
    for label, (count, total, inter, idle, worst, length) in sorted(rows.items(), key=lambda kv: -kv[1][1]):
        own = total - inter - idle
        row = dict(kind=label, level='crossing', count=count, tstates=total, each=round(total / count),
                   own_each=round(own / count), interrupts=int(inter), idle=int(idle), worst=worst,
                   share=round(total / span, 4))
        if length and label.endswith('op0'):
            row['bytes'] = length
        out.append(row)

    def exclusive(kind, select, counted):
        t = sum(sum(row[:len(CONTEXTS)]) for name, row in functions.items() if select(name))
        n = sum(entries.get(name, 0) for name in counted)
        if t:
            out.append(dict(kind=kind, level='layer', count=n, tstates=t,
                            each=round(t / n) if n else None, share=round(t / span, 4)))
    names = list(functions)
    find = lambda *keys: [n for n in names if any(n.endswith(':' + k) for k in keys)]
    exclusive('veneer engine (kos_vcall, veneer stubs)',
              lambda n: ':kos_vcall:' in n or ':kos_veneers:' in n, find('kos_vcall'))
    exclusive('view gate (vopen, vreplace, vclose)', lambda n: ':kos_viewgate:' in n,
              find('_vopen', '_vreplace', '_vclose'))
    exclusive('kernel view ops (RST 28h body)', lambda n: n.startswith('kernel:view_ops_mk2:'),
              find('kos_view_entry'))
    for layer, counted in (('syscall', ('kos_syscall_entry',)),
                           ('ipc', ('_ipc_syscall_call_object',)),
                           ('copy', ('_kos_page_copy', '_kos_pages_copy', '_kos_driver_copy')),
                           ('vfs', ()), ('fat', ('_iocfat_file_read',)),
                           ('lane', ('_ioc_io_bulk_read',)), ('driver', ()), ('kernel', ())):
        exclusive('layer: ' + layer, lambda n, l=layer: layer_of(n) == l
                  and not n.startswith('kernel:view_ops_mk2:'), find(*counted))
    return out


def read_cost(w, phases, ctx_names, functions_by_phase):
    """The reads of `ctx_names` in `phases`: bytes, inclusive T, and the
    per-512-byte cost."""
    reads = [e for e in w.ledger if e[1] in phases and ALL_CONTEXTS[e[5]] in ctx_names
             and e[0].startswith('CALL /fs/') and e[0].endswith('op0')]
    if not reads:
        return None
    total = sum(e[2] for e in reads)
    inter = sum(e[3] for e in reads)
    nbytes = sum(e[6] for e in reads)
    units = nbytes / 512
    return dict(reads=len(reads), bytes=nbytes, tstates=total, interrupts=int(inter),
                per_512=round(total / units), per_512_own=round((total - inter) / units),
                ms_per_512=ms(total / units))


def dominant(gap):
    """The host context that took most of a gap (interrupts aside)."""
    ctx = gap['ctx'][:len(CONTEXTS)]
    return CONTEXTS[max(range(len(ctx)), key=lambda i: ctx[i])]


def gap_summary(gaps):
    values = [g['tstates'] for g in gaps]
    if not values:
        return None
    hist = collections.OrderedDict()
    edges = [e * CPU_HZ // 1000 for e in GAP_EDGES_MS]
    for g in values:
        i = bisect.bisect_left(edges, g)
        label = ('<=%d ms' % GAP_EDGES_MS[i]) if i < len(edges) else '>%d ms' % GAP_EDGES_MS[-1]
        hist[label] = hist.get(label, 0) + 1
    order = {('<=%d ms' % e): i for i, e in enumerate(GAP_EDGES_MS)}
    hist = collections.OrderedDict(sorted(hist.items(), key=lambda kv: order.get(kv[0], 99)))
    long = sorted((g for g in gaps if g['tstates'] >= LONG_GAP_MS * CPU_HZ // 1000),
                  key=lambda g: -g['tstates'])
    causes = collections.defaultdict(lambda: dict(count=0, tstates=0, max=0, ctx=collections.Counter()))
    for g in long:
        c = causes['%s; %s -> %s' % (dominant(g), g['from_caller'], g['to_caller'])]
        c['count'] += 1
        c['tstates'] += g['tstates']
        c['max'] = max(c['max'], g['tstates'])
        for i, v in enumerate(g['ctx']):
            c['ctx'][ALL_CONTEXTS[i]] += v
    cause_rows = []
    for key, c in sorted(causes.items(), key=lambda kv: -kv[1]['tstates']):
        cause_rows.append(dict(sites=key, count=c['count'], max_ms=ms(c['max']),
                               mean_ms=ms(c['tstates'] // c['count']),
                               composition={k: round(v / c['tstates'], 3)
                                            for k, v in c['ctx'].most_common(6) if v}))
    return dict(count=len(values), max_ms=ms(max(values)), p99_ms=ms(percentile(values, 99)),
                p90_ms=ms(percentile(values, 90)), p50_ms=ms(percentile(values, 50)),
                histogram=hist, long_gap_ms=LONG_GAP_MS, long_gaps=len(long), causes=cause_rows,
                longest=[dict(ms=ms(g['tstates']), phase=g['phase'], cause=dominant(g),
                              sites='%s -> %s' % (g['from_caller'], g['to_caller']),
                              ring_at_end=g['level_at_end'],
                              composition={ALL_CONTEXTS[i]: round(v / g['tstates'], 3)
                                           for i, v in enumerate(g['ctx']) if v / g['tstates'] >= 0.02})
                         for g in long[:15]])


def call_table(w, phases):
    """The context functions' calls in `phases`: count, inclusive T
    (interrupts included), mean, p90 and longest."""
    rows = collections.defaultdict(lambda: [0, 0, 0, []])
    for (phase, name), (count, total, worst, each) in w.calls.items():
        if phase in phases:
            r = rows[name]
            r[0] += count
            r[1] += total
            r[2] = max(r[2], worst)
            r[3] += each
    return [dict(function=name, calls=c, tstates=t, mean_ms=ms(t / c),
                 p90_ms=ms(percentile(e, 90)), max_ms=ms(m))
            for name, (c, t, m, e) in sorted(rows.items(), key=lambda kv: -kv[1][1])]


def summarize(w):
    b, z = w.build, w.z
    _t, _n, mask_t, mask_n, mask_max = w.profile.arrays()
    phases, turn_rows = [], []
    for p in w.phases:
        total = p['tstates']
        buckets = buckets_of(p['cls'], p['idle'])
        lo_g, hi_g = p['gaps']
        lv = w.levels.get(p['name'])
        gaps = gap_summary(w.gaps[lo_g:hi_g])
        row = dict(
            name=p['name'], tstates=total, ms=ms(total),
            buckets={k: dict(tstates=v, share=round(v / total, 4)) for k, v in buckets.items()},
            bucket_sum=sum(buckets.values()),
            nmi=p['nmi'], rt_ticks=p['rt_ticks'], expected_ticks=p['expected_ticks'],
            lane_hold_t=p['lane_hold_t'], card_commands=p['card_commands'],
            underrun_pages=p.get('underrun_pages'), drain_pages=p.get('drain_pages'),
            ring_min=lv[0] if lv and lv[2] else None,
            ring_mean=round(lv[1] / lv[2]) if lv and lv[2] else None,
            services=sum(1 for s in w.services if s['phase'] == p['name']),
            gap_max_ms=gaps['max_ms'] if gaps else None, gap_p99_ms=gaps['p99_ms'] if gaps else None,
            masked=dict(total=p['mask_total'], sections=p['mask_sections'],
                        share=round(p['mask_total'] / total, 4), nmi=p['mask_nmi'],
                        other=p['mask_total'] - p['mask_nmi'],
                        other_share=round((p['mask_total'] - p['mask_nmi']) / total, 4),
                        worst=p['mask_worst']),
            crossings=p['ledger'][1] - p['ledger'][0], state=p['state'])
        phases.append(row)
        if p['name'] in w.turn_names:
            turn_rows.append((p, row))
    turn_names = tuple(p['name'] for p, _ in turn_rows)
    turn_total = sum(r['tstates'] for _, r in turn_rows)
    turn_buckets = collections.Counter()
    for _, r in turn_rows:
        for k, v in r['buckets'].items():
            turn_buckets[k] += v['tstates']
    functions, entries = merge_profiles([p for p, _ in turn_rows])
    all_functions, all_entries = merge_profiles(w.phases)
    whole = sum(p['tstates'] for p in w.phases)
    turn_gaps = [g for g in w.gaps if g['phase'] in turn_names]
    owners = collections.Counter()
    owner_n, owner_max = collections.Counter(), collections.Counter()
    for pa in numpy.nonzero(mask_t)[0]:
        name = w.owner_name(int(pa))
        owners[name] += int(mask_t[pa])
        owner_n[name] += int(mask_n[pa])
        owner_max[name] = max(owner_max[name], int(mask_max[pa]))
    lv = [w.levels[n] for n in turn_names if n in w.levels and w.levels[n][2]]
    out = dict(
        schema=SCHEMA, board='mk2',
        inputs=dict(image_sha256=sha(IMAGE), exe_sha256=sha(b.exe), archive_sha256=sha(b.archive),
                    music=w.music),
        workload=dict(commands=list(w.commands), turns=list(turn_names),
                      boundaries='phase: input enqueue to the next waiting epoch (title: the title shown)',
                      wall_seconds=round(w.wall, 1), output_hash=w.phases[-1]['state']['output_hash'],
                      output_bytes=w.phases[-1]['state']['output_bytes']),
        totals=dict(tstates=whole, nmi=sum(p['nmi'] for p in w.phases),
                    rt_ticks=sum(p['rt_ticks'] for p in w.phases),
                    expected_ticks=sum(p['expected_ticks'] for p in w.phases),
                    ring_min=dict(samples=w.level_min[0], phase=w.level_min[1], at=w.level_min[2]),
                    underrun_pages=sum(p.get('underrun_pages') or 0 for p in w.phases),
                    lost_ticks=dict(count=int(w.state.merged_ticks),
                                    last_at=':'.join(w.lookup(w.state.merged_pa)) if w.state.merged_ticks else None),
                    lane_hold_t=w.hold_t, rt_events=[list(e) for e in w.rt_events],
                    anomalies=dict(w.anomalies),
                    buckets={k: dict(tstates=v, share=round(v / whole, 4)) for k, v in
                             sum((collections.Counter({k: v['tstates'] for k, v in r['buckets'].items()})
                                  for r in phases), collections.Counter()).items()}),
        phases=phases,
        turns=dict(tstates=turn_total, ms=ms(turn_total),
                   buckets={k: dict(tstates=v, share=round(v / turn_total, 4)) for k, v in turn_buckets.items()},
                   underrun_pages=sum(r['underrun_pages'] or 0 for _, r in turn_rows),
                   ring_min=min(x[0] for x in lv) if lv else None,
                   nmi=sum(r['nmi'] for _, r in turn_rows),
                   expected_ticks=sum(r['expected_ticks'] for _, r in turn_rows),
                   masked=dict(total=sum(r['masked']['total'] for _, r in turn_rows),
                               nmi=sum(r['masked']['nmi'] for _, r in turn_rows),
                               other=sum(r['masked']['other'] for _, r in turn_rows),
                               worst=max((r['masked']['worst'] for _, r in turn_rows),
                                         key=lambda m: m['tstates'])),
                   service_gaps=gap_summary(turn_gaps),
                   profile=profile_rows(functions, entries, turn_total),
                   layers=layers_by_context(functions),
                   ledger=crossing_ledger(w, turn_names, functions, entries, turn_total),
                   calls=call_table(w, turn_names),
                   music_reads=read_cost(w, turn_names, ('music_io',), None),
                   scene_reads=read_cost(w, turn_names, ('scene_io',), None)),
        startup=dict(ledger=crossing_ledger(w, ('startup',), *merge_profiles(
                         [p for p in w.phases if p['name'] == 'startup']),
                         sum(p['tstates'] for p in w.phases if p['name'] == 'startup')),
                     story_reads=read_cost(w, ('startup',), ('story_load',), None),
                     music_reads=read_cost(w, ('startup',), ('music_io',), None)),
        service_gaps=gap_summary(w.gaps),
        masked=dict(total=int(w.state.mask_total), sections=int(w.state.mask_sections),
                    owners=[dict(owner=k, tstates=v, sections=owner_n[k], longest=owner_max[k])
                            for k, v in owners.most_common(25)]),
        profile=profile_rows(all_functions, all_entries, whole),
    )
    if w.idle:
        out['idle'] = idle_summary(w, phases)
    out['changes'] = scene_changes(w, phases)
    return out


def call_ms(w, phase, name):
    row = w.calls.get((phase, name))
    return (row[0], ms(row[1])) if row else (0, 0.0)


def idle_summary(w, phases):
    """The input waits before the commands: the scene loader's calls
    (count, ms; a call with no work left returns at once)."""
    rows = [p for p in phases if p['name'].startswith('idle-')]
    return dict(seconds=w.idle, underrun_pages=sum(p['underrun_pages'] or 0 for p in rows),
                gap_max_ms=max((p['gap_max_ms'] or 0) for p in rows) if rows else None,
                phases=[dict(name=p['name'], underrun_pages=p['underrun_pages'], gap_max_ms=p['gap_max_ms'],
                             gap_p99_ms=p['gap_p99_ms'], ring_min=p['ring_min'],
                             scene_step_calls=call_ms(w, p['name'], '_scene_step')) for p in rows])


def scene_changes(w, phases):
    """Each turn that shows another (room, state): its path (cold: the
    image read from the card in the turn; staged: no upload; else a
    slot's upload) and the time of its render_scene."""
    out, pair = [], None
    for p in phases:
        st = p['state'] or {}
        now = (st.get('room'), st.get('scene_state'))
        if p['name'] in w.turn_names and pair is not None and now != pair:
            reads = call_ms(w, p['name'], '_resources_scene')[0]
            change = call_ms(w, p['name'], '_scene_change')[1]
            kind = 'cold' if reads else 'staged' if change < 100 else 'ram'
            out.append(dict(phase=p['name'], pair=list(now), kind=kind,
                            render_scene_ms=call_ms(w, p['name'], '_render_scene')[1],
                            scene_change_ms=change, phase_ms=p['ms'], underrun_pages=p['underrun_pages']))
        if not p['name'].startswith('idle-') and p['name'] != 'title':
            pair = now
    return out


# --- the 11,025 Hz music ------------------------------------------------------

def music_info(archive):
    """The archive's music resource header (KRES unpack through the SDK)."""
    tool = SDK / 'tools/kres'
    with tempfile.TemporaryDirectory(prefix='rt-kres-') as tmp:
        out = Path(tmp) / 'x'
        subprocess.run([str(tool), 'unpack', str(archive), str(out)], check=True,
                       stdout=subprocess.DEVNULL)
        for path in out.iterdir():
            data = path.read_bytes()
            if data[:4] == b'KPCM':
                codec, rate, samples = data[5], *struct.unpack_from('<II', data, 8)
                return dict(resource=path.name, codec=codec, rate=rate, samples=samples,
                            sha256=hashlib.sha256(data).hexdigest())
    return None


def music_variant(archive, pcm, output):
    """`archive` with its music resource replaced by the stream `pcm`."""
    tool = SDK / 'tools/kres'
    with tempfile.TemporaryDirectory(prefix='rt-kres-') as tmp:
        stage = Path(tmp) / 'stage'
        subprocess.run([str(tool), 'unpack', str(archive), str(stage)], check=True,
                       stdout=subprocess.DEVNULL)
        music = [p for p in stage.iterdir() if p.read_bytes()[:4] == b'KPCM']
        if len(music) != 1:
            raise AssertionError(('one music resource expected', music))
        music[0].write_bytes(Path(pcm).read_bytes())
        subprocess.run([str(tool), 'pack', str(stage), str(output)], check=True,
                       stdout=subprocess.DEVNULL)
        subprocess.run([str(tool), 'verify', str(output)], check=True, stdout=subprocess.DEVNULL)
    return output


def run_workload(app, archive=None, short=False, vdp='fixed', commands=None, idle=0.0):
    build = WohBuild(app, archive)
    w = Workload(build, short, vdp, commands, idle)
    w.music = music_info(build.archive)
    w.run()
    return w, summarize(w)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--app', type=Path, default=WOH / 'app', help='the WoH app tree')
    p.add_argument('--archive', type=Path, help='resource archive (default: the build\'s WOH.KPR)')
    p.add_argument('--music', type=Path, help='a KPCM stream to put in a copy of the archive')
    p.add_argument('--short', action='store_true', help='title, startup and one turn')
    p.add_argument('--read-layers', action='store_true', help='also the 512-byte read layers')
    p.add_argument('--vdp', choices=('fixed', 'mame-on', 'mame-off'), default='fixed',
                   help="command timing: the peer's fixed window, or MAME's v9938 tables with sprites on/off")
    p.add_argument('--commands', help='the walk: commands separated by commas (default: %s)' % ','.join(COMMANDS))
    p.add_argument('--idle', type=float, default=0.0,
                   help='seconds of input wait before each command, each its own phase idle-<command>')
    p.add_argument('--output', type=Path, required=True)
    a = p.parse_args()
    archive = a.archive
    tmp = None
    if a.music:
        tmp = tempfile.TemporaryDirectory(prefix='rt-music-')
        base = archive or (a.app / 'build/WestOfHouse/WOH.KPR')
        archive = music_variant(base, a.music, Path(tmp.name) / 'WOH.KPR')
    commands = [c.strip() for c in a.commands.split(',')] if a.commands else None
    w, out = run_workload(a.app, archive, a.short, a.vdp, commands, a.idle)
    out['inputs']['vdp'] = a.vdp
    out['inputs']['idle'] = a.idle
    if a.music:
        out['inputs']['music_source'] = dict(path=str(a.music), sha256=sha(a.music))
    if a.read_layers:
        import realtime_read
        out['read_layers'] = realtime_read.measure(a.app)
    a.output.write_text(json.dumps(out, indent=1) + '\n')
    print('wrote %s (%d phases, %.1f s)' % (a.output, len(out['phases']), w.wall))


if __name__ == '__main__':
    main()
