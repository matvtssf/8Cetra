#!/usr/bin/env python3
"""make_ff8ff9_fixtures.py -- FF8/FF9 LFO confirmation fixtures by operand patching.

The FF8/FF9 drivers are stored compressed inside their PSFs, so their LFO tables
cannot be extracted statically (unlike FF7's). What can be patched is the SONG's
own sequence: each retail vibrato event "B4 delay rate shape" + "B5 depth" is
rewritten to a chosen operand set, the container is re-zipped in place, and the
real driver renders the result. Measuring the traced registers answers the three
confirmation questions against FF7's measured laws:
  1. does form index K produce FF7's table K?   (forms sweep)
  2. does the depth law match, incl. bit 7?     (depth sweep)
  3. is the LFO clock 240.000 Hz?               (cadence in any fixture)

Usage:
  python tools/lfo_oracle/make_ff8ff9_fixtures.py --game ff8 --out scratch/lfo
  python tools/lfo_oracle/make_ff8ff9_fixtures.py --game ff9 --out scratch/lfo

Exit codes: 0 ok | 2 bad arguments | 3 no usable vibrato events found.
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import sys
import zlib

SONGS = {
    "ff8": ("FF8PSF/102 Balamb Garden.psf", 0x80100014),
    "ff9": ("FF9PSF/107 Vamo' Alla Flamenco.psf", 0x80100000),
}

FORMS = [0, 1, 2, 3, 4, 5, 9, 11]
DEPTHS = [16, 64, 127, 0x90]
RATES = [1, 2, 3, 6]


def load_image(path: str):
    blob = open(path, "rb").read()
    if blob[0:3] != b"PSF":
        raise SystemExit(f"{path}: not a PSF container")
    res_len, prog_len, crc = struct.unpack_from("<III", blob, 4)
    reserved = blob[16:16 + res_len]
    prog = blob[16 + res_len:16 + res_len + prog_len]
    tail = blob[16 + res_len + prog_len:]
    return blob, reserved, zlib.decompress(prog), tail, crc, prog


def vibrato_events(img: bytes, seq_off: int, seq_size: int) -> list[int]:
    """Offsets of B4 events that are followed (within 8 bytes) by a B5."""
    out = []
    end = seq_off + seq_size
    i = seq_off
    while i < end - 5:
        if img[i] == 0xB4:
            for j in range(i + 4, min(i + 12, end - 1)):
                if img[j] == 0xB5:
                    out.append(i)
                    break
        i += 1
    return out


def write_fixture(blob: bytes, reserved: bytes, img: bytearray, tail: bytes,
                  crc_kind: str, out_path: str) -> None:
    recompressed = zlib.compress(bytes(img), 9)
    crc = {"compressed": zlib.crc32(recompressed) & 0xFFFFFFFF,
           "reserved+compressed": zlib.crc32(reserved + recompressed) & 0xFFFFFFFF,
           "reserved+image": zlib.crc32(reserved + bytes(img)) & 0xFFFFFFFF,
           }.get(crc_kind, 0)
    out = bytearray(b"PSF\x01")
    out += struct.pack("<III", len(reserved), len(recompressed), crc)
    out += reserved
    out += recompressed
    out += tail
    with open(out_path, "wb") as fh:
        fh.write(out)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", choices=sorted(SONGS), required=True)
    ap.add_argument("--repo", default=None)
    args = ap.parse_args()

    repo = args.repo or os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    song_rel, seq_vma = SONGS[args.game]
    song = os.path.join(repo, song_rel)
    outdir = os.path.join(repo, "scratch", "lfo")
    os.makedirs(outdir, exist_ok=True)

    blob, reserved, img, tail, crc_field, orig_prog = load_image(song)
    # The PSF CRC field covers the compressed section AS PACKED. Detect against the
    # original stream (a fresh zlib.compress gives different bytes and a different
    # CRC); at write time the CRC of OUR stream goes in.
    crc_kind = "compressed" if zlib.crc32(orig_prog) & 0xFFFFFFFF == crc_field else "unknown"
    if crc_kind == "unknown":
        raise SystemExit(f"{song}: CRC field {crc_field:#x} does not cover the original "
                         "compressed section; not writing fixtures")
    print(f"crc kind: {crc_kind}")

    # The provider resolves the song's psflib from the song's own directory even
    # without an explicit _lib tag (measured: FF8 fixtures fail until ff8.psflib
    # sits beside them). Stage it.
    import glob as _glob
    song_dir = os.path.dirname(song)
    libs = _glob.glob(os.path.join(song_dir, "*.psflib"))
    for lib in libs:
        dst = os.path.join(outdir, os.path.basename(lib))
        if not os.path.exists(dst):
            try:
                os.link(lib, dst)
            except OSError:
                with open(lib, "rb") as a, open(dst, "wb") as b2:
                    b2.write(a.read())
            print(f"staged library {dst}")

    t_addr = struct.unpack_from("<I", img, 0x18)[0]
    seq_off = 0x800 + (seq_vma - t_addr)
    seq_size = struct.unpack_from("<H", img, seq_off + 6)[0]
    evs = vibrato_events(img, seq_off, seq_size)
    print(f"{args.game}: sequence image {seq_off:#x} size {seq_size:#x}, "
          f"{len(evs)} vibrato events at {[hex(e) for e in evs]}")
    if len(evs) < 4:
        raise SystemExit(3)

    manifest = {"game": args.game, "song": song, "events": [hex(e) for e in evs], "groups": {}}

    def emit(name: str, b4s: list[tuple[int, int, int]], b5s: list[int]) -> None:
        work = bytearray(img)
        for off, (d, r, s) in zip(evs, b4s):
            work[off + 1] = d
            work[off + 2] = r
            work[off + 3] = s
            # the paired B5: first B5 at/after off+4
            for j in range(off + 4, off + 12):
                if work[j] == 0xB5:
                    work[j + 1] = b5s[b4s.index((d, r, s))]
                    break
        path = os.path.join(outdir, f"{name}.psf")
        write_fixture(blob, reserved, work, tail, crc_kind, path)
        print(f"wrote {path}")

    # forms sweep: one fixture per form, all events identical
    for k in FORMS:
        emit(f"{args.game}_form{k}", [(0, 1, k)] * len(evs), [48] * len(evs))
    # depth sweep: one depth per event, form 6
    emit(f"{args.game}_depth", [(0, 1, 6)] * len(evs), DEPTHS)
    # rate sweep: one rate per event, form 6
    emit(f"{args.game}_rate", [(0, r, 6) for r in RATES], [48] * len(evs))

    with open(os.path.join(outdir, f"{args.game}_manifest.json"), "w", encoding="utf-8") as fh:
        json.dump(manifest, fh, indent=1)
    return 0


if __name__ == "__main__":
    sys.exit(main())
