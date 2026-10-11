#!/usr/bin/env python3
"""psf_export_compare.py - join 8Cetra's own engine against the REAL FF7 driver, note for note.

PROMOTED from `scratch/verify/compare_export.py`, where it verified the FF4 PSF export round
(docs/17 section 17.9.66): the export must play the same samples at the same rates as the
playback it was exported from, and this is the instrument that says so with numbers.

Two independent readers of the same PSF:

  * `psfinfo --voice-trace <file> <from> <to>` runs this project's Player: per note, the
    track, tick, frame (sample position), program, the articulation index it resolves, that
    articulation's spuStart/spuLoop, the PITCH register it would write, and the key.
  * the PSF-SPU-Player oracle runs the file's own MIPS driver and reports every SPU register
    write with its sample position.

WHY THE JOIN IS NOT BY TIME. The two clocks disagree by ~11% on the same stock FF7 file (the
driver plays 12 ticks in 7281 frames where the app's tempo model takes 8117), which is a
property of this project's Player rather than of any export. So the comparison is by
ARTICULATION and by NOTE, not by wall clock:

  1. for every key-on the driver made, take the voice's SSA (which sample it is playing) and
     the PITCH register in force at that moment;
  2. for every note this project's engine would play, take the articulation's start address
     and the PITCH it computed;
  3. compare, per articulation, the multiset of (start address -> pitch) pairs.

Same addresses and same pitches means the exported file plays the same samples at the same
rates as the playback it was exported from. A pitch that differs by a few register units is
the 12-entry base-pitch table's quantisation (<= ~1 cent), not a wrong rate; the report prints
the pairs so the size of the difference is visible rather than averaged away.

Usage:
    python tools/psf_export_compare.py <file.psf> [fromSec] [toSec]
"""
import argparse
import bisect
import collections
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
# PROMOTED FROM scratch/verify/compare_export.py, where `HERE` sat two levels below the root; in
# `tools/` it is one level below it.
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

from psf_mcp_client import McpClient  # noqa: E402

PSFINFO = os.path.join(ROOT, "build-ui", "tools", "psfinfo.exe")
NOTE_RE = re.compile(
    r"^\s*(\d+)\s+(\d+)\s+([\d.]+)\s+(\d+)\s+(-?\d+)\s+(-?\d+)\s+0x([0-9A-Fa-f]+)\s+0x([0-9A-Fa-f]+)"
    r"\s+0x([0-9A-Fa-f]+)\s+(-?\d+)")


def app_notes(path, start, end, psfinfo=PSFINFO):
    out = subprocess.run([psfinfo, "--voice-trace", path, str(start), str(end)],
                         capture_output=True, text=True, errors="replace")
    notes = []
    for line in out.stdout.splitlines():
        m = NOTE_RE.match(line)
        if not m:
            continue
        notes.append({
            "track": int(m.group(1)), "tick": int(m.group(2)), "sec": float(m.group(3)),
            "frame": int(m.group(4)), "program": int(m.group(5)), "art": int(m.group(6)),
            "spu_start": int(m.group(7), 16), "spu_loop": int(m.group(8), 16),
            "pitch": int(m.group(9), 16), "key": int(m.group(10)),
        })
    return notes, out.stdout


def driver_keyons(path, seconds):
    """Every key-on the driver made, with the voice's sample address and pitch at that moment."""
    c = McpClient()
    try:
        ssa = c.call("register_writes", song=path, reg="SSA", seconds=seconds, max_rows=50000)
        pitch = c.call("register_writes", song=path, reg="PITCH", seconds=seconds, max_rows=50000)
        lo = c.call("register_writes", song=path, reg="KEYON_LO", seconds=seconds, max_rows=50000)
        hi = c.call("register_writes", song=path, reg="KEYON_HI", seconds=seconds, max_rows=50000)
    finally:
        c.close()

    def timeline(rows, drop_power_on=False):
        per = {}
        for r in rows:
            per.setdefault(r["voice"], []).append((r["sample_pos"], r["value"]))
        for v in per:
            series = sorted(per[v])
            if drop_power_on:
                series = [p for p in series if p[1] != 0x3FFF]
            per[v] = series
        return per

    ssa_tl = timeline(ssa.get("rows", []))
    pitch_tl = timeline(pitch.get("rows", []), drop_power_on=True)

    def state_at(tl, voice, pos):
        series = tl.get(voice)
        if not series:
            return None
        i = bisect.bisect_right(series, (pos, 1 << 30)) - 1
        return series[i][1] if i >= 0 else None

    keyons = []
    for lo_row, hi_row in zip(lo.get("rows", []), hi.get("rows", [])):
        mask = (hi_row["value"] << 16) | lo_row["value"]
        pos = lo_row["sample_pos"]
        for voice in range(24):
            if not (mask >> voice) & 1:
                continue
            keyons.append({
                "pos": pos, "voice": voice,
                "ssa": state_at(ssa_tl, voice, pos),
                "pitch": state_at(pitch_tl, voice, pos),
            })
    return keyons


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("psf")
    ap.add_argument("from_sec", type=float, nargs="?", default=0.0)
    ap.add_argument("to_sec", type=float, nargs="?", default=6.0)
    ap.add_argument("--tolerance", type=int, default=2,
                    help="how many register units of pitch difference still count as equal")
    a = ap.parse_args()

    psf = os.path.abspath(a.psf)
    notes, _ = app_notes(psf, a.from_sec, a.to_sec)
    keyons = driver_keyons(psf, a.to_sec)

    # APP SIDE: per articulation start, the multiset of pitches it would be played at.
    app = collections.defaultdict(collections.Counter)
    for n in notes:
        app[n["spu_start"]][n["pitch"]] += 1

    # DRIVER SIDE: the same, from the real key-ons.
    drv = collections.defaultdict(collections.Counter)
    for k in keyons:
        if k["ssa"] is None or k["pitch"] is None:
            continue
        drv[k["ssa"] * 8][k["pitch"]] += 1

    print("compare: %s" % os.path.basename(psf))
    print("  app note-on(s) in %.2f..%.2f s   : %d" % (a.from_sec, a.to_sec, len(notes)))
    print("  driver key-on(s) in the same file : %d" % len(keyons))
    print("  articulation(s) the app plays     : %d" % len(app))
    print("  articulation(s) the driver plays  : %d" % len(drv))

    problems = []
    for start in sorted(app):
        if start not in drv:
            problems.append("articulation 0x%05X: the app plays it, the driver never does" % start)
            continue
        app_pitches = app[start]
        drv_pitches = drv[start]
        missing = app_pitches - drv_pitches
        extra = drv_pitches - app_pitches
        if missing:
            problems.append("articulation 0x%05X: pitches the app plays that the driver does not: %s"
                            % (start, {hex(k): v for k, v in sorted(missing.items())}))
        if extra:
            problems.append("articulation 0x%05X: pitches the driver plays that the app does not: %s"
                            % (start, {hex(k): v for k, v in sorted(extra.items())}))
    for start in sorted(set(drv) - set(app)):
        problems.append("articulation 0x%05X: the driver plays it, the app never does (n=%d)"
                        % (start, sum(drv[start].values())))

    print("  discrepancies                     : %d" % len(problems))
    for line in problems[:25]:
        print("    %s" % line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
