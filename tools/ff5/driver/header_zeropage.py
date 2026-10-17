"""RE-DERIVE the FF5 song header from scratch, then try to BREAK it.

The Lead's claim, which everything downstream rests on:
  the per-track sequence pointers are in the SPC700's ZERO PAGE, in two clusters
  (one per voice group), and the pointed-to ARAM data is a copy of ROM data at a single
  implied base of 0x10AC02 for song 218.

I did not read the Lead's or task-1's or task-3's code for this. The method is mine:

  1. For each candidate ARAM address, take a window of bytes and search the ROM for it.
     If ARAM is a copy of ROM, then rom_off = base + aram_addr for a SINGLE base.
  2. Collect (aram_addr, rom_off) pairs and check whether one base explains all of them.
  3. THE ATTACK, and the reason this script exists: a single implied base is only evidence
     if the window is UNIQUE in the ROM. If a 16-byte window occurs 40 times, then "one
     base" is an artefact of taking the first match, and the claim collapses. So every
     match count is reported and the test is repeated with much longer windows.
  4. Test pointers that are FAR APART, and a song whose data spans a large ROM range, per
     the Lead's own challenge to me.

Read-only. Writes nothing outside scratch/ff5/audit/.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
ROM_PATH = os.path.join(FIXTURE, "Final Fantasy V (Japan).sfc")
COPIER = 512                      # stated by task-1; verified below rather than assumed


def load_rom() -> bytes:
    raw = open(ROM_PATH, "rb").read()
    print(f"ROM file: {os.path.basename(ROM_PATH)}  {len(raw)} bytes")
    body = raw[COPIER:]
    print(f"  after a {COPIER}-byte copier header: {len(body)} bytes "
          f"(0x{len(body):X}); a 2 Mbit-masked size is {len(body) & 0x1FFFFF}")
    return body


def find_all(hay: bytes, needle: bytes, cap: int = 100000) -> list[int]:
    out = []
    i = hay.find(needle)
    while i != -1 and len(out) < cap:
        out.append(i)
        i = hay.find(needle, i + 1)
    return out


def implied_base(aram: bytes, rom: bytes, aram_addr: int, win: int) -> tuple[int | None, int, int]:
    """Return (base, n_matches, first_off). base = rom_off - aram_addr."""
    pat = bytes(aram[aram_addr:aram_addr + win])
    if len(pat) < win:
        return (None, 0, -1)
    hits = find_all(rom, pat)
    if not hits:
        return (None, 0, -1)
    return (hits[0] - aram_addr, len(hits), hits[0])


def scan_zero_page(aram: bytes, rom: bytes, win: int, limit: int = 0x100) -> dict[int, list[tuple[int, int, int]]]:
    """For every dp address that holds a plausible 16-bit pointer, return its matches."""
    out: dict[int, list[tuple[int, int, int]]] = {}
    for dp in range(0, limit - 1, 2):
        ptr = aram[dp] | (aram[dp + 1] << 8)
        if not (0x2000 <= ptr < 0x10000):
            continue
        base, n, off = implied_base(aram, rom, ptr, win)
        if base is not None:
            out[dp] = [(ptr, base, n)]
    return out


def main() -> None:
    rom = load_rom()
    spcs = load_all(FIXTURE)
    print()

    # ---- step 1: does a single base explain the zero page of ONE song? ----
    target = "218 The Silent Beyond.spc"
    s = next(x for x in spcs if os.path.basename(x.path) == target)
    print(f"song under test: {target}   pc=${s.pc:04X} a=${s.a:02X}")

    for win in (16, 32, 64, 128):
        print()
        print(f"--- window = {win} bytes: every dp pointer whose window is found in the ROM ---")
        hits = scan_zero_page(s.aram, rom, win)
        bases = defaultdict(list)
        for dp, lst in sorted(hits.items()):
            ptr, base, n = lst[0]
            bases[base].append((dp, ptr, n))
        print(f"  {len(hits)} dp pointers matched; {len(bases)} distinct implied bases")
        top = sorted(bases.items(), key=lambda kv: -len(kv[1]))[:6]
        for base, entries in top:
            nm = [e[2] for e in entries]
            print(f"    base 0x{base:X}  explains {len(entries):3d} pointers  "
                  f"(match counts {min(nm)}..{max(nm)})")
        if bases:
            best = max(bases.items(), key=lambda kv: len(kv[1]))
            base, entries = best
            print(f"  BEST base = 0x{base:X}, explaining {len(entries)} dp pointers:")
            for dp, ptr, n in entries[:14]:
                print(f"    dp ${dp:02X} -> ARAM ${ptr:04X}   window occurs {n}x in the ROM")
            # THE ATTACK: how many of these windows are unique?
            uniq = sum(1 for _dp, _p, n in entries if n == 1)
            print(f"  windows unique in the ROM: {uniq}/{len(entries)}")
            if uniq < len(entries):
                print("  *** NOT ALL UNIQUE: a single implied base can be an artefact of taking")
                print("      the first match. The stronger form of the test is below. ***")

    # ---- step 2: the strong form - far-apart pointers, long windows ----
    print()
    print("=" * 78)
    print("THE STRONG TEST: long windows + far-apart pointers, one song")
    print("=" * 78)
    best_base = None
    for win in (256, 512):
        print()
        print(f"--- window = {win} bytes ---")
        hits = scan_zero_page(s.aram, rom, win)
        bases = defaultdict(list)
        for dp, lst in sorted(hits.items()):
            ptr, base, n = lst[0]
            bases[base].append((dp, ptr, n))
        for base, entries in sorted(bases.items(), key=lambda kv: -len(kv[1]))[:4]:
            span = max(p for _d, p, _n in entries) - min(p for _d, p, _n in entries)
            print(f"  base 0x{base:X}: {len(entries)} pointers, aram span {span} bytes, "
                  f"match counts {[n for _d, _p, n in entries]}")
        if bases:
            best_base = max(bases.items(), key=lambda kv: len(kv[1]))[0]
            print(f"  => base 0x{best_base:X}")

    if best_base is None:
        print("no base found; cannot continue")
        return

    # ---- step 3: does the SAME base hold across ALL songs? ----
    print()
    print("=" * 78)
    print("DOES ONE BASE HOLD ACROSS ALL 68 SONGS?  (window 256)")
    print("=" * 78)
    WIN = 256
    rows = []
    for sp in spcs:
        hits = scan_zero_page(sp.aram, rom, WIN)
        bases = defaultdict(list)
        for dp, lst in sorted(hits.items()):
            ptr, base, n = lst[0]
            bases[base].append((dp, ptr, n))
        if not bases:
            rows.append((os.path.basename(sp.path), None, 0, 0, 0))
            continue
        base, entries = max(bases.items(), key=lambda kv: len(kv[1]))
        uniq = sum(1 for _d, _p, n in entries if n == 1)
        span = max(p for _d, p, _n in entries) - min(p for _d, p, _n in entries)
        rows.append((os.path.basename(sp.path), base, len(entries), uniq, span))
    bases_seen = defaultdict(int)
    for _n, b, _c, _u, _s in rows:
        bases_seen[b] += 1
    print(f"  distinct best-bases over 68 songs: {len(bases_seen)}")
    for b, c in sorted(bases_seen.items(), key=lambda kv: -kv[1])[:10]:
        lbl = f"0x{b:X}" if b is not None else "NONE"
        print(f"    base {lbl}: {c} songs")
    print()
    print(f"  {'song':38s} {'best base':>10} {'ptrs':>5} {'unique':>7} {'aram span':>10}")
    for n, b, c, u, s_ in rows:
        lbl = f"0x{b:X}" if b is not None else "-"
        print(f"  {n:38s} {lbl:>10} {c:5d} {u:7d} {s_:10d}")


if __name__ == "__main__":
    main()
