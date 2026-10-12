#!/usr/bin/env python3
"""xref.py - cross-reference finder for the FF5 driver.

The recursive walk (walk.py) reaches 1692 of the driver's bytes from the
snapshot PC and the 46 command handlers.  The remaining gaps are entered some
other way, so this tool scans every 3-byte absolute reference and every
direct-page write so the structure can be established rather than guessed.
"""

from __future__ import annotations

import sys
from collections import defaultdict
from typing import Dict, List

import ff5_image as IMG
import spc700dis as D


def scan_abs_refs(aram: bytes):
    """Every site whose instruction has a 16-bit absolute operand."""
    refs = defaultdict(list)
    pc = 0x0200
    while pc < 0x1900:
        i = D.decode(aram, pc)
        for x in i.xrefs:
            refs[x].append(pc)
        pc += i.length
    return refs


def scan_raw16(aram: bytes, target: int):
    """Every offset where the literal LE16 `target` appears (table entries)."""
    lo, hi = target & 0xFF, target >> 8
    out = []
    for i in range(0x0200, 0x1900 - 1):
        if aram[i] == lo and aram[i + 1] == hi:
            out.append(i)
    return out


def find_immediate(aram: bytes, opcode: int, imm: int):
    out = []
    for i in range(0x0200, 0x1900):
        if aram[i] == opcode and aram[i + 1] == imm:
            out.append(i)
    return out


if __name__ == "__main__":
    aram, src = IMG.driver_image()
    print(f"; driver image from {src}")
    if len(sys.argv) > 1 and sys.argv[1] == "abs":
        refs = scan_abs_refs(aram)
        for t in sorted(refs):
            sites = refs[t]
            print(f"${t:04X}: {len(sites):2d} ref(s)  {[f'{s:04X}' for s in sites]}")
    elif len(sys.argv) > 1 and sys.argv[1] == "target":
        t = int(sys.argv[2], 16)
        print(f"literal LE16 ${t:04X} appears at: "
              f"{[f'{s:04X}' for s in scan_raw16(aram, t)]}")
    elif len(sys.argv) > 1 and sys.argv[1] == "call":
        t = int(sys.argv[2], 16)
        b = bytes([0x3F, t & 0xFF, t >> 8])
        j = bytes([0x5F, t & 0xFF, t >> 8])
        hits = [f"{i:04X}" for i in range(0x0200, 0x18FE) if aram[i:i + 3] == b]
        hitj = [f"{i:04X}" for i in range(0x0200, 0x18FE) if aram[i:i + 3] == j]
        print(f"CALL ${t:04X} at {hits}")
        print(f"JMP  ${t:04X} at {hitj}")
        print(f"LE16 ${t:04X} literal at {[f'{s:04X}' for s in scan_raw16(aram, t)]}")
    else:
        print(__doc__)
