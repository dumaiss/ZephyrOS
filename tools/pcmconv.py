#!/usr/bin/env python3
"""Convert audio to the KonaOS PCM v1 format (docs/snd-sdk.md section 12)
and back.

    pcmconv.py IN.wav|IN.mp3|... [-o OUT.pcm] [--codec u8|dpcm4]
               [--title TEXT] [--rate HZ] [--gain DB | --normalize]
               [--dither tpdf|none] [--seed N]
    pcmconv.py IN.pcm -o OUT.pcm --codec u8|dpcm4   (re-encode, exact)
    pcmconv.py --info FILE.pcm
    pcmconv.py --to-wav FILE.pcm [-o OUT.wav]

Codec u8 stores the 8-bit samples as they are; codec dpcm4 stores them
losslessly as 4-bit deltas in 256-sample blocks, about half the size (a
block that would not shrink is stored raw).

Decoding, down-mixing to mono (the channels' average) and resampling
(with its anti-alias low-pass) are FFmpeg's, run through subprocess and streamed as 32-bit
float mono at the target rate; the 8-bit quantization (gain, TPDF dither,
clipping) is done here, chunk by chunk, so a song is never held in
memory.  Without FFmpeg, a PCM WAV whose rate already equals the target
is still converted with the standard library alone.

The dither generator is seeded (--seed, default 1), so one input and one
set of options always produce the same bytes.

Exit status: 0 on success, 1 for a conversion error, 2 for bad usage.
"""

import argparse
import array
import math
import os
import random
import shutil
import struct
import subprocess
import sys
import wave

MAGIC = b"KPCM"
VERSION = 1
CODEC_U8 = 0
CODEC_DPCM4 = 1
CODECS = {"u8": CODEC_U8, "dpcm4": CODEC_DPCM4}
BLOCK = 256              # samples per DPCM4 block (one ring page)
BLOCK_RAW = 0
BLOCK_DPCM4 = 1
HEADER_SIZE = 512
NAME_OFFSET = 32
NAME_SIZE = 64
DEFAULT_RATE = 16000
RATE_MIN = 4000          # the player's range (kos/snd.h SND_PCM_RATE_*)
RATE_MAX = 24000
CHUNK = 16384            # samples per processing chunk


class ConvError(Exception):
    """PCM admission/conversion refusal carrying an ordinary Exception message."""
    pass


def encode_title(title):
    """Return (CP850 title bytes,lossy_bool), replacing unsupported characters.

    Truncate stored name to 63 bytes; lossy tests the whole original title, not
    only the retained prefix. No NUL padding or external state changes."""
    name = title.encode("cp850", "replace")[:NAME_SIZE - 1]
    try:
        title.encode("cp850")
        return name, False
    except UnicodeEncodeError:
        return name, True


def pack_header(rate, samples, title, codec=CODEC_U8, payload=None):
    """Return a zero-filled 512-byte little-endian PCM v1 header.

    rate is Hz, samples is decoded count, title is CP850-converted text; codec
    defaults U8 and payload byte count defaults to samples. Set mono/8-bit and
    header offset/size 512; name starts at byte 32. No semantic range validation;
    struct.error can reject unrepresentable values."""
    name, _lossy = encode_title(title)
    header = bytearray(HEADER_SIZE)
    struct.pack_into("<4sBBBBIIIIHHI", header, 0, MAGIC, VERSION, codec,
                     1, 8, rate, samples,
                     samples if payload is None else payload,
                     HEADER_SIZE, HEADER_SIZE, 0, 0)
    header[NAME_OFFSET:NAME_OFFSET + len(name)] = name
    return bytes(header)


def parse_header(raw):
    """Return decoded metadata from borrowed PCM header bytes, without mutation.

    Require at least 512 bytes, KPCM identity, version 1, mono/8-bit, known codec,
    512 offset/size and U8 payload==samples. Name must contain NUL within 64 bytes
    at offset 32. ConvError refuses these checks; rate range, flags/reserved,
    remaining padding and payload bytes are not validated here."""
    if len(raw) < HEADER_SIZE:
        raise ConvError("file is shorter than the 512-byte header")
    (magic, version, codec, channels, bits, rate, samples, payload,
     offset, size, flags, _reserved) = struct.unpack_from(
         "<4sBBBBIIIIHHI", raw, 0)
    if magic != MAGIC:
        raise ConvError("not a KonaOS PCM file (magic %r)" % magic)
    if (version, channels, bits) != (VERSION, 1, 8) or \
            codec not in CODECS.values():
        raise ConvError("unsupported PCM v%d codec %d, %d ch, %d bit"
                        % (version, codec, channels, bits))
    if (codec == CODEC_U8 and payload != samples) or \
            offset != HEADER_SIZE or size != HEADER_SIZE:
        raise ConvError("inconsistent header (payload %d, samples %d, "
                        "offset %d, size %d)"
                        % (payload, samples, offset, size))
    field = raw[NAME_OFFSET:NAME_OFFSET + NAME_SIZE]
    if b"\0" not in field:
        raise ConvError("song name is not NUL-terminated")
    name = field.split(b"\0", 1)[0].decode("cp850")
    return {"rate": rate, "samples": samples, "payload": payload,
            "offset": offset, "flags": flags, "name": name, "codec": codec}


def encode_block(block, pred):
    """Return stored raw/DPCM4 bytes for a caller-supplied 256-sample block.

    block supplies byte-valued samples; pred is preceding predictor (initially
    80h). Encode -7..7 modular deltas as nibbles; nibble 8 escapes to full sample.
    Pack high nibble first, pad odd nibble count with zero. Use raw kind 0 when
    body exceeds 254 bytes, otherwise kind 1/body-length-minus-one. No block-size
    validation; invalid/empty arbitrary input can raise byte conversion errors.
    Input is unchanged; updated predictor is not returned (caller uses last sample).

    Algorithm:
        Walk samples against the previous predictor, selecting short modular delta
        or escape/sample nibbles. Pad a half-byte tail, choose raw fallback when
        compressed body exceeds 254 bytes, otherwise emit length-prefixed body."""
    # Phase 1: Encode predictor-relative deltas or full-sample escapes.
    nibbles = []
    for sample in block:
        delta = (sample - pred) & 0xFF
        if delta <= 7 or delta >= 0xF9:
            nibbles.append(delta & 0x0F)
        else:
            nibbles.extend((8, sample >> 4, sample & 0x0F))
        pred = sample
    # Phase 2: Pad half-byte tail and choose raw versus compressed body.
    if len(nibbles) & 1:
        nibbles.append(0)
    if len(nibbles) // 2 > 254:
        return bytes([BLOCK_RAW]) + bytes(block)
    body = bytes((nibbles[i] << 4) | nibbles[i + 1]
                 for i in range(0, len(nibbles), 2))
    return bytes([BLOCK_DPCM4, len(body) - 1]) + body


def decode_block(data, at, pred):
    """Return (decoded_sample_bytes,next_offset) for block at data[at].

    pred is preceding sample predictor; data is borrowed and unchanged. Raw kind
    returns up to 256 sliced bytes without checking truncation. DPCM4 reads the
    length-prefixed body and decodes 256 samples, high nibble first; unused tail
    nibbles are not validated. ConvError rejects unknown kind; truncated indexed
    accesses raise IndexError. No file effects beyond local output buffer.

    Algorithm:
        Dispatch raw kind before compressed-body length/cursor setup. Consume
        high/low nibbles until 256 samples, applying escape or modular predictor
        delta. Return next stored-block offset without validating unused padding."""
    # Phase 1: Dispatch raw blocks before compressed length/cursor setup.
    kind = data[at]
    if kind == BLOCK_RAW:
        return bytes(data[at + 1:at + 1 + BLOCK]), at + 1 + BLOCK
    if kind != BLOCK_DPCM4:
        raise ConvError("unknown DPCM4 block kind %d at %d" % (kind, at))
    length = data[at + 1] + 1
    body = data[at + 2:at + 2 + length]
    out = bytearray()
    nib = 0

    def take():
        """Return next high-then-low nibble from captured body and advance nib.

        Caller ensures enough body bytes; IndexError propagates on truncation."""
        nonlocal nib
        byte = body[nib >> 1]
        value = (byte >> 4) if (nib & 1) == 0 else (byte & 0x0F)
        nib += 1
        return value

    # Phase 2: Decode high/low nibbles and advance predictor for 256 samples.
    while len(out) < BLOCK:
        n = take()
        if n == 8:
            pred = (take() << 4) | take()
        else:
            pred = (pred + (n ^ 8) - 8) & 0xFF
        out.append(pred)
    return bytes(out), at + 2 + length


class Dpcm4Writer:
    """Mutable DPCM4 encoder borrowing an output handle until caller closes it.

    handle is the borrowed writer; pending owns unencoded samples; pred is last
    encoded sample (initially 80h). size counts submitted encoded bytes; blocks
    and raw_blocks count submissions. close pads the final block but does not
    close/flush handle. State/writes are not transactional; short counts ignored."""

    def __init__(self, handle):
        """Borrow handle and initialize pending buffer, predictor 80h and zero counters."""
        self.handle = handle
        self.pending = bytearray()
        self.pred = 0x80
        self.size = 0
        self.raw_blocks = 0
        self.blocks = 0

    def write(self, data):
        """Append sample bytes and submit every complete 256-sample block; return None.

        Remove pending block only after _block returns. A write exception can leave
        advanced counters/predictor with unchanged pending bytes. Caller owns handle."""
        self.pending.extend(data)
        while len(self.pending) >= BLOCK:
            self._block(bytes(self.pending[:BLOCK]))
            del self.pending[:BLOCK]

    def _block(self, block):
        """Encode nonempty 256-byte block against pred and write to borrowed handle.

        Return None. Predictor/block counters advance before write, size afterward;
        errors can leave partial output and advanced state. No flush; short count ignored."""
        stored = encode_block(block, self.pred)
        self.pred = block[-1]
        self.blocks += 1
        self.raw_blocks += stored[0] == BLOCK_RAW
        self.handle.write(stored)
        self.size += len(stored)

    def close(self):
        """Pad pending bytes with last sample to 256 and submit once; return None.

        Clear pending only after success. Empty pending is a no-op; no handle close/flush."""
        if self.pending:
            last = self.pending[-1]
            self._block(bytes(self.pending) +
                        bytes([last]) * (BLOCK - len(self.pending)))
            self.pending = bytearray()


class U8Writer:
    """Mutable raw writer borrowing handle, with size counting submitted bytes.

    Handle stays caller-owned; no buffering/validation/cleanup. Short counts ignored."""
    def __init__(self, handle):
        """Borrow binary handle and initialize submitted payload size to zero."""
        self.handle = handle
        self.size = 0

    def write(self, data):
        """Submit data and increment size by its length; return None.

        Ignore short count; an exception can leave partial bytes without size update."""
        self.handle.write(data)
        self.size += len(data)

    def close(self):
        """Return None without flushing or closing the borrowed handle."""
        pass


def payload_samples(handle, info):
    """Yield decoded byte chunks from borrowed seekable handle according to info.

    Seek to 512. info supplies samples/payload/codec. U8 reads <=65536 bytes per
    chunk; DPCM4 reads its entire encoded payload then yields blocks trimmed to
    declared samples. Predictor starts 80h. ConvError reports early EOF; malformed
    blocks can raise IndexError. Extra/trailing bytes are ignored. Handle position
    changes; caller owns closure and already yielded bytes cannot be rolled back."""
    left = info["samples"]
    handle.seek(HEADER_SIZE)
    if info["codec"] == CODEC_U8:
        while left:
            data = handle.read(min(left, 65536))
            if not data:
                raise ConvError("the payload ends early")
            left -= len(data)
            yield data
        return
    data = handle.read(info["payload"])
    at = 0
    pred = 0x80
    while left:
        if at >= len(data):
            raise ConvError("the payload ends early")
        block, at = decode_block(data, at, pred)
        pred = block[-1]
        block = block[:min(left, BLOCK)]
        left -= len(block)
        yield block


class Quantizer:
    """Seeded float-to-U8 quantizer with mutable gain/dither/statistics state.

    scale=128*gain, dither enables TPDF only for exact 'tpdf', rng owns random
    sequence, clipped accumulates saturations and peak tracks absolute input.
    State persists across chunks. Nonfinite floats can fail math.floor."""

    def __init__(self, gain, dither, seed):
        """Set linear gain scale, retain dither selector and seed owned RNG/statistics."""
        self.scale = 128.0 * gain
        self.dither = dither
        self.rng = random.Random(seed)
        self.clipped = 0
        self.peak = 0.0

    def __call__(self, floats):
        """Return bytearray quantization of borrowed finite float samples.

        Apply gain/offset, optional two-draw TPDF, floor(v+0.5), then clamp 0..255.
        Commit peak/clipped after loop; exception can advance RNG without statistics.
        No file effects or input mutation."""
        out = bytearray(len(floats))
        scale = self.scale
        rnd = self.rng.random
        dither = self.dither == "tpdf"
        peak = self.peak
        clipped = 0
        for i, x in enumerate(floats):
            ax = -x if x < 0 else x
            if ax > peak:
                peak = ax
            v = x * scale + 128.0
            if dither:
                v += rnd() - rnd()
            q = math.floor(v + 0.5)
            if q < 0:
                q = 0
                clipped += 1
            elif q > 255:
                q = 255
                clipped += 1
            out[i] = q
        self.peak = peak
        self.clipped += clipped
        return out


def have_ffmpeg():
    """Return whether ffmpeg resolves on PATH; do not launch it."""
    return shutil.which("ffmpeg") is not None


def ffmpeg_resampler():
    """Return SoX/swr filter options after synchronous ffmpeg -buildconf probe.

    Capture stdout, discard stderr, ignore nonzero exit. OSError falls back to
    swr; libsoxr substring selects SoX. No actual resampling acceptance is tested."""
    try:
        conf = subprocess.run(["ffmpeg", "-hide_banner", "-buildconf"],
                              stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, check=False).stdout
    except OSError:
        conf = b""
    if b"libsoxr" in conf:
        return "resampler=soxr:precision=28"
    return "filter_size=64:cutoff=0.95"


def ffmpeg_stream(path, rate):
    """Yield float arrays decoded from path as mono at rate Hz by external FFmpeg.

    Buffer incomplete f32le samples and byteswap on big-endian hosts; final partial
    tail is discarded. ConvError wraps launch/nonzero-exit failures, possibly after
    chunks yielded. Finally close stdout, drain stderr and wait, including early
    generator close; no terminate/timeout. No files written; process can block."""
    command = ["ffmpeg", "-v", "error", "-nostdin", "-i", path, "-vn",
               # One resampler does both: the rate (with its low-pass)
               # and the down-mix, which rematrix_maxval=1 makes a
               # plain average (FFmpeg's default sums at -3 dB, so a
               # centred stereo signal would clip).
               "-af", "aresample=%d:%s:ochl=mono:rematrix_maxval=1.0"
               % (rate, ffmpeg_resampler()),
               "-ac", "1", "-ar", str(rate), "-f", "f32le",
               "-acodec", "pcm_f32le", "-"]
    try:
        proc = subprocess.Popen(command, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
    except OSError as error:
        raise ConvError("cannot run ffmpeg: %s" % error)
    pending = b""
    try:
        while True:
            data = proc.stdout.read(CHUNK * 4)
            if not data:
                break
            data = pending + data
            whole = len(data) - (len(data) % 4)
            pending = data[whole:]
            floats = array.array("f")
            floats.frombytes(data[:whole])
            if sys.byteorder != "little":
                floats.byteswap()
            yield floats
    finally:
        proc.stdout.close()
        with proc.stderr:
            err = proc.stderr.read().decode("utf-8", "replace").strip()
        code = proc.wait()
    if code != 0:
        raise ConvError("ffmpeg could not decode %s: %s"
                        % (path, err.splitlines()[-1] if err else
                           "exit status %d" % code))


def wav_stream(path, rate):
    """Yield mono float arrays from integer PCM WAV path already at rate Hz.

    Accept 1..4-byte samples: U8 or signed little-endian wider values. Average
    channels and scale by full range. ConvError wraps wave/EOF open failure or
    rejects rate/width; other I/O errors propagate. Context closes on exhaustion/
    close. No resampling or file writes."""
    try:
        reader = wave.open(path, "rb")
    except (wave.Error, EOFError) as error:
        raise ConvError("%s is not a readable PCM WAV: %s" % (path, error))
    with reader:
        channels = reader.getnchannels()
        width = reader.getsampwidth()
        if reader.getframerate() != rate:
            raise ConvError("%s is %d Hz; resampling to %d Hz needs ffmpeg"
                            % (path, reader.getframerate(), rate))
        if width not in (1, 2, 3, 4):
            raise ConvError("unsupported WAV sample width %d" % width)
        full = float(1 << (8 * width - 1))
        while True:
            frames = reader.readframes(CHUNK)
            if not frames:
                break
            count = len(frames) // (width * channels)
            out = array.array("f", bytes(4 * count))
            for i in range(count):
                total = 0
                base = i * width * channels
                for c in range(channels):
                    at = base + c * width
                    if width == 1:
                        value = frames[at] - 128
                    else:
                        value = int.from_bytes(frames[at:at + width],
                                               "little", signed=True)
                    total += value
                out[i] = total / (channels * full)
            yield out


def source_stream(path, rate):
    """Return float-chunk iterator for path at rate Hz; absent file raises ConvError.

    Prefer installed FFmpeg, otherwise allow .wav only. Actual decode is lazy;
    no fallback after FFmpeg failure and no output files."""
    if not os.path.isfile(path):
        raise ConvError("%s: no such file" % path)
    if have_ffmpeg():
        return ffmpeg_stream(path, rate)
    if path.lower().endswith(".wav"):
        return wav_stream(path, rate)
    raise ConvError("decoding %s needs ffmpeg, which is not installed"
                    % os.path.basename(path))


def measure_peak(path, rate):
    """Return maximum absolute decoded float from path at rate Hz; zero if empty.

    Read input/possibly launch FFmpeg; decoder errors propagate. No file writes."""
    peak = 0.0
    for floats in source_stream(path, rate):
        for x in floats:
            ax = -x if x < 0 else x
            if ax > peak:
                peak = ax
    return peak


def convert(src, dst, title, rate, gain_db, normalize, dither, seed,
            out=sys.stdout, codec=CODEC_U8):
    """Convert src audio to dst PCM and return decoded sample count.

    Args:
        src: Input audio path, decoded by source_stream.
        dst: Destination string; temporary path appends '.part'.
        title: Stored CP850 text; replacements warn on stderr.
        rate: Output Hz, admitted 4000..24000.
        gain_db: Gain in decibels before quantization.
        normalize: Measure source peak first and override gain for headroom.
        dither: 'tpdf' enables triangular dither; other values disable it.
        seed: Quantizer RNG seed.
        out: Borrowed text report stream, default stdout.
        codec: Supported U8(default)/DPCM4 value, validated by caller.
    Raises:
        ConvError: Bad rate, decoder failure or zero samples.
        OSError/ValueError/struct.error: I/O, math or wire-range failure.
    Algorithm:
        Validate rate/title and optionally make a full peak pass. Open dst.part,
        reserve header and stream quantized encoded chunks. Finish final block,
        refuse empty decode and seek back to write definitive header. Close before
        os.replace publishes dst; finally unlink any remaining temporary path.
        Report after publication. Cleanup errors may mask earlier errors and report
        errors may follow a successful replace. No fsync/parent creation; an old
        .part is overwritten/removed. See docs/snd-sdk.md for target ownership."""
    # Phase 1: Validate rate/title and optionally measure a separate normalization pass.
    if not RATE_MIN <= rate <= RATE_MAX:
        raise ConvError("rate %d Hz is outside the player's %d-%d Hz"
                        % (rate, RATE_MIN, RATE_MAX))
    if encode_title(title)[1]:
        sys.stderr.write("pcmconv: warning: the console's CP850 cannot show "
                         "all of %r; stored as %r (use --title)\n"
                         % (title, encode_title(title)[0].decode("cp850")))
    gain = 10.0 ** (gain_db / 20.0)
    if normalize:
        peak = measure_peak(src, rate)
        if peak > 0.0:
            # Leave room for rounding plus the dither's one-LSB peak
            # on both sides of the 0-255 range.
            gain = (126.0 / 128.0) / peak
    quantize = Quantizer(gain, dither, seed)
    samples = 0
    tmp = dst + ".part"
    try:
        # Phase 2: Stream into unpublished temporary payload behind a reserved header.
        with open(tmp, "wb") as handle:
            handle.write(bytes(HEADER_SIZE))
            writer = (Dpcm4Writer if codec == CODEC_DPCM4 else U8Writer)(handle)
            for floats in source_stream(src, rate):
                writer.write(quantize(floats))
                samples += len(floats)
            # Phase 3: Finish padded final block before committing definitive counts.
            writer.close()
            if samples == 0:
                raise ConvError("%s decoded to no samples" % src)
            handle.seek(0)
            handle.write(pack_header(rate, samples, title, codec,
                                     writer.size))
        # Phase 4: Publish only after file close; finally removes leftover temporary.
        os.replace(tmp, dst)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)
    # Phase 5: Report only after publication; reporting errors do not undo dst.
    seconds = samples / float(rate)
    peak_db = (20.0 * math.log10(quantize.peak * gain)
               if quantize.peak > 0.0 else float("-inf"))
    out.write("%s -> %s\n" % (src, dst))
    out.write("  title     %s\n" % encode_title(title)[0].decode("cp850"))
    out.write("  duration  %d:%06.3f (%d samples)\n"
              % (int(seconds // 60), seconds % 60.0, samples))
    out.write("  rate      %d Hz\n" % rate)
    out.write("  output    %d bytes, codec %s (%.0f%% of the samples)\n"
              % (os.path.getsize(dst), codec_name(codec),
                 100.0 * writer.size / samples))
    out.write("  level     peak %.1f dBFS, gain %.1f dB, %d clipped, "
              "dither %s\n"
              % (peak_db, 20.0 * math.log10(gain), quantize.clipped, dither))
    return samples


def codec_name(codec):
    """Return name for supported codec value; unknown value raises IndexError."""
    return [name for name, value in CODECS.items() if value == codec][0]


def recode(src, dst, codec, out=sys.stdout):
    """Losslessly re-encode src PCM samples to dst using supported codec; return None.

    out is borrowed report stream. Read header/payload, write placeholder/final
    header to dst.part, close and replace dst; finally remove remaining temporary.
    ConvError/I/O errors propagate; cleanup can mask errors and reporting can fail
    after publication. No rate conversion/gain/dither/fsync/parent creation. Retain
    name/rate/sample count; output flags/reserved become zero."""
    info = read_pcm(src)
    tmp = dst + ".part"
    try:
        with open(src, "rb") as reader, open(tmp, "wb") as handle:
            handle.write(bytes(HEADER_SIZE))
            writer = (Dpcm4Writer if codec == CODEC_DPCM4 else U8Writer)(handle)
            for chunk in payload_samples(reader, info):
                writer.write(chunk)
            writer.close()
            handle.seek(0)
            handle.write(pack_header(info["rate"], info["samples"],
                                     info["name"], codec, writer.size))
        os.replace(tmp, dst)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)
    out.write("%s -> %s: codec %s, %d bytes (%.0f%% of the samples)\n"
              % (src, dst, codec_name(codec), writer.size,
                 100.0 * writer.size / max(1, info["samples"])))


def is_pcm(path):
    """Return whether path begins KPCM; OSError returns false.

    Four-byte signature only, not header/payload validation. No writes."""
    try:
        with open(path, "rb") as handle:
            return handle.read(4) == MAGIC
    except OSError:
        return False


def read_pcm(path):
    """Return parsed path metadata after size covers declared payload bytes.

    Read 512-byte header and fstat file. ConvError rejects header/short file;
    OSError propagates. Trailing bytes allowed; no rate/flags/payload decoding
    check. Context closes before return."""
    with open(path, "rb") as handle:
        info = parse_header(handle.read(HEADER_SIZE))
        size = os.fstat(handle.fileno()).st_size
    if size < HEADER_SIZE + info["payload"]:
        raise ConvError("%s is %d bytes; its header promises %d"
                        % (path, size, HEADER_SIZE + info["payload"]))
    return info


def info_command(path, out=sys.stdout):
    """Print PCM duration/metadata to borrowed out(default stdout) and return info.

    read_pcm errors propagate; zero rate divides by zero. No payload validation."""
    info = read_pcm(path)
    seconds = info["samples"] / float(info["rate"])
    out.write("%s: \"%s\" %d:%06.3f, %d samples, %d Hz, codec %s, "
              "%d bytes\n"
              % (path, info["name"], int(seconds // 60), seconds % 60.0,
                 info["samples"], info["rate"], codec_name(info["codec"]),
                 info["payload"]))
    return info


def to_wav(src, dst, out=sys.stdout):
    """Decode src PCM into U8 mono WAV dst and report to borrowed out; return None.

    Use header rate/sample count. Contexts close on failure, but destination can
    remain partial/truncated. No temporary publication/rollback; errors propagate."""
    info = read_pcm(src)
    with open(src, "rb") as handle, wave.open(dst, "wb") as writer:
        writer.setnchannels(1)
        writer.setsampwidth(1)
        writer.setframerate(info["rate"])
        for data in payload_samples(handle, info):
            writer.writeframes(data)
    out.write("%s -> %s (%d samples, %d Hz, unsigned 8-bit)\n"
              % (src, dst, info["samples"], info["rate"]))


def main(argv=None):
    """Run info/export/recode/conversion for argv(None uses process arguments).

    Argparse exits 2; ConvError prints stderr/returns 1; success returns 0. Other
    I/O/struct/math errors propagate. KPCM magic selects recode, requiring explicit
    output; conversion defaults to source stem.pcm and filename title. Each helper's
    publication/partial effects apply."""
    parser = argparse.ArgumentParser(
        description="Convert audio to KonaOS PCM v1 (8-bit mono).")
    parser.add_argument("input")
    parser.add_argument("-o", "--output")
    parser.add_argument("--title", help="song name (default: file name)")
    parser.add_argument("--rate", type=int, default=DEFAULT_RATE,
                        help="sample rate in Hz (default 16000)")
    level = parser.add_mutually_exclusive_group()
    level.add_argument("--gain", type=float, default=0.0,
                       help="gain in dB before quantization")
    level.add_argument("--normalize", action="store_true",
                       help="scale the peak to full scale (two passes)")
    parser.add_argument("--dither", choices=("tpdf", "none"), default="tpdf")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--codec", choices=sorted(CODECS), default="u8",
                        help="u8 (default) or dpcm4 (lossless, ~half)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--info", action="store_true",
                      help="print a .pcm file's header")
    mode.add_argument("--to-wav", action="store_true",
                      help="export a .pcm file as unsigned 8-bit WAV")
    args = parser.parse_args(argv)
    try:
        if args.info:
            info_command(args.input)
        elif args.to_wav:
            to_wav(args.input,
                   args.output or os.path.splitext(args.input)[0] + ".wav")
        elif is_pcm(args.input):
            if not args.output:
                raise ConvError("re-encoding a .pcm file needs -o")
            recode(args.input, args.output, CODECS[args.codec])
        else:
            stem = os.path.splitext(os.path.basename(args.input))[0]
            convert(args.input,
                    args.output or os.path.splitext(args.input)[0] + ".pcm",
                    args.title if args.title is not None else stem,
                    args.rate, args.gain, args.normalize, args.dither,
                    args.seed, codec=CODECS[args.codec])
    except ConvError as error:
        sys.stderr.write("pcmconv: %s\n" % error)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
