#!/usr/bin/env python3
"""Generate native format4 loader fixtures with exact refusal codes.

build_mk2_fixtures returns47 named native positive/negative containers.
The CLI writes these and a magic-corrupted native boot-program fixture.
The foreign-format fixture exists only to prove native format refusal.
"""

import sys
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent.parent.parent / "tools"
sys.path.insert(0, str(TOOLS_DIR))
import exepack  # noqa: E402

# One genuine segment payload, so the malformed table variants have a real
# row and payload to break.
SEG_PAYLOAD = bytes([0x5A, 0x69, 0xA5, 0xC3])


def _image(size=4, fill=0x00):
    """Deterministic image: a single RET followed by NOPs.  The malformed
    fixtures never execute; the control fixtures may."""
    return bytes([0xC9] + [fill] * (size - 1))










# --- the Mk2 loader's containers (format 4) ------------------------------

PAGE = exepack.SEG_SLOT_SIZE


def mk2_zone(first, pages, use):
    """One Mk2 zone byte; `use` is "data" or "code"."""
    return exepack.zone_byte(first, pages,
                             exepack.ZONE_USE_CODE if use == "code"
                             else exepack.ZONE_USE_DATA)


def mk2_payload(seed, length):
    """Deterministic segment bytes, different per seed."""
    return bytes((seed * 29 + i * 7 + (i >> 8)) & 0xFF
                 for i in range(length))


def mk2_container(image, zones=(0, 0, 0, 0), segments=(), stack_top=0xE000,
                  stack_size=0x100, bss_size=0x100, entry_offset=0,
                  rows_edit=None, header_edit=None):
    """A format-4 container laid out like the packer: header, primary
    payload, table, then each segment payload (4-byte aligned).

    `segments` is a list of (row overrides, payload): a row's id is its
    position, its image size the payload's length, its zone and base 0
    (an unbound DATA blob) unless overridden.  `rows_edit(fields, rows)`
    may move extents before the bytes are laid down; the file is as long
    as its farthest extent and `file_size` says so.  `header_edit(fields)`
    then changes raw header values.
    """
    fields = exepack.base_fields_mk2()
    fields.update({"zones": tuple(zones), "stack_top": stack_top,
                   "stack_size": stack_size, "bss_size": bss_size,
                   "entry_offset": entry_offset, "image_size": len(image),
                   "segment_count": len(segments)})
    rows, payloads = [], []
    for index, (overrides, payload) in enumerate(segments):
        row = exepack.base_segment_row_mk2()
        row.update({"id": index + 1, "image_size": len(payload)})
        row.update(overrides)
        rows.append(row)
        payloads.append(payload)
    fields["total_segment_pages"] = sum(
        exepack.segment_slots(row["image_size"], row["bss_size"])
        for row in rows)
    fields["primary_payload_offset"] = exepack.MK2_HEADER_SIZE
    fields["segment_table_offset"] = exepack.MK2_HEADER_SIZE + len(image)
    cursor = (fields["segment_table_offset"] +
              len(rows) * exepack.SEGMENT_ENTRY_SIZE)
    for row, payload in zip(rows, payloads):
        cursor = exepack.align(cursor, exepack.PAYLOAD_ALIGN)
        row["payload_offset"] = cursor
        cursor += len(payload)
    if rows_edit is not None:
        rows_edit(fields, rows)
    table = b"".join(exepack.build_segment_row(row) for row in rows)
    # Payloads first, so a payload moved onto the image or the table
    # leaves those intact.
    extents = [(row["payload_offset"], payload)
               for row, payload in zip(rows, payloads)]
    extents += [(fields["primary_payload_offset"], image),
                (fields["segment_table_offset"], table)]
    size = max([exepack.MK2_HEADER_SIZE] +
               [at + len(data) for at, data in extents if at < 0x100000])
    body = bytearray(size)
    for at, data in extents:
        if at < 0x100000:
            body[at:at + len(data)] = data
    fields["file_size"] = size
    if header_edit is not None:
        header_edit(fields)
    body[0:exepack.MK2_HEADER_SIZE] = exepack.build_header(fields)
    return bytes(body)


# The valid layout: CODE zone 1 on pages 1-3, CODE zone 2 on page 4, DATA
# zone 3 on page 5, the stack on page 6.  Two CODE segments in zone 1 (one
# its whole width, one a page with the zone's own pages behind it), one in
# zone 2, a bound DATA segment and an unbound blob of two pages.
MK2_ZONES = (mk2_zone(1, 3, "code"), mk2_zone(4, 1, "code"),
             mk2_zone(5, 1, "data"), 0)
MK2_SEGMENTS = (
    ({"kind": exepack.KIND_CODE, "zone": 1, "link_base": 0x2000,
      "bss_size": 0x0800}, mk2_payload(1, 0x4000)),
    ({"kind": exepack.KIND_CODE, "zone": 2, "link_base": 0x8000,
      "bss_size": 0x0100}, mk2_payload(2, 0x1800)),
    ({"kind": exepack.KIND_CODE, "zone": 1, "link_base": 0x2000},
     mk2_payload(3, 0x0300)),
    ({"kind": exepack.KIND_DATA, "zone": 3, "link_base": 0xA000,
      "bss_size": 0x1000}, mk2_payload(4, 0x0040)),
    ({"bss_size": 0x0010}, mk2_payload(5, 0x2100)),
)


def _with(segments, index, **overrides):
    """`segments` with row `index`'s overrides extended."""
    out = [(dict(row), payload) for row, payload in segments]
    out[index][0].update(overrides)
    return out


def build_mk2_fixtures(image=None):
    """Return [{'name', 'data', 'code'}] for the Mk2 loader.

    `image` is the primary image (default: a RET and three NOPs); the
    valid containers run it.  `code` is the EXE_EXEC_ERR_* name both the
    host validator and the loader refuse the container with (None: valid).
    """
    if image is None:
        image = _image(4)
    zones, segs = MK2_ZONES, MK2_SEGMENTS
    blob = [({}, SEG_PAYLOAD)]
    big = image + bytes(0x2100 - len(image))

    def put(name, value):
        def edit(fields):
            fields[name] = value
        return edit

    def rows(**overrides):
        def edit(fields, rows):
            for key, value in overrides.items():
                index, field = key.split("_", 1)
                rows[int(index[1:])][field] = value(fields, rows) \
                    if callable(value) else value
        return edit

    def case(name, code, **kw):
        kw.setdefault("zones", zones)
        kw.setdefault("segments", segs)
        return (name, mk2_container(image, **kw), code)

    entries = [
        ("mk2-zones.exe", mk2_container(image, zones, segs), None),
        ("mk2-plain.exe", mk2_container(image), None),
        ("mk2-low-stack.exe",
         mk2_container(image, (0, mk2_zone(2, 4, "data"), 0, 0),
                       stack_top=0x4000, stack_size=0x200),
         None),
        # Header: the format-4 checks in the loader's order.
        ("mk2-format-3.exe",
         mk2_container(image, header_edit=put("format_version", 3)),
         "EXE_EXEC_ERR_FORMAT"),
        case("mk2-bad-abi.exe", "EXE_EXEC_ERR_ABI",
             header_edit=put("abi_version", 1)),
        case("mk2-board-mk1.exe", "EXE_EXEC_ERR_BOARD",
             header_edit=put("board", 0)),
        case("mk2-header-size.exe", "EXE_EXEC_ERR_HEADER",
             header_edit=put("header_size", 36)),
        case("mk2-header-reserved.exe", "EXE_EXEC_ERR_HEADER",
             header_edit=put("reserved", 1)),
        case("mk2-page-total.exe", "EXE_EXEC_ERR_SEG_SLOTS",
             header_edit=put("total_segment_pages", 129)),
        case("mk2-table-on-header.exe", "EXE_EXEC_ERR_SEG_TABLE",
             header_edit=put("segment_table_offset", 32)),
        case("mk2-table-on-image.exe", "EXE_EXEC_ERR_SEG_TABLE",
             header_edit=put("segment_table_offset",
                             exepack.MK2_HEADER_SIZE + len(image) - 1)),
        case("mk2-image-on-header.exe", "EXE_EXEC_ERR_FILESIZE",
             header_edit=put("primary_payload_offset", 39)),
        case("mk2-image-wrap.exe", "EXE_EXEC_ERR_FILESIZE",
             header_edit=put("primary_payload_offset", 0xFFFFFFFF)),
        case("mk2-stack-top.exe", "EXE_EXEC_ERR_STACK", zones=(0,) * 4,
             segments=blob, stack_top=0xE002),
        case("mk2-stack-over-top.exe", "EXE_EXEC_ERR_COLLISION",
             zones=(0,) * 4, segments=blob, stack_top=0x0100,
             stack_size=0x0102),
        case("mk2-stack-low.exe", "EXE_EXEC_ERR_COLLISION", zones=(0,) * 4,
             segments=blob, stack_top=0x0180, stack_size=0x0100),
        case("mk2-image-end.exe", "EXE_EXEC_ERR_IMAGE_END", zones=(0,) * 4,
             segments=blob, stack_top=0x0100 + len(image) + 0x0FF,
             stack_size=0x100),
        case("mk2-bss-end.exe", "EXE_EXEC_ERR_BSS_END", zones=(0,) * 4,
             segments=blob, stack_top=0x2000, stack_size=0x1000,
             bss_size=0x1000),
        # Zones: well formed, disjoint, no stack byte, not the entry.
        case("mk2-zone-use.exe", "EXE_EXEC_ERR_ZONE",
             zones=(0xC0 | (1 << 3) | 1, 0, 0, 0), segments=blob),
        case("mk2-zone-empty.exe", "EXE_EXEC_ERR_ZONE",
             zones=(mk2_zone(1, 0, "code"), 0, 0, 0), segments=blob),
        case("mk2-zone-page-7.exe", "EXE_EXEC_ERR_ZONE",
             zones=(mk2_zone(5, 3, "data"), 0, 0, 0), segments=blob),
        case("mk2-zone-overlap.exe", "EXE_EXEC_ERR_ZONE",
             zones=(mk2_zone(1, 2, "code"), mk2_zone(2, 1, "data"), 0, 0),
             segments=blob),
        case("mk2-zone-stack.exe", "EXE_EXEC_ERR_ZONE",
             zones=(mk2_zone(6, 1, "data"), 0, 0, 0), segments=blob),
        case("mk2-zone-low-stack.exe", "EXE_EXEC_ERR_ZONE",
             zones=(mk2_zone(1, 1, "code"), 0, 0, 0), segments=blob,
             stack_top=0x4000, stack_size=0x2100),
        ("mk2-entry-in-zone.exe",
         mk2_container(big, (mk2_zone(1, 2, "code"), 0, 0, 0), blob,
                       entry_offset=0x1F00),
         "EXE_EXEC_ERR_ENTRY"),
        # Rows, in the loader's order.
        case("mk2-row-id.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=_with(segs, 2, id=4)),
        case("mk2-row-far-code.exe", "EXE_EXEC_ERR_SEG_KIND",
             segments=_with(segs, 1, kind=1)),
        case("mk2-row-kind.exe", "EXE_EXEC_ERR_SEG_KIND",
             segments=_with(segs, 0, kind=4)),
        case("mk2-row-empty.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=_with(segs, 4, image_size=0, bss_size=0x20)),
        case("mk2-row-mappable.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=_with(segs, 3, flags=1)),
        case("mk2-row-reserved.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=_with(segs, 4, reserved=0x0100)),
        case("mk2-row-size.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=[({"bss_size": 0xFFFF}, SEG_PAYLOAD)]),
        case("mk2-row-past-file.exe", "EXE_EXEC_ERR_SEGMENT",
             rows_edit=rows(r4_image_size=0x2200)),
        case("mk2-row-wrap.exe", "EXE_EXEC_ERR_SEGMENT",
             rows_edit=rows(r4_payload_offset=0xFFFFFFF0)),
        case("mk2-row-on-header.exe", "EXE_EXEC_ERR_SEGMENT",
             rows_edit=rows(r4_payload_offset=8)),
        case("mk2-row-on-table.exe", "EXE_EXEC_ERR_SEGMENT",
             rows_edit=rows(r3_payload_offset=lambda f, r:
                            f["segment_table_offset"] + 4)),
        case("mk2-row-on-image.exe", "EXE_EXEC_ERR_SEGMENT",
             rows_edit=rows(r3_payload_offset=exepack.MK2_HEADER_SIZE)),
        case("mk2-row-on-row.exe", "EXE_EXEC_ERR_SEGMENT",
             rows_edit=rows(r2_payload_offset=lambda f, r:
                            r[1]["payload_offset"] + 0x17FF)),
        case("mk2-blob-code.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=_with(segs, 4, kind=exepack.KIND_CODE)),
        case("mk2-blob-base.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=_with(segs, 4, link_base=0xA000)),
        case("mk2-row-zone-5.exe", "EXE_EXEC_ERR_ZONE",
             segments=_with(segs, 3, zone=5)),
        case("mk2-row-no-zone.exe", "EXE_EXEC_ERR_ZONE",
             segments=_with(segs, 3, zone=4)),
        case("mk2-code-in-data.exe", "EXE_EXEC_ERR_ZONE",
             segments=_with(segs, 1, zone=3, link_base=0xA000)),
        case("mk2-data-in-code.exe", "EXE_EXEC_ERR_ZONE",
             segments=_with(segs, 3, zone=2, link_base=0x8000)),
        case("mk2-row-base.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=_with(segs, 0, link_base=0x4000)),
        case("mk2-row-width.exe", "EXE_EXEC_ERR_SEGMENT",
             segments=_with(segs, 1, bss_size=0x0801)),
        case("mk2-pages.exe", "EXE_EXEC_ERR_SEG_SLOTS",
             header_edit=put("total_segment_pages", 7)),
    ]
    return [{"name": name, "data": data, "code": code}
            for name, data, code in entries]


def main(argv):
    if len(argv) != 1:
        print(__doc__)
        return 2
    outdir = Path(argv[0])
    outdir.mkdir(parents=True, exist_ok=True)
    fixtures = build_mk2_fixtures()
    for fixture in fixtures:
        (outdir / fixture["name"]).write_bytes(fixture["data"])
    plain = next(f["data"] for f in fixtures if f["name"] == "mk2-plain.exe")
    corrupt = bytearray(plain)
    corrupt[0] ^= 1
    (outdir / "exe-bad-magic.exe").write_bytes(corrupt)
    print("gen_fixtures: wrote %d fixtures to %s" % (len(fixtures), outdir))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
