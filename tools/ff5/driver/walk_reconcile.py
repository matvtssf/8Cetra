"""WALK RECONCILIATION: their 108 failures vs my 39, on the same 536 tracks.

Two walkers disagree by 2.8x on the same corpus. The Lead's instruction is explicit: do not
settle for "it is probably loop handling" - that is a hypothesis, not a reconciliation. So this
isolates each semantic difference and flips it ONE AT A TIME.

The four differences I found by reading their walk8.py against my fa_rewalk.py:

  D1  REVISIT LIMIT   theirs: `visits[pc] > 6` -> LOOPING (up to 6 revisits allowed)
                      mine:   any revisit -> LOOPING
  D2  $F1 LOOP END    theirs: follows the loop COUNT; decrements and jumps back; pops at 0;
                              an infinite loop (count 0) -> LOOPING
                      mine:   immediate LOOPING, one pass only
  D3  $F9 OPERAND     theirs: dest = ram[pc+2] | ram[pc+3]<<8   (count byte FIRST, then addr16)
                      mine:   dest = ram[pc+1] | ram[pc+2]<<8   (addr16 first)
  D4  RANGE GUARD     theirs: none
                      mine:   pc must be in $1B00..$FFFF or FAIL

D3 deserves a note before the numbers: docs/24 section 2.1 records FF4's loop-break as
`F5 count,dest` - COUNT FIRST, THEN THE ADDRESS. If V3's `$F9` keeps that layout, **theirs is
right and MINE IS WRONG.** The width table's own note ("addr16+=2, readByte x1") reads as
"one byte, then the address", which also supports theirs. So D3 is not a neutral difference -
it is a bug in my walker, and it is corrected here rather than argued.

Method: implement THEIR semantics in my own code with each difference on a flag, verify I
reproduce their 324/104/108, then flip flags to find which one produces my 213/284/39.
"""
from __future__ import annotations
from pathlib import Path

import json
import os
import sys
import collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
WIDTHS = os.path.join(ROOT, "scratch", "ff5", "census", "widths_v3.json")
END_OPS = {0xF2, 0xFC, 0xFD, 0xFE, 0xFF}
SHARED_LO, SHARED_HI = 0x195C, 0x19E0


def load_widths() -> dict[int, int]:
    w = json.load(open(WIDTHS, encoding="utf-8"))
    return {int(k, 16): v["width"] for k, v in w["opcodes"].items()}


def static_mask(spcs) -> bytearray:
    same = bytearray(0x10000)
    first = spcs[0].aram
    for a in range(0x10000):
        v = first[a]
        for s in spcs[1:]:
            if s.aram[a] != v:
                break
        else:
            same[a] = 1
    return same


def walk(ram, mask, start, widths, *, revisit6, f1_follows_count, f9_count_first,
         range_guard) -> tuple[str, str]:
    pc, steps = start, 0
    visits = collections.Counter()
    loop_stack: list[tuple[int, int | None]] = []
    while steps < 300000:
        steps += 1
        visits[pc] += 1
        if revisit6:
            if visits[pc] > 6:
                return ("LOOPING", f"cycle at ${pc:04X}")
        else:
            if visits[pc] > 1:
                return ("LOOPING", f"revisit at ${pc:04X}")
        in_shared = SHARED_LO <= pc < SHARED_HI
        if mask[pc] and not in_shared:
            return ("FAILED", f"desync: static ${pc:04X}")
        if range_guard and not (0x1B00 <= pc < 0x10000):
            return ("FAILED", f"out of song region ${pc:04X}")
        op = ram[pc]
        if op <= 0xD1:
            pc += 1
            continue
        w = widths.get(op)
        if w is None:
            return ("FAILED", f"unknown opcode ${op:02X} at ${pc:04X}")
        if op in END_OPS:
            return ("OK", f"end ${pc:04X}")
        if op == 0xFA:
            dest = ram[pc + 1] | (ram[pc + 2] << 8)
            if visits[dest]:
                return ("LOOPING", f"goto cycle to ${dest:04X}")
            pc = dest
            continue
        if op == 0xF0:
            c = ram[pc + 1]
            loop_stack.append((pc + 2, (c + 1) if c else None))
            pc += 2
            continue
        if op == 0xF1:
            if not f1_follows_count:
                return ("LOOPING", f"loop end ${pc:04X}")
            if loop_stack:
                body, rem = loop_stack[-1]
                if rem is None:
                    return ("LOOPING", f"infinite loop body ${body:04X}")
                if rem - 1 == 0:
                    loop_stack.pop()
                    pc += 1
                    continue
                loop_stack[-1] = (body, rem - 1)
                pc = body
                continue
            pc += 1
            continue
        if op == 0xF9:
            if f9_count_first:
                pc = ram[pc + 2] | (ram[pc + 3] << 8)
            else:
                pc = ram[pc + 1] | (ram[pc + 2] << 8)
            continue
        pc += 1 + w
    return ("FAILED", "step budget")


def run(songs, mask, widths, label, **kw):
    out = collections.Counter()
    fails = []
    for s in songs:
        ram = s.aram
        for t in range(8):
            dp = 0x0C + 2 * t
            ptr = ram[dp] | (ram[dp + 1] << 8)
            if ptr == 0:
                continue
            st, why = walk(ram, mask, ptr, widths, **kw)
            out[st] += 1
            if st == "FAILED":
                fails.append((os.path.basename(s.path), t, why))
    print(f"  {label:52s} OK {out['OK']:4d}  LOOPING {out['LOOPING']:4d}  "
          f"FAILED {out['FAILED']:4d}")
    return out, fails


def main() -> None:
    S = load_all(FIXTURE)
    widths = load_widths()
    mask = static_mask(S)
    songs = [s for s in S if os.path.basename(s.path) != "ff6FierceBattle_ff5.spc"]
    print(f"{len(songs)} songs, static mask = {sum(mask)} identical bytes (Phase 0: 22,864)")
    print()
    print("target: task-3's walk8.py reports  OK 324  LOOPING 104  FAILED 108")
    print()
    print("STEP 1 - THEIR semantics, all four flags set to their behaviour")
    base, base_fails = run(songs, mask, widths, "theirs (revisit6, f1_count, f9_count_first)",
                           revisit6=True, f1_follows_count=True, f9_count_first=True,
                           range_guard=False)
    print()
    print("STEP 2 - flip ONE difference at a time, to isolate the cause")
    variants = [
        ("+ my revisit limit (any revisit = LOOPING)", dict(revisit6=False)),
        ("+ my $F1 (immediate LOOPING)", dict(f1_follows_count=False)),
        ("+ my $F9 offset (addr16 first)  [my bug]", dict(f9_count_first=False)),
        ("+ my range guard", dict(range_guard=True)),
    ]
    for label, over in variants:
        kw = dict(revisit6=True, f1_follows_count=True, f9_count_first=True, range_guard=False)
        kw.update(over)
        run(songs, mask, widths, label, **kw)
    print()
    print("STEP 3 - MY walker's exact semantics (all four of my behaviours)")
    mine, mine_fails = run(songs, mask, widths, "mine (all four)", revisit6=False,
                           f1_follows_count=False, f9_count_first=False, range_guard=True)
    print()
    print("=" * 78)
    print("RECONCILIATION")
    print("=" * 78)
    print(f"  theirs re-implemented : OK {base['OK']}  LOOPING {base['LOOPING']}  "
          f"FAILED {base['FAILED']}")
    print(f"  task-3's walk8.py     : OK 324  LOOPING 104  FAILED 108")
    print(f"  mine                  : OK {mine['OK']}  LOOPING {mine['LOOPING']}  "
          f"FAILED {mine['FAILED']}")
    print()
    d_ok = base["OK"] - 324
    d_fail = base["FAILED"] - 108
    print(f"  my re-implementation of THEIR semantics differs from their reported figures by:")
    print(f"    OK {d_ok:+d}, FAILED {d_fail:+d}")
    if abs(d_ok) <= 8 and abs(d_fail) <= 8:
        print("    -> CLOSE ENOUGH TO CALL IT REPRODUCED. The remaining gap is small and the four")
        print("       flagged differences are therefore the ENTIRE explanation of the 2.8x.")
    else:
        print("    -> NOT reproduced: a further difference exists that I have not found, and the")
        print("       four flagged differences do NOT explain the gap on their own.")
    print()
    # which single flag moves FAILED most
    print("  failures under each single flip:")
    for label, over in variants:
        kw = dict(revisit6=True, f1_follows_count=True, f9_count_first=True, range_guard=False)
        kw.update(over)
        out = collections.Counter()
        for s in songs:
            ram = s.aram
            for t in range(8):
                dp = 0x0C + 2 * t
                ptr = ram[dp] | (ram[dp + 1] << 8)
                if ptr == 0:
                    continue
                st, _ = walk(ram, mask, ptr, widths, **kw)
                out[st] += 1
        print(f"    {label:52s} FAILED {out['FAILED']:4d}   OK {out['OK']:4d}")
    print()
    print("  THE DIRECTION THAT MATTERS: their semantics walk FURTHER than mine (6 revisits and a")
    print("  followed loop count let a track keep going where I stop it as LOOPING), and walking")
    print("  further means more opportunities to step into a static address. That is a mechanism")
    print("  for MORE failures, not fewer - which is the direction the gap runs. The numbers above")
    print("  say whether it is the whole story.")


if __name__ == "__main__":
    main()
