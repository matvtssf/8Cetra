#!/usr/bin/env python3
"""FF5 $EA operand census — how much of the decoded corpus names a REAL directory slot.

WHY THIS EXISTS. The instrument-mapping module (`akao_snes_v5_bank.cpp`) carries a comment claiming
"the decoder's raw walker desyncs on some tracks ... a handful of operands are bytes read from the
wrong place -- the corpus shows values like 138, 160, 209, 242, 244". That claim was measured here
and NOT reproduced, so this probe is kept as the standing measurement rather than a one-off.

MEASURED (all 68 snapshots, width-aware walk honouring $F0/$F1 and stopping at jumps, using the
driver's own operand lengths from ARAM $1887):

    $EA operands seen                    : 863
      resolving to a PRESENT slot        : 862   (99.88%)
      NOT resolving                      : 1     (0.12%)
      distinct bad values                : [(42, 1)]
    tracks stopped on an unresolved jump : 394

So the corpus is 99.88% clean and the only failing operand is value 42 -- there is NO cluster in the
138-244 range. Two readings, and they matter differently:

  * If the decoder reaches operands this walk does not, then it is reading bytes from OUTSIDE the
    track, and that is a real decoder defect worth fixing in the decoder rather than filtering here.
  * If it does not, the comment's stated cause is wrong and needs replacing -- a wrong cause sends a
    future debugger somewhere wrong, even when the filter itself is defensible.

THE FILTER IS STILL CORRECT either way: excluding non-instrument operands from a modal's row list is
right regardless of the cause. Only the stated reason is in question.

Run:  python tools/ff5/driver/ea_operand_census.py
"""
import collections
import glob
import os
import sys

FIXTURES = os.environ.get("FF5_DIR") or os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "FF5SNES"
)


def load_aram(path):
    return open(path, "rb").read()[0x100:0x10100]


def command_lengths(ram):
    """The driver's own operand-length table: 46 bytes at ARAM $1887, indexed by opcode - $D2."""
    return {0xD2 + i: ram[0x1887 + i] for i in range(46)}


def tracks(ram):
    """The song header is the ZERO PAGE, not a block: dp $0C + 2t for t = 0..7 (docs/44 section 2.4)."""
    out = []
    for t in range(8):
        v = ram[0x0C + 2 * t] | (ram[0x0D + 2 * t] << 8)
        if v >= 0x0200:
            out.append((t, v))
    return out


def spans(ptr_list):
    """A track ends BEFORE the next higher pointer. Using a fixed span walks past track ends and
    invents operands -- that mistake was made once already in this round."""
    order = sorted(v for _, v in ptr_list)
    out = {}
    for t, p in ptr_list:
        nxt = [q for q in order if q > p]
        out[t] = (nxt[0] if nxt else 0x10000) - p
    return out


def present_slots(ram):
    """Directory at ARAM $1B00, 4-byte (start, loop) entries; $FFFF/$FFFF is an empty slot."""
    present = set()
    for i in range(42):
        s = ram[0x1B00 + 4 * i] | (ram[0x1B01 + 4 * i] << 8)
        l = ram[0x1B02 + 4 * i] | (ram[0x1B03 + 4 * i] << 8)
        if not (s == 0xFFFF and l == 0xFFFF):
            present.add(i)
    return present


def walk(ram, start, span, present, stats):
    pc, end = start, start + span
    lengths = command_lengths(ram)
    steps = 0
    while start <= pc < end and steps < 100000:
        steps += 1
        op = ram[pc]
        # notes: below $B4 is a real note; $B4-$D1 are the two special classes (docs/44 section 3.2)
        if op < 0xB4 or 0xB4 <= op <= 0xD1:
            pc += 1
            continue
        if op == 0xEA:  # ProgramChange -- the operand IS the directory slot (no arithmetic)
            v = ram[pc + 1]
            stats["ea_total"] += 1
            if v in present:
                stats["ea_resolved"] += 1
            else:
                stats["ea_bad"].append(v)
            pc += 2
            continue
        if op == 0xF0:  # LoopStart <count>
            pc += 2
            continue
        if op == 0xF1:  # LoopEnd
            pc += 1
            continue
        if op in (0xF2, 0xFC, 0xFD, 0xFE, 0xFF):
            return  # end of track
        if op in (0xFA, 0xFB, 0xF9):
            # The operand is RELATIVE to a runtime base in dp $06/$07, so the destination cannot be
            # resolved from a snapshot (docs/44 Q-17): solving for a base that makes every jump land
            # inside its own song yields ZERO valid bases across 8 songs. Stop rather than guess.
            stats["stopped_on_jump"] += 1
            return
        pc += 1 + lengths.get(op, 0)
    return


def main():
    pattern = os.path.join(FIXTURES, "*.spc")
    files = sorted(glob.glob(pattern))
    if not files:
        print(f"no fixtures in {FIXTURES} (set FF5_DIR to override)", file=sys.stderr)
        return 3

    stats = {"ea_total": 0, "ea_resolved": 0, "ea_bad": [], "stopped_on_jump": 0}
    songs_with_bad = 0
    for f in files:
        ram = load_aram(f)
        ptr_list = tracks(ram)
        span = spans(ptr_list)
        present = present_slots(ram)
        before = len(stats["ea_bad"])
        for idx, p in ptr_list:
            walk(ram, p, span[idx], present, stats)
        if len(stats["ea_bad"]) > before:
            songs_with_bad += 1

    total = stats["ea_total"]
    bad = stats["ea_bad"]
    print(f"songs walked                         : {len(files)}")
    print(f"songs with at least one bad operand  : {songs_with_bad}")
    print(f"$EA operands seen                    : {total}")
    if total:
        print(f"  resolving to a PRESENT slot        : {stats['ea_resolved']}  "
              f"({100.0 * stats['ea_resolved'] / total:.2f}%)")
        print(f"  NOT resolving                      : {len(bad)}  "
              f"({100.0 * len(bad) / total:.2f}%)")
    print(f"  distinct bad values                : "
          f"{sorted(collections.Counter(bad).items(), key=lambda kv: -kv[1])[:14]}")
    print(f"tracks stopped on an unresolved jump : {stats['stopped_on_jump']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
