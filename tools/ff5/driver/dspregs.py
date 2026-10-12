#!/usr/bin/env python3
"""dspregs.py - resolve the DSP register number at every $0655 write site.

$0655 is the driver's DSP write helper:  MOV $F2,Y ; MOV $F3,A ; RET
so the register written is whatever Y holds.  For each call/jmp site this
back-tracks through the linear instruction stream (bounded) to the instruction
that last loaded Y, and reports the register name.

This is the search that answers "which sites write KON ($x4C) or KOFF ($x5C)".
"""

from __future__ import annotations

from typing import List, Optional, Tuple

import ff5_image as IMG
import spc700dis as D

HELPER = 0x0655

VOICE_REG = ["VOL(L)", "VOL(R)", "PITCHL", "PITCHH", "SRCN", "ADSR1",
             "ADSR2", "GAIN", "ENVX", "OUTX"]
GLOBAL_REG = {0x0C: "MVOL(L)", 0x1C: "MVOL(R)", 0x2C: "EVOL(L)",
              0x3C: "EVOL(R)", 0x4C: "KON", 0x5C: "KOFF", 0x6C: "FLG",
              0x7C: "ENDX", 0x0D: "EFB", 0x2D: "PMON", 0x3D: "NON",
              0x4D: "EON", 0x5D: "DIR", 0x6D: "ESA", 0x7D: "EDL",
              0x0F: "FIR0", 0x1F: "FIR1", 0x2F: "FIR2", 0x3F: "FIR3",
              0x4F: "FIR4", 0x5F: "FIR5", 0x6F: "FIR6", 0x7F: "FIR7"}


def name(reg: int) -> str:
    if reg in GLOBAL_REG:
        return GLOBAL_REG[reg]
    if (reg & 0x0F) <= 9:
        return f"v{reg >> 4}.{VOICE_REG[reg & 0x0F]}"
    return f"${reg:02X}?"


def linear(aram: bytes):
    out = []
    pc = 0x0200
    while pc < 0x1900:
        out.append(D.decode(aram, pc))
        pc += out[-1].length
    return out


def backtrack(seq: List[D.Instruction], idx: int, n: int = 12) -> Optional[str]:
    """Find the last load of Y at or before seq[idx-1]."""
    for k in range(idx - 1, max(-1, idx - 1 - n), -1):
        t = seq[k].text
        if t.startswith("MOV Y,#$"):
            return t[8:]
        if t.startswith("MOV Y,$"):
            return t[6:] + " (dp)"
        if t.startswith("MOV Y,A"):
            return "(from A)"
        if t.startswith("MOV Y,(X)") or t.startswith("MOV Y,["):
            return "(indexed)"
    return None


if __name__ == "__main__":
    aram, src = IMG.driver_image()
    seq = linear(aram)
    byaddr = {i.addr: k for k, i in enumerate(seq)}
    sites = [i for i in seq if i.text in ("CALL $0655", "JMP $0655")]
    print(f"call sites for the DSP write helper ${HELPER:04X}: {len(sites)}")
    rows: List[Tuple[int, str, str]] = []
    for i in sites:
        k = byaddr[i.addr]
        reg = backtrack(seq, k)
        nm = name(int(reg, 16)) if reg and reg.startswith("$") else (reg or "?")
        rows.append((i.addr, reg or "?", nm))
    for a, reg, nm in rows:
        print(f"  {a:04X}  Y={reg:<14} {nm}")
    print()
    kon = [r for r in rows if r[1] == "$4C"]
    koff = [r for r in rows if r[1] == "$5C"]
    print(f"KON  ($4C) write sites: {[f'{a:04X}' for a, _, _ in kon]}")
    print(f"KOFF ($5C) write sites: {[f'{a:04X}' for a, _, _ in koff]}")
    # also: every $F2 store site, however reached
    print("\nevery instruction that writes $F2 (register select):")
    for i in seq:
        if "$F2" in i.text and ("MOV $F2" in i.text):
            print(f"  {i.addr:04X}  {' '.join(f'{b:02X}' for b in i.bytes):<11} {i.text}")
