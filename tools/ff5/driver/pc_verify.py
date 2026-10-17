"""Verify the 7 non-$02A1 files against my own reader, and show both candidate layouts
side by side so the two can never drift apart again.

This file exists because I once quoted the WRONG LAYOUT's column as if it were the right
one, and the Lead caught it. The fix is structural: print the layout next to the value.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

FIXTURE = os.path.join(ROOT, 'FF5SNES')

# THE layout, derived in pc_field.py and confirmed by the Lead independently.
LAYOUT = "pc = raw[0x25] | (raw[0x26] << 8)"

# What the Lead reports the values should be, to be checked - not copied - here.
LEAD_LIST = {
    "121 Royal Palace.spc": 0x0E63,
    "123 Run!.spc": 0x13D3,
    "209 Waltz Suomi.spc": 0x13D3,
    "226 Piano Lesson 1.spc": 0x0385,
    "227 Piano Lesson 2.spc": 0x02DB,
    "233 Piano Lesson 8.spc": 0x038E,
    "ff6FierceBattle_ff5.spc": 0x0E37,
}


def main() -> None:
    spcs = load_all(FIXTURE)
    print(f"layout in use: {LAYOUT}")
    print()
    print(f"{'file':38s} {'0x25':>5} {'0x26':>5} {'PC (this layout)':>17} "
          f"{'LE16@0x26 (wrong)':>18}  {'Lead':>7}  match")
    allok = True
    for s in spcs:
        b = s.raw
        wrong = b[0x26] | (b[0x27] << 8)
        lead = LEAD_LIST.get(os.path.basename(s.path))
        name = os.path.basename(s.path)
        if s.pc != 0x02A1 or name in LEAD_LIST:
            leadstr = f"${lead:04X}" if lead is not None else ""
            if lead is not None:
                ok = (lead == s.pc)
                allok &= ok
                mark = "OK" if ok else "*** MISMATCH ***"
            else:
                mark = "(not in Lead list)"
            print(f"{name:38s} {b[0x25]:02X}    {b[0x26]:02X}    ${s.pc:04X}            "
                  f"${wrong:04X}             {leadstr:>7}  {mark}")
    print()
    print(f"pc == $02A1 : {sum(1 for s in spcs if s.pc == 0x02A1)}/68")
    print(f"pc != $02A1 : {sum(1 for s in spcs if s.pc != 0x02A1)}/68")
    print()
    print("distinct PC values:", {f"${p:04X}": sum(1 for s in spcs if s.pc == p)
                                  for p in sorted({s.pc for s in spcs})})
    print()
    print(f"every Lead-supplied value agrees with my reader: {allok}")
    if not allok:
        raise SystemExit("MISMATCH between the Lead's list and my derivation")

    # Does the PC field predict anything about the rest of the snapshot?
    print()
    print("is the PC field a usable song-identity or playability signal?")
    for s in spcs:
        if s.pc != 0x02A1:
            print(f"  {os.path.basename(s.path):38s} pc=${s.pc:04X} "
                  f"-> ARAM there: {s.block(s.pc, 8).hex(' ')}")


if __name__ == "__main__":
    main()
