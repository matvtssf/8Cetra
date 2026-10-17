"""THE TRAPS LIST: a per-file sanity report for all 68 FF5 snapshots.

Purpose: a claim that holds for 61 songs and fails for 7 is a claim the audit must know
about. This enumerates every way a file in this corpus is unusual, so that any claim under
audit can be re-checked against the unusual files rather than only the common case.

Traps enumerated, each measured:
  T1  size classes            - the ID666 tag length differs; the task text said "three
                                files that are 8 bytes shorter" and that is wrong
  T2  PC classes              - the 7 files whose stored PC is not $02A1
  T3  A-register classes      - files sharing an A value with another file (a claim keyed on
                                registers rather than on the file will collide here)
  T4  the ff6 outlier         - no ID666 at all, foreign song title, different driver age
  T5  duplicate titles        - two files carry the same title
  T6  sequence-region hashes  - files whose per-song data is byte-identical to another's
  T7  DSP register spread     - which DSP registers differ across the corpus at all
  T8  non-standard X/Y/PSW/SP - files whose snapshot registers are not the common value
"""
from __future__ import annotations
from pathlib import Path

import hashlib
import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

FIXTURE = os.path.join(ROOT, 'FF5SNES')
OUTLIER = "ff6FierceBattle_ff5.spc"


def group(items, key):
    g = defaultdict(list)
    for it in items:
        g[key(it)].append(os.path.basename(it.path))
    return g


def main() -> None:
    spcs = load_all(FIXTURE)
    names = [os.path.basename(s.path) for s in spcs]
    print(f"corpus: {len(spcs)} snapshots in {FIXTURE}")
    print()

    print("T1  SIZE CLASSES")
    for k, v in sorted(group(spcs, lambda s: s.size).items()):
        tag = k - 0x10180
        print(f"    {k} bytes (ID666 tag {tag:4d}) : {len(v):3d} files")
        if len(v) <= 20:
            print(f"        {v}")
    print("    NOTE: the ID666 tag is APPENDED after the 65920-byte header+ARAM+DSP; the")
    print("    8-byte difference is inside the tag and does NOT touch ARAM or the DSP block.")
    print()

    print("T2  PC CLASSES  (pc = raw[0x25] | raw[0x26]<<8)")
    for k, v in sorted(group(spcs, lambda s: s.pc).items()):
        print(f"    ${k:04X} : {len(v):3d} files" + (f"   {v}" if k != 0x02A1 else ""))
    print()

    print("T3  A-REGISTER CLASSES  (raw[0x27])  - collisions are a trap for register-keyed claims")
    g = group(spcs, lambda s: s.a)
    for k, v in sorted(g.items()):
        mark = "   <== SHARED BY MORE THAN ONE FILE" if len(v) > 1 else ""
        print(f"    A=${k:02X} : {len(v):3d}{mark}")
        if len(v) > 1:
            for n in v:
                print(f"          {n}")
    print()

    print("T4  THE FOREIGN OUTLIER")
    for s in spcs:
        n = os.path.basename(s.path)
        if n == OUTLIER:
            print(f"    {n}")
            print(f"      size      {s.size} (no ID666 tag at all)")
            print(f"      title     {s.title!r}  <- shares its title with an FF5 file")
            print(f"      pc        ${s.pc:04X}")
            print(f"      A/X/Y     ${s.a:02X}/${s.x:02X}/${s.y:02X}  (A=X=Y=0, unlike every FF5 file)")
            same_title = [os.path.basename(t.path) for t in spcs if t.title == s.title and t is not s]
            print(f"      same-title files: {same_title}")
            print("      ACTION: exclude from every FF5-wide claim, or report both.")
    print()

    print("T5  DUPLICATE TITLES")
    tg = group(spcs, lambda s: s.title)
    for k, v in sorted(tg.items()):
        if len(v) > 1:
            print(f"    {k!r}: {v}")
    print()

    print("T6  SEQUENCE-REGION HASHES  (sha256 of ARAM $2000..$CBFF)")
    hg = defaultdict(list)
    for s in spcs:
        h = hashlib.sha256(s.aram[0x2000:0xCC00]).hexdigest()[:12]
        hg[h].append(os.path.basename(s.path))
    dupes = {h: v for h, v in hg.items() if len(v) > 1}
    print(f"    {len(hg)} distinct hashes over {len(spcs)} files; {len(dupes)} shared:")
    for h, v in sorted(dupes.items()):
        print(f"      {h}: {len(v)} files  {v}")
    print()

    print("T7  DSP REGISTERS THAT VARY AT ALL (a claim about 'the' DSP state must name which)")
    varying = [r for r in range(128) if len({s.dsp[r] for s in spcs}) > 1]
    print(f"    varying: {len(varying)} of 128")
    print(f"    {varying}")
    print()

    print("T8  SNAPSHOT REGISTERS THAT ARE NOT THE COMMON VALUE")
    for attr, addr in (("a", 0x27), ("x", 0x28), ("y", 0x29), ("psw", 0x2A), ("sp", 0x2B)):
        vals = {getattr(s, attr) for s in spcs}
        common = max(vals, key=lambda v: sum(1 for s in spcs if getattr(s, attr) == v))
        odd = [os.path.basename(s.path) for s in spcs if getattr(s, attr) != common]
        print(f"    {attr.upper()} (raw[0x{addr:02X}]): common ${common:02X} in "
              f"{len(spcs) - len(odd)}/{len(spcs)}; differs in {len(odd)}:")
        for n in odd:
            s = next(t for t in spcs if os.path.basename(t.path) == n)
            print(f"        {n:38s} {attr}=${getattr(s, attr):02X}")
    print()

    # ------- the combined per-file sanity line, for re-use by later audit checks -------
    print("=" * 100)
    print("PER-FILE SANITY REPORT  (one line per file; re-run to re-derive)")
    print("=" * 100)
    hdr = (f"{'file':38s} {'size':>6} {'tag':>4} {'pc':>6} {'A':>3} {'X':>3} {'Y':>3} "
           f"{'psw':>4} {'seqhash':>13}")
    print(hdr)
    for s in spcs:
        h = hashlib.sha256(s.aram[0x2000:0xCC00]).hexdigest()[:12]
        print(f"{os.path.basename(s.path):38s} {s.size:6d} {len(s.tag):4d} ${s.pc:04X} "
              f"{s.a:02X}  {s.x:02X}  {s.y:02X}  {s.psw:02X}   {h}")


if __name__ == "__main__":
    main()
