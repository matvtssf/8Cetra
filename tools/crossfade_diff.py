#!/usr/bin/env python3
"""Differential render: isolate the 0xF4 overlay's contribution by subtraction.

WHY SUBTRACTION AND NOT A SPECTRAL MEASURE. The crossfade rides two layers of different timbre, so the
obvious measure is "does the mix get brighter and darker over time". It was tried and it FAILED ITS OWN
CONTROL: 101 The Prelude, which contains no 0xF4 at all, swings its high-frequency content 10x, while
104 Anxious Heart - the song with the effect - swings 2.3x. Brightness over time is dominated by the
arrangement, so it attributes nothing.

Render the same song twice, once with PlayerOptions::disableOverlay set, and subtract: everything the
two renders have in common - every other instrument, every arrangement change - cancels exactly. What
is left IS the overlay. Its envelope either carries the song's 384-tick breathing cycle or it does not,
and no control song is needed to interpret the result.

Usage: python crossfade_diff.py <with_overlay.wav> <without_overlay.wav> [seconds]
"""

import sys
import wave

import numpy as np


def load(path: str, limit: int) -> np.ndarray:
    with wave.open(path, "rb") as w:
        ch, sw, sr, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        if sw != 2:
            raise SystemExit(f"{path}: only 16-bit PCM is supported")
        raw = w.readframes(min(n, limit))
    a = np.frombuffer(raw, dtype="<i2").astype(np.float64)
    return a[0::ch] if ch > 1 else a


def main() -> int:
    on_path, off_path = sys.argv[1], sys.argv[2]
    seconds = float(sys.argv[3]) if len(sys.argv) > 3 else 20.0

    with wave.open(on_path, "rb") as w:
        sr = w.getframerate()
    limit = int(seconds * sr)

    on = load(on_path, limit)
    off = load(off_path, limit)
    n = min(len(on), len(off))
    on, off = on[:n], off[:n]

    diff = on - off
    total_on = float(np.sqrt(np.mean(on * on)))
    total_off = float(np.sqrt(np.mean(off * off)))
    total_diff = float(np.sqrt(np.mean(diff * diff)))
    print(f"seconds      : {n / sr:.1f}  ({sr} Hz)")
    print(f"rms with     : {total_on:9.1f}")
    print(f"rms without  : {total_off:9.1f}")
    print(f"rms OF THE DIFFERENCE : {total_diff:9.1f}   <- the overlay's own contribution")
    if total_on > 0:
        print(f"the overlay is {100.0 * total_diff / total_on:.1f}% of the total signal")
    print()

    # The difference signal's envelope, per 0.25 s. If the crossfade breathes, this is not flat.
    win = sr // 4
    print(f"{'t':>6} {'diff_rms':>9} {'bar'}")
    rows = []
    for start in range(0, n - win, win):
        seg = diff[start : start + win]
        d = float(np.sqrt(np.mean(seg * seg)))
        rows.append((start / sr, d))
    peak = max((d for _, d in rows), default=0.0)
    for t, d in rows:
        if t > 16.0:
            break
        bar = "#" * int(40.0 * d / peak) if peak > 0 else ""
        print(f"{t:6.2f} {d:9.1f} {bar}")

    # Where are the envelope's extremes? The song's cycle is 384 ticks at 71.3 BPM, i.e. 6.73 s.
    if rows:
        lo = min(rows, key=lambda r: r[1])
        hi = max(rows, key=lambda r: r[1])
        print()
        print(f"minimum at t={lo[0]:.2f}s   maximum at t={hi[0]:.2f}s   ratio {hi[1] / lo[1] if lo[1] > 0 else 0:.2f}x")
        print("the song's crossfade cycle is 384 ticks = 6.73 s at 71.3 BPM")
    return 0


if __name__ == "__main__":
    sys.exit(main())
