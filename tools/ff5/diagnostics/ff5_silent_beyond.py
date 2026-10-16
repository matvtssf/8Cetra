"""scratch/lead/ff5_silent_beyond.py -- our conversion's notes next to the reference MIDI's, layer by layer.

WHY IT EXISTS. The user's three Silent Beyond items are all about note TIMING on specific layers ("the harp
notes have channels that should be delaying a bit but aren't", "there are string notes that play longer than
they should", "the flute gets stuck in a loop"). A note-by-note comparison against the user's own MIDI is the
cheapest way to see a layer whose onsets or spans disagree, and it needs no emulator.

USAGE:
    python scratch/lead/ff5_silent_beyond.py --spc "FF5SNES/218 The Silent Beyond.spc" --midi "I:/Music Work/SPC/ff5/The Silent Beyond.mid"
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
from collections import Counter
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools"))
(Path(__file__).resolve().parent / "_logs").mkdir(parents=True, exist_ok=True)

import akseq_mcp_client as mcp  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent / "_logs"))
import midi_dump  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    ap.add_argument("--spc", required=True)
    ap.add_argument("--midi", default="")
    ap.add_argument("--tracks", default="all")
    a = ap.parse_args()

    port = mcp.free_port()
    log = open(Path(__file__).resolve().parent / "_logs" / "ff5_sb.app.log", "w", encoding="utf-8", errors="replace")
    proc = subprocess.Popen([str(Path(a.exe)), "--spc", a.spc, "--exit-after", "900000",
                             "--mcp-port", str(port)],
                            stdout=log, stderr=subprocess.STDOUT, text=True, cwd=str(REPO))
    try:
        mcp.wait_for_ready(proc, port, timeout=120.0)
    except mcp.McpError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        proc.kill()
        return 3
    client = mcp.McpClient(port)
    client.initialize()

    ours: dict[int, list[tuple[int, int, int]]] = {}
    try:
        status = client.status()
        print("status:", json.dumps(status)[:400])
        for t in range(8):
            page = client.call("akseq_track", track=t, offset=0, limit=512)
            events = page.get("events", page.get("track", {}).get("events", []))
            notes = []
            for e in events:
                if e.get("category") == "Note" or e.get("category") == 0:
                    notes.append((int(e.get("tick", 0)), int(e.get("key", 0)), int(e.get("deltaTime", 0))))
            ours[t] = notes
            print(f"  our track {t}: {len(notes)} note(s) on the first page, keys "
                  f"{sorted({k for _, k, _ in notes})[:12]}")
    finally:
        # the page is capped at 512 events, so this is a first-page view and is labelled as one
        mcp.terminate(proc)

    if a.midi:
        fmt, division, midi_notes = midi_dump.notes(a.midi)
        print(f"\nreference MIDI {a.midi}: division {division}")
        for ti in sorted(midi_notes):
            rows = sorted(midi_notes[ti])
            lengths = Counter(d for _, _, _, d in rows)
            print(f"  midi track {ti}: {len(rows)} notes, onsets "
                  f"{[t for t, _, _, _ in rows[:8]]}, span {rows[0][0]}..{rows[-1][0]}"
                  f", dur modes {lengths.most_common(4)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
