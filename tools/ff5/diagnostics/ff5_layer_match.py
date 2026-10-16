"""scratch/lead/ff5_layer_match.py -- which of our tracks is which reference-MIDI layer, and do they agree?

WHY IT EXISTS. The Silent Beyond's reports name LAYERS ("the harp", "the strings", "the flute") while the
decoder produces eight numbered tracks, and the reference MIDI's tracks are in another order again. Before
any of those three reports can be checked, the correspondence has to be established rather than assumed.

METHOD. Both sides are PPQN 48, so a layer is matched by its (onset tick, key) sequence allowing ONE global
offset: a constant tick shift and a constant octave transposition. For every (ours, theirs) pair the best
shift is scored by how many notes agree, and the pair with the highest score wins.

USAGE:
    python scratch/lead/ff5_layer_match.py --spc "FF5SNES/218 The Silent Beyond.spc" --midi "I:/Music Work/SPC/ff5/The Silent Beyond.mid"
"""
from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools"))
(Path(__file__).resolve().parent / "_logs").mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(Path(__file__).resolve().parent / "_logs"))

import akseq_mcp_client as mcp  # noqa: E402
import midi_dump  # noqa: E402


def our_notes(exe: str, spc: str) -> dict[int, list[tuple[int, int]]]:
    port = mcp.free_port()
    log = open(Path(__file__).resolve().parent / "_logs" / "ff5_layers.app.log", "w", encoding="utf-8", errors="replace")
    proc = subprocess.Popen([exe, "--spc", spc, "--exit-after", "900000", "--mcp-port", str(port)],
                            stdout=log, stderr=subprocess.STDOUT, text=True, cwd=str(REPO))
    try:
        mcp.wait_for_ready(proc, port, timeout=120.0)
    except mcp.McpError as exc:
        proc.kill()
        raise SystemExit(f"FAIL: {exc}")
    client = mcp.McpClient(port)
    client.initialize()
    out: dict[int, list[tuple[int, int]]] = {}
    try:
        for t in range(8):
            page = client.call("akseq_track", track=t, offset=0, limit=512)
            notes = [(int(e["tick"]), int(e["key"])) for e in page.get("events", [])
                     if e.get("opcode") is not None and e.get("category") == 0 and int(e.get("key", -1)) >= 0]
            out[t] = notes
    finally:
        mcp.terminate(proc)
    return out


def score(a: list[tuple[int, int]], b: list[tuple[int, int]], shift: int, octave: int) -> int:
    keys = {}
    for tick, key in b:
        keys.setdefault(tick, []).append(key + octave * 12)
    hits = 0
    for tick, key in a:
        for other in keys.get(tick - shift, []):
            if other == key:
                hits += 1
                break
    return hits


def best_match(a: list[tuple[int, int]], b: list[tuple[int, int]]):
    best = (0, 0, 0)
    for shift in range(-96, 96, 24):
        for octave in (-2, -1, 0, 1, 2):
            hits = score(a, b, shift, octave)
            if hits > best[0]:
                best = (hits, shift, octave)
    return best


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    ap.add_argument("--spc", required=True)
    ap.add_argument("--midi", required=True)
    a = ap.parse_args()

    ours = our_notes(a.exe, a.spc)
    _fmt, _div, midi = midi_dump.notes(a.midi)
    midi_notes = {t: [(tick, key) for tick, key, _v, _d in sorted(rows)] for t, rows in midi.items()}

    print(f"ours: {len(ours)} track(s)   midi: {len(midi_notes)} track(s)")
    print(f"{'our':>4} {'midi':>5} {'hits':>6} {'of':>5} {'shift':>7} {'oct':>4}")
    for t, mine in sorted(ours.items()):
        if not mine:
            print(f"{t:>4} {'-':>5}  (no notes)")
            continue
        ranked = []
        for u, theirs in midi_notes.items():
            if not theirs:
                continue
            hits, shift, octave = best_match(mine, theirs)
            ranked.append((hits, u, shift, octave, len(theirs)))
        ranked.sort(reverse=True)
        hits, u, shift, octave, total = ranked[0]
        print(f"{t:>4} {u:>5} {hits:>6} {total:>5} {shift:>7} {octave:>4}"
              + ("   <-- WEAK" if hits < 0.5 * min(len(mine), total) else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
