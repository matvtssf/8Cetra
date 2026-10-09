#!/usr/bin/env python3
"""Per-voice volume trajectory from a PSF-SPU-Player register trace.

WHY THIS EXISTS. The goal for the Anxious Heart crossfade asked for the REAL hardware's per-voice
volume trajectory so ours could be diffed against it. PSF-SPU-Player's MCP exposes four tools -
open_song, list_voices, top_sliding_voice, pitch_trajectory - and none of them returns volumes, only a
WRITE COUNT per register (6272 VOLL writes in 12 s). But the server writes a raw trace to disk and
reports its path in `open_song.trace_path`, and that trace carries every voice's `voll` and `volr` with
the frame position it was observed at. So the trajectory was available the whole time; it just was not
reachable through the tool interface.

This also settles the one inferred constant in the overlay: `Player::overlayGains` divides the balance by
127 (so the two layers sum to the track's own gain) where VGMTrans divides by 256 (which would halve the
section). The absolute register values here say which one the hardware is actually writing.

Usage: python spu_volume_trace.py <trace.jsonl> [voices] [seconds]
"""

import json
import sys


def main() -> int:
    path = sys.argv[1]
    voices = [int(v) for v in sys.argv[2].split(",")] if len(sys.argv) > 2 else [0, 5]
    seconds = float(sys.argv[3]) if len(sys.argv) > 3 else 12.0
    sr = 44100.0

    series: dict[int, list[tuple[float, int, int]]] = {v: [] for v in voices}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if '"k":"v"' not in line:
                continue
            try:
                r = json.loads(line)
            except json.JSONDecodeError:
                continue
            v = r.get("voice")
            if v in series:
                series[v].append((r.get("pos", 0) / sr, r.get("voll", 0), r.get("volr", 0)))

    for v in voices:
        s = series[v]
        print(f"voice {v}: {len(s)} snapshots, {s[0][0]:.3f}s .. {s[-1][0]:.3f}s" if s else f"voice {v}: none")
    print()

    # Sample the trajectory at fixed times, taking the last observation at or before each.
    step = 0.25
    print(f"{'t':>6} " + " ".join(f"{'v' + str(v) + '_voll':>10}" for v in voices))
    t = 0.0
    idx = {v: 0 for v in voices}
    while t <= seconds:
        row = []
        for v in voices:
            s = series[v]
            while idx[v] + 1 < len(s) and s[idx[v] + 1][0] <= t:
                idx[v] += 1
            row.append(s[idx[v]][1] if s else 0)
        print(f"{t:6.2f} " + " ".join(f"{x:10d}" for x in row))
        t += step

    print()
    for v in voices:
        s = series[v]
        vals = [x[1] for x in s if x[1] > 0]
        if vals:
            print(f"voice {v}: voll min {min(vals)}  max {max(vals)}  (of 0x3FFF = 16383)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
