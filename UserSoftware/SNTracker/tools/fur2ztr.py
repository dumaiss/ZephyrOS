#!/usr/bin/env python3
"""Convert Furnace text exports to the Zephyr-80 ZTR tracker format.

The importer intentionally lives on the host.  SNTRACK.COM only sees the
compact, bounded binary structures documented in docs/ZTR-Format.md.
"""

from __future__ import annotations

import argparse
import binascii
import math
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable


MAGIC = b"ZTR1"
VERSION = 1
HEADER_SIZE = 64
CHANNEL_COUNT = 16
MAX_INSTRUMENTS = 16
MAX_PATTERN_LENGTH = 256
PSG_CLOCK = 3_579_545
NOTE_COUNT = 96
# The supplied TI-99 export was authored for Furnace's divided TI PSG clock.
# Afternoon Blend's direct 3.579545 MHz SN76489AN cannot reach its lowest
# nominal notes; +24 semitones reproduces the divisors in Furnace's VGM export
# on the Zephyr card while retaining source note names in sparse events.
DEFAULT_PLAYBACK_TRANSPOSE = 24

MASK_NOTE = 0x80
MASK_INSTRUMENT = 0x40
MASK_VOLUME = 0x20
MASK_EFFECT = 0x10
MASK_OFF = 0x08
MASK_RELEASE = 0x04
MASK_LEGATO = 0x02
MASK_MODIFIERS = 0x01

MOD_RESET = 0x80
MOD_ARP_SET = 0x40
MOD_ARP_CLEAR = 0x20
MOD_HAIRPIN_SET = 0x10
MOD_HAIRPIN_CLEAR = 0x08
MOD_VALID_MASK = MOD_RESET | MOD_ARP_SET | MOD_ARP_CLEAR | MOD_HAIRPIN_SET | MOD_HAIRPIN_CLEAR

MACRO_TYPES = {
    "vol": 1,
    "pitch": 2,
    "arp": 3,
    "duty": 4,
    "phaseReset": 5,
}
MACRO_NAMES = {value: key for key, value in MACRO_TYPES.items()}
MACRO_SEQUENCE = 0
MACRO_ADSR = 1
MACRO_LFO = 2

# ZTR effect identifiers are deliberately independent of the Furnace command
# values.  Only effects with defined player semantics are emitted.
EFFECTS = {
    0x00: (1, "arpeggio"),
    0x0A: (2, "volume slide"),
    0xEA: (3, "legato"),
    0xF9: (4, "one-tick volume decrease"),
    0xFA: (5, "fast volume slide"),
    0xFF: (6, "song stop"),
}
EFFECT_NAMES = {native: name for _, (native, name) in EFFECTS.items()}

INSTRUMENT_ENTRY_SIZE = 16
PATTERN_ENTRY_SIZE = 8

# Header offset of the content CRC-16 (CCITT-FALSE) stamp; zero means
# unprotected (docs/ZTR-Format.md).
CRC_FIELD_OFFSET = 0x16


def content_crc(data: bytes) -> int:
    """Return CCITT-FALSE CRC over fixed ZTR sections, excluding pattern streams.

    Borrow complete data with header offsets at 2Ah/2Ch. Cover header minus CRC
    word, remaining bytes before pattern data, and 192-byte note table. struct.error
    on short header; slice extents are not validated here. No mutation."""
    pattern_data_offset = struct.unpack_from("<H", data, 0x2A)[0]
    note_table_offset = struct.unpack_from("<H", data, 0x2C)[0]
    crc = binascii.crc_hqx(data[:CRC_FIELD_OFFSET], 0xFFFF)
    crc = binascii.crc_hqx(data[CRC_FIELD_OFFSET + 2:pattern_data_offset], crc)
    return binascii.crc_hqx(data[note_table_offset:note_table_offset + NOTE_COUNT * 2], crc)


def stamp_content_crc(data: bytes) -> bytes:
    """Return copied bytes with content CRC stamped little-endian at 16h.

    Zero field before calculation, then store result. Caller supplies complete layout;
    struct.error can reject short input. Original bytes stay unchanged."""
    blob = bytearray(data)
    struct.pack_into("<H", blob, CRC_FIELD_OFFSET, 0)
    struct.pack_into("<H", blob, CRC_FIELD_OFFSET, content_crc(bytes(blob)))
    return bytes(blob)


class ConversionError(ValueError):
    """Input cannot be represented safely in ZTR v1."""


@dataclass(eq=True)
class MacroValue:
    """Mutable signed macro value with fixed-note bool(default false).

    Fixed is meaningful only for arpeggio; dataclass retains values without checks.
    Macro owns/borrows rows for model lifetime, no runtime resource ownership."""
    value: int
    fixed: bool = False


@dataclass(eq=True)
class Macro:
    """Mutable macro kind/mode/timing/loop/release and ordered MacroValue sequence.

    step is ticks/value, delay initial ticks; loop/release -1 mean absent and
    active_release selects note-release jump. Default values list is owned, supplied
    list retained. Encoder validates wire ranges, construction does not."""
    kind: str
    mode: int = MACRO_SEQUENCE
    step: int = 1
    delay: int = 0
    loop: int = -1
    release: int = -1
    active_release: bool = False
    values: list[MacroValue] = field(default_factory=list)


@dataclass(eq=True)
class Instrument:
    """Mutable numbered instrument with name/source_type and macro-kind map.

    number is 0..15 for encoded admission; source_type is source metadata. Default
    macro dict owned, supplied map shared. No validation or playback handle lifetime."""
    number: int
    name: str
    source_type: int = 0
    macros: dict[str, Macro] = field(default_factory=dict)


@dataclass(eq=True)
class Event:
    """Mutable sparse pattern-row note/state/effect record, without implicit validation.

    row is within-pattern index. Optional note/instrument/volume/effect carry presence;
    OFF/release/legato are independent flags until checked. mode_reset/arpeggio/hairpin
    and ceiling encode notation state; None means absent, -1 arp/0 hairpin clear.
    Song pattern lists retain events; compiler may mutate flags before encoding."""
    row: int
    note: int | None = None
    instrument: int | None = None
    volume: int | None = None
    effect: tuple[int, int] | None = None
    note_off: bool = False
    release: bool = False
    legato: bool = False
    mode_reset: bool = False
    arpeggio: int | None = None
    hairpin: int | None = None
    hairpin_ceiling: int | None = None


@dataclass
class Song:
    """Mutable host tracker model shared by importer/compiler/codec.

    Metadata name/author/system, tuning Hz, playback_transpose semitones, tick_rate Hz,
    speed ticks/row and pattern_length rows define timing. source_channels identifies
    original lanes; sound_chips metadata, orders list, (channel,pattern)->Event lists,
    instruments and warnings are owned defaults or retained supplied containers.
    No validation at construction; encoding/decoding/target checks have different
    admission limits. No file/device resources owned."""
    name: str = ""
    author: str = ""
    system: str = ""
    tuning: int = 440
    playback_transpose: int = DEFAULT_PLAYBACK_TRANSPOSE
    tick_rate: int = 60
    speed: int = 6
    pattern_length: int = 64
    source_channels: int = 0
    sound_chips: list[str] = field(default_factory=list)
    orders: list[list[int]] = field(default_factory=list)
    patterns: dict[tuple[int, int], list[Event]] = field(default_factory=dict)
    instruments: list[Instrument] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)


@dataclass
class DecodedZtr:
    """Mutable result retaining Song,file_size bytes and 96-entry divisor note_table.

    Caller owns new decoded model/table; no deep copy or ongoing file resource."""
    song: Song
    file_size: int
    note_table: list[int]


def warning(song: Song, message: str) -> None:
    """Append message text to borrowed song.warnings; return None without printing."""
    song.warnings.append(message)


def parse_int(value: str, context: str, base: int = 10) -> int:
    """Return int(value,base default 10); wrap ValueError as contextual ConversionError."""
    try:
        return int(value, base)
    except ValueError as exc:
        raise ConversionError(f"{context}: invalid number {value!r}") from exc


def parse_macro(song: Song, instrument: int, kind: str, text: str) -> Macro | None:
    """Parse Furnace macro text and return Macro, or None with warning for unknown kind.

    song owns warnings; instrument labels errors, kind selects supported macro type.
    ConversionError rejects mixed/unknown options, numeric/range/length/marker issues.
    Algorithm:
        Strip generator tags and SPEED/DELAY options, retaining selected timing.
        Parse loop/release markers and signed values, decoding fixed-arpeggio flag.
        Expand supported ADSR/LFO backing parameters on host; otherwise retain sequence
        values and validated marker positions. No input-text/value mutation or files; song.warnings may
        remain after later failure. Host parameter-generation assumptions are explicit
        in expand_adsr/expand_lfo; target receives generated sequences."""
    # Phase 1: Admit macro kind and remove generator/timing options.
    if kind not in MACRO_TYPES:
        warning(song, f"instrument {instrument:02X}: unsupported macro {kind}")
        return None

    mode = MACRO_SEQUENCE
    step = 1
    delay = 0
    if "[ADSR]" in text:
        mode = MACRO_ADSR
        text = text.replace("[ADSR]", " ")
    if "[LFO]" in text:
        if mode != MACRO_SEQUENCE:
            raise ConversionError(
                f"instrument {instrument:02X} {kind}: both ADSR and LFO modes"
            )
        mode = MACRO_LFO
        text = text.replace("[LFO]", " ")

    def take_option(match: re.Match[str], option: str) -> str:
        """Parse captured option match, mutate enclosing step/delay and return replacement space.

        option speed selects step, other text selects delay. Require 0..255 or
        ConversionError; final step positivity is checked later. No external effects."""
        nonlocal step, delay
        value = parse_int(
            match.group(1), f"instrument {instrument:02X} {kind} {option}"
        )
        if not 0 <= value <= 255:
            raise ConversionError(
                f"instrument {instrument:02X} {kind}: {option} out of range"
            )
        if option == "speed":
            step = value
        else:
            delay = value
        return " "

    text = re.sub(r"\[SPEED\s+(\d+)\]", lambda m: take_option(m, "speed"), text)
    text = re.sub(r"\[DELAY\s+(\d+)\]", lambda m: take_option(m, "delay"), text)
    if "[" in text or "]" in text:
        raise ConversionError(
            f"instrument {instrument:02X} {kind}: unsupported macro option in {text!r}"
        )

    # Phase 2: Decode markers and signed/fixed-note values in source order.
    values: list[MacroValue] = []
    loop = -1
    release = -1
    for token in text.split():
        markers = ""
        while token and token[0] in "|/":
            markers += token[0]
            token = token[1:]
        if "|" in markers:
            loop = len(values)
        if "/" in markers:
            release = len(values)
        if not token:
            continue
        value = parse_int(token, f"instrument {instrument:02X} {kind}")
        fixed = False
        if kind == "arp":
            unsigned = value & 0xFFFFFFFF
            fixed = bool(unsigned & 0x40000000)
            if fixed:
                value = unsigned & 0x3FFFFFFF
                if value & 0x20000000:
                    value -= 0x40000000
        if not -32768 <= value <= 32767:
            raise ConversionError(
                f"instrument {instrument:02X} {kind}: value {value} is not 16-bit"
            )
        values.append(MacroValue(value, fixed))

    if not values:
        raise ConversionError(f"instrument {instrument:02X} {kind}: empty macro")
    if not 1 <= step <= 255:
        raise ConversionError(
            f"instrument {instrument:02X} {kind}: step length is outside 1..255"
        )
    active_release = release >= 0
    # Phase 3: Expand generator backing parameters or admit sequence indices.
    if mode == MACRO_ADSR:
        # Furnace text exports the current 16-slot generator backing array.
        # ZTR retains only the documented musical parameters, in this order:
        # bottom, top, attack, hold, decay, sustain, sustain time,
        # sustain decay, release.
        if len(values) < 9:
            raise ConversionError(
                f"instrument {instrument:02X} {kind}: ADSR needs 9 parameters"
            )
        values = values[:9]
        return expand_adsr(kind, step, delay, active_release, values)
    elif mode == MACRO_LFO:
        # Furnace's LFO generator uses slots 0/1 and 11..15.  Store a clean
        # bottom/top/speed/shape/phase/loop/global tuple in ZTR.
        if len(values) < 16:
            raise ConversionError(
                f"instrument {instrument:02X} {kind}: LFO needs 16 parameters"
            )
        values = [values[index] for index in (0, 1, 11, 12, 13, 14, 15)]
        return expand_lfo(kind, step, delay, values)

    if loop >= len(values) or release >= len(values):
        raise ConversionError(
            f"instrument {instrument:02X} {kind}: loop/release point is outside macro"
        )
    if len(values) > 65535:
        raise ConversionError(f"instrument {instrument:02X} {kind}: macro too long")
    return Macro(kind, mode, step, delay, loop, release, active_release, values)


def scale_generator_value(bottom: int, top: int, accumulator: int, maximum: int) -> int:
    """Return saturated signed-16 interpolation between bottom/top by accumulator/maximum.

    Caller supplies positive maximum; zero divides by zero. No mutation."""
    value = bottom + ((top - bottom) * accumulator + maximum // 2) // maximum
    return max(-32768, min(32767, value))


def expand_adsr(
    kind: str,
    step: int,
    delay: int,
    active_release: bool,
    parameters: list[MacroValue],
) -> Macro:
    """Return native sequence Macro for nine normalized Furnace ADSR parameters.

    kind/step/delay/active_release are retained; parameters supplies MacroValues for
    bottom,top,attack,hold,decay,sustain,sustain-time,sustain-decay,release. Reject
    non-0..255 envelope controls with ConversionError; input list unchanged.
    Expand attack/hold, decay/timed sustain, optional sustain decay and release tail.
    Loop points at held boundary; release starts from actual held accumulator, with
    zero-level release pointing at existing value. No files/playback/mutation.

    Algorithm:
        Admit controls, generate attack/hold and decay/timed sustain, then
        optional sustain-decay. Capture held loop boundary before release tail,
        continue release from actual accumulator and handle existing zero tail."""

    # Phase 1: Admit normalized envelope controls before generating samples.
    bottom, top, attack, hold, decay, sustain, sustain_time, sustain_decay, release_rate = (
        item.value for item in parameters
    )
    for label, value in (
        ("attack", attack),
        ("hold", hold),
        ("decay", decay),
        ("sustain", sustain),
        ("sustain time", sustain_time),
        ("sustain decay", sustain_decay),
        ("release", release_rate),
    ):
        if not 0 <= value <= 255:
            raise ConversionError(f"{kind} ADSR {label} is outside 0..255")

    # Phase 2: Generate attack/hold followed by decay/timed sustain.
    output: list[MacroValue] = []
    accumulator = 0
    if attack:
        while accumulator < 255:
            accumulator = min(255, accumulator + attack)
            output.append(MacroValue(scale_generator_value(bottom, top, accumulator, 255)))
    else:
        output.append(MacroValue(bottom))
    output.extend(MacroValue(top) for _ in range(hold))

    if decay:
        while accumulator > sustain:
            accumulator = max(sustain, accumulator - decay)
            output.append(MacroValue(scale_generator_value(bottom, top, accumulator, 255)))
    else:
        accumulator = sustain
        output.append(MacroValue(scale_generator_value(bottom, top, accumulator, 255)))
    output.extend(
        MacroValue(scale_generator_value(bottom, top, accumulator, 255))
        for _ in range(sustain_time)
    )

    if sustain_decay:
        while accumulator > 0:
            accumulator = max(0, accumulator - sustain_decay)
            output.append(MacroValue(scale_generator_value(bottom, top, accumulator, 255)))
    # Phase 3: Capture actual held value/loop boundary after sustain decay.
    held_value = scale_generator_value(bottom, top, accumulator, 255)
    if not output or output[-1].value != held_value:
        output.append(MacroValue(held_value))
    loop = len(output) - 1

    # Phase 4: Continue release from held accumulator, handling existing zero tail.
    release_position = len(output)
    # Passive release reaches this tail after the sustain-decay section, so
    # continue from the accumulator actually held at that boundary.
    release_accumulator = accumulator
    if release_rate:
        while release_accumulator > 0:
            release_accumulator = max(0, release_accumulator - release_rate)
            output.append(
                MacroValue(
                    scale_generator_value(bottom, top, release_accumulator, 255)
                )
            )
    else:
        output.append(MacroValue(scale_generator_value(bottom, top, release_accumulator, 255)))
    if release_position == len(output):
        # A zero sustain level has no generated release steps.  Point release
        # at the existing held zero instead of one value past the sequence.
        release_position = len(output) - 1
    return Macro(
        kind,
        MACRO_SEQUENCE,
        step,
        delay,
        loop,
        release_position,
        active_release,
        output,
    )


def expand_lfo(kind: str, step: int, delay: int, parameters: list[MacroValue]) -> Macro:
    """Return one native sequence cycle from seven Furnace LFO parameter values.

    kind/step/delay retained. Require phase 0..1023,speed 0..32767,shape triangle/
    saw/square(0..2),nonglobal; otherwise ConversionError. Source-loop input ignored.
    Algorithm:
        Derive cycle length as 1024/gcd(1024,speed), or one for speed zero. Advance
        phase before each sample, compute waveform and signed-scaled/clamped value,
        then return looping sequence with no release. Input values unchanged; no I/O."""

    # Phase 1: Admit normalized generator shape/phase/speed parameters.
    bottom, top, speed, shape, phase, _source_loop, global_flag = (
        item.value for item in parameters
    )
    if not 0 <= phase <= 1023 or not 0 <= speed <= 32767:
        raise ConversionError(f"{kind} LFO phase/speed is out of range")
    if shape not in (0, 1, 2):
        raise ConversionError(f"{kind} LFO shape {shape} is unsupported")
    if global_flag:
        raise ConversionError(f"{kind} LFO global mode is unsupported")
    # Phase 2: Derive exact modular phase cycle length before generating values.
    if speed == 0:
        cycle_length = 1
    else:
        cycle_length = 1024 // math.gcd(1024, speed)
    output: list[MacroValue] = []
    accumulator = phase
    # Phase 3: Advance phase, evaluate waveform and return looping native sequence.
    for _ in range(cycle_length):
        accumulator = (accumulator + speed) & 1023
        if shape == 0:
            waveform = accumulator * 2 if accumulator <= 512 else (1024 - accumulator) * 2
        elif shape == 1:
            waveform = accumulator
        else:
            waveform = 1023 if accumulator >= 512 else 0
        output.append(MacroValue(scale_generator_value(bottom, top, waveform, 1023)))
    return Macro(kind, MACRO_SEQUENCE, step, delay, 0, -1, False, output)


def parse_note(token: str, context: str) -> tuple[int | None, bool, bool]:
    """Return (note_index_or_None,off_bool,release_bool) from Furnace note token.

    Recognize .../OFF/===; uppercase pitch C-0..B-7 maps 0..95. context labels
    ConversionError for invalid/out-of-range note. No mutation."""
    if token == "...":
        return None, False, False
    if token == "OFF":
        return None, True, False
    if token == "===":
        return None, False, True
    match = re.fullmatch(r"([A-G])([#-])(-?\d+)", token)
    if not match:
        raise ConversionError(f"{context}: invalid note {token!r}")
    semitone = {
        "C": 0,
        "D": 2,
        "E": 4,
        "F": 5,
        "G": 7,
        "A": 9,
        "B": 11,
    }[match.group(1)]
    if match.group(2) == "#":
        semitone += 1
    octave = int(match.group(3))
    note = octave * 12 + semitone
    if not 0 <= note < NOTE_COUNT:
        raise ConversionError(f"{context}: note {token} is outside C-0..B-7")
    return note, False, False


def parse_cell(
    song: Song, cell: str, order: int, pattern: int, row: int, channel: int
) -> Event | None:
    """Return sparse Event or None from NOTE INSTRUMENT VOLUME EFFECT text.

    Borrow song/cell; order/pattern/row/channel label diagnostics and row is retained.
    Admit instrument 0..15/volume 0..15 and translate supported effect IDs; unsupported
    effect appends warning and is omitted. ConversionError rejects shape/value syntax.
    No file effects; warning list can change even when event becomes empty."""
    fields = cell.strip().split()
    context = (
        f"order {order:02X} pattern {pattern:02X} "
        f"row {row:02X} channel {channel:02X}"
    )
    if len(fields) != 4:
        raise ConversionError(f"{context}: expected NOTE INSTRUMENT VOLUME EFFECT")
    note_text, instrument_text, volume_text, effect_text = fields
    note, note_off, release = parse_note(note_text, context)

    instrument = None
    if instrument_text != "..":
        instrument = parse_int(instrument_text, context, 16)
        if not 0 <= instrument < MAX_INSTRUMENTS:
            raise ConversionError(f"{context}: instrument exceeds 0F")

    volume = None
    if volume_text != "..":
        volume = parse_int(volume_text, context, 16)
        if not 0 <= volume <= 15:
            raise ConversionError(f"{context}: SN76489 volume exceeds 0F")

    effect = None
    if effect_text != "....":
        if not re.fullmatch(r"[0-9A-Fa-f]{4}", effect_text):
            raise ConversionError(f"{context}: invalid effect {effect_text!r}")
        furnace_effect = int(effect_text[:2], 16)
        parameter = int(effect_text[2:], 16)
        if furnace_effect not in EFFECTS:
            warning(
                song,
                f"{context}: "
                f"unsupported effect {effect_text.upper()}",
            )
        else:
            effect = (EFFECTS[furnace_effect][0], parameter)

    if (
        note is None
        and instrument is None
        and volume is None
        and effect is None
        and not note_off
        and not release
    ):
        return None
    return Event(row, note, instrument, volume, effect, note_off, release)


def parse_furnace(path: Path) -> Song:
    """Read UTF-8 Path export and return admitted Song with sparse patterns/macros.

    Wrap OSError as ConversionError; decoding errors propagate. Reject bad header,
    missing name/chips/order geometry, inconsistent rows/patterns/instrument use.
    Algorithm:
        Scan sections to collect song/chips/instruments and order tables/blocks; parse
        macros while inside instruments. Validate scalar timing and contiguous order/
        chip channel counts before rows. Decode each order's cells, coalesce repeated
        channel-pattern keys only when equal, then sort/uniquify instruments and check
        references. Host import rate is 1..1000 Hz, not target player admission. No
        output file; failures abandon local Song with possible warnings."""
    # Phase 1: Read/identify export and collect section/instrument/order metadata.
    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise ConversionError(f"cannot read {path}: {exc}") from exc
    if not lines or lines[0].strip() != "# Furnace Text Export":
        raise ConversionError(f"{path}: not a Furnace text export")

    song = Song()
    section = ""
    current_instrument: Instrument | None = None
    order_rows: dict[int, list[int]] = {}
    order_blocks: dict[int, list[str]] = {}
    current_order: int | None = None

    for line_number, line in enumerate(lines, 1):
        stripped = line.strip()
        if stripped.startswith("# ") and not stripped.startswith("## "):
            section = stripped[2:]
            current_instrument = None
            continue

        if section == "Song Information":
            match = re.match(r"- (name|author|system|tuning):\s*(.*)$", stripped)
            if match:
                key, value = match.groups()
                if key == "tuning":
                    song.tuning = parse_int(value, f"line {line_number} tuning")
                else:
                    setattr(song, key, value)
            continue

        if section == "Sound Chips":
            if line.startswith("- "):
                song.sound_chips.append(line[2:].strip())
            continue

        if section == "Instruments":
            heading = re.match(r"## ([0-9A-Fa-f]{2}):\s*(.*)$", stripped)
            if heading:
                number = int(heading.group(1), 16)
                if number >= MAX_INSTRUMENTS:
                    raise ConversionError(
                        f"line {line_number}: instrument {number:02X} exceeds ZTR limit"
                    )
                current_instrument = Instrument(number, heading.group(2))
                song.instruments.append(current_instrument)
                continue
            if current_instrument is not None:
                type_match = re.match(r"- type:\s*(\d+)$", stripped)
                if type_match:
                    current_instrument.source_type = int(type_match.group(1))
                    continue
                macro_match = re.match(r"- ([A-Za-z][A-Za-z0-9]*):\s*(.*)$", stripped)
                if macro_match and macro_match.group(1) not in ("type", "macros"):
                    kind, macro_text = macro_match.groups()
                    macro = parse_macro(song, current_instrument.number, kind, macro_text)
                    if macro is not None:
                        current_instrument.macros[kind] = macro
            continue

        if section != "Subsongs":
            continue

        property_match = re.match(
            r"- (tick rate|speeds|pattern length):\s*(.*)$", stripped
        )
        if property_match:
            key, value = property_match.groups()
            if key == "tick rate":
                song.tick_rate = parse_int(value, f"line {line_number} tick rate")
            elif key == "pattern length":
                song.pattern_length = parse_int(
                    value, f"line {line_number} pattern length"
                )
            else:
                speeds = value.split()
                if not speeds:
                    raise ConversionError(f"line {line_number}: empty speed list")
                song.speed = parse_int(speeds[0], f"line {line_number} speed")
                if len(speeds) > 1:
                    warning(song, "multiple Furnace groove speeds are unsupported; using first")
            continue

        order_match = re.match(r"([0-9A-Fa-f]{2})\s*\|\s*((?:[0-9A-Fa-f]{2}\s*)+)$", stripped)
        if order_match and current_order is None:
            order_number = int(order_match.group(1), 16)
            order_rows[order_number] = [
                int(item, 16) for item in order_match.group(2).split()
            ]
            continue

        block_match = re.match(r"----- ORDER ([0-9A-Fa-f]{2})$", stripped)
        if block_match:
            current_order = int(block_match.group(1), 16)
            if current_order in order_blocks:
                raise ConversionError(
                    f"line {line_number}: duplicate ORDER {current_order:02X} block"
                )
            order_blocks[current_order] = []
            continue
        if current_order is not None and re.match(r"[0-9A-Fa-f]{2}\s*\|", stripped):
            order_blocks[current_order].append(stripped)

    # Phase 2: Admit timing/chip/channel and contiguous order/block geometry.
    if not song.name:
        raise ConversionError("Song Information has no name")
    if not 1 <= song.tick_rate <= 1000:
        raise ConversionError("tick rate is outside 1..1000 Hz")
    if not 1 <= song.speed <= 255:
        raise ConversionError("speed is outside 1..255")
    if not 1 <= song.pattern_length <= MAX_PATTERN_LENGTH:
        raise ConversionError(
            f"pattern length is outside 1..{MAX_PATTERN_LENGTH}"
        )
    if not order_rows:
        raise ConversionError("no order list found")
    expected_orders = list(range(max(order_rows) + 1))
    if sorted(order_rows) != expected_orders:
        raise ConversionError("order numbers must be contiguous from 00")
    song.source_channels = len(order_rows[0])
    if not 1 <= song.source_channels <= CHANNEL_COUNT:
        raise ConversionError("source channel count is outside 1..16")
    if any(len(row) != song.source_channels for row in order_rows.values()):
        raise ConversionError("order rows have inconsistent channel counts")
    song.orders = [
        order_rows[index] + [0xFF] * (CHANNEL_COUNT - song.source_channels)
        for index in expected_orders
    ]
    sn_chips = [name for name in song.sound_chips if "SN76489" in name.upper()]
    if not song.sound_chips:
        raise ConversionError("no Sound Chips entries found")
    unsupported_chips = [name for name in song.sound_chips if name not in sn_chips]
    if unsupported_chips:
        raise ConversionError(
            "unsupported sound chip(s): " + ", ".join(unsupported_chips)
        )
    if len(sn_chips) * 4 != song.source_channels:
        raise ConversionError(
            f"{len(sn_chips)} SN76489 instance(s) provide {len(sn_chips) * 4} "
            f"channels, but the order list has {song.source_channels}"
        )

    if sorted(order_blocks) != expected_orders:
        missing = sorted(set(expected_orders) - set(order_blocks))
        raise ConversionError(
            "pattern blocks do not match orders"
            + (f"; missing {','.join(f'{item:02X}' for item in missing)}" if missing else "")
        )

    # Phase 3: Decode sparse cells and require repeated channel-pattern consistency.
    for order_number in expected_orders:
        rows = order_blocks[order_number]
        if len(rows) != song.pattern_length:
            raise ConversionError(
                f"ORDER {order_number:02X}: expected {song.pattern_length} rows, got {len(rows)}"
            )
        seen_rows: set[int] = set()
        per_channel = [[] for _ in range(song.source_channels)]
        for row_line in rows:
            row_text, separator, cell_text = row_line.partition("|")
            if not separator:
                raise ConversionError(f"ORDER {order_number:02X}: malformed row")
            row = int(row_text.strip(), 16)
            if row in seen_rows or row >= song.pattern_length:
                raise ConversionError(
                    f"ORDER {order_number:02X}: duplicate/out-of-range row {row:02X}"
                )
            seen_rows.add(row)
            cells = cell_text.split("|")
            if len(cells) != song.source_channels:
                raise ConversionError(
                    f"order {order_number:02X} row {row:02X}: expected "
                    f"{song.source_channels} cells, got {len(cells)}"
                )
            for channel, cell in enumerate(cells):
                event = parse_cell(
                    song,
                    cell,
                    order_number,
                    song.orders[order_number][channel],
                    row,
                    channel,
                )
                if event is not None:
                    per_channel[channel].append(event)

        for channel in range(song.source_channels):
            pattern_number = song.orders[order_number][channel]
            key = (channel, pattern_number)
            if key in song.patterns and song.patterns[key] != per_channel[channel]:
                raise ConversionError(
                    f"channel {channel:02X} pattern {pattern_number:02X} has conflicting data"
                )
            song.patterns[key] = per_channel[channel]

    # Phase 4: Sort/uniquify instruments and reject undefined event references.
    song.instruments.sort(key=lambda item: item.number)
    if len({item.number for item in song.instruments}) != len(song.instruments):
        raise ConversionError("duplicate instrument number")
    defined_instruments = {item.number for item in song.instruments}
    for (channel, pattern), events in song.patterns.items():
        for event in events:
            if (
                event.instrument is not None
                and event.instrument not in defined_instruments
            ):
                raise ConversionError(
                    f"pattern {pattern:02X} row {event.row:02X} "
                    f"channel {channel:02X}: undefined instrument "
                    f"{event.instrument:02X}"
                )
    return song


def encode_macro(macro: Macro) -> bytes:
    """Return little-endian macro header/flagged signed-value bytes from borrowed Macro.

    Validate step/delay,count,loop/release/active-release and signed values/fixed arp.
    ConversionError reports checked refusal; unknown kind/unsupported wire integers
    may raise KeyError/struct.error. Mode itself is serialized, not admitted here."""
    if not 1 <= macro.step <= 255 or not 0 <= macro.delay <= 255:
        raise ConversionError(f"macro {macro.kind}: timing value out of range")
    if not macro.values or len(macro.values) > 0xFFFF:
        raise ConversionError(f"macro {macro.kind}: value count is outside 1..65535")
    if macro.loop >= len(macro.values) or macro.release >= len(macro.values):
        raise ConversionError(f"macro {macro.kind}: loop/release point is outside macro")
    if macro.active_release and macro.release < 0:
        raise ConversionError(f"macro {macro.kind}: active release has no release point")
    flags = 1 if macro.active_release else 0
    output = bytearray(
        struct.pack(
            "<BBBBBBHHH",
            MACRO_TYPES[macro.kind],
            macro.mode,
            flags,
            macro.step,
            macro.delay,
            0,
            macro.loop if macro.loop >= 0 else 0xFFFF,
            macro.release if macro.release >= 0 else 0xFFFF,
            len(macro.values),
        )
    )
    for value in macro.values:
        if not -32768 <= value.value <= 32767:
            raise ConversionError(f"macro {macro.kind}: value is not signed 16-bit")
        if value.fixed and macro.kind != "arp":
            raise ConversionError(f"macro {macro.kind}: fixed-note flag is only valid for arp")
        output += struct.pack("<Bh", 1 if value.fixed else 0, value.value)
    return bytes(output)


def event_mask(event: Event) -> int:
    """Return presence bitmask from borrowed Event fields, distinguishing None from clears."""
    mask = 0
    if event.note is not None:
        mask |= MASK_NOTE
    if event.instrument is not None:
        mask |= MASK_INSTRUMENT
    if event.volume is not None:
        mask |= MASK_VOLUME
    if event.effect is not None:
        mask |= MASK_EFFECT
    if event.note_off:
        mask |= MASK_OFF
    if event.release:
        mask |= MASK_RELEASE
    if event.legato:
        mask |= MASK_LEGATO
    if event.mode_reset or event.arpeggio is not None or event.hairpin is not None:
        mask |= MASK_MODIFIERS
    return mask


def modifier_bytes(event: Event) -> bytes:
    """Return modifier flag/payload bytes for borrowed Event or raise ConversionError.

    Arp -1 clears, 0..255 sets packed nibbles. Hairpin zero clears, nonzero -15..15
    requires ceiling 0..15; signed rate stores low byte. Algorithm: accumulate reset,
    arp then hairpin payload in flag-defined order, reject contradictory flags, return
    immutable bytes. No event mutation/files."""
    # Phase 1: Distinguish absent controls from explicit reset/clear operations.
    flags = MOD_RESET if event.mode_reset else 0
    payload = bytearray()
    if event.arpeggio is not None:
        if event.arpeggio == -1:
            flags |= MOD_ARP_CLEAR
        elif 0 <= event.arpeggio <= 0xFF:
            flags |= MOD_ARP_SET
            payload.append(event.arpeggio)
        else:
            raise ConversionError("event arpeggio must be packed nibbles or -1")
    # Phase 2: Append signed hairpin rate/ceiling only for an active set.
    if event.hairpin is not None:
        if event.hairpin == 0:
            flags |= MOD_HAIRPIN_CLEAR
        elif -15 <= event.hairpin <= 15:
            if event.hairpin_ceiling is None or not 0 <= event.hairpin_ceiling <= 15:
                raise ConversionError("active hairpin requires a level ceiling in 0..15")
            flags |= MOD_HAIRPIN_SET
            payload.append(event.hairpin & 0xFF)
            payload.append(event.hairpin_ceiling)
        else:
            raise ConversionError("event hairpin rate is outside -15..15")
    # Phase 3: Refuse contradictory flags before returning ordered wire payload.
    if flags & MOD_ARP_SET and flags & MOD_ARP_CLEAR:
        raise ConversionError("event cannot set and clear arpeggio together")
    if flags & MOD_HAIRPIN_SET and flags & MOD_HAIRPIN_CLEAR:
        raise ConversionError("event cannot set and clear hairpin together")
    return bytes((flags,)) + bytes(payload)


def encode_pattern(events: Iterable[Event]) -> bytes:
    """Return sparse row/mask/field bytes for borrowed ordered events iterable.

    Skip mask-zero events; do not sort rows or validate all note/instrument/volume
    ranges. Require legato note and no OFF/release combination, encode modifiers.
    ConversionError/byte ValueError propagate; local partial buffer discarded. No files."""
    output = bytearray()
    for event in events:
        mask = event_mask(event)
        if not mask:
            continue
        output += bytes((event.row, mask))
        if event.note is not None:
            output.append(event.note)
        if event.instrument is not None:
            output.append(event.instrument)
        if event.volume is not None:
            output.append(event.volume)
        if event.effect is not None:
            output += bytes(event.effect)
        if event.legato and event.note is None:
            raise ConversionError("legato flag requires a note")
        if event.legato and (event.note_off or event.release):
            raise ConversionError("legato note cannot also be OFF/release")
        if mask & MASK_MODIFIERS:
            output += modifier_bytes(event)
    return bytes(output)


def build_note_table(tuning: int, playback_transpose: int) -> list[int]:
    """Return 96 SN divisors for tuning Hz and playback_transpose semitones.

    Require tuning 1..2000/transpose -128..127 or ConversionError. Use fixed PSG clock,
    round frequency formula and clamp divisors 1..1023; no input mutation/files."""
    if not 1 <= tuning <= 2000:
        raise ConversionError("tuning is outside 1..2000 Hz")
    if not -128 <= playback_transpose <= 127:
        raise ConversionError("playback transpose is outside -128..127 semitones")
    result = []
    for note in range(NOTE_COUNT):
        midi_note = note + 12 + playback_transpose  # ZTR C-0 is MIDI C0.
        frequency = tuning * (2.0 ** ((midi_note - 69) / 12.0))
        divisor = int(round(PSG_CLOCK / (32.0 * frequency)))
        result.append(max(1, min(1023, divisor)))
    return result


def pattern_layout(song: Song) -> list[tuple[int, int]]:
    """Return channel-pattern keys in first-use order, then unselected keys sorted.

    Borrow song orders/patterns. Deduplicate known keys; missing/FF order selections
    are omitted. This groups refill streams by order without changing model."""
    layout: list[tuple[int, int]] = []
    placed: set[tuple[int, int]] = set()
    for order in song.orders:
        for channel, pattern in enumerate(order):
            key = (channel, pattern)
            if key in song.patterns and key not in placed:
                layout.append(key)
                placed.add(key)
    layout += sorted(key for key in song.patterns if key not in placed)
    return layout


def encode_ztr(song: Song) -> bytes:
    """Return canonical CRC-stamped ZTR v1 bytes from borrowed Song.

    ConversionError rejects metadata NUL, macro/event/note-table refusal or total
    size >65535; byte/struct/key errors can precede final size check. No full model
    validation: callers use decode/round-trip. No input mutation/output files.
    Algorithm:
        Intern UTF-8 NUL-terminated metadata and instrument names in first-seen order.
        Emit order rows, fixed-order macro data and instrument directory with absolute
        u16 offsets. Lay out pattern directory/streams in first-use order, append
        96-divisor table, then construct zero-reserved 64-byte header and content CRC.
        Macro offsets and counts use little-endian wire fields; streams are excluded
        from content CRC. Local buffers are discarded on failure. See docs/ZTR-Format.md."""
    # Phase 1: Intern metadata before computing absolute section offsets.
    string_pool = bytearray(b"\0")
    string_offsets: dict[str, int] = {"": 0}

    def add_string(value: str) -> int:
        """Return pool-relative offset for metadata value, interning into captured local pool.

        UTF-8 encode, reject embedded NUL with ConversionError, retain first occurrence.
        Mutate local string_pool/string_offsets only; no files."""
        if value in string_offsets:
            return string_offsets[value]
        encoded = value.encode("utf-8")
        if b"\0" in encoded:
            raise ConversionError("metadata strings may not contain NUL")
        offset = len(string_pool)
        string_pool.extend(encoded + b"\0")
        string_offsets[value] = offset
        return offset

    add_string(song.name)
    add_string(song.author)
    add_string(song.system)
    for instrument in song.instruments:
        add_string(instrument.name)

    # Phase 2: Lay out orders, fixed-order macro bytes and instrument directory.
    strings_offset = HEADER_SIZE
    order_offset = strings_offset + len(string_pool)
    order_data = b"".join(bytes(row) for row in song.orders)
    instrument_dir_offset = order_offset + len(order_data)
    macro_data_offset = instrument_dir_offset + len(song.instruments) * INSTRUMENT_ENTRY_SIZE

    macro_data = bytearray()
    instrument_macro_offsets: dict[tuple[int, str], int] = {}
    for instrument in song.instruments:
        for kind in MACRO_TYPES:
            macro = instrument.macros.get(kind)
            if macro is not None:
                instrument_macro_offsets[(instrument.number, kind)] = (
                    macro_data_offset + len(macro_data)
                )
                macro_data += encode_macro(macro)

    instrument_dir = bytearray()
    for instrument in song.instruments:
        macro_offsets = [
            instrument_macro_offsets.get((instrument.number, kind), 0)
            for kind in MACRO_TYPES
        ]
        name_offset = strings_offset + string_offsets[instrument.name]
        instrument_dir += struct.pack(
            "<BBH5HBB",
            instrument.number,
            instrument.source_type & 0xFF,
            name_offset,
            *macro_offsets,
            0,
            0,
        )

    # Phase 3: Keep first-used pattern streams together behind their directory.
    pattern_keys = pattern_layout(song)
    pattern_dir_offset = macro_data_offset + len(macro_data)
    pattern_data_offset = pattern_dir_offset + len(pattern_keys) * PATTERN_ENTRY_SIZE
    pattern_data = bytearray()
    pattern_dir = bytearray()
    for channel, pattern_number in pattern_keys:
        events = song.patterns[(channel, pattern_number)]
        encoded = encode_pattern(events)
        pattern_dir += struct.pack(
            "<BBHHH",
            channel,
            pattern_number,
            pattern_data_offset + len(pattern_data),
            len(encoded),
            len(events),
        )
        pattern_data += encoded

    # Phase 4: Append divisor table and enforce complete 16-bit file extent.
    note_table_offset = pattern_data_offset + len(pattern_data)
    note_table = struct.pack(
        "<96H", *build_note_table(song.tuning, song.playback_transpose)
    )
    file_size = note_table_offset + len(note_table)
    if file_size > 0xFFFF:
        raise ConversionError(f"ZTR output is {file_size} bytes; v1 limit is 65535")

    # Phase 5: Encode header geometry and stamp fixed-section CRC last.
    header = bytearray(HEADER_SIZE)
    struct.pack_into("<4sBBBB", header, 0, MAGIC, VERSION, HEADER_SIZE, 0, CHANNEL_COUNT)
    struct.pack_into("<HBB", header, 8, song.tick_rate, song.speed, song.source_channels)
    struct.pack_into(
        "<HHHHHHI",
        header,
        12,
        song.pattern_length,
        len(song.orders),
        len(pattern_keys),
        len(song.instruments),
        song.tuning,
        0,
        PSG_CLOCK,
    )
    struct.pack_into(
        "<11H",
        header,
        28,
        strings_offset + string_offsets[song.name],
        strings_offset + string_offsets[song.author],
        strings_offset + string_offsets[song.system],
        order_offset,
        instrument_dir_offset,
        macro_data_offset,
        pattern_dir_offset,
        pattern_data_offset,
        note_table_offset,
        file_size,
        len(string_pool),
    )
    struct.pack_into(
        "<BBBB", header, 50, CHANNEL_COUNT, INSTRUMENT_ENTRY_SIZE, PATTERN_ENTRY_SIZE, NOTE_COUNT
    )
    struct.pack_into("<b", header, 54, song.playback_transpose)
    return stamp_content_crc(
        header
        + string_pool
        + order_data
        + instrument_dir
        + macro_data
        + pattern_dir
        + pattern_data
        + note_table
    )


def checked_slice(data: bytes, offset: int, length: int, label: str) -> bytes:
    """Return borrowed data slice after nonnegative offset/length/file-bound checks.

    label identifies ConversionError; slice type follows input. No mutation."""
    if offset < 0 or length < 0 or offset + length > len(data):
        raise ConversionError(f"{label} is outside file bounds")
    return data[offset : offset + length]


def read_string(data: bytes, offset: int, limit: int, label: str) -> str:
    """Return UTF-8 NUL-terminated metadata at offset before limit.

    Require HEADER_SIZE<=offset<limit and terminator within pool; ConversionError
    wraps bound/termination/Unicode failures. No data mutation."""
    if not HEADER_SIZE <= offset < limit:
        raise ConversionError(f"{label} string offset is outside string pool")
    end = data.find(b"\0", offset, limit)
    if end < 0:
        raise ConversionError(f"{label} string is not terminated in string pool")
    try:
        return data[offset:end].decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ConversionError(f"{label} is not valid UTF-8") from exc


def decode_macro(data: bytes, offset: int, limit: int, expected_kind: str) -> Macro:
    """Return new Macro decoded at absolute offset before macro-section limit.

    Borrow bytes, require expected_kind wire type, supported mode/flags/timing/count,
    loop/release bounds and fixed-value flags. ConversionError rejects checked shape/
    section bounds; unknown expected_kind KeyError. No input mutation/files.

    Algorithm:
        Bound fixed header and admit kind/mode/timing/loop/release fields before
        variable values. Require full value extent inside macro limit, decode
        signed values and fixed-note flags, then return local Macro."""
    # Phase 1: Bound header and admit type/timing/release metadata.
    header = checked_slice(data, offset, 12, f"{expected_kind} macro")
    kind_number, mode, flags, step, delay, reserved, loop, release, count = struct.unpack(
        "<BBBBBBHHH", header
    )
    if kind_number != MACRO_TYPES[expected_kind]:
        raise ConversionError(f"{expected_kind} macro type mismatch")
    if mode not in (MACRO_SEQUENCE, MACRO_ADSR, MACRO_LFO) or reserved:
        raise ConversionError(f"{expected_kind} macro has unsupported mode/reserved bits")
    if flags & ~1 or not 1 <= step <= 255 or not count:
        raise ConversionError(f"{expected_kind} macro has invalid flags/timing/count")
    if loop != 0xFFFF and loop >= count:
        raise ConversionError(f"{expected_kind} macro loop is outside values")
    if release != 0xFFFF and release >= count:
        raise ConversionError(f"{expected_kind} macro release is outside values")
    if flags & 1 and release == 0xFFFF:
        raise ConversionError(f"{expected_kind} macro active release has no release point")
    if offset + 12 + count * 3 > limit:
        raise ConversionError(f"{expected_kind} macro extends beyond macro section")
    # Phase 2: Bound complete value extent before signed-value/flag decoding.
    raw_values = checked_slice(data, offset + 12, count * 3, f"{expected_kind} values")
    values = []
    for value_flags, value in struct.iter_unpack("<Bh", raw_values):
        if value_flags & ~1 or (value_flags & 1 and expected_kind != "arp"):
            raise ConversionError(f"{expected_kind} macro value has invalid flags")
        values.append(MacroValue(value, bool(value_flags & 1)))
    return Macro(
        expected_kind,
        mode,
        step,
        delay,
        -1 if loop == 0xFFFF else loop,
        -1 if release == 0xFFFF else release,
        bool(flags & 1),
        values,
    )


def decode_pattern(data: bytes, offset: int, length: int, count: int, pattern_length: int) -> list[Event]:
    """Return ordered Event list from bounded sparse stream, admitting exact count/length.

    Args are borrowed data,absolute offset,byte length,event count and pattern_length
    rows. ConversionError rejects truncation, nonincreasing/out-of-range rows,
    inconsistent presence/modifier flags or field ranges; input unchanged.
    Algorithm:
        Bound stream then consume declared event headers, validating row/mask before
        optional fields. Read effect/modifier payload in mask order with checked byte
        helper, validate signed hairpin and note/instrument/volume ranges, append local
        Event and advance previous_row. Require exact cursor exhaustion after count;
        no partial result/publication on error."""
    # Phase 1: Bound stream and validate each increasing row/presence mask.
    stream = checked_slice(data, offset, length, "pattern stream")
    cursor = 0
    events: list[Event] = []
    previous_row = -1
    for _ in range(count):
        if cursor + 2 > len(stream):
            raise ConversionError("truncated pattern event header")
        row, mask = stream[cursor], stream[cursor + 1]
        cursor += 2
        if row >= pattern_length or row <= previous_row:
            raise ConversionError("pattern rows are out of range or not increasing")
        if not mask:
            raise ConversionError("pattern event has invalid presence mask")
        if (mask & MASK_NOTE) and (mask & (MASK_OFF | MASK_RELEASE)):
            raise ConversionError("pattern event combines a note with OFF/release")
        if (mask & MASK_OFF) and (mask & MASK_RELEASE):
            raise ConversionError("pattern event combines OFF and release")
        if (mask & MASK_LEGATO) and not (mask & MASK_NOTE):
            raise ConversionError("pattern legato flag has no note")

        def byte(label: str) -> int:
            """Return next captured stream byte and increment cursor; ConversionError on exhaustion."""
            nonlocal cursor
            if cursor >= len(stream):
                raise ConversionError(f"truncated pattern {label}")
            result = stream[cursor]
            cursor += 1
            return result

        # Phase 2: Consume optional fields in wire order, then admit their ranges.
        note = byte("note") if mask & MASK_NOTE else None
        instrument = byte("instrument") if mask & MASK_INSTRUMENT else None
        volume = byte("volume") if mask & MASK_VOLUME else None
        effect = None
        if mask & MASK_EFFECT:
            effect = (byte("effect"), byte("effect parameter"))
            if effect[0] not in EFFECT_NAMES:
                raise ConversionError(f"unsupported ZTR effect id {effect[0]}")
        mode_reset = False
        arpeggio = None
        hairpin = None
        hairpin_ceiling = None
        if mask & MASK_MODIFIERS:
            modifier_flags = byte("modifier flags")
            if modifier_flags & ~MOD_VALID_MASK:
                raise ConversionError("pattern modifier has reserved flags set")
            if modifier_flags & MOD_ARP_SET and modifier_flags & MOD_ARP_CLEAR:
                raise ConversionError("pattern modifier sets and clears arpeggio")
            if modifier_flags & MOD_HAIRPIN_SET and modifier_flags & MOD_HAIRPIN_CLEAR:
                raise ConversionError("pattern modifier sets and clears hairpin")
            mode_reset = bool(modifier_flags & MOD_RESET)
            if modifier_flags & MOD_ARP_SET:
                arpeggio = byte("arpeggio offsets")
            elif modifier_flags & MOD_ARP_CLEAR:
                arpeggio = -1
            if modifier_flags & MOD_HAIRPIN_SET:
                encoded_rate = byte("hairpin rate")
                hairpin = encoded_rate - 256 if encoded_rate >= 128 else encoded_rate
                hairpin_ceiling = byte("hairpin ceiling")
                if hairpin == 0 or not -15 <= hairpin <= 15:
                    raise ConversionError("pattern hairpin rate is outside -15..15")
                if hairpin_ceiling > 15:
                    raise ConversionError("pattern hairpin ceiling exceeds 0F")
            elif modifier_flags & MOD_HAIRPIN_CLEAR:
                hairpin = 0
        if note is not None and note >= NOTE_COUNT:
            raise ConversionError("pattern note is outside table")
        if instrument is not None and instrument >= MAX_INSTRUMENTS:
            raise ConversionError("pattern instrument exceeds 0F")
        if volume is not None and volume > 15:
            raise ConversionError("pattern volume exceeds 0F")
        # Phase 3: Retain admitted event only after all payload fields pass.
        events.append(Event(
            row=row,
            note=note,
            instrument=instrument,
            volume=volume,
            effect=effect,
            note_off=bool(mask & MASK_OFF),
            release=bool(mask & MASK_RELEASE),
            legato=bool(mask & MASK_LEGATO),
            mode_reset=mode_reset,
            arpeggio=arpeggio,
            hairpin=hairpin,
            hairpin_ceiling=hairpin_ceiling,
        ))
        previous_row = row
    # Phase 4: Require declared event count to consume exact stream length.
    if cursor != len(stream):
        raise ConversionError("pattern stream length does not match event count")
    return events


def decode_ztr(data: bytes) -> DecodedZtr:
    """Return DecodedZtr for borrowed complete ZTR v1 bytes after host admission.

    ConversionError rejects header/CRC/size/range/section/macro/pattern/divisor failures;
    no input mutation/files. Rate admission is 1..1000 Hz; no target playback proof.
    Algorithm:
        Decode fixed header, identity/clock/reserved and optional nonzero CRC first.
        Check exact file size, scalar/table widths and monotonic section offsets.
        Read strings/orders, then instruments/macros, then bounded pattern directory/
        streams. Require final 192-byte note table to end exactly at file size and
        divisors 1..1023. Some global relationships/overlapping macro/pattern slices
        are not exhaustively checked; round-trip checks caller model equality separately."""
    # Phase 1: Decode/admit identity, reserved bytes, optional CRC and scalar widths.
    if len(data) < HEADER_SIZE:
        raise ConversionError("ZTR file is shorter than its header")
    magic, version, header_size, flags, channel_count = struct.unpack_from("<4sBBBB", data, 0)
    if magic != MAGIC or version != VERSION or header_size != HEADER_SIZE:
        raise ConversionError("not a supported ZTR v1 file")
    if flags or channel_count != CHANNEL_COUNT:
        raise ConversionError("unsupported ZTR flags/channel count")
    tick_rate, speed, source_channels = struct.unpack_from("<HBB", data, 8)
    (
        pattern_length,
        order_count,
        pattern_count,
        instrument_count,
        tuning,
        stamped_crc,
        psg_clock,
    ) = struct.unpack_from("<HHHHHHI", data, 12)
    (
        title_offset,
        author_offset,
        system_offset,
        order_offset,
        instrument_dir_offset,
        macro_data_offset,
        pattern_dir_offset,
        pattern_data_offset,
        note_table_offset,
        file_size,
        string_pool_size,
    ) = struct.unpack_from("<11H", data, 28)
    order_entry_size, instrument_entry_size, pattern_entry_size, note_count = struct.unpack_from(
        "<BBBB", data, 50
    )
    playback_transpose = struct.unpack_from("<b", data, 54)[0]
    if any(data[55:64]) or psg_clock != PSG_CLOCK:
        raise ConversionError("unsupported ZTR reserved data/PSG clock")
    if stamped_crc and stamped_crc != content_crc(data):
        raise ConversionError(
            f"ZTR content CRC mismatch: stored {stamped_crc:04X}, computed {content_crc(data):04X}"
        )
    if file_size != len(data):
        raise ConversionError(f"header size {file_size} does not match file size {len(data)}")
    if (
        not 1 <= tick_rate <= 1000
        or not 1 <= speed <= 255
        or not 1 <= source_channels <= CHANNEL_COUNT
        or not 1 <= pattern_length <= MAX_PATTERN_LENGTH
        or not order_count
        or instrument_count > MAX_INSTRUMENTS
        or not 1 <= tuning <= 2000
    ):
        raise ConversionError("ZTR header value is out of range")
    if (
        order_entry_size != CHANNEL_COUNT
        or instrument_entry_size != INSTRUMENT_ENTRY_SIZE
        or pattern_entry_size != PATTERN_ENTRY_SIZE
        or note_count != NOTE_COUNT
    ):
        raise ConversionError("ZTR structure sizes are unsupported")
    # Phase 2: Establish monotonic section geometry before following offsets.
    expected_offsets = [
        HEADER_SIZE,
        order_offset,
        instrument_dir_offset,
        macro_data_offset,
        pattern_dir_offset,
        pattern_data_offset,
        note_table_offset,
        file_size,
    ]
    if expected_offsets != sorted(expected_offsets):
        raise ConversionError("ZTR section offsets are not monotonic")
    checked_slice(data, HEADER_SIZE, string_pool_size, "string pool")
    if HEADER_SIZE + string_pool_size != order_offset:
        raise ConversionError("string pool size does not reach order section")

    # Phase 3: Decode string/order/instrument models with bounded macro slices.
    song = Song(
        name=read_string(data, title_offset, order_offset, "title"),
        author=read_string(data, author_offset, order_offset, "author"),
        system=read_string(data, system_offset, order_offset, "system"),
        tuning=tuning,
        playback_transpose=playback_transpose,
        tick_rate=tick_rate,
        speed=speed,
        pattern_length=pattern_length,
        source_channels=source_channels,
    )
    order_bytes = checked_slice(
        data, order_offset, order_count * CHANNEL_COUNT, "order list"
    )
    song.orders = [
        list(order_bytes[index : index + CHANNEL_COUNT])
        for index in range(0, len(order_bytes), CHANNEL_COUNT)
    ]
    if order_offset + len(order_bytes) != instrument_dir_offset:
        raise ConversionError("order list does not reach instrument directory")

    instrument_bytes = checked_slice(
        data,
        instrument_dir_offset,
        instrument_count * INSTRUMENT_ENTRY_SIZE,
        "instrument directory",
    )
    seen_instruments: set[int] = set()
    for values in struct.iter_unpack("<BBH5HBB", instrument_bytes):
        number, source_type, name_offset, *tail = values
        macro_offsets = tail[:5]
        flags_value, reserved_value = tail[5:]
        if number in seen_instruments or number >= MAX_INSTRUMENTS:
            raise ConversionError("duplicate/out-of-range instrument")
        if flags_value or reserved_value:
            raise ConversionError("instrument has unsupported flags")
        seen_instruments.add(number)
        instrument = Instrument(
            number,
            read_string(data, name_offset, order_offset, "instrument"),
            source_type,
        )
        for kind, offset in zip(MACRO_TYPES, macro_offsets):
            if offset:
                if not macro_data_offset <= offset < pattern_dir_offset:
                    raise ConversionError("macro offset is outside macro section")
                instrument.macros[kind] = decode_macro(
                    data, offset, pattern_dir_offset, kind
                )
        song.instruments.append(instrument)

    # Phase 4: Admit each pattern directory key and bounded sparse stream.
    pattern_bytes = checked_slice(
        data, pattern_dir_offset, pattern_count * PATTERN_ENTRY_SIZE, "pattern directory"
    )
    if pattern_dir_offset + len(pattern_bytes) != pattern_data_offset:
        raise ConversionError("pattern directory does not reach pattern data")
    for channel, pattern, offset, length, count in struct.iter_unpack(
        "<BBHHH", pattern_bytes
    ):
        if channel >= CHANNEL_COUNT or (channel, pattern) in song.patterns:
            raise ConversionError("duplicate/out-of-range pattern directory key")
        if not pattern_data_offset <= offset <= note_table_offset:
            raise ConversionError("pattern offset is outside pattern data")
        if offset + length > note_table_offset:
            raise ConversionError("pattern extends beyond pattern data")
        song.patterns[(channel, pattern)] = decode_pattern(
            data, offset, length, count, pattern_length
        )

    # Phase 5: Require final divisor-table extent/ranges before returning result.
    note_bytes = checked_slice(data, note_table_offset, NOTE_COUNT * 2, "note table")
    if note_table_offset + len(note_bytes) != file_size:
        raise ConversionError("note table does not end at file size")
    note_table = list(struct.unpack("<96H", note_bytes))
    if any(not 1 <= divisor <= 1023 for divisor in note_table):
        raise ConversionError("note table contains a divisor outside 1..1023")
    return DecodedZtr(song, file_size, note_table)


def note_name(note: int) -> str:
    """Return tracker pitch spelling from integer note using modulo/division; no range validation."""
    names = ("C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-")
    return f"{names[note % 12]}{note // 12}"


def format_event(event: Event) -> str:
    """Return diagnostic note/instrument/volume/effect/modifier text for borrowed Event.

    Algorithm: choose note/OFF/release/empty precedence, format optional numeric fields,
    then append legato/reset/arpeggio/hairpin labels in fixed order. No validation,
    mutation or output printing."""
    # Phase 1: Choose display event precedence, then format optional numeric fields.
    if event.note is not None:
        note = note_name(event.note)
    elif event.note_off:
        note = "OFF"
    elif event.release:
        note = "==="
    else:
        note = "..."
    instrument = ".." if event.instrument is None else f"{event.instrument:02X}"
    volume = ".." if event.volume is None else f"{event.volume:02X}"
    if event.effect is None:
        effect = "...."
    else:
        effect = f"Z{event.effect[0]:X}{event.effect[1]:02X}"
    # Phase 2: Append notation-mode labels in deterministic display order.
    modifiers = []
    if event.legato:
        modifiers.append("legato")
    if event.mode_reset:
        modifiers.append("reset")
    if event.arpeggio == -1:
        modifiers.append("arp=off")
    elif event.arpeggio is not None:
        modifiers.append(f"arp={event.arpeggio >> 4},{event.arpeggio & 15}")
    if event.hairpin == 0:
        modifiers.append("hairpin=hold")
    elif event.hairpin is not None:
        modifiers.append(f"hairpin={event.hairpin:+d}/{event.hairpin_ceiling}")
    suffix = " [" + " ".join(modifiers) + "]" if modifiers else ""
    return f"{note} {instrument} {volume} {effect}{suffix}"


def print_summary(song: Song, size: int | None = None) -> None:
    """Print Song metadata/counts to stdout and warnings to stderr; return None.

    size optionally adds file bytes. No model mutation; stream errors may follow
    partial output. Does not validate/play the song."""
    suffix = f", {size} bytes" if size is not None else ""
    event_count = sum(len(events) for events in song.patterns.values())
    print(f"{song.name} — {song.author}")
    print(f"system: {song.system}")
    print(f"target playback transpose: {song.playback_transpose:+d} semitones")
    print(
        f"tick {song.tick_rate} Hz, speed {song.speed}, rows {song.pattern_length}, "
        f"orders {len(song.orders)}, source channels {song.source_channels}/16{suffix}"
    )
    print(
        f"instruments {len(song.instruments)}, pattern streams {len(song.patterns)}, "
        f"sparse events {event_count}, tuning A4={song.tuning} Hz"
    )
    if song.sound_chips:
        print("sound chips: " + ", ".join(song.sound_chips))
    if song.warnings:
        for item in song.warnings:
            print(f"WARNING: {item}", file=sys.stderr)
    else:
        print("warnings: none")


def dump_ztr(decoded: DecodedZtr) -> None:
    """Print summary,instruments,orders and sorted patterns from borrowed DecodedZtr.

    No mutation/files; malformed model mode index or output errors may propagate."""
    song = decoded.song
    print_summary(song, decoded.file_size)
    print("\nInstruments:")
    for instrument in song.instruments:
        macro_text = ", ".join(
            f"{kind}:{('seq', 'adsr', 'lfo')[macro.mode]}/{len(macro.values)}"
            for kind, macro in instrument.macros.items()
        ) or "none"
        print(f"  {instrument.number:02X} {instrument.name}: {macro_text}")
    print("\nOrders:")
    for number, order in enumerate(song.orders):
        print(f"  {number:02X} | " + " ".join(f"{value:02X}" for value in order))
    print("\nPatterns:")
    for (channel, pattern), events in sorted(song.patterns.items()):
        print(f"  channel {channel:02X} pattern {pattern:02X} ({len(events)} events)")
        for event in events:
            print(f"    {event.row:02X} | {format_event(event)}")


def validate_round_trip(source: Song, decoded: Song) -> None:
    """Return None when selected source/decoded Song fields compare equal.

    Raise ConversionError at first difference. sound_chips/warnings are deliberately
    excluded; no note-table comparison or target execution. Inputs unchanged."""
    fields = (
        "name",
        "author",
        "system",
        "tuning",
        "playback_transpose",
        "tick_rate",
        "speed",
        "pattern_length",
        "source_channels",
        "orders",
        "patterns",
        "instruments",
    )
    for field_name in fields:
        if getattr(source, field_name) != getattr(decoded, field_name):
            raise ConversionError(f"round-trip mismatch in {field_name}")


def build_argument_parser() -> argparse.ArgumentParser:
    """Return configured argparse parser using preserved module description/help literals.

    No argument parsing/files yet; modes validate/dump are mutually exclusive."""
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--validate", metavar="FURNACE-TEXT", type=Path)
    mode.add_argument("--dump", metavar="ZTR", type=Path)
    parser.add_argument("source", nargs="?", type=Path)
    parser.add_argument("output", nargs="?", type=Path)
    parser.add_argument(
        "--strict", action="store_true", help="treat importer warnings as errors"
    )
    parser.add_argument(
        "--transpose",
        type=int,
        metavar="SEMITONES",
        help=f"target playback transpose (default: {DEFAULT_PLAYBACK_TRANSPOSE:+d})",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    """Run import/validate/dump for argv(None uses process arguments), returning 0/1.

    Argparse exits 2. Catch ConversionError/OSError to stderr/status 1; other internal
    wire/type/Unicode errors can propagate. No output writes in validate/dump.
    Algorithm:
        Separate dump-only mode and reject conflicting arguments. Parse source and
        optional transpose, encode/decode and compare model before strict-warning
        admission. Print summary before deciding validate-only versus output path.
        Write final bytes only after checks; write may truncate/leave partial output
        and no directory creation/atomic replacement/rollback occurs. Host validity
        remains separate from target rate/hardware acceptance."""
    # Phase 1: Separate dump-only mode from source import/validation.
    args = build_argument_parser().parse_args(argv)
    try:
        if args.dump:
            if args.source or args.output or args.transpose is not None:
                raise ConversionError(
                    "--dump does not accept source/output/transpose arguments"
                )
            data = args.dump.read_bytes()
            dump_ztr(decode_ztr(data))
            return 0

        source_path = args.validate or args.source
        if source_path is None:
            raise ConversionError("provide a Furnace text export or use --dump")
        if args.validate and (args.source or args.output):
            raise ConversionError("--validate takes exactly one Furnace text path")
        # Phase 2: Encode/decode/compare before strict-warning or output admission.
        song = parse_furnace(source_path)
        if args.transpose is not None:
            song.playback_transpose = args.transpose
        data = encode_ztr(song)
        decoded = decode_ztr(data)
        validate_round_trip(song, decoded.song)
        if args.strict and song.warnings:
            raise ConversionError(f"conversion produced {len(song.warnings)} warning(s)")
        print_summary(song, len(data))
        if args.validate:
            print("validation: parse, encode, bounds check, and decode passed")
            return 0
        # Phase 3: Publish only after validation; filesystem writes are not atomic.
        output_path = args.output or source_path.with_suffix(".ztr")
        output_path.write_bytes(data)
        print(f"wrote {output_path}")
        return 0
    except (ConversionError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
