"""Attacking task-6's three open items, independently.

(A) THE EON REFRESH. task-6 reports that both EON writers ($022F init, $0E20 per-frame) load
    A=0 first, so both read as `EON <- 0`, yet all 68 snapshots show DSP $4D == dp $C5 != 0.
    They could find no third writer. This disassembles both sites and TRACKS what A holds at
    the DSP write, rather than reading the write in isolation.

(B) THE $1A80 ADSR TABLE. Claim: per-program, 2-byte stride, ADSR1 = $FF for all 64 programs.
    A decisive cheap test: is the FIRST byte of every 2-byte entry from $1A80 to $1AFF $FF?

(C) THE HANDLER-TABLE BYTE ORDER. task-6's accessor read `low[$182C+2i] | high[$182B+2i]`
    and got $D2 -> $A206; they say the correct form is `mem[$182C+2i]<<8 | mem[$182B+2i]`.
    I re-derive the pairing from the eight handler addresses task-6 lists as independently
    read out of the code ($E2->$084E, $E3->$0867, $F3->$065A, $F5->$06EA, $F7->$078B,
    $F8->$069F, $EB->$091F, $EF->$0984), trying BOTH pairings and both index bases, and
    report which combination reproduces all eight.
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


def dis(aram: bytes, lo: int, hi: int) -> None:
    pc = lo
    while pc < hi:
        txt, ln, kind = decode_one(aram, 0, pc)
        raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
        mark = ""
        if aram[pc] in (0x8D, 0xCD, 0xE8) and ln >= 2:
            reg = {0x8D: "Y", 0xCD: "X", 0xE8: "A"}[aram[pc]]
            mark = f"   <- {reg} := ${aram[pc + 1]:02X}"
        if aram[pc] == 0x3F:
            mark = f"   <- CALL ${aram[pc+1] | (aram[pc+2] << 8):04X}"
        if aram[pc] in (0xCB, 0xC4) and ln >= 2 and aram[pc + 1] in (0xF2, 0xF3):
            mark = "   <== DSP PORT WRITE"
        print(f"  ${pc:04X}  {raw:10s} {txt:24s}{mark}")
        pc += ln


def main() -> None:
    S = load_all(FIXTURE)
    aram = S[0].aram

    print("=" * 84)
    print("(A1) THE INIT EON WRITER, $0220-$0238, with A and Y tracked")
    print("=" * 84)
    dis(aram, 0x0220, 0x0238)
    print()
    print("  what A holds entering $022F: read the instructions above for the last write to A")
    for pc in range(0x0220, 0x0230):
        op = aram[pc]
        if op in (0xE8, 0xE4, 0xF4, 0x7D, 0xDD, 0xCD, 0x8D):
            txt, ln, _ = decode_one(aram, 0, pc)
            print(f"    ${pc:04X}  {txt}")
    print()

    print("=" * 84)
    print("(A2) THE PER-FRAME WRITER, $0E10-$0E30")
    print("=" * 84)
    dis(aram, 0x0E10, 0x0E32)
    print()

    print("=" * 84)
    print("(A3) dp $C5 - the EON shadow - every site that touches it")
    print("=" * 84)
    refs = []
    pc = 0x0200
    while pc < 0x1A00:
        op = aram[pc]
        txt, ln, kind = decode_one(aram, 0, pc)
        raw = list(aram[pc:pc + ln])
        if kind in ("dp",) and raw[1] == 0xC5:
            refs.append((pc, txt, " ".join(f"{b:02X}" for b in raw)))
        elif kind == "dpdp" and 0xC5 in (raw[1], raw[2]):
            refs.append((pc, txt, " ".join(f"{b:02X}" for b in raw)))
        pc += ln
    for pc, txt, raw in refs:
        print(f"  ${pc:04X}  {raw:12s} {txt}")
    print(f"  total: {len(refs)} site(s) naming dp $C5 in the whole driver region")
    print()

    print("=" * 84)
    print("(B) THE $1A80 ADSR TABLE - is ADSR1 = $FF for every program?")
    print("=" * 84)
    print(f"  {'i':>3} {'addr':>7} {'byte0':>6} {'byte1':>6}")
    b0 = []
    b1 = []
    for i in range(64):
        a = 0x1A80 + 2 * i
        b0.append(aram[a])
        b1.append(aram[a + 1])
        if i < 12:
            print(f"  {i:>3} ${a:04X}  ${aram[a]:02X}    ${aram[a + 1]:02X}")
    print("  ...")
    from collections import Counter
    print(f"  byte0 distinct values over 64 entries: {dict(Counter(b0))}")
    print(f"  byte1 distinct values over 64 entries: {dict(Counter(b1))}")
    print(f"  byte0 == $FF for all 64: {all(x == 0xFF for x in b0)}")
    print()
    # and across all songs
    allff = 0
    for s in S:
        if all(s.aram[0x1A80 + 2 * i] == 0xFF for i in range(64)):
            allff += 1
    print(f"  songs where byte0 == $FF for all 64 entries: {allff}/{len(S)}")
    print()

    print("=" * 84)
    print("(C) THE HANDLER TABLE BYTE ORDER - re-derived from 8 known handlers")
    print("=" * 84)
    known = {0xE2: 0x084E, 0xE3: 0x0867, 0xF3: 0x065A, 0xF5: 0x06EA,
             0xF7: 0x078B, 0xF8: 0x069F, 0xEB: 0x091F, 0xEF: 0x0984}
    print("  ground truth (independently read out of the code by task-6):")
    for k, v in sorted(known.items()):
        print(f"    ${k:02X} -> ${v:04X}")
    print()
    print("  candidate readings of the split table at $182B/$182C, index i = cmd - $D2:")
    best = None
    for base in (0x182B, 0x182C):
        for order in ("lo@base hi@base+1", "hi@base lo@base+1"):
            ok = 0
            for cmd, want in sorted(known.items()):
                i = cmd - 0xD2
                lo_a, hi_a = (base, base + 1) if order.startswith("lo") else (base + 1, base)
                lo = aram[lo_a + 2 * i]
                hi = aram[hi_a + 2 * i]
                got = lo | (hi << 8)
                if got == want:
                    ok += 1
            print(f"    base ${base:04X}, {order}: {ok}/{len(known)} handlers reproduced")
            if best is None or ok > best[0]:
                best = (ok, base, order)
    print()
    print(f"  BEST: {best[0]}/{len(known)} with base ${best[1]:04X}, {best[2]}")
    # show what the best reading gives for $D2
    _, base, order = best
    lo_a, hi_a = (base, base + 1) if order.startswith("lo") else (base + 1, base)
    for cmd in (0xD2, 0xD3, 0xE2, 0xF8):
        i = cmd - 0xD2
        lo = aram[lo_a + 2 * i]
        hi = aram[hi_a + 2 * i]
        print(f"    ${cmd:02X} (i={i}): lo=${lo:02X} hi=${hi:02X} -> ${lo | (hi << 8):04X}")
    print()
    print("  NOTE: if a reading reproduces all eight independently-known handlers, it is")
    print("  settled by construction, not by preference - the eight addresses are ground truth")
    print("  obtained from code read elsewhere, so the table must agree with them.")


if __name__ == "__main__":
    main()
