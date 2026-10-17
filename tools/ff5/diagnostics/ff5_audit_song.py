"""Audit one FF5 song against its VGMTrans reference MIDI, through the app's own MCP.

WHY IT EXISTS. "Pirates Ahoy's track is completely desync'd and broken" and "Royal Palace is Royally
Broken" are claims about the WHOLE song, and the only reference for what the cartridge plays is the MIDI
VGMTrans exports from the same `.spc`. This tool reads EVERY event of every track through the app's MCP
(paging, not the first 512), reads the reference MIDI, pairs our tracks with the MIDI's (a 9/10/11-track
MIDI has a conductor track; an 8-track one has none), and reports per track: our note count, the MIDI's,
the match at shift 0 and octave 0, the BEST match over one global tick shift and octave, and the first
note tick on each side. A track whose best shift is not 0 is the desync signature; a track that matches
only at octave -1/+1 is a register defect.

The 2026-10-17 round used it to measure the six song defects (docs/44 section 14): Royal Palace went from
60 decoded notes to 800, Pirates Ahoy from a weak layer match to 1,130 of 1,130.

USAGE:
    python tools/ff5/diagnostics/ff5_audit_song.py --spc "FF5SNES/110 Pirates Ahoy!.spc" ^
        --midi "I:/music work/spc/ff5/Pirates Ahoy!.mid"
    ... add --exe build-ui/ui/akseq-verify.exe to audit a binary built beside a running app.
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


def app_view(exe: str, spc: str):
    port = mcp.free_port()
    log = open(REPO / "scratch" / "ff5_audit.app.log", "w", encoding="utf-8", errors="replace")
    proc = subprocess.Popen([exe, "--spc", spc, "--exit-after", "900000", "--mcp-port", str(port)],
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


def best_match(ours, ref, max_shift=192):
    best = (0, 0, 0)
    for shift in range(-max_shift, max_shift + 1):
        for octave in (-2, -1, 0, 1, 2):
            hits = score(ours, ref, shift, octave)
            if hits > best[0]:
                best = (hits, shift, octave)
    return best


def run(exe: str, spc: str, midi: str):
    status, tracks, err = app_view(exe, spc)
    if err:
        print(err)
        return 1
    print("app: bpm %s  total %s s  loop %s %s..%s  last_tick %s" % (
        status.get("bpm"), status.get("total_seconds"), status.get("has_loop"),
        status.get("loop_start_tick"), status.get("loop_end_tick"), status.get("last_tick")))
    fmt, div, midi_notes = midi_dump.notes(midi)
    offset = 1 if not midi_notes.get(0) and midi_notes.get(1) else 0
    print("midi: division %s, %d track(s), note-track offset %d" % (div, len(midi_notes), offset))
    total_ours = total_ref = total_hit0 = 0
    for t in range(8):
        mine = tracks[t]["notes"]
        ref = sorted((tick, key) for tick, key, _v, _d in midi_notes.get(t + offset, []))
        total_ours += len(mine)
        total_ref += len(ref)
        hit0 = score(mine, ref, 0, 0)
        total_hit0 += hit0
        best = best_match(mine, ref) if ref and mine else (0, 0, 0)
        first_ours = mine[0][0] if mine else -1
        first_ref = ref[0][0] if ref else -1
        print("  t%d: ours %4d notes  mex %4d ev  end %5d  midi %4d  hit@0 %4d  best %4d shift %+d oct %+d  "
              "first %d vs %d" % (t, len(mine), tracks[t]["events"], tracks[t]["end_tick"], len(ref), hit0,
                                  best[0], best[1], best[2], first_ours, first_ref))
    print("TOTAL: ours %d, midi %d, hit@0 %d" % (total_ours, total_ref, total_hit0))
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    ap.add_argument("--spc", required=True)
    ap.add_argument("--midi", required=True)
    a = ap.parse_args()
    return run(a.exe, a.spc, a.midi)


if __name__ == "__main__":
    sys.exit(main())
