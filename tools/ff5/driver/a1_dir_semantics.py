"""A1 - is the DIR entry's second field an END or a LOOP point? Decided by the BRR flags.

THE CLAIM (task-8, and the Lead flags it as the one he most wants attacked):
  the sample directory is 42 entries; the second field is a byte END, not a loop point.
  8 resident samples at $4800 $4824 $4848 $486C $48AB $48D8 $48EA $48FC, 24 empty,
  10 per-song in slots 32-41.

WHY IT IS LOAD-BEARING: "loop point" is the natural reading (the S-DSP's DIR entry IS
start + loop address), and a whole class of importer behaviour depends on which is right.

HOW I DECIDE IT, from the data rather than from the claim:
  A BRR block is 9 bytes. Byte 0 holds, in bits 1 and 0, the LOOP flag and the END flag.
  Walking 9-byte blocks from `start` therefore yields, for every sample:
    * the address of the last block with the LOOP flag set   -> loop_target
    * the address just past the block with the END flag set  -> data_end
  Then, per sample, compare the DIR entry's second field against BOTH. A field that equals
  loop_target is a loop point; a field that equals data_end is an end; a field that equals
  neither is neither and the claim is unsupported.

SECOND, INDEPENDENT TEST (the Lead's): is `field2 - start` always a whole number of 9-byte
blocks? Both readings predict that, so it discriminates nothing on its own - but if it is
NOT a multiple of 9 the field is not an address in the sample data at all, which would kill
both readings at once. Reported so the negative case is visible if it occurs.

THIRD: the same computation across all 68 snapshots, so a claim that holds for one file and
fails for others is visible.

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
NENTRY = 42


def dir_entries(aram: bytes, page: int, n: int = NENTRY) -> list[tuple[int, int]]:
    base = page << 8
    out = []
    for i in range(n):
        a = base + 4 * i
        start = aram[a] | (aram[a + 1] << 8)
        second = aram[a + 2] | (aram[a + 3] << 8)
        out.append((start, second))
    return out


def walk_brr(aram: bytes, start: int, limit: int = 0x10000) -> dict:
    """Walk 9-byte BRR blocks from `start`. Returns flags and derived addresses."""
    info = {
        "start": start, "blocks": 0, "loop_target": None, "data_end": None,
        "end_found": False, "loop_seen": False, "terminated": False, "why": "",
    }
    if start == 0 or start >= 0x10000:
        info["why"] = "start is 0 or out of range"
        return info
    a = start
    seen = 0
    while a + BLOCK <= 0x10000 and seen < 0x4000:
        b0 = aram[a]
        loop_flag = (b0 >> 1) & 1
        end_flag = b0 & 1
        rng = b0 >> 4
        seen += 1
        if rng > 12:
            info["why"] = f"range nibble {rng} > 12 at ${a:04X} (not valid BRR)"
            info["blocks"] = seen
            return info
        if loop_flag:
            info["loop_seen"] = True
            info["loop_target"] = a
        if end_flag:
            info["end_found"] = True
            info["data_end"] = a + BLOCK
            info["blocks"] = seen
            info["terminated"] = True
            return info
        a += BLOCK
    info["blocks"] = seen
    info["why"] = info["why"] or "no END flag within the walk budget"
    return info


def main() -> None:
    spcs = load_all(FIXTURE)
    s = spcs[0]
    page = s.dsp[0x5D]
    print(f"reference file: {os.path.basename(s.path)}")
    print(f"DSP $5D (DIR) = ${page:02X} -> directory page ${page:02X}00")
    print(f"DIR $5D identical across all 68 files: "
          f"{len({x.dsp[0x5D] for x in spcs}) == 1}")
    print()

    ents = dir_entries(s.aram, page)
    print(f"{'slot':>4} {'start':>7} {'field2':>7} {'f2-start':>9} {'/9?':>5} "
          f"{'BRR blks':>8} {'loop_tgt':>9} {'data_end':>9}  verdict")
    for i, (start, second) in enumerate(ents):
        if start == 0:
            print(f"{i:>4} {'-':>7} {'-':>7} {'':>9} {'':>5} {'':>8} {'':>9} {'':>9}  empty")
            continue
        info = walk_brr(s.aram, start)
        d = second - start
        mult = "yes" if d % BLOCK == 0 else "NO"
        lt = f"${info['loop_target']:04X}" if info["loop_target"] is not None else "-"
        de = f"${info['data_end']:04X}" if info["data_end"] is not None else "-"
        if second == info["data_end"]:
            verdict = "field2 == data_end  -> END"
        elif second == info["loop_target"]:
            verdict = "field2 == loop_target -> LOOP"
        elif second == start:
            verdict = "field2 == start (loop-to-start / no loop)"
        else:
            verdict = f"NEITHER (loop_tgt {lt}, data_end {de})"
        print(f"{i:>4} ${start:04X}   ${second:04X}   {d:>9} {mult:>5} "
              f"{info['blocks']:>8} {lt:>9} {de:>9}  {verdict}"
              + (f"   [{info['why']}]" if info["why"] else ""))
    print()

    # ---------------- across all 68 songs: the resident 8 slots -----------------
    print("=" * 92)
    print("ALL 68 SNAPSHOTS: the resident entries (slots 0-7), and what field2 matches")
    print("=" * 92)
    tally = Counter()
    multim = Counter()
    per_slot: dict[int, Counter] = defaultdict(Counter)
    for sp in spcs:
        ents2 = dir_entries(sp.aram, sp.dsp[0x5D])
        for i in range(8):
            start, second = ents2[i]
            info = walk_brr(sp.aram, start)
            if start == 0:
                tally["slot empty"] += 1
                continue
            if second == info["data_end"]:
                which = "== data_end (END reading)"
            elif second == info["loop_target"]:
                which = "== loop_target (LOOP reading)"
            elif second == start:
                which = "== start"
            else:
                which = "== neither"
            tally[which] += 1
            per_slot[i][which] += 1
            if (second - start) % BLOCK == 0:
                multim["field2-start is a multiple of 9"] += 1
            else:
                multim["field2-start is NOT a multiple of 9"] += 1
    print(f"  {len(spcs)} files x 8 resident slots = {len(spcs) * 8} cases")
    for k, v in tally.most_common():
        print(f"    {v:5d}  {k}")
    print()
    print("  per slot:")
    for i in sorted(per_slot):
        print(f"    slot {i}: {dict(per_slot[i])}")
    print()
    print("  divisibility of (field2 - start) by 9:")
    for k, v in multim.most_common():
        print(f"    {v:5d}  {k}")
    print()

    # ---------------- the claimed resident addresses --------------------------
    print("the Lead's claimed resident start addresses: $4800 $4824 $4848 $486C $48AB $48D8 $48EA $48FC")
    claimed = [0x4800, 0x4824, 0x4848, 0x486C, 0x48AB, 0x48D8, 0x48EA, 0x48FC]
    actual = [dir_entries(sp.aram, sp.dsp[0x5D])[i][0] for i in range(8) for sp in spcs[:1]]
    print(f"  measured in {os.path.basename(s.path)}: "
          f"{[f'${a:04X}' for a in actual]}")
    print(f"  agree: {claimed == actual}")
    print()
    print("  is each claimed start aligned to a 9-byte block boundary from $4800?")
    for c in claimed:
        print(f"    ${c:04X}: (start-$4800) = {c - 0x4800}, multiple of 9: "
              f"{(c - 0x4800) % 9 == 0}")
    print()
    print("  CONSISTENCY: sample data starts need not be 9-aligned relative to each other")
    print("  unless the samples are contiguous. The gaps above measure exactly that.")


if __name__ == "__main__":
    main()
