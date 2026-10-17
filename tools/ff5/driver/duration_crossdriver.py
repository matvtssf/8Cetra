"""THE DECISIVE STATIC TEST the Lead's `$192F` question actually needs.

FF5's duration table, read straight from its ARAM at $192F, is
    C0 90 60 40 48 30 20 24 18 10 0C 08 06 04 03   = 192 144 96 64 72 48 32 36 24 16 12 8 6 4 3
which is NOT monotone non-increasing (it ascends at 64->72 and 32->36). A duration ladder that
ascends is musically odd, so either FF5's ladder is genuinely ordered that way, or something
about the reading is wrong.

docs/24 section 1.2 records FF4's table - read, it says, from FF4's own driver at ARAM $18B1 -
as
    C0 90 60 48 40 30 24 20 18 10 0C 08 06 04 03   = 192 144 96 72 64 48 36 32 24 16 12 8 6 4 3
which IS monotone. The two are PERMUTATIONS of the same 15 values, differing by exactly two
adjacent transpositions - indices (3,4) and (6,7).

That is the signature of a transcription slip as readily as of a real driver difference, and it
matters because the round has been ASSERTING "FF5's table is not FF4's" and building on it.

**FF4 .spc snapshots are on this machine** (FF4SNES/), so this does not need to be argued:
read FF4's own ARAM and see which byte sequence is actually there. Both candidate patterns are
searched, so the answer is whichever EXISTS rather than whichever I expect.

This is the same shape as the checks that have been working all round: find the thing in the
data, do not trust the transcription of it.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

ROOT = str(Path(__file__).resolve().parents[3])
FF4 = os.path.join(ROOT, "FF4SNES")
FF5 = os.path.join(ROOT, "FF5SNES")

DOCS24 = bytes([0xC0, 0x90, 0x60, 0x48, 0x40, 0x30, 0x24, 0x20, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03])
FF5_BYTES = bytes([0xC0, 0x90, 0x60, 0x40, 0x48, 0x30, 0x20, 0x24, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03])


def read_aram(path: str) -> bytes:
    raw = open(path, "rb").read()
    return raw[0x100:0x100 + 0x10000]


def find_all(hay: bytes, needle: bytes) -> list[int]:
    out, i = [], hay.find(needle)
    while i != -1:
        out.append(i)
        i = hay.find(needle, i + 1)
    return out


def main() -> None:
    import glob
    ff4_files = sorted(glob.glob(os.path.join(FF4, "*.spc")))
    print(f"FF4 snapshots found: {len(ff4_files)}")
    if not ff4_files:
        print("no FF4 snapshots; this test cannot run")
        return

    print()
    print("=" * 84)
    print("STEP 1 - what is at FF4's ARAM $18B1 (where docs/24 section 1.2 says the table is)")
    print("=" * 84)
    for p in ff4_files[:5]:
        a = read_aram(p)
        print(f"  {os.path.basename(p):34s} $18B1: {a[0x18B1:0x18B1 + 15].hex(' ')}")
    print()

    print("=" * 84)
    print("STEP 2 - SEARCH FF4's ARAM for BOTH candidate sequences (which one EXISTS?)")
    print("=" * 84)
    docs_hits = Counter()
    ff5_hits = Counter()
    docs_where = Counter()
    ff5_where = Counter()
    for p in ff4_files:
        a = read_aram(p)
        for h in find_all(a, DOCS24):
            docs_hits[p] += 1
            docs_where[h] += 1
        for h in find_all(a, FF5_BYTES):
            ff5_hits[p] += 1
            ff5_where[h] += 1
    print(f"  files whose ARAM contains docs/24's sequence C0 90 60 48 40 30 24 20...: "
          f"{len(docs_hits)}/{len(ff4_files)}")
    if docs_where:
        print(f"    at ARAM address(es): {[f'${x:04X}' for x in sorted(docs_where)]}")
    print(f"  files whose ARAM contains FF5's sequence     C0 90 60 40 48 30 20 24...: "
          f"{len(ff5_hits)}/{len(ff4_files)}")
    if ff5_where:
        print(f"    at ARAM address(es): {[f'${x:04X}' for x in sorted(ff5_where)]}")
    print()

    print("=" * 84)
    print("STEP 3 - THE VERDICT")
    print("=" * 84)
    if docs_where and not ff5_where:
        print("  FF4's driver contains docs/24's sequence and NOT FF5's.")
        print("  => THE TWO DRIVERS GENUINELY DIFFER. FF5's non-monotone ladder is real, and the")
        print("     round's 'FF5's table is not FF4's' is CONFIRMED [V] from FF4's own bytes.")
        print("  => And FF5's ladder really does ascend at 64->72 and 32->36, so the open question")
        print("     is whether durIndex orders it by length - which still needs the span trace.")
    elif ff5_where and not docs_where:
        print("  FF4's driver contains FF5's sequence and NOT docs/24's.")
        print("  => docs/24 SECTION 1.2 IS A TRANSCRIPTION ERROR, and the round has been treating")
        print("     a documentation slip as a driver difference. FF5's ladder is NOT special; both")
        print("     drivers share one non-monotone table, and the open question becomes why THAT")
        print("     table is non-monotone rather than why the two differ.")
    elif docs_where and ff5_where:
        print("  BOTH sequences occur in FF4's ARAM. Then the table address is ambiguous and the")
        print("  comparison must be made at the SPECIFIC address docs/24 names, not by search.")
        print(f"    docs/24 sequence at: {[f'${x:04X}' for x in sorted(docs_where)]}")
        print(f"    FF5 sequence   at: {[f'${x:04X}' for x in sorted(ff5_where)]}")
    else:
        print("  NEITHER sequence occurs in FF4's ARAM as a contiguous 15-byte run. That means the")
        print("  table is not byte-for-byte what either source says - both transcriptions are")
        print("  suspect, and the FF4 table must be re-read from its own driver code.")
    print()

    # ---- confirm the FF4 address from FF4's own code, if the pattern is there ----
    print("=" * 84)
    print("STEP 4 - CROSS-CHECK: what is at FF4 $18B1 across ALL FF4 files?")
    print("=" * 84)
    vals = Counter()
    for p in ff4_files:
        a = read_aram(p)
        vals[a[0x18B1:0x18B1 + 15]] += 1
    for v, n in vals.most_common():
        tag = ""
        if v == DOCS24:
            tag = "  <== docs/24's table"
        elif v == FF5_BYTES:
            tag = "  <== FF5's table"
        print(f"  x{n:3d}  {v.hex(' ')}{tag}")
    print()
    print("  If $18B1 is the same in every FF4 file, the driver region is shared there too and the")
    print("  single value IS FF4's table - no search needed, and no ambiguity.")
    print()
    print("  AND FF5's table for comparison, from FF5's own ARAM $192F:")
    a5 = read_aram(sorted(glob.glob(os.path.join(FF5, "*.spc")))[0])
    print(f"    $192F: {a5[0x192F:0x192F + 15].hex(' ')}")


if __name__ == "__main__":
    main()
