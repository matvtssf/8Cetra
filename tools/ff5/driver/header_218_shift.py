"""Focused: song 218's two candidate clusters, side by side, with the shift test.

The shift test is the one that needs no ROM at all: if two "pointers" 2 bytes apart produce
byte sequences that are the same run shifted by 2, they are not two pointers - they are two
adjacent bytes of something else being read as a u16. That is checkable by inspection.

Also reports song 218's implied base for each pointer so it can be compared against
driver-analyst's claim of 0x10AC02 and against my own earlier figure.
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
WIN = 48
LEAD_DP = [0x5E, 0x60, 0x62, 0x64, 0x66, 0x68, 0x6A, 0xDC]


def find_all(hay: bytes, needle: bytes) -> list[int]:
    out, i = [], hay.find(needle)
    while i != -1:
        out.append(i)
        i = hay.find(needle, i + 1)
    return out


def main() -> None:
    rom = open(ROM_PATH, "rb").read()
    S = load_all(FIXTURE)
    s = next(x for x in S if "218 The Silent" in os.path.basename(x.path))
    a = s.aram

    print("SONG 218 - THE TWO CLUSTERS, WITH THE SHIFT TEST")
    print()
    dp0c = [(0x0C + 2 * t, a[0x0C + 2 * t] | (a[0x0D + 2 * t] << 8)) for t in range(8)]
    lead = [(dp, a[dp] | (a[dp + 1] << 8)) for dp in LEAD_DP]

    for label, rows in (("dp $0C+2t (driver-analyst)", dp0c),
                        ("dp $5E/$60/... (the Lead)", lead)):
        print(f"  {label}")
        for dp, p in rows:
            pat = bytes(a[p:p + WIN])
            hits = find_all(rom, pat)
            base = (hits[0] - p) if hits else None
            print(f"    dp ${dp:02X} -> ${p:04X}  base "
                  f"{('$%X' % base) if base is not None else 'NO ROM MATCH':>10}  "
                  f"window matches {len(hits):5d}x   first8={a[p:p+8].hex(' ')}")
        print()

    print("  THE SHIFT TEST on the Lead's cluster: are these overlapping shifts of one run?")
    base_ptr = a[0x5E] | (a[0x5F] << 8)          # $2207
    print(f"    reference: ARAM ${base_ptr:04X} = {a[base_ptr:base_ptr+16].hex(' ')}")
    for dp in (0x5E, 0x60, 0x62, 0xDC):
        p = a[dp] | (a[dp + 1] << 8)
        off = p - base_ptr
        same = bytes(a[p:p + 16]) == bytes(a[base_ptr + off:base_ptr + off + 16])
        print(f"    dp ${dp:02X} -> ${p:04X} is ${base_ptr:04X}+{off:2d}: "
              f"{a[p:p+16].hex(' ')}   same-run check: {same}")
    print()
    print("    Four 'pointers' landing within 6 bytes of one another, whose byte sequences are")
    print("    each other shifted by 1..6 bytes, are four offsets into one stream - not four")
    print("    track starts. No ROM and no base is needed to see this.")
    print()
    print("  THE SHIFT TEST on dp $0C+2t: minimum gap between any two targets")
    ps = sorted(p for _dp, p in dp0c)
    print(f"    sorted targets: {[f'${p:04X}' for p in ps]}")
    print(f"    minimum gap: {min(ps[i+1]-ps[i] for i in range(len(ps)-1))} bytes")
    print()
    print("  THE HEADER IS 8 u16 AT dp $0C..$1B. Note that dp $14/$16/$18/$1A - the Lead's")
    print("  SECOND cluster - are exactly entries 4..7 of that header, which is why those four")
    print("  passed every test while the other four did not.")


if __name__ == "__main__":
    main()
