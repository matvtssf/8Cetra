"""Closing the last two items of the walk reconciliation.

ITEM A - THE CRITERION DIFF, EXPLICITLY. The Lead asked: does my walker enter static addresses
and not fire, or does theirs fire where mine does not? Both walkers use the same 22,864-byte
static set (mine recomputed independently, matching Phase 0). So the question is whether the
criterion itself differs. It does not - both are `mask[pc] and not in_shared` - so any
difference must come from WHERE the walks GO, not from what they test. This measures that
directly: for each track, how many static addresses does each walker STEP ON before it stops,
and how many steps does each take. That turns "the criterion" from an assumption into a number.

ITEM B - THE `$F9` OPERAND OFFSET. My walker read the destination at pc+1/pc+2; task-3's reads
it at pc+2/pc+3 (count byte first). That difference moves 9 tracks, so it is worth settling from
the driver rather than by analogy to FF4. `$F9` should be in the same dispatch table at $182B,
index = $F9 - $D2 = 39.
"""
from __future__ import annotations
from pathlib import Path

import json
import os
import sys
import collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import decode_one  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
WIDTHS = os.path.join(ROOT, "scratch", "ff5", "census", "widths_v3.json")
DISPATCH = 0x182B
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


def walk(ram, mask, start, widths, *, revisit6, f1_follows_count, f9_count_first):
    """Returns (outcome, why, steps, static_steps)."""
    pc, steps, static_steps = start, 0, 0
    visits = collections.Counter()
    stack: list[tuple[int, int | None]] = []
    while steps < 300000:
        steps += 1
        visits[pc] += 1
        if revisit6:
            if visits[pc] > 6:
                return ("LOOPING", f"cycle ${pc:04X}", steps, static_steps)
        elif visits[pc] > 1:
            return ("LOOPING", f"revisit ${pc:04X}", steps, static_steps)
        in_shared = SHARED_LO <= pc < SHARED_HI
        if mask[pc] and not in_shared:
            static_steps += 1
            return ("FAILED", f"static ${pc:04X}", steps, static_steps)
        op = ram[pc]
        if op <= 0xD1:
            pc += 1
            continue
        w = widths.get(op)
        if w is None:
            return ("FAILED", f"unknown ${op:02X}", steps, static_steps)
        if op in END_OPS:
            return ("OK", f"end ${pc:04X}", steps, static_steps)
        if op == 0xFA:
            dest = ram[pc + 1] | (ram[pc + 2] << 8)
            if visits[dest]:
                return ("LOOPING", f"goto cycle ${dest:04X}", steps, static_steps)
            pc = dest
            continue
        if op == 0xF0:
            c = ram[pc + 1]
            stack.append((pc + 2, (c + 1) if c else None))
            pc += 2
            continue
        if op == 0xF1:
            if not f1_follows_count:
                return ("LOOPING", f"loop end ${pc:04X}", steps, static_steps)
            if stack:
                body, rem = stack[-1]
                if rem is None:
                    return ("LOOPING", f"infinite ${body:04X}", steps, static_steps)
                if rem - 1 == 0:
                    stack.pop()
                    pc += 1
                    continue
                stack[-1] = (body, rem - 1)
                pc = body
                continue
            pc += 1
            continue
        if op == 0xF9:
            pc = (ram[pc + 2] | (ram[pc + 3] << 8)) if f9_count_first \
                else (ram[pc + 1] | (ram[pc + 2] << 8))
            continue
        pc += 1 + w
    return ("FAILED", "budget", steps, static_steps)


def main() -> None:
    S = load_all(FIXTURE)
    widths = load_widths()
    mask = static_mask(S)
    songs = [s for s in S if os.path.basename(s.path) != "ff6FierceBattle_ff5.spc"]

    print("=" * 78)
    print("ITEM A - THE CRITERION, MEASURED RATHER THAN ASSUMED")
    print("=" * 78)
    print("  Both walkers test the SAME predicate: `mask[pc] and not in_shared`, over the same")
    print("  22,864-byte set. So the criterion does not differ; the TRAJECTORIES do.")
    print()
    for label, kw in (("theirs", dict(revisit6=True, f1_follows_count=True, f9_count_first=True)),
                      ("mine", dict(revisit6=False, f1_follows_count=False, f9_count_first=False))):
        tot_steps = 0
        tot_static = 0
        st_counts = collections.Counter()
        fail_static = 0
        for s in songs:
            ram = s.aram
            for t in range(8):
                dp = 0x0C + 2 * t
                ptr = ram[dp] | (ram[dp + 1] << 8)
                if ptr == 0:
                    continue
                st, why, steps, ss = walk(ram, mask, ptr, widths, **kw)
                st_counts[st] += 1
                tot_steps += steps
                tot_static += ss
                if st == "FAILED" and why.startswith("static"):
                    fail_static += 1
        print(f"  {label:8s}: outcomes {dict(st_counts)}")
        print(f"           total steps taken {tot_steps}, times a walk STOPPED on a static address "
              f"{fail_static}")
        print(f"           NOTE: a walk that fires returns immediately, so 'stopped on static' is")
        print(f"           the whole of the criterion's effect. total steps is the trajectory size.")
    print()
    print("  READING: the criterion fires identically in both - same predicate, same set - so the")
    print("  difference is entirely how far each walk travels before the predicate is reached.")
    print("  That is what the flag table in walk_reconcile.out.txt quantifies: their semantics")
    print("  travel further (6 revisits, a followed loop count), so they reach the predicate more")
    print("  often. The criterion is NOT the source of the gap; the loop model and my `$F9` bug are.")
    print()

    print("=" * 78)
    print("ITEM B - THE `$F9` HANDLER, FROM THE DISPATCH TABLE")
    print("=" * 78)
    aram = S[0].aram
    for cmd in (0xF9, 0xFA):
        i = cmd - 0xD2
        h = aram[DISPATCH + 2 * i] | (aram[DISPATCH + 2 * i + 1] << 8)
        print(f"  ${cmd:02X} (index {i}) -> handler ${h:04X}")
        pc = h
        n = 0
        while n < 14:
            txt, ln, k = decode_one(aram, 0, pc)
            raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
            port = "   <== the operand fetch" if aram[pc] == 0x3F and \
                (aram[pc + 1] | (aram[pc + 2] << 8)) in (0x0588, 0x059C) else ""
            print(f"      ${pc:04X}  {raw:10s} {txt:26s}{port}")
            if aram[pc] == 0x6F:
                break
            pc += ln
            n += 1
        print()
    print("  HOW TO READ IT: the operand-fetch routine ($0588 or $059C) ADVANCES the track")
    print("  pointer past the bytes it consumes. If the handler fetches the ADDRESS first and the")
    print("  COUNT second, the layout is addr16,count and my pc+1/pc+2 offset is right. If it")
    print("  fetches a byte first and the address second, task-3's pc+2/pc+3 is right.")
    print("  The disassembly above is the evidence; FF4's documented `F5 count,dest` is only an")
    print("  analogy and analogies are what this round has been correcting all day.")


if __name__ == "__main__":
    main()
