#!/usr/bin/env python3
"""Pack, validate and inspect native format4 executables.

The 40-byte KEX2 header carries ABI2, board1, primary image geometry,
four zone bytes, stack_top and a reserved word. Sixteen-byte segment rows
name CODE/DATA objects, their zone, payload, link base and zero flags.
Checks mirror kernel/process/exec.c in validation order.

Usage:
    exepack.py pack MANIFEST OUTPUT [--objdir DIR] [--report FILE] [--board mk2]
    exepack.py validate IMAGE [--board mk2]
    exepack.py dump IMAGE [--board mk2]
    exepack.py get MANIFEST image_size|bss_size|stack_size [--board mk2]
    exepack.py zones SPEC HEADER [--overlays SPEC] [--datasegs SPEC]

Manifest format is exe-v2. Primary bytes come from linked IHX/map inputs;
CODE and bound DATA segments come from linked areas, unbound DATA blobs
from payload files. Named segment/zone declarations govern placement.
"""

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))
import ihx  # noqa: E402  (parse_ihx, parse_map_symbols)

MAGIC = b"KEX2"
FLAGS_NONE = 0
# The header's board field (formats/include/exe.h EXE_BOARD_*).
BOARDS = {"mk2": 1}
BOARD_NAMES = {value: name for name, value in BOARDS.items()}
SEGMENT_ENTRY_SIZE = 16
LOAD_BASE = 0x0100
STACK_TOP = 0xE000
MIN_STACK_SIZE = 2
SYSCALL_WINDOW_END = 0x2000
IMAGE_FILL = 0x00
SEG_SLOT_SIZE = 0x2000
# Data zones (formats/include/exe.h): one header byte per zone id 1..4,
# bits 0-2 the first logical page, 3-5 the page count, 6-7 the use.
ZONES_MAX = 4
ZONE_PAGES = 6                  # logical pages 1..6 may hold a zone
ZONE_USE_DATA = 1
MAX_SEGMENTS = 8
# The Zephyr-80 Mk2 container (formats/include/exe.h EXE_MK2_*): format 4,
# ABI 2, a 40-byte header ending in stack_top and a reserved word, rows
# with a zone byte and a link base; CODE segments in CODE zones.
MK2_FORMAT_VERSION = 4
MK2_ABI_VERSION = 2
MK2_HEADER_SIZE = 40
ZONE_USE_CODE = 2
ZONE_USES = {"data": ZONE_USE_DATA, "code": ZONE_USE_CODE}
SEG_MAX_BYTES = 0xFFFF
MAX_SEGMENT_PAGES = 128
PAYLOAD_ALIGN = 4
U32_MAX = 0xFFFFFFFF

KIND_DATA = 2
KIND_CODE = 3                   # Mk2 only


# Result codes: kept value-identical with formats/include/exe.h; the
# host parity test cross-checks the two so they cannot drift.
RESULT_CODES = (
    ("EXE_EXEC_OK", 0),
    ("EXE_EXEC_ERR_ARG", -0x21),
    ("EXE_EXEC_ERR_ROMFS", -0x22),
    ("EXE_EXEC_ERR_TYPE", -0x23),
    ("EXE_EXEC_ERR_NOSPACE", -0x24),
    ("EXE_EXEC_ERR_READ", -0x25),
    ("EXE_EXEC_ERR_MAGIC", -0x31),
    ("EXE_EXEC_ERR_FORMAT", -0x32),
    ("EXE_EXEC_ERR_ABI", -0x33),
    ("EXE_EXEC_ERR_FLAGS", -0x34),
    ("EXE_EXEC_ERR_BOARD", -0x35),
    ("EXE_EXEC_ERR_HEADER", -0x36),
    ("EXE_EXEC_ERR_IMAGE", -0x38),
    ("EXE_EXEC_ERR_FILESIZE", -0x39),
    ("EXE_EXEC_ERR_ENTRY", -0x3A),
    ("EXE_EXEC_ERR_STACK", -0x3B),
    ("EXE_EXEC_ERR_IMAGE_END", -0x3C),
    ("EXE_EXEC_ERR_BSS_END", -0x3D),
    ("EXE_EXEC_ERR_COLLISION", -0x3E),
    ("EXE_EXEC_ERR_SEG_SLOTS", -0x3F),
    ("EXE_EXEC_ERR_SEG_TABLE", -0x40),
    ("EXE_EXEC_ERR_SEGMENT", -0x41),
    ("EXE_EXEC_ERR_SEG_KIND", -0x42),
    ("EXE_EXEC_ERR_ZONE", -0x43),
)
CODE_BY_NAME = dict(RESULT_CODES)

MANIFEST_KEYS = {
    "format", "name", "input", "map", "entry", "entry_offset",
    "image_size", "bss_size", "stack_size", "scratch", "segments",
    "placement", "zones", "stack_top",
}
ZONE_MANIFEST_KEYS = {"id", "name", "first", "pages", "use"}
# A Zephyr-80 Mk2 row: a CODE or bound DATA segment names its linked area
# pair and its zone id; a blob names its payload file.
MK2_SEGMENT_MANIFEST_KEYS = {"id", "kind", "name", "zone", "input", "area",
                             "bss_area", "bss_size"}


class ExeError(Exception):
    """Native executable refusal with a mutable EXE_EXEC_ERR_* boundary name.

    code and the Exception message live with the exception. Host pack/validate
    callers use code for target-parity reporting; no automatic status conversion."""

    def __init__(self, code, message):
        """Retain code and initialize the exception with message; neither is validated."""
        super().__init__(message)
        self.code = code


def segment_slots(image_size, bss_size):
    """Return ceiling((image_size+bss_size)/8192) for byte-size integers.

    No sign/range validation is performed; callers validate representable sizes."""
    total = image_size + bss_size
    return (total + SEG_SLOT_SIZE - 1) // SEG_SLOT_SIZE


def align(value, boundary):
    """Return value rounded upward to a multiple of positive integer boundary.

    Zero boundary raises ZeroDivisionError; inputs are not range-checked."""
    return (value + boundary - 1) // boundary * boundary


# --- header construction / parsing ---------------------------------------

def build_header(fields):
    """Serialize fields into the 40-byte little-endian native header.

    Args:
        fields: Borrowed complete header mapping; magic is four bytes and zones
            is four byte-valued integers. Other numeric fields are masked to
            their wire widths (8/16/32 bits), not semantically validated.
    Returns:
        bytes: New header; no input mutation.
    Raises:
        KeyError: A required key is absent.
        ValueError: A zone is not a byte.
        AssertionError: Combined magic/zones length does not produce 40 bytes.
    Algorithm:
        Append identity/byte fields, then little-endian primary/table geometry,
        then zone bytes and stack/reserved tail. Assert final size only after
        serialization; validate_fields owns admission rather than this encoder."""
    # Phase 1: Emit identity and primary geometry at fixed wire offsets.
    header = bytearray()
    header += fields["magic"]
    header.append(fields["format_version"] & 0xFF)
    header.append(fields["abi_version"] & 0xFF)
    header.append(fields["flags"] & 0xFF)
    header.append(fields["board"] & 0xFF)
    header += (fields["header_size"] & 0xFFFF).to_bytes(2, "little")
    header.append(fields["segment_count"] & 0xFF)
    header.append(fields["total_segment_pages"] & 0xFF)
    header += (fields["image_size"] & 0xFFFF).to_bytes(2, "little")
    header += (fields["bss_size"] & 0xFFFF).to_bytes(2, "little")
    header += (fields["entry_offset"] & 0xFFFF).to_bytes(2, "little")
    header += (fields["stack_size"] & 0xFFFF).to_bytes(2, "little")
    header += (fields["segment_table_offset"] & U32_MAX).to_bytes(4, "little")
    header += (fields["primary_payload_offset"] & U32_MAX).to_bytes(4,
                                                                    "little")
    header += (fields["file_size"] & U32_MAX).to_bytes(4, "little")
    # Phase 2: Append zone/stack tail, then require the complete header width.
    header += bytes(fields["zones"])
    header += (fields["stack_top"] & 0xFFFF).to_bytes(2, "little")
    header += (fields["reserved"] & 0xFFFF).to_bytes(2, "little")
    assert len(header) == MK2_HEADER_SIZE
    return bytes(header)


def build_segment_row(row):
    """Return a 16-byte little-endian row from borrowed row fields.

    Requires id,kind,image_size,bss_size,zone,flags,payload_offset,link_base,
    reserved; masks each integer to its wire width without semantic validation.
    Missing keys raise KeyError; no caller state or file is changed."""
    data = bytearray()
    data.append(row["id"] & 0xFF)
    data.append(row["kind"] & 0xFF)
    data += (row["image_size"] & 0xFFFF).to_bytes(2, "little")
    data += (row["bss_size"] & 0xFFFF).to_bytes(2, "little")
    data.append(row["zone"] & 0xFF)
    data.append(row["flags"] & 0xFF)
    data += (row["payload_offset"] & U32_MAX).to_bytes(4, "little")
    data += (row["link_base"] & 0xFFFF).to_bytes(2, "little")
    data += (row["reserved"] & 0xFFFF).to_bytes(2, "little")
    return bytes(data)


def base_fields_mk2():
    """Return a fresh minimal native-header field dictionary.

    Geometry describes a four-byte image and four-byte BSS, no rows/zones, and
    a 16-byte stack ending at E000h; this does not return actual payload bytes."""
    return {
        "magic": MAGIC,
        "format_version": MK2_FORMAT_VERSION,
        "abi_version": MK2_ABI_VERSION,
        "flags": FLAGS_NONE,
        "board": BOARDS["mk2"],
        "header_size": MK2_HEADER_SIZE,
        "segment_count": 0,
        "total_segment_pages": 0,
        "image_size": 4,
        "bss_size": 4,
        "entry_offset": 0,
        "stack_size": 16,
        "segment_table_offset": MK2_HEADER_SIZE + 4,
        "primary_payload_offset": MK2_HEADER_SIZE,
        "file_size": MK2_HEADER_SIZE + 4,
        "zones": (0, 0, 0, 0),
        "stack_top": STACK_TOP,
        "reserved": 0,
    }


def base_segment_row_mk2():
    """Return a fresh one-byte unbound DATA row with zero payload offset.

    The caller must assign a real nonoverlapping file offset before validation."""
    return {
        "id": 1,
        "kind": KIND_DATA,
        "image_size": 1,
        "bss_size": 0,
        "zone": 0,
        "flags": 0,
        "payload_offset": 0,
        "link_base": 0,
        "reserved": 0,
    }


def parse_header(data, board=None):
    """Return native header fields decoded from borrowed data bytes.

    board must be None or mk2; unknown values raise EXE_EXEC_ERR_BOARD. Fewer
    than 40 bytes raise EXE_EXEC_ERR_FILESIZE before indexing. Other header
    values are decoded without validation. Inputs are unchanged."""
    require_board(board)
    if len(data) < MK2_HEADER_SIZE:
        raise ExeError("EXE_EXEC_ERR_FILESIZE",
                       "file is %d bytes, shorter than the %d-byte header"
                       % (len(data), MK2_HEADER_SIZE))
    fields = parse_header_prefix(data)
    fields["stack_top"] = data[36] | (data[37] << 8)
    fields["reserved"] = data[38] | (data[39] << 8)
    return fields


def parse_header_prefix(data):
    """Return fields from the first 36 bytes, decoding integers little-endian.

    The caller supplies a complete header (parse_header checks length). Short
    inputs can raise IndexError or yield shortened slice-derived fields. No
    identity/geometry validation or mutation occurs here."""
    return {
        "magic": bytes(data[0:4]),
        "format_version": data[4],
        "abi_version": data[5],
        "flags": data[6],
        "board": data[7],
        "header_size": data[8] | (data[9] << 8),
        "segment_count": data[10],
        "total_segment_pages": data[11],
        "image_size": data[12] | (data[13] << 8),
        "bss_size": data[14] | (data[15] << 8),
        "entry_offset": data[16] | (data[17] << 8),
        "stack_size": data[18] | (data[19] << 8),
        "segment_table_offset": int.from_bytes(data[20:24], "little"),
        "primary_payload_offset": int.from_bytes(data[24:28], "little"),
        "file_size": int.from_bytes(data[28:32], "little"),
        "zones": tuple(data[32:36]),
    }


def parse_segment_row(data, offset=0):
    """Decode one 16-byte little-endian segment row at byte offset (default 0).

    data is borrowed and unchanged. Raise ExeError(EXE_EXEC_ERR_SEG_TABLE) for
    a truncated slice. Values are not semantically validated; return a new dict.
    Offset uses ordinary Python slicing, so callers provide a nonnegative index."""
    raw = data[offset:offset + SEGMENT_ENTRY_SIZE]
    if len(raw) < SEGMENT_ENTRY_SIZE:
        raise ExeError("EXE_EXEC_ERR_SEG_TABLE",
                       "segment table is truncated")
    return {
        "id": raw[0],
        "kind": raw[1],
        "image_size": raw[2] | (raw[3] << 8),
        "bss_size": raw[4] | (raw[5] << 8),
        "zone": raw[6],
        "flags": raw[7],
        "payload_offset": int.from_bytes(raw[8:12], "little"),
        "link_base": raw[12] | (raw[13] << 8),
        "reserved": raw[14] | (raw[15] << 8),
    }


def require_board(board):
    """Return None for board None/mk2; otherwise raise EXE_EXEC_ERR_BOARD."""
    if board not in (None, "mk2"):
        raise ExeError("EXE_EXEC_ERR_BOARD", "unknown board %r" % board)


def validate_fields(fields, file_size, board=None):
    """Return the first native header violation name, or None when admitted.

    fields is a borrowed decoded mapping; file_size is actual byte length.
    board None/mk2 selects the same native checks; another value raises ExeError.
    No field mutation; missing keys/type mismatches propagate ordinary errors."""
    require_board(board)
    return _validate_fields_mk2(fields, file_size)


def overlap(a, a_size, b, b_size):
    """Return whether nonempty half-open extents [a,a+a_size),[b,b+b_size) meet.

    Inputs are caller-validated integer offsets/sizes; no overflow or sign check."""
    return bool(a_size and b_size and a < b + b_size and b < a + a_size)


def _validate_fields_mk2(fields, file_size):
    """Return the target-ordered first header refusal, or None.

    Args:
        fields: Borrowed complete decoded native header mapping.
        file_size: Actual container size in bytes.
    Returns:
        str or None: EXE_EXEC_ERR_* key; does not raise ExeError itself.
    Invariants:
        File offsets are unsigned 32-bit wire values; stack/entry addresses are
        logical bytes. Primary starts at 0100h. A zone is a whole 8-KiB page run.
    Algorithm:
        Check identity, basic sizes and counts first to preserve refusal order.
        Validate table/primary file extents and disjointness before logical stack,
        image/BSS and zone checks. Refuse stack-zone overlap before entry-zone
        overlap. No dictionary mutation, allocation ownership or cleanup occurs.

    This assumes decoded wire ranges; it is not a general arbitrary-int sanitizer."""
    # Phase 1: Preserve target identity/basic-header refusal order.
    if fields["magic"] != MAGIC:
        return "EXE_EXEC_ERR_MAGIC"
    if fields["format_version"] != MK2_FORMAT_VERSION:
        return "EXE_EXEC_ERR_FORMAT"
    if fields["abi_version"] != MK2_ABI_VERSION:
        return "EXE_EXEC_ERR_ABI"
    if fields["flags"] != FLAGS_NONE:
        return "EXE_EXEC_ERR_FLAGS"
    if fields["board"] != BOARDS["mk2"]:
        return "EXE_EXEC_ERR_BOARD"
    if fields["header_size"] != MK2_HEADER_SIZE or fields["reserved"] != 0:
        return "EXE_EXEC_ERR_HEADER"
    if fields["image_size"] == 0:
        return "EXE_EXEC_ERR_IMAGE"
    if file_size != fields["file_size"]:
        return "EXE_EXEC_ERR_FILESIZE"
    if fields["entry_offset"] >= fields["image_size"]:
        return "EXE_EXEC_ERR_ENTRY"
    if fields["stack_size"] < MIN_STACK_SIZE:
        return "EXE_EXEC_ERR_STACK"
    if (fields["segment_count"] > MAX_SEGMENTS or
            fields["total_segment_pages"] > MAX_SEGMENT_PAGES):
        return "EXE_EXEC_ERR_SEG_SLOTS"
    # Phase 2: Establish bounded, disjoint file metadata and primary extents.
    table = fields["segment_table_offset"]
    table_size = fields["segment_count"] * SEGMENT_ENTRY_SIZE
    if table + table_size > U32_MAX or table + table_size > file_size:
        return "EXE_EXEC_ERR_SEG_TABLE"
    primary = fields["primary_payload_offset"]
    payload_end = primary + fields["image_size"]
    if (payload_end > U32_MAX or payload_end > file_size or
            primary < MK2_HEADER_SIZE):
        return "EXE_EXEC_ERR_FILESIZE"
    if (overlap(table, table_size, 0, MK2_HEADER_SIZE) or
            overlap(table, table_size, primary, fields["image_size"])):
        return "EXE_EXEC_ERR_SEG_TABLE"
    # Phase 3: Check permanent image/BSS against logical stack ownership.
    top, size = fields["stack_top"], fields["stack_size"]
    if top > STACK_TOP:
        return "EXE_EXEC_ERR_STACK"
    if size > top or top - size < LOAD_BASE:
        return "EXE_EXEC_ERR_COLLISION"
    stack_base = top - size
    if LOAD_BASE + fields["image_size"] > stack_base:
        return "EXE_EXEC_ERR_IMAGE_END"
    if LOAD_BASE + fields["image_size"] + fields["bss_size"] > stack_base:
        return "EXE_EXEC_ERR_BSS_END"
    # Phase 4: Refuse reserved/overlapping zones and hidden stack/entry pages.
    pages = zone_pages(fields["zones"])
    if pages is None:
        return "EXE_EXEC_ERR_ZONE"
    for page in range(stack_base >> 13, ((top - 1) >> 13) + 1):
        if pages & (1 << page):
            return "EXE_EXEC_ERR_ZONE"
    if pages & (1 << ((LOAD_BASE + fields["entry_offset"]) >> 13)):
        return "EXE_EXEC_ERR_ENTRY"
    return None


def validate_segments_mk2(fields, rows):
    """Return (first refusal,row_index), or (None,None) for admitted rows.

    Args:
        fields: Borrowed header already accepted by validate_fields.
        rows: Borrowed decoded rows in table order, matching header row count.
    Returns:
        tuple: EXE_EXEC_ERR_* and zero-based index; total-page mismatch has None index.
    Invariants:
        IDs ascend from 1; each payload is nonempty; image+BSS <= FFFFh.
        Header/table/primary/prior payload extents cannot overlap. CODE requires
        a CODE zone; unbound DATA has zero zone/base; bound rows fit their zone.
    Algorithm:
        Validate each row's identity/extent before comparing already-owned file
        spans. Then validate zone binding and link base before accumulating rounded
        8-KiB pages. Compare total only after every row passes. Inputs stay unchanged;
        ordinary missing-key/type errors propagate rather than becoming refusals."""
    # Phase 1: Check each row identity and nonempty bounded payload.
    total = 0
    for index, row in enumerate(rows):
        size = row["image_size"] + row["bss_size"]
        start = row["payload_offset"]
        end = start + row["image_size"]
        if row["id"] != index + 1:
            return "EXE_EXEC_ERR_SEGMENT", index
        if row["kind"] not in (KIND_CODE, KIND_DATA):
            return "EXE_EXEC_ERR_SEG_KIND", index
        if (row["image_size"] == 0 or row["flags"] or row["reserved"] or
                size > SEG_MAX_BYTES or end > U32_MAX or
                end > fields["file_size"]):
            return "EXE_EXEC_ERR_SEGMENT", index
        # Phase 2: Compare against metadata, primary and previously owned payloads.
        own = [(0, MK2_HEADER_SIZE),
               (fields["segment_table_offset"],
                fields["segment_count"] * SEGMENT_ENTRY_SIZE),
               (fields["primary_payload_offset"], fields["image_size"])]
        own += [(other["payload_offset"], other["image_size"])
                for other in rows[:index]]
        if any(overlap(start, row["image_size"], at, length)
               for at, length in own):
            return "EXE_EXEC_ERR_SEGMENT", index
        # Phase 3: Bind type/base/size to a zone or admit an unbound DATA blob.
        if row["zone"] == 0:
            if row["kind"] != KIND_DATA or row["link_base"] != 0:
                return "EXE_EXEC_ERR_SEGMENT", index
        else:
            if row["zone"] > ZONES_MAX:
                return "EXE_EXEC_ERR_ZONE", index
            byte = fields["zones"][row["zone"] - 1]
            want = ZONE_USE_CODE if row["kind"] == KIND_CODE else \
                ZONE_USE_DATA
            if byte >> 6 != want:
                return "EXE_EXEC_ERR_ZONE", index
            if (row["link_base"] != (byte & 7) * SEG_SLOT_SIZE or
                    size > ((byte >> 3) & 7) * SEG_SLOT_SIZE):
                return "EXE_EXEC_ERR_SEGMENT", index
        total += segment_slots(row["image_size"], row["bss_size"])
    # Phase 4: Compare aggregate rounded pages only after every row passes.
    if total != fields["total_segment_pages"]:
        return "EXE_EXEC_ERR_SEG_SLOTS", None
    return None, None


def zone_byte(first, pages, use=ZONE_USE_DATA):
    """Return first|(pages<<3)|(use<<6), without range checks or masking.

    Arguments are caller-validated logical page start/count and zone-use integer;
    use defaults to DATA. Serialization/admission validates the encoded byte."""
    return first | (pages << 3) | (use << 6)


def zone_text(byte):
    """Return '-' for byte zero, otherwise first+count/use diagnostic text.

    Decode low 3 bits/start, next 3/count and high use bits; unknown use prints '?'."""
    if byte == 0:
        return "-"
    return "%d+%d/%s" % (byte & 7, (byte >> 3) & 7,
                         {ZONE_USE_DATA: "data",
                          ZONE_USE_CODE: "code"}.get(byte >> 6, "?"))


def zone_pages(zones):
    """Return covered logical-page bitmask, or None for an invalid/overlapping zone.

    Args:
        zones: Borrowed sequence of encoded zone integers; zero entries are unused.
    Returns:
        int or None: Bits 1..6 for valid DATA/CODE runs, 0 for no active zones.
    Algorithm:
        Decode start/count/use in sequence order, rejecting empty or out-of-range
        runs before building their masks. Reject overlap against the cumulative
        mask, then merge. Inputs are unchanged; sequence length is not checked here.
        No files/resources or cleanup paths are involved."""
    # Phase 1: Start an empty mask; zero bytes carry no zone.
    used = 0
    for byte in zones:
        if byte == 0:
            continue
        first, count, use = byte & 7, (byte >> 3) & 7, byte >> 6
        if (use not in (ZONE_USE_DATA, ZONE_USE_CODE) or first == 0 or
                count == 0 or first + count > ZONE_PAGES + 1):
            return None
        # Phase 2: Merge only valid, nonoverlapping logical-page runs.
        bits = ((1 << count) - 1) << first
        if used & bits:
            return None
        used |= bits
    return used


def zone_label(zone):
    """Return id/name/page-run/inclusive-address text for a manifest zone dict.

    Requires id,name,first,pages; address units are bytes at 8192 bytes per page."""
    first, count = zone["first"], zone["pages"]
    pages = ("page %d" % first if count == 1 else
             "pages %d-%d" % (first, first + count - 1))
    return "zone %d '%s' (%s, %04Xh-%04Xh)" % (
        zone["id"], zone["name"], pages, first * SEG_SLOT_SIZE,
        (first + count) * SEG_SLOT_SIZE - 1)


def zone_hit(zones, start, end):
    """Return the first borrowed manifest zone meeting half-open [start,end), or None.

    zones None is empty; start/end are logical byte addresses. Inputs are unchanged."""
    for zone in zones or ():
        low = zone["first"] * SEG_SLOT_SIZE
        high = (zone["first"] + zone["pages"]) * SEG_SLOT_SIZE
        if start < high and low < end:
            return zone
    return None


def parse_zones(text):
    """Parse ZONES name=FIRST+COUNT[/code|/data]:... into fresh manifest rows.

    Args:
        text: Optional declaration string; empty/None yields an empty list.
    Returns:
        list[dict]: IDs 1..N in declaration order, with name,first,pages,use.
    Raises:
        ExeError: EXE_EXEC_ERR_ZONE for more than four rows, malformed/duplicate
            names, invalid page runs or overlapping zones.

    Names are lowercase C identifiers of at most eight characters. Runs occupy
    logical pages 1..6; omitted use means DATA. Empty colon items are ignored.
    Stack/entry placement is checked elsewhere; no files or inputs are modified."""
    zones = []
    items = [item for item in text.split(":") if item] if text else []
    if len(items) > ZONES_MAX:
        raise ExeError("EXE_EXEC_ERR_ZONE",
                       "ZONES=%s: %d zones, at most %d"
                       % (text, len(items), ZONES_MAX))
    for item in items:
        match = re.fullmatch(r"([a-z_][a-z0-9_]{0,7})=(\d+)\+(\d+)"
                             r"(?:/(code|data))?", item)
        if not match:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "ZONES item %r is not name=FIRST+COUNT[/code|"
                           "/data] (a lower case C name of at most 8 "
                           "characters)" % item)
        name, first, count = (match.group(1), int(match.group(2)),
                              int(match.group(3)))
        if any(zone["name"] == name for zone in zones):
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "ZONES names zone '%s' twice" % name)
        if not 1 <= first <= ZONE_PAGES or count < 1:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "ZONES item %r: FIRST is a page 1-6 and COUNT "
                           "at least 1" % item)
        if first + count > ZONE_PAGES + 1:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "ZONES item %r reaches page 7 (E000h-FFFFh), "
                           "which is common: a zone lies in pages 1-6"
                           % item)
        zone = {"id": len(zones) + 1, "name": name, "first": first,
                "pages": count, "use": match.group(4) or "data"}
        other = zone_hit(zones, first * SEG_SLOT_SIZE,
                         (first + count) * SEG_SLOT_SIZE)
        if other is not None:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "%s overlaps %s" % (zone_label(zone),
                                               zone_label(other)))
        zones.append(zone)
    return zones


def parse_segments(overlays, datasegs, zones, blobs=0):
    """Parse OVERLAYS/DATASEGS declarations into ordered placement segment rows.

    Args:
        overlays: Optional colon-separated name@zone CODE declarations.
        datasegs: Optional name@zone declarations; CODE zones produce data-only CODE.
        zones: Borrowed parsed zone rows, indexed by name.
        blobs: Number of later unbound DATA rows for the eight-row limit, default 0.
    Returns:
        list[dict]: New rows with id,name,kind,zone,base,width,data_only. Blob rows
            are counted only; this routine does not append them.
    Raises:
        ExeError: Bad/reserved/duplicate segment names, missing/incompatible zones
            or combined row count over eight.
    Algorithm:
        Parse options in declaration order and bind names to declared zones.
        Partition ordinary CODE, data-only CODE and DATA while preserving order
        within each partition. Assign IDs only after partitioning, then check blob
        capacity. No input mutation or file publication occurs."""
    # Phase 1: Parse and bind declarations before assigning container IDs.
    parsed = []
    by_name = {zone["name"]: zone for zone in zones or ()}
    for option, text in (("OVERLAYS", overlays), ("DATASEGS", datasegs)):
        for item in [i for i in text.split(":") if i] if text else []:
            match = re.fullmatch(r"([a-z_][a-z0-9_]{0,7})@([a-z_][a-z0-9_]"
                                 r"{0,7})", item)
            if not match:
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s item %r is not name@zone (lower case C "
                               "names of at most 8 characters)"
                               % (option, item))
            name, zname = match.group(1), match.group(2)
            if name == "permanent" or any(s["name"] == name
                                          for s in parsed):
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s names segment '%s' twice or a reserved "
                               "name" % (option, name))
            zone = by_name.get(zname)
            if zone is None:
                raise ExeError("EXE_EXEC_ERR_ZONE",
                               "%s item %r names no zone of ZONES=%s"
                               % (option, item,
                                  ":".join(by_name) or "(none)"))
            if option == "OVERLAYS" and zone["use"] != "code":
                raise ExeError("EXE_EXEC_ERR_ZONE",
                               "%s item %r: %s is a %s zone; %s takes a "
                               "zone declared /code"
                               % (option, item, zone_label(zone),
                                  zone["use"].upper(), option))
            data_only = option == "DATASEGS" and zone["use"] == "code"
            parsed.append({"name": name,
                           "kind": "DATA" if option == "DATASEGS" and
                           not data_only else "CODE",
                           "zone": zone["id"],
                           "base": zone["first"] * SEG_SLOT_SIZE,
                           "width": zone["pages"] * SEG_SLOT_SIZE,
                           "data_only": data_only})
    # Phase 2: Partition CODE/data-only/DATA while retaining each declaration order.
    out = [s for s in parsed if s["kind"] == "CODE" and not s["data_only"]]
    out += [s for s in parsed if s["data_only"]]
    out += [s for s in parsed if s["kind"] == "DATA"]
    for index, segment in enumerate(out):
        segment["id"] = index + 1
    # Phase 3: Include later blob rows in the final table-capacity check.
    if len(out) + blobs > MAX_SEGMENTS:
        raise ExeError("EXE_EXEC_ERR_SEG_SLOTS",
                       "%d segments and %d BLOBS rows exceed the %d-row "
                       "table" % (len(out), blobs, MAX_SEGMENTS))
    return out


def check_stack(zones, stack_top, stack_size):
    """Validate the half-open logical stack span; return None on acceptance.

    zones is a borrowed manifest list. stack_top is exclusive, at most E000h
    and above 0100h; stack_size is at least two bytes and must stay above 0100h.
    Raise ExeError for bad top/size or any zone overlap. No caller state changes."""
    if not LOAD_BASE < stack_top <= STACK_TOP:
        raise ExeError("EXE_EXEC_ERR_STACK",
                       "stack top %04Xh is not in 0101h-E000h" % stack_top)
    if stack_size < MIN_STACK_SIZE or stack_top - stack_size < LOAD_BASE:
        raise ExeError("EXE_EXEC_ERR_COLLISION",
                       "a %d-byte stack below %04Xh does not fit above "
                       "0100h" % (stack_size, stack_top))
    zone = zone_hit(zones, stack_top - stack_size, stack_top)
    if zone is not None:
        raise ExeError("EXE_EXEC_ERR_ZONE",
                       "%s holds stack bytes (%d-byte stack, %04Xh-%04Xh)"
                       % (zone_label(zone), stack_size,
                          stack_top - stack_size, stack_top - 1))


def zones_header(zones, segments=()):
    """Return generated zones.h text for borrowed zone and segment rows.

    Rows supply names/ids; zones also supply page start/count/use. Emit constants
    in input order, byte-address bases/sizes and uppercase names. No validation
    or file writes; segments defaults to empty. See docs/sdk.md#71-zones."""
    lines = ["/* The program's zones and segments, from its ZONES=, "
             "OVERLAYS= and",
             " * DATASEGS= options (docs/sdk.md section 7.1): ZONE_<NAME> "
             "is the",
             " * zone's id, ZONE_<NAME>_BASE its address, ZONE_<NAME>_SIZE "
             "its bytes,",
             " * ZONE_<NAME>_USE its use; SEG_<NAME> is a segment's id. */",
             "", "#ifndef KOS_ZONES_H", "#define KOS_ZONES_H", "",
             "#define %-24s %du" % ("ZONE_USE_DATA", ZONE_USE_DATA),
             "#define %-24s %du" % ("ZONE_USE_CODE", ZONE_USE_CODE), ""]
    for zone in zones:
        name = "ZONE_" + zone["name"].upper()
        lines += ["#define %-24s %du" % (name, zone["id"]),
                  "#define %-24s 0x%04Xu" % (name + "_BASE",
                                             zone["first"] * SEG_SLOT_SIZE),
                  "#define %-24s 0x%04Xu" % (name + "_SIZE",
                                             zone["pages"] * SEG_SLOT_SIZE),
                  "#define %-24s ZONE_USE_%s" % (name + "_USE",
                                                 zone["use"].upper())]
    if segments:
        lines.append("")
    for segment in segments:
        lines.append("#define %-24s %du" % ("SEG_" + segment["name"].upper(),
                                            segment["id"]))
    lines += ["", "#endif", ""]
    return "\n".join(lines)


def write_if_changed(path, content):
    """Write content text to path only if it differs; return whether written.

    Create parent directories as needed. Reading/writing OSError propagates;
    a failed write may truncate existing contents. No atomic replace/rollback.
    An unchanged file is left untouched to avoid dependent rebuilds."""
    out = Path(path)
    if out.is_file() and out.read_text() == content:
        return False
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(content)
    return True


def write_zones_header(text, path, overlays="", datasegs=""):
    """Parse text ZONES plus overlays/datasegs and write path only if changed.

    Optional declarations default empty. Return None; ExeError from parsing and
    filesystem errors propagate. Directory creation/publication is write_if_changed's."""
    zones = parse_zones(text)
    write_if_changed(path, zones_header(
        zones, parse_segments(overlays, datasegs, zones)))


def check_zone_link(zones, symbols, mem, segment_areas, segment_ranges,
                    scratch, stack_size, stack_top=STACK_TOP):
    """Refuse primary areas/bytes, scratch or stack occupying declared zone pages.

    Args:
        zones: Borrowed manifest zone list; empty skips all checks.
        symbols: Borrowed map name/address/size dictionary.
        mem: Borrowed linked-byte address mapping.
        segment_areas: Names excluded from primary-area checks.
        segment_ranges: (logical byte start,length) spans excluded from byte checks.
        scratch: Optional symbol/size dict; a missing symbol is checked elsewhere.
        stack_size: Stack byte count.
        stack_top: Exclusive logical stack top, default E000h.
    Returns:
        None.
    Raises:
        ExeError: First offending area (sorted name), byte (sorted address), scratch
            or stack span, in that order.

    No inputs are changed and no files are accessed; basic geometry is caller-owned."""
    if not zones:
        return
    for key in sorted(symbols):
        if not key.startswith("l__") or not symbols[key]:
            continue
        area = key[2:]
        if area in segment_areas or ("s_" + area) not in symbols:
            continue
        start = symbols["s_" + area]
        zone = zone_hit(zones, start, start + symbols[key])
        if zone is not None:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "%s holds area %s (%04Xh-%04Xh): a zone page "
                           "carries no linked byte"
                           % (zone_label(zone), area, start,
                              start + symbols[key] - 1))
    for addr in sorted(mem):
        if any(low <= addr < low + length for low, length in segment_ranges):
            continue
        zone = zone_hit(zones, addr, addr + 1)
        if zone is not None:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "%s holds linked content at %04Xh"
                           % (zone_label(zone), addr))
    address = symbols.get(scratch["symbol"]) if scratch else None
    if address is not None:
        zone = zone_hit(zones, address, address + scratch["size"])
        if zone is not None:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "%s holds the syscall scratch %s at %04Xh"
                           % (zone_label(zone), scratch["symbol"], address))
    zone = zone_hit(zones, stack_top - stack_size, stack_top)
    if zone is not None:
        raise ExeError("EXE_EXEC_ERR_ZONE",
                       "%s holds stack bytes (%d-byte stack, %04Xh-%04Xh)"
                       % (zone_label(zone), stack_size,
                          stack_top - stack_size, stack_top - 1))


def initialized_symbols(symbols, limit=4):
    """Return diagnostic names inside the linked initialized-writable area.

    symbols is a borrowed map dictionary. limit (default 4) bounds underscore
    names selected after lexical sorting; a final '(+N more)' counts all other
    inside symbols. Missing/empty area gives an empty list. No mutation. Native
    startup does not copy _INITIALIZER into _INITIALIZED; pack refuses either."""
    names = []
    start = symbols.get("s__INITIALIZED")
    length = symbols.get("l__INITIALIZED", 0)
    if start is not None and length:
        inside = sorted(name for name, address in symbols.items()
                        if start <= address < start + length)
        names = [name for name in inside if name.startswith("_")][:limit]
        if len(inside) > len(names):
            names.append("(+%d more)" % (len(inside) - len(names)))
    return names


def geometry(fields):
    """Return primary/entry/stack logical-byte geometry from borrowed header fields.

    No validation; stack_top defaults to E000h when absent, entry adds 0100h."""
    top = fields.get("stack_top", STACK_TOP)
    return {
        "image_size": fields["image_size"],
        "bss_size": fields["bss_size"],
        "entry": LOAD_BASE + fields["entry_offset"],
        "stack_size": fields["stack_size"],
        "stack_base": top - fields["stack_size"],
        "stack_top": top,
    }


def validate_image(data, board=None):
    """Validate borrowed complete native bytes and return (fields,geometry).

    board None/mk2 accepts the same native format; other values raise ExeError.
    fields is new and includes parsed rows. ExeError carries the first target
    header/row refusal; inputs remain unchanged. No payload decoding or file I/O.
    Algorithm:
        Require a supported board and complete header before decoding/checking it.
        Only after header extents pass, parse rows in table order and check their
        pairwise ownership/page totals. Attach rows and derive geometry on success;
        failures abandon local metadata without external effects."""
    # Phase 1: Decode and admit header before trusting its table geometry.
    require_board(board)
    target = "mk2"
    fields = parse_header(data, target)
    code = validate_fields(fields, len(data), target)
    if code is not None:
        raise ExeError(code, "%s (file %d bytes)" % (code, len(data)))
    # Phase 2: Decode and validate ordered rows and their aggregate page count.
    rows = [parse_segment_row(data, fields["segment_table_offset"] +
                              index * SEGMENT_ENTRY_SIZE)
            for index in range(fields["segment_count"])]
    code, index = validate_segments_mk2(fields, rows)
    if code is not None:
        raise ExeError(code, "%s (%s)" % (
            code, "page total" if index is None
            else "segment %d" % (index + 1)))
    # Phase 3: Publish parsed metadata only after complete admission.
    fields["rows"] = rows
    return fields, geometry(fields)


def reported_name(code):
    """Return code unchanged for an EXE_ prefix, otherwise str(code).

    code must support startswith; non-string objects can raise AttributeError."""
    return code if code.startswith("EXE_") else str(code)


# --- manifest handling -----------------------------------------------------

def _non_negative_int(value):
    """Return true only for an int >=0 that is not bool."""
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def load_manifest(path, board="mk2"):
    """Read path JSON and return the native exe-v2 manifest after shape checks.

    board defaults mk2 and permits None. Reads one file; writes none. ExeError
    wraps read/JSON errors and rejects unknown/missing keys, nonnegative-integer
    geometry, invalid scratch, segment/zone shapes and stack_top type. Scratch
    size accepts positive bool because its check uses isinstance(int). Zone page
    relationships and complete linked geometry are deferred to pack. Returned
    JSON containers are newly owned by the caller; name/input/map/entry types
    are not fully validated here."""
    require_board(board)
    try:
        manifest = json.loads(Path(path).read_text())
    except OSError as exc:
        raise ExeError("EXE_EXEC_ERR_ARG", "cannot read manifest: %s" % exc)
    except ValueError as exc:
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "manifest is not valid JSON: %s" % exc)
    if not isinstance(manifest, dict):
        raise ExeError("EXE_EXEC_ERR_ARG", "manifest must be an object")
    unknown = set(manifest) - MANIFEST_KEYS
    if unknown:
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "unknown manifest keys: %s" % ", ".join(sorted(unknown)))
    if manifest.get("format") != "exe-v2":
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "manifest format must be 'exe-v2'")
    for key in ("name", "input", "map", "entry", "entry_offset",
                "image_size", "bss_size", "stack_size"):
        if key not in manifest:
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "manifest is missing '%s'" % key)
    for key in ("entry_offset", "image_size", "bss_size", "stack_size"):
        if not _non_negative_int(manifest[key]):
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "manifest '%s' must be a non-negative integer" % key)
    scratch = manifest.get("scratch")
    if scratch is not None:
        if (not isinstance(scratch, dict) or "symbol" not in scratch
                or "size" not in scratch
                or not isinstance(scratch["size"], int)
                or scratch["size"] <= 0):
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "manifest 'scratch' must be {symbol, size>0}")
    _validate_mk2_segment_manifest(manifest.get("segments"))
    top = manifest.get("stack_top", STACK_TOP)
    if not _non_negative_int(top):
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "manifest 'stack_top' must be a non-negative "
                       "integer")
    _validate_zone_manifest(manifest.get("zones"))
    return manifest


def _validate_mk2_segment_manifest(segments):
    """Validate borrowed optional segment declarations without changing them.

    Return None; None means no rows. Raise ExeError for non-list, more than eight
    rows, bad/unknown keys, nonsequential IDs or incompatible CODE/DATA shapes.
    Algorithm:
        Check collection size before rows. Validate identity/kind first, then
        choose linked area/BSS/zone admission or unbound payload/BSS admission.
        Linked sizes are supplied later by the map; blob size/content is checked
        after reading its file. Failure leaves the input unchanged."""
    # Phase 1: Admit collection type/count before inspecting rows.
    if segments is None:
        return
    if not isinstance(segments, list):
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "manifest 'segments' must be a list")
    if len(segments) > MAX_SEGMENTS:
        raise ExeError("EXE_EXEC_ERR_SEG_SLOTS",
                       "%d segments exceed the %d-row table"
                       % (len(segments), MAX_SEGMENTS))
    # Phase 2: Validate schema/identity before choosing linked versus blob shape.
    for index, segment in enumerate(segments):
        label = "segment %d" % (index + 1)
        if not isinstance(segment, dict):
            raise ExeError("EXE_EXEC_ERR_ARG", "%s must be an object" % label)
        unknown = set(segment) - MK2_SEGMENT_MANIFEST_KEYS
        if unknown:
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "unknown %s keys: %s"
                           % (label, ", ".join(sorted(unknown))))
        if segment.get("id") != index + 1:
            raise ExeError("EXE_EXEC_ERR_SEGMENT",
                           "%s declares id %r; ids are 1..N in list order"
                           % (label, segment.get("id")))
        kind = segment.get("kind")
        if kind not in ("CODE", "DATA"):
            raise ExeError("EXE_EXEC_ERR_SEG_KIND",
                           "%s kind %r: a Zephyr-80 Mk2 row is CODE or DATA"
                           "%s" % (label, kind,
                                   "; FAR_CODE is the Zephyr-80 far layout "
                                   "(declare OVERLAYS=)"
                                   if kind == "FAR_CODE" else ""))
        # Phase 3: Require linked area/zone metadata or unbound payload/BSS inputs.
        if "area" in segment or kind == "CODE":
            for key in ("area", "bss_area"):
                if not isinstance(segment.get(key), str) or not segment[key]:
                    raise ExeError("EXE_EXEC_ERR_ARG",
                                   "%s kind %s needs its linked '%s'"
                                   % (label, kind, key))
            if not _non_negative_int(segment.get("zone")) or \
                    not 1 <= segment["zone"] <= ZONES_MAX:
                raise ExeError("EXE_EXEC_ERR_ZONE",
                               "%s needs the 'zone' id 1-4 it is linked "
                               "in" % label)
            if "input" in segment or "bss_size" in segment:
                raise ExeError("EXE_EXEC_ERR_ARG",
                               "%s: a linked row takes 'area'/'bss_area'; "
                               "the map supplies its sizes" % label)
        else:
            if not isinstance(segment.get("input"), str) or \
                    not segment["input"]:
                raise ExeError("EXE_EXEC_ERR_ARG",
                               "%s kind DATA needs 'input' (a payload "
                               "file) or a linked 'area'" % label)
            if not _non_negative_int(segment.get("bss_size")):
                raise ExeError("EXE_EXEC_ERR_ARG",
                               "%s needs a non-negative 'bss_size'" % label)
            if segment.get("zone", 0) != 0 or "bss_area" in segment:
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s: a blob is bound to no zone" % label)


def _validate_zone_manifest(zones):
    """Validate optional manifest zone shapes and byte encodability.

    zones is None or a borrowed list of at most four dicts. Return None or raise
    ExeError for missing/unknown keys, nonsequential ID, malformed name, unknown
    use or first/pages outside integer 0..7. Duplicate names, empty/overlapping
    runs and reserved pages are not checked here.
    Algorithm:
        Check collection type/count, then row schema/identity, name/use and numeric
        fields in order. Defer actual page geometry to zone_pages during pack.
        No input mutation, file access or cleanup occurs."""
    # Phase 1: Admit optional collection and count without mutating it.
    if zones is None:
        return
    if not isinstance(zones, list):
        raise ExeError("EXE_EXEC_ERR_ARG", "manifest 'zones' must be a list")
    if len(zones) > ZONES_MAX:
        raise ExeError("EXE_EXEC_ERR_ZONE",
                       "%d zones exceed the %d zone ids"
                       % (len(zones), ZONES_MAX))
    # Phase 2: Require schema, ordered identity and encodable name/use.
    for index, zone in enumerate(zones):
        label = "zone %d" % (index + 1)
        if not isinstance(zone, dict):
            raise ExeError("EXE_EXEC_ERR_ARG", "%s must be an object" % label)
        unknown = set(zone) - ZONE_MANIFEST_KEYS
        if unknown:
            raise ExeError("EXE_EXEC_ERR_ARG", "unknown %s keys: %s"
                           % (label, ", ".join(sorted(unknown))))
        for key in ("id", "name", "first", "pages", "use"):
            if key not in zone:
                raise ExeError("EXE_EXEC_ERR_ARG",
                               "%s is missing '%s'" % (label, key))
        if zone["id"] != index + 1:
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "%s declares id %r; ids are 1..N in list order"
                           % (label, zone["id"]))
        if (not isinstance(zone["name"], str) or
                not re.fullmatch(r"[a-z_][a-z0-9_]{0,7}", zone["name"])):
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "%s name must be a lower-case C identifier of "
                           "at most 8 characters" % label)
        if zone["use"] not in ZONE_USES:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "%s use %r is not one of %s"
                           % (label, zone["use"], ", ".join(ZONE_USES)))
        # Phase 3: Check numeric fields; actual run geometry is deferred.
        for key in ("first", "pages"):
            if not _non_negative_int(zone[key]) or zone[key] > 7:
                raise ExeError("EXE_EXEC_ERR_ZONE",
                               "%s %s %r is not a page number 1..6"
                               % (label, key, zone[key]))


def zone_bytes(zones):
    """Return four encoded header-zone bytes from borrowed manifest rows.

    None means all zero. Rows need validated id 1..4/use/first/pages; duplicate
    IDs overwrite earlier output positions and ordinary key/index errors propagate."""
    out = [0] * ZONES_MAX
    for zone in zones or ():
        out[zone["id"] - 1] = zone_byte(zone["first"], zone["pages"],
                                        ZONE_USES[zone["use"]])
    return tuple(out)


def _resolve(raw, manifest_path, objdir):
    """Resolve raw path against objdir or the resolved manifest directory.

    Absolute raw paths pass through. A false objdir uses manifest_path's parent;
    return a Path without checking existence or restricting traversal."""
    candidate = Path(raw)
    if candidate.is_absolute():
        return candidate
    base = Path(objdir) if objdir else Path(manifest_path).resolve().parent
    return base / candidate


# --- packing ----------------------------------------------------------------


# --- the Zephyr-80 Mk2 container ---------------------------------------------

def area_streams(mem, symbols, objects=None):
    """Separate linked multi-write bytes into new per-area address dictionaries.

    Args:
        mem: Borrowed address-to-byte-list map from ihx.parse_ihx(multi=True).
        symbols: Borrowed linked s_/l_ area map.
        objects: Optional placed .rel paths in link order; default None.
    Returns:
        dict: Area name (or None for an uncovered byte without objects) to sparse
            logical-address/byte maps. Inputs are unchanged.
    Raises:
        ExeError: Missing area base, writer/value count mismatch or ambiguous
            address ownership without placed objects.
        OSError: A placed object cannot be read.
    Algorithm:
        With objects, accumulate each area's preceding module sizes and use
        per-module written offsets to enumerate writers in link order. Match
        nth IHX value to nth writer at each address; byte counts must agree.
        Without objects, derive map extents and require one value and at most one
        covering area. Uncovered bytes use key None. Errors discard local streams;
        file contexts close promptly and no output file is written."""
    streams = {}
    # Phase 1: Prefer module ownership when linked areas can share addresses.
    if objects:
        import exeplace
        writers = {}
        offset = {}
        for path in objects:
            with open(path, "rb") as handle:
                text = handle.read().decode("latin-1")
            module = exeplace.Module(path, path, text)
            for index, (name, size, flags) in enumerate(module.areas):
                start = offset.get(name, 0)
                offset[name] = start + size
                written = module.images.get(index)
                if not written:
                    continue
                base = symbols.get("s_" + name)
                if base is None:
                    raise ExeError("EXE_EXEC_ERR_ARG",
                                   "%s: area %s has no s_%s in the map"
                                   % (path, name, name))
                for at in written:
                    writers.setdefault(base + start + at, []).append(name)
        # Phase 2: Pair nth recorded byte with nth module writer at each address.
        for addr in sorted(set(mem) | set(writers)):
            values = mem.get(addr, [])
            owners = writers.get(addr, [])
            if len(owners) != len(values):
                raise ExeError(
                    "EXE_EXEC_ERR_ARG",
                    "the link wrote %d byte(s) at %04Xh, the placed "
                    "objects own %d (%s): the streams of overlapping areas "
                    "are separated by their modules"
                    % (len(values), addr, len(owners),
                       ", ".join(owners) or "none"))
            for name, byte in zip(owners, values):
                streams.setdefault(name, {})[addr] = byte
        return streams
    # Alternate path: without objects, permit only unambiguous map ownership.
    extents = [(key[2:], symbols["s_" + key[2:]], length)
               for key, length in symbols.items()
               if key.startswith("l__") and length and
               ("s_" + key[2:]) in symbols]
    for addr, values in sorted(mem.items()):
        covering = [name for name, start, length in extents
                    if start <= addr < start + length]
        if len(values) != 1 or len(covering) > 1:
            raise ExeError(
                "EXE_EXEC_ERR_ARG",
                "linked content at %04Xh: %d byte(s) under area(s) %s; "
                "overlapping areas need the placed objects to name their "
                "owners" % (addr, len(values), ", ".join(covering) or
                            "none"))
        streams.setdefault(covering[0] if covering else None,
                           {})[addr] = values[0]
    return streams


def _check_primary(manifest, symbols, image_size):
    """Validate primary manifest/map agreement; return None or raise ExeError.

    manifest supplies entry/name offset and BSS byte count; symbols supplies
    linked entry, s__DATA and area sizes; image_size is primary bytes from 0100h.
    Entry must agree and lie inside image, BSS must begin at image end and fit
    declared size; initialized writable areas are refused. Inputs stay unchanged."""
    entry_name = manifest["entry"]
    entry_offset = manifest["entry_offset"]
    image_end = LOAD_BASE + image_size
    if entry_offset >= image_size:
        raise ExeError("EXE_EXEC_ERR_ENTRY",
                       "declared entry_offset %d is outside the image"
                       % entry_offset)
    if entry_name not in symbols:
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "map has no entry symbol %s" % entry_name)
    if symbols[entry_name] != LOAD_BASE + entry_offset:
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "entry %s is at %04Xh, declared offset says %04Xh"
                       % (entry_name, symbols[entry_name],
                          LOAD_BASE + entry_offset))
    if symbols.get("s__DATA") != image_end:
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "BSS base s__DATA is %04Xh, expected image end %04Xh"
                       % (symbols.get("s__DATA", -1), image_end))
    if symbols.get("l__DATA", 0) > manifest["bss_size"]:
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "BSS is %d bytes, declared bss_size is %d"
                       % (symbols.get("l__DATA", 0), manifest["bss_size"]))
    if (symbols.get("l__INITIALIZED", 0) != 0
            or symbols.get("l__INITIALIZER", 0) != 0):
        names = initialized_symbols(symbols)
        raise ExeError(
            "EXE_EXEC_ERR_ARG",
            "initialized writable data is not supported by EXE v2%s; a "
            "program holds `const` tables and zeroed objects only, and "
            "initializes writable data at run time"
            % (": %s" % ", ".join(names) if names else
               " (_INITIALIZED/_INITIALIZER are non-empty)"))


def _check_scratch(scratch, symbols):
    """Validate optional scratch symbol/byte extent inside 0100h..1FFFh.

    scratch None skips; otherwise symbols must contain its symbol and size must
    fit before 2000h. Return None or raise ExeError; no mutation or file access."""
    if scratch is None:
        return
    address = symbols.get(scratch["symbol"])
    if address is None:
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "map has no scratch symbol %s" % scratch["symbol"])
    if not (LOAD_BASE <= address
            and address + scratch["size"] <= SYSCALL_WINDOW_END):
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "scratch %s at %04Xh (size %d) is not inside the "
                       "syscall argument window 0100h-1FFFh"
                       % (scratch["symbol"], address, scratch["size"]))


def _check_runs(runs, symbols, segment_areas):
    """Check primary map areas fit permanent runs and do not overlap.

    runs contains half-open logical-byte start/end dicts; symbols is borrowed
    map metadata; segment_areas are excluded names. Ignore empty/unbased areas.
    Return None or raise ExeError, checking sorted area names before sorted span
    intersections. Inputs remain unchanged; no guarantee covers unlabelled bytes."""
    spans = []
    for key in sorted(symbols):
        if not key.startswith("l__") or not symbols[key]:
            continue
        area = key[2:]
        if area in segment_areas or ("s_" + area) not in symbols:
            continue
        start = symbols["s_" + area]
        end = start + symbols[key]
        if not any(run["start"] <= start and end <= run["end"]
                   for run in runs):
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "area %s (%04Xh-%04Xh) leaves the permanent runs "
                           "%s: the placement's fixed sizes do not match "
                           "the link" % (area, start, end - 1, ", ".join(
                               "%04Xh-%04Xh" % (r["start"], r["end"] - 1)
                               for r in runs)))
        spans.append((start, end, area))
    spans.sort()
    for (a0, a1, an), (b0, b1, bn) in zip(spans, spans[1:]):
        if b0 < a1:
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "areas %s and %s share %04Xh-%04Xh"
                           % (an, bn, b0, min(a1, b1) - 1))


def pack(manifest_path, out_path, objdir=None, report_path=None,
         board="mk2"):
    """Build, validate and publish a native format-4 executable plus optional report.

    Args:
        manifest_path: exe-v2 schema JSON path.
        out_path: Output executable path; parent directories are created.
        objdir: Optional input base; otherwise use manifest directory.
        report_path: Optional JSON report path, published after executable.
        board: mk2/None; any other value is refused.
    Returns:
        dict: Deterministic geometry/hash/report facts (including output path).
    Raises:
        ExeError: Manifest, linked geometry, placement, row or final container refusal.
        OSError: Input/placed-object read or output/directory operation fails.
        KeyError/TypeError: Structurally unchecked manifest/placement values fail.
    Side effects:
        Reads manifest/IHX/map, placed .rel objects and blob payloads. Creates output
        parents; overwrites executable, then report. Writes are not atomic and
        later report/result construction failure can leave a published executable.
    Invariants:
        Primary payload starts at file offset 40 and logical 0100h. Table follows
        primary; each segment payload is aligned to four file bytes with zero fill.
        Linked area holes and primary holes are zero-filled; BSS is size-only.
    Algorithm:
        Validate input/zone/stack metadata, separate overlapping IHX streams using
        object ownership, then build linked or unbound segment payloads in declared
        order. Collect remaining primary bytes and enforce entry/BSS/scratch/zone/
        permanent/relocation rules before serializing. Assign absolute payload
        offsets and rounded page totals, emit header/table/payloads, then validate
        the complete bytes before any output write. Publish executable first and
        optional report last; no filesystem rollback is attempted.

    See docs/exe-format.md for architecture and docs/sdk.md#71-zones for placement."""
    # Phase 1: Read and validate manifest, linked inputs, zone and stack geometry.
    require_board(board)
    manifest = load_manifest(manifest_path, "mk2")
    ihx_path = _resolve(manifest["input"], manifest_path, objdir)
    map_path = _resolve(manifest["map"], manifest_path, objdir)
    if not ihx_path.is_file():
        raise ExeError("EXE_EXEC_ERR_ARG", "input not found: %s" % ihx_path)
    if not map_path.is_file():
        raise ExeError("EXE_EXEC_ERR_ARG", "map not found: %s" % map_path)
    try:
        mem = ihx.parse_ihx(ihx_path.read_text(), multi=True)
    except ihx.LayoutError as exc:
        raise ExeError("EXE_EXEC_ERR_ARG", "IHX rejected: %s" % exc)
    symbols = ihx.parse_map_symbols(map_path.read_text())
    zones = manifest.get("zones") or []
    for zone in zones:
        if zone_pages(zone_bytes([dict(zone, id=1)])) is None:
            raise ExeError("EXE_EXEC_ERR_ZONE",
                           "%s is not a zone of pages 1-6" % zone_label(zone))
    if zone_pages(zone_bytes(zones)) is None:
        raise ExeError("EXE_EXEC_ERR_ZONE", "the zones share a page")
    image_size = manifest["image_size"]
    bss_size = manifest["bss_size"]
    stack_size = manifest["stack_size"]
    stack_top = manifest.get("stack_top", STACK_TOP)
    check_stack(zones, stack_top, stack_size)
    placement = manifest.get("placement") or {}
    objects = [str(_resolve(path, manifest_path, objdir))
               for path in placement.get("objects", ())]
    streams = area_streams(mem, symbols, objects)
    declared = manifest.get("segments") or []
    by_id = {zone["id"]: zone for zone in zones}
    segment_areas = set()
    for row in declared:
        segment_areas.update(row[k] for k in ("area", "bss_area") if k in row)

    # The segments: a linked row's area starts at its zone base, its BSS
    # area right after it, both inside the zone.
    # Phase 2: Build segment payloads, retaining declaration order and zone ownership.
    rows, payloads = [], []
    for index, row in enumerate(declared):
        label = "segment %d%s" % (index + 1, " '%s'" % row["name"]
                                  if row.get("name") else "")
        if "area" in row:
            zone = by_id.get(row["zone"])
            if zone is None:
                raise ExeError("EXE_EXEC_ERR_ZONE",
                               "%s names zone %d, which is not declared"
                               % (label, row["zone"]))
            want = "code" if row["kind"] == "CODE" else "data"
            if zone["use"] != want:
                raise ExeError("EXE_EXEC_ERR_ZONE",
                               "%s is %s but %s is a %s zone"
                               % (label, row["kind"], zone_label(zone),
                                  zone["use"].upper()))
            base = zone["first"] * SEG_SLOT_SIZE
            width = zone["pages"] * SEG_SLOT_SIZE
            area, bss_area = row["area"], row["bss_area"]
            start = symbols.get("s_" + area)
            length = symbols.get("l_" + area)
            if start is None or length is None:
                raise ExeError("EXE_EXEC_ERR_ARG",
                               "%s: map has no s_%s/l_%s area"
                               % (label, area, area))
            if start != base:
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s: area %s is linked at %04Xh, not at its "
                               "zone base %04Xh (%s)"
                               % (label, area, start, base, zone_label(zone)))
            bss_start = symbols.get("s_" + bss_area)
            bss_length = symbols.get("l_" + bss_area, 0)
            if bss_length and bss_start != start + length:
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s: BSS area %s starts at %04Xh, not at the "
                               "image end %04Xh"
                               % (label, bss_area, bss_start or 0,
                                  start + length))
            if length + bss_length > width:
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s: %s + %s is %d bytes, over the %d-byte "
                               "%s" % (label, area, bss_area,
                                       length + bss_length, width,
                                       zone_label(zone)))
            if length == 0:
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s: area %s carries no byte; a segment "
                               "needs an image" % (label, area))
            stream = streams.get(area, {})
            stray = [a for a in stream if not start <= a < start + length]
            if stray:
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s: bytes at %04Xh outside its area %s"
                               % (label, stray[0], area))
            payload = bytes(stream.get(a, 0)
                            for a in range(start, start + length))
            rows.append({"id": row["id"],
                         "kind": KIND_CODE if row["kind"] == "CODE"
                         else KIND_DATA,
                         "image_size": length, "bss_size": bss_length,
                         "zone": row["zone"], "flags": 0,
                         "payload_offset": 0, "link_base": base,
                         "reserved": 0})
        else:
            payload_path = _resolve(row["input"], manifest_path, objdir)
            if not payload_path.is_file():
                raise ExeError("EXE_EXEC_ERR_ARG",
                               "%s payload not found: %s"
                               % (label, payload_path))
            payload = payload_path.read_bytes()
            if not payload or len(payload) + row["bss_size"] > SEG_MAX_BYTES:
                raise ExeError("EXE_EXEC_ERR_SEGMENT",
                               "%s: a blob holds 1-%d bytes with its BSS"
                               % (label, SEG_MAX_BYTES))
            rows.append({"id": row["id"], "kind": KIND_DATA,
                         "image_size": len(payload),
                         "bss_size": row["bss_size"], "zone": 0, "flags": 0,
                         "payload_offset": 0, "link_base": 0, "reserved": 0})
        payloads.append(payload)

    # The primary image: every other linked byte, inside 0100h..image end
    # and on no zone page.
    # Phase 3: Admit all remaining primary bytes and permanent relocation closure.
    image_end = LOAD_BASE + image_size
    primary = {}
    for area, stream in streams.items():
        if area in segment_areas:
            continue
        primary.update(stream)
    outside = [a for a in sorted(primary)
               if a < LOAD_BASE or a >= image_end]
    if outside:
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "linked content at %04Xh lies outside the declared "
                       "image %04Xh-%04Xh and the declared segments"
                       % (outside[0], LOAD_BASE, image_end - 1))
    _check_primary(manifest, symbols, image_size)
    check_zone_link(zones, symbols, {a: [b] for a, b in primary.items()},
                    segment_areas, [], manifest.get("scratch"), stack_size,
                    stack_top)
    _check_scratch(manifest.get("scratch"), symbols)
    if placement.get("runs"):
        _check_runs(placement["runs"], symbols, segment_areas)
    if placement.get("objects"):
        import exeplace
        problems = exeplace.verify(
            objects, board="mk2",
            data_only=placement.get("data_only", ()))
        if problems:
            raise ExeError("EXE_EXEC_ERR_ARG",
                           "the link rule: %s" % "; ".join(problems[:4]))
    image = bytearray((IMAGE_FILL,) * image_size)
    for addr, byte in primary.items():
        image[addr - LOAD_BASE] = byte
    image = bytes(image)

    # Phase 4: Assign absolute aligned file offsets and serialize canonical sections.
    table = MK2_HEADER_SIZE + image_size
    cursor = table + len(rows) * SEGMENT_ENTRY_SIZE
    for row in rows:
        cursor = align(cursor, PAYLOAD_ALIGN)
        row["payload_offset"] = cursor
        cursor += row["image_size"]
    fields = base_fields_mk2()
    fields.update({
        "segment_count": len(rows),
        "total_segment_pages": sum(segment_slots(r["image_size"],
                                                 r["bss_size"])
                                   for r in rows),
        "image_size": image_size, "bss_size": bss_size,
        "entry_offset": manifest["entry_offset"], "stack_size": stack_size,
        "segment_table_offset": table, "file_size": cursor,
        "zones": zone_bytes(zones), "stack_top": stack_top,
    })
    output = bytearray(build_header(fields))
    output += image
    for row in rows:
        output += build_segment_row(row)
    for row, payload in zip(rows, payloads):
        output += bytes(row["payload_offset"] - len(output))
        output += payload
    assert len(output) == cursor
    # Phase 5: Apply loader parity checks to complete bytes before publication.
    validate_image(bytes(output), "mk2")

    # Phase 6: Write executable first; later report failure does not roll it back.
    out = Path(out_path)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(output)
    result = {
        "tool": "exepack.py", "format": "exe-v2", "board": "mk2",
        "name": manifest["name"], "output": str(out), "size": len(output),
        "sha256": hashlib.sha256(output).hexdigest(),
        "header": {key: (value.hex() if key == "magic" else value)
                   for key, value in sorted(fields.items())},
        "image": {"size": image_size,
                  "sha256": hashlib.sha256(image).hexdigest(),
                  "linked_bytes": len(primary),
                  "fill_bytes": image.count(IMAGE_FILL)},
        "bss": {"size": bss_size, "linked": symbols.get("l__DATA", 0)},
        "stack": {"size": stack_size, "base": stack_top - stack_size,
                  "top": stack_top},
        "entry": {"symbol": manifest["entry"],
                  "address": symbols[manifest["entry"]],
                  "offset": manifest["entry_offset"]},
        "scratch": manifest.get("scratch"),
        "zones": zones,
        "segments": [
            {"id": row["id"], "name": declared[i].get("name"),
             "kind": "CODE" if row["kind"] == KIND_CODE else "DATA",
             "zone": row["zone"], "link_base": row["link_base"],
             "image_size": row["image_size"], "bss_size": row["bss_size"],
             "payload_offset": row["payload_offset"],
             "sha256": hashlib.sha256(payloads[i]).hexdigest()}
            for i, row in enumerate(rows)],
    }
    if report_path is not None:
        report = Path(report_path)
        report.parent.mkdir(parents=True, exist_ok=True)
        report.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
    return result


def dump(path, board=None):
    """Read and validate path, then return a multiline geometry/hash report string.

    board None/mk2 selects native checks. ExeError/OSError propagate; no file is
    written and no output printed here. Rows retain table order in the report."""
    data = Path(path).read_bytes()
    fields, geo = validate_image(data, board)
    image = data[fields["primary_payload_offset"]:
                 fields["primary_payload_offset"] + fields["image_size"]]
    lines = [
        "exepack: %s (%d bytes)" % (path, len(data)),
        "  magic %s  format %d  abi %d  flags %d"
        % (fields["magic"].decode("ascii", "replace"),
           fields["format_version"], fields["abi_version"],
           fields["flags"]),
        "  header_size %d  segments %d/%d %s  image_size %d  bss_size %d"
        % (fields["header_size"], fields["segment_count"],
           fields["total_segment_pages"],
           "pages", fields["image_size"],
           fields["bss_size"]),
        "  entry_offset %d  stack_size %d  board %s  zones %s"
        % (fields["entry_offset"], fields["stack_size"],
           BOARD_NAMES[fields["board"]],
           " ".join(zone_text(byte) for byte in fields["zones"])),
        "  table %08Xh  primary payload %08Xh  file_size %d"
        % (fields["segment_table_offset"],
           fields["primary_payload_offset"], fields["file_size"]),
        "  entry %04Xh  image %04Xh-%04Xh  bss %04Xh-%04Xh  stack %04Xh-%04Xh"
        % (geo["entry"], LOAD_BASE, LOAD_BASE + fields["image_size"] - 1,
           LOAD_BASE + fields["image_size"],
           LOAD_BASE + fields["image_size"] + fields["bss_size"] - 1,
           geo["stack_base"], geo["stack_top"] - 1),
        "  image sha256 %s" % hashlib.sha256(image).hexdigest(),
        "  file  sha256 %s" % hashlib.sha256(data).hexdigest(),
    ]
    for row in fields.get("rows", ()):
        lines.append(
            "  segment %d  kind %s  zone %d  base %04Xh  image %d  bss %d"
            "  payload %08Xh"
            % (row["id"], "CODE" if row["kind"] == KIND_CODE else "DATA",
               row["zone"], row["link_base"], row["image_size"],
               row["bss_size"], row["payload_offset"]))
    return "\n".join(lines)


def get_field(manifest_path, field, board="mk2"):
    """Read manifest_path and return image_size/bss_size/stack_size as an int.

    board defaults mk2; invalid field raises EXE_EXEC_ERR_ARG after manifest
    validation. Read errors are translated by load_manifest; no output writes."""
    manifest = load_manifest(manifest_path, board)
    if field not in ("image_size", "bss_size", "stack_size"):
        raise ExeError("EXE_EXEC_ERR_ARG",
                       "get supports image_size, bss_size, stack_size")
    return int(manifest[field])


def main(argv):
    """Run pack/validate/dump/get/zones for argv without the program name.

    Return 0 after command completion, 1 with stderr boundary diagnostic for
    ExeError. Argparse exits 2 for bad CLI input; filesystem and other unexpected
    errors propagate. Commands may write executable/report/header as documented
    by their helpers. The executable CLI description literal is retained even
    though it says EXE v2; native output is format 4, manifest schema exe-v2."""
    parser = argparse.ArgumentParser(
        prog="exepack.py", description="KonaOS EXE v2 packer/validator")
    sub = parser.add_subparsers(dest="mode", required=True)

    pack_cmd = sub.add_parser("pack", help="build a .exe from linked objects")
    pack_cmd.add_argument("manifest")
    pack_cmd.add_argument("output")
    pack_cmd.add_argument("--objdir", default=None,
                          help="base directory for manifest input paths")
    pack_cmd.add_argument("--report", default=None,
                          help="write a deterministic JSON report")
    pack_cmd.add_argument("--board", default="mk2", choices=sorted(BOARDS),
                          help="the CPU board the program is built for")

    for name in ("validate", "dump"):
        cmd = sub.add_parser(name, help="%s a .exe" % name)
        cmd.add_argument("image")
        cmd.add_argument("--board", default=None, choices=sorted(BOARDS),
                         help="validate with the native Mk2 loader contract")

    get_cmd = sub.add_parser("get", help="read one manifest layout field")
    get_cmd.add_argument("manifest")
    get_cmd.add_argument("field")
    get_cmd.add_argument("--board", default="mk2", choices=sorted(BOARDS),
                         help="the manifest board (default: mk2)")

    zones_cmd = sub.add_parser("zones",
                               help="write zones.h for a ZONES= option")
    zones_cmd.add_argument("zones")
    zones_cmd.add_argument("header")
    zones_cmd.add_argument("--overlays", default="",
                           help="the OVERLAYS= option (Mk2 CODE segments)")
    zones_cmd.add_argument("--datasegs", default="",
                           help="the DATASEGS= option (bound DATA segments)")

    args = parser.parse_args(argv)
    try:
        if args.mode == "pack":
            result = pack(args.manifest, args.output, objdir=args.objdir,
                          report_path=args.report, board=args.board)
            entry_address = result["entry"]["address"]
            print("exepack: %s -> %s (%d bytes, entry %04Xh, sha256 %s)"
                  % (args.manifest, args.output, result["size"],
                     entry_address,
                     result["sha256"][:16]))
        elif args.mode == "validate":
            data = Path(args.image).read_bytes()
            validate_image(data, args.board)
            print("exepack: %s OK (%d bytes, sha256 %s)"
                  % (args.image, len(data),
                     hashlib.sha256(data).hexdigest()))
        elif args.mode == "dump":
            print(dump(args.image, args.board))
        elif args.mode == "zones":
            write_zones_header(args.zones, args.header, args.overlays,
                               args.datasegs)
        else:
            print(get_field(args.manifest, args.field, args.board))
    except ExeError as exc:
        print("exepack: %s: %s" % (reported_name(exc.code), exc),
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
