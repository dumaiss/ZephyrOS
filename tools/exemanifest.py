#!/usr/bin/env python3
"""Generate a EXE v2 manifest from an sdldz80 link map.

The generic `exe_program` rule (the SDK's mk/kos.mk) links a program,
then calls this tool to derive `image_size` and `bss_size` from the map.
No size is ever hand-entered:

    image_size = s__DATA - LOAD_BASE     (the image ends where BSS begins)
    bss_size   = l__DATA                 (the linker's zero-fill length)
    entry_offset = <entry symbol> - LOAD_BASE

The stack size and scratch symbol come from the rule's options or the
SDK defaults.  The output JSON uses the exact key set tools/exepack.py
accepts.  `--segments FILE` merges a JSON list of auxiliary segment
declarations (native CODE/bound DATA linked areas or unbound DATA payload
files resolved against the same objdir).  `--zones SPEC` is the program's
`ZONES=` option (exepack.parse_zones): its zones become the manifest's
`zones` list.

With `--stack-top N` (the program's STACK_TOP=), the manifest
carries `stack_top`; a Mk2 placement (tools/exeplace.py, board mk2)
supplies the zones, the stack top and the CODE and bound DATA rows (id,
kind, name, zone, area, bss_area) and its placed objects and permanent
runs; `--blobs a.bin:b.bin` appends one plain DATA row per payload after
them.

Usage:
    exemanifest.py MAP OUT --name NAME [--entry SYM] [--stack N]
                   [--scratch SYM:SIZE] [--input FILE] [--segments FILE]
                   [--placement FILE] [--zones SPEC] [--stack-top N]
                   [--blobs FILE:FILE]

Reads the map, writes the manifest.  Exit 1 on a geometry error.
"""

import argparse
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import exepack  # noqa: E402
import ihx  # noqa: E402

LOAD_BASE = 0x0100
STACK_TOP = 0xE000


class ManifestError(Exception):
    """Manifest derivation refusal, reported by the CLI before output publication.

    Ordinary Exception message state is owned for the exception's lifetime."""
    pass


def build_manifest(map_path, name, entry, stack_size, scratch, input_name=None,
                   segments_path=None, placement_path=None, zones=None,
                   stack_top=STACK_TOP, blobs=None):
    """Derive an exe-v2 manifest dictionary from linked geometry and placement.

    Args:
        map_path: Readable wide-map path; its basename is retained in the result.
        name: Program name used for metadata and the default IHX basename.
        entry: Linker symbol whose offset is relative to 0100h.
        stack_size: Byte count converted with int; geometry must fit below stack_top.
        scratch: Optional SYMBOL:SIZE text, with base-0 byte size and low-window address.
        input_name: Optional IHX name; a false value derives it from name.
        segments_path: Optional JSON list of auxiliary rows, retained without deep validation.
        placement_path: Optional placement JSON; null leaves ordinary layout intact.
        zones: Optional ZONES declaration text, ignored when Mk2 placement supplies zones.
        stack_top: Exclusive logical stack top, default E000h; None suppresses this check/key.
        blobs: Optional colon-separated file paths appended as unbound DATA rows.
    Returns:
        dict: New manifest; nested placement/list rows may share parsed JSON values.
    Raises:
        ManifestError: Missing/bad linked geometry, scratch, segment/placement input or zones.
        OSError: Map read fails.
        ValueError: stack_size conversion fails.
        KeyError/TypeError: A placement row lacks its expected schema.
    Side effects:
        Reads input files; writes no manifest or payload.
    Algorithm:
        Validate map-derived primary/entry/BSS geometry before constructing metadata.
        Add optional scratch and explicit rows, then merge Mk2 placement as authority
        for zones/stack/segments, refusing competing explicit segments. Parse remaining
        zones, append blobs in declaration order and remove an empty segment list.
        Failures discard local dictionaries; caller owns filesystem publication.

    The format string exe-v2 names the manifest schema; the packed native container
    is format 4. See docs/exe-format.md and docs/sdk.md for architecture/placement."""
    # Phase 1: Derive and check primary/entry/BSS geometry from the map.
    text = Path(map_path).read_text()
    symbols = ihx.parse_map_symbols(text)
    for key in ("s__DATA", "l__DATA", "l__CODE"):
        if key not in symbols:
            raise ManifestError("%s: map has no %s symbol" % (map_path, key))
    if entry not in symbols:
        raise ManifestError("%s: map has no entry symbol %r" % (map_path, entry))
    s_data = symbols["s__DATA"]
    image_size = s_data - LOAD_BASE
    bss_size = symbols["l__DATA"]
    entry_offset = symbols[entry] - LOAD_BASE
    if image_size <= 0:
        raise ManifestError("image_size must be positive (got %d)" % image_size)
    if symbols["l__CODE"] > image_size:
        raise ManifestError(
            "code %d bytes overflows the image %d bytes"
            % (symbols["l__CODE"], image_size))
    if entry_offset < 0 or entry_offset >= image_size:
        raise ManifestError(
            "entry %s at %04Xh is outside the image" % (entry, symbols[entry]))
    if bss_size < 0:
        raise ManifestError("bss_size must be non-negative")
    if stack_top is not None and \
            LOAD_BASE + image_size + bss_size > stack_top - int(stack_size):
        raise ManifestError("image + BSS (%04Xh-%04Xh) collide with the "
                            "%d-byte stack below %04Xh"
                            % (LOAD_BASE, LOAD_BASE + image_size + bss_size
                               - 1, int(stack_size), stack_top))

    # Phase 2: Construct metadata and admit optional scratch/explicit segment rows.
    manifest = {
        "format": "exe-v2",
        "name": name,
        "input": input_name or (os.path.splitext(name)[0] + ".ihx"),
        "map": os.path.basename(map_path),
        "entry": entry,
        "entry_offset": entry_offset,
        "image_size": image_size,
        "bss_size": bss_size,
        "stack_size": int(stack_size),
    }
    if stack_top is not None:
        manifest["stack_top"] = stack_top
    if scratch is not None:
        if ":" not in scratch:
            raise ManifestError("scratch must be SYMBOL:SIZE")
        sym, size = scratch.rsplit(":", 1)
        try:
            size = int(size, 0)
        except ValueError:
            raise ManifestError("scratch size %r is not an integer" % size)
        if sym not in symbols:
            raise ManifestError("scratch symbol %r is missing from the map" % sym)
        addr = symbols[sym]
        if addr < LOAD_BASE or addr + size > 0x2000:
            raise ManifestError(
                "scratch %s at %04Xh size %d leaves the 0100h-1FFFh window"
                % (sym, addr, size))
        manifest["scratch"] = {"symbol": sym, "size": size}
    if segments_path is not None:
        try:
            raw = json.loads(Path(segments_path).read_text())
        except OSError as exc:
            raise ManifestError("cannot read segments: %s" % exc)
        except ValueError as exc:
            raise ManifestError("segments is not valid JSON: %s" % exc)
        if not isinstance(raw, list):
            raise ManifestError("segments must be a JSON list")
        manifest["segments"] = raw
    # A placed program (tools/exeplace.py): its far segments and home zone
    # come from the placement; `null` there means the program fits its
    # bank and links as written.
    # Phase 3: Let accepted Mk2 placement supply segments, runs, zones and stack.
    if placement_path is not None:
        try:
            placement = json.loads(Path(placement_path).read_text())
        except (OSError, ValueError) as exc:
            raise ManifestError("cannot read placement: %s" % exc)
        if placement is not None and placement.get("board") == "mk2":
            if segments_path is not None:
                raise ManifestError("a placed program declares no segments "
                                    "of its own")
            manifest["segments"] = [
                {"id": s["id"], "kind": s["kind"], "name": s["name"],
                 "zone": s["zone"], "area": s["area"],
                 "bss_area": s["bss_area"]} for s in placement["segments"]]
            manifest["placement"] = {"objects": placement["objects"],
                                     "runs": placement["runs"],
                                     "data_only": [
                                         s["id"] for s in
                                         placement["segments"]
                                         if s.get("data_only")]}
            manifest["zones"] = placement["zones"]
            manifest["stack_top"] = placement["stack_top"]
            zones = None
        elif placement is not None:
            raise ManifestError("placement board must be mk2")
    if zones:
        try:
            manifest["zones"] = exepack.parse_zones(zones)
        except exepack.ExeError as exc:
            raise ManifestError(str(exc))
    # BLOBS= payloads: plain DATA rows after every declared segment.
    # Phase 4: Append unbound DATA payload declarations after placed rows.
    for blob in [b for b in (blobs or "").split(":") if b]:
        rows = manifest.setdefault("segments", [])
        rows.append({"id": len(rows) + 1, "kind": "DATA", "input": blob,
                     "bss_size": 0})
    if not manifest.get("segments"):
        manifest.pop("segments", None)
    return manifest


def main(argv):
    """Read argv without program name, derive a manifest and write output JSON.

    Return 1 with stderr diagnostic for ManifestError/OSError/ValueError during
    derivation, otherwise 0. Argparse errors exit 2. The final write is outside
    the handler and propagates errors; it can truncate an existing output and
    is neither atomic nor rolled back. No parent directory is created."""
    parser = argparse.ArgumentParser(prog="exemanifest.py")
    parser.add_argument("map")
    parser.add_argument("output")
    parser.add_argument("--name", required=True)
    parser.add_argument("--entry", default="kos_entry")
    parser.add_argument("--stack", type=int, default=256)
    parser.add_argument("--scratch", default=None)
    parser.add_argument("--input", default=None)
    parser.add_argument("--segments", default=None)
    parser.add_argument("--placement", default=None)
    parser.add_argument("--zones", default=None)
    parser.add_argument("--stack-top", default=STACK_TOP,
                        type=lambda text: int(text, 0))
    parser.add_argument("--blobs", default=None)
    args = parser.parse_args(argv)
    try:
        manifest = build_manifest(args.map, args.name, args.entry,
                                  args.stack, args.scratch, args.input,
                                  args.segments, args.placement,
                                  args.zones, args.stack_top, args.blobs)
    except (ManifestError, OSError, ValueError) as exc:
        print("exemanifest: %s" % exc, file=sys.stderr)
        return 1
    Path(args.output).write_text(json.dumps(manifest, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
