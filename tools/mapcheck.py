#!/usr/bin/env python3
"""KonaOS native Mk2 map/layout checker.

Usage:
    mapcheck.py mk2 --cold-stems <residency.json>
    mapcheck.py mk2 --link <residency.json> <memory.inc> <objdir>
                <outdir> <veneers.asm>
    mapcheck.py mk2 <image.map> <residency.json> <memory.inc>
                [--objdir DIR] [--drivers drivers.plan.json]

The fixed region occupies system DAT entries 1-2 below the driver and ISR
stacks. Each declared cold set occupies entries 3-4; set n links at
n*10000h+6000h. The copy windows contain no linked bytes. Common code,
data, mapping continuations and six nucleus stacks obey their reservations
and packed ceiling. Objects belong to exactly one region, driver-reachable
code remains fixed, and external cold-data references fail validation.
The linker writes cold-set objects and fixed call veneers from the same
residency declaration used by the final map check.
"""

import json
import os
import re
import sys
from pathlib import Path

def parse_inc(path):
    """Return numeric NAME = value declarations from path as a new dict.

    Read text, strip semicolon comments, accept decimal/0x whole-line assignments.
    Later values win. OSError/ValueError (e.g. base-0 leading zero) propagate;
    no expression evaluation or required-name validation. No writes."""
    values = {}
    for line in Path(path).read_text().splitlines():
        line = line.split(";")[0].strip()
        match = re.match(r"([A-Za-z_]\w*)\s+=\s+(0[xX][0-9a-fA-F]+|\d+)$", line)
        if match:
            values[match.group(1)] = int(match.group(2), 0)
    return values


def parse_memory_inc(path):
    """Return parse_inc(path)'s numeric declarations without further validation."""
    return parse_inc(path)


# Nucleus residency classification (config/residency-mk2.json).  One entry per
# kernel object; mapcheck fails the build when a fixed-required object is
# compiled into the cold areas, and the derive step uses the tiers to
# split the fixed-core ledger into `required` and `overflow`.

# Fixed-core areas: the bytes of a fixed-required object that must link
# inside 2000h-5FFFh.
FIXED_AREAS = ("_CODE", "_HOME", "_INITIALIZER", "_GSINIT", "_GSFINAL",
               "_DATA", "_INITIALIZED")

# Cold-half areas: a fixed-required object must contribute no bytes here.
COLD_AREAS = ("_WINDOW", "_WINDOW_DATA")

REL_AREA_LINE = re.compile(r"^A (\S+) size ([0-9A-F]+) flags (\d+) addr ")


def rel_area_sizes(objdir):
    """Return {object_stem:{area:byte_count}} from sorted objdir .rel files.

    Read matching uppercase-hex area rows with replacement decoding. Repeated
    area names keep last value; OSError propagates and no output files are written."""
    sizes = {}
    for name in sorted(os.listdir(objdir)):
        if not name.endswith(".rel"):
            continue
        areas = {}
        with open(os.path.join(objdir, name), errors="replace") as handle:
            for line in handle:
                match = REL_AREA_LINE.match(line)
                if match:
                    areas[match.group(1)] = int(match.group(2), 16)
        sizes[name[:-4]] = areas
    return sizes


# Fixed/common/cold byte ownership is checked against residency-mk2.json.
# Driver entry/IRQ code executes in allocated native domain pages; nucleus
# callbacks and mapping continuations must remain visible across those mappings.
# See docs/memory.md for system entries, common reservations and stack ownership.

# Production images must not link any acceptance artifact: static driver
# symbols, target-test runners/results and their generic seam hooks, CTC0
# acceptance helpers, an IRQ vector lookup, fixture catalogs, embedded boot
# catalogs (the boot reads the store), or test SIO module entries.
# Enabled with --production (the Makefile passes it for non-acceptance
# images).
PRODUCTION_FORBIDDEN = (
    "_driver_init_static",
    "_boot_drivers",
    "_driver_static_",
    "_m3_",
    "_m4_selftest",
    "_m4_fixture",
    "_mod_fixture",
    "_z4_fixture",
    "_z4_module_boot",
    "_mod_catalog",
    "_target_test",
    "_kos_run_",
    "_kos_target_test_",
    "_kos_ctc0_",
    "_platform_ctc0_",
    "_platform_irq_vector",
    "_m7_",
    "_m8",
    "_ace_",
    "_sio_module_irq",
    "_sio_irq_module",
    "_sio_fail_module",
)

# These native domain drivers are separate MOD payloads. A matching nonzero
# symbol in the nucleus map indicates an unintended statically linked copy.
STATIC_SIO_PREFIXES = ("_sio_", "_sio0b_", "_sio_driver")
STATIC_IOC_PREFIXES = ("_ioc_",)
STATIC_HID_PREFIXES = ("_hid_",)
STATIC_V9958_PREFIXES = ("_v9958_",)

# Diagnostic bodies stay in native fixed/cold nucleus code, not common.
DIAG_BANK7_ROUTINES = (
    "_kos_diag_mem_read",
    "_kos_diag_mem_write",
    "_kos_diag_io_in",
    "_kos_diag_io_out",
    "_kos_diag_bank_info",
    "_kos_diag_system_info",
    "_kos_diag_hw_in",
    "_kos_diag_hw_out",
    "_kos_syscall_success",
    "_kos_syscall_error",
    "_kos_syscall_block_ok",
)


class MapError(Exception):
    """The linked map violates the KonaOS memory contract."""


def parse_map(text):
    """Return fresh (area_name:(address,size),symbol_name:address) maps from text.

    Borrowed sdldz80 wide-map text is unchanged. Ignore .ABS. area summaries and
    unmatched lines; repeated names keep last values. Address units include high
    16-bit cold-set link identity. No completeness checks or file access."""
    areas = {}
    symbols = {}
    for line in text.splitlines():
        area = re.match(r"\s*([A-Za-z_.][\w.]*)\s+([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8}) =", line)
        if area:
            name, addr, size = area.group(1), int(area.group(2), 16), int(area.group(3), 16)
            if name != ".ABS.":
                areas[name] = (addr, size)
            continue
        sym = re.match(r"\s*([0-9A-Fa-f]{8})\s+(\S+)", line)
        if sym:
            symbols[sym.group(2)] = int(sym.group(1), 16)
    return areas, symbols


def check_symbol_exclusions(symbols, production=False):
    """Return None or raise MapError for forbidden nonzero linked symbols.

    symbols is borrowed name/address map; production defaults false. When true,
    check acceptance prefixes first. Always reject static SIO/IOC/HID/V9958 prefixes.
    Zero addresses are skipped. Traversal retains input order; no state mutation.
    Algorithm:
        Apply optional production-only exclusion pass, then unconditional static-
        driver pass. Stop at the first matching prefix without rewriting the map;
        failure has no resource or filesystem cleanup."""
    # Phase 1: Reject production-only acceptance artifacts, ignoring zero symbols.
    if production:
        for name, addr in symbols.items():
            if addr == 0:
                continue
            for prefix in PRODUCTION_FORBIDDEN:
                if name.startswith(prefix):
                    raise MapError(
                        "acceptance symbol %s at %04Xh must not be linked "
                        "into a production image" % (name, addr)
                    )

    # Phase 2: Independently reject embedded device drivers in every image.
    # Native domain drivers must not be statically linked into the nucleus.
    for name, addr in symbols.items():
        if addr == 0:
            continue
        for prefixes, what in (
                (STATIC_SIO_PREFIXES, "SIO"),
                (STATIC_IOC_PREFIXES, "IOC"),
                (STATIC_HID_PREFIXES, "HID"),
                (STATIC_V9958_PREFIXES, "V9958")):
            if name.startswith(prefixes):
                raise MapError(
                    "static %s symbol %s at %04Xh must not be linked; the "
                    "driver is a bank-6 driver image"
                    % (what, name, addr))


# --- Zephyr-80 Mk2 (architecture 2.7.6, config/residency-mk2.json) ---------
#
# The native residency file lists every nucleus object in the fixed region (system
# entries 1-2) or in one cold set (a page pair mapped at entries 3-4 for
# the code that runs in it), and records the system DAT layout; `mk2
# --link` builds the link from the objects (the cold-set areas and the
# veneers) and `mk2` checks the linked map and the objects against it.

MK2_FORMAT = "kos-residency-mk2/2"
MK2_FIXED_AREAS = FIXED_AREAS
MK2_COLD_AREAS = COLD_AREAS
MK2_COMMON_AREAS = ("_COMMON", "_COMMON_DATA")
# Cold set n's code and data areas in the link: set 0 keeps the compiled
# names, set n >= 1 is renamed and based at n * 10000h + 6000h (the linker
# truncates every reference to 16 bits, so the code runs at 6000h).
MK2_SET_STRIDE = 0x10000
# A veneer's name: the referenced symbol with this prefix.
MK2_VENEER_PREFIX = "__cold"

# The asm-sized tables of kernel/memory/mk2/{banking,view_ops}.asm against
# the C constants that size their users: (first symbol, end symbol,
# header, constant, bytes per row).
MK2_TABLES = (
    ("_kos_dat_images", "_kos_dat_images_end", "kernel/include/process.h",
     "PROCESS_TABLE_SIZE", 8),
    ("kos_dat_gate_shadow", "kos_dat_gate_shadow_end", "abi/kos/process.h",
     "KOS_EXEC_MAX_DEPTH", 12),
    ("_kos_views", "_kos_views_end", "kernel/memory/mk2/view.h",
     "KOS_VIEW_MAX", 13),
    ("_kos_zone_state", "_kos_zone_state_end", "kernel/include/process.h",
     "PROCESS_TABLE_SIZE", 8),
    ("_kos_acts", "_kos_acts_end", "kernel/memory/mk2/view.h",
     "KOS_ACT_MAX", 4),
)


def mk2_set_areas(index):
    """Return (code,data) area names for cold-set index; set 0 keeps compiled names.

    Other indices interpolate _COLDn/_COLDn_DATA without validation."""
    if index == 0:
        return MK2_COLD_AREAS
    return ("_COLD%d" % index, "_COLD%d_DATA" % index)


class Mk2Residency:
    """Mutable parsed region/object/stack-remap policy retained for layout checking.

    regions, fixed, sets and driver_api are borrowed containers. never is an owned
    set of never-remapped system entries; remaps is a shallow copied list with
    shared row objects. Constructor performs no validation. These attributes live
    for object lifetime; region_of prioritizes fixed then first cold membership."""

    def __init__(self, regions, fixed, sets, driver_api, never=(),
                 remaps=()):
        """Retain policy containers; copy never to a set and remaps to a shallow list.

        regions uses half-open address bounds; fixed/sets/driver_api carry object stems.
        never/remaps default empty. No schema validation, file access or ownership transfer."""
        self.regions = regions
        self.fixed = fixed
        self.sets = sets
        self.driver_api = driver_api
        self.never = set(never)     # system entries never remapped
        self.remaps = list(remaps)  # driver_call_remaps rows

    @property
    def cold(self):
        """Return a fresh flattened cold-object list in set/member iteration order."""
        return [name for members in self.sets for name in members]

    def region_of(self, stem):
        """Return 'fixed', first cold-set index or None for stem; inputs unchanged."""
        if stem in self.fixed:
            return "fixed"
        for index, members in enumerate(self.sets):
            if stem in members:
                return index
        return None


def load_mk2_residency(path):
    """Read path JSON and return a validated Mk2Residency policy object.

    Require format/regions/nonempty cold sets, unique placement, fixed driver_api,
    ordered system entries 0..7 and remap rows with entries/stack/by. Regions are
    hex text converted to integers; no full bound/order schema proof. MapError
    reports checked policy refusals; I/O/JSON/type/key errors propagate. Reads only."""
    with open(path) as handle:
        data = json.load(handle)
    if data.get("format") != MK2_FORMAT:
        raise MapError("%s is not a %s file" % (path, MK2_FORMAT))
    regions = {}
    for name, (lo, hi) in data.get("regions", {}).items():
        regions[name] = (int(lo, 16), int(hi, 16))
    for name in ("fixed", "cold", "copy_windows", "common"):
        if name not in regions:
            raise MapError("%s: no %s region" % (path, name))
    fixed = list(data.get("fixed", ()))
    sets = [list(members) for members in data.get("cold_sets", ())]
    if not sets:
        raise MapError("%s: no cold set" % path)
    placed = list(fixed)
    for members in sets:
        placed.extend(members)
    twice = sorted(name for name in set(placed) if placed.count(name) > 1)
    if twice:
        raise MapError("%s: placed twice: %s" % (path, ", ".join(twice)))
    driver_api = list(data.get("driver_api", ()))
    outside = sorted(set(driver_api) - set(fixed))
    if outside:
        raise MapError("%s: driver_api objects not fixed: %s"
                       % (path, ", ".join(outside)))
    entries = [row.get("entry") for row in data.get("system_dat", ())]
    if entries != list(range(8)):
        raise MapError("%s: system_dat must list entries 0-7" % path)
    never = [row["entry"] for row in data["system_dat"]
             if row.get("remapped") == "never"]
    remaps = list(data.get("driver_call_remaps", ()))
    for row in remaps:
        if not row.get("entries") or \
                not set(row["entries"]) <= set(range(8)) or \
                not row.get("stack") or not row.get("by"):
            raise MapError("%s: driver_call_remaps row %r needs entries "
                           "0-7, by and stack" % (path, row))
    return Mk2Residency(regions, fixed, sets, driver_api, never, remaps)


def c_constant(path, name):
    """Return first simple #define name integer from path, stripping u/U suffix.

    Pattern captures one word, not a C expression; int(base0) ValueError can
    propagate. Missing match raises MapError; OSError propagates. No writes."""
    with open(path) as handle:
        for line in handle:
            match = re.match(r"\s*#\s*define\s+%s\s+(\w+)" % name, line)
            if match:
                return int(match.group(1).rstrip("uU"), 0)
    raise MapError("%s defines no %s" % (path, name))


# --- the cold-set link (mapcheck.py mk2 --link) ------------------------------

REL_SYMBOL_LINE = re.compile(r"^S (\S+) (Def|Ref)([0-9A-Fa-f]+)\s*$")


def read_rel(path):
    """Read .rel path and return (lines,definition_area_map,reference_list).

    Decode with replacement. Track current area for recognized symbol Def rows;
    Ref rows retain occurrence order, duplicates included. A pre-area definition
    maps to None; repeated definitions overwrite. No relocation decoding or writes."""
    with open(path, errors="replace") as handle:
        lines = handle.read().splitlines()
    definitions = {}
    references = []
    area = None
    for line in lines:
        match = REL_AREA_LINE.match(line)
        if match:
            area = match.group(1)
            continue
        match = REL_SYMBOL_LINE.match(line)
        if match:
            if match.group(2) == "Def":
                definitions[match.group(1)] = area
            else:
                references.append(match.group(1))
    return lines, definitions, references


def mk2_cold_link(residency, objdir, outdir):
    """Rewrite linked object inputs into outdir; return sorted veneer tuples.

    Args:
        residency: Borrowed validated Mk2Residency object placement policy.
        objdir: Directory read for all sorted .rel inputs.
        outdir: Destination directory, created as needed; existing files overwritten.
    Returns:
        list[tuple]: (veneer_name,target_symbol,cold_set_index), sorted lexically.
    Raises:
        MapError: Unplaced input, cross-set data, driver_api-to-cold call or veneer collision.
        OSError: Input directory/read or output creation/write fails.
    Algorithm:
        Read all objects and reject missing placement before collecting symbol owners.
        Resolve cross-set cold references: only code can cross via a fixed veneer;
        same-set/fixed/noncold references remain unchanged. Compute all renames before
        publication. Rewrite nonzero-set area names and selected Ref symbol rows,
        preserving other lines. Writes occur per object without rollback; later I/O
        failure can leave partial mixed output. Does not assemble veneers.

    Duplicate nonlocal symbol owners overwrite in sorted-object order; this is not
    a general linker duplicate-definition check. See docs/memory.md."""
    # Phase 1: Snapshot all input objects and reconcile placement before writes.
    rels = {}
    for name in sorted(os.listdir(objdir)):
        if name.endswith(".rel"):
            rels[name[:-4]] = read_rel(os.path.join(objdir, name))
    unplaced = sorted(stem for stem in rels
                      if residency.region_of(stem) is None)
    if unplaced:
        raise MapError("unplaced Mk2 objects: %s" % ", ".join(unplaced))
    # Phase 2: Resolve nonlocal ownership, then derive cross-set code veneers.
    owner = {}
    for stem, (_lines, definitions, _refs) in rels.items():
        for symbol, area in definitions.items():
            if symbol.startswith("."):
                continue
            owner[symbol] = (stem, area)
    veneers = {}
    rename = {}
    for stem, (_lines, _definitions, references) in rels.items():
        here = residency.region_of(stem)
        for symbol in references:
            if symbol not in owner:
                continue
            target, area = owner[symbol]
            where = residency.region_of(target)
            if where == "fixed" or where == here or \
                    area not in MK2_COLD_AREAS:
                continue
            if stem in residency.driver_api:
                raise MapError(
                    "%s (driver_api) references %s in cold set %d: a "
                    "driver's call cannot reach a cold set"
                    % (stem, symbol, where))
            if area != MK2_COLD_AREAS[0]:
                raise MapError(
                    "%s references %s, data of cold set %d: a set's data "
                    "is visible only to its own code" % (stem, symbol,
                                                         where))
            veneer = MK2_VENEER_PREFIX + symbol
            if veneer in owner:
                raise MapError("veneer name %s is already a symbol"
                               % veneer)
            veneers[veneer] = (symbol, where)
            rename.setdefault(stem, set()).add(symbol)
    # Phase 3: Publish rewritten object files only after reference admission.
    os.makedirs(outdir, exist_ok=True)
    for stem, (lines, _definitions, _references) in rels.items():
        where = residency.region_of(stem)
        renamed = rename.get(stem, set())
        out = []
        for line in lines:
            match = REL_AREA_LINE.match(line)
            if match and where not in ("fixed", 0):
                code, data = mk2_set_areas(where)
                name = {MK2_COLD_AREAS[0]: code,
                        MK2_COLD_AREAS[1]: data}.get(match.group(1))
                if name is not None:
                    line = "A %s%s" % (name, line[2 + len(match.group(1)):])
            match = REL_SYMBOL_LINE.match(line)
            if match and match.group(2) == "Ref" and \
                    match.group(1) in renamed:
                line = "S %s%s Ref%s" % (MK2_VENEER_PREFIX, match.group(1),
                                          match.group(3))
            out.append(line)
        with open(os.path.join(outdir, stem + ".rel"), "w") as handle:
            handle.write("\n".join(out) + "\n")
    return sorted((veneer, symbol, where)
                  for veneer, (symbol, where) in veneers.items())


def mk2_veneer_asm(veneers, first_page):
    """Return assembly text for borrowed ordered (veneer,symbol,set_index) rows.

    first_page is SRAM cold-set-0 physical page. Each fixed _CODE entry CALLs
    kos_cold_call, followed by target .dw and two .db pages first_page+2*set,
    +1. The callee consumes inline metadata and owns mapping/return mechanics.
    Algorithm:
        Emit globals/module declaration, then one fixed-code entry per row in input
        order. Compute physical pair from set index without masking or validating
        representability. No assembly/filesystem side effects; generated literals
        remain byte-identical. The supplemental generated:cold_veneers scope entry
        is implemented here, not an independent Python function."""
    # Phase 1: Declare generated module/global symbols in caller-supplied order.
    out = ["; Generated by tools/mapcheck.py mk2 --link from",
           "; config/residency-mk2.json: one veneer per code symbol that is",
           "; referenced from outside its cold set (kernel/memory/mk2/",
           "; cold_call.asm).  Do not edit.",
           "",
           "\t.module cold_veneers",
           "\t.globl kos_cold_call"]
    for veneer, symbol, _where in veneers:
        out.append("\t.globl %s, %s" % (veneer, symbol))
    out += ["", "\t.area _CODE", ""]
    # Phase 2: Emit fixed entries with target word then physical cold-page pair.
    for veneer, symbol, where in veneers:
        page = first_page + 2 * where
        out += ["%s::" % veneer,
                "\tcall\tkos_cold_call",
                "\t.dw\t%s" % symbol,
                "\t.db\t0x%02X, 0x%02X\t; cold set %d" % (page, page + 1,
                                                          where)]
    return "\n".join(out) + "\n"


def mk2_area_extent(areas, symbols, names):
    """Return lowest start/highest exclusive end of nonempty names, or None.

    Borrow areas/symbols/names. Prefer s_/l_ map symbols, falling back to area
    summary. Do not require adjacency or detect internal overlap; no mutation."""
    spans = []
    for name in names:
        start = symbols.get("s_" + name, areas.get(name, (None, 0))[0])
        size = symbols.get("l_" + name, areas.get(name, (0, 0))[1])
        if start is not None and size:
            spans.append((start, start + size))
    if not spans:
        return None
    return min(lo for lo, _ in spans), max(hi for _, hi in spans)


# A stack: a symbol pair X_stack (its base) and X_stack_top (its top).
MK2_STACK_TOP_SUFFIX = "_stack_top"


def mk2_stacks(symbols):
    """Return fresh base-name:(base,exclusive_top) map of positive stack pairs.

    Borrow symbols; recognize *_stack_top with matching name minus _top. Missing
    or nonpositive pairs are ignored, not rejected; no mutation."""
    stacks = {}
    for name, top in symbols.items():
        if name.endswith(MK2_STACK_TOP_SUFFIX):
            base = name[:-len("_top")]
            if base in symbols and top > symbols[base]:
                stacks[base] = (symbols[base], top)
    return stacks


def mk2_entries(span):
    """Return set of 8-KiB system-entry indices touched by half-open span=(lo,hi).

    Caller supplies positive ordered span; no bounds/range validation."""
    lo, hi = span
    return set(range(lo >> 13, ((hi - 1) >> 13) + 1))


def mk2_driver_stacks(plan_path):
    """Read plan_path and sibling driver .report.json files; return stack locations.

    Return (driver_name,stack_name,base,exclusive_top) rows in driver order then
    sorted stack order. Translate report-relative symbols by role bases before
    mk2_stacks. Missing optional report collections yield none; JSON/I/O/key/type
    errors propagate. Paths derive container basename, not arbitrary container dir.
    No output writes."""
    with open(plan_path) as handle:
        plan = json.load(handle)
    stacks = []
    for driver in plan.get("drivers", ()):
        stem = os.path.splitext(os.path.basename(driver["container"]))[0]
        report = os.path.join(os.path.dirname(plan_path),
                              stem + ".report.json")
        with open(report) as handle:
            data = json.load(handle)
        bases = {segment["role"]: segment["base"]
                 for segment in data.get("segments", ())}
        located = {}
        for name, offset in data.get("symbols", {}).items():
            role = data.get("symbol_segments", {}).get(name)
            if role in bases:
                located[name] = bases[role] + offset
        for name, (lo, hi) in sorted(mk2_stacks(located).items()):
            stacks.append((driver["name"], name, lo, hi))
    return stacks


def check_mk2_stacks(symbols, residency, plan_path=None):
    """Return (nucleus_count,driver_count) after stack/remap visibility checks.

    symbols and residency are borrowed. plan_path optionally supplies driver stack
    reports; absent means zero checked driver stacks. Raise MapError for nucleus
    stack pages outside never-remapped entries, unknown named remap stack, or a
    private driver stack intersecting caller-stack remapped entries. Read errors
    propagate; no output/state mutation.
    Algorithm:
        Discover positive nucleus pairs and check permanent visibility first.
        Separate caller-stack remaps from named nucleus stacks. Load driver reports
        only if requested, then compare every private span against caller remaps.
        Return counts after all checks; no runtime stack-depth/timing proof is made."""
    # Phase 1: Require all discovered nucleus stacks in never-remapped entries.
    stacks = mk2_stacks(symbols)
    for name, span in sorted(stacks.items()):
        bad = sorted(mk2_entries(span) - residency.never)
        if bad:
            raise MapError("nucleus stack %s %04Xh-%04Xh lies in system "
                           "entry %d, which a call remaps"
                           % (name, span[0], span[1] - 1, bad[0]))
    # Phase 2: Resolve named remap stacks and retain caller-stack remap rows.
    caller = []
    for row in residency.remaps:
        if row["stack"] == "caller":
            caller.append(row)
        elif row["stack"] not in stacks:
            raise MapError("driver_call_remaps: %s runs on %s, which the "
                           "map does not define (%s, %s%s)"
                           % (row["by"], row["stack"], row["stack"],
                              row["stack"], "_top"))
    # Phase 3: Compare optional driver private stacks against caller-stack remaps.
    driver_stacks = mk2_driver_stacks(plan_path) if plan_path else []
    for driver, name, lo, hi in driver_stacks:
        for row in caller:
            hit = sorted(mk2_entries((lo, hi)) & set(row["entries"]))
            if hit:
                raise MapError("%s private stack %s %04Xh-%04Xh lies in "
                               "system entry %d, which %s remaps on the "
                               "caller's stack" % (driver, name, lo, hi - 1,
                                                   hit[0], row["by"]))
    return len(stacks), len(driver_stacks)


# These entries execute across a DAT-bank change.  Their continuations must
# remain in the common code area in both banks; fixed page-copy routines do
# not change banks and are deliberately outside this list.
MK2_COMMON_ENTRIES = (
    "kos_syscall_entry", "kos_dat_restore", "kos_dat_load_working",
    "kos_dat_enter", "kos_dat_gate_suspend", "kos_dat_gate_resume",
    "kos_view_entry", "kos_map_back",
)


def check_mk2_reservations(areas, symbols, values, irq):
    """Validate borrowed native map allocations against memory/IRQ declarations.

    areas/symbols are parsed maps; values/irq are numeric include dicts. Return
    None or raise MapError for stack pairs/lengths/positions, common ceiling/data
    ownership, mapping continuations, fixed-stack collisions or vector/DAT-state
    addresses. Missing declaration keys can raise KeyError. No input mutation.
    This checks linked geometry, not measured stack-depth sufficiency.

    Algorithm:
        Require complete positive stack pairs and exact scratch/gate/fixed stack
        geometry. Bound/disjoin common areas and retain gate stack/continuations
        in their allocations. Check fixed areas below stacks, then vector/DAT
        state addresses. No mutation or stack-depth measurement."""
    def pair(name, base, top):
        """Require captured symbols name/name_top to equal supplied base/top exactly.

        Return None or raise MapError; base/top are logical byte bounds and no map
        or declaration is modified."""
        if name not in symbols or name + "_top" not in symbols:
            raise MapError("map has no %s/%s_top stack pair" % (name, name))
        if (symbols[name], symbols[name + "_top"]) != (base, top):
            raise MapError("%s stack must be %04Xh-%04Xh (%d bytes)" %
                           (name, base, top, top - base))

    # Phase 1: Require complete stacks and exact declared scratch/stack geometry.
    for name in ("kos_gate_stack", "kos_map_stack", "kos_driver_copy_stack",
                 "kos_driver_stack", "irq_isr_stack", "irq_transition_stack"):
        if name not in symbols or name + "_top" not in symbols:
            raise MapError("%s, which the map does not define as a complete stack pair" % name)
        if symbols[name + "_top"] <= symbols[name]:
            raise MapError("%s stack has no positive byte extent" % name)
    for name, size in (("kos_map_stack", 8), ("kos_driver_copy_stack", 18)):
        if symbols[name + "_top"] - symbols[name] != size:
            raise MapError("%s stack size is not %d bytes" % (name, size))
    gate = symbols.get("kos_gate_stack")
    if gate is None or "kos_gate_stack_top" not in symbols:
        raise MapError("map has no kos_gate_stack/kos_gate_stack_top")
    if symbols["kos_gate_stack_top"] - gate != values["KOS_GATE_STACK_SIZE"]:
        raise MapError("gate stack size is not %d bytes" % values["KOS_GATE_STACK_SIZE"])
    pair("kos_driver_stack", values["KOS_DRIVER_STACK_BASE"], values["KOS_DRIVER_STACK_TOP"])
    pair("irq_isr_stack", values["KOS_IRQ_ISR_STACK_BASE"], values["KOS_IRQ_ISR_STACK_TOP"])
    pair("irq_transition_stack", irq["KOS_IRQ_STACK_BASE"], irq["KOS_IRQ_STACK_TOP"])
    # Phase 2: Bound common allocations and retain gate/transition continuations.
    code = mk2_area_extent(areas, symbols, ("_COMMON",))
    data = mk2_area_extent(areas, symbols, ("_COMMON_DATA",))
    limit = values["KOS_COMMON_BASE"] + values["KOS_COMMON_CEILING"]
    for label, span in (("common code", code), ("common data", data)):
        if span and span[1] > limit:
            raise MapError("%s overlaps reserved common memory above %04Xh" % (label, limit))
    if code and data and code[0] < data[1] and data[0] < code[1]:
        raise MapError("common code overlaps common data/stack allocation")
    if data is None or not data[0] <= gate < symbols["kos_gate_stack_top"] <= data[1]:
        raise MapError("gate stack is outside common data allocation")
    for name in MK2_COMMON_ENTRIES:
        if name not in symbols or code is None or not code[0] <= symbols[name] < code[1]:
            raise MapError("%s must lie in common code" % name)
    # Phase 3: Separate fixed code from stacks and verify absolute vector/state locations.
    for name in MK2_FIXED_AREAS:
        span = mk2_area_extent(areas, symbols, (name,))
        if span and span[1] > values["KOS_DRIVER_STACK_BASE"]:
            raise MapError("fixed area %s overlaps reserved driver/ISR stacks" % name)
    if symbols.get("irq_vector_page") != irq["KOS_IRQ_VECTOR_BASE"]:
        raise MapError("irq_vector_page is not at %04Xh" % irq["KOS_IRQ_VECTOR_BASE"])
    if symbols.get("kos_dat_state") != values["KOS_DAT_STATE_BASE"]:
        raise MapError("kos_dat_state is not at %04Xh" % values["KOS_DAT_STATE_BASE"])


def check_mk2(map_text, residency, root, objdir=None,
              common_ceiling=0x0C00, plan_path=None, memory_inc=None):
    """Validate linked Mk2 residency and return byte/stack ledger facts.

    Args:
        map_text: Borrowed wide-map text, including cold-set high address bits.
        residency: Borrowed validated Mk2Residency policy.
        root: Checkout root for format/constants and default platform include.
        objdir: Optional compiled .rel directory for exact object membership checks.
        common_ceiling: Packed common-byte ceiling, default 0C00h.
        plan_path: Optional driver plan/report path for private-stack validation.
        memory_inc: Optional platform memory include, otherwise checkout default.
    Returns:
        dict: Fixed/cold ends and room, per-set ends/room, common usage/ceiling
            and checked nucleus/driver stack counts, all size/address units bytes.
    Raises:
        MapError: First layout/residency/stack/table/object violation.
        OSError/ValueError/KeyError: Input/declaration/schema failures not normalized.
    Algorithm:
        Parse map and reservations, then require diagnostic/fixed helpers and stable
        staging ownership. Validate fixed/common/cold extents and undeclared sets,
        reject linked bytes/symbols in copy windows, enforce common/table budgets.
        If objects supplied, reconcile exact membership and fixed/cold area rules.
        Finally check stack-remap visibility before computing ledger. Read-only;
        failures abandon local facts, not rewrite objects. No hardware/timing proof.

    See docs/memory.md and docs/development.md for architecture and build evidence."""
    # Phase 1: Parse map and validate reservation/transition ownership.
    areas, symbols = parse_map(map_text)
    check_symbol_exclusions(symbols)
    regions = residency.regions
    memory_inc = memory_inc or os.path.join(root, "platform/zephyr80mk2/private/memory.inc")
    values = parse_inc(memory_inc)
    irq = parse_inc(os.path.join(os.path.dirname(memory_inc), "irq.inc"))
    check_mk2_reservations(areas, symbols, values, irq)

    def inside(span, region, what, offset=0):
        """Require optional span inside captured region shifted by offset(default 0).

        Bounds are half-open link addresses; None skips. Raise MapError on escape;
        read captured regions without mutation."""
        lo, hi = regions[region]
        lo, hi = lo + offset, hi + offset
        if span is not None and (span[0] < lo or span[1] > hi):
            raise MapError("%s %04Xh-%04Xh outside the %s region "
                           "%04Xh-%04Xh" % (what, span[0], span[1] - 1,
                                            region, lo, hi - 1))

    def kernel_code(addr):
        """Return whether addr lies in fixed or any declared high-address cold interval.

        Reads captured policy without mutation; does not inspect actual instructions."""
        return (regions["fixed"][0] <= addr < regions["fixed"][1] or
                any(regions["cold"][0] + index * MK2_SET_STRIDE <= addr <
                    regions["cold"][1] + index * MK2_SET_STRIDE
                    for index in range(len(residency.sets))))
    # Phase 2: Require diagnostic and staging helpers in stable native regions.
    for name in DIAG_BANK7_ROUTINES:
        if name not in symbols:
            raise MapError("map has no diagnostic symbol %s" % name)
        if not kernel_code(symbols[name]):
            raise MapError("diagnostic symbol %s must lie in native fixed/cold code" % name)
    for name, addr in symbols.items():
        if name.startswith("_kos_diag_") and not kernel_code(addr):
            raise MapError("diagnostic symbol %s must lie in native fixed/cold code" % name)

    for name in ("_romfs_read", "_rom_access_copy", "_rom_access_staging", "_vfs_workspace"):
        if name not in symbols or not regions["fixed"][0] <= symbols[name] < regions["fixed"][1]:
            raise MapError("%s must lie in the fixed region" % name)
    staging = symbols["_rom_access_staging"]
    data_span = mk2_area_extent(areas, symbols, ("_DATA",))
    if data_span is None or not data_span[0] <= staging < staging + values["KOS_ROMFS_STAGING_SIZE"] <= data_span[1]:
        raise MapError("ROMFS staging buffer leaves fixed data allocation")
    for name, addr in symbols.items():
        if addr and name in ("_z4_module_boot", "_mod_catalog"):
            raise MapError("embedded catalog symbol %s must not be linked into a native image" % name)
    # Phase 3: Validate declared fixed/common/cold extents and copy-window exclusion.
    fixed_span = mk2_area_extent(areas, symbols, MK2_FIXED_AREAS)
    common_span = mk2_area_extent(areas, symbols, MK2_COMMON_AREAS)
    inside(fixed_span, "fixed", "the fixed areas")
    inside(common_span, "common", "the common areas")
    set_spans = []
    for index in range(len(residency.sets)):
        span = mk2_area_extent(areas, symbols, mk2_set_areas(index))
        inside(span, "cold", "cold set %d" % index, index * MK2_SET_STRIDE)
        set_spans.append(span)
    # No set is linked that the residency file does not declare.
    for name in areas:
        match = re.match(r"_COLD(\d+)(_DATA)?$", name)
        if match and int(match.group(1)) >= len(residency.sets):
            raise MapError("area %s names an undeclared cold set" % name)
    # Nothing the nucleus links may lie in the copy windows: every area
    # with bytes, ABS ones included, and every symbol.
    win_lo, win_hi = regions["copy_windows"]
    for name, (addr, size) in sorted(areas.items()):
        if size and addr < win_hi and addr + size > win_lo:
            raise MapError("area %s %04Xh-%04Xh lies in the copy windows"
                           % (name, addr, addr + size - 1))
    for name, addr in sorted(symbols.items()):
        if name.startswith(("s__", "l__")):
            continue
        if win_lo <= addr < win_hi:
            raise MapError("symbol %s at %04Xh lies in the copy windows"
                           % (name, addr))
    # Phase 4: Enforce packed common ceiling and C/assembly table-size agreement.
    common_used = sum(symbols.get("l_" + name, 0)
                      for name in MK2_COMMON_AREAS)
    if common_used > common_ceiling:
        raise MapError("common areas use %d bytes, over the %d-byte "
                       "ceiling" % (common_used, common_ceiling))
    for first, end, header, constant, row in MK2_TABLES:
        if first not in symbols or end not in symbols:
            raise MapError("map has no %s/%s" % (first, end))
        want = c_constant(os.path.join(root, header), constant) * row
        have = symbols[end] - symbols[first]
        if have != want:
            raise MapError("%s is %d bytes; %s %s gives %d"
                           % (first, have, header, constant, want))
    # Phase 5: Reconcile optional built-object membership and per-area ownership.
    if objdir is not None:
        sizes = rel_area_sizes(objdir)
        listed = set(residency.fixed) | set(residency.cold)
        missing = sorted(set(sizes) - listed)
        if missing:
            raise MapError("unplaced Mk2 objects: %s" % ", ".join(missing))
        absent = sorted(listed - set(sizes))
        if absent:
            raise MapError("placed objects not built: %s"
                           % ", ".join(absent))
        for name in residency.fixed:
            if any(sizes[name].get(area, 0) for area in MK2_COLD_AREAS):
                raise MapError("fixed object %s has cold-area bytes" % name)
        # A cold object's initialized data is copied from _INITIALIZER to
        # _INITIALIZED by the crt0, in the fixed region like every image's.
        for name in residency.cold:
            if any(sizes[name].get(area, 0) for area in MK2_FIXED_AREAS
                   if area not in ("_INITIALIZER", "_INITIALIZED")):
                raise MapError("cold object %s has fixed-area bytes" % name)
    # Phase 6: Admit stack visibility before returning size/address ledger facts.
    nucleus_stacks, driver_stacks = check_mk2_stacks(symbols, residency,
                                                     plan_path)
    cold_lo, cold_hi = regions["cold"]
    ledger = {
        "nucleus_stacks": nucleus_stacks,
        "driver_stacks": driver_stacks,
        "fixed_end": fixed_span[1] if fixed_span else regions["fixed"][0],
        "fixed_room": regions["fixed"][1] - (fixed_span[1] if fixed_span
                                             else regions["fixed"][0]),
        "set_room": [cold_hi - ((span[1] & 0xFFFF) if span else cold_lo)
                     for span in set_spans],
        "set_end": [(span[1] & 0xFFFF) if span else cold_lo
                    for span in set_spans],
        "common_used": common_used,
        "common_ceiling": common_ceiling,
    }
    ledger["cold_end"] = ledger["set_end"][0]
    ledger["cold_room"] = ledger["set_room"][0]
    return ledger


# Contract: args excludes program name and mk2 token; recognized --objdir and
# --drivers options are removed in place. Return 0 success, 1 for caught MapError,
# 2 wrong arity. Missing option values can raise IndexError; JSON/read/type errors
# propagate. --cold-stems prints only; --link writes rewritten objects first,
# then veneers.asm, so later failure can leave partial output with no rollback.
# Normal mode checks the map and prints a byte/stack ledger. Usage docstring is
# runtime output and remains byte-exact.
# Algorithm: dispatch cold-stem/link modes before destructive option extraction;
# for normal checks load policy/declarations, check map, then report only accepted
# ledger facts. No product/hardware execution or stack-depth measurement occurs.
def mk2_main(args):
    """mapcheck.py mk2 --cold-stems <residency-mk2.json>
    mapcheck.py mk2 --link <residency-mk2.json> <memory.inc> <objdir>
                <outdir> <veneers.asm>
    mapcheck.py mk2 <map> <residency-mk2.json> <memory.inc>
                [--objdir DIR]
                [--drivers drivers.plan.json]"""
    # Phase 1: Handle read-only cold listing or object/veneer link publication.
    try:
        if len(args) == 2 and args[0] == "--cold-stems":
            print("\n".join(load_mk2_residency(args[1]).cold))
            return 0
        if len(args) == 6 and args[0] == "--link":
            residency = load_mk2_residency(args[1])
            first = parse_inc(args[2]).get("KOS_COLD_FIRST_PAGE")
            if first is None:
                raise MapError("%s defines no KOS_COLD_FIRST_PAGE" % args[2])
            veneers = mk2_cold_link(residency, args[3], args[4])
            with open(args[5], "w") as handle:
                handle.write(mk2_veneer_asm(veneers, first))
            print("mapcheck: mk2 link: %d objects, %d veneers"
                  % (len(os.listdir(args[4])), len(veneers)))
            return 0
    except MapError as exc:
        print("mapcheck: %s" % exc, file=sys.stderr)
        return 1
    # Phase 2: Consume normal-mode options in place, then enforce positional arity.
    options = {}
    for flag in ("--objdir", "--drivers"):
        if flag in args:
            at = args.index(flag)
            options[flag] = args[at + 1]
            del args[at:at + 2]
    if len(args) != 3:
        print(mk2_main.__doc__, file=sys.stderr)
        return 2
    # Phase 3: Validate map inputs and print ledger only after checks succeed.
    map_path, residency_path, memory_inc = args
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    try:
        residency = load_mk2_residency(residency_path)
        values = parse_inc(memory_inc)
        ceiling = values.get("KOS_COMMON_CEILING", 0x0C00)
        ledger = check_mk2(open(map_path).read(), residency, root,
                           options.get("--objdir"), ceiling,
                           options.get("--drivers"), memory_inc)
    except MapError as exc:
        print("mapcheck: %s" % exc, file=sys.stderr)
        return 1
    sets = " | ".join("set %d end %04Xh room %d" % (index, end, room)
                      for index, (end, room) in enumerate(
                          zip(ledger["set_end"], ledger["set_room"])))
    print("mapcheck: mk2 OK | fixed end %04Xh room %d | %s | common %d "
          "of %d | stacks %d nucleus, %d driver"
          % (ledger["fixed_end"], ledger["fixed_room"], sets,
             ledger["common_used"], ledger["common_ceiling"],
             ledger["nucleus_stacks"], ledger["driver_stacks"]))
    return 0


def main(argv):
    """Dispatch argv including program name to Mk2 checker; return its status.

    Missing/wrong mk2 token prints preserved mk2_main usage to stderr and returns
    2. Pass a sliced list so mk2_main option removal does not change argv itself."""
    if len(argv) >= 2 and argv[1] == "mk2":
        return mk2_main(argv[2:])
    print(mk2_main.__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
