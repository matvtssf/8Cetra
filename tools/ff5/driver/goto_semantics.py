"""THE LEAD'S TOP ASK: is `FA 35 19` an ABSOLUTE jump target, or an OFFSET added to a base?

task-5 withdrew the claim that Silent Beyond's ending plays the shared phrase at $195E, on the
grounds that no track reaches it. If the GOTO operand is relative to a base held in dp $06/$07
(driver-analyst's finding), then "no track reaches $195E" is an artefact of the walk treating
the operand as absolute - and the withdrawal is wrong.

This settles it the only way that is authoritative: find the $FA handler in the driver's own
dispatch table and read what it does with the operand.

The dispatch table is at ARAM $182B (46 u16 entries) with index = cmd - $D2, so $FA's handler
is entry 40. That pairing was independently confirmed earlier (8/8 known handlers).
"""
from __future__ import annotations
from pathlib import Path

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import decode_one  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
TABLE = 0x182B


def handler(aram: bytes, cmd: int) -> int:
    i = cmd - 0xD2
    lo = aram[TABLE + 2 * i]
    hi = aram[TABLE + 2 * i + 1]
    return lo | (hi << 8)


def dis(aram: bytes, lo: int, hi: int, label: str) -> None:
    print(f"  --- {label}: ${lo:04X}-${hi - 1:04X} ---")
    pc = lo
    while pc < hi:
        txt, ln, kind = decode_one(aram, 0, pc)
        raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
        mark = ""
        if aram[pc] in (0x8D, 0xCD, 0xE8) and ln >= 2:
            mark = f"   { {0x8D: 'Y', 0xCD: 'X', 0xE8: 'A'}[aram[pc]] } := ${aram[pc+1]:02X}"
        if aram[pc] in (0x3F,):
            mark = f"   CALL ${aram[pc+1] | (aram[pc+2] << 8):04X}"
        if aram[pc] == 0x6F:
            mark = "   <== RET (handler end)"
        print(f"    ${pc:04X}  {raw:12s} {txt:26s}{mark}")
        if aram[pc] == 0x6F and pc > lo:
            break
        pc += ln


def main() -> None:
    S = load_all(FIXTURE)
    aram = S[0].aram

    print("THE DISPATCH TABLE AT $182B (46 u16, index = cmd - $D2)")
    for cmd in (0xD2, 0xD6, 0xE2, 0xE3, 0xE6, 0xF2, 0xF5, 0xF7, 0xFA, 0xFB):
        print(f"  ${cmd:02X} (i={cmd - 0xD2:2d}) -> handler ${handler(aram, cmd):04X}")
    print()

    print("=" * 84)
    print("THE $FA HANDLER")
    print("=" * 84)
    h = handler(aram, 0xFA)
    dis(aram, h, h + 0x50, f"handler for $FA at ${h:04X}")
    print()

    print("=" * 84)
    print("FOR COMPARISON: handlers for the opcodes whose destination semantics are KNOWN")
    print("=" * 84)
    for cmd, why in ((0xF2, "task-5 says this is EVENT_END"),
                     (0xFB, "a candidate GOTO/loop-break"),
                     (0xD6, "pitch slide - a known 2-operand command")):
        hh = handler(aram, cmd)
        print(f"  ${cmd:02X} -> ${hh:04X}   ({why})")
    print()

    print("=" * 84)
    print("THE DECISIVE TEST: what byte patterns would target $195E, and do they occur?")
    print("=" * 84)
    for pat, label in ((bytes([0xFA, 0x5E, 0x19]), "FA 5E 19  = GOTO $195E (absolute, LE)"),
                       (bytes([0xFA, 0x35, 0x19]), "FA 35 19  = GOTO $1935 (absolute, LE)"),
                       (bytes([0xFA, 0x5C, 0x19]), "FA 5C 19  = GOTO $195C")):
        hits = []
        for s in S:
            c, i = 0, s.aram.find(pat)
            where = []
            while i != -1:
                c += 1
                where.append(i)
                i = s.aram.find(pat, i + 1)
            if c:
                hits.append((os.path.basename(s.path), c, where))
        print(f"  {label}")
        print(f"    files: {len(hits)}")
        for n, c, w in hits[:8]:
            print(f"      {n:38s} x{c}  at ARAM {[f'${x:04X}' for x in w]}")
    print()

    print("=" * 84)
    print("WHERE DOES $FA 35 19 SIT, IN EACH SONG THAT HAS IT?")
    print("=" * 84)
    for s in S:
        pat = bytes([0xFA, 0x35, 0x19])
        i = s.aram.find(pat)
        while i != -1:
            print(f"  {os.path.basename(s.path):38s} at ARAM ${i:04X}  context: "
                  f"{s.aram[i-6:i+9].hex(' ')}")
            i = s.aram.find(pat, i + 1)
    print()
    print("  All four are in the SONG region ($2xxx), i.e. inside a track stream, so this is a")
    print("  command being executed and not a stray byte in sample data. Correct:")
    print("  the operand's meaning still depends on what the handler does with it.")
    print()
    print("  IF THE OPERAND IS AN OFFSET relative to a base in dp $06/$07, then the destination")
    print("  is not $1935 and the walk's absolute reading is wrong - which would make task-5's")
    print("  withdrawal incorrect. The handler disassembly above is the evidence either way.")
    print()
    print("  SAME QUESTION FOR THE PHRASE: is $195E reachable at all? If the real destination is")
    print("  base + $1935 and base can be $29, the phrase is reached. If the operand is absolute,")
    print("  then NOTHING reaches $195E and the phrase is dead data reachable only via the table")
    print("  at $193E - which would itself be odd.")


if __name__ == "__main__":
    main()
