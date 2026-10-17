"""Pin down the SPC header field layout empirically, because two readings are in play and
only one can be right.

The corpus has two decisive observations:
  * byte 0x24 == 0x1E in ALL 68 files. 0x1E = 30, and every file's signature says v0.30.
    So 0x24 is almost certainly the VERSION MINOR byte, not the ID666-present flag.
  * `raw[0x25] | raw[0x26]<<8 == 0x02A1` in 61/68 files. If the version-minor field is at
    0x24, then a normal little-endian PC word at 0x25 reads $02A1 - which is the S-PC700
    boot entry the main loop sits in.

Both facts together imply the layout is shifted one byte later than the version usually
quoted, which would put A/X/Y/PSW/SP at 0x27/0x28/0x29/0x2A/0x2B rather than
0x28/0x29/0x2A/0x2B/0x2C.

The falsifiable predictions of that shift:
  P1  byte 0x23 should be the ID666-present flag: 0x1A-ish for the 67 files that HAVE a tag,
      and different for ff6FierceBattle_ff5.spc, which has none.
  P2  bytes 0x21,0x22,0x23 should be the three 0x1A signature terminators.
  P3  the register values under the shifted layout should be the more plausible snapshot:
      SP should look like a stack pointer, not an arbitrary byte.
This script prints the raw bytes and evaluates P1-P3 rather than asserting them.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

FIXTURE = os.path.join(ROOT, 'FF5SNES')


def main() -> None:
    spcs = load_all(FIXTURE)
    print("raw header bytes 0x1E..0x2F, a representative sample")
    print(f"  {'file':38s} " + " ".join(f"{o:02X}" for o in range(0x1E, 0x30)))
    show = [s for s in spcs if os.path.basename(s.path) in (
        "101 Ahead on our Way.spc", "119 The Fierce Battle.spc",
        "121 Royal Palace.spc", "123 Run!.spc", "227 Piano Lesson 2.spc",
        "ff6FierceBattle_ff5.spc")]
    for s in show:
        b = s.raw
        print(f"  {os.path.basename(s.path):38s} " + " ".join(f"{b[o]:02X}" for o in range(0x1E, 0x30)))
    print()

    for addr in (0x21, 0x22, 0x23, 0x24, 0x25):
        c = Counter(s.raw[addr] for s in spcs)
        print(f"  byte 0x{addr:02X}: {dict(sorted(c.items()))}")
    print()

    print("P1/P2 - is 0x23 the ID666-present flag?")
    with_tag = [s for s in spcs if len(s.tag) > 0]
    without = [s for s in spcs if len(s.tag) == 0]
    print(f"  files with a tag   : {len(with_tag)}, raw[0x23] values: "
          f"{dict(sorted(Counter(s.raw[0x23] for s in with_tag).items()))}")
    print(f"  files without a tag: {len(without)}, raw[0x23] values: "
          f"{dict(sorted(Counter(s.raw[0x23] for s in without).items()))}")
    print(f"  files with raw[0x24]==0x1E: {sum(1 for s in spcs if s.raw[0x24] == 0x1E)}/68"
          "   (0x1E = 30 = the v0.30 minor version)")
    print()

    print("P3 - the register block under each candidate layout, over all 68 files")
    layouts = {
        "shifted (A@0x27 X@0x28 Y@0x29 PSW@0x2A SP@0x2B)": (0x27, 0x28, 0x29, 0x2A, 0x2B),
        "quoted  (A@0x28 X@0x29 Y@0x2A PSW@0x2B SP@0x2C)": (0x28, 0x29, 0x2A, 0x2B, 0x2C),
    }
    for name, (a, x, y, p, sp) in layouts.items():
        print(f"  {name}")
        for label, off in (("A", a), ("X", x), ("Y", y), ("PSW", p), ("SP", sp)):
            c = Counter(s.raw[off] for s in spcs)
            top = ", ".join(f"${v:02X}x{n}" for v, n in c.most_common(5))
            print(f"    {label:3s} @0x{off:02X}: {len(c):3d} distinct; top: {top}")
    print()
    print("  A stack pointer that is 0xFF or 0xEF-ish in most files argues for the layout")
    print("  whose SP column looks like a stack pointer rather than sequence data.")
    print()
    print("VERDICT INPUTS, not a verdict: both layouts are printed side by side above, and the")
    print("field that decides between them is 0x24 = 0x1E = the version minor. Whichever layout")
    print("is adopted must be stated next to every PC value quoted from it.")


if __name__ == "__main__":
    main()
