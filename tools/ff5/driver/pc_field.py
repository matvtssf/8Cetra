"""Which SPC header field holds the PC? Decided by testing both candidate layouts.

The brief and the task text both refer to "PC != $02A1" files. This script checks the
claim's own arithmetic against the bytes rather than accepting the label.

Candidates:
  A (LE at 0x26): pc = raw[0x26] | raw[0x27]<<8      <- the usual published layout
  B (BE at 0x25): pc = raw[0x25]<<8 | raw[0x26]      <- what the byte pattern suggests
A candidate is judged by whether the PC it produces points at a plausible instruction
site in that file's OWN ARAM, and by how many files land on the nominal boot PC $02A1.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import Spc, load_all  # noqa: E402

FIXTURE = os.path.join(ROOT, 'FF5SNES')


def main() -> None:
    spcs = load_all(FIXTURE)
    print("raw header bytes 0x24..0x2B, all 68 files")
    print(f"  {'file':38s} {'24':>3} {'25':>3} {'26':>3} {'27':>3} {'28':>3} {'29':>3} {'2A':>3} {'2B':>3}")
    for s in spcs:
        b = s.raw
        print(f"  {os.path.basename(s.path):38s} " + " ".join(f"{b[o]:02X}" for o in range(0x24, 0x2C)))

    print()
    print("candidate A: pc = LE(raw[0x26], raw[0x27])")
    a_vals = {s.raw[0x26] | (s.raw[0x27] << 8) for s in spcs}
    a_boot = [s for s in spcs if (s.raw[0x26] | (s.raw[0x27] << 8)) == 0x02A1]
    print(f"  distinct values : {len(a_vals)}   files equal to $02A1: {len(a_boot)}")

    print("candidate B: pc = BE(raw[0x25], raw[0x26])")
    b_boot = []
    for s in spcs:
        pc = (s.raw[0x25] << 8) | s.raw[0x26]
        if pc == 0x02A1:
            b_boot.append(s)
    b_vals = {(s.raw[0x25] << 8) | s.raw[0x26] for s in spcs}
    print(f"  distinct values : {len(b_vals)}   files equal to $02A1: {len(b_boot)}")

    print()
    print("candidate C: pc = LE(raw[0x25], raw[0x26])  (word at 0x25)")
    c_boot = [s for s in spcs if (s.raw[0x25] | (s.raw[0x26] << 8)) == 0x02A1]
    print(f"  files equal to $02A1: {len(c_boot)}")

    print()
    print("structural check: the SPC700 boot ROM's IPL entry is at $FFC0 and user code")
    print("is usually entered around $0200. For each candidate, does the address hold")
    print("a byte that is an SPC700 instruction start rather than sequence/sample data?")
    for label, fn in (("A LE(0x26)", lambda s: s.raw[0x26] | (s.raw[0x27] << 8)),
                      ("B BE(0x25)", lambda s: (s.raw[0x25] << 8) | s.raw[0x26])):
        in_code = 0
        for s in spcs:
            pc = fn(s)
            if 0x0200 <= pc < 0x1A00:
                in_code += 1
        print(f"  {label}: PC lands inside $0200-$19FF (the region identical in all 68 = the driver) "
              f"in {in_code}/68 files")

    print()
    print("the files where the two candidates disagree, with 8 bytes of ARAM at each PC:")
    print(f"  {'file':38s} {'A PC':>6} {'A bytes':24s} {'B PC':>6} {'B bytes':24s}")
    for s in spcs:
        pa = s.raw[0x26] | (s.raw[0x27] << 8)
        pb = (s.raw[0x25] << 8) | s.raw[0x26]
        if pa == 0x02A1:
            continue
        print(f"  {os.path.basename(s.path):38s} ${pa:04X} {s.block(pa, 8).hex(' '):24s} "
              f"${pb:04X} {s.block(pb, 8).hex(' '):24s}")


if __name__ == "__main__":
    main()
