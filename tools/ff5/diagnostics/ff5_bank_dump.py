"""scratch/lead/ff5_bank_dump.py -- the articulation table an FF5 export actually carries.

WHY IT EXISTS. `akseq_bank` returns one JSON blob per file; the question this round is a comparison of
NUMBERS (which unity key does each articulation carry, and what pitch does that imply for a given key), and
that is easier to read as a table than as nested JSON.

USAGE:
    python scratch/lead/ff5_bank_dump.py scratch/lead/battle.psf [--key 56]
"""
from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools"))
(Path(__file__).resolve().parent / "_logs").mkdir(parents=True, exist_ok=True)

import akseq_mcp_client as mcp  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("path")
    ap.add_argument("--key", type=int, default=-1, help="print the pitch this articulation gives for a key")
    ap.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    a = ap.parse_args()

    port = mcp.free_port()
    proc, client, line = mcp.spawn(Path(a.exe), ["--exit-after", "60000"], port, timeout=90.0)
    try:
        bank = client.call("akseq_bank", path=a.path)
    finally:
        mcp.terminate(proc)

    entries = bank.get("entries", [])
    print(f"{len(entries)} articulation(s), {bank.get('sample_bytes')} sample bytes")
    print(f"{'idx':>4} {'start':>7} {'loop':>7} {'size':>6} {'unity':>6} {'adsr'}")
    for e in entries:
        extra = ""
        if a.key >= 0:
            pitch = 4096.0 * math.pow(2.0, (a.key - e["unity_key"]) / 12.0)
            extra = f"  pitch({a.key})=${int(round(pitch)):04X}"
        print(f"{e['index']:>4} {e['start_block']:>7} {e['loop_block']:>7} {e['size']:>6} "
              f"{e['unity_key']:>6} {e['adsr']}{extra}")
    keys = sorted({e["unity_key"] for e in entries})
    print(f"\ndistinct unity keys: {keys}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
