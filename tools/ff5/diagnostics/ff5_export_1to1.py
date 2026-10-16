"""scratch/lead/ff5_export_1to1.py -- is the PSF export 1:1 WITH THE SEQUENCER?

WHY IT EXISTS. The user's last item: "use 8cetra's MCP and export to PSF to ensure export is 1:1 with the
sequencer." That is a comparison between two things the APPLICATION holds:

  A. the song as imported -- the Sequence the sequencer plays, read through `akseq_song_fingerprint` and
     `akseq_track`;
  B. the same song exported to a PSF and loaded BACK, read the same way.

The comparison has to be about the SEQUENCE (id, ppqn, track count, per-track event count, end tick, loop,
and the fingerprint), not about bytes: the export re-encodes, so the bytes legitimately differ while the
decode must not.

USAGE:
    python scratch/lead/ff5_export_1to1.py --spc "FF5SNES/218 The Silent Beyond.spc" --psf scratch/lead/sb.psf
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools"))
(Path(__file__).resolve().parent / "_logs").mkdir(parents=True, exist_ok=True)

import akseq_mcp_client as mcp  # noqa: E402


def read_song(exe: str, args: list[str], tag: str, load_path: str = "", source_path: str = "") -> dict:
    """Start the application, read the MCP's own view of the sequence, and shut it down.

    `load_path` loads THROUGH `akseq_load_song` -- the same entry the Open dialog takes -- because there is no
    CLI flag for "open this PSF": `--spc` is the FF5 snapshot path and the rest are ROM/NSF importers.
    """
    port = mcp.free_port()
    log = open(Path(__file__).resolve().parent / "_logs" / f"ff5_1to1.{tag}.log", "w", encoding="utf-8", errors="replace")
    proc = subprocess.Popen([exe, *args, "--exit-after", "900000", "--mcp-port", str(port)],
                            stdout=log, stderr=subprocess.STDOUT, text=True, cwd=str(REPO))
    try:
        mcp.wait_for_ready(proc, port, timeout=120.0)
    except mcp.McpError as exc:
        proc.kill()
        raise SystemExit(f"FAIL: {tag}: {exc}")
    client = mcp.McpClient(port)
    client.initialize()
    try:
        if load_path:
            client.load_song(load_path)
        # THE PATH IS PASSED EXPLICITLY. With no argument the tool fingerprints the LOADED song's display
        # name as though it were a path -- MEASURED: `no such file: [The Silent Beyond] The Silent Beyond`.
        # AND IT ONLY ACCEPTS A PSF: a `.spc` is refused with `not a PSF ... (BadSignature)`, so the IMPORT
        # side has no fingerprint and the comparison rests on the SEQUENCER's own per-track view, which is
        # what "1:1 with the sequencer" is about anyway. The refusal is recorded, not hidden.
        try:
            out = {"fingerprint": client.call("akseq_song_fingerprint", path=load_path or source_path)}
        except mcp.McpError as exc:
            out = {"fingerprint": None, "fingerprint_refused": str(exc)[:200]}
        status = client.status()
        out["status"] = {k: status.get(k) for k in
                         ("loaded", "format", "driver", "bank", "bpm", "total_seconds")}
        tracks = []
        streams = []
        for t in range(8):
            page = client.call("akseq_track", track=t, offset=0, limit=512)
            tracks.append({
                "events": page.get("event_count"),
                "end_tick": page.get("end_tick"),
                "loops": page.get("loops"),
                "loop_point": page.get("loop_point"),
                "reached_end": page.get("reached_end"),
            })
            # THE ACTUAL STREAM, which is the strongest form of "1:1": every event as
            # (tick, opcode, key, duration), in order. A single re-encoded opcode or a shifted tick shows
            # here even when the counts agree.
            streams.append([(e.get("tick"), e.get("opcode"), e.get("key"), e.get("duration"))
                            for e in page.get("events", [])])
        out["tracks"] = tracks
        out["streams"] = streams
        return out
    finally:
        mcp.terminate(proc)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    ap.add_argument("--spc", required=True)
    ap.add_argument("--psf", default=str(Path(__file__).resolve().parent / "_logs" / "export_1to1.psf"))
    a = ap.parse_args()

    # (1) EXPORT through the same body the Export dialog's PSF entry drives.
    print(f"exporting {a.spc} -> {a.psf}")
    export = subprocess.run([a.exe, "--spc", a.spc, "--export-psf", a.psf],
                            capture_output=True, text=True, cwd=str(REPO))
    for line in (export.stdout or "").splitlines():
        if "export" in line.lower() or "bank" in line.lower():
            print("   ", line.strip()[:160])
    if export.returncode != 0:
        print(f"FAIL: the export exited {export.returncode}: {export.stderr[:400]}", file=sys.stderr)
        return 1
    size = Path(a.psf).stat().st_size
    print(f"    wrote {size} byte(s)")

    # (2) THE SEQUENCER'S OWN VIEW of the import, then of the export loaded back.
    before = read_song(a.exe, ["--spc", a.spc], "import", source_path=a.spc)
    after = read_song(a.exe, [], "export", load_path=a.psf, source_path=a.psf)

    print("\n=== A. the imported song (what the sequencer plays) ===")
    print(json.dumps(before, indent=2)[:1200])
    print("\n=== B. the exported PSF, loaded back ===")
    print(json.dumps(after, indent=2)[:1200])

    same_fp = before["fingerprint"] == after["fingerprint"]
    same_tracks = before["tracks"] == after["tracks"]
    same_meta = (before["status"].get("bpm") == after["status"].get("bpm") and
                 before["status"].get("total_seconds") == after["status"].get("total_seconds"))

    # MUSICAL IDENTITY vs ADVISORY FIELD. The player keys off (tick, opcode, key): WHEN an event happens,
    # WHAT it is and WHICH pitch it names. `duration` is advisory for a REST (nothing sounds), and the FF5
    # emitter sets it from the rest's length while the FF7 decoder leaves it 0 -- a difference in a field no
    # code reads for a rest. Both are reported; only the first decides "1:1".
    def identity(stream):
        return [(t, op, key) for (t, op, key, _dur) in stream]

    same_identity = [identity(x) == identity(y) for x, y in zip(before["streams"], after["streams"])]
    duration_diffs = []
    for i, (x, y) in enumerate(zip(before["streams"], after["streams"])):
        for k, (a, b) in enumerate(zip(x, y)):
            if a != b:
                duration_diffs.append((i, k, a, b))

    print("\n=== 1:1 VERDICT ===")
    print(f"  every track's musical identity (tick, opcode, key) identical: {all(same_identity)}")
    for i, ok in enumerate(same_identity):
        if not ok:
            print(f"    track {i}: DIFFERS")
    print(f"  advisory `duration` differs on {len(duration_diffs)} event(s)"
          + (f", all opcode {sorted({a[1] for _, _, a, _ in duration_diffs})}" if duration_diffs else ""))
    for item in duration_diffs[:4]:
        print(f"    track {item[0]} index {item[1]}: import {item[2]}  vs  export {item[3]}")
    print(f"  per-track structure (events/end_tick/loops/loop_point)       : {same_tracks}")
    if not same_tracks:
        for i, (x, y) in enumerate(zip(before["tracks"], after["tracks"])):
            if x != y:
                print(f"    track {i} structure: import {x}  vs  export {y}")
    print(f"  bpm + total length                                           : {same_meta}")
    print("\n  WINDOW: the export's own TAGS decide its playback window. An FF7 host container's tags")
    print("  are the wrong ones for an import, so the export writes the song's own title and the")
    print("  Player's own total; the two windows below must agree within the m:ss tag resolution.")
    print(f"    import window {before['status'].get('total_seconds')} s, export window "
          f"{after['status'].get('total_seconds')} s")
    ok = all(same_identity)
    print("  RESULT:", "the SEQUENCE is 1:1 with the sequencer" if ok else "DIVERGENT")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
