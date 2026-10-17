"""THE `$18B5` VOICE-GROUP TABLE: find the instruction that indexes it, or prove none exists.

The table: 32 u16 entries at `$18B5`-`$18F4`, ending exactly where the 12-entry pitch table
begins at `$18F5`. Its entries are code addresses (`$1014 x3, $108F x3, $110C x3, $118F x3,
$13C7 x4, $1221 x3, $1214 x2, $126B, $127F x2, $1396 x3, $1272, $1276, $13C7 x2, $13B0`), and
the repeats (runs of 3, one run of 4) look like a voice-group x voice-index shape. Nobody has
found the instruction that reads it.

METHOD - three independent searches, because "not found" is only a result if the search is
described:
  S1  every instruction in the FULL LINEAR decode of $0200-$181A whose absolute operand falls
      anywhere in $18B0-$18FF - direct indexing, either as a plain read or with +Y/+X.
  S2  every instruction naming $18B5-$18F4 as a 16-bit pointer anywhere in the driver,
      including the split-table idiom (low at base+2i, high at base+1+2i).
  S3  the push-hi/push-lo/RET idiom: sites that PUSH a computed value and RET into it, since
      that is how this driver dispatches from every other table it has.

Then, for any candidate found, resolve the index arithmetic and report whether a voice index
can reach all 32 entries.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
import re

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import decode_one  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
LO, HI = 0x0200, 0x181B
TAB_LO, TAB_HI = 0x18B5, 0x18F5


def main() -> None:
    S = load_all(FIXTURE)
    aram = S[0].aram

    print("THE TABLE, dumped from ARAM")
    print(f"  $18B5-$18F4, 32 u16 entries (little-endian, plain reading):")
    ents = [aram[TAB_LO + 2 * i] | (aram[TAB_LO + 2 * i + 1] << 8) for i in range(32)]
    for i in range(0, 32, 8):
        print(f"    [{i:2d}] " + " ".join(f"${e:04X}" for e in ents[i:i + 8]))
    print(f"  all entries inside the driver region $0200-$18FF: "
          f"{all(0x0200 <= e < 0x1900 for e in ents)}")
    print(f"  and the split-table reading (low $18B5+2i, high $18B6+2i) is the SAME thing:")
    print(f"    that is what a plain little-endian u16 read already does, so the two agree here.")
    print()

    print("=" * 82)
    print("S1  INSTRUCTIONS WITH AN ABSOLUTE OPERAND IN $18B0-$18FF (full linear decode)")
    print("=" * 82)
    found = []
    pc = LO
    while pc < HI:
        op = aram[pc]
        txt, ln, k = decode_one(aram, 0, pc)
        raw = list(aram[pc:pc + ln])
        if k in ("abs", "absx", "absy"):
            v = raw[1] | (raw[2] << 8)
            if 0x18B0 <= v <= 0x18FF:
                found.append((pc, v, txt, k, " ".join(f"{b:02X}" for b in raw)))
        pc += ln
    print(f"  sites: {len(found)}")
    for pc, v, txt, k, raw in found:
        print(f"    ${pc:04X}  {raw:10s} {txt:26s} -> ${v:04X}")
    print()

    print("=" * 82)
    print("S2  ANY REFERENCE TO $18B5-$18F4 SEEN AS A NUMBER (word or byte, any encoding)")
    print("=" * 82)
    # a 16-bit operand anywhere in $18B5..$18F4
    hits = []
    pc = LO
    while pc < HI:
        op = aram[pc]
        txt, ln, k = decode_one(aram, 0, pc)
        raw = list(aram[pc:pc + ln])
        for j in range(len(raw) - 1):
            v = raw[j] | (raw[j + 1] << 8)
            if TAB_LO <= v < TAB_HI:
                hits.append((pc, j, v, txt))
        pc += ln
    print(f"  sites whose operand bytes contain a value in ${TAB_LO:04X}-${TAB_HI - 1:04X}: "
          f"{len(hits)}")
    for pc, j, v, txt in hits[:20]:
        print(f"    ${pc:04X}  operand byte +{j} -> ${v:04X}   ({txt})")
    print()

    print("=" * 82)
    print("S3  THE PUSH-HI / PUSH-LO / RET DISPATCH IDIOM - every instance in the driver")
    print("=" * 82)
    # the idiom: PUSH A ; PUSH A ; ... RET  -- find every RET and look back for the pushes
    print("  every site that PUSHes two values and then RETs within a few instructions:")
    pc = LO
    sites = []
    while pc < HI:
        op = aram[pc]
        if op == 0x6F:      # RET
            # look back up to 16 bytes for two PUSHs
            back = aram[max(LO, pc - 16):pc]
            npush = sum(1 for b in back if b in (0x2D, 0x4D, 0x6D, 0x0D))
            if npush >= 2:
                sites.append((pc, npush))
        pc += 1
    print(f"  RET sites with >= 2 PUSHes in the preceding 16 bytes: {len(sites)}")
    for pc, n in sites:
        # disassemble the block
        start = max(LO, pc - 16)
        s = start
        while s < pc:
            txt, ln, k = decode_one(aram, 0, s)
            if s + ln > pc:
                break
            raw = " ".join(f"{b:02X}" for b in aram[s:s + ln])
            if s >= pc - 14:
                print(f"      ${s:04X}  {raw:10s} {txt}")
            s += ln
        print(f"      ${pc:04X}  RET")
        print()
    print("  For each, the table it dispatches through is named by the two absolute loads")
    print("  feeding the PUSHes. That is how the $182B and $181B dispatchers work, and it is")
    print("  the only mechanism in this driver that can reach a table without a visible index.")
    print()
    print("=" * 82)
    print("RESULT")
    print("=" * 82)
    if not found and not hits:
        print("  NO instruction in the linear decode of $0200-$181A has an absolute operand in")
        print("  $18B0-$18FF, and no operand byte pair anywhere in the driver evaluates into")
        print("  $18B5-$18F4. So the table is not read by a direct indexed read or by a")
        print("  little-endian pointer operand.")
        print()
        print("  That leaves exactly two possibilities, and they are distinguishable:")
        print("   (a) it is dispatched through the push-hi/push-lo/RET idiom, in which case its")
        print("       address appears as a computed operand and the S3 listing above is where to")
        print("       look; or")
        print("   (b) it is NOT READ AT ALL in this driver - dead data left from a build, or read")
        print("       only by a code path not present in FF5.")
        print("  Stating (b) as a possibility is the honest outcome: 'no reference found, and here")
        print("  is the search that would have found one' is a result, not a gap.")
    else:
        print("  references found - index arithmetic must now be resolved:")
        for pc, v, txt, k, raw in found:
            print(f"    ${pc:04X} names ${v:04X}: {txt}")


if __name__ == "__main__":
    main()
