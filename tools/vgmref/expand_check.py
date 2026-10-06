"""Does our PLAYER's counted-loop expansion reproduce VGMTrans' timeline?

  python tools/vgmref/expand_check.py "<song>.minipsf" [--max N]

`core/src/play/player.cpp` expands each track's `0xC8..0xC9` loops before
measuring the song, and takes `0xF0 LoopBranch` on the final pass. The decoder's
own event stream is single-pass, so the tick deficits this directory reports in
unroll mode are expected *if* that expansion is faithful.

This file transcribes the player's expansion algorithm (player.cpp, the
`expand` lambda around "counted per-track loops, expanded BEFORE anything
measures the song") and applies it to psfinfo's event stream, then checks the
result against the VGMTrans-derived walk: our expanded sequence must be a PREFIX
of the reference's visit list, in (offset, tick) order, once the loop markers
themselves (0xC8/0xC9, which the expansion consumes rather than emits) are
removed from the reference side.

A mismatch here is a real finding about what plays; agreement means the loop
expansion is not the difference and the remaining tick/tempo/loop-range work
lies elsewhere.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import vgmcompare as cmp  # noqa: E402

K_MAX_UNROLLED_EVENTS = 400000
K_MAX_UNROLLED_TICKS = 1000000
# 0xC8/0xC9 are consumed by the expansion rather than emitted; the player also
# elides the 0xF0/0xF1 it takes on the final pass while VGMTrans records them.
# Neither is a timing difference, so both sides drop them before comparing.
CONTROL_FLOW = {0xC8, 0xC9, 0xF0, 0xF1}


class Ev:
    """One of our events, with the fields the expansion needs."""

    __slots__ = ("offset", "opcode", "tick", "key", "dur", "delta", "target", "count", "name")

    def __init__(self, o: cmp.OurEvent):
        self.offset = o.offset
        self.opcode = o.opcode
        self.tick = o.tick
        self.key = o.key
        self.dur = o.dur
        self.delta = o.delta
        self.name = o.mnemonic
        m = re.search(r"target \+0x([0-9A-Fa-f]+)", o.tail)
        self.target = int(m.group(1), 16) if m else None
        m = re.search(r"count (\d+)", o.tail)
        self.count = int(m.group(1)) if m else None

    def copy_shifted(self, shift: int) -> "Ev":
        c = Ev.__new__(Ev)
        for s in Ev.__slots__:
            setattr(c, s, getattr(self, s))
        c.tick = self.tick + shift
        return c


def expand_track(events: list[Ev]) -> list[Ev]:
    """Transcription of the player's `expand` lambda (player.cpp)."""
    out: list[Ev] = []

    def expand(begin: int, end: int, shift: int, depth: int, final_pass: bool) -> None:
        i = begin
        while i < end and len(out) < K_MAX_UNROLLED_EVENTS:
            e = events[i]
            if final_pass and e.opcode == 0xF0:
                destination = end
                for k in range(len(events)):
                    if events[k].offset == e.target:
                        destination = k
                        break
                if destination <= i or destination >= end:
                    return
                i = destination
                continue
            if e.opcode == 0xC8 and depth < 4:
                j = i + 1
                nest = 0
                while j < end:
                    if events[j].opcode == 0xC8:
                        nest += 1
                    elif events[j].opcode == 0xC9:
                        if nest == 0:
                            break
                        nest -= 1
                    j += 1
                if j < end:
                    body = events[j].tick - e.tick
                    count = 256 if not events[j].count else events[j].count
                    reach = shift + count * body
                    if body > 0 and reach <= K_MAX_UNROLLED_TICKS:
                        for k in range(count):
                            expand(i + 1, j, shift + k * body, depth + 1, k == count - 1)
                        i = j + 1
                        continue
            out.append(e.copy_shifted(shift))
            i += 1

    expand(0, len(events), 0, 0, False)
    return out


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("song", type=Path)
    ap.add_argument("--max", type=int, default=4000)
    ap.add_argument("--psfinfo", type=Path, default=Path("build/tools/psfinfo.exe"))
    args = ap.parse_args(argv)

    psfinfo = args.psfinfo if args.psfinfo.is_absolute() else Path.cwd() / args.psfinfo
    _hdr, otracks, _raw = cmp.run_psfinfo(psfinfo, args.song, args.max)
    _img, _order, info, rtracks = cmp.load_reference(args.song, "1_0", args.max)

    bad = 0
    print(f"{args.song.name}: {len(otracks)} tracks")
    for t in sorted(otracks):
        ours_single = [Ev(e) for e in otracks[t]["ev"]]
        expanded = expand_track(ours_single)
        ref_all = [e for e in rtracks[t - 1].events if e.opcode not in CONTROL_FLOW]
        exp = [e for e in expanded if e.opcode not in CONTROL_FLOW]

        n = min(len(exp), len(ref_all))
        mismatches = 0
        first = None
        for i in range(n):
            if exp[i].offset != ref_all[i].offset or exp[i].tick != ref_all[i].tick:
                mismatches += 1
                if first is None:
                    first = i
        status = "timeline identical" if mismatches == 0 else f"{mismatches} mismatch(es)"
        if mismatches:
            bad += 1
        print(f"  track {t:>2} single {len(ours_single):>5} -> expanded {len(exp):>6} | "
              f"ref {len(ref_all):>6} | {status}", end="")
        if first is not None:
            a, b = exp[first], ref_all[first]
            print(f"; first at {first}: ours +0x{a.offset:X} op {a.opcode:02X} tick {a.tick} | "
                  f"ref +0x{b.offset:X} op {b.opcode:02X} tick {b.tick} "
                  f"(short by {b.tick - a.tick})")
        else:
            print()
    print(f"\nresult: {'PLAYER EXPANSION DIFFERS FROM THE REFERENCE' if bad else 'expansion matches the reference timeline'}"
          f" ({bad} track(s))")
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main())
