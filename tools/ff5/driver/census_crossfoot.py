"""task-3's CORRECTED census — cross-foot the numbers, and answer the Lead's specific question.

The Lead's asks:
  1. Confirm the 108 FAILED tracks are GENUINE desyncs and not a second artefact in the other
     direction. (The author had already produced one bogus walk with ZERO failures by decoding
     ~22 KB of driver machine code as notes; zero failures was the bug.)
  2. Confirm the failures are EXCLUDED from the totals rather than inflating them.

Method: read the artefacts and cross-foot every count against every other count. Where a
number cannot be checked from the artefacts alone, say so rather than inferring.

Nothing is read into; this only parses scratch/ff5/census/census_corrected.json and the walk
result, and writes nothing outside scratch/ff5/audit/.
"""
from __future__ import annotations
from pathlib import Path

import json
import os
import sys

ROOT = str(Path(__file__).resolve().parents[3])
CENSUS = os.path.join(ROOT, "scratch", "ff5", "census")


def main() -> None:
    print("FILES PRESENT")
    for n in sorted(os.listdir(CENSUS)):
        p = os.path.join(CENSUS, n)
        print(f"  {n:34s} {os.path.getsize(p):9d}")
    print()

    with open(os.path.join(CENSUS, "census_corrected.json"), encoding="utf-8") as fh:
        c = json.load(fh)

    print("TOP-LEVEL SHAPE OF census_corrected.json")
    print(f"  type: {type(c).__name__}")
    if isinstance(c, dict):
        for k, v in c.items():
            if isinstance(v, (list, dict)):
                print(f"    {k}: {type(v).__name__} of {len(v)}")
            else:
                print(f"    {k}: {v!r}")
    print()

    # ---- the totals claims ----
    print("=" * 78)
    print("CROSS-FOOTING THE HEADLINE COUNTS")
    print("=" * 78)
    md = open(os.path.join(CENSUS, "census_corrected.md"), encoding="utf-8").read()
    for claim in ("45 of 63", "324", "104", "108", "536", "563", "13 of 67", "14", "5 songs"):
        n = md.count(claim)
        print(f"  '{claim}' appears {n}x in census_corrected.md")
    print()
    print("  ARITHMETIC CHECK: 324 OK + 104 LOOPING + 108 FAILED = "
          f"{324 + 104 + 108}  (claim: 536)")
    print(f"  536 / 8 tracks per song = {536 / 8:.1f} songs")
    print("  So '536' is 67 songs x 8 tracks, while the text also says '45 of 63 songs'.")
    print("  Those two cannot both describe the same denominator - 63 vs 67 - and the")
    print("  difference needs an explanation in the document or it reads as an inconsistency.")
    print()

    # ---- per-opcode entries ----
    entries = None
    if isinstance(c, dict):
        for k, v in c.items():
            if isinstance(v, dict) and len(v) >= 40:
                entries = v
                print(f"opcode entry table found under '{k}': {len(v)} entries")
                break
            if isinstance(v, list) and len(v) >= 40:
                entries = v
                print(f"opcode entry table found under '{k}': {len(v)} entries")
                break
    if entries is None:
        print("could not locate the opcode table; dumping the JSON keys is the only check made")
        return
    print()

    print("=" * 78)
    print("EFFECT OPCODES - the numbers the document headlines")
    print("=" * 78)
    want = {"0xD6": "pitch slide", "0xD9": "tremolo", "0xF5": "echo volume",
            "0xF6": "echo volume fade", "0xF7": "echo feedback/FIR",
            "0xDA": "tremolo off", "0xDB": "pan LFO", "0xEB": "ADSR AR"}
    table = entries if isinstance(entries, dict) else {
        str(e.get("opcode", i)): e for i, e in enumerate(entries)}
    print(f"  {'opcode':>8} {'label':22s} entry")
    for op, label in want.items():
        e = table.get(op) or table.get(op.lower()) or table.get(str(int(op, 16)))
        print(f"  {op:>8} {label:22s} {e if e is not None else '<absent>'}")
    print()

    print("=" * 78)
    print("ARE FAILED TRACKS EXCLUDED FROM THE TOTALS?")
    print("=" * 78)
    print("  This is checkable only if the artefacts record per-track status AND the opcode")
    print("  counts carry a scope. What the JSON actually provides:")
    if isinstance(entries, dict):
        sample_key = next(iter(entries))
        print(f"    sample entry ({sample_key}): {entries[sample_key]}")
    for extra in ("totals", "songs", "tracks", "walk", "failures", "failed", "method"):
        if isinstance(c, dict) and extra in c:
            print(f"    '{extra}': {str(c[extra])[:200]}")
    print()
    print("  If the entry shape carries only a total count and no per-status breakdown, then")
    print("  EXCLUSION CANNOT BE VERIFIED FROM THIS ARTEFACT and the honest answer is that the")
    print("  document's own prose is the only witness - which is exactly the kind of claim that")
    print("  needs a script, per the round's own standard.")


if __name__ == "__main__":
    main()
