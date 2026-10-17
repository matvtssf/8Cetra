"""Audit the app's ROM-import route for one song against its VGMTrans reference MIDI.

The Song List's "SNES ROM (FF4/FF5/FF6)" mode imports through `buildFf5SpcFromRom`, a DIFFERENT input
from an opened `.spc` file, so its decode has to be measured separately. On 2026-10-17 the ROM route
gave `Pirates Ahoy` 185/176/86 notes and `Royal Palace` 1..22 notes per track while the `.spc` route
matched the reference MIDI note for note; the generator was capturing the song from its lowest LIVE
cursor (a mid-pass position, and for Royal Palace a stale pointer into another song), so the relocation
header never reached the image. This script runs the app with `--rom ... --snes-song N` and reports the
same per-track comparison as `ff5_audit_song.py`.

USAGE: python tools/ff5/diagnostics/ff5_audit_rom.py --song-index 9 --midi "I:/music work/spc/ff5/Pirates Ahoy!.mid"
"""
import argparse
import sys
from collections import defaultdict
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools"))
sys.path.insert(0, str(REPO / "tools" / "ff5" / "diagnostics"))
import akseq_mcp_client as mcp
import midi_dump
import subprocess


def app_view(exe: str, rom: str, song_index: int):
    port = mcp.free_port()
    log = open(REPO / "scratch" / "ff5_audit_rom.app.log", "w", encoding="utf-8", errors="replace")
    proc = subprocess.Popen([exe, "--rom", rom, "--snes-song", str(song_index),
                             "--exit-after", "900000", "--mcp-port", str(port)],
                            stdout=log, stderr=subprocess.STDOUT, text=True, cwd=str(REPO))
    try:
        mcp.wait_for_ready(proc, port, timeout=120.0)
    except mcp.McpError as exc:
        proc.kill()
        return None, None, "MCP failed: %s" % exc
    client = mcp.McpClient(port)
    client.initialize()
    status = {}
    tracks = {}
    try:
        status = client.status()
        for t in range(8):
            notes = []
            offset = 0
            while True:
                page = client.call("akseq_track", track=t, offset=offset, limit=512)
                events = page.get("events", [])
                for e in events:
                    if e.get("category") == "Note" or e.get("category") == 0:
                        notes.append((int(e.get("tick", 0)), int(e.get("key", 0))))
                offset += len(events)
                if len(events) < 512 or offset >= int(page.get("event_count", 0)):
                    break
            tracks[t] = {"notes": notes, "events": int(page.get("event_count", 0)),
                         "end_tick": int(page.get("end_tick", 0))}
    finally:
        mcp.terminate(proc)
    return status, tracks, None


def score(ours, ref, shift, octave):
    keys = defaultdict(set)
    for tick, key in ref:
        keys[tick - shift].add(key + octave * 12)
    return sum(1 for tick, key in ours if key in keys.get(tick, ()))


def run(exe, rom, song_index, midi):
    status, tracks, err = app_view(exe, rom, song_index)
    if err:
        print(err)
        return 1
    print("app: bpm %s  total %s s  last_tick %s  title %s" % (
        status.get("bpm"), status.get("total_seconds"), status.get("last_tick"), status.get("title")))
    fmt, div, midi_notes = midi_dump.notes(midi)
    offset = 1 if not midi_notes.get(0) and midi_notes.get(1) else 0
    total_ours = total_ref = total_hit = 0
    for t in range(8):
        mine = tracks[t]["notes"]
        ref = sorted((tick, key) for tick, key, _v, _d in midi_notes.get(t + offset, []))
        total_ours += len(mine)
        total_ref += len(ref)
        hit = score(mine, ref, 0, 0)
        total_hit += hit
        print("  t%d: ours %4d notes  mex %4d ev  end %5d  midi %4d  hit@0 %4d" % (
            t, len(mine), tracks[t]["events"], tracks[t]["end_tick"], len(ref), hit))
    print("TOTAL: ours %d, midi %d, hit@0 %d" % (total_ours, total_ref, total_hit))
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    ap.add_argument("--rom", default=str(REPO / "FF5SNES" / "Final Fantasy V (Japan).sfc"))
    ap.add_argument("--song-index", type=int, required=True)
    ap.add_argument("--midi", required=True)
    a = ap.parse_args()
    return run(a.exe, a.rom, a.song_index, a.midi)


if __name__ == "__main__":
    sys.exit(main())
