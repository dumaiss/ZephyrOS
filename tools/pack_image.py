#!/usr/bin/env python3
"""KonaOS native Mk2 ROM image packer and layout validator.

Usage:
    pack_image.py [--board mk2] <image.ihx> <image.map>
                  <recovery.romfs> <out.bin> <memory.inc>

The 512 KiB image contains 64 physical 8 KiB ROM pages. Reset/vectors occupy
page 00h, fixed nucleus code pages 01h-02h, cold sets pages 03h-06h and common
code page 07h. Copy-window logical addresses A000h-DFFFh are never linked.
ROMFS logical byte L occupies page 08h+L/2000h at offset L%2000h, through
page 2Bh; unused image bytes are FFh. Region, reset, RST 30h target/stub and
IM2/FF-vector guard checks run before writing the output.
"""

import json
import re
import sys
import hashlib
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))
from ihx import (LayoutError, MEM_TOP, parse_ihx,  # noqa: E402
                 parse_map_symbols)

FILL = 0xFF

# ROMFS recovery-store geometry (defaults; overridden from memory.inc).
ROMFS_HEADER_SIZE = 16  # tools/romfspack.py owns full content validation

COMMON_BASE = 0xE000
COMMON_CODE_END = 0xFD00
# Architectural ceiling on the packed `_COMMON` + `_COMMON_DATA` run
# (architecture 9).  The generated memory include overrides
# it; this literal only seeds the synthetic host path.
COMMON_CEILING = 0x0C00
IRQ_VECTOR_BASE = 0xFD00

RST30_VECTOR = 0x0030

# Budget ledger formats (tools/modpack.py prints the identical lines; a
# host test pins the two against each other and against the linked map).
# Architecture 9: nucleus fixed (required, overflow, stacks, room),
# nucleus cold, native driver-domain tiers and the
# common line for the permanently mapped window.
DRIVER_HOT_LEDGER_LINE = "driver hot: %d bytes of %d"
DRIVER_BOOT_LEDGER_LINE = "driver boot/bulk: %d bytes of %d"
DRIVER_MAPPED_LEDGER_LINE = "driver mapped: %d bytes of %d"


def verify_rst30_stub(mem, symbols):
    """Check the 0030h vector symbol and its JP-to-syscall bytes.

    Args:
        mem: Borrowed address-to-byte mapping; absent bytes read asFFh.
        symbols: Borrowed linker symbol mapping, with kos_syscall_entry target.
    Returns:
        None after the vector address and all three bytes match.
    Raises:
        LayoutError: Vector symbol, target presence or little-endian JP differs.

    Neither mapping is mutated; target bytes are masked to 16 bits."""
    vector = symbols.get("_kos_rst30_vector")
    if vector != RST30_VECTOR:
        raise LayoutError(
            "_kos_rst30_vector is at %04Xh, expected %04Xh"
            % (vector if vector is not None else -1, RST30_VECTOR)
        )
    target = symbols.get("kos_syscall_entry")
    if target is None:
        raise LayoutError("map has no symbol kos_syscall_entry")
    expected = bytes((0xC3, target & 0xFF, (target >> 8) & 0xFF))
    for i, byte in enumerate(expected):
        addr = RST30_VECTOR + i
        if mem.get(addr, FILL) != byte:
            raise LayoutError(
                "RST 30h vector byte at %04Xh is %02Xh, expected %02Xh "
                "(JP kos_syscall_entry)" % (addr, mem.get(addr, FILL), byte)
            )


def verify_im2_guard(mem, symbols):
    """Check the linked IM2 page, guard and straddling unexpected-vector word.

    mem is a borrowed address-to-byte map (missing bytes useFFh); symbols is
    the borrowed linker symbol map. Return None when irq_vector_page=FD00h,
    irq_vector_guard=FE00h and the little-endian word atFDFFh equals
    irq_ff_unexpected. Raise LayoutError for any mismatch/missing symbol.
    No input is mutated."""
    if symbols.get("irq_vector_page") != IRQ_VECTOR_BASE:
        raise LayoutError("irq_vector_page is not at FD00h")
    if symbols.get("irq_vector_guard") != 0xFE00:
        raise LayoutError("irq_vector_guard is not at FE00h")
    target = symbols.get("irq_ff_unexpected")
    if target is None:
        raise LayoutError("map has no symbol irq_ff_unexpected")
    actual = mem.get(0xFDFF, FILL) | (mem.get(0xFE00, FILL) << 8)
    if actual != target:
        raise LayoutError("word_at(FDFFh) is %04Xh, expected irq_ff_unexpected %04Xh"
                          % (actual, target))


def common_usage(symbols):
    """Return common (code,data,used,capacity) byte counts, or None if absent.

    symbols is a borrowed wide-map symbol dictionary; s__COMMON, l__COMMON
    and l__COMMON_DATA must all exist to produce a tuple. Raise LayoutError
    if code+data exceeds theE000h..FCFFh capacity or COMMON_CEILING. This
    checks sizes, not placement of the supplied base. Inputs remain unchanged."""
    base = symbols.get("s__COMMON")
    code = symbols.get("l__COMMON")
    data = symbols.get("l__COMMON_DATA")
    if base is None or code is None or data is None:
        return None
    capacity = COMMON_CODE_END - COMMON_BASE
    if code + data > capacity:
        raise LayoutError(
            "packed common memory is %d bytes, over the %d-byte window "
            "%04Xh-%04Xh" % (code + data, capacity, COMMON_BASE,
                             COMMON_CODE_END - 1))
    limit = COMMON_CEILING
    if code + data > limit:
        raise LayoutError(
            "packed common memory is %d bytes, over the %d-byte ceiling"
            % (code + data, limit))
    return code, data, code + data, capacity


def common_symbol_ledger(map_text):
    """Attribute common bytes to linked objects and symbol intervals.

    Args:
        map_text: Wide-map text including Files Linked and common area symbols.
    Returns:
        list[dict]: Area, logical address, byte count, object path and sorted
            symbol aliases per interval, retaining object/area traversal order.
    Raises:
        LayoutError: A symbol offset leaves its area or object sizes disagree
            with linked common totals.
        KeyError: Required common base/size map symbols are missing.
        OSError: A referenced .rel file cannot be read.
    Side effects:
        Reads .rel paths exactly as recorded, relative to the process directory.
    Algorithm:
        Seed per-area positions from the map, then read linked objects in order.
        Flush each .rel area at its successor/end, partitioning sorted offsets
        into intervals; aliases share an interval and zero prefixes are retained.
        Compare final per-area positions with map totals before returning rows.
        Failure discards the local ledger; no output file is written."""
    # Phase 1: Establish map bases and link-order object ownership.
    symbols = parse_map_symbols(map_text)
    objects = re.findall(r"^(.+\.rel)\s+\[\s*\S+\s*\]\s*$",
                         map_text, re.MULTILINE)
    positions = {area: symbols["s_" + area]
                 for area in ("_COMMON", "_COMMON_DATA")}
    rows = []
    # Phase 2: Read each object and flush its common-area intervals.
    for filename in objects:
        area, size, names = None, 0, {}

        def emit():
            """Append intervals for the enclosing object's current common area.

            Reads filename,area,size,names and mutates captured rows, positions and
            names (adding offset 0). Skips other/empty areas. Symbol aliases are sorted,
            zero-byte end labels remain rows, and positions advances by size only after
            all intervals append. LayoutError on out-of-area offsets may leave local
            rows partially populated; the enclosing routine then abandons them.
            Algorithm:
                Establish base and prefix boundary, emit sorted adjacent intervals, then
                advance the area's next-object base; no filesystem operation occurs."""
            if area not in positions or not size:
                return
            # Phase 1: Include the unlabelled prefix before sorting boundaries.
            base = positions[area]
            names.setdefault(0, [])
            starts = sorted(names)
            # Phase 2: Emit each alias group once, checking interval bounds.
            for index, offset in enumerate(starts):
                end = starts[index + 1] if index + 1 < len(starts) else size
                if offset > size or end > size:
                    raise LayoutError("%s symbol leaves %s" % (filename, area))
                rows.append(dict(area=area, address=base + offset,
                                 bytes=end - offset, object=filename,
                                 symbols=sorted(names[offset])))
            # Phase 3: Advance only after the whole area has been attributed.
            positions[area] += size

        for line in Path(filename).read_text().splitlines():
            match = re.match(r"A (\S+) size ([0-9A-Fa-f]+) ", line)
            if match:
                emit()
                area, size, names = match[1], int(match[2], 16), {}
            elif area in positions:
                match = re.match(r"S (\S+) Def([0-9A-Fa-f]+)$", line)
                if match:
                    names.setdefault(int(match[2], 16), []).append(match[1])
        emit()
    # Phase 3: Refuse a ledger whose object totals differ from the link map.
    for area, end in positions.items():
        if end != symbols["s_" + area] + symbols["l_" + area]:
            raise LayoutError("common ledger object sizes disagree with %s" % area)
    return rows


def load_driver_plan(build_dir):
    """Read a driver-set plan from build_dir/modules/drivers.plan.json.

    Args:
        build_dir: Build directory path, or None for synthetic maps.
    Returns:
        dict or None: Parsed plan; None for absent directory argument or file.
    Raises:
        LayoutError: nucleus omits a hot/boot usage or capacity field.
        OSError: Reading an existing file fails.
        ValueError: JSON is malformed.

    The file is closed after parsing; no schema/type validation beyond required
    nucleus fields and no output writes are performed."""
    if build_dir is None:
        return None
    path = Path(build_dir) / "modules" / "drivers.plan.json"
    if not path.exists():
        return None
    with open(path) as handle:
        plan = json.load(handle)
    nucleus = plan.get("nucleus", {})
    for field in ("driver_hot_bytes", "driver_hot_capacity_bytes",
                  "driver_boot_bytes", "driver_boot_capacity_bytes"):
        if field not in nucleus:
            raise LayoutError("%s is missing %s" % (path, field))
    return plan


def _z80_length_table():
    """Return 256 immutable primary-opcode lengths in bytes.

    Unknown/default entries are 1; immediate forms are 2 or 3. Prefix and indexed
    displacement decoding is a consumer responsibility, not included here."""
    lengths = bytearray(1 for _ in range(256))
    for op in (0x01, 0x11, 0x21, 0x31, 0x22, 0x2A, 0x32, 0x3A,
               0xC2, 0xC3, 0xC4, 0xCA, 0xCC, 0xCD, 0xD2, 0xD4, 0xDA,
               0xDC, 0xE2, 0xE4, 0xEA, 0xEC, 0xF2, 0xF4, 0xFA, 0xFC):
        lengths[op] = 3
    for op in (0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E, 0x36, 0x3E,
               0x10, 0x18, 0x20, 0x28, 0x30, 0x38,
               0xC6, 0xCE, 0xD3, 0xD6, 0xDB, 0xDE, 0xE6, 0xEE,
               0xF6, 0xFE):
        lengths[op] = 2
    return bytes(lengths)


_Z80_LENGTH = _z80_length_table()

# Opcodes whose (HL) operand becomes (IX/IY+d) under a DD/FD prefix: the
# encoded instruction grows by the displacement byte.
_INDEX_DISPLACEMENT = frozenset(
    [0x34, 0x35, 0x36, 0x46, 0x4E, 0x56, 0x5E, 0x66, 0x6E, 0x7E,
     0x86, 0x8E, 0x96, 0x9E, 0xA6, 0xAE, 0xB6, 0xBE] +
    list(range(0x70, 0x78)))


# --- Zephyr-80 Mk2 (architecture 2.7.5, 2.7.6) ------------------------------
#
#   ROM page L, L = 00h-07h   the linked image's logical page L: 00h the
#                             reset and boot view, 01h-04h the nucleus
#                             pages (the fixed region and cold set 0),
#                             07h the common page
#   ROM pages 05h-06h         cold set 1, linked at 16000h-19FFFh (logical
#                             6000h-9FFFh); the bootstrap copies 01h-07h
#                             to SRAM
#   ROM page KOS_ROMFS_FIRST_PAGE on   the recovery store, logical byte L
#                             at page first + L / 2000h, offset L % 2000h
#
# The linked image's first 64 KiB may hold bytes only in the boot view's
# page 0, the nucleus pages and the common page: never in logical pages
# 5-6, the copy windows, whose ROM pages hold cold set 1.  Every other
# byte is FFh.

MK2_PAGE = 0x2000


def mk2_layout(memory_inc):
    """Read numeric memory.inc assignments and return their name/value mapping.

    Args:
        memory_inc: Readable path with decimal/0x numeric assignments; text after
            semicolon is ignored. Expressions are not evaluated.
    Raises:
        LayoutError: One of the required image/store/nucleus/copy/cold names is absent.
        OSError: Input cannot be read.
        ValueError: A recognized numeric prefix cannot be parsed with base 0.

    The expression is matched by numeric prefix, not anchored at line end.
    Later recognized assignments overwrite earlier values. Required names are
    checked, but geometry relationships are validated by pack_mk2."""
    values = {}
    for line in Path(memory_inc).read_text().splitlines():
        match = re.match(r"\s*([A-Za-z_]\w*)\s*=\s*(0[xX][0-9a-fA-F]+|\d+)",
                         line.split(";")[0])
        if match:
            values[match.group(1)] = int(match.group(2), 0)
    for name in ("KOS_ROM_IMAGE_SIZE", "KOS_ROM_IMAGE_PAGES",
                 "KOS_ROMFS_FIRST_PAGE", "KOS_ROMFS_PAGE_COUNT",
                 "KOS_ROMFS_WINDOW_SIZE", "KOS_ROMFS_CAPACITY",
                 "KOS_NUCLEUS_FIRST_ENTRY", "KOS_NUCLEUS_ENTRIES",
                 "KOS_DAT_COPY_SRC_ENTRY", "KOS_DAT_COPY_DST_ENTRY",
                 "KOS_COLD_SETS", "KOS_COLD_FIRST_ENTRY",
                 "KOS_COLD_FIRST_ROM_PAGE"):
        if name not in values:
            raise LayoutError("%s defines no %s" % (memory_inc, name))
    return values


def pack_mk2(ihx_text, map_text, romfs, memory_inc):
    """Build an FFh-filled physical ROM image and return (bytes,layout_facts).

    Args:
        ihx_text: Intel HEX text; high 16 address bits identify cold sets.
        map_text: Wide-map text containing fixed vector symbols.
        romfs: Borrowed nonempty recovery container bytes, at least 16 bytes; its
            full content is validated by romfspack, not this routine.
        memory_inc: Path providing numeric ROM/layout declarations.
    Returns:
        tuple: Immutable image bytes and a dict of linked/recovery byte counts,
            recovery first/last physical pages and capacity bytes.
    Raises:
        LayoutError: Layout/vector/address/copy-window/recovery extent refusal.
        OSError: memory_inc cannot be read.
        ValueError: Layout integer parsing fails.
        IndexError: Malformed short IHX or inconsistent ROM geometry reaches
            indexed data/image access before a later layout check.
    Side effects:
        Reads memory_inc; writes no output file and mutates no supplied input.
    Invariants:
        Physical pages are 2000h bytes. Set 0 addresses retain their ROM offsets;
        cold set n >= 1 uses (cold_first_rom_page+2*n+logical_page-cold_first_entry).
        Unwritten bytes remain FFh. Recovery begins at first_page*2000h.
    Algorithm:
        Validate layout and fixed vectors before establishing loaded pages. Place
        linked bytes in ascending address order, rejecting unowned logical pages.
        Check cold-page copy-window bounds before accepting recovery extents.
        Copy recovery bytes only after all size/overlap checks; return local
        buffers as immutable data. Failure has no filesystem rollback to perform."""
    # Phase 1: Validate geometry and fixed vectors before placing bytes.
    lay = mk2_layout(memory_inc)
    if lay["KOS_ROMFS_WINDOW_SIZE"] != MK2_PAGE:
        raise LayoutError("the Mk2 store window is one 8 KiB page")
    sets = lay["KOS_COLD_SETS"]
    mem = parse_ihx(ihx_text, top=sets * 0x10000)
    symbols = parse_map_symbols(map_text)
    verify_rst30_stub(mem, symbols)
    verify_im2_guard(mem, symbols)
    if mem.get(0) != 0xF3:
        raise LayoutError("reset vector must begin with DI")
    if symbols.get("_kos_rst30_end") != RST30_VECTOR + 3:
        raise LayoutError("RST 30h vector must be exactly 3 bytes")
    # Phase 2: Place sorted linked addresses in owned physical ROM pages.
    loaded = {0, lay["KOS_DAT_COPY_DST_ENTRY"] + 1}
    loaded |= set(range(lay["KOS_NUCLEUS_FIRST_ENTRY"],
                        lay["KOS_NUCLEUS_FIRST_ENTRY"] +
                        lay["KOS_NUCLEUS_ENTRIES"]))
    # Cold set n >= 1 links at n * 10000h + its logical address in the
    # cold entries; its ROM pages follow set 0's.
    cold = lay["KOS_COLD_FIRST_ENTRY"]
    image = bytearray(b"\xFF" * lay["KOS_ROM_IMAGE_SIZE"])
    rom_pages = set()
    for addr in sorted(mem):
        index, logical = addr >> 16, addr & 0xFFFF
        page = logical // MK2_PAGE
        if index == 0:
            if page not in loaded:
                raise LayoutError("linked byte at %04Xh in logical page %d, "
                                  "which the image does not load"
                                  % (addr, page))
            rom = addr
        else:
            if page not in (cold, cold + 1):
                raise LayoutError("cold set %d byte at %05Xh outside the "
                                  "cold entries" % (index, addr))
            rom = (lay["KOS_COLD_FIRST_ROM_PAGE"] + 2 * index +
                   page - cold) * MK2_PAGE + (logical % MK2_PAGE)
        rom_pages.add(rom // MK2_PAGE)
        image[rom] = mem[addr]
    if max(rom_pages) >= lay["KOS_ROM_IMAGE_PAGES"]:
        raise LayoutError("the linked image reaches ROM page %02Xh, past "
                          "its %d pages" % (max(rom_pages),
                                            lay["KOS_ROM_IMAGE_PAGES"]))
    # Phase 3: Ensure cold-set ROM pages belong to the copy-window slots.
    for index in range(1, sets):
        first = lay["KOS_COLD_FIRST_ROM_PAGE"] + 2 * index
        if first < lay["KOS_DAT_COPY_SRC_ENTRY"] or \
                first + 1 > lay["KOS_DAT_COPY_DST_ENTRY"]:
            raise LayoutError("cold set %d's ROM pages %02Xh-%02Xh are "
                              "not the copy windows' free pages"
                              % (index, first, first + 1))
    # Phase 4: Validate the recovery extent before touching its destination.
    if not romfs:
        raise LayoutError("recovery.romfs is empty")
    if len(romfs) < ROMFS_HEADER_SIZE:
        raise LayoutError("recovery.romfs is %d bytes, shorter than a ROMFS header" % len(romfs))
    capacity = lay["KOS_ROMFS_CAPACITY"]
    if capacity != lay["KOS_ROMFS_PAGE_COUNT"] * MK2_PAGE:
        raise LayoutError("store capacity is not its pages")
    first = lay["KOS_ROMFS_FIRST_PAGE"] * MK2_PAGE
    if lay["KOS_ROMFS_FIRST_PAGE"] < lay["KOS_ROM_IMAGE_PAGES"] or \
            first + capacity > len(image):
        raise LayoutError("store pages overlap the image or leave the ROM")
    if len(romfs) > capacity:
        raise LayoutError("recovery store is %d bytes, capacity %d"
                          % (len(romfs), capacity))
    # Phase 5: Copy recovery bytes and return immutable image/facts.
    image[first:first + len(romfs)] = romfs
    return bytes(image), {
        "image_bytes": len(mem),
        "romfs_bytes": len(romfs),
        "romfs_first_page": lay["KOS_ROMFS_FIRST_PAGE"],
        "romfs_last_page": lay["KOS_ROMFS_FIRST_PAGE"] +
        max(0, len(romfs) - 1) // MK2_PAGE,
        "romfs_capacity": capacity,
    }


# Contract: argv contains exactly five path strings: IHX, map, recovery, output,
# memory include. Return 2 for arity, 1 for LayoutError, 0 after publication.
# Read/JSON/key errors propagate. Build image and ledger before writing output;
# output BIN is written before sibling .common.json, so a later failure can leave
# a new BIN with old/missing ledger. Writes are neither atomic nor rolled back.
# The usage docstring is runtime output and stays byte-exact.
def main_mk2(argv):
    """pack_image.py --board mk2 <ihx> <map> <recovery.romfs> <out.bin>
    <memory.inc>"""
    # Phase 1: Admit positional paths, then prepare full image and ledger before writes.
    if len(argv) != 5:
        print(main_mk2.__doc__, file=sys.stderr)
        return 2
    ihx_path, map_path, romfs_path, out_path, memory_inc = argv
    try:
        image, facts = pack_mk2(Path(ihx_path).read_text(),
                                Path(map_path).read_text(),
                                Path(romfs_path).read_bytes(), memory_inc)
        ledger = common_symbol_ledger(Path(map_path).read_text())
    except LayoutError as exc:
        print("pack_image.py: layout error: %s" % exc, file=sys.stderr)
        return 1
    # Phase 2: Publish BIN before ledger; later failure does not roll BIN back.
    Path(out_path).write_bytes(image)
    Path(out_path).with_suffix(".common.json").write_text(
        json.dumps(ledger, indent=2) + "\n")
    # Phase 3: Report accepted byte/hash/placement facts after both writes.
    print("pack_image.py: mk2 %d bytes, sha256 %s"
          % (len(image), hashlib.sha256(image).hexdigest()))
    print("pack_image.py: mk2 romfs %d bytes in ROM pages %02Xh-%02Xh "
          "(capacity %d)" % (facts["romfs_bytes"], facts["romfs_first_page"],
                             facts["romfs_last_page"],
                             facts["romfs_capacity"]))
    for row in ledger:
        print("common-symbol: %s %04Xh +%d %s %s" % (
            row["area"], row["address"], row["bytes"],
            Path(row["object"]).stem,
            ",".join(row["symbols"]) or "<unlabelled prefix>"))
    return 0


def main(argv):
    """Dispatch argv (including program name) to the Mk 2 command-line packer.

    Strip an optional leading --board mk2 pair; all remaining arguments use
    main_mk2's five-path form. Return its 0/1/2 status and propagate uncaught
    filesystem/parse errors. Output and file publication are owned by main_mk2."""
    if len(argv) >= 3 and argv[1:3] == ["--board", "mk2"]:
        return main_mk2(argv[3:])
    return main_mk2(argv[1:])


if __name__ == "__main__":
    sys.exit(main(sys.argv))
