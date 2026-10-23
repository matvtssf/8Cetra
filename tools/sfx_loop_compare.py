#!/usr/bin/env python3
"""sfx_loop_compare - compare our Chrono Trigger SFX bank/playback against the Mesen-measured hardware.

WHY THIS EXISTS
    `tools/mesen_sfx_loop_probe.py` measures what the cartridge's own driver does to the S-DSP: which
    resident sample each sounding voice loops, at what byte offset and period. This tool compares that
    hardware evidence, one effect id at a time, against what 8Cetra does with the same effect:

      1. OUR SEQUENCE -- open the effect in the verification shell (`--rom <CT.sfc> --snes-sfx <row>`),
         then over `--mcp-port`: `akseq_status` (does the decoded effect carry a loop, at which ticks),
         `akseq_track` (the LoopStart/LoopAgain events and their ticks), `akseq_bank` needs a PSF/SPC
         path and does not describe a resident effect bank, so the bank facts are read from the status
         `bank` line and cross-checked against the generated table `ct_sfx_samples_generated.h`.
      2. OUR AUDIO -- `akseq_render` of the effect and `akseq_analyze` of the WAV: is the sound still
         there well past the hardware's measured sample-loop period, i.e. did our player loop the sample
         instead of truncating it after one pass; plus a best-effort autocorrelation period estimate
         (`--periodicity`) compared with the hardware period.
      3. THE BANK ROWS -- the nine hardware DIR rows from `ct_sfx_samples_generated.h` versus the DIR
         facts measured live in Mesen (`dir_slots_0_31` in the evidence JSONs).

A MATCH means: the hardware shows a voice sustaining across many sample passes (LOOPED-ON-HARDWARE), our
decoded effect has a sequence loop, and our render is still audible at the end of the window. A mismatch is
reported with the id, the hardware loop period(s) in ms, our loop tick (or `none`) and the render facts.

RULES
    * stdlib only; the WAV analysis uses `wave`/`array`, the MCP client is `tools/akseq_mcp_client.py`.
    * one shell process at a time, always stopped through its own `--exit-after`/WM_CLOSE path.
    * it never touches the user's build-ui shell; it only runs the exe path you pass.

USAGE
    python tools\\mesen_sfx_loop_probe.py --merge --out scratch/ctsfx/mcp/evidence        # hardware side
    python tools\\sfx_loop_compare.py --evidence scratch/ctsfx/mcp/evidence \\
        --exe C:\\AI_Work\\akseq-verify-tree\\build-verify\\ui\\akseq-qt.exe \\
        --rom "CTSNES\\Chrono Trigger (USA).sfc" --out scratch/ctsfx/mcp/compare
"""

import argparse
import array
import json
import os
import re
import subprocess
import sys
import time
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from akseq_mcp_client import McpClient, free_port, port_is_open, terminate  # noqa: E402

# THE CT RESIDENT ROWS' TRANSCODED STORAGE RATES, measured from the real bank builder
# (tests/ct_sfx_samples.cpp prints them; the rows are stored at 56000 Hz except slots 0/5 at 28000). The bank
# folds this rate into each row's unity key, so the Player's PITCH register is the hardware register times
# storedRate/44100; the audible pitch is therefore `register * 44100 / storedRate` in hardware-register units.
CT_STORED_RATE = {0: 28000, 1: 56000, 2: 56000, 3: 56000, 4: 56000, 5: 28000, 6: 56000, 7: 56000, 8: 56000}
PWM_SLOT = 16
PER_SONG_SLOTS = {32, 33, 34, 38}

DEFAULT_ROM = os.path.join(REPO, "CTSNES", "Chrono Trigger (USA).sfc")
DEFAULT_EXE = r"C:\AI_Work\akseq-verify-tree\build-verify\ui\akseq-qt.exe"
CT_HEADER = os.path.join(REPO, "core", "include", "akseq", "codec", "snes", "ct_sfx_samples_generated.h")
DSP_RATE = 32000.0
UNITY_PITCH = 0x1000


# ----------------------------------------------------------------------------------------------------
# the generated CT resident table (the bank's own rows)
# ----------------------------------------------------------------------------------------------------

def load_ct_rows(path):
    """Parse the nine kCtSfxSamples rows out of the generated header (read-only, not rewritten)."""
    text = open(path, encoding="utf-8").read()
    pattern = re.compile(
        r"\{\s*(\d+)u,\s*(\d+)u,\s*(\d+),\s*(0x[0-9A-Fa-f]+)u,\s*(\d+)u,\s*(\d+)u,\s*(\d),\s*(\d),"
        r"\s*0x([0-9A-Fa-f]+)u\}")
    rows = {}
    for match in pattern.finditer(text):
        row = {"aramStart": int(match.group(1)), "aramLoop": int(match.group(2)),
               "dirSlot": int(match.group(3)), "romAddress": int(match.group(4), 16),
               "lengthBytes": int(match.group(5)), "loopOffsetBytes": int(match.group(6)),
               "hasLoop": int(match.group(7)), "brrEndLoop": int(match.group(8)),
               "contentHash": match.group(9)}
        rows[row["dirSlot"]] = row
    return rows


# The CLI's effect list is PACKED BY LISTED EFFECT, not by id: the CT table leaves 0xDE out inside the
# 0x40..0xE9 range and the pack's tail is 0xF4/0xFE. MEASURED against the verification shell (row 170 =
# "Light beams" = id 0xDF, row 171 = "Top of Black Omen" = id 0xE0, row 180 = "Ending slideshow" = id 0xE9,
# row 181/182 = the two "Unknown" tails 0xF4/0xFE). A 12 + (id - 0x40) formula overruns to row 202 for 0xFE,
# which the shell rejects ("out of range (183 rows)") -- so the list is built explicitly instead.
LISTED_EFFECT_IDS = ([*range(0x00, 0x0C)] + [value for value in range(0x40, 0xEA) if value != 0xDE]
                     + [0xF4, 0xFE])


def row_for_effect(effect_id):
    """The CLI's row index for an effect id (index into the packed 183-row list)."""
    try:
        return LISTED_EFFECT_IDS.index(effect_id)
    except ValueError:
        raise KeyError("effect id 0x%02X is not in the CT effect list (183 listed rows)" % effect_id)


def effect_for_row(row):
    return LISTED_EFFECT_IDS[row]


# ----------------------------------------------------------------------------------------------------
# hardware-side facts, from the Mesen probe's JSON
# ----------------------------------------------------------------------------------------------------

def hardware_facts(evidence):
    """Summarise one Mesen evidence dict: did a voice loop, on which slots, at what period."""
    facts = {"probe_valid": evidence.get("probe_valid"), "spc": os.path.basename(evidence.get("spc", "")),
             "attributable": evidence.get("effect_id_window", {}).get("attributable"),
             "capture_id": evidence.get("effect_id_window", {}).get("file_id"),
             "polls_in_window": evidence.get("effect_id_window", {}).get("polls_in_window"),
             "polls_total": evidence.get("effect_id_window", {}).get("polls_total"),
             "ids_during_watch": evidence.get("effect_id_window", {}).get("ids_seen"),
             "looped_slots": [], "looping_voices": [], "sustained_ms": None,
             "one_shot_voices": [], "confounded_voices": []}
    summary = evidence.get("classification", {}).get("summary", {})
    for row in summary.get("one_shot_voices", []):
        facts["one_shot_voices"].append({"voice": row.get("voice"), "srcn": row.get("srcn"),
                                         "duration_s": row.get("duration_s")})
    for row in summary.get("confounded_voices", []):
        facts["confounded_voices"].append({"voice": row.get("voice"), "srcn": row.get("srcn"),
                                           "hold_polls": row.get("hold_polls")})
    for row in summary.get("looping_voices", []):
        sample = row.get("sample") or {}
        loop = row.get("loop") or {}
        entry = {"voice": row.get("voice"), "srcn": row.get("srcn"),
                 "slot": sample.get("slot"), "start": sample.get("start"), "loop": sample.get("loop"),
                 "endHeader": sample.get("endHeader"), "endBit": sample.get("endBit"),
                 "loopBit": sample.get("loopBit"),
                 "loopByteOffset": loop.get("loopByteOffset"), "loopSamples": loop.get("loopSamples"),
                 "loopPeriod_ms": loop.get("loopPeriod_ms"), "pitch_hex": row.get("pitch_hex"),
                 "hold_polls": row.get("hold_polls"), "duration_s": row.get("duration_s")}
        facts["looping_voices"].append(entry)
        if entry["slot"] is not None and entry["slot"] not in facts["looped_slots"]:
            facts["looped_slots"].append(entry["slot"])
        if entry["loopPeriod_ms"] is not None:
            facts["sustained_ms"] = max(facts["sustained_ms"] or 0, entry["loopPeriod_ms"])
    return facts


def hardware_pitch_facts(evidence):
    """First sounding PITCH register and slot set per voice, from the evidence's own poll series."""
    polls = evidence.get("watch", {}).get("polls") or []
    facts = {"polls": len(polls), "first_by_slot": {}, "sounding_slots": [], "voices": []}
    seen = {}
    for poll in polls:
        for voice_index, voice in enumerate(poll.get("voices", [])):
            if voice.get("envx", 0) > 0 and voice_index not in seen:
                seen[voice_index] = {"voice": voice_index, "srcn": voice.get("srcn"),
                                     "pitch": voice.get("pitch"),
                                     "pitch_hex": "0x%04X" % (voice.get("pitch") or 0)}
    facts["voices"] = list(seen.values())
    for entry in seen.values():
        slot = entry["srcn"]
        if slot not in facts["first_by_slot"]:
            facts["first_by_slot"][slot] = entry["pitch"]
        if slot not in facts["sounding_slots"]:
            facts["sounding_slots"].append(slot)
    return facts


def audible_register(app_register, slot):
    """The app PITCH register converted to hardware-register units (see CT_STORED_RATE)."""
    rate = CT_STORED_RATE.get(slot)
    if rate is None or app_register is None:
        return None
    return app_register * 44100.0 / rate


def app_pitch_facts(app):
    """The app's first played note and its pitch slides, from the cue log captured by run_shell."""
    records = (app.get("cue_log") or {}).get("records") or []
    current_program = 2
    first_note = None
    notes = []
    slides = []
    for record in records:
        kind = record.get("kind_name")
        if kind == "Program" and record.get("a") is not None:
            current_program = record.get("a")
        elif kind == "NoteOn":
            entry = {"frame": record.get("frame"), "key": record.get("a"),
                     "register": (record.get("regs") or {}).get("pitch"),
                     "program": current_program, "voice": record.get("voice")}
            notes.append(entry)
            if first_note is None:
                first_note = entry
        elif kind == "PitchSlide":
            slides.append({"frame": record.get("frame"), "sixteenths": record.get("a"),
                           "register": (record.get("regs") or {}).get("pitch")})
    facts = {"first_note": first_note, "notes": notes[:8], "pitch_slides": slides[:24]}
    if first_note is not None:
        facts["first_note_audible_register"] = audible_register(first_note["register"],
                                                               first_note["program"])
    return facts


def compare_pitch(hardware_pitch, app_pitch, single_note, has_slides):
    """App first-note pitch against the hardware's first sounding register for the same slot."""
    result = {"scored": False}
    note = app_pitch.get("first_note")
    if not note or hardware_pitch.get("first_by_slot") is None:
        result["note"] = "no hardware or app pitch fact"
        return result
    slot = note.get("program")
    hardware_register = hardware_pitch["first_by_slot"].get(slot)
    audible = app_pitch.get("first_note_audible_register")
    if hardware_register is None or audible is None:
        result["note"] = "no first sounding register for slot %s" % slot
        return result
    import math
    cents = 1200.0 * math.log2(audible / hardware_register)
    result.update({"slot": slot, "app_register": note["register"], "app_audible_register": audible,
                   "hardware_first_register": hardware_register, "cents": round(cents, 1)})
    # WHICH EFFECTS ARE SCORED, and why the others are not: the first sounding register is the first note's
    # pitch only for a single-note, non-slide effect (a looping or multi-note effect can be captured
    # mid-phrase and the driver's vibrato moves PITCH every tick; a $C8 slide's glide is the Player's
    # additive-law item). Unscored rows are recorded, not charged as mismatches.
    result["score_applies"] = bool(single_note and not has_slides)
    if has_slides:
        result["note"] = ("$C8 slide effect: app glide is the additive Player model item; note start "
                          "recorded, glide not scored")
    elif not single_note:
        result["note"] = ("multi-note/looping effect: the capture's first sounding register need not be "
                          "the first note (vibrato/phrase phase); recorded, not scored")
    else:
        result["scored"] = abs(cents) <= 100.0
    return result


def dir_rows_from_evidence(evidence):
    slots = evidence.get("static", {}).get("file_dir_slots_0_31", {}) or {}
    return {int(k): v for k, v in slots.items()}


# ----------------------------------------------------------------------------------------------------
# our side, through the shell's MCP
# ----------------------------------------------------------------------------------------------------

def run_shell(exe, rom, row, out_dir, render_seconds, timeout=60.0):
    port = free_port()
    command = [exe, "--rom", rom, "--snes-sfx", str(row), "--mcp-port", str(port),
               "--exit-after", "150000"]
    process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                               cwd=REPO)
    result = {"row": row, "port": port}
    try:
        deadline = time.time() + timeout
        while time.time() < deadline and not port_is_open(port):
            if process.poll() is not None:
                raise RuntimeError("the shell exited with %s before its MCP server answered" %
                                   process.returncode)
            time.sleep(0.1)
        if not port_is_open(port):
            raise RuntimeError("the shell's MCP server did not answer on port %d" % port)
        client = McpClient(port, timeout=60.0)
        client.initialize()
        try:
            result["status"] = client.status()
            tracks = []
            for track in range(8):
                try:
                    window = client.call("akseq_track", {"track": track, "offset": 0, "limit": 512})
                except Exception as exc:  # noqa: BLE001
                    tracks.append({"track": track, "error": str(exc)})
                    break
                if not window.get("events"):
                    break
                tracks.append(window)
            result["tracks"] = tracks
            # THE APP'S OWN PLAYED PITCH: play for a short, real window and read the cue log, which carries
            # each cue's operands AND the voice registers immediately after it (pitch included).
            try:
                client.play()
                time.sleep(0.30)
                client.pause()
                cue = client.cue_log(since=0, limit=512)
                result["cue_log"] = {
                    "total_recorded": cue.get("total_recorded"),
                    "records": [{"frame": record.get("frame"),
                                 "kind_name": record.get("kind_name"),
                                 "track": record.get("track"), "voice": record.get("voice"),
                                 "a": record.get("a"), "b": record.get("b"),
                                 "regs": record.get("regs")} for record in cue.get("records", [])]}
                client.stop()
            except Exception as exc:  # noqa: BLE001 - a missing cue log is reported, not fatal
                result["cue_log"] = {"error": "%s: %s" % (type(exc).__name__, exc)}
            wav = os.path.join(out_dir, "render", "sfx_%02X.wav" % effect_for_row(row))
            render = client.call("akseq_render", {"from_seconds": 0.0, "to_seconds": render_seconds,
                                                  "path": wav})
            result["render"] = render
            result["wav"] = wav
            try:
                result["analyze"] = client.call("akseq_analyze", {"path": wav, "windows": 8})
            except Exception as exc:  # noqa: BLE001
                result["analyze"] = {"error": str(exc)}
        finally:
            client.stop()
            client = None
    finally:
        code = terminate(process)
        if result.get("status") is None and process.poll() is not None:
            result["exit_code"] = process.returncode
        result["exit_code"] = code
    return result


def sequence_loop_facts(app):
    """Our decoded effect's loop: status loop window + per-track LoopStart/LoopAgain ticks."""
    status = app.get("status", {})
    facts = {"format": status.get("format"), "driver": status.get("driver"),
             "display_name": status.get("display_name"), "path": status.get("path"),
             "tracks": status.get("tracks"), "has_loop": status.get("has_loop"),
             "looping": status.get("looping"),
             "loop_start_tick": status.get("loop_start_tick"), "loop_end_tick": status.get("loop_end_tick"),
             "total_seconds": status.get("total_seconds"),
             "seconds_per_tick": status.get("seconds_per_tick"),
             "bank_line": status.get("bank"), "track_loops": []}
    for track in app.get("tracks", []):
        if "error" in track:
            continue
        entry = {"track": track.get("track"), "end_tick": track.get("end_tick"),
                 "reached_end": track.get("reached_end"), "loops": track.get("loops"),
                 "loop_point": track.get("loop_point"),
                 "loop_start_tick": None, "loop_again_tick": None, "loop_length_ticks": None}
        for event in track.get("events", []):
            if event.get("mnemonic") == "LoopStart":
                entry["loop_start_tick"] = event.get("tick")
            elif event.get("mnemonic") == "LoopAgain":
                entry["loop_again_tick"] = event.get("tick")
        if entry["loop_start_tick"] is not None and entry["loop_again_tick"] is not None:
            entry["loop_length_ticks"] = entry["loop_again_tick"] - entry["loop_start_tick"]
        facts["track_loops"].append(entry)
    return facts


def render_facts(app):
    """Is the render still sounding at the end, and what per-window RMS does it show."""
    render = app.get("render") or {}
    analysis = render.get("analysis") or (app.get("analyze") or {}).get("analysis") or {}
    windows = analysis.get("windows", [])
    facts = {"frames": render.get("frames"), "sample_rate": render.get("sample_rate"),
             "windows": len(windows), "silent_windows": None, "rms": [], "sustained": None,
             "rms_last": None, "rms_max": None, "audible": None, "autocorr_periods_ms": []}
    if windows:
        rms = [window.get("rms", 0.0) for window in windows]
        facts["rms"] = [round(value, 1) for value in rms]
        facts["silent_windows"] = sum(1 for window in windows if window.get("silent"))
        facts["rms_last"] = round(rms[-1], 1)
        facts["rms_max"] = round(max(rms), 1)
        # AUDIBLE means the render contains real signal (rms_max >= 100 on a 16-bit scale). SUSTAINED means
        # no analysis window was silent: a sample wrongly made one-shot dies after one pass (0.1..8 ms), so
        # the whole 2 s render would be silent. The last window's absolute level is deliberately NOT the
        # test -- a [LOOPS] effect can legitimately be quiet at 2 s while still playing.
        facts["audible"] = bool(rms and max(rms) >= 100.0)
        facts["sustained"] = bool(rms and facts["silent_windows"] == 0 and max(rms) >= 1.0)
        facts["quiet_tail"] = bool(rms and rms[-1] < 0.02 * max(rms))
    if app.get("wav") and os.path.exists(app["wav"]):
        facts["autocorr_periods_ms"] = autocorrelation_periods(app["wav"])
    return facts


def autocorrelation_periods(wav_path, hits=4):
    """Best-effort dominant periods of the rendered mix, in ms, from a decimated autocorrelation.

    The resident sample loops repeat every 0.06-29 ms. Decimating 48 kHz by 8 gives an 6 kHz signal whose
    Nyquist (3 kHz) still covers them; the autocorrelation is then cheap enough for pure Python. This is
    reported as a best-effort measurement: a two-voice mix can hide one voice's period, and a missing peak
    is reported as "not measurable", never as a mismatch on its own.
    """
    try:
        with wave.open(wav_path, "rb") as handle:
            channels = handle.getnchannels()
            width = handle.getsampwidth()
            rate = handle.getframerate()
            frames = handle.getnframes()
            raw = handle.readframes(frames)
    except (OSError, wave.Error):
        return []
    if width != 2 or channels < 1:
        return []
    samples = array.array("h")
    samples.frombytes(raw)
    if channels > 1:
        mono = array.array("h", samples[0::channels])
    else:
        mono = samples
    # Use up to ~1.2 s from the middle of the render.
    start = max(0, (len(mono) - int(rate * 1.2)) // 2)
    window = mono[start:start + int(rate * 1.2)]
    decimation = 8
    decimated = [sum(window[i:i + decimation]) / decimation
                 for i in range(0, len(window) - decimation, decimation)]
    decimated_rate = rate / decimation
    if len(decimated) < 512:
        return []
    mean = sum(decimated) / len(decimated)
    centered = [value - mean for value in decimated]
    energy = sum(value * value for value in centered) or 1.0
    # Periods 0.5 ms .. 60 ms.
    min_lag = max(2, int(decimated_rate * 0.0005))
    max_lag = min(len(centered) // 2, int(decimated_rate * 0.060))
    scores = []
    for lag in range(min_lag, max_lag):
        total = 0.0
        for index in range(0, len(centered) - lag, 3):
            total += centered[index] * centered[index + lag]
        scores.append((total / energy, lag))
    scores.sort(reverse=True)
    chosen = []
    for score, lag in scores:
        if score < 0.2:
            break
        period_ms = 1000.0 * lag / decimated_rate
        if all(abs(period_ms - other) / other > 0.15 for other in chosen):
            chosen.append(period_ms)
        if len(chosen) >= hits:
            break
    return [round(period, 3) for period in chosen]


# ----------------------------------------------------------------------------------------------------
# the comparison
# ----------------------------------------------------------------------------------------------------

def compare_one(effect_id, evidence, ct_rows, args, out_dir):
    hardware = hardware_facts(evidence)
    hardware_pitch = hardware_pitch_facts(evidence)
    app = run_shell(args.exe, args.rom, row_for_effect(effect_id), out_dir, args.render_seconds)
    our_loop = sequence_loop_facts(app)
    our_render = render_facts(app)
    app_pitch = app_pitch_facts(app)
    single_note = (len([event for track in app.get("tracks", []) for event in track.get("events", [])
                        if event.get("category") == 0]) == 1)
    has_slides = any(event.get("mnemonic") == "PitchSlide"
                     for track in app.get("tracks", []) for event in track.get("events", []))
    pitch = compare_pitch(hardware_pitch, app_pitch, single_note, has_slides)
    recorded = {"effect_id": effect_id, "effect_id_hex": "0x%02X" % effect_id,
                "row": row_for_effect(effect_id), "hardware": hardware, "our_sequence": our_loop,
                "our_render": our_render, "hardware_pitch": hardware_pitch, "app_pitch": app_pitch,
                "pitch_check": pitch, "app_status": app.get("status"), "exit_code": app.get("exit_code")}
    # --- verdict -------------------------------------------------------------------------------------
    reasons = []
    expected_loop = bool(hardware["looping_voices"])
    our_loop_tick = our_loop.get("loop_start_tick")
    track_loop = next((track for track in our_loop.get("track_loops", [])
                       if track.get("loop_start_tick") is not None), None)
    if track_loop is not None and our_loop_tick is None:
        our_loop_tick = track_loop["loop_start_tick"]
    if hardware["probe_valid"] is False:
        verdict = "EXCLUDED-PROBE-FAILED"
        reasons.append("Mesen probe invalid: %s" % "; ".join(evidence.get("failures", [])))
    elif hardware["capture_id"] is not None and hardware["capture_id"] != effect_id:
        # MEASURED capture defect: 13 of the 183 oracle files have a dp $8E at capture that is not the id
        # their filename claims (e.g. BF.spc has 0x4C, D8.spc has 0xAC). The trace then describes another
        # effect, so it must not be counted for the filename's id.
        verdict = "EXCLUDED-ID-MISMATCH"
        reasons.append("capture's dp $8E is 0x%02X, not the filename id 0x%02X; the trace is another "
                       "effect" % (hardware["capture_id"], effect_id))
    elif hardware["attributable"] is False:
        verdict = "EXCLUDED-ID-DRIFT"
        reasons.append("driver's dp $8E left the file's effect id before a usable window (ids seen %s)" %
                       ",".join(hardware["ids_during_watch"] or []))
    elif not expected_loop:
        verdict = "NO-HW-LOOP-OBSERVED"
        detail = ["v%d slot%d one-shot-hit %.3fs" % (row["voice"], row["srcn"], row["duration_s"] or 0)
                  for row in hardware.get("one_shot_voices", [])]
        detail += ["v%d slot%d confounded (driver re-keyed)" % (row["voice"], row["srcn"])
                   for row in hardware.get("confounded_voices", [])]
        reasons.append("no sustained looping voice in the hardware window: %s" %
                       ("; ".join(detail) if detail else "no voice with a usable envelope episode"))
    else:
        if expected_loop and not our_loop.get("has_loop"):
            reasons.append("hardware loops a voice but our decoded effect has no sequence loop")
        if expected_loop and our_loop_tick is None:
            reasons.append("hardware loops but no LoopStart event was found in our decoded tracks")
        if expected_loop and not our_render.get("sustained"):
            reasons.append("our render is not continuous across its 2 s window (silent windows %s, "
                           "rms_max %s)" % (our_render.get("silent_windows"), our_render.get("rms_max")))
        # bank-row cross-check for the slots this effect actually plays
        bad_rows = []
        scope_notes = []
        # The CT PWM pulse is DIR slot 16 (ARAM $1DC2, loop $1DCB, END hdr $C3) and has no row in
        # ct_sfx_samples_generated.h: it is the synthesized program-16 row appended by the resident-SFX
        # builder (source template ROM 0x74087, `appendCtPwmPulseRow`). The status bank line says whether
        # the loaded bank carries it, so coverage is read from the app's own report, not assumed.
        bank_line = our_loop.get("bank_line") or ""
        pwm_covered = bool(re.search(r"pwm|pulse", bank_line, re.I))
        for slot in hardware["looped_slots"]:
            row = ct_rows.get(slot)
            if slot == 16:
                if pwm_covered:
                    scope_notes.append({"slot": 16, "note": "covered by the synthesized PWM pulse row "
                                                           "(program 16, source template ROM 0x74087, "
                                                           "ARAM $1DC2/loop $1DCB) reported in the bank line"})
                else:
                    bad_rows.append({"slot": slot,
                                     "problem": "resident DIR slot 16 (ARAM $1DC2, loop $1DCB, END hdr $C3) "
                                                "is not modelled by the loaded bank (no PWM row reported)"})
            elif row is None:
                scope_notes.append({"slot": slot, "note": "DIR slot %d is a per-song sample, outside the "
                                                          "resident bank's documented scope" % slot})
            elif not row["hasLoop"]:
                bad_rows.append({"slot": slot, "problem": "generated row says hasLoop=0 but hardware loops it"})
        if bad_rows:
            reasons.append("bank coverage gap vs the hardware loop facts: %s" % bad_rows)
        if pitch.get("score_applies") and pitch.get("scored") is False and "cents" in pitch:
            reasons.append("first-note pitch differs from hardware by %.1f cents (app audible register "
                           "%.1f vs hardware %d)" % (pitch["cents"],
                                                     pitch["app_audible_register"],
                                                     pitch["hardware_first_register"]))
        recorded["bank_rows_used"] = [ct_rows.get(slot) for slot in hardware["looped_slots"]]
        recorded["bank_row_problems"] = bad_rows
        recorded["bank_scope_notes"] = scope_notes
        # periodicity: best effort, reported but not a mismatch unless it is a confident wrong period
        recorded["periodicity"] = compare_periods(hardware, our_render)
        if reasons:
            verdict = "MISMATCH"
        elif scope_notes:
            verdict = "MATCH-WITH-SCOPE-NOTE"
        else:
            verdict = "MATCH"
    recorded["verdict"] = verdict
    recorded["mismatch_reasons"] = reasons
    return recorded


def compare_periods(hardware, our_render):
    hardware_periods = sorted({voice["loopPeriod_ms"] for voice in hardware["looping_voices"]
                               if voice.get("loopPeriod_ms") is not None})
    measured = our_render.get("autocorr_periods_ms") or []
    result = {"hardware_loop_periods_ms": hardware_periods,
              "measured_render_periods_ms": measured, "matched": [], "ratio": None}
    for expected in hardware_periods[:2]:
        for period in measured:
            for factor in (1.0, 2.0, 0.5):
                target = expected * factor
                if target and abs(period - target) / target <= 0.02:
                    result["matched"].append({"hardware_ms": expected, "measured_ms": period,
                                              "ratio": round(period / expected, 4)})
                    result["ratio"] = round(period / expected, 4)
                    break
            if result["matched"]:
                break
        if result["matched"]:
            break
    if not result["matched"]:
        result["note"] = ("no autorelation period within 2% of a hardware loop period; the mix is two "
                          "voices at different pitches, so this is reported, not counted as a mismatch")
    return result


# ----------------------------------------------------------------------------------------------------
# CLI
# ----------------------------------------------------------------------------------------------------

def load_evidence(directory):
    evidence = {}
    for name in sorted(os.listdir(directory)):
        if not name.lower().endswith(".json") or name.startswith("_"):
            continue
        try:
            data = json.load(open(os.path.join(directory, name), encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            continue
        if "error" in data and "evidence" in data:
            data = data["evidence"]
        spc = data.get("spc") or ""
        stem = os.path.splitext(os.path.basename(spc))[0]
        try:
            effect_id = int(stem, 16)
        except ValueError:
            continue
        evidence[effect_id] = data
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--evidence", default=r"scratch\ctsfx\mcp\evidence",
                        help="directory of Mesen probe JSONs (mesen_sfx_loop_probe.py --out)")
    parser.add_argument("--exe", default=DEFAULT_EXE, help="the verification shell to drive")
    parser.add_argument("--rom", default=DEFAULT_ROM, help="the Chrono Trigger ROM the shell opens")
    parser.add_argument("--out", default=r"scratch\ctsfx\mcp\compare")
    parser.add_argument("--ids", default="", help="comma-separated hex effect ids; default all evidence files")
    parser.add_argument("--all-listed", action="store_true",
                        help="sweep all 183 listed CT effect ids (needs evidence for each to compare)")
    parser.add_argument("--render-seconds", type=float, default=2.0)
    parser.add_argument("--ct-header", default=CT_HEADER)
    parser.add_argument("--skip-shell", action="store_true",
                        help="only cross-check the hardware evidence against the generated bank rows")
    args = parser.parse_args()

    evidence_dir = args.evidence if os.path.isabs(args.evidence) else os.path.join(REPO, args.evidence)
    out_dir = args.out if os.path.isabs(args.out) else os.path.join(REPO, args.out)
    os.makedirs(os.path.join(out_dir, "render"), exist_ok=True)
    ct_rows = load_ct_rows(args.ct_header)
    evidence = load_evidence(evidence_dir)
    if args.all_listed:
        wanted = list(LISTED_EFFECT_IDS)
    else:
        wanted = ([int(part, 16) for part in args.ids.replace(" ", "").split(",") if part]
                  if args.ids else sorted(evidence))
    print("sfx_loop_compare: %d effect id(s); %d CT bank row(s) from %s" %
          (len(wanted), len(ct_rows), os.path.basename(args.ct_header)))

    # ---- the bank rows vs the DIR facts measured live in Mesen (every evidence file has the same page) --
    dir_crosscheck = {"checked_files": 0, "slot_mismatches": [], "verified_slots": []}
    for effect_id, item in evidence.items():
        slots = dir_rows_from_evidence(item)
        if not slots:
            continue
        dir_crosscheck["checked_files"] += 1
        for slot in range(9):
            live = slots.get(slot)
            row = ct_rows.get(slot)
            if live is None or row is None:
                dir_crosscheck["slot_mismatches"].append(
                    {"file": os.path.basename(item.get("spc", "")), "slot": slot,
                     "problem": "missing DIR entry or generated row"})
                continue
            problems = []
            if live["start"] != row["aramStart"]:
                problems.append("start %04X vs %04X" % (live["start"], row["aramStart"]))
            if live["loop"] != row["aramLoop"]:
                problems.append("loop %04X vs %04X" % (live["loop"], row["aramLoop"]))
            if live["length"] != row["lengthBytes"]:
                problems.append("length %s vs %s" % (live["length"], row["lengthBytes"]))
            if (live["endHeader"] & 3) != ((1 if row["hasLoop"] else 0) | 2):
                problems.append("END header %02X vs generated hasLoop=%d" % (live["endHeader"], row["hasLoop"]))
            if problems:
                dir_crosscheck["slot_mismatches"].append(
                    {"file": os.path.basename(item.get("spc", "")), "slot": slot, "problems": problems})
            elif slot not in dir_crosscheck["verified_slots"]:
                dir_crosscheck["verified_slots"].append(slot)
    dir_crosscheck["verified_slots"].sort()
    whole_sample = [slot for slot, row in ct_rows.items() if row["loopOffsetBytes"] == 0]
    print("bank vs Mesen DIR: %d evidence file(s); slots verified %s; mismatches %d" % (
        dir_crosscheck["checked_files"], dir_crosscheck["verified_slots"],
        len(dir_crosscheck["slot_mismatches"])))
    print("whole-sample loop rows (loopOffsetBytes == 0): %s" % whole_sample)

    results = {}
    if args.skip_shell:
        for effect_id in wanted:
            hardware = hardware_facts(evidence[effect_id])
            results["%02X" % effect_id] = {"effect_id": effect_id, "hardware": hardware,
                                           "verdict": "HARDWARE-ONLY"}
    else:
        if not os.path.exists(args.exe):
            print("sfx_loop_compare: FAIL - no shell at %s" % args.exe, file=sys.stderr)
            return 2
        for index, effect_id in enumerate(wanted, 1):
            if effect_id not in evidence:
                print("[%d/%d] %02X - no Mesen evidence; skipped" % (index, len(wanted), effect_id))
                continue
            print("[%d/%d] %02X (row %d)" % (index, len(wanted), effect_id, row_for_effect(effect_id)),
                  flush=True)
            try:
                recorded = compare_one(effect_id, evidence[effect_id], ct_rows, args, out_dir)
            except Exception as exc:  # noqa: BLE001
                recorded = {"effect_id": effect_id, "effect_id_hex": "0x%02X" % effect_id,
                            "verdict": "SHELL-ERROR", "mismatch_reasons": ["%s: %s" % (type(exc).__name__, exc)]}
            results["%02X" % effect_id] = recorded
            path = os.path.join(out_dir, "%02X.json" % effect_id)
            with open(path, "w", encoding="utf-8") as handle:
                json.dump(recorded, handle, indent=1)
            print("   %s%s" % (recorded["verdict"],
                               "" if not recorded.get("mismatch_reasons") else
                               " - " + "; ".join(recorded["mismatch_reasons"])))
            period = (recorded.get("hardware") or {}).get("looping_voices") or []
            if period:
                pitch = recorded.get("pitch_check") or {}
            if "cents" in pitch:
                print("   pitch: app audible %.1f vs hardware %d (%+.1f cents)%s" % (
                    pitch["app_audible_register"], pitch["hardware_first_register"], pitch["cents"],
                    "" if pitch.get("scored") else " [%s]" % pitch.get("note", "not scored")))
            print("   hardware loops slot(s) %s; periods ms %s; our loop tick %s; render sustained %s" % (
                    (recorded.get("hardware") or {}).get("looped_slots"),
                    [voice.get("loopPeriod_ms") for voice in period],
                    (recorded.get("our_sequence") or {}).get("loop_start_tick"),
                    (recorded.get("our_render") or {}).get("sustained")))

    counts = {}
    for result in results.values():
        key = result.get("verdict", "?")
        counts[key] = counts.get(key, 0) + 1
    summary = {"ids_requested": len(wanted), "counts": counts,
               "dir_crosscheck": dir_crosscheck, "ct_rows": ct_rows,
               "whole_sample_loop_rows": whole_sample, "results": results,
               "command": " ".join(sys.argv)}
    summary_path = os.path.join(out_dir, "_summary.json")
    with open(summary_path, "w", encoding="utf-8") as handle:
        json.dump(summary, handle, indent=1)
    print("\ncounts: %s" % json.dumps(counts))
    mismatches = [(key, result) for key, result in results.items() if result.get("verdict") == "MISMATCH"]
    for key, result in mismatches:
        hardware = result.get("hardware", {})
        print("MISMATCH id 0x%s: hardware slots %s periods %s; our loop tick %s; render %s; reasons: %s" % (
            key, hardware.get("looped_slots"),
            [voice.get("loopPeriod_ms") for voice in hardware.get("looping_voices", [])],
            (result.get("our_sequence") or {}).get("loop_start_tick"),
            {"sustained": (result.get("our_render") or {}).get("sustained"),
             "rms_last": (result.get("our_render") or {}).get("rms_last")},
            "; ".join(result.get("mismatch_reasons", []))))
    print("summary: %s" % summary_path)
    return 0 if not mismatches else 1


if __name__ == "__main__":
    sys.exit(main())
