"""IS THE ZERO-PAGE HEADER AT dp $0C+2t, OR AT dp $5E/$60/$62?

driver-analyst proposes dp $0C + 2t (t = 0..7) as the eight per-track sequence pointers, and
claims the Lead's dp $5E/$60/$62/... cluster is NOT pointers at all but the ODD BYTES of two
interleaved per-track BYTE arrays ($5C+X = loop level, $5D+X = sample number).

THIS MATTERS FOR MY OWN WORK. My "Finding C" (the two-base falsification) and the Lead's
original proof both rest on the $5E cluster being pointers. driver-analyst offers the reason
both could have passed anyway: a byte window taken from ANYWHERE INSIDE a chunk copied from ROM
matches at that chunk's base, so the base test does not test pointer-ness at all. If that is
right, my confirmation inherited the premise it was supposed to check.

THE DISCRIMINATING TESTS, in order of how hard they are to fake:

  T-A  SPACING. Real track pointers to eight separate tracks cannot be 2 bytes apart. The $5E
       cluster has $2207, $2209, $220D - differences of 2 and 4 bytes. That is arithmetically
       incompatible with eight independent streams, and it needs no ROM at all.

  T-B  SAME BASE, ALL EIGHT. For dp $0C+2t, do all eight values imply ONE base? A single stray
       match proves nothing; eight agreeing is the claim.

  T-C  WINDOW UNIQUENESS. A base implied by a window that occurs many times in the ROM is an
       artefact of taking the first match. Reported per pointer.

  T-D  TARGET CONTENT. The first byte at a real track pointer must begin a stream the driver
       can execute. Reported as the raw first bytes, so a reader can judge.

  T-E  THE CONTROL. Run T-B and T-C on the $5E cluster as well. If both clusters give one base,
       the test cannot tell a pointer from an interior address, and the honest conclusion is
       that the base test is not a pointer test.

Read-only outside scratch/ff5/audit/.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
ROM_PATH = os.path.join(FIXTURE, "Final Fantasy V (Japan).sfc")
WIN = 48
LEAD_DP = [0x5E, 0x60, 0x62, 0x64, 0x66, 0x68, 0x6A, 0xDC]


def find_all(hay: bytes, needle: bytes) -> list[int]:
    out, i = [], hay.find(needle)
    while i != -1:
        out.append(i)
        i = hay.find(needle, i + 1)
    return out


def base_of(rom: bytes, aram: bytes, addr: int) -> tuple[int | None, int]:
    pat = bytes(aram[addr:addr + WIN])
    if len(pat) < WIN:
        return (None, 0)
    hits = find_all(rom, pat)
    if not hits:
        return (None, 0)
    return (hits[0] - addr, len(hits))


def main() -> None:
    rom = open(ROM_PATH, "rb").read()
    spcs = load_all(FIXTURE)
    print(f"{len(spcs)} snapshots; ROM {len(rom)} bytes; window = {WIN} bytes")
    print()

    # ---------------- T-A ----------------
    print("=" * 78)
    print("T-A  SPACING of the two candidate clusters (song 218 The Silent Beyond)")
    print("=" * 78)
    s = next(x for x in spcs if "218" in os.path.basename(x.path))
    aram = s.aram
    lead_ptrs = [aram[dp] | (aram[dp + 1] << 8) for dp in LEAD_DP]
    dp0c = [aram[0x0C + 2 * t] | (aram[0x0D + 2 * t] << 8) for t in range(8)]
    print(f"  Lead's cluster  dp $5E,$60,$62,$64,$66,$68,$6A,$DC -> "
          f"{[f'${p:04X}' for p in lead_ptrs]}")
    print(f"  driver-analyst  dp $0C+2t (t=0..7)                -> "
          f"{[f'${p:04X}' for p in dp0c]}")
    for label, ptrs in (("Lead's cluster", lead_ptrs), ("dp $0C+2t", dp0c)):
        st = sorted(ptrs)
        gaps = [st[i + 1] - st[i] for i in range(len(st) - 1)]
        print(f"    {label:26s} sorted gaps between consecutive targets: {gaps}")
    print()
    n_tiny = sum(1 for a, b in zip(sorted(lead_ptrs), sorted(lead_ptrs)[1:]) if b - a < 16)
    print(f"  Lead's cluster has {n_tiny} gap(s) smaller than 16 bytes.")
    print("  Eight independent track streams cannot begin 2 or 4 bytes apart. This test needs")
    print("  no ROM and no base: it is arithmetic on the values themselves.")
    print()

    # ---------------- T-B / T-C / T-E ----------------
    for label, getter in (("dp $0C+2t  (driver-analyst's claim)", 
                           lambda a: [a[0x0C + 2 * t] | (a[0x0D + 2 * t] << 8) for t in range(8)]),
                          ("dp $5E.. cluster (the Lead's claim)",
                           lambda a: [a[dp] | (a[dp + 1] << 8) for dp in LEAD_DP])):
        print("=" * 78)
        print(f"T-B/T-C  {label}")
        print("=" * 78)
        agree8 = 0
        rows = []
        for sp in spcs:
            ptrs = getter(sp.aram)
            bases = []
            uniq = []
            for p in ptrs:
                b, n = base_of(rom, sp.aram, p)
                bases.append(b)
                uniq.append(n)
            nz = [b for b in bases if b is not None]
            same = len(set(nz)) == 1 and len(nz) == 8
            if same:
                agree8 += 1
            rows.append((os.path.basename(sp.path), ptrs, bases, uniq, same))
        print(f"  songs where ALL EIGHT pointers imply the SAME base: {agree8}/{len(spcs)}")
        basecount = Counter(b for _n, _p, bs, _u, _s in rows for b in bs if b is not None)
        print(f"  most common implied bases: "
              f"{[(hex(b), c) for b, c in basecount.most_common(4)]}")
        print()
        print(f"  {'song':36s} {'all 8 same base?':>17}  bases")
        for n, ptrs, bases, uniq, same in rows[:8]:
            bs = " ".join((f"${b:X}" if b is not None else "-") for b in bases)
            print(f"  {n:36s} {'YES' if same else 'no':>17}  {bs}")
        print(f"  ... ({len(rows)} rows total)")
        print()
        # window uniqueness
        alluniq = [u for _n, _p, _b, us, _s in rows for u in us]
        print(f"  window-match counts across all pointers: min={min(alluniq)}, "
              f"max={max(alluniq)}, mean={sum(alluniq) / len(alluniq):.1f}")
        print(f"  pointers whose window is UNIQUE in the ROM: "
              f"{sum(1 for u in alluniq if u == 1)}/{len(alluniq)}")
        print()

    # ---------------- T-D ----------------
    print("=" * 78)
    print("T-D  WHAT IS AT EACH TARGET?  first 16 bytes, and whether the first byte looks")
    print("     like a sequence opcode (V3: $00-$D1 note, $D2-$FF command)")
    print("=" * 78)
    print(f"  song 218: {'source':>14} {'target':>7}  first 16 bytes")
    for t in range(8):
        p = dp0c[t]
        first = aram[p]
        kind = "note" if first <= 0xD1 else "command"
        print(f"    dp ${0x0C + 2 * t:02X} -> ${p:04X}  {aram[p:p+16].hex(' '):48s} "
              f"first=${first:02X} ({kind})")
    print()
    for i, dp in enumerate(LEAD_DP):
        p = lead_ptrs[i]
        first = aram[p]
        kind = "note" if first <= 0xD1 else "command"
        print(f"    Lead dp ${dp:02X} -> ${p:04X}  {aram[p:p+16].hex(' '):48s} "
              f"first=${first:02X} ({kind})")
    print()
    print("  A pointer whose target's first byte is a valid note or command is consistent with")
    print("  being a track start; it is not proof. The SPACING test above is the one that")
    print("  discriminates, because interior addresses satisfy everything else equally well.")


if __name__ == "__main__":
    main()
