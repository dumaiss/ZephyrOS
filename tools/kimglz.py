#!/usr/bin/env python3
"""KIMG LZ: a KIMG payload in independent 4 KiB blocks (libgfx
gfx_upload_lz decodes one block into a buffer and streams it).

File: a header of (n + 1) little-endian u16 offsets from the file start,
offset[i] the start of block i and offset[n] the file's length, so
offset[0] / 2 - 1 is the block count; then the blocks.  Block i decodes
to the payload's bytes [4096 i, 4096 (i + 1)) (the last block is the
rest).

Block: byte-aligned LZ, tokens until the end marker.  A token byte has
the literal count in bits 7-4 and the match length minus 4 in bits 3-0;
a nibble of 15 continues with bytes added to it, each 255 continuing.
Then the literal bytes, then a 16-bit little-endian offset: 0 ends the
block, else the match copies (length) bytes from (offset) bytes back in
the block's own output (a match may overlap its destination) and its
length continuation bytes follow the offset.

Usage:
    kimglz.py encode IMAGE.img OUTPUT.lz
    kimglz.py decode INPUT.lz PAYLOAD.bin
"""

import argparse
import struct
import sys

BLOCK = 4096
MIN_MATCH = 4
USE_MATCH = 5   # a shorter match saves a byte at most and costs a token's decode
KIMG_HEADER = 16


def _count(out, value):
    """Append value as 255-continuation length bytes to mutable out; return None.

    Caller supplies a nonnegative integer; final byte is always appended,
    including zero. Values outside byte range can raise ValueError."""
    while value >= 255:
        out.append(255)
        value -= 255
    out.append(value)


def _token(out, literals, length, offset):
    """Append one literal/match token to mutable bytearray out; return None.

    literals is borrowed bytes, length is decoded match length and offset is
    a u16 backward distance; zero offset emits an end token and ignores length.
    Emit literal continuation/data, little-endian offset, then match continuation.
    Caller validates counts; errors can leave out partially appended."""
    lit = len(literals)
    match = length - MIN_MATCH if offset else 0
    out.append((min(lit, 15) << 4) | min(match, 15))
    if lit >= 15:
        _count(out, lit - 15)
    out += literals
    out += struct.pack("<H", offset)
    if offset and match >= 15:
        _count(out, match - 15)


def _longest(data, pos, chains, limit=64):
    """Return (length,backward_offset) for the best earlier four-byte-prefix match.

    data is borrowed bytes, pos is current index, chains maps prefixes to ordered
    earlier positions, limit defaults 64 most recent candidates. Ties retain the
    most recent start. No match returns (0,0). Overlapping matches are allowed;
    caller maintains valid prefix chains. Inputs remain unchanged."""
    best, offset = 0, 0
    end = len(data)
    for start in reversed(chains.get(data[pos:pos + MIN_MATCH], ())[-limit:]):
        n = MIN_MATCH
        while pos + n < end and data[start + n] == data[pos + n]:
            n += 1
        if n > best:
            best, offset = n, pos - start
            if pos + n == end:
                break
    return best, offset


def encode_block(data):
    """Return greedy LZ bytes for borrowed data, ending with zero-offset token.

    Use at most 64 recent prefix matches and one-byte lazy lookahead; emit only
    matches of at least five bytes. Chains/literals/output are local. No input
    length cap is enforced here; encode splits 4096-byte blocks. No file effects.
    Algorithm:
        Maintain four-byte prefix histories only for already accepted positions.
        Speculatively insert pos to compare a match at pos+1; keep it when the
        later match wins, otherwise pop it before ordinary match/literal handling.
        Populate every consumed match position to support later overlapping
        matches, then flush remaining literals with a zero-offset terminal token."""
    # Phase 1: Establish local output, pending literals and accepted-position history.
    out = bytearray()
    chains = {}
    literals = bytearray()
    pos = 0

    def insert(p):
        """Add p to captured chains when four bytes remain in borrowed data.

        Mutates the local prefix-position lists; caller supplies valid nonnegative p.
        Return None; no input data or external state is changed."""
        if p + MIN_MATCH <= len(data):
            chains.setdefault(data[p:p + MIN_MATCH], []).append(p)

    while pos < len(data):
        length, offset = _longest(data, pos, chains)
        # Phase 2: Insert speculatively so lookahead may reference this position.
        if length >= MIN_MATCH and pos + 1 < len(data):
            insert(pos)
            later, later_offset = _longest(data, pos + 1, chains)
            if later > length + 1 and later >= USE_MATCH:
                literals.append(data[pos])
                pos += 1
                length, offset = later, later_offset
            else:
                # Losing lookahead must not leave pos twice in the history.
                chains[data[pos:pos + MIN_MATCH]].pop()
        # Phase 3: Accept match/literal and insert all consumed positions once.
        if length >= USE_MATCH:
            _token(out, literals, length, offset)
            literals = bytearray()
            for p in range(pos, pos + length):
                insert(p)
            pos += length
        else:
            insert(pos)
            literals.append(data[pos])
            pos += 1
    # Phase 4: Flush trailing literals and the mandatory zero-offset end marker.
    _token(out, literals, 0, 0)
    return bytes(out)


def decode_block(block):
    """Decode a complete borrowed LZ block and return immutable output bytes.

    Raise ValueError for bytes after end marker or an offset before output;
    truncated token/continuation/offset accesses can raise IndexError. There is
    no decoded-size cap. Output and cursor are local; no input mutation.
    Algorithm:
        Read token and literal-length continuations, copy literal slice, then
        decode little-endian offset. A zero offset terminates only at exact input
        end. Otherwise decode match length, validate backward reach and copy one
        byte at a time to permit overlapping matches. Failure abandons local
        output; no filesystem cleanup is required."""
    out = bytearray()
    pos = 0
    while True:
        # Phase 1: Decode literal count and copy the token's literal bytes.
        token = block[pos]
        pos += 1
        lit = token >> 4
        if lit == 15:
            while True:
                lit += block[pos]
                pos += 1
                if block[pos - 1] != 255:
                    break
        out += block[pos:pos + lit]
        pos += lit
        # Phase 2: Decode little-endian distance; exact end marker terminates.
        offset = block[pos] | (block[pos + 1] << 8)
        pos += 2
        if not offset:
            if pos != len(block):
                raise ValueError("LZ block: bytes after the end marker")
            return bytes(out)
        # Phase 3: Decode match length and reproduce overlap-safe history bytes.
        length = (token & 15) + MIN_MATCH
        if token & 15 == 15:
            while True:
                length += block[pos]
                pos += 1
                if block[pos - 1] != 255:
                    break
        if offset > len(out):
            raise ValueError("LZ block: offset before the block")
        for _ in range(length):
            out.append(out[-offset])


def encode(payload):
    """Return LZ file bytes for borrowed nonempty payload.

    Split into independent 4096-byte blocks, require 1..255 blocks and total
    encoded file size <=65535 bytes. Emit (N+1) little-endian u16 absolute offsets
    then blocks. ValueError rejects count/size; no input mutation or file writes."""
    blocks = [encode_block(payload[i:i + BLOCK])
              for i in range(0, len(payload), BLOCK)]
    if not blocks or len(blocks) > 255:
        raise ValueError("LZ payload: 1 to 255 blocks")
    at = 2 * (len(blocks) + 1)
    offsets = []
    for block in blocks:
        offsets.append(at)
        at += len(block)
    offsets.append(at)
    if at > 0xFFFF:
        raise ValueError("LZ file over 64 KiB")
    return struct.pack("<%dH" % len(offsets), *offsets) + b"".join(blocks)


def blocks(data):
    """Return borrowed data's block slices after validating the offset table.

    First u16 is table size, so N=first/2-1. Require even first, N>=1, sorted
    offsets and final offset equal file length. Equal offsets are allowed.
    ValueError reports checked inconsistencies; struct.error can precede checks
    for truncated/invalid-size tables. Does not decode blocks or enforce 255 cap."""
    first = struct.unpack_from("<H", data)[0]
    n = first // 2 - 1
    offsets = struct.unpack_from("<%dH" % (n + 1), data)
    if first % 2 or n < 1 or offsets[-1] != len(data) or \
            list(offsets) != sorted(offsets):
        raise ValueError("LZ file: bad block offsets")
    return [data[offsets[i]:offsets[i + 1]] for i in range(n)]


def decode(data):
    """Return concatenated decoded block bytes from borrowed complete LZ data.

    Propagate offset-table and block ValueError/IndexError/struct.error; no
    whole-output size cap or file effects. Each block has independent history."""
    return b"".join(decode_block(b) for b in blocks(data))


def kimg_payload(image):
    """Return image bytes after the 16-byte KIMG header and declared RGB palette.

    Require KIMG magic or raise ValueError. Header shorter than eight bytes can
    raise IndexError; other format/geometry/payload bounds are not validated.
    Palette count is byte 7, at three bytes per entry; input remains unchanged."""
    if image[:4] != b"KIMG":
        raise ValueError("not a KIMG file")
    palette = image[7]
    return image[KIMG_HEADER + 3 * palette:]


def main(argv):
    """Encode KIMG payload or decode LZ for argv excluding program name; return 0.

    Argparse exits 2 for usage. Encode verifies in-memory round trip before
    opening output, raising SystemExit if it differs. Input/output/codec errors
    propagate. Output write truncates existing file and may remain partial;
    no parent creation or atomic replacement. Module CLI description is preserved."""
    parser = argparse.ArgumentParser(prog="kimglz.py", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    for name in ("encode", "decode"):
        p = sub.add_parser(name)
        p.add_argument("source")
        p.add_argument("output")
    args = parser.parse_args(argv)
    with open(args.source, "rb") as handle:
        data = handle.read()
    if args.command == "encode":
        payload = kimg_payload(data)
        result = encode(payload)
        if decode(result) != payload:
            raise SystemExit("kimglz: round trip differs")
    else:
        result = decode(data)
    with open(args.output, "wb") as handle:
        handle.write(result)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
