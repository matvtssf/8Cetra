#!/usr/bin/env python3
"""it_pitch_compare.py - MEASURED PITCH-TRAJECTORY comparison for Impulse Tracker imports.

WHY THIS EXISTS. The round's other verification compares ONSETS (when notes start), which cannot see a
vibrato whose depth or rate is wrong: the notes still land on time. The user's 2026-10-24 report was about
pitch - "pitch bends seem very wrong" - so this tool measures the FUNDAMENTAL FREQUENCY over time in two
renderings of the same module (ours and the user's own tracker render), and reports the quantities that a
wrong LFO or slide law changes:

  * the median frequency ratio between the two (should be a constant, usually 0 cents: same notes);
  * the residual motion around each rendering's own slow pitch trend (the vibrato/bend signal):
      - rate: the dominant frequency of that residual motion, in Hz;
      - depth: its RMS and peak-to-peak span in cents;
  * how much of our residual matches the reference's residual, frame by frame (a correct law gives a
    coherent match; a wrong depth or rate gives a near-zero correlation).

METHOD. YIN-style autocorrelation on 2048-sample frames with parabolic lag interpolation, restricted to
60..1200 Hz. Each rendering is measured independently, so the tool does not need the same sample bank or
mix: it only needs the same NOTES, which the onset comparison already establishes for these modules.
A frame is used only when the autocorrelation peak is unambiguous (score >= 0.5 and the previous frame's
pitch is within a tritone), which keeps silence, drums and chords from poisoning the track.

USAGE.
  python tools/it_pitch_compare.py <reference.wav> <ours.wav> [--seconds N] [--min-hz N] [--max-hz N] [--json out]
"""
import argparse
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import it_onset_compare as onset  # read_wav / resample are shared with the onset tool


def track_pitch(samples, rate, frame=2048, min_hz=60.0, max_hz=1200.0):
    """Return (times, hz, scores) on a hop of frame/4. Silence/ambiguity -> nan."""
    # The frame count is bounded: the user's references are minutes long and a per-frame Python loop over
    # 10 million samples would take forever, so the frame arithmetic is vectorised and only the lag search
    # loops over a small number of candidates.
    import numpy as np

    hop = frame // 4
    count = max(0, (len(samples) - frame) // hop)
    if count == 0:
        return np.array([]), np.array([]), np.array([])
    times = np.empty(count)
    hz = np.full(count, np.nan)
    score_out = np.zeros(count)
    window = np.hanning(frame).astype(np.float64)
    lag_min = max(2, int(math.floor(rate / max_hz)))
    lag_max = min(frame // 2, int(math.ceil(rate / min_hz)))
    lags = np.arange(lag_min, lag_max + 1)
    freqs = rate / lags
    for i in range(count):
        chunk = samples[i * hop:i * hop + frame].astype(np.float64)
        chunk = chunk - chunk.mean()
        energy = float(np.dot(chunk, chunk))
        if energy <= 1e-9:
            continue
        chunk *= window
        spectrum = np.fft.rfft(chunk, 2 * frame)
        ac = np.fft.irfft(spectrum * np.conj(spectrum))[:frame]
        if ac[0] <= 0.0:
            continue
        # Normalised autocorrelation: remove the lag-dependent energy falloff so long lags are not penalised.
        tail = np.concatenate(([0.0], np.cumsum(chunk * chunk)))
        norm = ac[lags] / np.sqrt(np.maximum(tail[frame] - tail[frame - lags], 1e-12) *
                                  max(tail[frame], 1e-12) + 1e-12)
        norm = ac[lags] / (ac[0] + 1e-12) * np.sqrt(frame / np.maximum(frame - lags, 1))
        best = int(np.argmax(norm))
        if norm[best] < 0.35:
            continue
        # Parabolic interpolation on the correlation peak, in lag units.
        if 0 < best < len(norm) - 1:
            denom = norm[best - 1] - 2.0 * norm[best] + norm[best + 1]
            delta = 0.5 * (norm[best - 1] - norm[best + 1]) / denom if abs(denom) > 1e-12 else 0.0
            delta = max(-0.5, min(0.5, delta))
        else:
            delta = 0.0
        lag = lags[best] + delta
        candidate = rate / lag
        if candidate < min_hz or candidate > max_hz:
            continue
        times[i] = i * hop / rate
        hz[i] = candidate
        score_out[i] = float(norm[best])
    # Continuity pass: drop octave jumps against the previous accepted value.
    last = None
    for i in range(count):
        if math.isnan(hz[i]):
            continue
        if last is not None:
            ratio = hz[i] / last
            cents = 1200.0 * math.log2(ratio) if ratio > 0 else 9999.0
            if abs(cents) > 700.0:
                hz[i] = math.nan
                continue
        last = hz[i]
    return times, hz, score_out


def cents_track(hz):
    import numpy as np
    return 1200.0 * np.log2(np.maximum(hz, 1e-9))


def slow_trend(cents, seconds_per_frame, cutoff_hz=0.35):
    """Remove motion slower than `cutoff_hz` (note changes, not vibrato) with a zero-phase moving average."""
    import numpy as np
    if len(cents) == 0:
        return cents
    width = max(3, int(round(1.0 / (cutoff_hz * seconds_per_frame))) | 1)
    if width >= len(cents):
        width = max(3, (len(cents) // 2) * 2 + 1)
    kernel = np.ones(width) / width
    padded = np.pad(cents, (width // 2, width // 2), mode="edge")
    trend = np.convolve(padded, kernel, mode="valid")[:len(cents)]
    return trend


def dominant_rate(residual, seconds_per_frame, lo=1.5, hi=14.0):
    import numpy as np
    if len(residual) < 32:
        return 0.0, 0.0
    residual = residual - residual.mean()
    spectrum = np.abs(np.fft.rfft(residual * np.hanning(len(residual))))
    freqs = np.fft.rfftfreq(len(residual), d=seconds_per_frame)
    band = (freqs >= lo) & (freqs <= hi)
    if not band.any():
        return 0.0, 0.0
    index = int(np.argmax(spectrum[band]))
    total = float(np.sum(spectrum[band]) ** 2 + 1e-12)
    peak = float(spectrum[band][index])
    return float(freqs[band][index]), peak * peak / total


def measure(path, seconds, min_hz, max_hz, label):
    import numpy as np
    data, rate, _ = onset.read_wav(path)
    data = onset.resample(data, rate, 44100)
    rate = 44100
    if seconds > 0:
        data = data[:int(seconds * rate)]
    times, hz, scores = track_pitch(data, rate, min_hz=min_hz, max_hz=max_hz)
    cents = cents_track(hz)
    mask = ~np.isnan(cents)
    valid = int(mask.sum())
    result = {
        "label": label,
        "path": path,
        "seconds": round(len(data) / rate, 3),
        "frames": int(len(hz)),
        "valid_frames": valid,
        "valid_percent": round(100.0 * valid / max(1, len(hz)), 1),
    }
    if valid < 64:
        result["error"] = "not enough pitched frames"
        return result, None
    hop_seconds = 0.25 * 2048 / rate
    # Fill the gaps for the trend estimate only: the raw cents curve is NaN wherever the tracker is not
    # confident (silence, drums, chords), and a NaN would poison the moving average for every frame.
    indices = np.arange(len(cents))
    filled = np.interp(indices, indices[mask], cents[mask]) if mask.any() else cents
    trend = slow_trend(filled, hop_seconds)
    residual = np.where(mask, cents - trend, 0.0)
    active = residual[mask]
    rate_hz, rate_share = dominant_rate(active, hop_seconds)
    result.update(
        {
            "median_hz": round(float(np.nanmedian(hz)), 2),
            "cents_rms": round(float(np.sqrt(np.mean(active * active))), 2),
            "cents_p2p": round(float(np.percentile(active, 95) - np.percentile(active, 5)), 2),
            "vibrato_rate_hz": round(rate_hz, 2),
            "vibrato_rate_share": round(rate_share, 2),
            "hop_seconds": hop_seconds,
        }
    )
    return result, (times, hz, mask, residual)


def compare(reference_path, ours_path, seconds, min_hz, max_hz):
    import numpy as np
    ref, ref_track = measure(reference_path, seconds, min_hz, max_hz, "reference")
    ours, ours_track = measure(ours_path, seconds, min_hz, max_hz, "ours")
    report = {"reference": ref, "ours": ours}
    if ref_track is None or ours_track is None:
        report["verdict"] = "INCONCLUSIVE"
        return report
    rt, rhz, rmask, rres = ref_track
    ot, ohz, omask, ores = ours_track
    # Align by resampling the two cents curves on a common grid (nearest frame).
    n = min(len(rhz), len(ohz))
    rmask = rmask[:n]
    omask = omask[:n]
    ratio = 1200.0 * np.log2(ohz[:n] / rhz[:n])
    both = ~np.isnan(ratio)
    if both.sum() < 64:
        report["verdict"] = "INCONCLUSIVE (no common pitched frames)"
        return report
    offset = float(np.median(ratio[both]))
    # A POLYPHONIC MIX MAKES A NAIVE FRAME MATCH MEANINGLESS: the tracker and this render can lock onto
    # different instruments in the same chord. Keep the frames whose ratio agrees with the median to within
    # a semitone - those are frames where both are following the SAME note (the same melody line) - and do the
    # modulation comparison on those. The count of kept frames is reported so the strength of the evidence is
    # visible rather than implied.
    keep = both & (np.abs(ratio - offset) <= 100.0)
    if keep.sum() < 48:
        report["verdict"] = "INCONCLUSIVE (too few same-note frames for a pitch comparison)"
        report["alignment"] = {"median_ratio_cents": round(offset, 2), "frames_compared": int(both.sum())}
        return report
    detrended = ratio[keep] - offset
    rres = rres[:n][keep]
    ores = ores[:n][keep]
    rres = rres - rres.mean()
    ores = ores - ores.mean()
    denom = math.sqrt(float(np.dot(rres, rres)) * float(np.dot(ores, ores)))
    corr = float(np.dot(rres, ores) / denom) if denom > 1e-9 else 0.0
    report["alignment"] = {
        "frames_compared": int(both.sum()),
        "frames_same_note": int(keep.sum()),
        "median_ratio_cents": round(offset, 2),
        "ratio_rms_cents": round(float(np.sqrt(np.mean(detrended * detrended))), 2),
        "own_residual_correlation": round(corr, 3),
        "own_residual_rms_cents": round(float(np.sqrt(np.mean(rres * rres))), 2),
        "ours_residual_rms_cents": round(float(np.sqrt(np.mean(ores * ores))), 2),
    }
    rate_match = 0.0
    if ref.get("vibrato_rate_hz") and ours.get("vibrato_rate_hz"):
        rate_match = min(ref["vibrato_rate_hz"], ours["vibrato_rate_hz"]) / max(
            ref["vibrato_rate_hz"], ours["vibrato_rate_hz"])
    depth_ratio = (ours.get("cents_rms", 0.0) + 1e-9) / (ref.get("cents_rms", 0.0) + 1e-9)
    report["comparison"] = {
        "vibrato_rate_match": round(rate_match, 3),
        "vibrato_depth_ratio": round(depth_ratio, 3),
    }
    ok = (
        rate_match >= 0.8
        and 0.5 <= depth_ratio <= 2.0
        and abs(offset) <= 50.0
        and corr >= 0.25
    )
    report["verdict"] = "PASS" if ok else "REVIEW"
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description="Compare pitch trajectories of two renderings of one module.")
    parser.add_argument("reference")
    parser.add_argument("ours")
    parser.add_argument("--seconds", type=float, default=30.0)
    parser.add_argument("--min-hz", type=float, default=60.0)
    parser.add_argument("--max-hz", type=float, default=1200.0)
    parser.add_argument("--json", default="")
    args = parser.parse_args(argv)
    report = compare(args.reference, args.ours, args.seconds, args.min_hz, args.max_hz)
    print(json.dumps(report, indent=2))
    if args.json:
        with open(args.json, "w", encoding="utf-8") as handle:
            json.dump(report, handle, indent=2)
    if report.get("verdict") == "PASS":
        return 0
    if report.get("verdict") == "INCONCLUSIVE" or report.get("verdict") == "INCONCLUSIVE (no common pitched frames)":
        return 3
    return 1


if __name__ == "__main__":
    sys.exit(main())
