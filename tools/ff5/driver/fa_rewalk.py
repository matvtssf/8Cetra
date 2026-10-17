"""THE `$FA` RE-WALK — the controlled experiment the Lead asked for.

task-3's walker does, at walk8.py:82-83:
    if op == 0xFA: dest = ram[pc+1] | (ram[pc+2] << 8)      # OPERAND AS ABSOLUTE
and fails a track when it enters an address static across all 68 snapshots.

I proved from the driver's own handler at $0996 that the operand is added to a base held in
dp $06/$07 (`ADDZ YA,$06`), so the absolute reading computes a destination wrong by the base -
and a wrong destination very often lands in the static region, where the walker reports a
"desync: static" failure.

THE EXPERIMENT: hold the operand WIDTHS fixed (task-3's widths_v3.json, taken from
VGMTrans) and change exactly ONE thing - the jump convention - then compare. Changing one
variable is the point; if the widths moved too, a difference would prove nothing.

I do NOT use their walker and I do NOT use their static-address set: I compute the static set
myself from the 68 snapshots (my Phase 0 groundtruth), so the failure criterion is also
independent of the thing being tested.

Reported: failure counts under both conventions, whether any track reaches the shared phrase
bank ($195C-$19DF), dp $06/$07 read from the snapshot, and whether the four all-eight-failed
songs (111, 131, 209, 222) recover.
"""
from __future__ import annotations
from pathlib import Path

import json
import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
WIDTHS = os.path.join(ROOT, "scratch", "ff5", "census", "widths_v3.json")
BANK_LO, BANK_HI = 0x195C, 0x19DF
MAX_STEPS = 200000


def load_widths() -> dict[int, int]:
    w = json.load(open(WIDTHS, encoding="utf-8"))
    return {int(k, 16): v["width"] for k, v in w["opcodes"].items()}


def static_set(spcs) -> bytearray:
    """Bytes identical across ALL snapshots - computed here, not taken from task-3."""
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
    return same


def walk(spc, ptrs, widths, static, base_add: bool):
    """Return (outcome, reason, reached_bank, steps) for one track."""
    pc = ptrs
    steps = 0
    visits = set()
    loop_stack = []
    while steps < MAX_STEPS:
        steps += 1
        if not (0x1B00 <= pc < 0x10000):
            if static[pc] and not (BANK_LO <= pc < BANK_HI):
                return ("FAILED", f"desync: static ${pc:04X}", False, steps)
            return ("FAILED", f"out of song region: ${pc:04X}", False, steps)
        if static[pc] and not (BANK_LO <= pc < BANK_HI):
            return ("FAILED", f"desync: static ${pc:04X}", False, steps)
        if pc in visits:
            return ("LOOPING", "revisit", False, steps)
        visits.add(pc)
        op = spc.aram[pc]
        reached_bank = BANK_LO <= pc < BANK_HI
        if op <= 0xD1:                      # note / rest / tie: no operand
            pc += 1
            continue
        w = widths.get(op)
        if w is None:
            return ("FAILED", f"unknown opcode ${op:02X} at ${pc:04X}", reached_bank, steps)
        if op in (0xF2, 0xFC, 0xFD, 0xFE, 0xFF):
            return ("OK", "end", reached_bank, steps)
        if op == 0xFA:
            operand = spc.aram[pc + 1] | (spc.aram[pc + 2] << 8)
            dest = (operand + (spc.aram[0x06] | (spc.aram[0x07] << 8))) & 0xFFFF \
                if base_add else operand
            pc = dest
            continue
        if op == 0xF9:
            operand = spc.aram[pc + 1] | (spc.aram[pc + 2] << 8)
            dest = (operand + (spc.aram[0x06] | (spc.aram[0x07] << 8))) & 0xFFFF \
                if base_add else operand
            pc = dest
            continue
        if op == 0xF0:                      # loop start
            loop_stack.append(pc)
            pc += 1 + w
            continue
        if op == 0xF1:                      # loop end: one pass then stop
            return ("LOOPING", "loop end", reached_bank, steps)
        pc += 1 + w
    return ("FAILED", "step budget", False, steps)


def main() -> None:
    S = load_all(FIXTURE)
    widths = load_widths()
    print(f"widths: {len(widths)} command opcodes from {os.path.basename(WIDTHS)} (task-3's, held FIXED)")
    print("static set: computed HERE from the 68 snapshots (independent of task-3's)")
    static = static_set(S)
    print(f"  identical bytes: {sum(static)}   (my Phase 0 figure: 22,864)")
    print()

    songs = [s for s in S if os.path.basename(s.path) != "ff6FierceBattle_ff5.spc"]
    print(f"songs walked: {len(songs)} (ff6FierceBattle excluded, as task-3 does)")
    print(f"dp $06/$07 per song - the base the handler adds:")
    for s in songs[:6]:
        base = s.aram[0x06] | (s.aram[0x07] << 8)
        print(f"  {os.path.basename(s.path):38s} dp$06/${s.aram[0x06]:02X} dp$07/${s.aram[0x07]:02X} -> ${base:04X}")
    bases = Counter(s.aram[0x06] | (s.aram[0x07] << 8) for s in songs)
    print(f"  distinct bases over {len(songs)} songs: {len(bases)}; most common: "
          f"{[(hex(b), n) for b, n in bases.most_common(4)]}")
    print()

    for label, base_add in (("ABSOLUTE (task-3's convention)", False),
                            ("BASE-ADD (driver's convention)", True)):
        outcomes = Counter()
        reasons = Counter()
        bank_hits = []
        for s in songs:
            ptrs = [s.aram[0x0C + 2 * t] | (s.aram[0x0D + 2 * t] << 8) for t in range(8)]
            for t, p in enumerate(ptrs):
                out, why, bank, steps = walk(s, p, widths, static, base_add)
                outcomes[out] += 1
                reasons[why if out == "FAILED" else out] += 1
                if bank:
                    bank_hits.append((os.path.basename(s.path), t, hex(p)))
        print("=" * 78)
        print(f"{label}")
        print("=" * 78)
        print(f"  OK      : {outcomes['OK']}")
        print(f"  LOOPING : {outcomes['LOOPING']}")
        print(f"  FAILED  : {outcomes['FAILED']}")
        print(f"  total   : {sum(outcomes.values())}")
        print(f"  tracks that reached the shared phrase bank ${BANK_LO:04X}-${BANK_HI - 1:04X}: "
              f"{len(bank_hits)}")
        for b in bank_hits[:10]:
            print(f"      {b}")
        print("  top failure reasons:")
        for r, n in reasons.most_common(4):
            print(f"      {n:5d}  {r}")
        print()

    print("=" * 78)
    print("THE FOUR ALL-EIGHT-FAILED SONGS")
    print("=" * 78)
    for name in ("111 Tenderness in the Air.spc", "131 My Home, Sweet Home.spc",
                 "209 Waltz Suomi.spc", "222 The Prelude.spc"):
        s = next((x for x in songs if os.path.basename(x.path) == name), None)
        if s is None:
            print(f"  {name}: not found")
            continue
        ptrs = [s.aram[0x0C + 2 * t] | (s.aram[0x0D + 2 * t] << 8) for t in range(8)]
        a = [walk(s, p, widths, static, False)[0] for p in ptrs]
        b = [walk(s, p, widths, static, True)[0] for p in ptrs]
        print(f"  {name:34s} absolute {a}")
        print(f"  {'':34s} base-add {b}")


if __name__ == "__main__":
    main()
