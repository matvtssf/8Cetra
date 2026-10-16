"""scratch/lead/ff5_loops.py -- the CONVERTED sequence's loop structure, track by track.

WHY IT EXISTS. The source's loop commands are visible in the decoder's own event dump (`ff5_dump src`), and
the converted `0xC8`/`0xC9`/`0xCA` are what the player actually obeys. The user's Silent Beyond report names a
layer that "gets stuck in a loop", so the two have to be read side by side, track for track.

USAGE: python scratch/lead/ff5_loops.py --spc "FF5SNES/218 The Silent Beyond.spc"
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


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    ap.add_argument("--spc", required=True)
    a = ap.parse_args()

    port = mcp.free_port()
    log = open(Path(__file__).resolve().parent / "_logs" / "ff5_loops.app.log", "w", encoding="utf-8", errors="replace")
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
    try:
        status = client.status()
        print(f"bpm {status.get('bpm')}  total_seconds {status.get('total_seconds')}")
        print(f"{'track':>5} {'events':>7} {'end_tick':>9} {'loops':>6} {'loop_point':>10}  loop opcodes")
        for t in range(8):
            page = client.call("akseq_track", track=t, offset=0, limit=512)
            events = page.get("events", [])
            loops = [(e["tick"], e["mnemonic"]) for e in events
                     if e.get("opcode") in (0xC8, 0xC9, 0xCA)]
            print(f"{t:>5} {page.get('event_count'):>7} {page.get('end_tick'):>9} "
                  f"{str(page.get('loops')):>6} {page.get('loop_point'):>10}  {loops[:4]}")
    finally:
        mcp.terminate(proc)
    return 0


if __name__ == "__main__":
    sys.exit(main())
