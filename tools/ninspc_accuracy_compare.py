# ninspc_accuracy_compare.py - the N-SPC import accuracy comparison the user asked for
# (2026-10-22, docs/132 section 6): the SAME song played by the SNES's own driver through
# headless Mesen 2 and by 8Cetra's Player through the N-SPC playback bridge, compared as audio.
#
# THE MEASUREMENT, and what it can and cannot say:
#   * Mesen plays the real ActRaiser driver; 8Cetra plays the bridged FF7-shaped model on the PSX
#     chip model. The waveforms will never be identical (different chip, different envelopes);
#     what MUST agree is the MUSIC: onset times (the tempo law end to end) and the pitch field.
#   * The comparison: per 0.5 s window over the first 30 s, RMS onset times and the dominant
#     zero-crossing pitch of the mix. Reported side by side, with the timing error in ms.
#
# Usage:
#   python tools/ninspc_accuracy_compare.py <spc> <mesen_wav> <out_prefix> [--seconds 30]
#
# Requires: a headless Mesen already PLAYING the same .spc (tools/mesen_launch.ps1), whose WAV was
# captured by start_recording/stop_recording; the 8Cetra render runs through this script via the
# app's own MCP (akseq_render), so the app must be built (build-ui/ui/akseq-qt.exe).

import argparse
import json
import math
import struct
import subprocess
import sys
import time
import wave
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(HERE))

from akseq_mcp_client import spawn, terminate  # noqa: E402

DEFAULT_EXE = REPO / "build-ui" / "ui" / "akseq-qt.exe"


def read_wav(path):
    with wave.open(str(path), "rb") as w:
        channels = w.getnchannels()
        rate = w.getframerate()
        width = w.getsampwidth()
        frames = w.getnframes()
        raw = w.readframes(frames)
    assert width == 2, "16-bit PCM expected"
    count = len(raw) // 2
    samples = struct.unpack("<%dh" % count, raw[: count * 2])
    if channels > 1:
        mono = [sum(samples[i : i + channels]) / channels for i in range(0, count, channels)]
    else:
        mono = list(samples)
    return mono, rate


def windows(samples, rate, seconds, step=0.5):
    size = int(rate * step)
    out = []
    for start in range(0, min(len(samples), int(rate * seconds)), size):
        chunk = samples[start : start + size]
        if len(chunk) < size // 2:
            break
        rms = math.sqrt(sum(float(x) * float(x) for x in chunk) / len(chunk))
        # dominant pitch through zero crossings, on the sign-agreement subset to reject noise
        crossings = 0
        last_sign = 0
        for x in chunk:
            sign = 1 if x > 0 else (-1 if x < 0 else 0)
            if sign != 0 and last_sign != 0 and sign != last_sign:
                crossings += 1
            if sign != 0:
                last_sign = sign
        hz = crossings / (2.0 * step) if crossings else 0.0
        out.append({"t": start / rate, "rms": rms, "hz": hz})
    return out


def onsets(wins, threshold_factor=2.5):
    events = []
    prev = 0.0
    for w in wins:
        if w["rms"] > prev * threshold_factor and w["rms"] > 100.0:
            events.append(w["t"])
        prev = w["rms"]
    return events


def nearest(target, candidates):
    best, err = None, None
    for c in candidates:
        e = abs(c - target)
        if err is None or e < err:
            best, err = c, e
    return best, err


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("spc")
    parser.add_argument("mesen_wav")
    parser.add_argument("prefix")
    parser.add_argument("--seconds", type=float, default=30.0)
    parser.add_argument("--exe", default=str(DEFAULT_EXE))
    args = parser.parse_args()

    # ---- the 8Cetra side: open the SPC, render the same window through the bridge -----------------
    out_wav = args.prefix + "_8cetra.wav"
    report_path = args.prefix + "_compare.json"
    process, client, _ = spawn(Path(args.exe), ["--spc", str(Path(args.spc))], 43110)
    try:
        status = client.call("akseq_status", {})
        rendered = client.call(
            "akseq_render",
            {"from_seconds": 0.0, "to_seconds": float(args.seconds), "path": str(Path(out_wav).resolve())},
        )
    finally:
        terminate(process)
    print("status driver:", status.get("driver"), "| output target:", status.get("outputDriver"))
    print("render:", json.dumps(rendered)[:200])

    ours, our_rate = read_wav(out_wav)
    theirs, their_rate = read_wav(args.mesen_wav)
    our_wins = windows(ours, our_rate, args.seconds)
    their_wins = windows(theirs, their_rate, args.seconds)
    our_onsets = onsets(our_wins)
    their_onsets = onsets(their_wins)

    report = {
        "spc": args.spc,
        "mesen_wav": args.mesen_wav,
        "our_rate": our_rate,
        "their_rate": their_rate,
        "our_onsets": our_onsets,
        "their_onsets": their_onsets,
        "windows": {"ours": our_wins, "theirs": their_wins},
    }
    print("onsets: 8cetra %d, mesen %d" % (len(our_onsets), len(their_onsets)))
    matched = []
    for t in their_onsets:
        best, err = nearest(t, our_onsets)
        matched.append({"mesen": t, "8cetra": best, "error_s": err})
        print("  onset mesen %.2fs vs 8cetra %.2fs (err %.0f ms)" % (t, best if best is not None else -1, (err or 0) * 1000))
    report["matched_onsets"] = matched
    errors = [m["error_s"] for m in matched if m["error_s"] is not None]
    if errors:
        errors.sort()
        print("onset error: median %.0f ms, worst %.0f ms over %d event(s)" % (
            errors[len(errors) // 2] * 1000, errors[-1] * 1000, len(errors)))
    # pitch agreement on windows where BOTH mixes are loud and one is stable
    both = [(a, b) for a, b in zip(our_wins, their_wins) if a["rms"] > 300 and b["rms"] > 300]
    cents = []
    for a, b in both:
        if a["hz"] > 30 and b["hz"] > 30:
            cents.append(1200.0 * math.log2(a["hz"] / b["hz"]))
    if cents:
        cents.sort()
        print("mix pitch: median %+.0f cents, spread %d window(s)" % (cents[len(cents) // 2], len(cents)))
        report["pitch_cents_median"] = cents[len(cents) // 2]
    with open(report_path, "w", encoding="utf-8") as f:
        json.dump(report, f)
    print("report:", report_path)




# ---- the cue-level phase: the oracle's KON register edges vs 8Cetra's note-on cues ---------------
#
# The mix comparison above says little: a dense mix's zero-crossing pitch is not a voice, and an
# RMS onset is not a note. THIS phase compares the music itself - the driver's key-on events
# (S-DSP KON register, read per poll from the oracle) against the Player's own note-on cues
# (frame-stamped, with the voice they landed on). Both sides are wall-clock seconds.

def mesen_keyons(port, seconds, poll=0.02):
    import socket
    sock = socket.create_connection(("127.0.0.1", port), timeout=10.0)
    sock.settimeout(10.0)
    state = {"n": 0, "buf": b""}

    def call(method, **params):
        state["n"] += 1
        req = {"id": state["n"], "method": method}
        req.update(params)
        wire = json.dumps(req).encode("utf-8") + b"\x0a"
        sock.sendall(wire)
        newline = b"\x0a"
        while newline not in state["buf"]:
            chunk = sock.recv(1 << 20)
            if not chunk:
                raise RuntimeError("mesen closed")
            state["buf"] += chunk
        line, state["buf"] = state["buf"].split(newline, 1)
        return json.loads(line).get("result") or {}

    events = []
    prev = 0
    t0 = time.time()
    while time.time() - t0 < seconds:
        result = call("read_memory", address=0x4C, size=1, memory_type=23)
        data = result.get("data")
        if data:
            kon = data[0]
            fresh = kon & ~prev
            if fresh:
                now = time.time() - t0
                for voice in range(8):
                    if fresh & (1 << voice):
                        events.append({"t": now, "voice": voice, "kon": kon})
            prev = kon
        time.sleep(poll)
    sock.close()
    return events


def cue_keyons(port_http, seconds, exe, spc):
    process, client, _ = spawn(Path(exe), ["--spc", str(Path(spc))], port_http)
    try:
        client.call("akseq_play", {})
        time.sleep(seconds)
        log = client.call("akseq_cue_log", {"limit": 512})
        records = log.get("records", [])
        ons = [r for r in records if r.get("cue") == "note" or r.get("kind") == "note"]
        if not ons:
            ons = records
        return ons, log
    finally:
        terminate(process)

if __name__ == "__main__":
    main()
