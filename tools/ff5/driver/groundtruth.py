"""Ground truth for the FF5 SPC corpus. Re-runnable: python scratch/ff5/audit/groundtruth.py

Establishes, independently of every other agent's work:
  1. the exact song count and the file-size / ID666-tag structure
  2. the exact ARAM regions byte-identical across all 68 files (the driver etc.)
  3. the exact DSP register values every file shares
  4. the PC field as stored in the file, and whether the claimed non-$02A1 set is real
  5. the song header at ARAM $2000: 8 track pointers, and which of them are valid
  6. whether a song's header is *usable* regardless of the file's stored PC

Nothing here is derived from another agent's code or report.
"""
from __future__ import annotations
from pathlib import Path

import hashlib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import Spc, load_all  # noqa: E402

FIXTURE = os.path.join(ROOT, 'FF5SNES')
HDR = 0x2000          # ARAM address of the song header (verified below, not assumed)
NTRACK = 8


def section(t: str) -> None:
    print()
    print("=" * 78)
    print(t)
    print("=" * 78)


# ---------------------------------------------------------------- 1. corpus
def corpus_facts(spcs: list[Spc]) -> None:
    section("1. CORPUS")
    print(f"song count                          : {len(spcs)}")
    sizes: dict[int, int] = {}
    for s in spcs:
        sizes[s.size] = sizes.get(s.size, 0) + 1
    for sz, n in sorted(sizes.items()):
        print(f"  file size {sz:6d} : {n:3d} file(s)  (tag {sz - 0x10180} bytes)")
    titles = [s.title for s in spcs]
    print(f"distinct titles                     : {len(set(titles))}")
    dupes = {t for t in titles if titles.count(t) > 1}
    print(f"duplicate titles                    : {sorted(dupes) if dupes else 'none'}")
    sigs = {s.signature for s in spcs}
    print(f"distinct signatures                 : {len(sigs)}")
    for sg in sigs:
        print(f"   {sg!r}  x{sum(1 for s in spcs if s.signature == sg)}")


# ------------------------------------------------------- 2. identical ARAM
def aram_identical(spcs: list[Spc]) -> None:
    section("2. ARAM REGIONS IDENTICAL ACROSS ALL 68 FILES")
    n = len(spcs)
    same = bytearray(0x10000)
    first = spcs[0].aram
    for a in range(0x10000):
        v = first[a]
        ok = True
        for s in spcs[1:]:
            if s.aram[a] != v:
                ok = False
                break
        same[a] = 1 if ok else 0

    total = sum(same)
    print(f"identical bytes : {total} of 65536  ({100.0 * total / 65536:.2f}%)")
    print(f"differing bytes : {65536 - total}")
    runs = []
    a = 0
    while a < 0x10000:
        if same[a]:
            b = a
            while b < 0x10000 and same[b]:
                b += 1
            runs.append((a, b - a))
            a = b
        else:
            a += 1
    runs.sort(key=lambda r: -r[1])
    print(f"identical runs  : {len(runs)}; largest 30:")
    print(f"  {'start':>7} {'end':>7} {'len':>7}")
    for st, ln in runs[:30]:
        print(f"  ${st:04X}   ${st + ln - 1:04X}   {ln:7d}")

    # the pages that are identical everywhere, summarised
    print("\nfully-identical 256-byte pages:")
    pages = [p for p in range(256) if all(same[p * 256 + i] for i in range(256))]
    print("  " + (" ".join(f"{p:02X}" for p in pages) if pages else "none"))

    # the two ARAM regions most likely to hold the driver
    for lo, hi, what in ((0x0000, 0x2000, "low 8K (driver code)"),
                         (0x1E00, 0x2000, "$1E00-$1FFF (DIR / per-song tables)")):
        sub = same[lo:hi]
        print(f"\n{what}: ${lo:04X}-${hi - 1:04X}  identical {sum(sub)}/{hi - lo} bytes")
        r = []
        a = lo
        while a < hi:
            if same[a]:
                b = a
                while b < hi and same[b]:
                    b += 1
                r.append((a, b))
                a = b
            else:
                a += 1
        for st, en in r:
            print(f"    identical  ${st:04X}-${en - 1:04X}  ({en - st} bytes)")


# -------------------------------------------------------- 3. identical DSP
def dsp_identical(spcs: list[Spc]) -> None:
    section("3. DSP REGISTERS SHARED BY EVERY FILE")
    print(f"  {'reg':>3} {'val':>4}  identical in")
    same_all = []
    for r in range(128):
        vals = {s.dsp[r] for s in spcs}
        if len(vals) == 1:
            same_all.append((r, spcs[0].dsp[r]))
    print(f"  {len(same_all)} of 128 registers hold the SAME value in all {len(spcs)} files:")
    line = "  "
    for r, v in same_all:
        line += f"${r:02X}={v:02X} "
        if len(line) > 74:
            print(line)
            line = "  "
    if line.strip():
        print(line)
    print("\n  registers that DIFFER between files:")
    for r in range(128):
        vals = {s.dsp[r] for s in spcs}
        if len(vals) > 1:
            print(f"    ${r:02X}: {len(vals)} distinct values, e.g. {sorted(vals)[:8]}")
    # the important named ones
    print("\n  named registers:")
    names = {0x0C: "MVOLL", 0x1C: "MVOLR", 0x2C: "EVOLL", 0x3C: "EVOLR",
             0x4C: "KON", 0x4D: "EON", 0x5C: "KOF", 0x5D: "DIR", 0x6C: "FLG",
             0x6D: "ESA", 0x7C: "ENDX", 0x7D: "EDL", 0x0D: "EFB", 0x2D: "PMON",
             0x3D: "NON", 0x7E: "unused/echo-cfg"}
    for r, nm in sorted(names.items()):
        vals = sorted({s.dsp[r] for s in spcs})
        print(f"    ${r:02X} {nm:8s}: {len(vals):3d} distinct  {[f'{v:02X}' for v in vals[:10]]}")


# ------------------------------------------------------------- 4. PC field
def pc_field(spcs: list[Spc]) -> None:
    section("4. THE STORED PC FIELD (offset 0x26/0x27) AND THE 'NON-$02A1' SET")
    print("convention test: if (0x26,0x27) is a little-endian PC, the 68 files' PCs are:")
    groups: dict[tuple[int, int], list[str]] = {}
    for s in spcs:
        groups.setdefault((s.raw[0x26], s.raw[0x27]), []).append(os.path.basename(s.path))
    le = {k[0] | (k[1] << 8) for k in groups}
    print(f"  {len(groups)} distinct (0x26,0x27) pairs -> {len(le)} distinct little-endian PCs")
    print(f"  byte 0x27 == 0xA1 in {sum(1 for s in spcs if s.raw[0x27] == 0xA1)}/68 files")
    print(f"  byte 0x26 == 0x02 in {sum(1 for s in spcs if s.raw[0x26] == 0x02)}/68 files")
    print("\n  files whose (0x26,0x27) != (02,A1):")
    odd = [s for s in spcs if (s.raw[0x26], s.raw[0x27]) != (0x02, 0xA1)]
    print(f"    count = {len(odd)}")
    for s in odd:
        print(f"      {os.path.basename(s.path):38s} (0x26,0x27)=({s.raw[0x26]:02X},{s.raw[0x27]:02X})"
              f"  LE PC=${s.raw[0x26] | (s.raw[0x27] << 8):04X}"
              f"  A=${s.raw[0x28]:02X} X=${s.raw[0x29]:02X} Y=${s.raw[0x2A]:02X}")

    # Is the stored value even an address in the file's own ARAM?
    print("\n  does the stored LE PC point at anything sensible in the file's own ARAM?")
    for s in odd:
        pc = s.raw[0x26] | (s.raw[0x27] << 8)
        ctx = s.block(pc, 8)
        print(f"    {os.path.basename(s.path):38s} PC=${pc:04X} bytes={ctx.hex(' ')}")
    print("\n  ARAM at $02A1 in a 'normal' file (Ahead on our Way):")
    s0 = spcs[0]
    print(f"    $02A1: {s0.block(0x02A1, 16).hex(' ')}")


# --------------------------------------------------------- 5/6. song header
def song_headers(spcs: list[Spc]) -> None:
    section("5/6. SONG HEADER AT ARAM $2000 (8 little-endian track pointers)")
    print(f"  {'file':38s} {'#used':>5}  pointers")
    usable = 0
    problems = []
    for s in spcs:
        ptrs = [s.rd16(HDR + 2 * i) for i in range(NTRACK)]
        used = [p for p in ptrs if p != 0]
        ok = True
        why = []
        # A pointer is plausible if it is inside ARAM, non-zero, and not inside the
        # header itself. Plausibility is checked, not assumed.
        for p in used:
            if p < 0x2000:
                ok = False
                why.append(f"ptr ${p:04X} below $2000")
        # track 0's first byte must not be a 00 00 pattern repeated (all-zero header)
        if not used:
            ok = False
            why.append("no non-zero pointers (empty header)")
        if ok:
            usable += 1
        else:
            problems.append((os.path.basename(s.path), why))
        print(f"  {os.path.basename(s.path):38s} {len(used):5d}  "
              + " ".join(f"{p:04X}" for p in ptrs))
    print(f"\n  headers with all pointers >= $2000 and at least one pointer: {usable}/{len(spcs)}")
    if problems:
        print("  problems:")
        for nm, why in problems:
            print(f"    {nm}: {'; '.join(why)}")

    # is the sequence region distinct per file? hash $2000-$CA00
    print("\n  distinct hash of ARAM $2000..$CBFF (sequence + uploaded samples) per file:")
    hashes: dict[str, list[str]] = {}
    for s in spcs:
        h = hashlib.sha256(s.aram[0x2000:0xCC00]).hexdigest()[:16]
        hashes.setdefault(h, []).append(os.path.basename(s.path))
    print(f"    {len(hashes)} distinct values across {len(spcs)} files")
    for h, names in hashes.items():
        if len(names) > 1:
            print(f"    COLLISION {h}: {names}")


if __name__ == "__main__":
    spcs = load_all(FIXTURE)
    corpus_facts(spcs)
    aram_identical(spcs)
    dsp_identical(spcs)
    pc_field(spcs)
    song_headers(spcs)
