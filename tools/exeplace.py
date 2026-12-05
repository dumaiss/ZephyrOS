#!/usr/bin/env python3
"""Place native executable objects in permanent runs and named segments.

Usage:
    exeplace.py analyze LINKSCRIPT
    exeplace.py link LINKSCRIPT OUTDIR STACK [PERMANENT.rel ...] [MODULE=SEGMENT ...]
                [--declared=MODULE[@CALLER+...] ...] [--headroom=BYTES]
                [--board=mk2] [--zones=SPEC] [--overlays=SPEC]
                [--datasegs=SPEC] [--stack-top=ADDR] [--private=A.rel:..]

ASxxxx XL4 objects supply areas, symbols and relocations. The placer resolves
library members in linker order, assigns code/data/constants, rewrites their
areas and crossings and emits placed.lk, placement.json and placement.txt.
Permanent veneers preserve cross-segment calls. Pointer targets and their
closures stay permanent unless their declared callers share a pinned segment.
Plain programs that fit link as written; oversized ones receive a complete
CODE-zone/overlay plan. Named CODE/DATA segments share declared logical zones.
The packer reads placed segment streams directly from the relocated objects.
"""

import json
import os
import re
import subprocess
import sys
from collections import OrderedDict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import exepack  # noqa: E402  (parse_zones, zone_hit, zone_label)

R_BYTE = 0x01
R_SYM = 0x02
R_PCR = 0x04

# Opcodes whose 16-bit operand is a code target: CALL, JP and their
# conditional forms.  Any other relocated word is an address reference.
CALL_OPS = {0xCD, 0xC4, 0xCC, 0xD4, 0xDC, 0xE4, 0xEC, 0xF4, 0xFC}
JUMP_OPS = {0xC3, 0xC2, 0xCA, 0xD2, 0xDA, 0xE2, 0xEA, 0xF2, 0xFA}

CODE_AREAS = {"_CODE", "_HOME", "_GSINIT", "_GSFINAL", "_CABS"}
DATA_AREAS = {"_DATA", "_INITIALIZED", "_INITIALIZER", "_DABS"}
# A program's constant data (mk/kos.mk compiles its C sources with
# --constseg RCONST): always resident, in the image after the code, since
# a pointer to a string or a table may be read from any zone.
CONST_AREA = "_RCONST"


class PlaceError(Exception):
    """Placement/relocation refusal with ordinary Exception message lifetime."""
    pass


class Module(object):
    """Mutable parsed ASxxxx XL4 object and its relocation-derived ownership facts.

    name/origin identify module and source; text retains immutable input. areas
    and symbols own mutable parsed rows. refs/words are coarse relocation facts;
    exact_refs/code_words/bcall_sites/images derive emitted offsets after byte
    relocation compression. Constructor parses immediately without full format
    validation; malformed trusted objects can raise ordinary indexing/match errors.
    Consumers borrow these containers for the module lifetime; no file handles owned."""

    def __init__(self, name, origin, text):
        """Retain name/origin/text, initialize owned metadata containers and parse text.

        origin is path or archive-member identity. Parsing errors may leave a partially
        initialized instance; caller provides trusted XL4 text. No files read/written."""
        self.name = name
        self.origin = origin          # "path" or "lib.lib(member)"
        self.text = text
        self.areas = []               # [name, size, flags]
        self.symbols = []             # [name, defined, area_index, value]
        self.refs = []                # (symbol, kind, from_area)
        self.words = []               # (from_area, target_area) address words
        self.exact_refs = []          # refs classified from exact offsets
        self.code_words = []          # (area index, offset, at) LD rr,#label
        self.bcall_sites = set()      # (area index, at) CALL ___sdcc_bcall_ehl
        self.images = {}              # area index -> {offset: emitted byte}
        self._parse()

    def _parse(self):
        """Populate area/symbol/reference facts from retained XL4 object text.

        Return None; mutate this module's lists/images via _exact. Assumes A/S matches,
        XL4 four-byte addresses and complete relocation tuples; malformed inputs may
        raise AttributeError/IndexError/ValueError. Does not reset existing state.
        Algorithm:
            Track area/symbol tables and pending T bytes in source order. On R, pair
            pending text with its area, collect coarse emitted bytes and distinguish
            symbol versus area references. Classify CALL/JP operands from preceding
            opcode, then invoke exact-offset decoding to account for byte relocations.
            Clear pending T only after R processing. No external state/files; partial
            module metadata remains on error."""
        # Phase 1: Track XL4 area/symbol tables and pending text records.
        current_area = -1
        images = {}
        last_t = None
        for line in self.text.splitlines():
            if not line:
                continue
            tag = line[0]
            if tag == "A":
                m = re.match(r"A (\S+) size (\S+) flags (\S+)", line)
                self.areas.append([m.group(1), int(m.group(2), 16),
                                   int(m.group(3), 16)])
                current_area = len(self.areas) - 1
                images[current_area] = {}
            elif tag == "S":
                m = re.match(r"S (\S+) (Def|Ref)([0-9A-Fa-f]+)", line)
                defined = m.group(2) == "Def"
                self.symbols.append([m.group(1), defined,
                                     current_area if defined else -1,
                                     int(m.group(3), 16)])
            elif tag == "T":
                last_t = [int(x, 16) for x in line[2:].split()]
            # Phase 2: Pair relocation rows with pending bytes and classify coarse edges.
            elif tag == "R":
                items = [int(x, 16) for x in line[2:].split()]
                area = items[2] | (items[3] << 8)
                if last_t is None:
                    continue
                base = (last_t[0] | (last_t[1] << 8) |
                        (last_t[2] << 16) | (last_t[3] << 24))
                data = last_t[4:]
                img = images.setdefault(area, {})
                for i, byte in enumerate(data):
                    img[base + i] = byte
                for k in range(4, len(items), 4):
                    mode, pos = items[k], items[k + 1]
                    index = items[k + 2] | (items[k + 3] << 8)
                    if not mode & R_SYM:
                        # An area-relative address word (a function
                        # pointer to a static function has no symbol).
                        # Inside a code area it is an operand or a jump
                        # table of the module itself; anywhere else it is
                        # data holding the address of code.
                        if (not mode & (R_BYTE | R_PCR) and
                                area < len(self.areas) and
                                self.areas[area][0] not in CODE_AREAS and
                                index < len(self.areas)):
                            self.words.append((self.areas[area][0],
                                               self.areas[index][0]))
                        continue
                    symbol = self.symbols[index][0]
                    at = base + pos - 4
                    kind = "byte" if mode & R_BYTE else "addr"
                    if kind == "addr":
                        op = img.get(at - 1)
                        if op in CALL_OPS:
                            kind = "call"
                        elif op in JUMP_OPS:
                            kind = "jump"
                    self.refs.append((symbol, kind,
                                      self.areas[area][0]
                                      if area < len(self.areas) else "?"))
                # Phase 3: Derive exact emitted offsets after byte-field compression.
                self._exact(area, base, data, items)
                last_t = None

    def _exact(self, area, base, data, items):
        """Decode one T/R pair into exact emitted offsets and classified references.

        area is area index, base is area-relative byte address, data is borrowed T
        payload bytes and items is R tuple bytes. Mutate self.images/exact_refs/
        code_words/bcall_sites; return None. Caller supplies valid XL4 structure.
        Algorithm:
            Index relocations by T position, then emit one byte for a four-byte byte-
            relocation field while advancing source by four. Record target operands
            at resulting offsets. Classify CALL/JP, relative/byte/address references;
            retain area-relative code-address loads and banked adapter call sites.
            These facts support pointer escape checks. Errors leave partial metadata;
            no filesystem effects or rollback."""
        # Phase 1: Index relocation fields by their uncompressed T-record positions.
        relocs = {}
        for k in range(4, len(items), 4):
            relocs[items[k + 1] - 4] = (items[k], items[k + 2] |
                                        (items[k + 3] << 8))
        img = self.images.setdefault(area, {})
        at, i, fields = base, 0, []
        # Phase 2: Emit exact bytes; a four-byte byte-relocation field emits one.
        while i < len(data):
            if i in relocs:
                fields.append((at, relocs[i]))
            img[at] = data[i]
            if i in relocs and relocs[i][0] & R_BYTE:
                i += 4
                at += 1
            else:
                i += 1
                at += 1
        name = self.areas[area][0] if area < len(self.areas) else "?"
        # Phase 3: Classify exact operand references and banked adapter sites.
        for offset, (mode, index) in fields:
            op = img.get(offset - 1)
            branch = "call" if op in CALL_OPS else (
                "jump" if op in JUMP_OPS else None)
            if not mode & R_SYM:
                if (not mode & (R_BYTE | R_PCR) and branch is None and
                        name in CODE_AREAS and index < len(self.areas) and
                        self.areas[index][0] in CODE_AREAS):
                    # LD rr,#label: the word holds the label's offset.
                    self.code_words.append(
                        (index, img.get(offset, 0) |
                         (img.get(offset + 1, 0) << 8), offset))
                continue
            kind = "relative" if mode & R_PCR else (
                "byte" if mode & R_BYTE else (branch or "addr"))
            if kind == "call" and self.symbols[index][0] == BCALL:
                self.bcall_sites.add((area, offset - 1))
            self.exact_refs.append((self.symbols[index][0], kind, name))

    def static_code_addresses(self):
        """Return own-code address values that may escape, as (area_name,offset) rows.

        Read parsed code_words/images without mutation. Recognize contiguous word
        jump tables, targets that name another recorded word, JP dispatch and the
        LD HL target immediately before banked CALL; do not treat those as escapes.
        Algorithm:
            Group address fields by area and find word-table positions. Traverse sorted
            fields, filter table/JP/banked-call operands, then retain unresolved address
            values for permanent-root policy. This is relocation/opcode recognition,
            not full instruction/pointer-flow analysis; no external effects."""
        # Phase 1: Group recorded code-address operands by target area.
        out = []
        for index in sorted(set(i for i, _t, _a in self.code_words)):
            fields = dict((at, target) for i, target, at in self.code_words
                          if i == index)
            img = self.images.get(index, {})
            tables = set()
            # Phase 2: Recognize contiguous local dispatch-table words.
            for target in fields.values():
                if target in fields:
                    at = target
                    while at in fields:
                        tables.add(at)
                        at += 2
            # Phase 3: Exclude table/JP/banked operands before retaining escaping values.
            for at, target in sorted(fields.items()):
                if at in tables or target in fields or \
                        img.get(target) == 0xC3:
                    continue
                if img.get(at - 1) == 0x21 and \
                        (index, at + 2) in self.bcall_sites:
                    continue
                out.append((self.areas[index][0], target))
        return out

    def defs(self):
        """Return fresh defined symbol names except .__.ABS., retaining parse order."""
        return [s[0] for s in self.symbols if s[1] and s[0] != ".__.ABS."]

    def undefined(self):
        """Return fresh Ref symbol names in parse order, duplicates retained."""
        return [s[0] for s in self.symbols if not s[1]]

    def size(self, kinds):
        """Return total area byte sizes whose names occur in borrowed kinds collection."""
        return sum(a[1] for a in self.areas if a[0] in kinds)

    def code_size(self):
        """Return bytes outside data/constant/SDK-low area classes; no mutation."""
        return sum(a[1] for a in self.areas
                   if a[0] not in DATA_AREAS and
                   a[0] not in (CONST_AREA, "_KOS_SDK_DATA"))

    def const_size(self):
        """Return _RCONST area byte total; no mutation."""
        return sum(a[1] for a in self.areas if a[0] == CONST_AREA)

    def data_size(self):
        """Return DATA_AREAS byte total, including initialized data/initializer bytes."""
        return sum(a[1] for a in self.areas if a[0] in DATA_AREAS)


def read_archive(path):
    """Read path ar archive and return ordered (member_name,latin1_text) pairs.

    Require archive magic or PlaceError. Skip symbol tables, resolve GNU longname
    references, honor even-byte member padding. Header/body/trailer bounds are not
    fully validated; ValueError/IndexError/OSError can propagate. No file writes."""
    with open(path, "rb") as handle:
        blob = handle.read()
    if not blob.startswith(b"!<arch>\n"):
        raise PlaceError("%s: not an archive" % path)
    pos = 8
    out = []
    longnames = b""
    while pos + 60 <= len(blob):
        header = blob[pos:pos + 60]
        name = header[0:16].decode("latin-1").strip()
        size = int(header[48:58].decode("latin-1").strip())
        body = blob[pos + 60:pos + 60 + size]
        pos += 60 + size + (size & 1)
        if name == "//":
            longnames = body
            continue
        if name in ("/", "/SYM64/"):
            continue
        if re.match(r"^/\d+$", name):
            at = int(name[1:])
            name = longnames[at:longnames.index(b"/", at)].decode("latin-1")
        out.append((name.rstrip("/"), body.decode("latin-1")))
    return out


def unique_members(members):
    """Return fresh archive pairs with duplicate names suffixed #2,#3,... in order.

    Borrow members (name,text); retain text values unchanged. No file effects."""
    seen = {}
    out = []
    for name, text in members:
        seen[name] = seen.get(name, 0) + 1
        out.append((name if seen[name] == 1 else "%s#%d" % (name, seen[name]),
                    text))
    return out


def parse_link_script(path):
    """Read path sdldz80 script; return (object_paths,libraries,ordered area bases).

    Ignore blank/known flags and other leading-dash options. Parse -l and -b;
    other lines are object paths. Paths remain as written, relative to process
    cwd rather than computed script root. OSError/ValueError propagate. No writes."""
    objects, libraries, bases = [], [], OrderedDict()
    root = os.path.dirname(os.path.abspath(path))
    with open(path) as handle:
        for line in handle:
            line = line.strip()
            if not line or line in ("-n", "-m", "-w", "-e"):
                continue
            if line.startswith("-l "):
                libraries.append(line[3:].strip())
            elif line.startswith("-b "):
                name, value = line[3:].split("=")
                bases[name.strip()] = int(value.strip(), 0)
            elif line.startswith("-"):
                continue
            else:
                objects.append(line)
    return objects, libraries, bases


def resolve(objects, libraries, seeds=()):
    """Return (ordered Module list,unresolved symbol set) for linker inputs.

    objects/libraries are borrowed path lists; seeds defaults empty and forces
    symbol demand. Read all explicit objects first and parse archive members.
    Algorithm:
        Gather explicit definitions before unresolved demand, add seeds, then scan
        libraries/members in caller order repeatedly. Take each member identity once
        when it defines demand; merge definitions and remaining references until no
        member is added. Unresolved symbols are returned, not automatically refused.
        Inputs stay unchanged; reads only. Malformed object/archive and I/O errors
        propagate. Origin identity uses archive basename/member, as implemented."""
    # Phase 1: Load explicit objects and establish definition/demand sets.
    modules = []
    for path in objects:
        with open(path, "rb") as handle:
            text = handle.read().decode("latin-1")
        name = re.search(r"^M (\S+)", text, re.M).group(1)
        modules.append(Module(name, path, text))
    defined = set()
    undefined = set()
    for module in modules:
        defined.update(module.defs())
    for module in modules:
        undefined.update(s for s in module.undefined() if s not in defined)
    undefined.update(s for s in seeds if s not in defined)
    # Phase 2: Parse archives in search order before fixed-point member extraction.
    members = [(lib, [Module(re.search(r"^M (\S+)", text, re.M).group(1),
                             "%s(%s)" % (os.path.basename(lib), member),
                             text)
                      for member, text in unique_members(read_archive(lib))])
               for lib in libraries]
    taken = set()
    found = True
    # Phase 3: Take demand-satisfying members until a complete pass adds none.
    while found:
        found = False
        for lib, mods in members:
            for module in mods:
                if module.origin in taken:
                    continue
                if not any(d in undefined for d in module.defs()):
                    continue
                taken.add(module.origin)
                modules.append(module)
                defined.update(module.defs())
                undefined.difference_update(module.defs())
                undefined.update(s for s in module.undefined()
                                 if s not in defined)
                found = True
    return modules, undefined


def graph(modules):
    """Return (symbol_owner,ordered module-edge map) from borrowed modules.

    Later definitions overwrite symbol owners. Edges retain relocation order and
    (symbol,kind) pairs; omit unresolved/self edges. No module mutation or I/O."""
    owner = {}
    for module in modules:
        for name in module.defs():
            owner[name] = module
    edges = OrderedDict((m.origin, OrderedDict()) for m in modules)
    for module in modules:
        for symbol, kind, _area in module.refs:
            target = owner.get(symbol)
            if target is None or target is module:
                continue
            edges[module.origin].setdefault(target.origin, []).append(
                (symbol, kind))
    return owner, edges


def analyze(script):
    """Read link script/objects and print module sizes, unresolved names and edge counts.

    Return (modules,edges). Sort size report descending with stable input ties;
    unresolved names sort lexically. Read/parse errors propagate; no files written."""
    objects, libraries, _bases = parse_link_script(script)
    modules, undefined = resolve(objects, libraries)
    owner, edges = graph(modules)
    code = sum(m.code_size() for m in modules)
    data = sum(m.data_size() for m in modules)
    print("%d modules, code %d, data %d, total %d" %
          (len(modules), code, data, code + data))
    if undefined:
        print("undefined: %s" % " ".join(sorted(undefined)))
    for m in sorted(modules, key=lambda m: -(m.code_size() + m.data_size())):
        kinds = {}
        for target, refs in edges[m.origin].items():
            for _symbol, kind in refs:
                kinds[kind] = kinds.get(kind, 0) + 1
        print("%-34s code %5d data %5d  refs %s" %
              (m.origin, m.code_size(), m.data_size(),
               " ".join("%s:%d" % kv for kv in sorted(kinds.items()))))
    return modules, edges


# --- placement --------------------------------------------------------

# SDK libraries whose data is private: they never hand out a pointer to
# their own state, so that state may follow their code out of the
# resident zone.  Any other data - a program's above all, whose pointers
# go anywhere - is resident (a pointer's flow is not in the relocations).
PRIVATE_DATA_LIBS = ("libgfx.lib(",)

LOW_BASE = 0x0100
STACK_TOP = 0xE000
ZONE_SIZE = 0x4000
VENEER_BYTES = 6       # CALL kos_vcall, the zone byte, the target word
# The resident room the fill leaves unused (--headroom=N): the last bytes
# of the zone are not filled with optional code, so a change of a few
# bytes in the SDK or the program does not push the link over.
HEADROOM = 64
SDK_LOW = 0x005D       # _KOS_SDK_DATA before _CODE


def unit_of(module, area):
    """Return (module.origin,const/data/code) ownership unit for borrowed area name."""
    if area == CONST_AREA:
        return (module.origin, "const")
    return (module.origin, "data" if area in DATA_AREAS else "code")


def unit_edges(modules, exact=False):
    """Return ordered unit-to-target maps with (symbol,kind) relocation lists.

    modules is borrowed; exact defaults false and selects exact_refs when true.
    Algorithm:
        Map defined symbols with valid areas to units, then seed code/data/const
        rows per module. Add nonself resolved edges from selected references.
        Add own code-pointer edges for address words from noncode areas. Later
        symbol owners win; no caller state mutation, file access or cleanup."""
    # Phase 1: Resolve valid symbol definitions into code/data/constant units.
    owner = {}
    for module in modules:
        for name, defined, area, _value in module.symbols:
            if defined and name != ".__.ABS." and 0 <= area < len(module.areas):
                owner[name] = unit_of(module, module.areas[area][0])
    # Phase 2: Collect direct references and own-code pointer edges without mutation.
    edges = OrderedDict()
    for module in modules:
        for kind in ("code", "data", "const"):
            edges[(module.origin, kind)] = OrderedDict()
        for symbol, kind, from_area in (module.exact_refs if exact
                                        else module.refs):
            target = owner.get(symbol)
            source = unit_of(module, from_area)
            if target is None or target == source:
                continue
            edges[source].setdefault(target, []).append((symbol, kind))
        for from_area, to_area in module.words:
            if to_area in DATA_AREAS or to_area == CONST_AREA:
                continue
            source = unit_of(module, from_area)
            target = (module.origin, "code")
            if source != target:
                edges[source].setdefault(target, []).append((to_area,
                                                             "pointer"))
    return edges


def pointed_units(modules, edges, declared):
    """Return ordered code-unit pointer-root reasons from data/constant edges.

    Borrow modules/edges/declared origins. Retain the first reference name per
    source-target reason; add known SDK-declared origins in sorted order with
    (None,None). Code-only address escapes are handled separately. No mutation."""
    pointed = OrderedDict()
    for source, targets in edges.items():
        if source[1] not in ("data", "const"):
            continue
        for target, refs in targets.items():
            if target[1] == "code":
                pointed.setdefault(target, []).append((source, refs[0][0]))
    known = set(m.origin for m in modules)
    for origin in sorted(declared):
        if origin in known:
            pointed.setdefault((origin, "code"), []).append((None, None))
    return pointed


# --- the placed link ----------------------------------------------------

# libkos members placed like library code rather than kept resident with
# the runtime: the keyboard key decoder (kos/key.h) and its waiting read,
# the sound and real-time wrappers (kos/sound.h, kos/rt.h) and the
# formatted output with its number conversions and the segment query
# (seginfo, blob): leaf calls no trampoline,
# stub, event path or handler runs.
PLACEABLE_RUNTIME = ("libkos.lib(key.rel)", "libkos.lib(key_get.rel)",
                     "libkos.lib(sound.rel)", "libkos.lib(rt.rel)",
                     "libkos.lib(printf.rel)", "libkos.lib(ltoa.rel)",
                     "libkos.lib(ultoa.rel)", "libkos.lib(itoa.rel)",
                     "libkos.lib(seg.rel)")


def fits_bank(modules, stack, top=STACK_TOP):
    """Return whether borrowed module byte totals plus SDK-low fit below stack.

    stack is bytes, top defaults E000h; include code/data/constants from 0100h.
    No zone/veneer/code-gap/geometry validation or file effects."""
    total = sum(m.code_size() + m.data_size() + m.const_size()
                for m in modules)
    return LOW_BASE + SDK_LOW + total <= top - stack


def veneer_name(symbol):
    """Return '__vn'+symbol without validating assembler-name collisions."""
    return "__vn" + symbol


def assemble(source, workdir):
    """Run sdasz80 synchronously on source with cwd=workdir; return expected .rel path.

    Discard stdout, retain stderr. CalledProcessError/OSError propagate. Assembler
    may leave generated files on failure; no cleanup or output-existence check."""
    subprocess.run(["sdasz80", "-plosgff", source], cwd=workdir, check=True,
                   stdout=subprocess.DEVNULL)
    return os.path.join(workdir, os.path.splitext(
        os.path.basename(source))[0] + ".rel")


# --- Zephyr-80 Mk2: permanent runs and named segments -----------------------

PAGE = 0x2000
PERMANENT = "permanent"
# The plan an oversized plain program gets: one CODE zone over pages 4-5
# and as many overlays in it as its code needs.
AUTO_ZONES = "exec=4+2/code"
AUTO_SEGMENT = "ovl%d"
BANK_TABLE = "_kos_bank_segments"
BANK_TABLE_BYTES = 8   # SDCC bank ordinal 1..8 -> segment id
# The SDK's __banked adapter, which reads the bank table: a program that
# links it gets the table even with no CODE segment (every ordinal 0).
BCALL = "___sdcc_bcall_ehl"
# crt0's segment start hook (the SDK's mk2/segstart.asm member): a program
# with CODE segments defines it in its veneer module as a jump to the
# view-cache fill, kos_vcall_init, and links without the SDK's RET member.
SEG_START = "kos_seg_start"
SEG_START_BYTES = 3    # JP _kos_vcall_init
# Pin values of the Zephyr-80 layout, refused on Mk2 with their migration.
MK1_ZONES = re.compile(r"^(resident|home|far\d+)$")


class Mk2Plan(object):
    """Mutable placement state for permanent runs and named native segments.

    zones is borrowed; segments is an owned ordered name map retaining input rows.
    stack/stack_top are byte geometry, auto permits generated overlays, runs owns
    nonzone permanent intervals. where,size,why,run own unit assignment/accounting
    maps; bcall starts false, code_gap snapshots module-global CODEBASE reserve.
    Planning helpers add banked and mutate assignments/segments. Inputs must already
    have valid geometry; no locking, serialization or resource handles."""

    def __init__(self, zones, segments, stack, stack_top, auto=False):
        """Initialize plan from borrowed zones/segment rows and stack byte geometry.

        auto defaults false. Build permanent intervals below stack_top-stack, retain
        rows by name, initialize assignments and capture current _code_gap. No validation."""
        self.zones = zones
        self.segments = OrderedDict((s["name"], s) for s in segments)
        self.stack = stack
        self.stack_top = stack_top
        self.auto = auto
        self.runs = permanent_runs(zones, stack_top - stack)
        self.where = OrderedDict()
        self.size = OrderedDict()
        self.why = OrderedDict()
        self.run = {}
        self.bcall = False
        # Bytes between the SDK low area and the program's CODEBASE= (a
        # program that reserves 015Dh-CODEBASE for itself).
        self.code_gap = _code_gap[0]

    def used(self, where, kind=None):
        """Return assigned byte total at where, optionally restricted to unit kind."""
        return sum(self.size[u] for u, w in self.where.items()
                   if w == where and (kind is None or u[1] == kind))

    def segment_kind(self, where):
        """Return None for permanent, otherwise declared segment kind; unknown name raises KeyError."""
        return None if where == PERMANENT else self.segments[where]["kind"]

    def data_only(self, where):
        """Return whether where names a data-only segment; permanent is false."""
        return where != PERMANENT and \
            bool(self.segments[where].get("data_only"))


def permanent_runs(zones, stack_base):
    """Return merged nonzone half-open byte intervals from 0100h to stack_base.

    Borrow zones (None empty), each with first/pages. Consider logical pages 0..6;
    exclude zone pages and empty spans. Return new tuples without validation/mutation."""
    zoned = set()
    for zone in zones or ():
        zoned.update(range(zone["first"], zone["first"] + zone["pages"]))
    runs = []
    for page in range(7):
        start = max(page * PAGE, LOW_BASE)
        end = min((page + 1) * PAGE, stack_base)
        if page in zoned or start >= end:
            continue
        if runs and runs[-1][1] == start:
            runs[-1][1] = end
        else:
            runs.append([start, end])
    return [tuple(r) for r in runs]


def banked_calls(modules):
    """Return set of (module.origin,target_symbol) recognized as banked-call operands.

    Borrow exact refs; a symbol is recognized when paired with 'b'+symbol in the
    same module. This is naming metadata recognition, not instruction-flow proof."""
    out = set()
    for module in modules:
        refs = set(symbol for symbol, _kind, _area in module.exact_refs)
        for symbol in refs:
            if ("b" + symbol) in refs:
                out.add((module.origin, symbol))
    return out


def held_members(declared, pins, plan):
    """Return ordered origin:(CODE_segment,declared_callers) for pinned pointer members.

    Borrow declared map,pins,plan. Nonmapping declared gives no rows; require
    nonempty callers and actual code-holding segment. Later placement validates
    caller co-location; this helper does not move anything."""
    held = OrderedDict()
    for origin, callers in getattr(declared, "items", lambda: ())():
        where = pins.get(origin)
        if callers and where in plan.segments and \
                code_segment(plan.segments[where]):
            held[origin] = (where, callers)
    return held


def mk2_roots(modules, edges, declared, permanent_sources, pins,
              held=()):
    """Return ordered permanent-code root reasons for borrowed module/placement inputs.

    modules/edges supply relocations; declared names SDK pointer members,
    permanent_sources explicit roots, pins maps origin to destination and held
    exempts members with constrained callers. Inputs stay unchanged.
    Algorithm:
        Root nonplaceable runtime and explicit permanent sources/pins. Add data/
        constant pointer roots and nonbanked address-taking from code. Inspect own
        static address loads only for program modules. Held members avoid selected
        escape roots because final crossing checks enforce their caller segment.
        Root reasons keep first insertion; no file writes or rollback."""
    # Phase 1: Retain runtime and explicit permanent source/pin roots.
    roots = OrderedDict()
    for module in modules:
        o = module.origin
        if o in PLACEABLE_RUNTIME:
            continue
        if o.endswith("crt0.rel") or o.startswith("libkos.lib("):
            roots[(o, "code")] = "runtime"
    for module in modules:
        o = module.origin
        if o in permanent_sources:
            roots.setdefault((o, "code"), "PERMANENT= source")
        elif pins.get(o) == PERMANENT:
            roots.setdefault((o, "code"), "pinned permanent")
    # Phase 2: Add data/constant pointer roots and nonbanked address-taking.
    for unit, why in pointed_units(modules, edges, declared).items():
        source, what = why[0]
        roots.setdefault(unit, "the SDK declares it reached through "
                         "function pointers" if source is None else
                         "function pointers in the %s of %s name %s" % (
                             "constants" if source[1] == "const" else
                             "data", source[0], what))
    banked = banked_calls(modules)
    for source, targets in edges.items():
        if source[1] != "code":
            continue
        for target, refs in targets.items():
            if target[1] != "code":
                continue
            for symbol, kind in refs:
                if (source[0], symbol) in banked:
                    continue
                if kind == "addr" and target[0] not in held and \
                        not symbol.startswith(("s__", "l__")):
                    roots.setdefault(target, "%s takes the address of %s"
                                     % (source[0], symbol))
    # Phase 3: Inspect program-local static address values; library declarations own theirs.
    for module in modules:
        if ".lib(" in module.origin:
            continue
        taken = module.static_code_addresses()
        if taken:
            area, offset = taken[0]
            roots.setdefault((module.origin, "code"),
                             "its code loads the address of its own label "
                             "%s+%04Xh as a value" % (area, offset))
    return roots


def mk2_closure(roots, edges):
    """Return code-only permanent reach map unit->root using borrowed roots/edges.

    Walk a LIFO stack; first visited root wins shared paths. Do not follow outgoing
    edges from roots labelled runtime (startup calls run under default mapping).
    Ignore data/constant targets; no input mutation."""
    reach = OrderedDict()
    stack = [(u, u) for u, why in roots.items()]
    while stack:
        unit, root = stack.pop()
        if unit in reach:
            continue
        reach[unit] = root
        if roots.get(unit) == "runtime":
            continue
        for target in edges.get(unit, {}):
            if target[1] == "code" and target not in reach:
                stack.append((target, root))
    return reach


def run_areas(index, last):
    """Return code/constant/data area names for run index; last run uses _DATA BSS.

    index and last are caller-valid indices; no range checking."""
    if index == 0:
        code, const, data = "_CODE", CONST_AREA, "_RDATA"
    else:
        code, const, data = ("_PCODE%d" % index, "_PCONST%d" % index,
                             "_PDATA%d" % index)
    return code, const, "_DATA" if index == last else data


def segment_areas(segment):
    """Return image/BSS area names from borrowed segment kind/id; CODE uses _XSEG."""
    if segment["kind"] == "CODE":
        return "_XSEG%d" % segment["id"], "_XSEG%dB" % segment["id"]
    return "_DSEG%d" % segment["id"], "_DSEG%dB" % segment["id"]


# The CODEBASE= gap of the link being placed (placed_link_mk2 sets it).
_code_gap = [0]


def code_segment(segment):
    """Return true for CODE row without truthy data_only; no mutation."""
    return segment["kind"] == "CODE" and not segment.get("data_only")


def has_code_segments(plan):
    """Return whether borrowed plan contains any code-holding CODE segment."""
    return any(code_segment(s) for s in plan.segments.values())


def links_bcall(modules):
    """Return whether any borrowed module defines the SDK banked adapter symbol."""
    return any(BCALL in m.defs() for m in modules)


def fixed_bytes(plan, nveneers):
    """Return run-0 overhead bytes for plan and distinct veneer count nveneers.

    Include SDK low/code gap, six bytes per veneer, eight-byte ordinal table when
    CODE or bcall exists and three-byte startup hook when code-holding CODE exists."""
    table = BANK_TABLE_BYTES if (has_code_segments(plan) or
                                 plan.bcall) else 0
    hook = SEG_START_BYTES if has_code_segments(plan) else 0
    return (SDK_LOW + plan.code_gap + VENEER_BYTES * nveneers + table +
            hook)


def pack_runs(plan, nveneers, reserve=0):
    """Return fresh permanent unit->run map, or None if units cannot fit.

    Borrow plan; nveneers controls generated overhead, reserve adds run-0 bytes
    (default 0). No plan mutation or files.
    Algorithm:
        Compute free interval bytes and deduct generated/reserved run-0 storage.
        Place runtime-labelled nonempty units in run 0 first. Sort remaining units
        by descending size then unit identity and first-fit across runs. Return
        None immediately if any placement fails; partial local assignments vanish."""
    # Phase 1: Deduct generated and reserved bytes before placing any unit.
    free = [end - start for start, end in plan.runs]
    if not free:
        return None
    free[0] -= fixed_bytes(plan, nveneers) + reserve
    if free[0] < 0:
        return None
    units = [u for u, w in plan.where.items()
             if w == PERMANENT and plan.size[u]]
    # Phase 2: Order runtime first, then largest remaining permanent units.
    first = [u for u in units if plan.why.get(u) == "runtime"]
    rest = sorted((u for u in units if u not in first),
                  key=lambda u: (-plan.size[u], u))
    out = {}
    # Phase 3: First-fit runtime only in run zero, other units across all runs.
    for unit in first + rest:
        for index in range(1 if unit in first else len(free)):
            if plan.size[unit] <= free[index]:
                free[index] -= plan.size[unit]
                out[unit] = index
                break
        else:
            return None
    return out


def mk2_veneers(plan, edges):
    """Return (ordered symbol->target_segment,violation_rows) for borrowed plan/edges.

    Violations are source,symbol,kind,from,to,reason tuples. No plan mutation.
    Algorithm:
        Ignore empty sources, permanent targets and same-segment edges. Exempt bank
        ordinal bytes, allowed banked calls, bound DATA reads and noncall data-only
        access. Request veneers only for code CALL/JP crossings; reject relative
        branches, escaping CODE addresses and other illegal cross-segment pointers.
        Traversal order defines diagnostics; no rewrites or output files here."""
    # Phase 1: Inspect only nonempty sources and actual segment crossings.
    need, bad = OrderedDict(), []
    banked = getattr(plan, "banked", set())
    for source, targets in edges.items():
        if not plan.size.get(source):
            continue
        ws = plan.where[source]
        for target, refs in targets.items():
            wt = plan.where[target]
            if wt == PERMANENT or wt == ws:
                continue
            tkind = plan.segment_kind(wt)
            for symbol, kind in refs:
                if kind == "byte" and symbol.startswith("b_"):
                    continue    # a bank ordinal, an absolute constant
                # Phase 2: Handle data-only access before executable crossing rules.
                if plan.data_only(wt):
                    if kind in ("call", "jump", "relative"):
                        bad.append((source, symbol, kind, ws, wt,
                                    "a %s into data-only segment '%s': it "
                                    "holds no code" % (kind, wt)))
                    continue    # the program ENTERs its view to read it
                # Phase 3: Request CALL/JP veneers; refuse unsafe address/relative edges.
                if (tkind == "CODE" and target[1] == "code" and
                        source[1] == "code" and kind in ("call", "jump")):
                    need.setdefault(symbol, wt)
                elif (tkind == "CODE" and target[1] == "code" and
                      source[1] == "code" and (source[0], symbol) in banked):
                    continue
                elif (tkind == "DATA" and
                      (ws == PERMANENT or plan.segment_kind(ws) == "CODE")
                      and source[1] == "code"):
                    continue    # code reads a bound DATA segment's view
                elif tkind == "CODE" and kind == "relative":
                    bad.append((source, symbol, kind, ws, wt,
                                "a relative branch (JR/DJNZ) cannot go "
                                "through a veneer: use CALL or JP"))
                elif tkind == "CODE" and target[1] == "code":
                    bad.append((source, symbol, kind, ws, wt,
                                "an address of code in a segment: a "
                                "code address that escapes is permanent"))
                else:
                    bad.append((source, symbol, kind, ws, wt,
                                "a %s address into segment '%s' from %s"
                                % ("data" if target[1] != "code" else
                                   "code", wt, ws)))
    return need, bad


def describe_bad(item):
    """Return readable placement crossing text from a six-field violation tuple."""
    source, symbol, kind, ws, wt, why = item
    return ("%s (%s, %s): %s %s from %s into %s: %s"
            % (source[0], source[1], ws, kind, symbol, ws, wt, why))


def mk2_report(plan, edges, runs_of=None):
    """Return multiline plan/run/segment/veneer report without publishing files.

    Borrow plan/edges and optional runs_of. Without assignments, try pack_runs and
    use empty map on failure; report can contain negative room/VIOLATION lines.
    Units sort by descending size then identity; no plan mutation."""
    out = []
    need, bad = mk2_veneers(plan, edges)
    if runs_of is None:
        runs_of = pack_runs(plan, len(need)) or {}
    out.append("stack %d bytes at %04Xh-%04Xh"
               % (plan.stack, plan.stack_top - plan.stack,
                  plan.stack_top - 1))
    for index, (start, end) in enumerate(plan.runs):
        units = [u for u, r in runs_of.items() if r == index]
        used = sum(plan.size[u] for u in units) + (
            fixed_bytes(plan, len(need)) if index == 0 else 0)
        out.append("permanent run %d %04Xh-%04Xh: %d of %d bytes, room %d"
                   % (index, start, end - 1, used, end - start,
                      end - start - used))
        for u in sorted(units, key=lambda u: (-plan.size[u], u)):
            out.append("  %-6d %-5s %-34s %s" % (plan.size[u], u[1], u[0],
                                                 plan.why.get(u, "")))
    for name, segment in plan.segments.items():
        units = [u for u, w in plan.where.items()
                 if w == name and plan.size[u]]
        out.append("segment %d '%s' %s in zone %d at %04Xh: %d of %d bytes"
                   % (segment["id"], name, segment["kind"] + (
                       " data-only" if segment.get("data_only") else ""),
                      segment["zone"],
                      segment["base"], plan.used(name), segment["width"]))
        for u in sorted(units, key=lambda u: (-plan.size[u], u)):
            out.append("  %-6d %-5s %-34s %s" % (plan.size[u], u[1], u[0],
                                                 plan.why.get(u, "")))
    out.append("veneers: %d" % len(need))
    for symbol, where in need.items():
        out.append("  %s -> %d '%s'" % (symbol, plan.segments[where]["id"],
                                         where))
    for item in bad:
        out.append("VIOLATION " + describe_bad(item))
    return "\n".join(out)


def mk2_place(modules, stack, stack_top, zones, segments, permanent_sources,
              pins, declared=(), headroom=HEADROOM, auto=False, private=()):
    """Return (plan,edges) after up to eight veneer-reserve placement attempts.

    modules,zones,segments,permanent_sources,pins,declared/private are borrowed.
    stack/stack_top/headroom are byte geometry; auto permits overlays. Increase
    reserve if optional fill leaves inadequate headroom; final fit ignores headroom
    but must physically fit. Raise PlaceError on refusal. New plans own mutations;
    no filesystem effects; module globals are read via plan constructor."""
    reserve = 0
    for _attempt in range(8):
        plan, edges = mk2_place_once(modules, stack, stack_top, zones,
                                     segments, permanent_sources, pins,
                                     declared, headroom, reserve, auto,
                                     private)
        need, _bad = mk2_veneers(plan, edges)
        filled = [u for u, why in plan.why.items() if why == "room"]
        if pack_runs(plan, len(need), headroom) is not None or not filled:
            break
        reserve += VENEER_BYTES * max(1, len(need) // 4)
    if pack_runs(plan, len(need)) is None:
        raise PlaceError(mk2_overflow(plan, edges, len(need)))
    return plan, edges


def mk2_overflow(plan, edges, nveneers):
    """Return permanent-overflow diagnostic text for borrowed plan/edges/nveneers.

    edges is accepted but unused. Include byte accounting, largest unit and up to
    12 mandatory roots; no validation, plan mutation or file effects."""
    room = sum(end - start for start, end in plan.runs)
    used = plan.used(PERMANENT) + fixed_bytes(plan, nveneers)
    kept = [u for u in plan.size if plan.where.get(u) == PERMANENT and
            plan.size[u] and plan.why.get(u) not in ("room", "data", "const")]
    lines = ["the permanent image does not fit: %d bytes (code %d, "
             "constants %d, data %d, veneers %d (%d), SDK area %d) in %d "
             "bytes of permanent runs %s"
             % (used, plan.used(PERMANENT, "code"),
                plan.used(PERMANENT, "const"), plan.used(PERMANENT, "data"),
                nveneers, VENEER_BYTES * nveneers, SDK_LOW, room,
                ", ".join("%04Xh-%04Xh" % (s, e - 1) for s, e in plan.runs))]
    largest = max((plan.size[u] for u in plan.size
                   if plan.where.get(u) == PERMANENT), default=0)
    lines.append("largest permanent unit %d bytes; the stack is %d bytes "
                 "below %04Xh" % (largest, plan.stack, plan.stack_top))
    if kept:
        lines.append("mandatory permanent code: " + ", ".join(
            "%s (%d, %s)" % (u[0], plan.size[u], plan.why[u])
            for u in kept[:12]) + (" ..." if len(kept) > 12 else ""))
    return "\n".join(lines)


def mk2_place_once(modules, stack, stack_top, zones, segments,
                   permanent_sources, pins, declared, headroom, reserve,
                   auto, private=()):
    """Construct one native placement attempt and return (mutable plan,exact edges).

    Args:
        modules: Borrowed parsed link-order objects.
        stack/stack_top: Stack byte count/exclusive logical top.
        zones/segments: Borrowed admitted declarations.
        permanent_sources/pins: Explicit source roots and origin destinations.
        declared: Pointer-member/caller metadata.
        headroom/reserve: Byte margins for optional permanent filling.
        auto: Whether undeclared overlay capacity may be created.
        private: Optional origins whose data/constants follow pinned CODE.
    Raises:
        PlaceError: Unknown/contradictory pins, illegal DATA source, unavailable
            capacity or private/held-caller visibility refusal.
    Algorithm:
        Size units and exact edges, validate pins and root permanent code closure.
        Assign bound/data-only sources and default data/constants, then pinned/held
        code and explicit private state. Fill optional code by reference count only
        while runs plus estimated veneers/margins fit. Group leftovers into CODE
        segments. Validate every private-state referrer and held caller after full
        assignment; if still over permanent capacity, move eligible single-segment
        private-library data. Local plans may be partially assigned on failure;
        no caller module mutation, file I/O or runtime mapping occurs."""
    # Phase 1: Size exact units, validate pins and establish permanent closure.
    plan = Mk2Plan(zones, segments, stack, stack_top, auto)
    plan.banked = banked_calls(modules)
    plan.bcall = links_bcall(modules)
    edges = unit_edges(modules, exact=True)
    for module in modules:
        for kind, size in (("code", module.code_size()),
                           ("data", module.data_size()),
                           ("const", module.const_size())):
            plan.size[(module.origin, kind)] = size
    known = set(m.origin for m in modules)
    for origin, where in pins.items():
        if origin not in known:
            raise PlaceError("PLACE=%s=%s: the link has no module %s"
                             % (origin, where, origin))
        if where == PERMANENT or where in plan.segments:
            continue
        if MK1_ZONES.match(where):
            raise PlaceError(migration_pin(origin, where))
        raise PlaceError("PLACE=%s=%s names no declared segment (%s)"
                             % (origin, where, ", ".join(
                                 [PERMANENT] + list(plan.segments))))
    held = held_members(declared, pins, plan)
    roots = mk2_roots(modules, edges,
                      [d for d in declared if d not in held],
                      permanent_sources, pins, held)
    reach = mk2_closure(roots, edges)
    for unit, root in reach.items():
        plan.where[unit] = PERMANENT
        plan.why[unit] = roots[unit] if unit == root else \
            "reached from %s (%s)" % (root[0], roots[root])
        where = pins.get(unit[0])
        if where not in (None, PERMANENT) and plan.size[unit]:
            raise PlaceError(
                "%s: pinned to segment '%s', but its code is permanent: %s"
                % (unit[0], where, plan.why[unit]))
    # Phase 2: Assign bound sources, default data/constants and explicit private state.
    # Bound DATA segments: their sources' constants and zeroed objects.
    for origin, where in pins.items():
        if where == PERMANENT or code_segment(plan.segments[where]):
            continue
        if plan.size[(origin, "code")]:
            raise PlaceError("%s: pinned to %s segment '%s', but it holds "
                             "%d bytes of code; a DATASEGS source holds "
                             "const tables and zeroed objects only"
                             % (origin, "data-only" if plan.data_only(where)
                                else "DATA", where,
                                plan.size[(origin, "code")]))
        for kind in ("const", "data", "code"):
            plan.where[(origin, kind)] = where
            plan.why[(origin, kind)] = "pin"
    for unit in plan.size:
        if unit[1] in ("const", "data") and unit not in plan.where:
            plan.where[unit] = PERMANENT
            plan.why[unit] = unit[1]
        elif unit[1] == "code" and not plan.size[unit]:
            plan.where.setdefault(unit, PERMANENT)
    for unit in plan.size:
        if unit[1] == "code" and unit not in plan.where and \
                pins.get(unit[0]) not in (None, PERMANENT):
            plan.where[unit] = pins[unit[0]]
            plan.why[unit] = "pin"
    # A held pointer member's declared callers follow it into its segment.
    for origin, (where, callers) in held.items():
        for caller in callers:
            unit = (caller, "code")
            if plan.size.get(unit) and unit not in plan.where:
                plan.where[unit] = where
                plan.why[unit] = "calls through the pointers of %s" % origin
    # PRIVATE= sources: their data and constants follow their pinned CODE
    # segment (checked against every referrer once all code is placed).
    for origin in private:
        if origin not in known:
            raise PlaceError("PRIVATE=%s: the link has no module %s"
                             % (origin, origin))
        where = pins.get(origin)
        if where in (None, PERMANENT) or \
                not code_segment(plan.segments[where]) or \
                plan.data_only(where):
            raise PlaceError("PRIVATE=%s: the source is not pinned to a "
                             "CODE segment (PLACE=%s=<overlay>)"
                             % (origin, origin))
        for kind in ("const", "data"):
            plan.where[(origin, kind)] = where
            plan.why[(origin, kind)] = "private to %s" % where
    # Phase 3: Fill optional permanent code only while veneers and margins fit.
    # Free code: permanent while it fits with its veneers and the
    # headroom, most-referenced first.
    callers = {}
    for source, targets in edges.items():
        for target, refs in targets.items():
            callers[target] = callers.get(target, 0) + len(refs)
    free = [u for u in plan.size if u[1] == "code" and u not in plan.where]
    for unit in sorted(free, key=lambda u: (-callers.get(u, 0), u[0])):
        plan.where[unit] = PERMANENT
        if pack_runs(plan, fill_veneers(plan, edges),
                     headroom + reserve) is not None:
            plan.why[unit] = "room"
        else:
            del plan.where[unit]
    for name, segment in plan.segments.items():
        if plan.used(name) > segment["width"]:
            units = sorted((u for u, w in plan.where.items()
                            if w == name and plan.size[u]),
                           key=lambda u: -plan.size[u])
            raise PlaceError(
                "segment '%s' holds %d bytes, over its %d-byte zone %s: %s"
                % (name, plan.used(name), segment["width"],
                   zone_name(plan, segment), ", ".join(
                       "%s %s (%d)" % (u[0], u[1], plan.size[u])
                       for u in units)))
    rest = [u for u in free if u not in plan.where]
    if rest and not has_code_segments(plan) and not auto:
        raise PlaceError(
            "%d bytes of code do not fit the permanent runs (%s) and the "
            "program declares no CODE segment: declare a CODE zone and "
            "OVERLAYS= (an explicit layout gains no implicit zone)\n%s"
            % (sum(plan.size[u] for u in rest), ", ".join(
                "%04Xh-%04Xh" % (s, e - 1) for s, e in plan.runs),
               mk2_overflow(plan, edges, 0)))
    # Phase 4: Place remaining reference groups before checking private/held visibility.
    assign_segments(plan, edges, rest)
    for origin in private:
        for source, targets in sorted(edges.items()):
            for target, refs in targets.items():
                if target[0] == origin and target[1] in ("const", "data") \
                        and plan.where[source] != plan.where[target]:
                    raise PlaceError(
                        "PRIVATE=%s: %s %s refers to its %s symbol %s, "
                        "outside segment '%s' (%s)"
                        % (origin, source[0], source[1], target[1],
                           refs[0][0], plan.where[target],
                           plan.where[source]))
    for origin, (where, callers) in held.items():
        for caller in callers:
            unit = (caller, "code")
            if plan.size.get(unit) and plan.where[unit] != where:
                raise PlaceError(
                    "%s: pinned to segment '%s', but %s calls through its "
                    "pointers from %s (%s)"
                    % (origin, where, caller, plan.where[unit],
                       plan.why.get(unit, "")))
    # Data only one segment's code touches, of a library whose data is
    # private, may move into that segment while the permanent image is
    # over.
    # Phase 5: If still over capacity, move eligible single-segment library data.
    need, _bad = mk2_veneers(plan, edges)
    if pack_runs(plan, len(need)) is None:
        users = {}
        for source, targets in edges.items():
            for target in targets:
                if target[1] == "data":
                    users.setdefault(target, set()).add(plan.where[source])
        movable = [u for u in plan.size
                   if u[1] == "data" and plan.where[u] == PERMANENT and
                   u[0].startswith(PRIVATE_DATA_LIBS) and plan.size[u] and
                   len(users.get(u, ())) == 1 and
                   PERMANENT not in users[u] and
                   plan.segment_kind(next(iter(users[u]))) == "CODE"]
        for unit in sorted(movable, key=lambda u: (-plan.size[u], u[0])):
            need, _bad = mk2_veneers(plan, edges)
            if pack_runs(plan, len(need)) is not None:
                break
            where = next(iter(users[unit]))
            if plan.used(where) + plan.size[unit] <= \
                    plan.segments[where]["width"]:
                plan.where[unit] = where
                plan.why[unit] = "data of %s only" % where
    return plan, edges


def fill_veneers(plan, edges):
    """Return distinct call/JP target count from nonempty permanent code to nonpermanent code.

    Borrow plan/edges; targets not yet assigned also count. No plan mutation."""
    symbols = set()
    for source, targets in edges.items():
        if plan.where.get(source) != PERMANENT or not plan.size.get(source):
            continue
        for target, refs in targets.items():
            if target[1] != "code" or plan.where.get(target) == PERMANENT:
                continue
            symbols.update(s for s, kind in refs if kind in ("call", "jump"))
    return len(symbols)


def assign_segments(plan, edges, rest):
    """Mutate plan to group remaining code/rest into CODE segments; return None.

    edges/rest are borrowed; groups include same-library units and qualifying
    private-library data. PlaceError reports a group fitting no declared/generated
    capacity; earlier plan assignments can remain on failure.
    Algorithm:
        Count undirected reference-edge affinity and seed groups, initially joining library
        units. Derive data exclusive to each group. Merge highest-affinity fitting
        groups with deterministic sorted ties, then place largest groups into fitting
        segments by affinity. Auto mode may add overlays up to eight rows. Assign
        group code and owned data only after selecting a segment; no file writes.
    Affinity counts all recorded refs, including non-call edges."""
    # Phase 1: Build reference-edge weights, seed library groups and data-user ownership.
    weight = {}
    for source, targets in edges.items():
        for target, refs in targets.items():
            if source in rest and target in rest:
                key = tuple(sorted((source, target)))
                weight[key] = weight.get(key, 0) + len(refs)
    group = {u: (u,) for u in rest}
    libraries = OrderedDict()
    for u in rest:
        if ".lib(" in u[0]:
            libraries.setdefault(u[0].split("(")[0], []).append(u)
    for units in libraries.values():
        merged = tuple(sorted(units))
        for u in merged:
            group[u] = merged
    data_users = {}
    for source, targets in edges.items():
        for target in targets:
            if (target[1] == "data" and plan.why.get(target) == "data" and
                    target[0].startswith(PRIVATE_DATA_LIBS)):
                data_users.setdefault(target, set()).add(source)

    def own_data(g):
        """Return nonempty private-data units whose captured users are entirely inside g.

        Read captured data_users/plan; g is borrowed group sequence, inputs unchanged."""
        members = set(g)
        return [d for d, users in data_users.items()
                if users and users <= members and plan.size[d]]

    def gsize(g):
        """Return group code bytes plus captured exclusively owned data bytes; no mutation."""
        return (sum(plan.size[u] for u in g) +
                sum(plan.size[d] for d in own_data(g)))
    # Phase 2: Merge fitting high-affinity groups under declared/automatic width.
    code_widths = [s["width"] for s in plan.segments.values()
                   if code_segment(s)]
    if plan.auto:
        code_widths.append(plan.zones[0]["pages"] * PAGE)
    limit = max(code_widths or [0])
    while True:
        between = {}
        for (a, b), w in weight.items():
            ga, gb = group[a], group[b]
            if ga != gb:
                key = tuple(sorted((ga, gb)))
                between[key] = between.get(key, 0) + w
        best = None
        for (ga, gb), w in sorted(between.items()):
            if gsize(tuple(sorted(ga + gb))) <= limit and (
                    best is None or w > best[0]):
                best = (w, ga, gb)
        if best is None:
            break
        merged = tuple(sorted(best[1] + best[2]))
        for u in merged:
            group[u] = merged
    # Phase 3: Place largest groups by affinity, adding overlays only in auto mode.
    groups = sorted(set(group.values()), key=lambda g: (-gsize(g), g))
    for g in groups:
        chosen, score = None, None
        for name, segment in plan.segments.items():
            if not code_segment(segment) or \
                    plan.used(name) + gsize(g) > segment["width"]:
                continue
            affinity = sum(w for (a, b), w in weight.items()
                           if (a in g and plan.where.get(b) == name) or
                           (b in g and plan.where.get(a) == name))
            if score is None or affinity > score:
                chosen, score = name, affinity
        if chosen is None and plan.auto and len(plan.segments) < \
                exepack.MAX_SEGMENTS and gsize(g) <= limit:
            zone = plan.zones[0]
            chosen = AUTO_SEGMENT % (len(plan.segments) + 1)
            plan.segments[chosen] = {
                "id": len(plan.segments) + 1, "name": chosen,
                "kind": "CODE", "zone": zone["id"],
                "base": zone["first"] * PAGE, "width": zone["pages"] * PAGE}
            score = 0
        if chosen is None:
            raise PlaceError(
                "a group of %d bytes (%s) fits no CODE segment: %s"
                % (gsize(g), ", ".join(u[0] for u in g[:4]), ", ".join(
                    "'%s' %d of %d" % (n, plan.used(n), s["width"])
                    for n, s in plan.segments.items()
                    if code_segment(s)) or "none declared"))
        for u in g:
            plan.where[u] = chosen
            plan.why[u] = "group %d, affinity %d" % (gsize(g), score)
        for d in own_data(g):
            plan.where[d] = chosen
            plan.why[d] = "data of its group"


def migration_pin(origin, where):
    """Return diagnostic guidance for unsupported resident/home/far placement text.

    origin/where are display strings only; no rewriting or acceptance change."""
    if where == "resident":
        return ("%s=resident is the Zephyr-80 layout: on Zephyr-80 Mk2 write "
                "PLACE=%s=permanent (or PERMANENT=<source>)" % (origin,
                                                               origin))
    return ("%s=%s is the Zephyr-80 layout (home/far segments at 8000h): on "
            "Zephyr-80 Mk2 declare a CODE zone and a named overlay, e.g. "
            "ZONES=exec=4+2/code OVERLAYS=%s@exec PLACE=%s=%s"
            % (origin, where, where, origin, where))


def rewrite_mk2(module, areas, renames, ordinal=None):
    """Return module text with mapped areas, cross-reference names and optional bank ordinal.

    Borrow module, areas old->new mapping and renames symbol mapping; ordinal None
    leaves bank definitions unchanged. Raise PlaceError for unhandled nonempty areas
    except SDK-low. Malformed object rows can raise ordinary match/parse errors.
    Algorithm:
        Traverse original lines, rename known areas retaining size/flags, reject
        unknown storage, then rename Ref symbols and optional b_ Def values. Preserve
        all other text/order; only return rewritten string. File publication is caller-
        owned, so failure has no external rollback."""
    # Phase 1: Traverse original rows, refusing unhandled nonempty area storage.
    out = []
    for line in module.text.splitlines():
        if line.startswith("A "):
            m = re.match(r"A (\S+) (size (\S+) .*)$", line)
            name, rest, size = m.group(1), m.group(2), int(m.group(3), 16)
            if name in areas:
                name = areas[name]
            elif size and name != "_KOS_SDK_DATA":
                raise PlaceError("%s: area %s (%d bytes) cannot be placed"
                                 % (module.origin, name, size))
            line = "A %s %s" % (name, rest)
        # Phase 2: Rewrite selected external references and bank ordinals only.
        elif line.startswith("S "):
            m = re.match(r"S (\S+) (Ref.*)$", line)
            if m and m.group(1) in renames:
                line = "S %s %s" % (renames[m.group(1)], m.group(2))
            m = re.match(r"S (b_\S+) Def([0-9A-Fa-f]+)$", line)
            if m and ordinal is not None:
                line = "S %s Def%08X" % (m.group(1), ordinal)
        out.append(line)
    # Phase 3: Return text for caller-owned publication; no file has been touched.
    return "\n".join(out) + "\n"


def mk2_declaration(plan, pins, permanent_sources):
    """Return ordered make-option reconstruction from borrowed plan assignments.

    pins/permanent_sources are accepted but unused. Include zones, code/data-only
    segments, nonpermanent code-unit PLACE entries and stack geometry; no private/
    headroom declaration reconstruction. No mutation or file effects."""
    zones = ":".join("%s=%d+%d/%s" % (z["name"], z["first"], z["pages"],
                                      z["use"]) for z in plan.zones)
    overlays = ":".join("%s@%s" % (n, zone_name(plan, s))
                        for n, s in plan.segments.items()
                        if code_segment(s))
    datasegs = ":".join("%s@%s" % (n, zone_name(plan, s))
                        for n, s in plan.segments.items()
                        if not code_segment(s))
    place = ":".join("%s=%s" % (unit_name(u[0]), w) for _s, _i, u, w in sorted(
        (plan.segments[w]["id"], i, u, w)
        for i, (u, w) in enumerate(plan.where.items())
        if u[1] == "code" and w != PERMANENT and
        (plan.size[u] or plan.size[(u[0], "const")] or
         (plan.data_only(w) and plan.size[(u[0], "data")]))))
    return OrderedDict([("ZONES", zones), ("OVERLAYS", overlays),
                        ("DATASEGS", datasegs), ("PLACE", place),
                        ("STACK", plan.stack),
                        ("STACK_TOP", "0x%04X" % plan.stack_top)])


def unit_name(origin):
    """Return origin unchanged for archive members, otherwise basename for PLACE text."""
    return origin if ".lib(" in origin else os.path.basename(origin)


def zone_name(plan, segment):
    """Return zone name matching borrowed segment zone id; absent match raises IndexError."""
    return [z["name"] for z in plan.zones if z["id"] == segment["zone"]][0]


def write_text(path, text):
    """Return exepack.write_if_changed(path,text)'s written flag; propagate I/O errors."""
    return exepack.write_if_changed(path, text)


def assemble_once(source, workdir, text):
    """Write source text under workdir and assemble only if text changed or .rel absent.

    Return expected .rel path. Existing object freshness beyond source text is not
    checked; assembler errors propagate and generated files remain. No cleanup."""
    path = os.path.join(workdir, source)
    rel = os.path.splitext(path)[0] + ".rel"
    if write_text(path, text) or not os.path.exists(rel):
        assemble(source, workdir)
    return rel


def placed_link_mk2(script, outdir, stack, permanent_sources, pins,
                    pointers=(), headroom=HEADROOM, zones=(), overlays="",
                    datasegs="", stack_top=exepack.STACK_TOP, private=()):
    """Plan/rewrite native link and return placement dict, or None for direct-fit link.

    script/outdir identify input/output; stack/headroom/stack_top are bytes.
    permanent_sources,pins,pointers/private carry root/placement metadata; zones,
    overlays/datasegs define geometry. Defaults use no declarations and E000h stack.
    Read script bases, set global _code_gap during delegated placement and reset it
    in finally even on failure (not thread-reentrant). Publish placed.lk/metadata/
    objects through _placed_link_mk2, with partial-output semantics there. See
    docs/sdk.md#71-zones and docs/exe-format.md; no actual final linker invocation."""
    objects, libraries, bases_in = parse_link_script(script)
    _code_gap[0] = max(0, bases_in.get("_CODE", LOW_BASE + SDK_LOW) -
                       (LOW_BASE + SDK_LOW))
    try:
        return _placed_link_mk2(script, outdir, stack, permanent_sources,
                                pins, pointers, headroom, zones, overlays,
                                datasegs, stack_top, objects, libraries,
                                private)
    finally:
        _code_gap[0] = 0


def _placed_link_mk2(script, outdir, stack, permanent_sources, pins,
                     pointers, headroom, zones, overlays, datasegs,
                     stack_top, objects, libraries, private):
    """Resolve, place and publish a native link using already parsed object/library lists.

    script/outdir/stack/permanent_sources/pins/pointers/headroom/zones/overlays/
    datasegs/stack_top/private follow placed_link_mk2; objects/libraries are borrowed
    ordered paths. Return placement dict or None on plain direct-fit path.
    Raises PlaceError/ExeError for unresolved/unsupported/illegal geometry, closure
    or crossings; read/write/assembler/type errors propagate.
    Algorithm:
        Resolve symbols and reject unsupported areas before selecting direct fit or
        explicit/automatic geometry. Direct fit copies script and publishes JSON null,
        optionally assembling bank table; it does not refresh placement.txt. Otherwise
        seed vcall, place and retry without it if unused. Validate crossings, lay out
        permanent code/constants/data runs and per-segment image/BSS. Reorder data-only
        modules by pins, rewrite objects and assemble permanent veneers/ordinal table/
        startup hook plus area-order object. Publish placed.lk, placement.txt and
        placement.json in that order after object generation; no final link is run.
        Six-byte veneers CALL kos_vcall then store segment byte and target word.
        The callee consumes metadata and owns activation/return; generated:native_veneers
        is this supplemental emitted entry family, not a missing Python function.
    Side effects:
        Create outdir/placed, overwrite text/objects and invoke sdasz80. Failures can
        leave partial/stale artifacts at any publication phase; no cleanup/rollback.
        No mutation of caller modules/declarations is intended; local plan owns changes.
    When startup hook skips a SEG_START-defining module, final units metadata
    still zips paths with unfiltered modules; later rows can name the wrong
    module assignment. This conditional metadata limitation is not repaired here."""
    # Phase 1: Resolve demand and reject unsupported storage before planning.
    modules, undefined = resolve(objects, libraries)
    undefined = [u for u in undefined if not u.startswith(("s__", "l__"))
                 and u != BANK_TABLE]
    if undefined:
        raise PlaceError("unresolved references (no object or library "
                         "member defines them): %s"
                         % " ".join(sorted(undefined)[:8]))
    os.makedirs(outdir, exist_ok=True)
    lk = os.path.join(outdir, "placed.lk")
    for module in modules:
        for area in module.areas:
            if re.match(r"^_(FAR|DATA)\d", area[0]) and area[1]:
                raise PlaceError(
                    "%s: area %s is the Zephyr-80 far layout (FARn=/DATAn="
                    "); on Zephyr-80 Mk2 declare OVERLAYS=/DATASEGS= and "
                    "PLACE= the source" % (module.origin, area[0]))
    exepack.check_stack(zones, stack_top, stack)
    segments = exepack.parse_segments(overlays, datasegs, zones)
    declared_any = bool(zones or segments or pins or permanent_sources)
    stack_base = stack_top - stack
    # Phase 2: Preserve a fitting plain link, adding only a required bank table.
    if not declared_any and fits_bank(modules, stack, stack_top):
        with open(script) as src:
            text = src.read()
        if links_bcall(modules):
            # Every __banked definition is permanent (ordinal 0): the
            # adapter's table, all zero, before the libraries.
            workdir = os.path.join(outdir, "placed")
            os.makedirs(workdir, exist_ok=True)
            table = assemble_once("banktable.asm", workdir, "\n".join([
                "\t.module kos_bank_table", "\t.area _CODE",
                "%s::" % BANK_TABLE,
                "\t.db\t" + ", ".join(["0"] * BANK_TABLE_BYTES)]) + "\n")
            lines = text.splitlines()
            at = next((i for i, line in enumerate(lines)
                       if line.startswith("-l ") or line == "-e"),
                      len(lines))
            text = "\n".join(lines[:at] + [table] + lines[at:]) + "\n"
        write_text(lk, text)
        write_text(os.path.join(outdir, "placement.json"), "null\n")
        return None
    # Phase 3: Select explicit/automatic geometry and seed vcall only as needed.
    auto = not zones and not segments and not any(
        w != PERMANENT for w in pins.values())
    if auto and permanent_runs((), stack_base) and fits_permanent(
            modules, stack, stack_top, permanent_sources, pins, pointers,
            headroom):
        geometry = ((), [])
    elif auto:
        geometry = (exepack.parse_zones(AUTO_ZONES), [])
    else:
        geometry = (zones, segments)
    with_vcall, _undefined = resolve(objects, libraries, ("kos_vcall",))
    plan, edges = mk2_place(with_vcall, stack, stack_top, geometry[0],
                            geometry[1], permanent_sources, pins, pointers,
                            headroom, auto and bool(geometry[0]), private)
    need, bad = mk2_veneers(plan, edges)
    modules = with_vcall
    if not need and not has_code_segments(plan):
        alone, _undefined = resolve(objects, libraries)
        plan2, edges2 = mk2_place(alone, stack, stack_top, geometry[0],
                                  geometry[1], permanent_sources, pins,
                                  pointers, headroom,
                                  auto and bool(geometry[0]), private)
        need2, bad2 = mk2_veneers(plan2, edges2)
        if not need2:
            modules, plan, edges, need, bad = alone, plan2, edges2, need2, bad2
    if bad:
        raise PlaceError("\n".join(describe_bad(b) for b in bad))
    # Phase 4: Assign permanent and segment image/BSS bases from admitted plan.
    runs_of = pack_runs(plan, len(need))
    last = max([r for r in runs_of.values()] or [0])
    # Run bases: each run's code, then its constants, then its data.
    bases = OrderedDict()
    run_info = []
    fixed = fixed_bytes(plan, len(need))
    for index, (start, end) in enumerate(plan.runs):
        code_a, const_a, data_a = run_areas(index, last)
        units = [u for u, r in runs_of.items() if r == index]
        code = sum(plan.size[u] for u in units if u[1] == "code")
        const = sum(plan.size[u] for u in units if u[1] == "const")
        data = sum(plan.size[u] for u in units if u[1] == "data")
        low = SDK_LOW + plan.code_gap if index == 0 else 0
        at = start + low
        bases[code_a] = at
        code_total = code + (fixed - low if index == 0 else 0)
        bases[const_a] = at + code_total
        bases[data_a] = at + code_total + const
        run_info.append(OrderedDict([
            ("index", index), ("start", start), ("end", end),
            ("code_area", code_a), ("const_area", const_a),
            ("data_area", data_a), ("code", code_total), ("const", const),
            ("data", data), ("room", end - start - low -
                                     code_total - const - data)]))
        if index == last:
            break
    seg_info = []
    for name, segment in plan.segments.items():
        area, bss = segment_areas(segment)
        image_kinds = ("code", "const", "data") if \
            segment.get("data_only") else ("code", "const")
        code = sum(plan.size[u] for u, w in plan.where.items()
                   if w == name and u[1] in image_kinds)
        data = sum(plan.size[u] for u, w in plan.where.items()
                   if w == name and u[1] not in image_kinds)
        bases[area] = segment["base"]
        bases[bss] = segment["base"] + code
        seg_info.append(OrderedDict([
            ("id", segment["id"]), ("name", name),
            ("kind", segment["kind"]), ("zone", segment["zone"]),
            ("zone_name", zone_name(plan, segment)),
            ("base", segment["base"]), ("width", segment["width"]),
            ("area", area), ("bss_area", bss), ("image", code),
            ("bss", data), ("room", segment["width"] - code - data),
            ("ordinal", segment["id"] if code_segment(segment)
             else None),
            ("data_only", bool(segment.get("data_only"))),
            ("modules", [u[0] for u, w in plan.where.items()
                         if w == name and u[1] == "code" and
                         (plan.size[u] or plan.size[(u[0], "const")] or
                          plan.size[(u[0], "data")])])]))
    # Phase 5: Preserve data-only pin order while writing relocated module streams.
    # A data-only segment's sources link in PLACE= order.
    pinned = [o for o, w in pins.items() if plan.data_only(w)]
    slots = [i for i, m in enumerate(modules) if m.origin in pinned]
    ordered = sorted((modules[i] for i in slots),
                     key=lambda m: pinned.index(m.origin))
    modules = list(modules)
    for i, module in zip(slots, ordered):
        modules[i] = module
    workdir = os.path.join(outdir, "placed")
    os.makedirs(workdir, exist_ok=True)
    paths = []
    hook = has_code_segments(plan)
    for index, module in enumerate(modules):
        o = module.origin
        if hook and SEG_START in module.defs():
            continue
        wc = plan.where[(o, "code")]
        areas = {}
        for kind, old in (("code", "_CODE"), ("const", CONST_AREA),
                          ("data", "_DATA")):
            where = plan.where[(o, kind)]
            if where == PERMANENT:
                names = run_areas(runs_of.get((o, kind), 0), last)
                areas[old] = names[("code", "const", "data").index(kind)]
            else:
                a, b = segment_areas(plan.segments[where])
                areas[old] = b if kind == "data" and \
                    not plan.data_only(where) else a
        renames = {}
        for symbol, _kind, _area in module.refs:
            if symbol in need and need[symbol] != wc:
                renames[symbol] = veneer_name(symbol)
        ordinal = (plan.segments[wc]["id"] if wc != PERMANENT and
                   code_segment(plan.segments[wc]) else None)
        path = os.path.join(workdir, "%03d_%s.rel" % (index, module.name))
        write_text(path, rewrite_mk2(module, areas, renames, ordinal))
        paths.append(path)
    # Phase 6: Emit permanent veneer metadata, ordinal table and startup hook.
    lines = ["\t.module kos_veneers"]
    if need:
        lines.append("\t.globl kos_vcall")
    for symbol in need:
        lines.append("\t.globl %s" % symbol)
    lines.append("\t.area _CODE")
    veneer_list = []
    for symbol, where in need.items():
        sid = plan.segments[where]["id"]
        lines += ["%s::" % veneer_name(symbol), "\tcall\tkos_vcall",
                  "\t.db\t%d" % sid, "\t.dw\t%s" % symbol]
        veneer_list.append(OrderedDict([("veneer", veneer_name(symbol)),
                                        ("target", symbol),
                                        ("segment", sid),
                                        ("segment_name", where)]))
    table = [0] * BANK_TABLE_BYTES
    for segment in plan.segments.values():
        if code_segment(segment):
            table[segment["id"] - 1] = segment["id"]
    if hook or plan.bcall:
        lines += ["%s::" % BANK_TABLE,
                  "\t.db\t" + ", ".join(str(t) for t in table)]
    if hook:
        lines += ["\t.globl _kos_vcall_init", "%s::" % SEG_START,
                  "\tjp\t_kos_vcall_init"]
    veneer_rel = assemble_once("veneers.asm", workdir,
                               "\n".join(lines) + "\n")
    # Phase 7: Assemble area-order object and publish link/report/JSON in order.
    order = ["\t.module kos_place_order", "\t.area _KOS_SDK_DATA"]
    for info in run_info:
        order += ["\t.area %s" % info[k]
                  for k in ("code_area", "const_area", "data_area")]
    for info in seg_info:
        order += ["\t.area %s" % info["area"], "\t.area %s" % info["bss_area"]]
    order_rel = assemble_once("order.asm", workdir, "\n".join(order) + "\n")
    ihx = None
    with open(script) as handle:
        for line in handle:
            if line.startswith("-i "):
                ihx = line.strip()
    out = ["-n", "-m", "-w", ihx, "-b _KOS_SDK_DATA = 0x%04X" % LOW_BASE]
    out += ["-b %s = 0x%04X" % (a, b) for a, b in bases.items()]
    link_objects = [order_rel] + paths + [veneer_rel]
    out += link_objects + ["-e"]
    write_text(lk, "\n".join(out) + "\n")
    write_text(os.path.join(outdir, "placement.txt"),
               "declaration: %s\n" % " ".join(
                   "%s=%s" % kv for kv in mk2_declaration(
                       plan, pins, permanent_sources).items() if kv[1]) +
               mk2_report(plan, edges, runs_of) + "\n")
    placement = OrderedDict([
        ("board", "mk2"), ("auto", plan.auto),
        ("declaration", mk2_declaration(plan, pins, permanent_sources)),
        ("stack", plan.stack), ("stack_top", plan.stack_top),
        ("zones", plan.zones), ("runs", run_info), ("segments", seg_info),
        ("veneers", veneer_list),
        ("bank_table", OrderedDict([("symbol", BANK_TABLE),
                                    ("ordinal_to_segment", table)])),
        ("fixed", OrderedDict([("sdk_low", SDK_LOW),
                               ("veneer_bytes", VENEER_BYTES),
                               ("veneers", len(need)),
                               ("code_gap", plan.code_gap),
                               ("bank_table_bytes",
                                BANK_TABLE_BYTES if (hook or plan.bcall)
                                else 0),
                               ("seg_start_bytes",
                                SEG_START_BYTES if hook else 0),
                               ("run0", fixed)])),
        ("objects", [os.path.abspath(p) for p in link_objects]),
        ("units", OrderedDict((p, plan.where[(m.origin, "code")])
                              for p, m in zip(paths, modules)))])
    write_text(os.path.join(outdir, "placement.json"),
               json.dumps(placement, indent=1) + "\n")
    return placement


def fits_permanent(modules, stack, stack_top, permanent_sources, pins,
                   pointers, headroom):
    """Return whether all module units fit no-zone permanent runs with zero veneers.

    stack/stack_top define geometry. permanent_sources,pins,pointers/headroom are
    accepted but unused; no headroom margin is enforced. Construct local plan only."""
    plan = Mk2Plan((), [], stack, stack_top)
    for module in modules:
        for kind, size in (("code", module.code_size()),
                           ("data", module.data_size()),
                           ("const", module.const_size())):
            plan.size[(module.origin, kind)] = size
            plan.where[(module.origin, kind)] = PERMANENT
    return pack_runs(plan, 0) is not None


def mk2_area_segment(area):
    """Return (CODE/DATA,id) for _XSEGn/_DSEGn optional B areas, otherwise None.

    Recognizes one decimal digit only; no segment-id range validation."""
    m = re.match(r"^_(X|D)SEG(\d)B?$", area)
    if not m:
        return None
    return ("CODE" if m.group(1) == "X" else "DATA", int(m.group(2)))


def verify(paths, board="mk2", data_only=()):
    """Read placed object paths and return crossing violation strings in traversal order.

    board must be mk2 or PlaceError; data_only defaults empty IDs. Reads/parses
    objects; I/O/object errors propagate. Unknown symbol owners are ignored.
    Algorithm:
        Build exact references and symbol area owners, then inspect every module
        except kos_veneers. Allow permanent/same-segment and banked targets, CODE/
        permanent reads of bound DATA, and noncall access to data-only CODE. Report
        remaining crossings without rewriting inputs. This does not prove full
        pointer flow or actual emitted veneer runtime behavior."""
    # Phase 1: Parse placed modules and resolve exact symbol-area ownership.
    if board != "mk2":
        raise PlaceError("board must be mk2")
    modules = []
    for path in paths:
        with open(path, "rb") as handle:
            text = handle.read().decode("latin-1")
        modules.append(Module(re.search(r"^M (\S+)", text, re.M).group(1),
                              path, text))
    where = mk2_area_segment
    banked = banked_calls(modules)
    owner = {}
    for module in modules:
        for name, defined, area, _value in module.symbols:
            if defined and name != ".__.ABS." and 0 <= area < len(module.areas):
                owner[name] = where(module.areas[area][0])
    # Phase 2: Check every nonveneer reference against sanctioned crossing forms.
    problems = []
    for module in modules:
        if module.name == "kos_veneers":
            continue
        for symbol, kind, from_area in module.exact_refs:
            if symbol not in owner:
                continue
            source, target = where(from_area), owner[symbol]
            if target is None or target == source or \
                    (module.origin, symbol) in banked:
                continue
            if target[0] == "DATA" and (source is None or
                                        source[0] == "CODE") and \
                    from_area not in DATA_AREAS:
                continue
            if target[0] == "CODE" and target[1] in data_only and \
                    kind not in ("call", "jump", "relative"):
                continue
            problems.append("%s: %s %s from %s into %s segment %d"
                            % (module.name, kind, symbol,
                               "permanent" if source is None else
                               "%s segment %d" % source,
                               target[0], target[1]))
            continue
    # Phase 3: Return ordered violations without changing placed object files.
    return problems


def option_args(args):
    """Return (recognized --name=value dict,remaining list) from borrowed args.

    Last value wins except repeated private values join with colon; no validation."""
    keys = ("--zones=", "--overlays=", "--datasegs=", "--stack-top=",
            "--private=", "--board=")
    opts = {}
    rest = []
    for arg in args:
        for key in keys:
            if arg.startswith(key):
                if key == "--private=" and key[2:-1] in opts:
                    opts["private"] += ":" + arg[len(key):]
                else:
                    opts[key[2:-1]] = arg[len(key):]
                break
        else:
            rest.append(arg)
    return opts, rest


def declared_member(item):
    """Return (origin,caller_tuple) from MODULE[@CALLER+...] declaration text.

    Archive syntax expands member/callers into same library identities; no existence
    or syntax validation beyond optional archive wrapper. Empty caller items ignored."""
    m = re.match(r"^(.*\.lib)\((.*)\)$", item)
    lib, body = (m.group(1), m.group(2)) if m else (None, item)
    member, _at, callers = body.partition("@")
    names = [c for c in callers.split("+") if c]
    if lib is None:
        return member, tuple(names)
    return ("%s(%s)" % (lib, member),
            tuple("%s(%s)" % (lib, c) for c in names))


def split_args(args):
    """Return (permanent_source_set,pins_dict,declared_map,headroom_bytes) from args.

    Parse --declared/--headroom, last duplicate wins; base-0 headroom may raise
    ValueError. Remaining '=' separates module/destination, bare items are sources.
    No path validation or input mutation."""
    declared = OrderedDict(declared_member(a[len("--declared="):])
                           for a in args if a.startswith("--declared="))
    heads = [a for a in args if a.startswith("--headroom=")]
    headroom = int(heads[-1][len("--headroom="):], 0) if heads else HEADROOM
    rest = [a for a in args if not a.startswith(("--declared=",
                                                 "--headroom="))]
    return (set(a for a in rest if "=" not in a),
            dict(a.split("=", 1) for a in rest if "=" in a), declared,
            headroom)


def main(argv):
    """Run analyze/link for argv including program name; return 0/1/2.

    Link catches PlaceError/ExeError and prints stderr with status 1; usage prints
    preserved module docstring and returns 2. Analyze errors and ordinary I/O/int/
    subprocess errors propagate. Link can publish partial files; no cleanup."""
    if len(argv) == 3 and argv[1] == "analyze":
        analyze(argv[2])
        return 0
    if len(argv) >= 5 and argv[1] == "link":
        try:
            opts, rest = option_args(argv[5:])
            sources, pins, pointers, headroom = split_args(rest)
            if opts.get("board", "mk2") != "mk2":
                raise PlaceError("board must be mk2")
            zones = exepack.parse_zones(opts.get("zones", ""))
            placed_link_mk2(argv[2], argv[3], int(argv[4], 0), sources,
                            pins, pointers, headroom, zones,
                            opts.get("overlays", ""),
                            opts.get("datasegs", ""),
                            int(opts.get("stack-top", "0xE000"), 0),
                            [p for p in opts.get("private", "").split(":")
                             if p])
        except (PlaceError, exepack.ExeError) as exc:
            sys.stderr.write("exeplace: %s\n" % exc)
            return 1
        return 0
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
