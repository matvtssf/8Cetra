#!/usr/bin/env python3
"""handlers.py - per-command handler disassembly and the RAM variable it writes.

For each command $D2..$FF this prints the handler body (from the handler
address in the driver's own table at $182B up to its first RET/JMP), plus a
summary of every direct-page / absolute store the body performs.  That summary
IS the RAM variable map for the command.
"""

from __future__ import annotations

import re
import sys
from typing import Dict, List, Tuple

import ff5_image as IMG
import spc700dis as D
import walk

NAMES = {
    0xD2: "Volume", 0xD3: "VolumeFade", 0xD4: "Pan", 0xD5: "PanFade",
    0xD6: "PitchSlide", 0xD7: "VibratoOn", 0xD8: "VibratoOff",
    0xD9: "TremoloOn", 0xDA: "TremoloOff", 0xDB: "PanLfoOn",
    0xDC: "PanLfoOff", 0xDD: "NoiseFreq", 0xDE: "NoiseOn", 0xDF: "NoiseOff",
    0xE0: "PitchModOn", 0xE1: "PitchModOff", 0xE2: "EchoOn", 0xE3: "EchoOff",
    0xE4: "Octave", 0xE5: "OctaveUp", 0xE6: "OctaveDown",
    0xE7: "TransposeAbs", 0xE8: "TransposeRel", 0xE9: "Tuning",
    0xEA: "ProgChange", 0xEB: "AdsrAR", 0xEC: "AdsrDR", 0xED: "AdsrSL",
    0xEE: "AdsrSR", 0xEF: "AdsrDefault", 0xF0: "LoopStart",
    0xF1: "LoopEnd", 0xF2: "End", 0xF3: "Tempo", 0xF4: "TempoFade",
    0xF5: "EchoVolume", 0xF6: "EchoVolumeFade", 0xF7: "EchoFeedbackFir",
    0xF8: "MasterVolume", 0xF9: "LoopBreak", 0xFA: "Goto",
    0xFB: "CpuControlledJump", 0xFC: "?FC", 0xFD: "?FD", 0xFE: "?FE",
    0xFF: "?FF",
}

TERMINATORS = {"RET", "RET1", "BRK"}


def body(aram: bytes, start: int, cap: int = 60):
    out = []
    pc = start
    for _ in range(cap):
        i = D.decode(aram, pc)
        out.append(i)
        pc += i.length
        if i.mnemonic in TERMINATORS or i.mnemonic == "JMP":
            break
    return out


def stores(body_ins) -> List[str]:
    out = []
    for i in body_ins:
        m = i.text
        if m.startswith("MOV $") and ",A" in m:
            out.append(m)
        elif m.startswith("MOV $") and ",Y" in m:
            out.append(m)
        elif m.startswith("MOV $") and "," in m and "+" not in m:
            out.append(m)
    return out


if __name__ == "__main__":
    aram, src = IMG.driver_image()
    hs = walk.handlers(aram)
    ls = walk.lengths(aram)
    want = None
    if len(sys.argv) > 1:
        want = [int(x, 16) for x in sys.argv[1:]]
    seen = {}
    for i in range(46):
        cmd = 0xD2 + i
        if want and cmd not in want:
            continue
        h = hs[i]
        print(f"\n===== ${cmd:02X} {NAMES.get(cmd, '?'):<20} handler ${h:04X} "
              f"operands {ls[i]} =====")
        b = body(aram, h)
        for ins in b:
            t = f"   -> ${ins.target:04X}" if ins.target is not None else ""
            print(f"  {ins.addr:04X}  {' '.join(f'{x:02X}' for x in ins.bytes):<11} "
                  f"{ins.text}{t}")
        if b[-1].mnemonic != "RET":
            print(f"  ... (ends with {b[-1].mnemonic}, continues)")
