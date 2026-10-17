"""The ROM has NO copier header. What does that shift, and which quoted offsets are wrong?

rom_header.py proved it from the ROM's own internals: the file is exactly 2^21 bytes, and a
HiROM internal header sits at 0xFFC0 reading 'FINAL FANTASY 5      ' with map-mode $21 - the
canonical HiROM location for a HEADERLESS image. A 512-byte copier header would have put it
at 0x101C0, where there is nothing printable, and would have made the file 2^21 + 512.

So any ROM offset quoted on the assumption of a 512-byte header is 512 too high. This script
finds the true offsets from the data itself, so the correction is measured rather than argued:

  1. The driver. ARAM $0200-$19EF is byte-identical in all 68 snapshots. Find that exact
     block in the ROM and report where it actually is - then compare against the two
     quoted figures.
  2. The FIR preset table task-6 reports at "ROM file offset 0x41D5E".
  3. The zero-page base, recomputed with the headerless slicing so the number is
     well-defined, and stated WITH its slicing offset.

Read-only.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
ROM_PATH = os.path.join(FIXTURE, "Final Fantasy V (Japan).sfc")


def find_all(hay: bytes, needle: bytes) -> list[int]:
    out, i = [], hay.find(needle)
    while i != -1:
        out.append(i)
        i = hay.find(needle, i + 1)
    return out


def main() -> None:
    rom = open(ROM_PATH, "rb").read()
    spcs = load_all(FIXTURE)
    s = spcs[0]

    print("STEP 1 - where is the driver in the ROM?")
    drv = bytes(s.aram[0x0200:0x19F0])
    hits = find_all(rom, drv)
    print(f"  ARAM $0200-$19EF is {len(drv)} bytes and byte-identical in all 68 snapshots")
    print(f"  occurrences of that exact block in the ROM: {len(hits)} at "
          f"{[hex(h) for h in hits]}")
    for h in hits:
        print(f"    file offset 0x{h:X}  ->  implied base = 0x{h - 0x200:X} "
              f"(arom $0200 maps to rom 0x{h:X})")
    print("  QUOTED FIGURES TO CHECK AGAINST:")
    print("    task-1's brief: 'the driver image was located at ROM-file offset 0x4044F'")
    print("    task-8's brief: 'ROM content starts at file offset 0x200'")
    print()

    print("STEP 2 - the FIR preset table task-6 reports at 'ROM file offset 0x41D5E'")
    for claim in (0x41D5E, 0x41D5E - 0x200):
        if claim + 8 <= len(rom):
            b = rom[claim:claim + 8]
            print(f"  0x{claim:X}: {b.hex(' ')}")
    # FIR sets appear at ARAM $190F in the snapshot; find them in the ROM
    fir = bytes(s.aram[0x190F:0x190F + 8])
    fhits = find_all(rom, fir)
    print(f"  ARAM $190F first 8 bytes = {fir.hex(' ')}")
    print(f"  occurrences in the ROM: {len(fhits)} at {[hex(h) for h in fhits]}")
    print()

    print("STEP 3 - the zero-page base, restated with a well-defined slicing offset")
    for label, base_off in (("headerless (correct)", 0), ("512-byte header (wrong)", 512)):
        body = rom[base_off:]
        print(f"  slicing offset {base_off}:")
        rows = []
        for dp in range(0, 0x100, 2):
            ptr = s.aram[dp] | (s.aram[dp + 1] << 8)
            if not (0x2000 <= ptr < 0x10000):
                continue
            pat = bytes(s.aram[ptr:ptr + 256])
            if len(pat) < 256:
                continue
            h = find_all(body, pat)
            if h:
                rows.append((dp, ptr, h[0] - ptr, len(h)))
        from collections import defaultdict
        bases = defaultdict(list)
        for dp, ptr, b, n in rows:
            bases[b].append((dp, ptr, n))
        for b, ent in sorted(bases.items(), key=lambda kv: -len(kv[1]))[:3]:
            print(f"    implied base 0x{b:X} from {len(ent)} pointers "
                  f"(window 256 B, match counts {min(n for _d, _p, n in ent)}"
                  f"..{max(n for _d, _p, n in ent)})")
    print()
    print("  The base is only a number once the slicing offset is named. The two runs above")
    print("  differ by exactly 0x200 and BOTH are internally consistent, which is why the")
    print("  consistency test alone cannot pick between them. rom_header.py picks it from")
    print("  the ROM's own internal header: slicing offset 0.")


if __name__ == "__main__":
    main()
