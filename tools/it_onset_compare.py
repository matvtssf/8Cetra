#!/usr/bin/env python3
"""Compare the onset timing of 8Cetra's Impulse Tracker import render against a reference render.

WHY THIS EXISTS. There is no Impulse Tracker player on this machine to listen against, and the user
accepted that limit ("we don't have an impulse tracker MCP tester app so it's fine we'll just do what we
can for now"). But the user's own music drive holds reference `.wav` renders beside many `.it` files
(`I:\\music work`), so the ONE property a headless check can settle is TIMING: are the notes at the right
wall-clock instants, at the right tempo, with the right row/pattern walk? Timbre cannot match (this build
plays the module through the PlayStation SPU with the samples transcoded to PSX ADPCM, while the reference
is a tracker/OpenMPT render of the original PCM), so this tool compares ONSET TIMES, not waveforms.

METHOD. Both files are mixed to mono and resampled to a common rate (linear interpolation; this is a
timing probe, not an audio-quality measurement). The onset-strength envelope is the positive difference of
short-window log energy at a 5 ms hop. The two envelopes are cross-correlated over the first N seconds to
find the global lag, then aligned onset peaks are matched within a tolerance window. The report is:

  * the global lag (should be 0 ms: both renders start at t=0);
  * the number of onsets found in each render;
  * the fraction of reference onsets matched to ours within `--tolerance` ms, and the median absolute
    error over the matches.

A large non-zero lag or a low match fraction means the import's timing law, the order/row walk or the loop
handling is wrong — exactly the failure classes docs/140 §2 is responsible for.

USAGE

  python tools/it_onset_compare.py <reference.wav> <ours.wav> [--seconds 30] [--tolerance-ms 40]

Exit codes: 0 (match fraction beats the bar), 1 (below the bar), 2 (usage/read error), 3 (skipped: WAV
format unsupported). The bar is deliberately a printout AND an exit code: `--min-match 0.8` by default,
because an onset miss is a real defect while a few milliseconds of lag is not.
"""

import argparse
import sys
import wave

import numpy as np


def read_wav(path):
    """Return (samples float32 mono in [-1,1], sample rate, error).

    Reads 16-bit PCM and WAVE_FORMAT_EXTENSIBLE (which the user's own renders use: the stdlib `wave` module
    says `unknown format: 3` about them), plus 24-bit PCM and 32-bit float, which OpenMPT/Reaper exports can
    produce. The stdlib module cannot read the extensible tag, so the chunks are walked by hand."""
    with open(path, "rb") as handle:
        blob = handle.read()
    if len(blob) < 12 or blob[0:4] != b"RIFF" or blob[8:12] != b"WAVE":
        return None, 0, "not a RIFF/WAVE file"
    position = 12
    format_tag = 0
    channels = 0
    rate = 0
    bits = 0
    data = b""
    while position + 8 <= len(blob):
        chunk_id = blob[position:position + 4]
        chunk_size = int.from_bytes(blob[position + 4:position + 8], "little")
        body = blob[position + 8:position + 8 + chunk_size]
        position += 8 + chunk_size + (chunk_size & 1)
        if chunk_id == b"fmt ":
            if len(body) < 16:
                return None, 0, "short fmt chunk"
            format_tag = int.from_bytes(body[0:2], "little")
            channels = int.from_bytes(body[2:4], "little")
            rate = int.from_bytes(body[4:8], "little")
            bits = int.from_bytes(body[14:16], "little")
            if format_tag == 0xFFFE and len(body) >= 26:
                # WAVE_FORMAT_EXTENSIBLE: the real format is the first two bytes of the SubFormat GUID.
                format_tag = int.from_bytes(body[24:26], "little")
        elif chunk_id == b"data":
            data = body
    if channels <= 0 or rate <= 0 or not data:
        return None, rate, "missing fmt/data chunk"
    if format_tag == 1 and bits == 16:
        samples = np.frombuffer(data, dtype="<i2").astype(np.float32) / 32768.0
    elif format_tag == 1 and bits == 24:
        raw = np.frombuffer(data, dtype=np.uint8).reshape(-1, 3).astype(np.int32)
        value = raw[:, 0] | (raw[:, 1] << 8) | (raw[:, 2] << 16)
        value = np.where(value & 0x800000, value - 0x1000000, value)
        samples = (value.astype(np.float32) / 8388608.0)
    elif format_tag == 1 and bits == 8:
        samples = (np.frombuffer(data, dtype=np.uint8).astype(np.float32) - 128.0) / 128.0
    elif format_tag == 3 and bits == 32:
        samples = np.frombuffer(data, dtype="<f4").astype(np.float32)
    else:
        return None, rate, f"unsupported format tag {format_tag} / {bits} bits"
    if channels > 1:
        samples = samples.reshape(-1, channels).mean(axis=1)
    return samples, rate, ""


def resample(data, rate_in, rate_out):
    if rate_in == rate_out or data.size == 0:
        return data
    duration = data.size / float(rate_in)
    out_count = int(round(duration * rate_out))
    x_in = np.arange(data.size, dtype=np.float64) / float(rate_in)
    x_out = np.arange(out_count, dtype=np.float64) / float(rate_out)
    return np.interp(x_out, x_in, data).astype(np.float32)


HOP_SECONDS = 0.005


def onset_envelope(data, rate):
    """Positive log-energy difference per hop: the standard cheap onset detector. Returns onset strength
    and hop times."""
    hop = max(1, int(round(rate * HOP_SECONDS)))
    if data.size < hop * 4:
        return np.zeros(0, dtype=np.float32), np.zeros(0, dtype=np.float64)
    count = data.size // hop
    frames = data[: count * hop].reshape(count, hop)
    energy = np.sqrt(np.mean(frames.astype(np.float64) ** 2, axis=1)) + 1e-6
    log_energy = np.log(energy)
    diff = np.diff(log_energy, prepend=log_energy[0])
    strength = np.maximum(diff, 0.0).astype(np.float32)
    times = np.arange(count, dtype=np.float64) * HOP_SECONDS
    return strength, times


def pick_onsets(strength, times, min_separation_s=0.03):
    """Local maxima above a relative threshold, at least `min_separation_s` apart. The threshold is a
    fraction of the envelope's 98th percentile, so a quiet render and a loud one behave alike."""
    if strength.size == 0:
        return np.zeros(0, dtype=np.float64)
    threshold = float(np.percentile(strength, 98)) * 0.15
    if threshold <= 0.0:
        return np.zeros(0, dtype=np.float64)
    candidates = np.where(strength >= threshold)[0]
    selected = []
    for index in candidates:
        if not selected or (times[index] - times[selected[-1]]) >= min_separation_s:
            selected.append(int(index))
        elif strength[index] > strength[selected[-1]]:
            selected[-1] = int(index)
    return times[np.array(selected, dtype=np.int64)] if selected else np.zeros(0, dtype=np.float64)


def best_lag(ref_strength, our_strength, max_lag_s=2.0):
    """Lag of `our` relative to `ref` that maximises the normalised cross-correlation, in seconds."""
    if ref_strength.size == 0 or our_strength.size == 0:
        return 0.0
    n = min(ref_strength.size, our_strength.size)
    a = ref_strength[:n] - ref_strength[:n].mean()
    b = our_strength[:n] - our_strength[:n].mean()
    max_shift = int(round(max_lag_s / HOP_SECONDS))
    best = (0.0, -2.0)
    for shift in range(-max_shift, max_shift + 1):
        if shift >= 0:
            aa = a[shift:]
            bb = b[: b.size - shift]
        else:
            aa = a[: a.size + shift]
            bb = b[-shift:]
        if aa.size < 10:
            continue
        denom = float(np.linalg.norm(aa) * np.linalg.norm(bb))
        if denom <= 0.0:
            continue
        score = float(np.dot(aa, bb) / denom)
        if score > best[1]:
            best = (shift * HOP_SECONDS, score)
    return best[0]


def main(argv):
    parser = argparse.ArgumentParser(description="Onset-timing comparison for the Impulse Tracker import")
    parser.add_argument("reference", help="the user's reference render (.wav, 16-bit PCM)")
    parser.add_argument("ours", help="8Cetra's render of the imported module (ittool --render)")
    parser.add_argument("--seconds", type=float, default=30.0, help="compare this many seconds from t=0")
    parser.add_argument("--tolerance-ms", type=float, default=40.0, help="onset match window")
    parser.add_argument("--min-match", type=float, default=0.8, help="required matched fraction")
    args = parser.parse_args(argv)

    ref, ref_rate, error = read_wav(args.reference)
    if ref is None:
        print(f"SKIP: reference: {error}")
        return 3
    ours, our_rate, error = read_wav(args.ours)
    if ours is None:
        print(f"SKIP: ours: {error}")
        return 3

    rate = 44100
    ref = resample(ref, ref_rate, rate)
    ours = resample(ours, our_rate, rate)
    limit = int(round(args.seconds * rate))
    ref = ref[:limit]
    ours = ours[:limit]
    if ref.size == 0 or ours.size == 0:
        print("SKIP: an input is empty")
        return 3

    ref_strength, ref_times = onset_envelope(ref, rate)
    our_strength, our_times = onset_envelope(ours, rate)
    lag = best_lag(ref_strength, our_strength)
    ref_onsets = pick_onsets(ref_strength, ref_times)
    our_onsets = pick_onsets(our_strength, our_times) + lag

    tolerance = args.tolerance_ms / 1000.0
    matched = 0
    errors_ms = []
    if ref_onsets.size and our_onsets.size:
        our_sorted = np.sort(our_onsets)
        for onset in ref_onsets:
            index = int(np.searchsorted(our_sorted, onset))
            best = None
            for candidate in (index - 1, index):
                if 0 <= candidate < our_sorted.size:
                    delta = abs(float(our_sorted[candidate]) - float(onset))
                    if best is None or delta < best:
                        best = delta
            if best is not None and best <= tolerance:
                matched += 1
                errors_ms.append(best * 1000.0)
    match_fraction = matched / float(ref_onsets.size) if ref_onsets.size else 0.0
    median_error = float(np.median(errors_ms)) if errors_ms else float("nan")

    print(f"reference  {args.reference}")
    print(f"           {ref.size / rate:.3f} s compared, {ref_onsets.size} onsets")
    print(f"ours       {args.ours}")
    print(f"           {ours.size / rate:.3f} s compared, {our_onsets.size} onsets (before lag)")
    print(f"global lag {lag * 1000.0:+.1f} ms")
    print(f"matched    {matched}/{ref_onsets.size} = {match_fraction * 100.0:.1f}% "
          f"within {args.tolerance_ms:.0f} ms, median error {median_error:.1f} ms")
    ok = match_fraction >= args.min_match and abs(lag) <= 0.1
    print("RESULT: " + ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
