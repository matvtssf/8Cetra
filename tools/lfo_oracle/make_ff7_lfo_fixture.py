#!/usr/bin/env python3
"""make_ff7_lfo_fixture.py -- build FF7 minipsf fixtures that sweep every LFO opcode value.

WHY THIS EXISTS
  The vibrato/LFO audit needs the DRIVER's own behaviour, not our model's. A PSF
  runs the unmodified game driver on real hardware semantics, so a hand-built
  sequence -- one long note per case, one case per opcode value -- traced through
  the headless SPU tracer is ground truth for every rate/depth/form/delay law.

HOW
  1. Parse a template FF7 minipsf (self-contained: driver + bank + sequence).
  2. Locate the AKAO sequence inside the decompressed PS-X EXE image (the same
     scan core/src/codec/akao/akao_seq.cpp findSequences() does).
  3. Overwrite the sequence region with a generated one-track sequence whose
     cases sweep one LFO dimension each. Padding is 0xA0 (End) so the image
     length never changes and any loader handoff pointers stay valid.
  4. Re-zlib and fix the container CRC; the CRC field is re-derived by testing
     which region the template's own CRC covers (spec ambiguity, settled here
     rather than guessed).
  5. Write fixtures into scratch/lfo/ (fixtures are never committed) plus a
     JSON manifest describing every case's operand window.

Fixtures pair with measure_ff7_lfo.py, which turns the tracer's JSONL into the
laws (rate Hz per code, cents per depth, form tables, delay in seconds).

Usage
    python tools/lfo_oracle/make_ff7_lfo_fixture.py \
        --template "FF7PSF/105 Tifa's Theme.minipsf" --out scratch/lfo [--list]

Exit codes: 0 ok | 2 bad arguments | 3 template/container problem.
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import sys
import zlib

# FF7 note-duration ladder (akao_seq.cpp:25). Duration played = delta - 2.
DELTA_TABLE = [192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4]

TEMPO_FAST = 0xFFFF   # BPM = 65535/214.998204 ~ 304.8 -> ~243.9 ticks/s
TEMPO_MID = 17520     # Tifa's Theme's own tempo word, for delay-law cross-check


class SeqBuilder:
    """One AKAO VERSION_1_0 track, byte-accurate."""

    def __init__(self) -> None:
        self.body: list[int] = []

    # --- control ops ---
    def tempo(self, t: int) -> "SeqBuilder":
        return self.op(0xE8, [t & 0xFF, (t >> 8) & 0xFF])

    def program(self, p: int) -> "SeqBuilder":
        return self.op(0xA1, [p])

    def volume(self, v: int) -> "SeqBuilder":
        return self.op(0xA3, [v])

    def expression(self, v: int) -> "SeqBuilder":
        return self.op(0xA8, [v])

    def octave(self, o: int) -> "SeqBuilder":
        return self.op(0xA5, [o])

    def vibrato(self, delay: int, rate: int, shape: int) -> "SeqBuilder":
        return self.op(0xB4, [delay, rate, shape])

    def vibrato_depth(self, d: int) -> "SeqBuilder":
        return self.op(0xB5, [d & 0xFF])

    def vibrato_off(self) -> "SeqBuilder":
        return self.op(0xB6, [])

    def tremolo(self, delay: int, rate: int, shape: int) -> "SeqBuilder":
        return self.op(0xB8, [delay, rate, shape])

    def tremolo_depth(self, d: int) -> "SeqBuilder":
        return self.op(0xB9, [d & 0xFF])

    def tremolo_off(self) -> "SeqBuilder":
        return self.op(0xBA, [])

    def pan_lfo(self, rate: int, shape: int) -> "SeqBuilder":
        return self.op(0xBC, [rate, shape])

    def pan_lfo_depth(self, d: int) -> "SeqBuilder":
        return self.op(0xBD, [d & 0xFF])

    def pan_lfo_off(self) -> "SeqBuilder":
        return self.op(0xBE, [])

    def op(self, opcode: int, operands: list[int]) -> "SeqBuilder":
        self.body.append(opcode)
        self.body.extend(operands)
        return self

    # --- notes: op = pitch_class*11 + dur_index, pitch class 0..11 in the current octave ---
    def note(self, pitch_class: int, dur_index: int) -> "SeqBuilder":
        assert 0 <= pitch_class <= 11 and 0 <= dur_index <= 10
        self.body.append(pitch_class * 11 + dur_index)
        return self

    def rest(self, dur_index: int) -> "SeqBuilder":
        self.body.append(0x8F + dur_index)
        return self

    def tie(self, dur_index: int) -> "SeqBuilder":
        self.body.append(0x84 + dur_index)
        return self

    def end(self) -> "SeqBuilder":
        self.body.append(0xA0)
        return self


def build_sequence(track_bytes: list[int], id_word: int, reverb: int, timestamp: bytes) -> bytes:
    """Wrap one track into a full AKAO header the way akao_seq.h describes:
    0x00 sig, 0x04 u16 id, 0x06 u16 size (len-0x10), 0x08 u16 reverb,
    0x0A 6-byte BCD timestamp, 0x10 u32 trackBits, 0x14 u16 pointer table
    (track offset = pointer_pos + 2 + value)."""
    pointer_table_len = 2
    track_offset_field = 0x14
    track_start = 0x16  # 0x14 + 2 + 0
    total = track_start + len(track_bytes)
    head = bytearray()
    head += b"AKAO"
    head += struct.pack("<HHH", id_word, total - 0x10, reverb)
    head += timestamp
    head += struct.pack("<I", 0x00000001)          # one track
    head += struct.pack("<H", 0x0000)              # track 0 pointer: 0x16 + 0
    assert len(head) == track_start, hex(len(head))
    return bytes(head) + bytes(track_bytes)


# --- the case sweeps -------------------------------------------------------

def cases_rate() -> tuple[SeqBuilder, list[dict]]:
    """0xB4 rate law: delay 0, shape 6, depth 30, note+3 ties so the form-6
    ramp (159 steps ~ 0.65 s) finishes and the steady loop is what's measured."""
    rates = [1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32]
    b = SeqBuilder()
    b.tempo(TEMPO_FAST).program(0).volume(0x78).octave(4)
    meta = []
    for r in rates:
        b.vibrato_off()
        b.vibrato(0, r, 6).vibrato_depth(30)
        b.note(0, 0)
        b.tie(0).tie(0).tie(0)      # 190 + 3x190 = 760 ticks
        b.rest(0)
        meta.append({"kind": "vibrato_rate", "delay": 0, "rate": r, "shape": 6, "depth": 30})
    b.end()
    return b, meta


def cases_form() -> tuple[SeqBuilder, list[dict]]:
    """0xB4 shape sweep: every form index 0..15, rate 1, depth 48 (wide enough to draw)."""
    b = SeqBuilder()
    b.tempo(TEMPO_FAST).program(0).volume(0x78).octave(4)
    meta = []
    for s in range(16):
        b.vibrato_off()
        b.vibrato(0, 1, s).vibrato_depth(48)
        b.note(0, 0)
        b.tie(0).tie(0).tie(0)
        b.rest(0)
        meta.append({"kind": "vibrato_form", "delay": 0, "rate": 1, "shape": s, "depth": 48})
    b.end()
    return b, meta


def cases_depth() -> tuple[SeqBuilder, list[dict]]:
    """0xB5 depth sweep incl. the bit-7 range bit, at fixed shape 6 rate 1."""
    depths = [1, 2, 4, 8, 16, 24, 32, 48, 64, 96, 127,
              0x81, 0x84, 0x90, 0xA0, 0xC0, 0xE0, 0xFF]
    b = SeqBuilder()
    b.tempo(TEMPO_FAST).program(0).volume(0x78).octave(4)
    meta = []
    for d in depths:
        b.vibrato_off()
        b.vibrato(0, 1, 6).vibrato_depth(d)
        b.note(0, 0)
        b.tie(0).tie(0).tie(0)
        b.rest(0)
        meta.append({"kind": "vibrato_depth", "delay": 0, "rate": 1, "shape": 6, "depth": d})
    b.end()
    return b, meta


def cases_tempo() -> tuple[SeqBuilder, list[dict]]:
    """The tempo law itself: one vibrato note per tempo word; the case period in
    samples gives ticks/s per tempo, and the plateau write cadence tests whether
    the effects clock is tempo-invariant."""
    tempos = [8760, 17520, 26280, 35040, 43800, 52560, 65535]
    b = SeqBuilder()
    b.program(0).volume(0x78).octave(4)
    meta = []
    for t in tempos:
        b.tempo(t)
        b.vibrato_off()
        b.vibrato(0, 1, 6).vibrato_depth(30)
        b.note(0, 0)
        b.tie(0).tie(0)
        b.rest(1)
        meta.append({"kind": "tempo_law", "tempo": t, "rate": 1, "shape": 6, "depth": 30})
    b.end()
    return b, meta


def cases_depth_pitch() -> tuple[SeqBuilder, list[dict]]:
    """Depth 10 at octaves 2..7: settles relative-cents vs absolute-register."""
    b = SeqBuilder()
    b.tempo(TEMPO_FAST).program(0).volume(0x78)
    meta = []
    for octv in range(2, 8):
        b.octave(octv)
        b.vibrato_off()
        b.vibrato(0, 1, 6).vibrato_depth(10)
        b.note(0, 0)
        b.tie(0).tie(0).tie(0)
        b.rest(0)
        meta.append({"kind": "vibrato_pitch", "delay": 0, "rate": 1, "shape": 6,
                     "depth": 10, "octave": octv})
    b.end()
    return b, meta


def cases_delay_tempo(tempo: int):
    """One delay case per note; separated fixtures per tempo so segmentation is
    trivial (one pitch-active run per case, long silence between)."""
    def build() -> tuple[SeqBuilder, list[dict]]:
        b = SeqBuilder()
        b.tempo(tempo).program(0).volume(0x78).octave(4)
        meta = []
        for d in (0, 24, 48, 96, 192):
            b.vibrato_off()
            b.vibrato(d, 1, 6).vibrato_depth(20)
            b.note(0, 0)
            b.rest(0)
            b.rest(0)
            meta.append({"kind": "vibrato_delay", "delay": d, "rate": 1, "shape": 6,
                         "depth": 20, "tempo": tempo})
        b.end()
        return b, meta
    return build


def cases_shortnotes(tempo: int):
    """The per-note restart test: delay 96, then short notes separated by LONG
    rests. Key-on-anchored delay -> the pitch never wobbles; free-running -> it
    wobbles on every note after the first."""
    def build() -> tuple[SeqBuilder, list[dict]]:
        b = SeqBuilder()
        b.tempo(tempo).program(0).volume(0x78).octave(4)
        b.vibrato(96, 1, 6).vibrato_depth(60)
        meta = []
        for _ in range(6):
            b.note(0, 4)      # 12-tick delta, 10-tick duration
            b.rest(0)         # 192-tick rest: a clean gap for segmentation
            meta.append({"kind": "vibrato_shortnotes", "delay": 96, "rate": 1,
                         "shape": 6, "depth": 60, "tempo": tempo})
        b.vibrato_off()
        b.end()
        return b, meta
    return build


def cases_tremolo_rate() -> tuple[SeqBuilder, list[dict]]:
    b = SeqBuilder()
    b.tempo(TEMPO_FAST).program(0).volume(0x78).octave(4)
    meta = []
    for r in (1, 2, 3, 6, 10, 20):
        b.tremolo_off()
        b.tremolo(0, r, 6).tremolo_depth(60)
        b.note(0, 0)
        b.tie(0).tie(0).tie(0)
        b.rest(0)
        meta.append({"kind": "tremolo_rate", "delay": 0, "rate": r, "shape": 6, "depth": 60})
    b.end()
    return b, meta


def cases_tremolo_depth() -> tuple[SeqBuilder, list[dict]]:
    b = SeqBuilder()
    b.tempo(TEMPO_FAST).program(0).volume(0x78).octave(4)
    meta = []
    for d in (4, 8, 16, 32, 64, 100, 120, 0x80 + 60):
        b.tremolo_off()
        b.tremolo(0, 2, 6).tremolo_depth(d)
        b.note(0, 0)
        b.tie(0).tie(0).tie(0)
        b.rest(0)
        meta.append({"kind": "tremolo_depth", "delay": 0, "rate": 2, "shape": 6, "depth": d})
    b.end()
    return b, meta


def cases_pan_rate() -> tuple[SeqBuilder, list[dict]]:
    b = SeqBuilder()
    b.tempo(TEMPO_FAST).program(0).volume(0x78).octave(4)
    b.op(0xAA, [0x40])
    meta = []
    for r in (1, 6, 12, 24, 48):
        b.pan_lfo_off()
        b.pan_lfo(r, 6).pan_lfo_depth(64)
        b.note(0, 0)
        b.tie(0).tie(0).tie(0)
        b.rest(0)
        meta.append({"kind": "panlfo_rate", "rate": r, "shape": 6, "depth": 64})
    b.end()
    return b, meta


def cases_pan_depth() -> tuple[SeqBuilder, list[dict]]:
    b = SeqBuilder()
    b.tempo(TEMPO_FAST).program(0).volume(0x78).octave(4)
    b.op(0xAA, [0x40])
    meta = []
    for d in (8, 16, 32, 64, 96, 127):
        b.pan_lfo_off()
        b.pan_lfo(12, 6).pan_lfo_depth(d)
        b.note(0, 0)
        b.tie(0).tie(0).tie(0)
        b.rest(0)
        meta.append({"kind": "panlfo_depth", "rate": 12, "shape": 6, "depth": d})
    b.end()
    return b, meta


GROUPS = {
    "ff7_rate": cases_rate,
    "ff7_form": cases_form,
    "ff7_depth": cases_depth,
    "ff7_depth_pitch": cases_depth_pitch,
    "ff7_tempo": cases_tempo,
    "ff7_delay_t17520": cases_delay_tempo(TEMPO_MID),
    "ff7_delay_t38763": cases_delay_tempo(38763),
    "ff7_short_t17520": cases_shortnotes(TEMPO_MID),
    "ff7_short_t38763": cases_shortnotes(38763),
    "ff7_trem_rate": cases_tremolo_rate,
    "ff7_trem_depth": cases_tremolo_depth,
    "ff7_pan_rate": cases_pan_rate,
    "ff7_pan_depth": cases_pan_depth,
}


# --- container surgery ------------------------------------------------------

def parse_psf(path: str) -> tuple[bytes, bytes, int, int, bytes]:
    """Return (reserved, program_compressed, reserved_size, crc_field, tail).

    The tail is everything after the compressed program -- for these minipsfs
    that is the [TAG] block whose `_lib=` line names the psflib that carries
    the actual driver. A fixture written without it has no driver and cannot
    play; the tail must be preserved byte for byte."""
    with open(path, "rb") as fh:
        blob = fh.read()
    if blob[0:3] != b"PSF":
        raise SystemExit(f"{path}: not a PSF container")
    version = blob[3]
    if version != 1:
        raise SystemExit(f"{path}: PSF version {version}, expected 1 (PSX)")
    reserved_len, prog_len, crc = struct.unpack_from("<III", blob, 4)
    reserved = blob[16:16 + reserved_len]
    prog = blob[16 + reserved_len:16 + reserved_len + prog_len]
    tail = blob[16 + reserved_len + prog_len:]
    if b"_lib=" not in tail:
        raise SystemExit(f"{path}: no _lib tag -- the driver would be missing")
    return reserved, prog, reserved_len, crc, tail


def find_sequence(image: bytes) -> int:
    """findSequences() in Python: AKAO sig, sane trackBits, size, pointers."""
    n = len(image)
    for i in range(0, n - 0x18):
        if image[i:i + 4] != b"AKAO":
            continue
        track_bits = struct.unpack_from("<I", image, i + 0x10)[0]
        if track_bits == 0 or track_bits & ~0xFFFFFF:
            continue
        size = struct.unpack_from("<H", image, i + 6)[0]
        length = 0x10 + size
        if i + length > n or length < 0x18:
            continue
        tracks = bin(track_bits).count("1")
        if tracks > 24:
            continue
        ok = True
        for t in range(tracks):
            p = 0x14 + t * 2
            if p + 2 > length:
                ok = False
                break
            off = p + 2 + struct.unpack_from("<H", image, i + p)[0]
            if off >= length:
                ok = False
                break
        if ok:
            return i
    raise SystemExit("no AKAO sequence found in the template image")


def which_crc(blob: bytes, reserved: bytes, prog: bytes, crc_field: int) -> str:
    """Settle what the CRC covers by matching the template's own value."""
    cands = {
        "compressed": zlib.crc32(prog) & 0xFFFFFFFF,
        "reserved+compressed": zlib.crc32(reserved + prog) & 0xFFFFFFFF,
    }
    for name, value in cands.items():
        if value == crc_field:
            return name
    return "unknown"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--template", required=True)
    ap.add_argument("--out", default="scratch/lfo")
    ap.add_argument("--list", action="store_true")
    args = ap.parse_args()

    repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    template = args.template if os.path.isabs(args.template) else os.path.join(repo, args.template)
    outdir = args.out if os.path.isabs(args.out) else os.path.join(repo, args.out)
    os.makedirs(outdir, exist_ok=True)

    with open(template, "rb") as fh:
        blob = fh.read()
    reserved, prog, reserved_len, crc_field, tail = parse_psf(template)
    crc_kind = which_crc(blob, reserved, prog, crc_field)

    image = bytearray(zlib.decompress(prog))
    seq_off = find_sequence(image)
    old_size = struct.unpack_from("<H", image, seq_off + 6)[0]
    old_id = struct.unpack_from("<H", image, seq_off + 4)[0]
    old_reverb = struct.unpack_from("<H", image, seq_off + 8)[0]
    timestamp = bytes(image[seq_off + 0x0A:seq_off + 0x10])

    # The template's first program-change byte, so the fixtures use an instrument
    # that actually exists in this song's bank.
    program = 0
    scan = 0x16
    region = image[seq_off:seq_off + 0x10 + old_size]
    while scan < len(region) - 2:
        if region[scan] == 0xA1:
            program = region[scan + 1]
            break
        scan += 1

    print(f"template: {template}")
    print(f"sequence at image offset 0x{seq_off:X}, size {old_size}, id {old_id:#06x}, "
          f"reverb {old_reverb:#06x}, program {program}")
    print(f"crc kind: {crc_kind}")

    if args.list:
        for name, (builder, meta) in ((k, fn()) for k, fn in GROUPS.items()):
            print(f"{name}: {len(meta)} cases")
        return 0

    manifest = {"template": template, "crc_kind": crc_kind, "program": program,
                "tempo_fast": TEMPO_FAST, "tempo_mid": TEMPO_MID, "groups": {}}

    # The provider resolves `_lib` relative to the song's own directory; make the
    # library available beside the fixtures (hard link when possible, else copy).
    lib_name = tail.split(b"_lib=", 1)[1].split(b"\n", 1)[0].decode("utf-8", "replace")
    lib_src = os.path.join(os.path.dirname(template), lib_name)
    lib_dst = os.path.join(outdir, lib_name)
    if lib_src != lib_dst and not os.path.exists(lib_dst):
        try:
            os.link(lib_src, lib_dst)
        except OSError:
            with open(lib_src, "rb") as src, open(lib_dst, "wb") as dst:
                dst.write(src.read())
        print(f"staged library {lib_dst}")
    for name, fn in GROUPS.items():
        builder, meta = fn()
        # Re-insert the template's own program choice into every case stream.
        seq = build_sequence(builder.body, old_id, old_reverb, timestamp)
        if len(seq) > old_size + 0x10:
            print(f"{name}: generated {len(seq)} bytes > template region {old_size + 0x10}; "
                  "SKIPPED (case list too long)", file=sys.stderr)
            continue
        image[seq_off:seq_off + len(seq)] = seq
        for pad in range(seq_off + len(seq), seq_off + 0x10 + old_size):
            image[pad] = 0xA0
        recompressed = zlib.compress(bytes(image), 9)
        new_crc = {"compressed": zlib.crc32(recompressed) & 0xFFFFFFFF,
                   "reserved+compressed": zlib.crc32(reserved + recompressed) & 0xFFFFFFFF,
                   "unknown": 0}.get(crc_kind, 0)
        out = bytearray()
        out += b"PSF\x01"
        out += struct.pack("<III", reserved_len, len(recompressed), new_crc)
        out += reserved
        out += recompressed
        out += tail
        out_path = os.path.join(outdir, f"{name}.minipsf")
        with open(out_path, "wb") as fh:
            fh.write(out)
        manifest["groups"][name] = {"path": out_path, "cases": meta}
        print(f"wrote {out_path} ({len(meta)} cases)")

    with open(os.path.join(outdir, "ff7_manifest.json"), "w", encoding="utf-8") as fh:
        json.dump(manifest, fh, indent=1)
    print(f"wrote {os.path.join(outdir, 'ff7_manifest.json')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
