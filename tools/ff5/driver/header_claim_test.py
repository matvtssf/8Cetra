"""Test the Lead's zero-page claim at his own numbers, then try to break it.

THE CLAIM (the Lead's, load-bearing for task-1, task-3 and task-5):
  The per-track sequence pointers live in the SPC700 zero page. For song 218:
    dp $5E=$2207 $60=$2209 $62=$220D $64=$2411 $66=$2415 $68=$2419 $6A=$241D $DC=$220A
    second cluster: dp $14=$2173 $16=$221F $18=$22E3 $1A=$235A
  and "the bytes at three different pointed-to addresses all imply ONE ROM base, 0x10AC02".

WHY THE BASE NEEDS CARE. My own runs produced THREE different numbers depending on two
choices that are easy to make silently:
  * the copier-header slice (0 vs 512) shifts the base by exactly 0x200, and the consistency
    test cannot tell them apart because it is a constant shift;
  * the search-window length changes HOW MANY pointers match at all, and therefore which base
    looks best - at 16 bytes I get base 0x10AA02 from 10 pointers; at 256 bytes I get
    0x41AD8 from 4. A claim of the form "one base" is only meaningful alongside the window
    and the slicing offset that produced it.
rom_header.py settles the slice from the ROM's own internals: the file is exactly 2^21 bytes
and a HiROM header reading 'FINAL FANTASY 5' sits at 0xFFC0, so there is NO copier header and
the slice is 0.

METHOD HERE. Rather than search the whole zero page and take the mode - which is how a mode
can be an artefact - this tests the Lead's specific claim directly and per pointer:
  for each named dp pointer, locate the pointed-to ARAM bytes in the ROM at every window
  length, and report the implied base for EVERY match, not just the first. Then ask whether
  one base explains all of them at a window long enough that accidental matches are unlikely.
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
SLICE = 0                      # settled by rom_header.py: NO copier header

LEAD_DP = {0x5E: 0x2207, 0x60: 0x2209, 0x62: 0x220D, 0x64: 0x2411,
           0x66: 0x2415, 0x68: 0x2419, 0x6A: 0x241D, 0xDC: 0x220A,
           0x14: 0x2173, 0x16: 0x221F, 0x18: 0x22E3, 0x1A: 0x235A}
LEAD_BASE = 0x10AC02


def find_all(hay: bytes, needle: bytes) -> list[int]:
    out, i = [], hay.find(needle)
    while i != -1:
        out.append(i)
        i = hay.find(needle, i + 1)
    return out


def main() -> None:
    rom = open(ROM_PATH, "rb").read()
    assert SLICE == 0
    spcs = load_all(FIXTURE)
    name = "218 The Silent Beyond.spc"
    s = next(x for x in spcs if os.path.basename(x.path) == name)
    aram = s.aram

    print(f"song: {name}   slicing offset: {SLICE} (no copier header)")
    print()
    print("STEP A - are the Lead's dp values actually there in this file?")
    print(f"  {'dp':>4} {'ARAM':>6} {'bytes at that ARAM address':32s} 'the dp really holds it?'")
    for dp, ptr in sorted(LEAD_DP.items()):
        held = aram[dp] | (aram[dp + 1] << 8)
        ok = (held == ptr)
        print(f"  ${dp:02X}  ${ptr:04X} {aram[ptr:ptr + 12].hex(' '):32s} "
              f"dp holds ${held:04X}  {'OK' if ok else '*** MISMATCH ***'}")
    print()

    print("STEP B - per pointer, EVERY ROM match and its implied base (base = rom_off - aram)")
    for win in (16, 48, 128, 256):
        print(f"  --- window {win} bytes ---")
        per_base: dict[int, list[str]] = defaultdict(list)
        unmatched = []
        for dp, ptr in sorted(LEAD_DP.items()):
            pat = bytes(aram[ptr:ptr + win])
            if len(pat) < win:
                unmatched.append((dp, ptr, "runs past end of ARAM"))
                continue
            hits = find_all(rom, pat)
            if not hits:
                unmatched.append((dp, ptr, "not found in ROM"))
                continue
            bases = sorted({h - ptr for h in hits})
            for b in bases:
                per_base[b].append(f"dp${dp:02X}")
            tag = "unique" if len(hits) == 1 else f"{len(hits)} matches"
            print(f"    dp ${dp:02X} -> ${ptr:04X}: {len(hits):3d} match(es) [{tag}], "
                  f"implied base(s) {[hex(b) for b in bases[:5]]}")
        for dp, ptr, why in unmatched:
            print(f"    dp ${dp:02X} -> ${ptr:04X}: {why}")
        if per_base:
            ranked = sorted(per_base.items(), key=lambda kv: -len(kv[1]))
            print(f"    => best base 0x{ranked[0][0]:X} explains "
                  f"{len(ranked[0][1])}/{len(LEAD_DP)} pointers: {ranked[0][1]}")
        print()

    print("STEP C - the Lead's own number, tested head-on")
    print(f"  claim: base 0x{LEAD_BASE:X}")
    agree, disagree = [], []
    for dp, ptr in sorted(LEAD_DP.items()):
        off = LEAD_BASE + ptr
        if off + 16 > len(rom):
            disagree.append((dp, ptr, "past end of ROM"))
            continue
        same = (rom[off:off + 16] == bytes(aram[ptr:ptr + 16]))
        (agree if same else disagree).append((dp, ptr, "matches" if same else "DIFFERS"))
    print(f"  at base 0x{LEAD_BASE:X}, ARAM $ptr must equal ROM $ptr+base for each pointer:")
    for dp, ptr, v in agree:
        print(f"    dp ${dp:02X} -> ${ptr:04X} -> ROM 0x{LEAD_BASE + ptr:X}: {v}")
    for dp, ptr, v in disagree:
        off = LEAD_BASE + ptr
        got = rom[off:off + 16].hex(" ") if off + 16 <= len(rom) else "-"
        print(f"    dp ${dp:02X} -> ${ptr:04X} -> ROM 0x{off:X}: {v}")
        print(f"        ARAM: {bytes(aram[ptr:ptr + 16]).hex(' ')}")
        print(f"        ROM : {got}")
    print(f"  => {len(agree)}/{len(LEAD_DP)} pointers agree with base 0x{LEAD_BASE:X}")
    print()

    print("STEP D - ATTACK: is a single base an artefact of clustered pointers?")
    print("  The strongest form of the test: find the largest window for which the SAME base")
    print("  explains pointers whose ARAM targets are FAR APART.")
    best = None
    for win in range(8, 513, 8):
        per_base: dict[int, list[int]] = defaultdict(list)
        for dp, ptr in LEAD_DP.items():
            pat = bytes(aram[ptr:ptr + win])
            if len(pat) < win:
                continue
            hits = find_all(rom, pat)
            for h in hits:
                per_base[h - ptr].append(ptr)
        if not per_base:
            continue
        b, ptrs = max(per_base.items(), key=lambda kv: len(kv[1]))
        span = max(ptrs) - min(ptrs)
        if best is None or (len(ptrs), win) > (len(best[1]), best[0]):
            best = (win, ptrs, b, span)
    if best:
        win, ptrs, b, span = best
        print(f"  widest-window single base: 0x{b:X}")
        print(f"    window {win} bytes, explains {len(ptrs)} of {len(LEAD_DP)} pointers, "
              f"ARAM target span {span} bytes (${min(ptrs):04X}..${max(ptrs):04X})")
    print()
    print("  Sweep of window vs how many pointers a single base explains:")
    for win in (8, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512):
        per_base: dict[int, list[int]] = defaultdict(list)
        for dp, ptr in LEAD_DP.items():
            pat = bytes(aram[ptr:ptr + win])
            if len(pat) < win:
                continue
            for h in find_all(rom, pat):
                per_base[h - ptr].append(ptr)
        if not per_base:
            print(f"    window {win:4d}: no base explains any pointer")
            continue
        b, ptrs = max(per_base.items(), key=lambda kv: len(kv[1]))
        print(f"    window {win:4d}: best base 0x{b:X} explains {len(ptrs)}/{len(LEAD_DP)} "
              f"targets, span {max(ptrs) - min(ptrs)} bytes")


if __name__ == "__main__":
    main()
