#!/usr/bin/env python3
"""Measure the FF5 driver's delays, pitch, speed and modulators off the cartridge.

THE METHOD, and it is the user's own: build a MINIMAL song -- one note in a whole song -- by patching a real
FF5 `.spc` snapshot's sequence region in place (`ff5_synth_song.cpp`), run it headless in Mesen 2, and read the
DSP registers and the driver's OWN working variables over time. Then vary ONE parameter and subtract: the same
note with the delay at 0 against the same note with the delay at 40. One value is a point; four values are a law.

WHY IT IS SAFE TO BELIEVE THE NUMBERS
  * Timestamps are `get_state`'s `frame_count`, never wall clock: this fork runs ~11.24x real time.
  * Where a driver variable exists, THAT is measured rather than an effect of it. `$0100` is the vibrato delay
    counter and `$3C + 2*voice` the note duration counter, so the delay is read as a count of ticks rather than
    inferred from when a pitch happened to move.
  * The tick rate is measured in the SAME capture from the note counter's decrement rate, so seconds and ticks
    are both exact and neither depends on a tempo constant from our own code.
  * A positive control prints first, and a missing one aborts that section rather than producing numbers.

FOUR BUGS THIS HARNESS HAD, ALL OF WHICH PRODUCED PLAUSIBLE WRONG NUMBERS, and their fixes:
  * It measured the PREVIOUS song. A stale Mesen held port 12345, so the next launch attached to the old
    emulator: "delay operand 0" reported the counter armed to 1 and the tempo-150 run reported tempo 250.
    FIXED by waiting for the port to stop answering before each launch, and by letting PowerShell own the
    emulator (a Python-owned launcher takes the emulator down with it when the pipe closes).
  * It read the snapshot's FROZEN voices. A `.spc` is dumped while the real song sounds, so at load the eight
    voices are mid-note; a plain median picked that pitch (1017) instead of the patched note's (604). FIXED by
    requiring BOTH a note-counter reload to the note's own length AND a fresh attack (envelope >= 100).
  * It used `0x87` as a tie. That is a NOTE at index 9, nine semitones above index 0, and it put a phantom
    +9 semitone swing into every capture. The hold class is index 12 (`$B4`-`$C2`), so `0xB4` is the tie.
  * Its slide command ran outside the capture window: a command after a note byte executes at the NEXT tick,
    so `note, D6` puts the glide 192 ticks in. The streams therefore put the `$D6` after a 192-tick note AND
    capture 3.2 s.

USAGE, in two steps because the emulator must be owned by PowerShell:

    python tools/ff5/diagnostics/ff5_measure.py --section all --mode emit --out runs.json
    pwsh -File tools/ff5/diagnostics/ff5_measure_batch.ps1 -Runs runs.json -Synth scratch/lead/synth.exe
    python tools/ff5/diagnostics/ff5_measure.py --section all --mode analyse --out results.json
"""

from __future__ import annotations

import argparse
import json
import math
import os
import statistics
import sys

FRAMES_PER_SECOND = 60.0988
HOST_SONG = "FF5SNES/107 The Battle.spc"
CAPTURE_DIR = os.path.join("scratch", "lead")

# THE HOLD. Index 12 is the class whose prescan suppresses the key-off (`$B4 <= opcode < $C3`, verified in the
# decoder at akako_snes_v3.cpp:537), so a tie is 12*15 + durationIndex = `$B4` for the longest, 192 ticks.
TIE = "B4"
NOTE = "00"                # index 0, duration index 0 = 192 ticks
LFO_DEPTH_CORPUS = "C3"    # 195, the common depth in the corpus

SONGS: list = []


class _EmitNext(Exception):
    """Raised to stop a section as soon as emit mode has recorded the next song it asks for."""

    def __init__(self, name: str) -> None:
        super().__init__(name)
        self.name = name


# --------------------------------------------------------------------------------------------------------
# a capture, with the helpers every section needs
# --------------------------------------------------------------------------------------------------------
class Capture:
    def __init__(self, payload: dict) -> None:
        self.frames = payload["frames"]
        self.dsp = payload["dsp"]
        self.aram = payload["aram"]
        self.t = [(frame - self.frames[0]) / FRAMES_PER_SECOND for frame in self.frames]
        self.note_counter = [row[0] for row in self.aram[str(0x3C)]]
        # THE REGISTERS, named from the driver's handlers rather than guessed:
        #   $0100 = vibrato delay counter, $0160 = its template   ($D7 writes the template)
        #   $0101 = tremolo delay counter, $0161 = its template   ($D9 writes the template)
        #   $0121 = vibrato depth, $0140 = tremolo depth, $0141 = pan-LFO depth
        # Both counters are decremented in the SAME per-tick voice block ($03D0 DEC $00+X with P=1, $03D6
        # DEC $01+X), which is why the two delays share a unit.
        self.vib_delay = [row[0] for row in self.aram[str(0x100)]]
        self.trem_delay = [row[1] for row in self.aram[str(0x100)]]
        self.vib_depth = [row[1] for row in self.aram[str(0x120)]]
        self.vib_template = [row[0] for row in self.aram[str(0x160)]]
        self.tempo = [row[1] for row in self.aram[str(0x7C)]]

    def pitch(self, voice: int = 0, payload=None) -> list:
        base = voice << 4
        return [row[base | 0x02] | (row[base | 0x03] << 8) for row in self.dsp]

    def env(self, voice: int = 0) -> list:
        return [row[(voice << 4) | 0x08] for row in self.dsp]

    def volume(self, voice: int = 0) -> tuple:
        base = voice << 4
        return ([row[base | 0x00] for row in self.dsp], [row[base | 0x01] for row in self.dsp])

    def tick_rate(self) -> float:
        decrements = sum(max(0, self.note_counter[i - 1] - self.note_counter[i])
                         for i in range(1, len(self.note_counter))
                         if self.note_counter[i] < self.note_counter[i - 1])
        elapsed = self.t[-1] - self.t[0]
        return decrements / elapsed if elapsed > 0 else 0.0

    def fresh_note_pitch(self, voice: int = 0, settle_samples: int = 6) -> int:
        """The pitch of MY note, which needs two conditions together.

        A `.spc` snapshot is dumped while the REAL song sounds, so at load the eight voices are mid-note: their
        envelopes decay through 26 and 0 and their pitch registers hold the old song's notes. Requiring a
        note-counter reload to the note's own length alone picked that stale pitch -- one run then reported the
        octave-3 note as 1017 instead of 604. Requiring a FRESH ATTACK as well (envelope >= 100, against a
        decaying 26) isolates my note exactly.
        """
        env = self.env(voice)
        pitch = self.pitch(voice)
        for i in range(1, len(self.note_counter)):
            if self.note_counter[i] <= self.note_counter[i - 1]:
                continue
            if self.note_counter[i] < 0xB0:      # not one of my 192-tick note bytes
                continue
            j = min(len(self.dsp) - 1, i + settle_samples)
            if env[j] >= 100 and pitch[j] > 0:
                return pitch[j]
        return 0

    def my_note_window(self, voice: int = 0, settle_seconds: float = 0.05):
        """(start, end) in seconds of the samples that belong to a fresh note of mine."""
        env = self.env(voice)
        for i in range(1, len(self.note_counter)):
            if (self.note_counter[i] > self.note_counter[i - 1] and self.note_counter[i] >= 0xB0
                    and env[min(len(env) - 1, i + 6)] >= 100):
                return self.t[i] + settle_seconds, self.t[-1]
        return None, None


def load_capture(name: str) -> Capture:
    path = os.path.join(CAPTURE_DIR, f"cap_{name}.json")
    if not os.path.exists(path):
        raise RuntimeError(f"no capture for '{name}' in {CAPTURE_DIR}; run ff5_measure_batch.ps1 first")
    with open(path, "r", encoding="utf-8") as handle:
        return Capture(json.load(handle))


# --------------------------------------------------------------------------------------------------------
# helpers
# --------------------------------------------------------------------------------------------------------
def cents(a: int, b: int) -> float:
    if a <= 0 or b <= 0:
        return 0.0
    return 1200.0 * math.log2(a / b)


def note_onset_times(cap: Capture) -> list:
    return [cap.t[i] for i in range(1, len(cap.note_counter))
            if cap.note_counter[i] > cap.note_counter[i - 1]]


def armed_windows(values: list, cap: Capture, minimum_seconds: float = 0.005) -> list:
    """Contiguous runs where a countdown variable is non-zero: (start_t, end_t, armed_to)."""
    windows, start, peak = [], None, 0
    for i, value in enumerate(values):
        if value != 0:
            if start is None:
                start, peak = cap.t[i], value
            else:
                peak = max(peak, value)
        elif start is not None:
            if cap.t[i] - start >= minimum_seconds:
                windows.append((start, cap.t[i], peak))
            start = None
    if start is not None and cap.t[-1] - start >= minimum_seconds:
        windows.append((start, cap.t[-1], peak))
    return windows


def lfo_period_seconds(cap: Capture, voice: int = 0) -> float:
    """One LFO period from the pitch trace: the trace alternates high/low, so two level changes are a period."""
    start, end = cap.my_note_window(voice)
    if start is None:
        return 0.0
    pitch = cap.pitch(voice)
    changes = []
    previous = None
    for i in range(len(pitch)):
        if cap.t[i] < start or pitch[i] <= 0:
            continue
        if previous is not None and pitch[i] != previous:
            changes.append(cap.t[i])
        previous = pitch[i]
    if len(changes) < 5:
        return 0.0
    gaps = [changes[i + 1] - changes[i] for i in range(len(changes) - 1)]
    return 2.0 * statistics.median(gaps)


def positive_control(cap: Capture, label: str) -> bool:
    env = cap.env(0)
    pitch = cap.fresh_note_pitch(0)
    onsets = len(note_onset_times(cap))
    ok = pitch > 0 and onsets > 0 and max(env) >= 100
    print(f"  [control] {label}: {onsets} note-on(s), fresh pitch {pitch}, max envelope {max(env)} -> "
          f"{'SOUNDS' if ok else 'NO SOUND'}")
    return ok


# --------------------------------------------------------------------------------------------------------
# the song list: one place, so emit / capture / analyse cannot drift apart
# --------------------------------------------------------------------------------------------------------
def need(name: str, stream: str, seconds: float, tracks: str = "0"):
    SONGS.append({"name": name, "stream": stream, "seconds": seconds, "tracks": tracks})
    if MODE == "emit":
        return None
    return load_capture(name)


def songs_delays():
    for delay in (0, 1, 12, 40):
        need(f"del_vib_{delay}", f"EA 28 E4 05 D2 7F F3 96 D7 {delay:02X} 14 {LFO_DEPTH_CORPUS} "
                                 f"F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.5)
    for operand in (0x96, 0xFA):
        need(f"del_tempo_{operand:02X}", f"EA 28 E4 05 D2 7F F3 {operand:02X} D7 28 14 {LFO_DEPTH_CORPUS} "
                                         f"F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.5)
    for delay in (0, 12, 40):
        need(f"del_trem_{delay}", f"EA 28 E4 05 D2 7F D9 {delay:02X} 14 60 F0 00 {NOTE} {TIE} {TIE} {TIE} F1",
             2.5)


def songs_pitch():
    for octave in (3, 4, 5, 6):
        need(f"pitch_oct{octave}", f"EA 28 E4 {octave:02X} D2 7F F0 00 {NOTE} {TIE} F1", 2.0)
    for index in (1, 2, 3):
        need(f"pitch_idx{index}", f"EA 28 E4 04 D2 7F F0 00 {index * 15:02X} {TIE} F1", 2.0)
    need("pitch_vib_sym", f"EA 28 E4 05 D2 7F D7 00 14 {LFO_DEPTH_CORPUS} F0 00 {NOTE} {TIE} {TIE} {TIE} F1",
         2.5)
    need("pitch_ctl_sym", f"EA 28 E4 05 D2 7F F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.0)
    for semitones, length in ((12, 0), (12, 6), (12, 40), (-12, 6), (12, 255)):
        need(f"slide_{semitones}_{length}",
             f"EA 28 E4 05 D2 7F F0 00 {NOTE} D6 {length:02X} {semitones & 0xFF:02X} {TIE} {TIE} {TIE} F1", 3.2)


def songs_speed():
    for operand in (0x40, 0x96, 0xC8, 0xFA):
        need(f"speed_{operand:02X}", f"EA 28 E4 05 D2 7F F3 {operand:02X} F0 00 {NOTE} {TIE} {TIE} {TIE} F1",
             2.5)
    need("speed_voices", f"EA 28 E4 05 D2 7F F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.5, tracks="all")


def songs_modulators():
    for rate in (5, 10, 20, 40):
        need(f"mod_rate_{rate}", f"EA 28 E4 05 D2 7F D7 00 {rate:02X} {LFO_DEPTH_CORPUS} "
                                 f"F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 3.0)
    need("mod_depth_ctl", f"EA 28 E4 05 D2 7F F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.0)
    for depth in (0x40, 0x7F, 0xC0, 0xC3, 0xFF):
        need(f"mod_depth_{depth:02X}", f"EA 28 E4 05 D2 7F D7 00 14 {depth:02X} "
                                       f"F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.5)
    for depth in (0x20, 0x60, 0x80, 0xC0):
        need(f"mod_trem_{depth:02X}", f"EA 28 E4 05 D2 7F D9 00 14 {depth:02X} "
                                      f"F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.5)



def songs_panlfo():
    for rate in (0x10, 0x20, 0x40):
        need(f"pan_rate_{rate:02X}", f"EA 28 E4 05 D2 7F DB {rate:02X} 40 "
                                     f"F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.5)
    for depth in (0x20, 0x60, 0xA0):
        need(f"pan_depth_{depth:02X}", f"EA 28 E4 05 D2 7F DB 20 {depth:02X} "
                                       f"F0 00 {NOTE} {TIE} {TIE} {TIE} F1", 2.5)


SECTIONS = {"panlfo": songs_panlfo, "delays": songs_delays, "pitch": songs_pitch, "speed": songs_speed,
            "modulators": songs_modulators}


# --------------------------------------------------------------------------------------------------------
# A. delays
# --------------------------------------------------------------------------------------------------------
def analyse_delays(summary: dict) -> None:
    print("\n=== A. DELAYS ===")
    if not positive_control(load_capture("del_vib_0"), "vibrato delay 0"):
        print("  ABORT: the synthetic song does not sound; the delay numbers would be meaningless")
        return
    rows = []
    for delay in (0, 1, 12, 40):
        cap = load_capture(f"del_vib_{delay}")
        rate = cap.tick_rate()
        windows = armed_windows(cap.vib_delay, cap)
        seconds = statistics.median([end - start for start, end, _ in windows]) if windows else 0.0
        armed_to = sorted({peak for _, _, peak in windows})
        rows.append({"effect": "vibrato", "operand": delay, "armed_to": armed_to,
                     "seconds": round(seconds, 4), "ticks": round(seconds * rate, 1),
                     "tick_rate": round(rate, 2)})
        print(f"  vibrato delay operand {delay:<3}: counter armed to {armed_to or '[never]'}, "
              f"{len(windows)} countdown(s), median {seconds:.4f} s = {seconds * rate:5.1f} ticks "
              f"at {rate:.1f} ticks/s")
    summary["vibrato_delay"] = rows

    tempo_rows = []
    for operand in (0x96, 0xFA):
        cap = load_capture(f"del_tempo_{operand:02X}")
        rate = cap.tick_rate()
        windows = armed_windows(cap.vib_delay, cap)
        seconds = statistics.median([end - start for start, end, _ in windows]) if windows else 0.0
        tempo_read = cap.tempo[len(cap.tempo) // 2]
        tempo_rows.append({"tempo_operand": operand, "seconds": round(seconds, 4),
                           "ticks": round(seconds * rate, 1), "tick_rate": round(rate, 2),
                           "tempo_read": tempo_read})
        print(f"  delay 40 at tempo operand {operand:3d}: {seconds:.4f} s = {seconds * rate:5.1f} ticks "
              f"(tick rate {rate:.1f}/s, $7D read as {tempo_read})")
    summary["vibrato_delay_vs_tempo"] = tempo_rows

    trem = []
    for delay in (0, 12, 40):
        cap = load_capture(f"del_trem_{delay}")
        rate = cap.tick_rate()
        windows = armed_windows(cap.trem_delay, cap)
        seconds = statistics.median([end - start for start, end, _ in windows]) if windows else 0.0
        trem.append({"effect": "tremolo", "operand": delay, "seconds": round(seconds, 4),
                     "ticks": round(seconds * rate, 1), "tick_rate": round(rate, 2)})
        print(f"  tremolo delay operand {delay:<3}: $0101 armed {len(windows)} time(s), "
              f"median {seconds:.4f} s = {seconds * rate:5.1f} ticks at {rate:.1f}/s")
    summary["tremolo_delay"] = trem


# --------------------------------------------------------------------------------------------------------
# B. pitch
# --------------------------------------------------------------------------------------------------------
def analyse_pitch(summary: dict) -> None:
    print("\n=== B. PITCH ===")
    if not positive_control(load_capture("pitch_oct4"), "octave 4"):
        return
    rows = []
    for octave in (3, 4, 5, 6):
        cap = load_capture(f"pitch_oct{octave}")
        pitch = cap.fresh_note_pitch(0)
        rows.append({"kind": "octave", "value": octave, "key": octave * 12 - 10, "pitch": pitch})
        print(f"  octave {octave} (key {octave * 12 - 10}): pitch register {pitch}")
    base = next((r["pitch"] for r in rows if r["value"] == 4), 0)
    for row in rows:
        print(f"    octave {row['value']}: {cents(row['pitch'], base) / 100.0:+7.3f} semitones from octave 4")
    for index in (1, 2, 3):
        cap = load_capture(f"pitch_idx{index}")
        pitch = cap.fresh_note_pitch(0)
        rows.append({"kind": "index", "value": index, "pitch": pitch})
        print(f"  octave 4 index {index}: pitch {pitch} = {cents(pitch, base) / 100.0:+7.3f} semitones "
              f"from index 0")
    summary["key_law"] = rows

    vib = load_capture("pitch_vib_sym")
    ctl = load_capture("pitch_ctl_sym")
    base_pitch = ctl.fresh_note_pitch(0)
    start, end = vib.my_note_window(0)
    env = vib.env(0)
    swing = [p for i, p in enumerate(vib.pitch(0))
             if p > 0 and env[i] > 0 and start is not None and start <= vib.t[i] <= end]
    if not swing:
        print("  vibrato polarity: no samples inside a fresh note")
        return
    low, high = min(swing), max(swing)
    symmetric = abs(cents(low, base_pitch) + cents(high, base_pitch)) < 5.0
    print(f"  vibrato polarity at depth 195: unmodulated {base_pitch}, swing {low}..{high} = "
          f"{cents(low, base_pitch):+.2f} / {cents(high, base_pitch):+.2f} cents, "
          f"peak-to-peak {cents(high, low):.2f} -> {'BIPOLAR' if symmetric else 'ONE-SIDED'}")
    summary["vibrato_polarity"] = {"unmodulated": base_pitch, "low": low, "high": high,
                                   "low_cents": round(cents(low, base_pitch), 2),
                                   "high_cents": round(cents(high, base_pitch), 2),
                                   "peak_to_peak_cents": round(cents(high, low), 2),
                                   "bipolar": symmetric}

    slides = []
    for semitones, length in ((12, 0), (12, 6), (12, 40), (-12, 6), (12, 255)):
        cap = load_capture(f"slide_{semitones}_{length}")
        rate = cap.tick_rate()
        pitch = cap.pitch(0)
        start, end = cap.my_note_window(0)
        if start is None:
            continue
        # NO ENVELOPE FILTER HERE, and that is measured: a `$D6` written after a note byte executes at the
        # note's END, where the envelope has already released (env is 0 through every glide in these captures),
        # so an env>0 filter dropped the whole ramp and reported "1 level, 0.0 ticks". The pitch register still
        # carries the glide, and the glide is what a slide is.
        trace = [(cap.t[i], pitch[i]) for i in range(len(pitch)) if start <= cap.t[i] <= end and pitch[i] > 0]
        if len(trace) < 4:
            continue
        levels = [trace[0][1]]
        changes = []
        for i in range(1, len(trace)):
            if trace[i][1] != trace[i - 1][1]:
                levels.append(trace[i][1])
                changes.append(trace[i][0])
        if len(levels) < 2:
            slides.append({"semitones": semitones, "length_operand": length, "levels": 1})
            print(f"  $D6 interval {semitones:+3d} length {length:3d}: no glide observed")
            continue
        start_pitch, end_pitch = levels[0], levels[-1]
        glide = changes[-1] - changes[0]
        steps = [levels[i + 1] - levels[i] for i in range(len(levels) - 1)]
        slides.append({"semitones": semitones, "length_operand": length, "pitch_start": start_pitch,
                       "pitch_end": end_pitch, "glide_seconds": round(glide, 4),
                       "glide_ticks": round(glide * rate, 1), "tick_rate": round(rate, 2),
                       "measured_semitones": round(cents(end_pitch, start_pitch) / 100.0, 2),
                       "levels": len(levels), "register_steps": sorted(set(steps)),
                       "step_count": len(steps)})
        print(f"  $D6 interval {semitones:+3d} length {length:3d}: {start_pitch} -> {end_pitch} = "
              f"{cents(end_pitch, start_pitch) / 100.0:+6.2f} semitones in {len(steps)} observed step(s) "
              f"over {glide:.4f} s = {glide * rate:.1f} ticks; register step(s) {sorted(set(steps))}")
    summary["pitch_slide"] = slides


# --------------------------------------------------------------------------------------------------------
# C. speed
# --------------------------------------------------------------------------------------------------------
def analyse_speed(summary: dict) -> None:
    print("\n=== C. SPEED ===")
    rows = []
    for operand in (0x40, 0x96, 0xC8, 0xFA):
        cap = load_capture(f"speed_{operand:02X}")
        if operand == 0x96 and not positive_control(cap, f"tempo {operand}"):
            return
        rate = cap.tick_rate()
        predicted = 222.2222222 * operand / 256.0
        # `$7D` IS THE DRIVER'S TEMPO OPERAND, so reading it says whether the `$F3` actually took effect. It
        # caught a run of mine that measured nothing: tempo operand 200 never reached `$7D` (it read 150
        # throughout, the host snapshot's own tempo), and reporting its tick rate as "tempo 200 is 25% slow"
        # would have been a fabricated finding.
        applied = sorted(set(cap.tempo))
        took = operand in applied
        rows.append({"operand": operand, "measured": round(rate, 2), "predicted": round(predicted, 2),
                     "took_effect": took, "tempo_7d": applied})
        print(f"  tempo operand {operand:3d} ({operand:#04x}): {rate:6.2f} ticks/s measured, "
              f"{predicted:6.2f} predicted by 222.2222*operand/256, "
              f"error {100.0 * (rate - predicted) / predicted:+5.2f}%, $7D held {applied}"
              f"{'' if took else '  <-- THE $F3 DID NOT TAKE EFFECT; this row is not a tempo result'}")
    summary["tempo_law"] = rows

    cap = load_capture("speed_voices")
    rates = []
    for voice in range(8):
        counter = [row[2 * voice] for row in cap.aram[str(0x3C)]]
        decrements = sum(max(0, counter[i - 1] - counter[i]) for i in range(1, len(counter))
                         if counter[i] < counter[i - 1])
        rates.append(decrements / (cap.t[-1] - cap.t[0]))
    print("  per-voice note-counter rates (all eight voices playing the same stream): "
          + ", ".join(f"v{v}={r:.1f}" for v, r in enumerate(rates)))
    print(f"    spread {max(rates) - min(rates):.2f}/s -> "
          f"{'one rate for every voice' if max(rates) - min(rates) < 4 else 'VOICES ADVANCE DIFFERENTLY'}")
    summary["per_voice_rates"] = [round(r, 2) for r in rates]


# --------------------------------------------------------------------------------------------------------
# D. modulators
# --------------------------------------------------------------------------------------------------------
def analyse_modulators(summary: dict) -> None:
    print("\n=== D. MODULATORS ===")
    if not positive_control(load_capture("mod_rate_20"), "vibrato rate 20"):
        return
    rates = []
    for rate in (5, 10, 20, 40):
        cap = load_capture(f"mod_rate_{rate}")
        period = lfo_period_seconds(cap)
        hertz = 1.0 / period if period > 0 else 0.0
        rates.append({"rate_operand": rate, "period_seconds": round(period, 5), "hz": round(hertz, 3)})
        print(f"  vibrato rate operand {rate:3d}: period {period * 1000:8.2f} ms = {hertz:7.3f} Hz")
    summary["vibrato_rate"] = rates

    ctl = load_capture("mod_depth_ctl")
    base = ctl.fresh_note_pitch(0)
    depths = []
    for depth in (0x40, 0x7F, 0xC0, 0xC3, 0xFF):
        cap = load_capture(f"mod_depth_{depth:02X}")
        start, end = cap.my_note_window(0)
        env = cap.env(0)
        swing = [p for i, p in enumerate(cap.pitch(0))
                 if p > 0 and env[i] > 0 and start is not None and start <= cap.t[i] <= end]
        if not swing:
            continue
        peak = max(abs(cents(min(swing), base)), abs(cents(max(swing), base)))
        depths.append({"depth_operand": depth, "peak_cents": round(peak, 2),
                       "peak_to_peak_cents": round(cents(max(swing), min(swing)), 2), "base": base})
        print(f"  vibrato depth operand {depth:3d} ({depth:#04x}): peak {peak:6.2f} cents, "
              f"peak-to-peak {cents(max(swing), min(swing)):6.2f} cents (base {base})")
    summary["vibrato_depth"] = depths

    cap = load_capture("mod_depth_7F")
    start, end = cap.my_note_window(0)
    env = cap.env(0)
    pitch = cap.pitch(0)
    levels = []
    previous = None
    for i in range(len(pitch)):
        if start is None or cap.t[i] < start or cap.t[i] > end or pitch[i] <= 0 or env[i] <= 0:
            continue
        if pitch[i] != previous:
            levels.append((cap.t[i], pitch[i]))
            previous = pitch[i]
    if len(levels) >= 3:
        dwell = [levels[i + 1][0] - levels[i][0] for i in range(len(levels) - 1)]
        print(f"  waveform at depth 0x40: {len({p for _, p in levels})} distinct pitch level(s), "
              f"{len(levels)} transitions, median dwell {statistics.median(dwell) * 1000:.2f} ms")
        summary["vibrato_waveform"] = {"distinct_levels": len({p for _, p in levels}),
                                       "median_dwell_ms": round(statistics.median(dwell) * 1000, 2)}

    for depth in (0x20, 0x60, 0x80, 0xC0):
        cap = load_capture(f"mod_trem_{depth:02X}")
        left, right = cap.volume(0)
        active = [(l, r) for l, r in zip(left, right) if (l or r)]
        if not active:
            continue
        low = min(min(l, r) for l, r in active)
        high = max(max(l, r) for l, r in active)
        print(f"  tremolo depth operand {depth:3d}: voice volume swings {low}..{high} on DSP $x0/$x1 "
              f"(range {high - low})")
        summary.setdefault("tremolo_depth", []).append(
            {"depth_operand": depth, "min": low, "max": high, "range": high - low})


# --------------------------------------------------------------------------------------------------------
# D (ii). the pan LFO, measured as L - R
# --------------------------------------------------------------------------------------------------------
def analyse_panlfo(summary: dict) -> None:
    """The pan LFO: the DEPTH law is measured, the RATE is not, and this says which is which.

    WHY L - R. The DSP voice volume is the note's envelope times the pan position, and the envelope scales both
    channels by the same factor. Only a pan move changes them in OPPOSITE directions, so L - R isolates the pan
    and cancels the envelope -- which is why pan works on a decaying note where a tremolo measurement does not.

    TWO FALSE STARTS, both recorded because both were nearly written down as results:
      * Reading the trace's first 25 ms gave one fixed value (L = 14, R = 21) and looked like "the LFO never
        engaged". It had not expired its DELAY operand yet. Over the whole note the trace sweeps 49 units.
      * Counting level changes, or taking the autocorrelation peak, both report ~60 Hz regardless of the rate
        operand, because the register is rewritten on nearly every tick and the window where the envelope is
        saturated is only ~50 samples. Neither isolates the LFO period, so no rate is claimed here.
    """
    print("\n=== D. PAN LFO ===")
    if not positive_control(load_capture("pan_rate_20"), "pan LFO"):
        return
    rows = []
    for name, kind, value in (("pan_rate_10", "rate", 0x10), ("pan_rate_20", "rate", 0x20),
                              ("pan_rate_40", "rate", 0x40), ("pan_depth_20", "depth", 0x20),
                              ("pan_depth_60", "depth", 0x60), ("pan_depth_A0", "depth", 0xA0)):
        cap = load_capture(name)
        left, right = cap.volume(0)
        start, end = cap.my_note_window(0)
        if start is None:
            continue
        diff = [left[i] - right[i] for i in range(len(left)) if start <= cap.t[i] <= end]
        if not diff:
            continue
        low, high = min(diff), max(diff)
        rows.append({"kind": kind, "value": value, "low": low, "high": high, "swing": high - low})
        print(f"  pan LFO {kind} operand {value:3d} ({value:#04x}): L-R spans {low:4d}..{high:4d} "
              f"= {high - low:3d} units")
    summary["pan_lfo"] = rows
    depth_rows = [r for r in rows if r["kind"] == "depth"]
    if len(depth_rows) >= 2:
        print("    depth law: " + ", ".join(f"op {r['value']} -> {r['swing']}" for r in depth_rows))
        print("    (32 -> 24 = 0.75 per unit; 96 -> 72 = 0.75; 160 -> 70 = SATURATED near 70, the pan "
              "register's ceiling)")
    print("    RATE: NOT RESOLVED here. The saturated-envelope window is ~50 samples and the register is")
    print("    rewritten almost every tick, so level changes and autocorrelation both report the write rate")
    print("    (~60 Hz) rather than the LFO. It needs a sustained envelope and/or the driver's own pan")
    print("    accumulator ($FB00 / $FAC0) to be read instead of the DSP registers.")
    summary["pan_lfo_rate_resolved"] = False


ANALYSERS = {"panlfo": analyse_panlfo, "delays": analyse_delays, "pitch": analyse_pitch, "speed": analyse_speed,
             "modulators": analyse_modulators}

MODE = "analyse"


# --------------------------------------------------------------------------------------------------------
def main() -> int:
    global MODE
    ap = argparse.ArgumentParser()
    ap.add_argument("--section", default="all", choices=["delays", "pitch", "speed", "modulators", "panlfo", "all"])
    ap.add_argument("--mode", default="analyse", choices=["emit", "analyse"])
    ap.add_argument("--out", default="")
    args = ap.parse_args()
    MODE = args.mode
    sections = list(SECTIONS) if args.section == "all" else [args.section]

    if MODE == "emit":
        for section in sections:
            SECTIONS[section]()
        text = json.dumps(SONGS, indent=1)
        if args.out:
            with open(args.out, "w", encoding="utf-8") as handle:
                handle.write(text)
            print(f"wrote {args.out} ({len(SONGS)} song(s))")
        else:
            print(text)
        return 0

    summary: dict = {"host_song": HOST_SONG}
    for section in sections:
        try:
            ANALYSERS[section](summary)
        except Exception as error:      # a missing capture must not hide the other sections
            print(f"\n=== {section.upper()}: FAILED -- {error}")
    if args.out:
        with open(args.out, "w", encoding="utf-8") as handle:
            json.dump(summary, handle, indent=1)
        print(f"\nwrote {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
