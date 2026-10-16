"""scratch/lead/ff5_mcp.py -- drive 8Cetra's own MCP (docs/47) for an FF5 song.

WHY IT EXISTS. `akseq_render`, `akseq_analyze`, `akseq_cue_log` and `akseq_spu_log` are the only instruments
that can answer "the notes go to another pitch" about the SEQUENCER (not about a decode on paper), and the
shipped client has no way to pass `--spc`/`--rom` to the application it spawns. This is that wrapper.

USAGE:
    python scratch/lead/ff5_mcp.py --spc "FF5SNES/107 The Battle.spc" --render 0 8 out.wav
    python scratch/lead/ff5_mcp.py --spc ... --call akseq_snapshot
    python scratch/lead/ff5_mcp.py --spc ... --cue 0 40
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools"))
(Path(__file__).resolve().parent / "_logs").mkdir(parents=True, exist_ok=True)

import akseq_mcp_client as mcp  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    ap.add_argument("--spc", default="")
    ap.add_argument("--rom", default="")
    ap.add_argument("--snes-song", type=int, default=-1)
    ap.add_argument("--rail", type=int, default=0)
    ap.add_argument("--render", nargs=3, metavar=("FROM", "TO", "PATH"), default=None)
    ap.add_argument("--render-windows", type=int, default=8)
    ap.add_argument("--cue", nargs=2, metavar=("SINCE", "LIMIT"), default=None)
    ap.add_argument("--call", default="")
    ap.add_argument("--args", default="{}")
    ap.add_argument("--modulation", action="store_true")
    ap.add_argument("--track", type=int, default=-1)
    ap.add_argument("--spu", nargs=2, metavar=("SINCE", "LIMIT"), default=None)
    ap.add_argument("--play-seconds", type=float, default=0.0)
    ap.add_argument("--json-out", default="")
    # ANY OTHER APPLICATION FLAG, passed through verbatim. Added because the bank decision is not reachable
    # from this helper otherwise: `--replace-bank` is what puts the FF5 sample bank in play, and without it
    # every FF5 song is measured on the FF7 bank -- which has different unity keys, so notes above the FF7
    # bank's range flatten at the 14-bit register ceiling and the measurement is of the WRONG BANK's limits
    # rather than of the song. `--app-arg --replace-bank` (repeatable) is the general form.
    ap.add_argument("--replace-bank", action="store_true")
    ap.add_argument("--app-arg", action="append", default=[])
    a = ap.parse_args()

    extra: list[str] = []
    if a.spc:
        extra += ["--spc", a.spc]
    if a.rom:
        extra += ["--rom", a.rom]
    if a.snes_song >= 0:
        extra += ["--snes-song", str(a.snes_song)]
    if a.rail:
        extra += ["--rail", str(a.rail)]
    if a.replace_bank:
        extra += ["--replace-bank"]
    for raw in a.app_arg:
        extra += [raw]
    extra += ["--exit-after", "900000"]

    port = mcp.free_port()
    # THE APPLICATION'S OWN STDOUT IS SENT TO A FILE, NOT A PIPE, AND THAT IS NOT COSMETIC. The shipped
    # `spawn()` uses `stdout=PIPE` and only reads one line of it; loading an FF5 song prints a per-articulation
    # bank report that fills the 64 KB pipe buffer, and the writing thread then BLOCKS before the MCP server's
    # socket is opened -- so the client waits for a readiness line that can never arrive. MEASURED: the same
    # command line starts and answers in seconds when stdout is a file, and times out at 120 s as a pipe.
    log = open(Path(__file__).resolve().parent / "_logs" / "ff5_mcp.app.log", "w", encoding="utf-8", errors="replace")
    command = [str(Path(a.exe)), *extra, "--mcp-port", str(port)]
    proc = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, text=True,
                            cwd=str(REPO))
    try:
        line = mcp.wait_for_ready(proc, port, timeout=120.0)
    except mcp.McpError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        proc.kill()
        return 3
    client = mcp.McpClient(port)
    client.initialize()
    print(f"readiness: {line or '(none)'} port={port}")
    result: dict = {}
    try:
        if a.play_seconds > 0:
            client.play()
            time.sleep(a.play_seconds)
        if a.render:
            args = {"from_seconds": float(a.render[0]), "to_seconds": float(a.render[1]),
                    "path": a.render[2], "windows": a.render_windows}
            result["render"] = client.call("akseq_render", **args)
            print(json.dumps(result["render"], indent=2))
        if a.cue:
            result["cue"] = client.cue_log(since=int(a.cue[0]), limit=int(a.cue[1]),
                                           track=a.track if a.track >= 0 else None)
            print(json.dumps(result["cue"], indent=2))
        if a.spu:
            result["spu"] = client.call("akseq_spu_log", since=int(a.spu[0]), limit=int(a.spu[1]),
                                        view="modulation" if a.modulation else "registers",
                                        **({"track": a.track} if a.track >= 0 else {}))
            print(json.dumps(result["spu"], indent=2))
        if a.call:
            result["call"] = client.call(a.call, **json.loads(a.args))
            print(json.dumps(result["call"], indent=2))
        if a.json_out:
            Path(a.json_out).write_text(json.dumps(result, indent=2), encoding="utf-8")
    finally:
        code = mcp.terminate(proc)
        print(f"app exit: {code}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
