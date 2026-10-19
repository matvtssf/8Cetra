#!/usr/bin/env python3
"""measure_ff7_lfo.py -- turn the tracer's JSONL into the FF7 driver's LFO laws.

Input:  scratch/lfo/ff7_<group>.jsonl + ff7_manifest.json (from make_ff7_lfo_fixture.py)
Output: scratch/lfo/ff7_laws.json + a printed summary.

Method notes
  * Cases are segmented by KEYON register writes (exact key-on sample positions),
    one note per case, in manifest order.
  * Periods come from autocorrelation of a 1 kHz-resampled value series.
  * Depth is peak-to-peak in SPU pitch-register units, converted to cents against
    the case's base register (1200*log2), plus the mean offset from base -- the
    mean is what exposes unipolar-vs-bipolar composition.
  * Form cases also emit the normalized value staircase so the driver's own wave
    table can be compared with core/include/akseq/play/lfo_forms.h entry by entry.

Stdlib only. Exit 0 always: the laws file records what each group could and
could not measure.
"""
from __future__ import annotations

import json
import math
import os
import statistics
import sys

SAMPLE_RATE = 44100
RAMP_SKIP_SECONDS = 0.95      # form 6's ramp is 159 steps ~ 0.65 s; skip past it
RESAMPLE_HZ = 1000


def load_trace(path: str) -> dict:
    pitch: dict[int, list[tuple[int, int]]] = {}
    voll: dict[int, list[tuple[int, int]]] = {}
    volr: dict[int, list[tuple[int, int]]] = {}
    keyons: list[int] = []
    with open(path, encoding="utf-8") as fh:
        for line in fh:
            r = json.loads(line)
            if r.get("k") != "w":
                continue
            reg, voice, pos, val = r.get("reg"), r.get("voice"), r.get("pos"), r.get("val")
            if reg == "PITCH":
                pitch.setdefault(voice, []).append((pos, val))
            elif reg == "VOLL":
                voll.setdefault(voice, []).append((pos, val))
            elif reg == "VOLR":
                volr.setdefault(voice, []).append((pos, val))
            elif reg == "KEYON_LO" and (val or 0) & 1:
                keyons.append(pos)
    # Deduplicate consecutive identical-position keyons (same event written twice).
    dedup: list[int] = []
    for pos in keyons:
        if not dedup or pos - dedup[-1] > 100:
            dedup.append(pos)
    return {"pitch": pitch, "voll": voll, "volr": volr, "keyons": dedup}


def resample(series: list[tuple[int, int]], t0: int, t1: int) -> list[float]:
    """Hold-last-value resample of (pos, val) writes onto a uniform grid."""
    if not series:
        return []
    out = []
    i = 0
    cur = series[0][1]
    for step in range(int((t1 - t0) * RESAMPLE_HZ / SAMPLE_RATE)):
        t = t0 + step * SAMPLE_RATE // RESAMPLE_HZ
        while i < len(series) and series[i][0] <= t:
            cur = series[i][1]
            i += 1
        out.append(float(cur))
    return out


def autocorr_period(xs: list[float], min_s: float, max_s: float) -> tuple[float, float]:
    """First strong autocorrelation peak in [min_s, max_s]; returns (period_s, r)."""
    n = len(xs)
    if n < 100:
        return 0.0, 0.0
    mean = sum(xs) / n
    x = [v - mean for v in xs]
    denom = sum(v * v for v in x)
    if denom <= 0:
        return 0.0, 0.0
    best_r, best_lag = 0.0, 0
    lo, hi = int(min_s * RESAMPLE_HZ), min(int(max_s * RESAMPLE_HZ), n // 2)
    for lag in range(lo, hi):
        s = sum(x[i] * x[i + lag] for i in range(0, n - lag, 2))  # stride 2: speed
        r = (2.0 * s) / denom
        if r > best_r:
            best_r, best_lag = r, lag
        elif best_r > 0.5 and r < best_r * 0.7 and best_lag:
            break  # past the peak
    if best_lag == 0:
        return 0.0, 0.0
    return best_lag / RESAMPLE_HZ, best_r


def cents(a: float, b: float) -> float:
    return 1200.0 * math.log2(a / b)


def active_voice(tr: dict, t0: int, t1: int) -> int:
    """The voice with the most pitch writes in the window."""
    best, best_n = 0, 0
    for v, w in tr["pitch"].items():
        n = sum(1 for pos, _ in w if t0 <= pos < t1)
        if n > best_n:
            best, best_n = v, n
    return best if best_n else 0


def vibrato_case(tr: dict, t0: int, t1: int, skip_s: float = RAMP_SKIP_SECONDS) -> dict:
    v = active_voice(tr, t0, t1)
    w = [(pos, val) for pos, val in tr["pitch"].get(v, []) if t0 <= pos < t1]
    if len(w) < 8:
        return {"voice": v, "writes": len(w), "measurable": False}
    base = w[0][1]
    t_start = t0 + int(skip_s * SAMPLE_RATE)
    steady = [(pos, val) for pos, val in w if pos >= t_start]
    if len(steady) < 6:
        steady = w[min(4, len(w) - 1):]
    vals = [val for _, val in steady]
    rs = resample(w, t0, t1)
    period, r = autocorr_period(rs, 0.05, 3.0)
    vmin, vmax = min(vals), max(vals)
    p_p_units = vmax - vmin
    mid = (vmax + vmin) / 2
    return {
        "voice": v, "writes": len(w), "measurable": True,
        "base": base,
        "period_s": round(period, 4), "r": round(r, 3),
        "rate_hz": round(1.0 / period, 4) if period else None,
        "pp_units": p_p_units,
        "pp_cents": round(cents(vmax, vmin), 3) if vmin else None,
        "mean_offset_units": round(statistics.mean(vals) - base, 2),
        "mid_offset_units": round(mid - base, 2),
        "min": vmin, "max": vmax,
        "cadence_ms": round(SAMPLE_RATE * statistics.median(
            [b[0] - a[0] for a, b in zip(w, w[1:]) if b[0] > a[0]]) / SAMPLE_RATE, 3)
        if len(w) > 2 else None,
    }


def first_deviation(tr: dict, t0: int, t1: int) -> dict:
    """Delay law: time from key-on to the first pitch value that differs from base."""
    v = active_voice(tr, t0, t1)
    w = [(pos, val) for pos, val in tr["pitch"].get(v, []) if t0 <= pos < t1]
    if not w:
        return {"deviation_s": None, "writes": 0}
    base = w[0][1]
    for pos, val in w:
        if val != base:
            return {"deviation_s": round((pos - t0) / SAMPLE_RATE, 4),
                    "base": base, "writes": len(w)}
    return {"deviation_s": None, "base": base, "writes": len(w), "never_deviated": True}


def volume_case(tr: dict, t0: int, t1: int) -> dict:
    v = active_voice(tr, t0, t1)
    w = [(pos, val) for pos, val in tr["voll"].get(v, []) if t0 <= pos < t1]
    if len(w) < 6:
        return {"voice": v, "writes": len(w), "measurable": False}
    t_start = t0 + int(RAMP_SKIP_SECONDS * SAMPLE_RATE)
    steady = [(pos, val) for pos, val in w if pos >= t_start] or w[2:]
    vals = [val for _, val in steady]
    rs = resample(w, t0, t1)
    period, r = autocorr_period(rs, 0.03, 3.0)
    signed = [val & 0x7FFF for val in vals]     # VOL is 15-bit signed-ish; magnitudes
    return {"voice": v, "writes": len(w), "measurable": True,
            "period_s": round(period, 4), "r": round(r, 3),
            "rate_hz": round(1.0 / period, 4) if period else None,
            "min": min(signed), "max": max(signed),
            "raw_min": min(vals), "raw_max": max(vals),
            "cadence_ms": round(SAMPLE_RATE * statistics.median(
                [b[0] - a[0] for a, b in zip(w, w[1:]) if b[0] > a[0]]) / SAMPLE_RATE, 3)
            if len(w) > 2 else None}


def pan_case(tr: dict, t0: int, t1: int) -> dict:
    v = active_voice(tr, t0, t1)
    l = [(pos, val) for pos, val in tr["voll"].get(v, []) if t0 <= pos < t1]
    r = [(pos, val) for pos, val in tr["volr"].get(v, []) if t0 <= pos < t1]
    if len(l) < 6 or len(r) < 6:
        return {"voice": v, "writes_l": len(l), "writes_r": len(r), "measurable": False}
    # Align by position: merge both series into L-R difference samples.
    events = sorted([(pos, "L", val) for pos, val in l] + [(pos, "R", val) for pos, val in r])
    cl, cr = l[0][1], r[0][1]
    diff: list[tuple[int, int]] = []
    for pos, side, val in events:
        if side == "L":
            cl = val
        else:
            cr = val
        diff.append((pos, cl - cr))
    t_start = t0 + int(RAMP_SKIP_SECONDS * SAMPLE_RATE)
    steady = [(pos, d) for pos, d in diff if pos >= t_start] or diff[len(diff) // 3:]
    ds = [d for _, d in steady]
    rs = resample(diff, t0, t1)
    period, rr = autocorr_period(rs, 0.05, 4.0)
    return {"voice": v, "writes_l": len(l), "writes_r": len(r), "measurable": True,
            "period_s": round(period, 4), "r": round(rr, 3),
            "rate_hz": round(1.0 / period, 4) if period else None,
            "min": min(ds), "max": max(ds), "pp": max(ds) - min(ds),
            "cadence_ms": round(SAMPLE_RATE * statistics.median(
                [b[0] - a[0] for a, b in zip(diff, diff[1:]) if b[0] > a[0]]) / SAMPLE_RATE, 3)
            if len(diff) > 2 else None}


def form_pattern(tr: dict, t0: int, t1: int) -> list[int]:
    """The normalized amplitude staircase of one form case, whole note (ramp included)."""
    v = active_voice(tr, t0, t1)
    w = [(pos, val) for pos, val in tr["pitch"].get(v, []) if t0 <= pos < t1]
    if len(w) < 6:
        return []
    base = w[0][1]
    deltas = [val - base for _, val in w]
    step = min((abs(d) for d in deltas if d != 0), default=1)
    if step == 0:
        step = 1
    return [round(d / step) for d in deltas]


def segment(tr: dict, count: int) -> list[tuple[int, int]]:
    """Case windows from key-on positions: [k_i, k_{i+1})."""
    ks = tr["keyons"]
    if len(ks) < count:
        raise SystemExit(f"need {count} key-ons, trace has {len(ks)}")
    bounds = []
    for i in range(count):
        t0 = ks[i]
        t1 = ks[i + 1] if i + 1 < len(ks) else ks[i] + int(6.0 * SAMPLE_RATE)
        bounds.append((t0, t1))
    return bounds


def main() -> int:
    lfo_dir = sys.argv[1] if len(sys.argv) > 1 else "scratch/lfo"
    manifest_path = os.path.join(lfo_dir, "ff7_manifest.json")
    with open(manifest_path, encoding="utf-8") as fh:
        manifest = json.load(fh)

    laws: dict = {"groups": {}}
    for name, group in manifest["groups"].items():
        trace_path = os.path.join(lfo_dir, f"{name}.jsonl")
        if not os.path.exists(trace_path):
            laws["groups"][name] = {"error": "no trace"}
            continue
        tr = load_trace(trace_path)
        cases = group["cases"]
        try:
            bounds = segment(tr, len(cases))
        except SystemExit as e:
            laws["groups"][name] = {"error": str(e)}
            continue
        rows = []
        for (t0, t1), case in zip(bounds, cases):
            kind = case["kind"]
            row = dict(case)
            row["t0"] = t0
            if kind in ("vibrato_rate", "vibrato_form", "vibrato_depth", "vibrato_pitch"):
                row["m"] = vibrato_case(tr, t0, t1)
                if kind == "vibrato_form":
                    row["pattern"] = form_pattern(tr, t0, t1)
            elif kind == "vibrato_delay":
                row["m"] = first_deviation(tr, t0, t1)
            elif kind == "vibrato_shortnotes":
                row["m"] = first_deviation(tr, t0, t1)
            elif kind == "tempo_law":
                row["m"] = vibrato_case(tr, t0, t1)
                row["case_period_s"] = round((t1 - t0) / SAMPLE_RATE, 4)
            elif kind.startswith("tremolo_"):
                row["m"] = volume_case(tr, t0, t1)
            elif kind.startswith("panlfo_"):
                row["m"] = pan_case(tr, t0, t1)
            rows.append(row)
        laws["groups"][name] = {"rows": rows}

    out_path = os.path.join(lfo_dir, "ff7_laws.json")
    with open(out_path, "w", encoding="utf-8") as fh:
        json.dump(laws, fh, indent=1)

    # Printed summary
    for name, group in laws["groups"].items():
        print(f"== {name}")
        for row in group.get("rows", []):
            m = row.get("m", {})
            if row["kind"] in ("vibrato_delay", "vibrato_shortnotes"):
                print(f"  {row['kind']:16s} delay={row.get('delay')} tempo={row.get('tempo')} "
                      f"-> dev {m.get('deviation_s')} s ({m.get('writes')} writes)")
            elif row["kind"] == "tempo_law":
                print(f"  tempo={row.get('tempo'):6d} case={row.get('case_period_s')}s "
                      f"rate_hz={m.get('rate_hz')} pp={m.get('pp_units')}u "
                      f"cadence={m.get('cadence_ms')}ms")
            else:
                print(f"  {row['kind']:16s} " +
                      " ".join(f"{k.split('_')[0]}={v}" for k, v in m.items()
                               if k in ("rate_hz", "pp_units", "pp_cents",
                                        "mean_offset_units", "pp", "min", "max",
                                        "cadence_ms", "r"))
                      + (f"  [{row.get('shape')}]" if "shape" in row else ""))
    print(f"\nwrote {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
