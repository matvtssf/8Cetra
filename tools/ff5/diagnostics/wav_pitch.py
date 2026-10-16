"""scratch/lead/wav_pitch.py -- what pitch does OUR render actually play, note by note?

WHY IT EXISTS. `akseq_render` returns a windowed zero-crossing estimate, and docs/22 §3.1.1 already records
that estimator failing to see an octave change. "The notes go to another pitch" is a claim about the RENDER,
so the render needs its own measurement, finer than 250 ms windows: a short-window autocorrelation over the
WAV, plus the pitch trajectory inside each note so a GLIDE is visible as a slope rather than as one number.

USAGE:
    python scratch/lead/wav_pitch.py track <file.wav> [--hop 0.01] [--window 0.04]
    python scratch/lead/wav_pitch.py segments <file.wav>
"""
from __future__ import annotations

import argparse
import sys
import wave

import numpy as np


def read_wav(path: str) -> tuple[np.ndarray, int]:
    with wave.open(path, "rb") as w:
        frames = w.getnframes()
        channels = w.getnchannels()
        width = w.getsampwidth()
        rate = w.getframerate()
        raw = w.readframes(frames)
    if width != 2:
        raise SystemExit(f"only 16-bit PCM is supported, {path} has {width * 8}-bit")
    data = np.frombuffer(raw, dtype="<i2").astype(np.float64)
    if channels > 1:
        data = data.reshape(-1, channels).mean(axis=1)
    return data, rate


def pitch_track(data: np.ndarray, rate: int, window: float, hop: float,
                low: float = 40.0, high: float = 3000.0) -> list[tuple[float, float, float]]:
    """(seconds, hz, confidence) per hop, by autocorrelation over a Hann-windowed slice."""
    win = max(64, int(window * rate))
    step = max(1, int(hop * rate))
    lo_lag = int(rate / high)
    hi_lag = int(rate / low)
    hann = np.hanning(win)
    out: list[tuple[float, float, float]] = []
    for start in range(0, len(data) - win, step):
        chunk = data[start:start + win]
        chunk = (chunk - chunk.mean()) * hann
        energy = float(np.dot(chunk, chunk))
        if energy < 1e4:                      # silence: nothing to estimate
            out.append((start / rate, 0.0, 0.0))
            continue
        corr = np.correlate(chunk, chunk, mode="full")[win - 1:]
        corr /= corr[0] if corr[0] != 0 else 1.0
        if hi_lag >= len(corr):
            out.append((start / rate, 0.0, 0.0))
            continue
        band = corr[lo_lag:hi_lag]
        if band.size == 0:
            out.append((start / rate, 0.0, 0.0))
            continue
        lag = int(np.argmax(band)) + lo_lag
        # PARABOLIC REFINEMENT, so a glide's slope is not quantised to the lag grid.
        if 0 < lag < len(corr) - 1:
            a, b, c = corr[lag - 1], corr[lag], corr[lag + 1]
            denom = a - 2 * b + c
            if denom != 0:
                lag = lag + 0.5 * (a - c) / denom
        out.append((start / rate, rate / lag if lag > 0 else 0.0, float(corr[int(round(lag))])))
    return out


def hz_to_note(hz: float) -> str:
    if hz <= 0:
        return "-"
    n = 69 + 12 * np.log2(hz / 440.0)
    names = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
    nearest = int(round(n))
    return f"{names[nearest % 12]}{nearest // 12 - 1}({n:+.2f})"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["track", "segments"])
    ap.add_argument("path")
    ap.add_argument("--window", type=float, default=0.04)
    ap.add_argument("--hop", type=float, default=0.01)
    ap.add_argument("--from", dest="t0", type=float, default=0.0)
    ap.add_argument("--to", dest="t1", type=float, default=1e9)
    a = ap.parse_args()

    data, rate = read_wav(a.path)
    track = pitch_track(data, rate, a.window, a.hop)
    if a.mode == "track":
        for seconds, hz, conf in track:
            if seconds < a.t0 or seconds > a.t1:
                continue
            print(f"{seconds:8.3f}  {hz:9.2f} Hz  conf={conf:.2f}  {hz_to_note(hz)}")
        return 0

    # `segments`: group consecutive hops with a stable pitch into notes, and report any segment whose pitch
    # MOVES by more than a quarter tone -- that is what "the note goes to another pitch" would look like.
    seg_start = None
    last_hz = 0.0
    for seconds, hz, conf in track + [(1e9, 0.0, 0.0)]:
        steady = hz > 0 and conf > 0.5 and (last_hz == 0 or abs(12 * np.log2(hz / last_hz)) < 0.5)
        if not steady:
            if seg_start is not None:
                end = seconds
                print(f"{seg_start:8.3f}..{end:8.3f}  {last_hz:8.2f} Hz  {hz_to_note(last_hz)}")
                seg_start = None
            last_hz = hz
            continue
        if seg_start is None:
            seg_start = seconds
        last_hz = hz
    return 0


if __name__ == "__main__":
    sys.exit(main())
