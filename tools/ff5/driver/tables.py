#!/usr/bin/env python3
"""tables.py - dump the FF5 command tables and find the code that reads them.

Decisive evidence for the dispatch mechanism is the *code*: on SPC700 an
absolute,Y read is `F6 lo hi` (MOV A,!abs+Y), and a direct-page indexed read is
`F7 dp` (MOV A,[dp]+Y).  So searching for the encoded table addresses finds the
consumers, and the consumer tells us the index law and the table extent.
"""

from __future__ import annotations

import sys

import ff5_image as IMG
import spc700dis as D


def hexdump(aram: bytes, lo: int, hi: int, per: int = 16) -> None:
    for a in range(lo, hi, per):
        chunk = aram[a:a + per]
        print(f"{a:04X}  {' '.join(f'{b:02X}' for b in chunk)}")


def find_abs_y_reads(aram: bytes, addr: int, lo: int = 0x200, hi: int = 0x1900):
    """Sites encoding MOV A,!$addr+Y  ->  F6 lo hi."""
    pat = bytes([0xF6, addr & 0xFF, addr >> 8])
    out = []
    i = lo
    while i < hi:
        if aram[i:i + 3] == pat:
            out.append(i)
        i += 1
    return out


def find_abs_reads(aram: bytes, addr: int, lo: int = 0x200, hi: int = 0x1900):
    """Sites encoding any 16-bit absolute reference to addr (the operand pair
    lo hi appearing at pc+1 of a 3-byte opcode)."""
    out = []
    for i in range(lo, hi - 2):
        if aram[i + 1] == (addr & 0xFF) and aram[i + 2] == (addr >> 8):
            if D.length_of(aram[i]) == 3:
                out.append((i, f"{aram[i]:02X}"))
    return out


if __name__ == "__main__":
    aram, src = IMG.driver_image()
    print(f"; driver image from {src}")
    if len(sys.argv) > 1 and sys.argv[1] == "hex":
        lo = int(sys.argv[2], 16)
        hi = int(sys.argv[3], 16)
        hexdump(aram, lo, hi)
    else:
        for addr, name in ((0x1887, "length table (VGMTrans match)"),
                           (0x182B, "candidate handler table")):
            sites = find_abs_y_reads(aram, addr)
            print(f"\n${addr:04X} {name}")
            print(f"  MOV A,!${addr:04X}+Y (F6 {addr & 0xFF:02X} {addr >> 8:02X}) "
                  f"found at: {[hex(s) for s in sites]}")
            sites2 = find_abs_reads(aram, addr)
            print(f"  any 3-byte opcode referencing ${addr:04X}: "
                  f"{[(hex(s), o) for s, o in sites2]}")
