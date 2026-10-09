#!/usr/bin/env python3
"""Brightness over time for a rendered song.

WHY THIS EXISTS. The 0xF6/0xF7 crossfade rides two layers of DIFFERENT TIMBRE against each other:
art 84 is art 83 low-passed (docs/21 section 4: flat to ~2 kHz, rolling to -14 dB above 6 kHz,
correlation +0.936 at a 2-sample lag). So an audible crossfade must show up as the HIGH-FREQUENCY
content of the mix changing over time, on the song's own 384-tick cycle.

Measuring the volume registers (tests/diag_song.cpp) proves the automation runs; it cannot prove the
result is audible, because audibility is level AND timbre together. This measures the audio itself.

BRIGHTNESS is the RMS of the first difference, which is a cheap high-pass: for a band-limited signal
the first difference weights frequency proportionally, so a brighter mix has a larger difference RMS
relative to its own RMS. Reported as a ratio so a change in overall level does not masquerade as a
change in timbre.

Usage: python brighten.py <file.wav> [seconds]
"""

import sys
import wave

try:
    import numpy as np
except ImportError:
    np = None


def main() -> int:
    path = sys.argv[1]
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0

    with wave.open(path, "rb") as w:
        n, ch, sw, sr = w.getnframes(), w.getnchannels(), w.getsampwidth(), w.getframerate()
        raw = w.readframes(n)
    print(f"wav: {n} frames, {ch}ch, {sw * 8}bit, {sr} Hz, {n / sr:.1f} s  (numpy: {np is not None})")

    if sw != 2:
        print("error: only 16-bit PCM is supported")
        return 1

    limit = min(n, int(seconds * sr))
    if np is not None:
        a = np.frombuffer(raw, dtype="<i2")[: limit * ch]
        mono = a[0::ch] if ch > 1 else a
        mono = mono.astype(np.float64)
    else:
        import struct

        vals = struct.unpack("<%dh" % (len(raw) // 2), raw)
        mono = [float(v) for v in (vals[0::ch] if ch > 1 else vals)[:limit]]

    win = sr // 4  # 0.25 s
    print(f"{'t':>6} {'rms':>9} {'diff_rms':>9} {'bright':>8}")
    if np is not None:
        for start in range(0, len(mono) - win, win):
            seg = mono[start : start + win]
            rms = float(np.sqrt(np.mean(seg * seg)))
            d = np.diff(seg)
            drms = float(np.sqrt(np.mean(d * d)))
            print(f"{(start + win / 2) / sr:6.2f} {rms:9.1f} {drms:9.1f} {drms / rms if rms > 0 else 0:8.4f}")
    else:
        for start in range(0, len(mono) - win, win):
            seg = mono[start : start + win]
            s = d = 0.0
            p = seg[0]
            for v in seg:
                s += v * v
                dv = v - p
                d += dv * dv
                p = v
            rms = (s / len(seg)) ** 0.5
            drms = (d / len(seg)) ** 0.5
            print(f"{(start + win / 2) / sr:6.2f} {rms:9.1f} {drms:9.1f} {drms / rms if rms > 0 else 0:8.4f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
