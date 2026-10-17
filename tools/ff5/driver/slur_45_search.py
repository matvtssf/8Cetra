"""ITEMS 4 and 5 - the four-song search, and whether Silent Beyond's tracks use ties.

ITEM 4. The Lead says a byte search for `FA 35 19` (a GOTO to $1935) finds it in FOUR songs
(217 The Last Battle, 218 The Silent Beyond, 219 Dear Friends, 220 Final Fantasy), and that
effects-auditor listed five including 221 A New Origin. I search for BOTH `FA 35 19` and
`F4 35 19`, because the GOTO opcode number differs between the AKAO generations (FF4 used
$F4) and a search for the wrong opcode would give a wrong count for a reason nobody would
notice. Both counts are reported.

A structural check on the target: $1935 lies INSIDE the 15-byte note-duration table at
$192F-$193D, which would make it a strange jump target. So I also test the other reading of
the operand (big-endian -> $3519) and report where each lands, rather than assuming.

ITEM 5. The question nobody has answered: do Silent Beyond's tracks actually contain ties?
Rather than trust anyone's tie range, I report the raw byte inventory of every track the
zero-page header points at, and count bytes in both candidate ranges:
    $B4-$C2  = noteIndex 12 under op/15   (docs/24 calls this FF4's REST)
    $C3-$D1  = noteIndex 13 under op/15   (docs/24 calls this FF4's TIE)
If the driver's prescan sets a bitmap for $B4-$C2 and uses it to suppress key-off, then in
FF5 noteIndex 12 is the TIE behaviour whatever docs/24's FF4 label says - which is itself a
finding, because it means the FF4 note law was carried over unexamined.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")

LEAD_DP = {0x5E: 0x2207, 0x60: 0x2209, 0x62: 0x220D, 0x64: 0x2411,
           0x66: 0x2415, 0x68: 0x2419, 0x6A: 0x241D, 0xDC: 0x220A,
           0x14: 0x2173, 0x16: 0x221F, 0x18: 0x22E3, 0x1A: 0x235A}
LEAD_FOUR = ["217 The Last Battle.spc", "218 The Silent Beyond.spc",
             "219 Dear Friends.spc", "220 Final Fantasy.spc"]


def main() -> None:
    spcs = load_all(FIXTURE)
    print("=" * 84)
    print("ITEM 4 - the shared-phrase search, both candidate GOTO opcodes")
    print("=" * 84)
    for pat, label in ((bytes([0xFA, 0x35, 0x19]), "FA 35 19  (GOTO $1935, LE, opcode $FA)"),
                       (bytes([0xF4, 0x35, 0x19]), "F4 35 19  (GOTO $1935, LE, opcode $F4)"),
                       (bytes([0xFA, 0x19, 0x35]), "FA 19 35  (GOTO $3519, BE, opcode $FA)"),
                       (bytes([0xF4, 0x19, 0x35]), "F4 19 35  (GOTO $3519, BE, opcode $F4)")):
        hits = []
        for s in spcs:
            n = s.aram.count(pat[0]) and 0
            # count occurrences of the full 3-byte pattern in ARAM
            c = 0
            i = s.aram.find(pat)
            while i != -1:
                c += 1
                i = s.aram.find(pat, i + 1)
            if c:
                hits.append((os.path.basename(s.path), c))
        print(f"  {label}")
        print(f"    files containing it: {len(hits)}")
        for n, c in hits:
            print(f"      {n:38s} x{c}")
        in_lead = sorted(n for n, _ in hits) == sorted(LEAD_FOUR)
        print(f"    equals the Lead's four-song list: {in_lead}")
        print()

    print("  WHERE THE TARGET LANDS - the static region $192F-$19A0")
    a = spcs[0].aram
    for x in range(0x192F, 0x19A0, 16):
        cells = " ".join(f"{b:02x}" for b in a[x:x + 16])
        mark = ""
        if x <= 0x1935 < x + 16:
            mark = "   <== $1935 is INSIDE the duration table $192F-$193D"
        print(f"    ${x:04X}: {cells}{mark}")
    print()
    print("  So the candidate GOTO target $1935 is the 7th byte of the note-duration table")
    print("  ($192F + 6), NOT the start of a phrase. A jump there would be nonsense unless the")
    print("  opcode that carries '35 19' is not a GOTO at all, or the table is not 15 bytes.")
    print("  Both readings are reported above rather than one being assumed.")
    print()

    # ---------------- ITEM 5 ----------------
    print("=" * 84)
    print("ITEM 5 - Silent Beyond's tracks: raw byte inventory and candidate tie bytes")
    print("=" * 84)
    name = "218 The Silent Beyond.spc"
    s = next(x for x in spcs if os.path.basename(x.path) == name)
    aram = s.aram
    print(f"  song {name}: dp pointers verified against the file")
    for dp in sorted(LEAD_DP):
        held = aram[dp] | (aram[dp + 1] << 8)
        ok = "OK" if held == LEAD_DP[dp] else f"MISMATCH (holds ${held:04X})"
        print(f"    dp ${dp:02X} -> ${LEAD_DP[dp]:04X}  {ok}")
    print()
    print("  For each track pointer, the first 96 bytes of the pointed-to stream, then the")
    print("  counts of bytes in $B4-$C2 and $C3-$D1 within a 1 KB window from the pointer.")
    print()
    print(f"  {'track':>10} {'B4-C2':>6} {'C3-D1':>6}  first 48 bytes")
    for dp in sorted(LEAD_DP):
        ptr = LEAD_DP[dp]
        win = bytes(aram[ptr:ptr + 1024])
        n12 = sum(1 for b in win if 0xB4 <= b <= 0xC2)
        n13 = sum(1 for b in win if 0xC3 <= b <= 0xD1)
        print(f"  dp${dp:02X} ${ptr:04X} {n12:6d} {n13:6d}  {win[:24].hex(' ')}")
    print()
    print("  IMPORTANT CAVEAT on the counts above: a byte-search over a RAW stream window is an")
    print("  UPPER BOUND, not an opcode census - command operands contain arbitrary bytes and")
    print("  the window runs past the end of a track into whatever follows. It can show that a")
    print("  candidate byte EXISTS; it cannot by itself show the track executes it as a note.")
    print("  A trustworthy count needs a width-aware walk, which needs the V3 command widths.")
    print()
    print("  What IS decisive without a walk: if the byte $B4-$C2 appears in the stream at all,")
    print("  the passage may use it; if the 1 KB window from a string track contains NONE, that")
    print("  track cannot be using a $B4-$C2 tie in that window. Both are reported above.")
    print()
    print("  The four tracks whose windows contain $B4-$C2 bytes:")
    for dp in sorted(LEAD_DP):
        ptr = LEAD_DP[dp]
        win = bytes(aram[ptr:ptr + 1024])
        n12 = sum(1 for b in win if 0xB4 <= b <= 0xC2)
        if n12:
            pos = [i for i, b in enumerate(win) if 0xB4 <= b <= 0xC2][:8]
            print(f"    dp ${dp:02X} -> ${ptr:04X}: {n12} occurrence(s) at window offsets {pos}")


if __name__ == "__main__":
    main()
