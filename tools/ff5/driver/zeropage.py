#!/usr/bin/env python3
"""zeropage.py - the zero-page track-pointer map, read off the driver code.

The command interpreter at $05A7 does:

    05A7  F4 0C   MOV A,$0C+X
    05A9  FB 0D   MOV Y,$0D+X
    05AB  DA 2C   MOVW $2C,YA        ; $2C = this track's stream pointer

so track t's sequence pointer is the u16 at dp $(0x0C + 2t) : $(0x0D + 2t),
which is 8 tracks (dp $0C..$1B) for bank 0.  This tool checks that claim
against the snapshots rather than assuming it, by (a) listing every dp pair
that points into the copied sequence region, and (b) matching the pointed-to
bytes against the ROM.
"""

from __future__ import annotations

import sys
from typing import Dict, List, Tuple

import ff5_image as IMG


def dp_pairs(aram: bytes) -> List[Tuple[int, int, int]]:
    """(dp, value, romoffset-or-None) for every even dp whose u16 looks like a
    pointer into ARAM $1C00-$4800."""
    rom = IMG.rom_bytes()
    out = []
    for dp in range(0, 0x100, 2):
        v = aram[dp] | (aram[dp + 1] << 8)
        if 0x1C00 <= v <= 0x47FF:
            probe = aram[v:v + 8]
            ro = rom.find(probe) if len(probe) == 8 else -1
            out.append((dp, v, ro))
    return out


def track_pointers(aram: bytes, n: int = 8) -> List[Tuple[int, int, int]]:
    rom = IMG.rom_bytes()
    out = []
    for t in range(n):
        dp = 0x0C + 2 * t
        v = aram[dp] | (aram[dp + 1] << 8)
        probe = aram[v:v + 8] if 0x0200 <= v < 0xF000 else b""
        ro = rom.find(probe) if len(probe) == 8 else -1
        out.append((dp, v, ro))
    return out


def rom_base_for(aram: bytes, v: int) -> int:
    """If the bytes at ARAM v are in the ROM, return the implied base such that
    file offset == base + ARAM address."""
    rom = IMG.rom_bytes()
    probe = aram[v:v + 16]
    ro = rom.find(probe)
    return ro - v if ro >= 0 else -1


if __name__ == "__main__":
    want = sys.argv[1] if len(sys.argv) > 1 else None
    spcs = IMG.all_spcs()
    if want:
        spcs = [p for p in spcs if want.lower() in p.lower()]
    for p in spcs[:1]:
        aram, dsp, hdr = IMG.read_spc(p)
        print(f"=== {p.split(chr(92))[-1]}   PC=${hdr['pc']:04X} "
              f"A=${hdr['a']:02X} title={hdr['title']!r}")
        print("\n-- dp $0C + 2t : the track stream pointers the code uses --")
        for t, (dp, v, ro) in enumerate(track_pointers(aram, 8)):
            base = rom_base_for(aram, v) if 0x1C00 <= v <= 0x4800 else -1
            first = aram[v:v + 6]
            print(f"  track {t}  dp ${dp:02X}/${dp + 1:02X} = ${v:04X}  "
                  f"rom={'0x%X' % ro if ro >= 0 else '-':>9} "
                  f"base={'0x%X' % base if base >= 0 else '-':>8}  "
                  f"bytes={' '.join(f'{b:02X}' for b in first)}")
        print("\n-- every even dp whose u16 points into $1C00-$47FF --")
        for dp, v, ro in dp_pairs(aram):
            base = rom_base_for(aram, v)
            print(f"  dp ${dp:02X}/${dp + 1:02X} = ${v:04X}  "
                  f"rom={'0x%X' % ro if ro >= 0 else '-':>9} "
                  f"base={'0x%X' % base if base >= 0 else '-':>8}")
        print("\n-- dp $5C + X : the per-track loop level read at $05AD --")
        for t in range(8):
            dp = 0x5C + 2 * t
            print(f"  track {t}  dp ${dp:02X} = ${aram[dp]:02X}   "
                  f"dp ${dp + 1:02X} = ${aram[dp + 1]:02X}")
