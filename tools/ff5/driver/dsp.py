#!/usr/bin/env python3
"""dsp.py - find every DSP register write in the FF5 driver and resolve the
register number where it is statically known.

The S-DSP is reached through ARAM $F2 (register select) and $F3 (data), so a
write site is any instruction storing to $F2 followed by one storing to $F3.
KON is $x4C and KOFF is $x5C; the slur question is exactly "which sites write
those two registers, and what gates them".
"""

from __future__ import annotations

import sys
from typing import Dict, List, Optional, Tuple

import ff5_image as IMG
import spc700dis as D
import walk

REGNAMES = {
    0x0C: "MVOL(L)", 0x1C: "MVOL(R)", 0x2C: "EVOL(L)", 0x3C: "EVOL(R)",
    0x4C: "KON", 0x5C: "KOFF", 0x6C: "FLG", 0x7C: "ENDX",
    0x0D: "EFB", 0x2D: "P(L)", 0x3D: "P(R)", 0x4D: "EON", 0x5D: "DIR",
    0x6D: "ESA", 0x7D: "EDL", 0x0F: "FIR0",
}


def reg_for_voice(r: int) -> str:
    if 0x00 <= r <= 0x7F and (r & 0x0F) <= 0x09:
        v = r >> 4
        names = ["VOL(L)", "VOL(R)", "PITCHL", "PITCHH", "SRCN", "ADSR1",
                 "ADSR2", "GAIN", "ENVX", "OUTX"]
        return f"voice{v}.{names[r & 0x0F]}"
    return REGNAMES.get(r, "?")


def find_writes(aram: bytes):
    """Yield (pc, kind, regexpr) for every $F2 write and the $F3 write after."""
    out = []
    # linear sweep
    pc = 0x0200
    last_f2: Optional[Tuple[int, str]] = None
    prev_ins = None
    while pc < 0x1900:
        i = D.decode(aram, pc)
        t = i.text
        if t in ("MOV $F2,A", "MOV $F2,Y"):
            src = t[-1]
            last_f2 = (i.addr, src)
        elif t in ("MOV $F3,A", "MOV $F3,Y") and last_f2:
            out.append((last_f2[0], i.addr, last_f2[1], t[-1], prev_ins))
        pc += i.length
        prev_ins = i
    return out


def annotate(aram: bytes, f2pc: int) -> str:
    """Best-effort static register number for the write at f2pc.

    Looks backwards for the instruction that loaded A (or Y) immediately before
    the $F2 store."""
    pc = 0x0200
    seq = []
    while pc <= f2pc:
        i = D.decode(aram, pc)
        seq.append(i)
        pc += i.length
    # the load is the instruction just before the $F2 store
    if len(seq) >= 2:
        prev = seq[-2]
        t = prev.text
        if t.startswith("MOV A,#$"):
            return f"#$" + t[8:]
        if t.startswith("MOV Y,#$"):
            return f"#$" + t[8:]
        if t.startswith("MOV A,$") or t.startswith("MOV Y,$"):
            return t[6:] + " (dp)"
        if t.startswith("MOV A,(X)") or t.startswith("MOV A,[") \
                or "X]" in t or "+X" in t or t.startswith("MOV A,$"):
            return "(indexed)"
    return "?"


if __name__ == "__main__":
    aram, src = IMG.driver_image()
    print(f"; driver image from {src}")
    ws = find_writes(aram)
    print(f"total DSP write sites (store to $F2 ... store to $F3): {len(ws)}")
    print(f"{'$F2 site':>8} {'$F3 site':>8} {'src':>3} {'reg':<10} how")
    for f2, f3, s1, s2, _ in ws:
        how = annotate(aram, f2)
        print(f"  {f2:04X}    {f3:04X}     {s1}   {how:<10}")
