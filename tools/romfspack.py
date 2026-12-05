#!/usr/bin/env python3
"""KonaOS ROMFS v1 recovery-image packer, validator, and inspector.

ROMFS is the tiny read-only recovery store placed in ROM pages 08h-2Bh by
tools/pack_image.py (see docs/romfs-format.md).  It is built from a JSON
manifest:

    {
      "files": [
        {"name": "sio.mod", "type": "MOD", "path": "sio.mod"}
      ]
    }

Input paths resolve against --objdir (default: the manifest directory).
The on-disk layout is little-endian:

    16-byte header   magic[4]="KRFS", version:u8=1, entry_size:u8=36,
                     file_count:u16, directory_size:u16, reserved:u16=0,
                     image_size:u32
    36-byte entries  name[24] (NUL-terminated, zero-padded),
                     logical_offset:u32, size:u32, flags:u16, reserved:u16=0
    payloads         packed in manifest order without alignment gaps

`logical_offset` is measured across the concatenated 8 KiB recovery
pages; the reader maps logical byte L to (page = first_page + L / window,
offset = L % window).  Each window occupies a whole physical page.

Flags: MOD=1, EXE=2, DATA=3.

Usage:
    romfspack.py pack <manifest.json> <recovery.romfs>
                      [--objdir DIR] [--memory-inc PATH]
    romfspack.py validate <recovery.romfs> [--memory-inc PATH]
    romfspack.py dump <recovery.romfs> [--memory-inc PATH]

The default geometry comes from platform/zephyr80mk2/private/memory.inc so the host
tools and the target cannot drift.  Exit status: 0 success, 1 rejected
image/manifest, 2 usage error.
"""

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

MAGIC = b"KRFS"
VERSION = 1
HEADER_SIZE = 16
ENTRY_SIZE = 36
NAME_SIZE = 24

FLAG_MOD = 1
FLAG_EXE = 2
FLAG_DATA = 3
FLAG_NAMES = {FLAG_MOD: "MOD", FLAG_EXE: "EXE", FLAG_DATA: "DATA"}
TYPE_FLAGS = {"MOD": FLAG_MOD, "EXE": FLAG_EXE, "DATA": FLAG_DATA}

U32_MAX = 0xFFFFFFFF

DEFAULT_MEMORY_INC = (
    Path(__file__).resolve().parent.parent / "platform" / "zephyr80mk2" /
    "private" / "memory.inc"
)

# Geometry defaults; overridden from the platform declarations.  The
# values are declarative and must match platform/zephyr80mk2/private/memory.h.
DEFAULT_GEOMETRY = {
    "page_size": 0x2000,
    "first_page": 8,
    "page_count": 36,
    "window_size": 0x2000,
    "capacity": 0x48000,
}


class RomfsError(Exception):
    """The manifest or recovery image violates the ROMFS v1 contract."""


def load_geometry(path=None):
    """Read and validate recovery-page geometry; return a newly owned dict.

    path defaults to the platform memory.inc. Also read its sibling public/
    hardware.inc for KOS_DAT_PAGE_SIZE. Required values use base-0 integer
    parsing. Raise RomfsError for missing files/fields, capacity mismatch or a
    window not fitting its physical page; OSError/ValueError may propagate for
    reads/integer syntax. No file writes. See docs/romfs-format.md."""
    geom = dict(DEFAULT_GEOMETRY)
    path = Path(path) if path else DEFAULT_MEMORY_INC
    if not path.exists():
        raise RomfsError("geometry file not found: %s" % path)
    values = {}
    for line in path.read_text().splitlines():
        line = line.split(";")[0].strip()
        match = re.match(r"([A-Za-z_]\w*)\s+=\s+(0[xX][0-9a-fA-F]+|\d+)$", line)
        if match:
            values[match.group(1)] = int(match.group(2), 0)
    hardware = path.parent.parent / "public" / "hardware.inc"
    if not hardware.exists():
        raise RomfsError("hardware geometry file not found: %s" % hardware)
    for line in hardware.read_text().splitlines():
        match = re.match(r"\s*(KOS_DAT_PAGE_SIZE)\s*=\s*(0[xX][0-9a-fA-F]+|\d+)", line)
        if match:
            values[match.group(1)] = int(match.group(2), 0)
    if "KOS_DAT_PAGE_SIZE" not in values:
        raise RomfsError("hardware.inc is missing KOS_DAT_PAGE_SIZE: %s" % hardware)
    try:
        geom["page_size"] = values["KOS_DAT_PAGE_SIZE"]
        geom["first_page"] = values["KOS_ROMFS_FIRST_PAGE"]
        geom["page_count"] = values["KOS_ROMFS_PAGE_COUNT"]
        geom["window_size"] = values["KOS_ROMFS_WINDOW_SIZE"]
        geom["capacity"] = values["KOS_ROMFS_CAPACITY"]
    except KeyError as exc:
        raise RomfsError("memory.inc is missing %s" % exc)
    if geom["capacity"] != geom["page_count"] * geom["window_size"]:
        raise RomfsError("ROMFS capacity does not match page count x window")
    if not 0 < geom["window_size"] <= geom["page_size"]:
        raise RomfsError("ROMFS window must fit within its physical page")
    return geom


def logical_to_physical(logical, geom):
    """Return (physical_page,offset_in_window) for one logical stream byte.

    logical must be 0 <= offset < geom capacity. Borrowed geom supplies first
    page, window size and page count. Raise RomfsError for capacity/page refusal;
    trusted geometry must already have a positive window size. No mutation."""
    if logical < 0 or logical >= geom["capacity"]:
        raise RomfsError("logical offset %d outside the ROMFS capacity" % logical)
    window = logical // geom["window_size"]
    offset = logical % geom["window_size"]
    if window >= geom["page_count"]:
        raise RomfsError("logical offset %d has no recovery page" % logical)
    return geom["first_page"] + window, offset


def physical_ranges(logical, size, geom):
    """Yield (physical_page,window_offset,byte_count) chunks for a logical span.

    logical is starting stream offset; size is remaining byte count; geom is
    borrowed validated geometry. Split at each window boundary. Nonpositive
    size yields nothing without validating logical. A later RomfsError can
    follow already yielded chunks if the span leaves capacity. No writes."""
    while size > 0:
        page, offset = logical_to_physical(logical, geom)
        chunk = min(size, geom["window_size"] - offset)
        yield page, offset, chunk
        logical += chunk
        size -= chunk


def format_physical(logical, size, geom):
    """Return inclusive physical-page range text for logical,size under geom.

    Uses physical_ranges and propagates its errors. Nonpositive size gives
    '(empty)'; inputs remain unchanged and no files are accessed."""
    parts = []
    for page, offset, chunk in physical_ranges(logical, size, geom):
        parts.append("page %02Xh %04Xh-%04Xh" % (page, offset, offset + chunk - 1))
    return ", ".join(parts) if parts else "(empty)"


def _load_manifest(manifest_path):
    """Read manifest_path and return (Path,parsed files list).

    Require a JSON object containing a nonempty files list; other keys are
    allowed and rows are checked later. Raise RomfsError for read/JSON/shape
    errors. Returned containers are new; no output is written."""
    path = Path(manifest_path)
    try:
        manifest = json.loads(path.read_text())
    except OSError as exc:
        raise RomfsError("cannot read manifest: %s" % exc)
    except ValueError as exc:
        raise RomfsError("manifest is not valid JSON: %s" % exc)
    if not isinstance(manifest, dict) or "files" not in manifest:
        raise RomfsError("manifest has no 'files' list")
    files = manifest["files"]
    if not isinstance(files, list) or not files:
        raise RomfsError("manifest 'files' must be a non-empty list")
    return path, files


def _resolve_input(raw, manifest_path, objdir):
    """Return raw absolute Path or objdir/manifest-parent relative Path.

    manifest_path is a Path; false objdir uses its parent without resolving it.
    No existence, sandbox or traversal check is performed."""
    candidate = Path(raw)
    if candidate.is_absolute():
        return candidate
    base = Path(objdir) if objdir else manifest_path.parent
    return base / candidate


def _validate_name(name, where):
    """Return ASCII bytes for a nonempty printable flat name of at most 23 bytes.

    name is text; where supplies diagnostic context. Slash/control/non-ASCII
    or excessive length raises RomfsError. No case normalization or mutation."""
    if not isinstance(name, str) or not name:
        raise RomfsError("%s: file name must be a non-empty string" % where)
    try:
        encoded = name.encode("ascii")
    except UnicodeEncodeError:
        raise RomfsError("%s: file name %r is not ASCII" % (where, name))
    if any(byte < 0x20 or byte > 0x7E for byte in encoded):
        raise RomfsError("%s: file name %r contains a non-printable byte"
                         % (where, name))
    if b"/" in encoded:
        raise RomfsError("%s: file name %r must not contain '/'" % (where, name))
    if len(encoded) > NAME_SIZE - 1:
        raise RomfsError("%s: file name %r is longer than %d characters"
                         % (where, name, NAME_SIZE - 1))
    return encoded


def build_image(files, geom):
    """Return canonical ROMFS bytes from (name_bytes,flags,payload_bytes) rows.

    files is borrowed and retained in declaration order; geom supplies capacity
    and physical mapping. Names/types are caller-validated. Emit a 16-byte header
    and 36-byte little-endian entries followed by contiguous payloads, with zero
    name padding/reserved fields and no alignment. Raise RomfsError for directory
    u16/capacity/offset/mapping or final-length refusal; invalid wire integers
    may raise OverflowError. No file writes or input mutation.

    Algorithm:
        Bound directory bytes before payload offsets. Assign contiguous payloads
        in manifest order and check capacity/mapping, then serialize header and
        zero-padded entries. Append payloads only after all extents pass; verify
        final length and return local immutable bytes."""
    # Phase 1: Bound directory geometry before assigning payload extents.
    count = len(files)
    directory_size = count * ENTRY_SIZE
    if directory_size > 0xFFFF:
        raise RomfsError("directory of %d entries exceeds the u16 size field"
                         % count)
    payload_start = HEADER_SIZE + directory_size
    if payload_start > geom["capacity"]:
        raise RomfsError("directory of %d entries exceeds the ROMFS capacity"
                         % count)

    # Phase 2: Assign contiguous declaration-order offsets with capacity checks.
    entries = []
    cursor = payload_start
    for name, flags, payload in files:
        offset = cursor
        end = offset + len(payload)
        if end > U32_MAX or end < offset:
            raise RomfsError("file %s wraps the 32-bit offset space"
                             % name.decode("ascii"))
        if end > geom["capacity"]:
            raise RomfsError(
                "file %s ends at %d, past the %d-byte ROMFS capacity"
                % (name.decode("ascii"), end, geom["capacity"]))
        # Re-check the final logical byte through the geometry mapper; its
        # within-window offset is below window_size (2000h on this platform).
        if payload:
            logical_to_physical(end - 1, geom)
        entries.append((name, offset, len(payload), flags))
        cursor = end

    # Phase 3: Serialize fixed header/entries, append payloads and verify length.
    image_size = cursor
    header = bytearray()
    header += MAGIC
    header.append(VERSION)
    header.append(ENTRY_SIZE)
    header += count.to_bytes(2, "little")
    header += directory_size.to_bytes(2, "little")
    header += (0).to_bytes(2, "little")
    header += image_size.to_bytes(4, "little")
    assert len(header) == HEADER_SIZE

    stream = bytearray(header)
    for name, offset, size, flags in entries:
        stream += name + b"\x00" * (NAME_SIZE - len(name))
        stream += offset.to_bytes(4, "little")
        stream += size.to_bytes(4, "little")
        stream += flags.to_bytes(2, "little")
        stream += (0).to_bytes(2, "little")
    for _, _, payload in files:
        stream += payload

    if len(stream) != image_size:
        raise RomfsError("internal layout error: stream length mismatch")
    return bytes(stream)


def pack(manifest_path, out_path, objdir=None, geom=None):
    """Read a manifest/payloads, write out_path and return (stream,report_text).

    objdir optionally overrides input base; false geom loads platform geometry.
    Validate names, case-insensitive uniqueness, MOD/EXE/DATA type and input
    paths before build_image. Raise RomfsError for manifest/content admission;
    payload/output I/O errors propagate. Create output parents and truncate/write
    the stream before parse_image/readback report construction. This validates
    in-memory bytes after publication, not disk readback; later failure leaves
    the written output. No staging/rollback or payload-format validation.

    Algorithm:
        Admit every name/type/path and read payloads before constructing stream.
        Write complete in-memory stream, then validate that same stream and build
        placement/hash report. No disk readback or filesystem rollback."""
    # Phase 1: Admit geometry/manifest/name/type/path and read every payload.
    geom = geom or load_geometry()
    manifest_path, files_json = _load_manifest(manifest_path)
    files = []
    names = set()
    for index, entry in enumerate(files_json):
        where = "%s: files[%d]" % (manifest_path, index)
        if not isinstance(entry, dict):
            raise RomfsError("%s: entry must be an object" % where)
        name = entry.get("name")
        name_bytes = _validate_name(name, where)
        # Native VFS path comparison is ASCII case-insensitive, so two
        # entries whose names differ only in case would be unreachable.
        folded = name_bytes.upper()
        if folded in names:
            raise RomfsError("%s: duplicate file name %r (case-insensitive "
                             "collision)" % (where, name))
        names.add(folded)
        media_type = entry.get("type")
        if media_type not in TYPE_FLAGS:
            raise RomfsError("%s: unsupported type %r (MOD/EXE/DATA)"
                             % (where, media_type))
        raw_path = entry.get("path")
        if not isinstance(raw_path, str) or not raw_path:
            raise RomfsError("%s: missing input path" % where)
        source = _resolve_input(raw_path, manifest_path, objdir)
        if not source.is_file():
            raise RomfsError("%s: input not found: %s" % (where, source))
        payload = source.read_bytes()
        files.append((name_bytes, TYPE_FLAGS[media_type], payload))

    # Phase 2: Construct accepted bytes before non-atomic output publication.
    stream = build_image(files, geom)
    out = Path(out_path)
    if out.parent and not out.parent.exists():
        out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(stream)

    # Phase 3: Validate in-memory stream after write, then build placement report.
    header, entries = parse_image(stream, geom)
    report = ["romfspack: %s (%d bytes of %d capacity)"
              % (out, len(stream), geom["capacity"])]
    report.append(header_text(header, entries, stream, geom))
    return stream, "\n".join(report)


def parse_u16(data, at):
    """Return a little-endian u16 from borrowed data at byte index at.

    Caller provides two available bytes; IndexError propagates otherwise."""
    return data[at] | (data[at + 1] << 8)


def parse_u32(data, at):
    """Return a little-endian u32 from borrowed data at byte index at.

    Caller provides four available bytes; IndexError propagates otherwise."""
    return (data[at] | (data[at + 1] << 8) | (data[at + 2] << 16)
            | (data[at + 3] << 24))


def parse_image(data, geom=None):
    """Validate borrowed ROMFS bytes and return (header_dict,entry_dicts).

    Args:
        data: Complete container byte sequence, unchanged by validation.
        geom: Optional validated capacity/mapping dict; None reads platform geometry.
    Returns:
        tuple: New header and declaration-order entries with name,flags,offset,
            size,payload slices. Payload slice type follows data's slice semantics.
    Raises:
        RomfsError: Bad identity/layout/reserved/name/type/extent/overlap field.
        OSError/ValueError: Default geometry read/integer parsing can fail.
    Algorithm:
        Check complete header, exact file/directory lengths and capacity before
        indexing rows. For each row validate NUL padding/printable flat names,
        case-folded uniqueness, flags/reserved and logical payload bounds.
        Finally sort a separate entry view by offset to refuse overlaps. Gaps,
        trailing unreferenced bytes and zero files are not prohibited. No input
        mutation or external output occurs; failures discard local metadata."""
    # Phase 1: Establish geometry and validate complete header/directory bounds.
    if geom is None:
        geom = load_geometry()
    if len(data) < HEADER_SIZE:
        raise RomfsError("image is shorter than the %d-byte header" % HEADER_SIZE)
    if data[0:4] != MAGIC:
        raise RomfsError("bad magic %r (expected KRFS)" % bytes(data[0:4]))
    version = data[4]
    if version != VERSION:
        raise RomfsError("unsupported version %d" % version)
    entry_size = data[5]
    if entry_size != ENTRY_SIZE:
        raise RomfsError("entry_size is %d, expected %d" % (entry_size, ENTRY_SIZE))
    file_count = parse_u16(data, 6)
    directory_size = parse_u16(data, 8)
    reserved = parse_u16(data, 10)
    if reserved != 0:
        raise RomfsError("header reserved field is %d, expected 0" % reserved)
    image_size = parse_u32(data, 12)
    if image_size != len(data):
        raise RomfsError("image_size is %d, file is %d bytes (truncated or padded)"
                         % (image_size, len(data)))
    if directory_size != file_count * ENTRY_SIZE:
        raise RomfsError("directory_size %d does not match %d entries of %d"
                         % (directory_size, file_count, ENTRY_SIZE))
    payload_start = HEADER_SIZE + directory_size
    if payload_start > image_size:
        raise RomfsError("directory overlaps or overruns the image")
    if image_size > geom["capacity"]:
        raise RomfsError("image_size %d exceeds the ROMFS capacity %d"
                         % (image_size, geom["capacity"]))

    # Phase 2: Admit each directory row before retaining its payload slice.
    entries = []
    names = set()
    for index in range(file_count):
        at = HEADER_SIZE + index * ENTRY_SIZE
        raw_name = data[at:at + NAME_SIZE]
        nul = raw_name.find(b"\x00")
        if nul < 0:
            raise RomfsError("entry %d: name is not NUL-terminated" % index)
        if nul == 0:
            raise RomfsError("entry %d: name is empty" % index)
        if any(byte != 0 for byte in raw_name[nul:]):
            raise RomfsError("entry %d: name padding is not zero" % index)
        name = raw_name[:nul].decode("ascii", "replace")
        if any(byte < 0x20 or byte > 0x7E for byte in raw_name[:nul]):
            raise RomfsError("entry %d: name contains a non-printable byte" % index)
        if b"/" in raw_name[:nul]:
            raise RomfsError("entry %d: name %r must not contain '/'" % (index, name))
        folded = name.upper()
        if folded in names:
            raise RomfsError("entry %d: duplicate name %r (case-insensitive "
                             "collision)" % (index, name))
        names.add(folded)
        flags = parse_u16(data, at + 32)
        if flags not in FLAG_NAMES:
            raise RomfsError("entry %d: unsupported flags %d" % (index, flags))
        entry_reserved = parse_u16(data, at + 34)
        if entry_reserved != 0:
            raise RomfsError("entry %d: reserved field is %d, expected 0"
                             % (index, entry_reserved))
        # Validate logical extents only after name/type/reserved fields pass.
        offset = parse_u32(data, at + 24)
        size = parse_u32(data, at + 28)
        if offset < payload_start:
            raise RomfsError("entry %d (%s): offset %d overlaps the table"
                             % (index, name, offset))
        end = offset + size
        if end > U32_MAX or end > image_size:
            raise RomfsError("entry %d (%s): range %d+%d leaves the image"
                             % (index, name, offset, size))
        if size:
            logical_to_physical(end - 1, geom)
        entries.append({
            "name": name,
            "flags": flags,
            "offset": offset,
            "size": size,
            "payload": data[offset:end],
        })

    # Phase 3: Check offset-ordered overlaps without changing directory order.
    ordered = sorted(entries, key=lambda entry: entry["offset"])
    cursor = payload_start
    for entry in ordered:
        if entry["offset"] < cursor:
            raise RomfsError("entry %s overlaps the preceding payload"
                             % entry["name"])
        cursor = entry["offset"] + entry["size"]
    return {"version": version, "entry_size": entry_size,
            "file_count": file_count, "directory_size": directory_size,
            "payload_start": payload_start, "image_size": image_size,
            "reserved": reserved}, entries


def header_text(header, entries, data, geom):
    """Return header/entry placement and payload-hash report text.

    header and entries are borrowed validated parse results; geom supplies
    physical mapping. data is accepted but not read. Entries retain input order;
    format_physical errors propagate. No file read/write or input mutation."""
    lines = [
        "  header: version %d, entry_size %d, file_count %d, "
        "directory_size %d, reserved %d, image_size %d"
        % (header["version"], header["entry_size"], header["file_count"],
           header["directory_size"], header["reserved"], header["image_size"]),
        "  %-23s %-4s %9s  %-34s %s"
        % ("name", "type", "size", "logical range", "physical ROM range"),
    ]
    if not entries:
        lines.append("  (no files)")
    for entry in entries:
        start = entry["offset"]
        end = entry["offset"] + entry["size"]
        digest = hashlib.sha256(entry["payload"]).hexdigest()
        lines.append(
            "  %-23s %-4s %9d  %08Xh-%08Xh  %s"
            % (entry["name"], FLAG_NAMES[entry["flags"]], entry["size"],
               start, end - 1 if entry["size"] else start,
               format_physical(start, entry["size"], geom)))
        lines.append("  %-23s sha256 %s" % ("", digest))
    return "\n".join(lines)


def dump(path, geom=None):
    """Read path, validate bytes and return human-readable recovery report text.

    A false geom loads default geometry. RomfsError/OSError/ValueError propagate;
    no output is printed or written here."""
    geom = geom or load_geometry()
    data = Path(path).read_bytes()
    header, entries = parse_image(data, geom)
    lines = ["romfspack: %s (%d bytes of %d capacity)"
             % (path, len(data), geom["capacity"]),
             header_text(header, entries, data, geom)]
    return "\n".join(lines)


def main(argv):
    """Run pack/validate/dump with argv excluding program name; return 0 or 1.

    Load selected geometry before dispatch. RomfsError prints stderr and returns
    1; argparse exits 2 and uncaught filesystem/integer errors propagate. Pack
    publishes output as documented; validate/dump read only and print results."""
    parser = argparse.ArgumentParser(
        prog="romfspack.py", description="KonaOS ROMFS v1 packer/validator")
    parser.add_argument("--memory-inc", default=None,
                        help="platform memory.inc providing ROMFS geometry")
    sub = parser.add_subparsers(dest="mode", required=True)

    pack_cmd = sub.add_parser("pack", help="build a recovery image")
    pack_cmd.add_argument("manifest")
    pack_cmd.add_argument("output")
    pack_cmd.add_argument("--objdir", default=None,
                          help="base directory for manifest input paths")

    for name in ("validate", "dump"):
        cmd = sub.add_parser(name, help="%s a recovery image" % name)
        cmd.add_argument("image")

    args = parser.parse_args(argv)
    try:
        geom = load_geometry(args.memory_inc)
        if args.mode == "pack":
            _, report = pack(args.manifest, args.output,
                             objdir=args.objdir, geom=geom)
            print(report)
        elif args.mode == "validate":
            data = Path(args.image).read_bytes()
            header, entries = parse_image(data, geom)
            digest = hashlib.sha256(data).hexdigest()
            print("romfspack: %s OK: %d bytes, %d entries, sha256 %s"
                  % (args.image, header["image_size"], len(entries), digest))
        else:
            print(dump(args.image, geom))
    except RomfsError as exc:
        print("romfspack: %s" % exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
