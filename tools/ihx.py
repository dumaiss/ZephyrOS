#!/usr/bin/env python3
"""Intel HEX and sdldz80 map parsing shared by the KonaOS tools.

The ROM image packer (`tools/pack_image.py`) and the EXE tools
(`tools/exepack.py`, `tools/exemanifest.py`) read the same two linker
outputs: the Intel HEX image and the wide map.  This module owns that
parsing once, so the standalone SDK can ship it and
there is no second implementation to drift.  Python 3 standard library
only: `exepack.py` ships inside the SDK, where the OS tools are absent.

Usage:

    import ihx
    mem = ihx.parse_ihx(ihx_text, multi=False)
    symbols = ihx.parse_map_symbols(map_text)

`parse_ihx` raises `LayoutError` for records outside 0000h-FFFFh, bad
checksums, and conflicting writes to one address.
"""

import re

MEM_TOP = 0x10000

# One map symbol line: an 8-digit hex address, the name, and the optional
# defining-module column (the linker leaves it empty for its synthesized
# s__/l__ area symbols).
SYMBOL_RE = re.compile(r"\s*([0-9A-Fa-f]{8})\s+(\S+)(?:\s+\S+)?\s*$")


class LayoutError(Exception):
    """A linked image violates the KonaOS memory-layout contract."""


def parse_ihx(text, multi=False, top=MEM_TOP):
    """Parse Intel HEX text into an address-to-byte mapping.

    Args:
        text: Borrowed record text; blank lines are ignored, EOF ends parsing.
        multi: If true, values are lists preserving every write in record order;
            otherwise identical writes coalesce and conflicting writes fail.
        top: Exclusive absolute byte-address bound, default 10000h. Extended
            linear-address records contribute high 16 bits before this check.
    Returns:
        dict: New sparse address mapping; no gap filling or input mutation.
    Raises:
        LayoutError: Non-record/malformed hex, length/checksum mismatch,
            unsupported record type, out-of-bound or conflicting data address.
        IndexError: A decoded record is empty or a type 04payload is too short;
            record structure is indexed before those special lengths are checked.
    Algorithm:
        Strip and decode records in input order, then verify length/checksum
        before interpreting type. Data records apply the current high address
        and enforce per-byte bounds before merging/appending bytes. Type 04
        changes the high address; type 01 stops without requiring physical EOF.
        Failure abandons local state; no files or caller buffers are changed."""
    # Phase 1: Initialize sparse output and extended-linear-address state.
    mem = {}
    upper = 0
    for lineno, line in enumerate(text.splitlines(), start=1):
        line = line.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise LayoutError("IHX line %d: not an Intel HEX record" % lineno)
        # Phase 2: Decode and checksum the record before using its payload.
        try:
            raw = bytes.fromhex(line[1:])
        except ValueError:
            raise LayoutError("IHX line %d: malformed record" % lineno)
        length = raw[0]
        if length + 5 != len(raw):
            raise LayoutError("IHX line %d: bad record length" % lineno)
        offset = (raw[1] << 8) | raw[2]
        rectype = raw[3]
        data = raw[4 : 4 + length]
        check = raw[4 + length]
        if (sum(raw[:-1]) + check) & 0xFF != 0:
            raise LayoutError("IHX line %d: checksum mismatch" % lineno)
        # Phase 3: Merge data or update/terminate record interpretation.
        if rectype == 0x00:
            for i, byte in enumerate(data):
                addr = upper + offset + i
                if addr >= top:
                    raise LayoutError(
                        "IHX line %d: address %04X outside the %X-byte space"
                        % (lineno, addr, top)
                    )
                if multi:
                    mem.setdefault(addr, []).append(byte)
                    continue
                if addr in mem and mem[addr] != byte:
                    raise LayoutError(
                        "IHX line %d: conflicting content for %04Xh "
                        "(%02Xh vs %02Xh)" % (lineno, addr, mem[addr], byte)
                    )
                mem[addr] = byte
        elif rectype == 0x01:
            break
        elif rectype == 0x04:
            upper = ((data[0] << 8) | data[1]) << 16
        else:
            raise LayoutError("IHX line %d: unsupported record type %02X"
                              % (lineno, rectype))
    return mem


def parse_map_symbols(text):
    """Return a new name-to-integer-address map from sdldz 80 wide-map text.

    text is borrowed and unchanged. Accept eight-hex-digit address/name rows
    with optional module column; ignore unmatched lines. Repeated symbol names
    keep the last recognized address. There are no file or subprocess effects."""
    symbols = {}
    for line in text.splitlines():
        match = SYMBOL_RE.match(line)
        if match:
            symbols[match.group(2)] = int(match.group(1), 16)
    return symbols
