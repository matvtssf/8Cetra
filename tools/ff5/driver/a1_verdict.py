"""A1 verdict: is the DIR's second field a LOOP address or a BYTE END?

task-8's claim (bank.md section 1.4, verbatim headline):
    "The DIR's `loop` field is the sample's BYTE END, not a loop point"
    Proof: resident slot 7's loop is $48FC (= its start, so "no loop"), yet the block data
    continues to $490E.
and its own second bullet:
    "if `loop == start` and the block flags carry the loop instead, the sample is a pure loop"

THOSE TWO CANNOT BOTH HOLD. If `loop == start` means a pure loop whose loop is carried by the
block flags, then the field is not an end address. And bank.md section 3.2 reports 429 of the
samples have NO END flag at all - for those there is no byte end for the field to be.

The classical S-DSP reading is that the DIR's second word is the LOOP ADDRESS: the address
playback jumps to when a block with the LOOP flag (bit 1 of byte 0) is played. Under that
reading:
    loop == start        -> the whole sample loops (common for sustained instruments)
    start < loop < end   -> the tail loops (attack one-shot, body looped)
    loop == end          -> it does not loop at all; the field is unused and often parked at
                            the end
All three occur in FF5, which is why one reading cannot describe them all.

This script classifies EVERY DIR entry of EVERY song into those cases and cross-tabulates
against the BRR flags, so the answer is a table rather than an argument. It also tests the
one prediction that separates the readings:

  * END reading predicts  loop == data_end for every sample.
  * LOOP reading predicts loop <= data_end for every sample, with a strictly-inside value
    exactly when a LOOP flag exists.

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
BLOCK = 9


def walk(aram: bytes, start: int, budget: int = 0x4000) -> dict:
    a = start
    n = 0
    last_loop_block = None
    any_loop = False
    while a + BLOCK <= 0x10000 and n < budget:
        b0 = aram[a]
        if (b0 >> 4) > 12:
            return {"ok": False, "blocks": n, "data_end": None,
                    "loop_block": last_loop_block, "any_loop": any_loop,
                    "why": f"bad range nibble at ${a:04X}"}
        n += 1
        if (b0 >> 1) & 1:
            any_loop = True
            last_loop_block = a
        if b0 & 1:
            return {"ok": True, "blocks": n, "data_end": a + BLOCK,
                    "loop_block": last_loop_block, "any_loop": any_loop, "why": ""}
        a += BLOCK
    return {"ok": False, "blocks": n, "data_end": None,
            "loop_block": last_loop_block, "any_loop": any_loop,
            "why": "no END flag in budget"}


def entries(aram: bytes, page: int, n: int = 42) -> list[tuple[int, int]]:
    b = page << 8
    return [(aram[b + 4 * i] | (aram[b + 4 * i + 1] << 8),
             aram[b + 4 * i + 2] | (aram[b + 4 * i + 3] << 8)) for i in range(n)]


def main() -> None:
    spcs = load_all(FIXTURE)
    cls = Counter()
    cls_by_slot: dict[int, Counter] = defaultdict(Counter)
    ordering = Counter()
    loopflag_vs_mid = Counter()
    bad_examples = []
    total = 0

    for sp in spcs:
        page = sp.dsp[0x5D]
        ents = entries(sp.aram, page)
        for slot, (start, second) in enumerate(ents):
            if start in (0, 0xFFFF) or start >= 0x10000:
                continue
            total += 1
            w = walk(sp.aram, start)
            if not w["ok"]:
                cls["unwalkable (no END / bad range)"] += 1
                continue
            de = w["data_end"]
            if second < start or second > de:
                k = "second OUTSIDE [start, data_end]"
            elif second == de:
                k = "second == data_end"
            elif second == start:
                k = "second == start"
            else:
                k = "second strictly inside (start < second < data_end)"
            cls[k] += 1
            cls_by_slot[slot][k] += 1
            if de >= start:
                ordering["data_end >= start"] += 1
            # the discriminating prediction
            if w["any_loop"]:
                if second < de:
                    loopflag_vs_mid["LOOP flag set AND second < data_end"] += 1
                else:
                    loopflag_vs_mid["LOOP flag set AND second == data_end"] += 1
            else:
                if second == de:
                    loopflag_vs_mid["NO loop flag AND second == data_end"] += 1
                elif second == start:
                    loopflag_vs_mid["NO loop flag AND second == start"] += 1
                else:
                    loopflag_vs_mid["NO loop flag AND second elsewhere"] += 1
                if second != de and len(bad_examples) < 12:
                    bad_examples.append((os.path.basename(sp.path), slot, start, second, de))

    print(f"DIR entries examined: {total} (all 68 files x 42 slots, non-empty)")
    print()
    print("CLASSIFICATION of the second field against the BRR block walk:")
    for k, v in cls.most_common():
        print(f"  {v:6d}  {k}")
    print()
    print("THE DISCRIMINATING TABLE - END reading vs LOOP reading")
    for k, v in loopflag_vs_mid.most_common():
        print(f"  {v:6d}  {k}")
    print()
    print("  END  reading predicts: second == data_end in EVERY case.")
    print("  LOOP reading predicts: second <= data_end always, and second < data_end whenever")
    print("                         a LOOP flag exists (so there is somewhere to jump back to).")
    print()
    print("  Counterexamples to the END reading (NO loop flag, and second != data_end):")
    for n, slot, start, second, de in bad_examples:
        print(f"    {n:36s} slot {slot:2d}  start ${start:04X}  second ${second:04X}  "
              f"data_end ${de:04X}  (second - start = {second - start} B)")
    if not bad_examples:
        print("    none")
    print()
    print("PER-SLOT view (slots 0-7 resident, 32-41 per-song):")
    for slot in sorted(cls_by_slot):
        print(f"  slot {slot:2d}: {dict(cls_by_slot[slot])}")
    print()
    print("=" * 78)
    print("VERDICT")
    print("=" * 78)
    n_end = cls.get("second == data_end", 0)
    n_start = cls.get("second == start", 0)
    n_mid = cls.get("second strictly inside (start < second < data_end)", 0)
    n_out = cls.get("second OUTSIDE [start, data_end]", 0)
    print(f"  second == data_end        : {n_end}")
    print(f"  second == start           : {n_start}")
    print(f"  second strictly inside    : {n_mid}")
    print(f"  second outside the sample : {n_out}   <== would refute BOTH readings")
    print()
    if n_out == 0:
        print("  The field is ALWAYS within [start, data_end]. That is required by the LOOP")
        print("  reading and is not required by the END reading, so it favours LOOP - but the")
        print("  decisive evidence is the strictly-inside cases and the no-loop-flag cases above.")
    if n_start or n_mid:
        print()
        print(f"  {n_start + n_mid} entries put the field strictly BELOW the measured data end.")
        print("  For those the field CANNOT be the byte end, because the block data continues")
        print("  past it and the final block carries the END flag. The END reading is refuted")
        print("  for those entries; the field is the DSP loop address.")


if __name__ == "__main__":
    main()
