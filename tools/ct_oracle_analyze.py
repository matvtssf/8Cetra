#!/usr/bin/env python3
"""ct_oracle_analyze.py - turn ct_dsp_trace.py JSONL traces into the measurements the CT round needs.

WHY THIS EXISTS
    A trace is 1,200 rows of raw S-DSP registers. The questions ("does the pan oscillate about centre,
    is it a target-seeking ramp, or a one-shot mirrored jump"; "which voice's pitch follows which under
    PMON"; "what envelope does the hardware actually run"; "what is the trumpet row's cents error";
    "does the flute's loop wrap click") are answered by reductions over that trace, and a reduction
    written once and reviewed beats a scratch one-off per question (AGENTS.md section 6b).

SUBCOMMANDS (each writes a plot-ready CSV and prints the numbers)
    pan      per-voice pan trajectory around every pan gesture: LFO about centre vs ramp vs jump, rate,
             depth, form, onset/offset (handoff section 4)
    pmon     PMON bits over time, keyed voices in order, modulator/modulatee pairing, modulatee pitch
             trajectory in Hz per frame (section 8)
    adsr     at every key-on: SRCN/ADSR1/ADSR2/GAIN plus the ENVX trajectory to key-off and silence,
             and the release behaviour the DSP actually applies (section 5)

The trumpet pitch and flute seam measurements (section 7) need the SNAPSHOT's BRR payload, DIR loop word and
tuning word rather than the register trace alone, so they live in `scratch/ct/instrument_pitch_probe.py`
(scratch analysis; the promoted product tool of this round is `tools/ct_dsp_trace.py`).

USAGE
    python tools/ct_oracle_analyze.py pan --trace "scratch/ct/traces/201_Ruined_World.jsonl" \
        --csv scratch/ct/pan_201.csv
    python tools/ct_oracle_analyze.py pan --trace A.jsonl --trace B.jsonl --csv scratch/ct/pan_all.csv

The CSV columns are documented in each subcommand's output header and in docs/94's measurement section.
Scratch reports: scratch/ct/pan_report.md, pm_report.md, adsr_envx.md, trumpet_pitch.md, flute_seam.md.
"""
import argparse
import json
import math
import os
import statistics
import sys

FRAME_HZ = 60.0988  # SNES NTSC frame rate; every timestamp in a trace is an emulated frame
NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]

# S-DSP register offsets used by the analyses (Core/SNES/DSP/DspTypes.h in the trusted fork).
VOLL, VOLR, P_L, P_H, SRCN, ADSR1, ADSR2, GAIN, ENVX = 0, 1, 2, 3, 4, 5, 6, 7, 8


class Trace:
    """One ct_dsp_trace.py JSONL file: header, per-frame samples, kon_event stream, meta."""

    def __init__(self, path):
        self.path = path
        self.header = None
        self.meta = None
        self.rows = []
        self.kon_events = []
        with open(path, encoding="utf-8") as handle:
            for line in handle:
                line = line.strip()
                if not line:
                    continue
                item = json.loads(line)
                if "kind" in item:
                    self.header = item
                elif "meta" in item:
                    self.meta = item["meta"]
                elif "kon_event" in item:
                    self.kon_events.append(item["kon_event"])
                elif "voice" in item:
                    self.rows.append(item)
        self.frames = [row["frame"] for row in self.rows]
        self.aram_labels = [spot["label"] for spot in (self.header or {}).get("aram_spots", [])]

    @property
    def name(self):
        return os.path.splitext(os.path.basename(self.path))[0]

    def voice_series(self, voice, field):
        return [row["voice"][voice][field] for row in self.rows]

    def global_series(self, field):
        return [row["global"][field] for row in self.rows]

    def pitch(self, voice):
        return [row["voice"][voice]["p_l"] | ((row["voice"][voice]["p_h"] & 0x3F) << 8)
                for row in self.rows]

    def aram(self, label, row):
        index = self.aram_labels.index(label)
        return bytes.fromhex(row["aram"][index])

    def aram_series(self, label):
        index = self.aram_labels.index(label)
        return [bytes.fromhex(row["aram"][index]) for row in self.rows]


def write_csv(path, header, rows):
    directory = os.path.dirname(os.path.abspath(path))
    if directory:
        os.makedirs(directory, exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(",".join(header) + "\n")
        for row in rows:
            handle.write(",".join(str(value) for value in row) + "\n")
    print("csv: %s (%d row(s))" % (path, len(rows)))


def pitch_hz(pitch_register):
    """The sample rate the S-DSP fetches a BRR sample at, for a pitch register value.

    PITCH is a playback-rate multiplier: 0x1000 (4096) is unity, and the sample leaves the DAC at
    32000 * pitch / 4096 Hz. The frequency of the note depends on the sample's own cycle length, so this
    is a playback rate, not a note - the analyses say so and compare ratios of it."""
    return 32000.0 * pitch_register / 4096.0


def cents(ratio):
    if ratio <= 0:
        return float("nan")
    return 1200.0 * math.log2(ratio)


# --------------------------------------------------------------------------------------------------
# PAN (handoff section 4)
# --------------------------------------------------------------------------------------------------
def pan_legs(trace, voice, max_gap=2, min_step=1):
    """Split a voice's pan trajectory into legs: runs of pan movement in ONE direction.

    pan = VOLR - VOLL (positive = right). A pan gesture changes L and R in OPPOSITE directions; a volume
    change moves both the same way and leaves pan unchanged, so this decomposition isolates pan from
    volume. A leg ends when the direction reverses or the pan stops changing for more than `max_gap`
    frames."""
    left = trace.voice_series(voice, "voll")
    right = trace.voice_series(voice, "volr")
    pan = [right[index] - left[index] for index in range(len(trace.rows))]
    legs = []
    current = None
    last_change = None
    for index in range(1, len(pan)):
        delta = pan[index] - pan[index - 1]
        if delta == 0:
            if current is not None and last_change is not None and \
                    trace.frames[index] - last_change > max_gap:
                legs.append(current)
                current = None
            continue
        if abs(delta) < min_step and delta == 0:
            continue
        direction = 1 if delta > 0 else -1
        if current is not None and direction != current["direction"]:
            legs.append(current)
            current = None
        if current is None:
            current = {"direction": direction, "frame_first": trace.frames[index - 1],
                       "frame_last": trace.frames[index], "pan_first": pan[index - 1],
                       "pan_last": pan[index], "steps": [abs(delta)], "changes": 1,
                       "l_last": left[index], "r_last": right[index]}
        else:
            current["frame_last"] = trace.frames[index]
            current["pan_last"] = pan[index]
            current["steps"].append(abs(delta))
            current["changes"] += 1
            current["l_last"] = left[index]
            current["r_last"] = right[index]
        last_change = trace.frames[index]
    if current is not None:
        legs.append(current)
    for leg in legs:
        leg["duration_frames"] = max(1, leg["frame_last"] - leg["frame_first"] + 1)
        leg["extent"] = leg["pan_last"] - leg["pan_first"]
        leg["step_median"] = statistics.median(leg["steps"])
        leg["step_min"] = min(leg["steps"])
        leg["step_max"] = max(leg["steps"])
    return legs, pan


def pan_gestures(trace, min_depth=8, max_merge_gap=10):
    """Group legs into gestures and classify each: triangle oscillation, ramp, jump, square.

    The measured cases this must separate (all of them are real possibilities for `$CD`/`$CE`):
      * triangle - legs alternate direction with similar amplitude, repeating: the pan LFO reading;
      * ramp     - one leg that reaches a target and stops (the old 'one-way slide' reading);
      * jump     - a single large change with no ramp (the 'mirrored jump' reading);
      * square   - only two pan positions observed, alternating.

    Small anti-phase wiggles (depth < `min_depth` VOL units) are NOT reported as gestures: they are the
    one-unit quantisation of a pan/volume law, not a pan gesture, and reporting them would bury the real
    ones. Their count is returned so the report can say they were seen and dismissed."""
    gestures = []
    dismissed = 0
    for voice in range(8):
        raw_legs, pan = pan_legs(trace, voice)
        if not raw_legs:
            continue
        # First merge legs the same direction that were split by a short pause (a pan law can quantise
        # consecutive updates to the same pan value, producing a 0-delta gap inside one leg).
        legs = []
        for leg in raw_legs:
            if legs and leg["direction"] == legs[-1]["direction"] and \
                    leg["frame_first"] - legs[-1]["frame_last"] <= max_merge_gap:
                previous = legs[-1]
                previous["frame_last"] = leg["frame_last"]
                previous["pan_last"] = leg["pan_last"]
                previous["steps"].extend(leg["steps"])
                previous["changes"] += leg["changes"]
                previous["duration_frames"] = max(1, previous["frame_last"] -
                                                  previous["frame_first"] + 1)
                previous["extent"] = previous["pan_last"] - previous["pan_first"]
                previous["step_median"] = statistics.median(previous["steps"])
            else:
                legs.append(leg)
        group = [legs[0]]
        for leg in legs[1:]:
            previous = group[-1]
            gap = leg["frame_first"] - previous["frame_last"]
            if leg["direction"] != previous["direction"] and gap <= max_merge_gap:
                group.append(leg)
            else:
                gesture = _summarize_pan_gesture(trace, voice, group, pan)
                if gesture["depth_units"] >= min_depth:
                    gestures.append(gesture)
                else:
                    dismissed += 1
                group = [leg]
        gesture = _summarize_pan_gesture(trace, voice, group, pan)
        if gesture["depth_units"] >= min_depth:
            gestures.append(gesture)
        else:
            dismissed += 1
    return gestures, dismissed


def _summarize_pan_gesture(trace, voice, legs, pan):
    frames = [leg["frame_first"] for leg in legs] + [legs[-1]["frame_last"]]
    frame_first = min(frames)
    frame_last = max(frames)
    extents = [abs(leg["extent"]) for leg in legs]
    span = frame_last - frame_first + 1
    reversals = len(legs) - 1
    steps = [step for leg in legs for step in leg["steps"]]
    segment = pan[frame_first - trace.frames[0]:frame_last - trace.frames[0] + 1]
    depth = (max(segment) - min(segment)) if segment else 0
    if len(legs) == 1 and legs[0]["changes"] == 1 and abs(legs[0]["extent"]) >= 6:
        form = "jump"
    elif reversals >= 2:
        form = "triangle" if len(legs) >= 3 else "reversal"
    elif len(legs) == 1:
        form = "ramp"
    else:
        form = "ramp"
    if len(legs) >= 2:
        periods = []
        for index in range(2, len(legs)):
            periods.append(legs[index]["frame_first"] - legs[index - 2]["frame_first"])
        period = statistics.median(periods) if periods else 2 * span / max(1, len(legs))
    else:
        period = span
    half = statistics.median([leg["duration_frames"] for leg in legs]) if legs else span
    return {
        "voice": voice,
        "form": form,
        "frame_first": frame_first,
        "frame_last": frame_last,
        "duration_frames": span,
        "legs": len(legs),
        "reversals": reversals,
        "period_frames": round(period, 2),
        "half_period_frames": round(half, 2),
        "rate_hz": round(FRAME_HZ / period, 3) if period else 0.0,
        "depth_units": depth,
        "step_median": round(statistics.median(steps), 2) if steps else 0,
        "extent_median": round(statistics.median(extents), 2) if extents else 0,
        "active_from_first_sample": frame_first <= trace.frames[0] + 1,
        "active_to_last_sample": frame_last >= trace.frames[-1] - 1,
    }


def pan_cell_context(trace):
    """The CT driver's own pan/LFO scratch cells, when the trace recorded the direct page.

    docs/50 section 4's handler writes a countdown to `$F700+x` and a step to `$F701+x`; the shared LFO
    routine uses `$9B/$9C` in CT (FF6's `$98/$99`, measured by scratch/ct/ct_lfo_probe3.py) and the
    current pan value is `$A5` in CT (FF6's `$A2`). Reporting these next to the DSP pan series is what
    identifies the driver-side source of a measured pan LFO."""
    if "0000" not in trace.aram_labels:
        return None
    dp = trace.aram_series("0000")
    if len(dp[0]) < 0xA6:
        return None
    context = {}
    for name, offset in (("lfo_phase_9B", 0x9B), ("lfo_step_9C", 0x9C),
                         ("current_pan_A5", 0xA5), ("pmon_shadow_89", 0x89),
                         ("noise_shadow_88", 0x88)):
        values = [page[offset] for page in dp]
        context[name] = {"min": min(values), "max": max(values),
                         "distinct": len(set(values)), "first": values[0], "last": values[-1]}
    f700 = None
    if "F700" in trace.aram_labels:
        pages = trace.aram_series("F700")
        f700 = {"distinct_windows": len({page for page in pages}), "size": len(pages[0])}
    context["F700_window"] = f700
    return context


def cmd_pan(args):
    header = ["trace", "voice", "form", "frame_first", "frame_last", "duration_frames",
              "legs", "reversals", "period_frames", "half_period_frames", "rate_hz", "depth_units",
              "step_median", "extent_median", "active_from_first_sample", "active_to_last_sample"]
    rows = []
    for path in args.trace:
        trace = Trace(path)
        if trace.meta is None:
            print("pan: SKIP %s (no meta line; incomplete trace)" % path, file=sys.stderr)
            continue
        print("=" * 100)
        print("trace: %s" % path)
        print("  mode=%s samples=%d frames %s..%s missing=%d identity_dir=%s payloads=%d/%d" %
              (trace.meta["mode"], trace.meta["samples"], trace.meta["frame_first"],
               trace.meta["frame_last"], trace.meta["missing_frames"],
               trace.meta["identity_at_connect"]["directory_matches"],
               trace.meta["identity_at_connect"]["payload_slots_matching"],
               trace.meta["identity_at_connect"]["payload_slots_checked"]))
        gestures, dismissed = pan_gestures(trace)
        if not gestures:
            print("  NO pan gesture found: no voice moved L and R in opposite directions by "
                  ">= %d units." % 8)
        else:
            gestures.sort(key=lambda gesture: (-gesture["depth_units"], gesture["voice"]))
            for gesture in gestures:
                print("  v%d %-9s frames %d..%d (%d f) legs %d reversals %d period %.1f f = "
                      "%.3f Hz depth %d step %s extent %s%s%s" %
                      (gesture["voice"], gesture["form"], gesture["frame_first"],
                       gesture["frame_last"], gesture["duration_frames"], gesture["legs"],
                       gesture["reversals"], gesture["period_frames"], gesture["rate_hz"],
                       gesture["depth_units"], gesture["step_median"],
                       gesture["extent_median"],
                       " (already active at first sample)" if gesture["active_from_first_sample"] else "",
                       " (still active at last sample)" if gesture["active_to_last_sample"] else ""))
                rows.append([trace.name] + [gesture[key] for key in header[1:]])
            for voice in range(8):
                if not any(gesture["voice"] == voice for gesture in gestures):
                    continue
                series = [row["voice"][voice]["volr"] - row["voice"][voice]["voll"]
                          for row in trace.rows]
                distinct = len(set(series))
                print("  v%d pan series distinct values %d, range %d..%d" %
                      (voice, distinct, min(series), max(series)))
        print("  small anti-phase wiggles dismissed (depth < 8 units): %d gesture group(s)" % dismissed)
        context = pan_cell_context(trace)
        if context:
            print("  driver cells: " + ", ".join(
                "%s %d..%d" % (name, data["min"], data["max"])
                for name, data in context.items()
                if isinstance(data, dict) and "min" in data))
        if args.csv:
            write_csv(args.csv, header, rows)
        if args.timeseries_csv:
            ts_header = ["trace", "voice", "frame", "voll", "volr", "pan"]
            ts_rows = []
            for row in trace.rows:
                for voice in range(8):
                    left = row["voice"][voice]["voll"]
                    right = row["voice"][voice]["volr"]
                    ts_rows.append([trace.name, voice, row["frame"], left, right, right - left])
            write_csv(args.timeseries_csv + ("." + trace.name if len(args.trace) > 1 else ""),
                      ts_header, ts_rows)
    return 0


# --------------------------------------------------------------------------------------------------
# PMON (handoff section 8)
# --------------------------------------------------------------------------------------------------
def pmon_pairs(mask):
    """S-DSP PMON law: bit v set means voice v is pitch-modulated by voice v-1 (voice 0 cannot be a
    modulatee). Returns [(modulator, modulatee)]."""
    return [(voice - 1, voice) for voice in range(1, 8) if mask & (1 << voice)]


def pitch_series(trace, voice):
    return trace.pitch(voice)


def pitch_note_segments(pitches, jump_fraction=0.06):
    """Split a pitch series into segments separated by LARGE jumps (note changes / portamento resets).

    A carrier under PMON is ALSO carrying the song's own notes and software vibrato, so the whole-window
    pitch range mixes an octave of notes with a few cents of modulation. Splitting at jumps larger than
    `jump_fraction` of the current value keeps the two apart: within a segment the motion is the
    modulation/vibrato; the jumps are notes."""
    if not pitches:
        return []
    segments = [[pitches[0]]]
    for index in range(1, len(pitches)):
        reference = max(1, pitches[index - 1])
        if abs(pitches[index] - pitches[index - 1]) > jump_fraction * reference:
            segments.append([pitches[index]])
        else:
            segments[-1].append(pitches[index])
    return segments


def pitch_modulation_stats(pitches, frames):
    """Characterise a pitch-register series: change count, step sizes, reversal rate, cents depth.

    The S-DSP pitch register is a playback-rate multiplier (0x1000 = unity; fetch rate =
    32000 * P / 4096 Hz). A carrier under HARDWARE PMON keeps its register constant - the modulation is
    applied inside the voice - so a register that alternates every frame is the DRIVER writing software
    pitch motion on top, and the report separates the two."""
    deltas = [pitches[index] - pitches[index - 1] for index in range(1, len(pitches))]
    changed = [delta for delta in deltas if delta != 0]
    reversals = sum(1 for a, b in zip(changed, changed[1:]) if (a > 0) != (b > 0))
    median_pitch = statistics.median(pitches) if pitches else 0
    cents_depth = 0.0
    if median_pitch:
        cents_depth = 1200.0 * math.log2(max(pitches) / min(pitches)) if min(pitches) > 0 else 0.0
    span = max(1, frames[-1] - frames[0] + 1) if frames else 1
    segments = [segment for segment in pitch_note_segments(pitches) if len(segment) >= 8]
    segment_depths = []
    for segment in segments:
        if min(segment) > 0:
            segment_depths.append(1200.0 * math.log2(max(segment) / min(segment)))
    return {
        "median_pitch": median_pitch,
        "median_fetch_hz": round(pitch_hz(median_pitch), 1),
        "min_pitch": min(pitches) if pitches else 0,
        "max_pitch": max(pitches) if pitches else 0,
        "changed_frames": len(changed),
        "span_frames": span,
        "step_median": round(statistics.median([abs(delta) for delta in changed]), 2)
        if changed else 0,
        "reversal_rate_hz": round(reversals / 2.0 / (span / FRAME_HZ), 3),
        "cents_depth": round(cents_depth, 2),
        "period_frames": round(2.0 * span / reversals, 2) if reversals else 0.0,
        "note_segments": len(segments),
        "segment_median_cents_depth": round(statistics.median(segment_depths), 2)
        if segment_depths else 0.0,
        "segment_max_cents_depth": round(max(segment_depths), 2) if segment_depths else 0.0,
    }


def cmd_pmon(args):
    for path in args.trace:
        trace = Trace(path)
        if trace.meta is None:
            print("pmon: SKIP %s (no meta line; incomplete trace)" % path, file=sys.stderr)
            continue
        print("=" * 100)
        print("trace: %s" % path)
        print("  frames %s..%s samples=%d missing=%d identity_dir=%s payloads=%d/%d" %
              (trace.meta["frame_first"], trace.meta["frame_last"], trace.meta["samples"],
               trace.meta["missing_frames"], trace.meta["identity_at_connect"]["directory_matches"],
               trace.meta["identity_at_connect"]["payload_slots_matching"],
               trace.meta["identity_at_connect"]["payload_slots_checked"]))
        frames = trace.frames
        pmon = trace.global_series("pmon")
        non = trace.global_series("non")
        shadow = None
        if "0000" in trace.aram_labels and len(trace.aram_series("0000")[0]) > 0x89:
            shadow = [page[0x89] for page in trace.aram_series("0000")]

        print("  PMON transitions (frame: PMON bits -> S-DSP pairs (modulatee <- modulator)):")
        last = None
        for index, value in enumerate(pmon):
            if value == last:
                continue
            pairs = pmon_pairs(value)
            print("    frame %4d  PMON %3d %-10s pairs %s%s" %
                  (frames[index], value, bin(value), pairs,
                   ("  shadow $89=%d %s" % (shadow[index], bin(shadow[index]))) if shadow else ""))
            last = value

        # key-on order: kon_event masks (poll resolution) plus the first ENVX>0 frame per voice
        print("  key-on events (kon_event channel, poll resolution; KON bits = voices keyed):")
        for event in trace.kon_events:
            if event["frame"] < frames[0] or not event["kon"]:
                continue
            keyed = [voice for voice in range(8) if event["kon"] & (1 << voice)]
            print("    frame %4d  KON %-10s voices %s" %
                  (event["frame"], bin(event["kon"]), keyed))
        print("  voice state:")
        for voice in range(8):
            envx = trace.voice_series(voice, "envx")
            first = next((frames[index] for index, value in enumerate(envx) if value), None)
            last = next((frames[index] for index in range(len(envx) - 1, -1, -1)
                         if envx[index]), None)
            srcn = sorted(set(trace.voice_series(voice, "srcn")))
            print("    v%d first envx %s last envx %s SRCN %s" % (voice, first, last, srcn))

        # Which voices are carriers / modulators while PMON is nonzero?
        active = [index for index, value in enumerate(pmon) if value]
        if not active:
            print("  PMON is 0 for the whole trace: no pitch modulation in this window.")
            continue
        span_first = frames[active[0]]
        span_last = frames[active[-1]]
        mask_values = sorted(set(pmon[index] for index in active))
        print("  PMON active frames %d..%d; distinct masks %s" %
              (span_first, span_last, [bin(value) for value in mask_values]))
        pairs_seen = sorted({pair for value in mask_values for pair in pmon_pairs(value)})
        print("  pairing law measured: %s  (modulatee <- modulator; S-DSP: voice v is modulated by "
              "v-1, so an ODD bit is a carrier and the EVEN voice below it the modulator)" % pairs_seen)
        rows = []
        for modulator, modulatee in pairs_seen:
            mod_pitches = pitch_series(trace, modulator)
            car_pitches = pitch_series(trace, modulatee)
            lo = active[0]
            hi = active[-1]
            mod_stats = pitch_modulation_stats(mod_pitches[lo:hi + 1], frames[lo:hi + 1])
            car_stats = pitch_modulation_stats(car_pitches[lo:hi + 1], frames[lo:hi + 1])
            mod_envx = trace.voice_series(modulator, "envx")[lo:hi + 1]
            car_envx = trace.voice_series(modulatee, "envx")[lo:hi + 1]
            print("    pair v%d <- v%d: modulator SRCN %s ENVX %d..%d pitch %d..%d (median %.1f Hz "
                  "fetch); carrier SRCN %s ENVX %d..%d pitch %d..%d (%.1f..%.1f Hz fetch); "
                  "carrier register changed %d of %d frames, step median %s, reverses %.2f Hz "
                  "(period %.1f f), register depth %.2f cents; within-note segments %d, median "
                  "segment depth %.2f cents (the modulation/vibrato part)" %
                  (modulatee, modulator, sorted(set(trace.voice_series(modulator, "srcn"))),
                   min(mod_envx), max(mod_envx), mod_stats["min_pitch"], mod_stats["max_pitch"],
                   mod_stats["median_fetch_hz"],
                   sorted(set(trace.voice_series(modulatee, "srcn"))), min(car_envx), max(car_envx),
                   car_stats["min_pitch"], car_stats["max_pitch"],
                   round(pitch_hz(car_stats["min_pitch"]), 1),
                   round(pitch_hz(car_stats["max_pitch"]), 1),
                   car_stats["changed_frames"], car_stats["span_frames"],
                   car_stats["step_median"], car_stats["reversal_rate_hz"],
                   car_stats["period_frames"], car_stats["cents_depth"],
                   car_stats["note_segments"], car_stats["segment_median_cents_depth"]))
            rows.append({"trace": trace.name, "frame_first": span_first, "frame_last": span_last,
                         "pmon_masks": "/".join(bin(value) for value in mask_values),
                         "modulator": modulator, "modulatee": modulatee,
                         "mod_srcn": sorted(set(trace.voice_series(modulator, "srcn"))),
                         "car_srcn": sorted(set(trace.voice_series(modulatee, "srcn"))),
                         "car_changed_frames": car_stats["changed_frames"],
                         "car_step_median": car_stats["step_median"],
                         "car_reversal_rate_hz": car_stats["reversal_rate_hz"],
                         "car_period_frames": car_stats["period_frames"],
                         "car_cents_depth": car_stats["cents_depth"],
                         "car_note_segments": car_stats["note_segments"],
                         "car_segment_median_cents": car_stats["segment_median_cents_depth"],
                         "car_fetch_hz_median": car_stats["median_fetch_hz"]})
        if args.csv:
            header = ["trace", "frame_first", "frame_last", "pmon_masks", "modulator", "modulatee",
                      "mod_srcn", "car_srcn", "car_changed_frames", "car_step_median",
                      "car_reversal_rate_hz", "car_period_frames", "car_cents_depth",
                      "car_note_segments", "car_segment_median_cents", "car_fetch_hz_median"]
            write_csv(args.csv, header, [[row[key] for key in header] for row in rows])
        if args.trajectory_csv:
            header = ["trace", "frame", "voice", "role", "pitch_register", "fetch_hz"]
            rows_out = []
            for modulator, modulatee in pairs_seen:
                for frame_index in range(active[0], active[-1] + 1):
                    frame = frames[frame_index]
                    rows_out.append([trace.name, frame, modulator, "modulator",
                                     pitch_series(trace, modulator)[frame_index],
                                     round(pitch_hz(pitch_series(trace, modulator)[frame_index]), 2)])
                    rows_out.append([trace.name, frame, modulatee, "modulatee",
                                     pitch_series(trace, modulatee)[frame_index],
                                     round(pitch_hz(pitch_series(trace, modulatee)[frame_index]), 2)])
            write_csv(args.trajectory_csv, header, rows_out)
    return 0


# --------------------------------------------------------------------------------------------------
# ADSR / ENVX (handoff section 5)
# --------------------------------------------------------------------------------------------------
# The S-DSP envelope, from the quoted anomie notes in the trusted fork (`Core/SNES/DSP/DspVoice.cpp`):
#   attack : E += 32 (AR != 15) at rate ((AR<<1)|1); AR == 15 -> E += 1024 every sample
#   decay  : E -= ((E-1)>>8)+1 at rate ((ADSR1>>3)&0x0E)|0x10, until E>>8 == SL
#   sustain: E -= ((E-1)>>8)+1 at rate SR (= ADSR2 & 0x1F; SR 0 = rate 0 = effectively frozen)
#   release: "the counter rate R = 31 (adjust every sample), and the adjustment is E -= 8"
#            -- RELEASE OVERRIDES ALL OTHER SETTINGS, so in ADSR mode VxGAIN is NOT a release rate.
# ENVX (the readable byte) = E >> 4, E in 0..0x7FF.
ENVX_FULL = 0x7FF >> 4
RELEASE_ENV_PER_SAMPLE = 8
SPC_SAMPLES_PER_FRAME = 32000.0 / FRAME_HZ
# The rate table is `Dsp::CheckCounter`'s `rates[]`: an envelope update happens once every rates[rate]
# S-DSP samples.
RATES = [0xFFFF, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
         64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1]


def decode_adsr(adsr1, adsr2, gain):
    """The SNES ADSR1/ADSR2 fields and the GAIN mode, in the hardware's own bit layout."""
    return {
        "adsr_mode": bool(adsr1 & 0x80),
        "ar": adsr1 & 0x0F,
        "dr": (adsr1 >> 4) & 0x07,
        "sl": (adsr2 >> 5) & 0x07,
        "sr": adsr2 & 0x1F,
        "gain": gain,
        "gain_release_index": gain & 0x1F,
        "gain_mode": ("direct" if not (adsr1 & 0x80) and not (gain & 0x80)
                      else "gain" if not (adsr1 & 0x80) else "adsr-overrides-gain"),
    }


def predict_attack_frames(ar):
    """Attack duration in emulated frames from the hardware law, for the ADSR registers' AR nibble."""
    if ar == 0x0F:
        return round((ENVX_FULL * 16.0) / 1024.0 / SPC_SAMPLES_PER_FRAME, 2)
    rate = (ar << 1) | 0x01
    updates = (ENVX_FULL * 16.0) / 32.0
    samples = updates * RATES[rate]
    return round(samples / SPC_SAMPLES_PER_FRAME, 2)


def predict_decay_frames(dr, sl):
    """Decay duration in frames (E from full to E>>8 == SL); exponential, so integrate the decrement."""
    rate = ((dr << 1) & 0x0E) | 0x10
    period = RATES[rate]
    env = ENVX_FULL * 16
    target = sl << 8
    updates = 0
    while env > target and updates < 100000:
        env -= ((env - 1) >> 8) + 1
        updates += 1
    return round(updates * period / SPC_SAMPLES_PER_FRAME, 2)


def predict_sustain_seconds(sr):
    """Sustain-phase decay to zero at rate SR (SR 0 = rate 0 = effectively frozen)."""
    if sr == 0:
        return None
    return round((ENVX_FULL * 16.0) / max(1, ENVX_FULL * 16.0 / 128.0) * RATES[sr] /
                 SPC_SAMPLES_PER_FRAME / 60.0, 2)


def slot_table_pair(spc_path, slot):
    """The CT driver's per-slot ADSR pair at ARAM $1F80 (recon: song programs are slot 32+)."""
    try:
        with open(spc_path, "rb") as handle:
            data = handle.read()
        aram = data[0x100:0x10100]
        offset = 0x1F80 + 2 * slot
        return [aram[offset], aram[offset + 1]]
    except (OSError, IndexError):
        return None


def detect_note_episodes(trace, voice, min_rise=2, max_silence=2):
    """Find note episodes for one voice from ENVX, independent of the sampled KON bit.

    docs/48 section 2c: KON is a sampled boolean and cannot be trusted for timing. ENVX is the envelope
    level itself, so a RISE is an attack and a fall to 0 is silence. Consecutive rising frames are one
    attack (its first frame is the note onset); the episode runs until ENVX has been 0 for `max_silence`
    frames. A large upward jump after a fall is a re-key and starts a new episode. The KON events are
    attached afterwards for cross-reference, never used as the primary detector."""
    envx = trace.voice_series(voice, "envx")
    frames = trace.frames
    episodes = []
    index = 1
    while index < len(envx):
        previous = envx[index - 1]
        current = envx[index]
        onset = None
        if previous == 0 and current > 0:
            onset = index
        elif current > previous + min_rise and previous > 0 and envx[index - 1] < 100:
            onset = index
        if onset is None:
            index += 1
            continue
        end = index
        silent = 0
        while end + 1 < len(envx):
            end += 1
            if envx[end] == 0:
                silent += 1
                if silent >= max_silence:
                    break
            else:
                silent = 0
        episodes.append({"onset_index": onset, "end_index": end})
        index = end + 1
    return episodes


def envx_trajectory(trace, voice, onset, end):
    return [trace.voice_series(voice, "envx")[index] for index in range(onset, end + 1)]


def cmd_adsr(args):
    notes_header = ["trace", "voice", "onset_frame", "end_frame", "srcn", "adsr1", "adsr2", "gain",
                    "adsr_mode", "ar", "dr", "sl", "sr", "slot_pair", "slot_pair_matches",
                    "attack_frames", "attack_frames_predicted", "peak_envx", "sustain_level_envx",
                    "sustain_median_envx", "release_frames", "release_slope_envx_per_frame",
                    "kon_event"]
    note_rows = []
    for path in args.trace:
        trace = Trace(path)
        if trace.meta is None:
            print("adsr: SKIP %s (no meta line)" % path, file=sys.stderr)
            continue
        spc_path = trace.meta["spc"]
        print("=" * 100)
        print("trace: %s" % path)
        print("  frames %s..%s samples=%d identity payloads=%d/%d; snapshot DSP ADSR1/2 at capture: %s" %
              (trace.meta["frame_first"], trace.meta["frame_last"], trace.meta["samples"],
               trace.meta["identity_at_connect"]["payload_slots_matching"],
               trace.meta["identity_at_connect"]["payload_slots_checked"],
               _snapshot_adsr(trace)))
        release_durations = []
        attack_observations = []
        mid_note = 0
        pairs_observed = set()
        slot_pair_matches = 0
        slot_pair_checked = 0
        kon_matched = 0
        trajectory_rows = []
        for voice in range(8):
            for episode in detect_note_episodes(trace, voice):
                onset = episode["onset_index"]
                end = episode["end_index"]
                row = trace.rows[onset]
                registers = row["voice"][voice]
                adsr1, adsr2, gain = registers["adsr1"], registers["adsr2"], registers["gain"]
                values = decode_adsr(adsr1, adsr2, gain)
                slot = registers["srcn"]
                pair = slot_table_pair(spc_path, slot)
                pair_matches = bool(pair) and pair[0] == adsr1 and pair[1] == adsr2
                if pair:
                    slot_pair_checked += 1
                    slot_pair_matches += int(pair_matches)
                pairs_observed.add((slot, adsr1, adsr2, gain))
                trajectory = envx_trajectory(trace, voice, onset, end)
                peak = max(trajectory)
                peak_index = trajectory.index(peak)
                attack_frames = peak_index + 1
                predicted = predict_attack_frames(values["ar"])
                first_sample = onset == 0
                mid_note_episode = first_sample or (predicted <= 0.5 and attack_frames > 3)
                if mid_note_episode:
                    mid_note += 1
                else:
                    attack_observations.append((attack_frames, predicted, values["ar"]))
                last_nonzero = max((i for i, value in enumerate(trajectory) if value), default=0)
                release_frames = len(trajectory) - last_nonzero - 1
                if release_frames > 0 and not mid_note_episode:
                    release_durations.append(release_frames)
                kon_event = next((event for event in trace.kon_events
                                  if event["kon"] & (1 << voice) and
                                  abs(event["frame"] - trace.frames[onset]) <= 2), None)
                if kon_event:
                    kon_matched += 1
                if not args.quiet:
                    print("  v%d onset %4d end %4d SRCN %3d ADSR1 %02X ADSR2 %02X GAIN %02X -> "
                          "AR %d DR %d SL %d SR %d | slot-pair %s %s | attack %d f (predicted %.1f) "
                          "peak %d, release to 0 in %d f%s" %
                          (voice, trace.frames[onset], trace.frames[end], slot, adsr1, adsr2, gain,
                           values["ar"], values["dr"], values["sl"], values["sr"],
                           ("%02X/%02X" % tuple(pair)) if pair else "n/a",
                           "MATCH" if pair_matches else "differs",
                           attack_frames, predicted, peak, release_frames,
                           "  [mid-note: onset at first sample or AR=15]" if mid_note_episode else ""))
                note_rows.append([trace.name, voice, trace.frames[onset], trace.frames[end], slot,
                                  adsr1, adsr2, gain, int(values["adsr_mode"]), values["ar"],
                                  values["dr"], values["sl"], values["sr"],
                                  ("%02X%02X" % tuple(pair)) if pair else "",
                                  int(pair_matches), attack_frames, predicted, peak,
                                  values["sl"] * 16,
                                  statistics.median(trajectory[peak_index:]) if trajectory else 0,
                                  release_frames, int(mid_note_episode),
                                  kon_event["frame"] if kon_event else ""])
        # ---- per-song summary -------------------------------------------------------------------
        print("  note-on register tuples (SRCN/ADSR1/ADSR2/GAIN, GAIN is written once and inert): %s" %
              sorted(("%d/%02X/%02X/%02X" % pair) for pair in pairs_observed))
        print("  snapshots' per-slot ADSR pair ($1F80): %d of %d notes use the slot's pair exactly "
              "(the rest are overridden by explicit $DD/$DE/$DF/$E0 commands)" %
              (slot_pair_matches, slot_pair_checked))
        if attack_observations:
            observed = [item[0] for item in attack_observations]
            predicted = [item[1] for item in attack_observations]
            errors = [abs(a - b) for a, b in zip(observed, predicted)]
            ok = sum(1 for a, b in zip(observed, predicted) if abs(a - b) <= max(1.5, 0.25 * b))
            print("  ATTACK: %d note(s), observed median %.1f frames (min %d max %d), hardware-law "
                  "prediction median %.2f frames; %d of %d within 25%%/1.5 frames, median |error| "
                  "%.2f frames" %
                  (len(observed), statistics.median(observed), min(observed), max(observed),
                   statistics.median(predicted), ok, len(observed), statistics.median(errors)))
        if release_durations:
            print("  RELEASE: %d note(s) reached silence, median %d frame(s), max %d frame(s). The "
                  "S-DSP release is fixed: E -= 8 EVERY SAMPLE (rate 31, overrides ADSR2/GAIN), i.e. "
                  "%.2f frames from full scale - so a release is not resolvable per frame and GAIN is "
                  "NOT the release rate in ADSR mode." %
                  (len(release_durations), statistics.median(release_durations),
                   max(release_durations), (ENVX_FULL * 16.0 / RELEASE_ENV_PER_SAMPLE) /
                   SPC_SAMPLES_PER_FRAME))
        if mid_note:
            print("  mid-note windows excluded from the attack/release stats: %d (onset at the first "
                  "sample or AR=15)" % mid_note)
        print("  KON event cross-reference within +-2 frames of a detected onset: %d" % kon_matched)
        # does the first trace sample's ADSR match the .spc file's register file?
        header_dsp = bytes.fromhex(trace.header.get("dsp_at_connect_hex", "")) \
            if trace.header and trace.header.get("dsp_at_connect_hex") else b""
        if header_dsp:
            first = trace.rows[0]["voice"]
            matches = sum(1 for voice in range(8)
                          if first[voice]["adsr1"] == header_dsp[voice * 0x10 + 5] and
                          first[voice]["adsr2"] == header_dsp[voice * 0x10 + 6])
            print("  live ADSR1/2 at the first recorded frame vs the emulator register file at connect: "
                  "%d/8 voices equal" % matches)
    if args.csv:
        write_csv(args.csv, notes_header, note_rows)
    if args.trajectory_csv:
        header = ["trace", "voice", "frame", "envx", "adsr1", "adsr2", "gain", "srcn"]
        rows_out = []
        for path in args.trace:
            trace = Trace(path)
            if trace.meta is None:
                continue
            for voice in range(8):
                for episode in detect_note_episodes(trace, voice):
                    onset, end = episode["onset_index"], episode["end_index"]
                    for index in range(onset, end + 1):
                        registers = trace.rows[index]["voice"][voice]
                        rows_out.append([trace.name, voice, trace.frames[index],
                                         registers["envx"], registers["adsr1"], registers["adsr2"],
                                         registers["gain"], registers["srcn"]])
        write_csv(args.trajectory_csv, header, rows_out)
    return 0


def _snapshot_adsr(trace):
    """The SNAPSHOT's own DSP register file's ADSR1/ADSR2 bytes per voice (read from the .spc file).

    This is the "does the snapshot's live ADSR match what the hardware then plays" reference: the .spc
    file holds the DSP registers at capture time, and the trace's first samples hold what the emulator's
    restored DSP actually has."""
    spc_path = trace.meta.get("spc") if trace.meta else None
    if not spc_path:
        return "n/a"
    try:
        with open(spc_path, "rb") as handle:
            data = handle.read()
        dsp = data[0x10100:0x10180]
        return " ".join("%02X/%02X" % (dsp[voice * 0x10 + 5], dsp[voice * 0x10 + 6])
                        for voice in range(8))
    except (OSError, IndexError):
        return "n/a"


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    pan = sub.add_parser("pan", help="classify every per-voice pan gesture")
    pan.add_argument("--trace", action="append", required=True)
    pan.add_argument("--csv", help="gesture table CSV (one row per gesture)")
    pan.add_argument("--timeseries-csv", help="plot-ready per-frame pan CSV (trace, voice, frame, "
                                             "voll, volr, pan)")
    pan.set_defaults(func=cmd_pan)

    pmon = sub.add_parser("pmon", help="PMON bits over time, pairing law, modulatee pitch trajectory")
    pmon.add_argument("--trace", action="append", required=True)
    pmon.add_argument("--csv", help="interval/pairing table CSV")
    pmon.add_argument("--trajectory-csv", help="plot-ready per-frame pitch CSV "
                                               "(trace, frame, voice, role, pitch_register, fetch_hz)")
    pmon.set_defaults(func=cmd_pmon)

    adsr = sub.add_parser("adsr", help="note-on envelope shapes: ADSR/GAIN, ENVX trajectory, release")
    adsr.add_argument("--trace", action="append", required=True)
    adsr.add_argument("--csv", help="one row per detected note: registers, decode, trajectory summary")
    adsr.add_argument("--trajectory-csv", help="plot-ready per-frame ENVX CSV inside each note episode")
    adsr.add_argument("--quiet", action="store_true", help="only the per-song summary lines")
    adsr.set_defaults(func=cmd_adsr)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
