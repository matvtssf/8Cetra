"""MCP surface for the VGMTrans-derived AKAO reference harness (`tools/vgmref/`).

Why this exists: VGMTrans' Qt GUI ignores synthetic clicks and must NOT be driven by moving the real
cursor, so its converter cannot be driven from a test. It can be READ, and this directory already
transcribes what it read: `vgmref_akao.py`, `psf.py`, `vgmcompare.py`, `expand_check.py`. This file
adds the third option the objective names - "extend it with MCP" - so an agent can call those
capabilities as tools instead of a shell.

It is a WRAPPER and nothing else: every tool calls the same functions the CLIs call, and the human-
readable stdout of those CLIs is returned verbatim beside the structured fields. `mcp_check.py` proves
the numbers agree.

    python tools/vgmref/mcp_server.py          # speak MCP on stdin/stdout

Transport: newline-delimited JSON-RPC 2.0 (the MCP stdio transport). Stdlib only - no SDK is installed
on this machine and the harness must not need one to be usable.
"""

from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
sys.path.insert(0, str(HERE))

import expand_check  # noqa: E402
import vgmcompare as cmp  # noqa: E402

PROTOCOL_VERSION = "2024-11-05"
SERVER_INFO = {"name": "akao-reference", "version": "1.0"}


def psfinfo_path() -> Path:
    """Our decoder, which is what the comparison needs. Overridable for another build tree."""
    override = os.environ.get("AKSEQ_PSFINFO")
    if override:
        return Path(override)
    return REPO / "build" / "tools" / "psfinfo.exe"


def resolve(target: str) -> Path:
    """A path from a tool argument: absolute stays, relative resolves against the repository root."""
    p = Path(target)
    return p if p.is_absolute() else (REPO / p)


def capture(fn):
    """Run a CLI function, returning (its stdout, its return code)."""
    buffer = io.StringIO()
    with contextlib.redirect_stdout(buffer):
        code = fn()
    return buffer.getvalue(), code


def sweep_namespace(directory: Path, max_events: int, single_pass: bool):
    return argparse.Namespace(sweep=directory, max=max_events, version="1_0",
                              align_single_pass=single_pass, psfinfo=psfinfo_path())


def first_divergence(row) -> str | None:
    """The same "first divergence" line `vgmcompare.print_summary` prints, from the same fields."""
    if row["t1bad"] is not None:
        i, o, r = row["t1bad"]
        return (f"T1 idx {i}: ours +0x{o.offset:X} op {o.opcode:02X} vs "
                f"ref +0x{r.offset:X} op {r.opcode:02X}")
    if row["t2bad"] is not None:
        i, o, r, msg = row["t2bad"]
        return f"T2 idx {i} +0x{o.offset:X}: {msg}"
    if row["t3bad"] is not None:
        i, od, rd = row["t3bad"]
        return f"T3 after idx {i}: +{od} vs +{rd} ticks"
    if row["t4bad"] is not None:
        i = row["t4bad"]
        return (f"T4 idx {i}: ours tick {row['ours'][i].tick} vs "
                f"ref {row['ref_new'][i].tick}")
    return None


def track_rows(res) -> list[dict]:
    rows = []
    for t, row in sorted(res["rows"].items()):
        bad = bool(row["t1bad"] or row["t2bad"] or row["t3bad"] or row["t4bad"])
        rows.append({
            "track": t,
            "divergent": bad,
            "ours_events": len(row["ours"]),
            "ref_visits": len(row["ref_all"]),
            "deficit": row["deficit"],
            "endTick": row["endTick"],
            "key_mismatch": bool(row["keydiff"]),
            "first": first_divergence(row),
        })
    return rows


# ---------------------------------------------------------------------------------------------
# The tools
# ---------------------------------------------------------------------------------------------

def tool_reference_events(args: dict) -> dict:
    song = resolve(args["file"])
    max_events = int(args.get("max", 4000))
    limit = int(args.get("limit", 200))
    want_track = int(args.get("track", 0))
    single_pass = bool(args.get("single_pass", False))
    _image, _order, info, tracks = cmp.load_reference(song, "1_0", max_events,
                                                      single_pass=single_pass)
    out_tracks = []
    flat = []
    for index, tr in enumerate(tracks, start=1):
        if want_track and index != want_track:
            continue
        new = [e for e in tr.events if e.is_new]
        out_tracks.append({"track": index, "visits": len(tr.events), "new": len(new),
                           "endTick": tr.end_tick if hasattr(tr, "end_tick") else None})
        for e in new:
            if len(flat) < limit:
                flat.append({"track": index, "offset": e.offset, "opcode": e.opcode,
                             "name": e.name, "category": e.category, "tick": e.tick,
                             "key": e.key, "dur": e.dur, "delta": e.delta})
    return {"file": song.name, "id": info.id, "tracks": len(tracks),
            "tracks_detail": out_tracks, "events_returned": len(flat),
            "events_truncated": sum(t["new"] for t in out_tracks) > len(flat),
            "events": flat}


def tool_compare(args: dict) -> dict:
    song = resolve(args["file"])
    max_events = int(args.get("max", 4000))
    single_pass = args.get("mode", "align-single-pass") != "unroll"
    res = cmp.analyze(song, psfinfo_path(), max_events, "1_0", single_pass)
    label = "single-pass align" if single_pass else "unroll"
    text, _code = capture(lambda: cmp.print_summary(res, label))
    rows = track_rows(res)
    return {"file": song.name, "mode": label,
            "divergent_tracks": sum(1 for r in rows if r["divergent"]),
            "tracks": rows, "stdout": text}


def tool_sweep(args: dict) -> dict:
    directory = resolve(args["dir"])
    max_events = int(args.get("max", 4000))
    single_pass = args.get("mode", "align-single-pass") != "unroll"
    namespace = sweep_namespace(directory, max_events, single_pass)
    text, code = capture(lambda: cmp.do_sweep(namespace))
    result_line = next((ln.strip() for ln in text.splitlines()
                        if ln.startswith("sweep result:")), None)
    counts = {}
    if result_line:
        words = result_line.replace("sweep result:", "").strip().split()
        counts = {"divergent": int(words[0]), "files": int(words[2])}
    return {"dir": directory.name, **counts, "exit_code": code,
            "result_line": result_line, "stdout": text}


def tool_expand_check(args: dict) -> dict:
    song = resolve(args["file"])
    max_events = int(args.get("max", 4000))
    argv = [str(song), "--max", str(max_events), "--psfinfo", str(psfinfo_path())]
    text, code = capture(lambda: expand_check.main(argv))
    result_line = next((ln.strip() for ln in text.splitlines()
                        if ln.startswith("result:")), None)
    tracks = []
    for line in text.splitlines():
        if line.startswith("  track "):
            parts = line.split()
            tracks.append({"track": int(parts[1]),
                           "status": line.split("|")[-1].strip()})
    return {"file": song.name, "exit_code": code, "result_line": result_line,
            "mismatched_tracks": sum(1 for t in tracks if "identical" not in t["status"]),
            "tracks": tracks, "stdout": text}


TOOLS = [
    {
        "name": "akao_reference_events",
        "description": ("VGMTrans' event stream for one song, from the transcribed reference walk "
                        "(tools/vgmref/vgmref_akao.py). Structured events plus per-track counts; "
                        "no psfinfo needed, so this is the reference side alone."),
        "inputSchema": {
            "type": "object",
            "properties": {
                "file": {"type": "string", "description": "path to a .minipsf (relative = repo root)"},
                "max": {"type": "integer", "description": "events per track to walk (default 4000)"},
                "track": {"type": "integer", "description": "1-based track to return, 0 = all"},
                "limit": {"type": "integer", "description": "max events returned (default 200)"},
                "single_pass": {"type": "boolean",
                                "description": "parse rules without re-reading loop bodies"},
            },
            "required": ["file"],
        },
        "handler": tool_reference_events,
    },
    {
        "name": "akao_compare",
        "description": ("Our decoder vs the reference for one song, with the first divergence per "
                        "track. Returns the CLI's own summary text and the same fields structured."),
        "inputSchema": {
            "type": "object",
            "properties": {
                "file": {"type": "string"},
                "max": {"type": "integer", "description": "events per track (default 4000)"},
                "mode": {"type": "string", "enum": ["align-single-pass", "unroll"],
                         "description": "align-single-pass (default) isolates PARSE differences"},
            },
            "required": ["file"],
        },
        "handler": tool_compare,
    },
    {
        "name": "akao_sweep",
        "description": ("The whole-fixture divergence summary: for every *.minipsf under a directory, "
                        "does our parse diverge from the reference? The number this returns is the "
                        "project's headline evidence (FF7PSF: 0 of 90)."),
        "inputSchema": {
            "type": "object",
            "properties": {
                "dir": {"type": "string", "description": "directory of .minipsf files"},
                "max": {"type": "integer", "description": "events per track (default 4000)"},
                "mode": {"type": "string", "enum": ["align-single-pass", "unroll"]},
            },
            "required": ["dir"],
        },
        "handler": tool_sweep,
    },
    {
        "name": "akao_expand_check",
        "description": ("Does the PLAYER's counted-loop expansion reproduce the reference timeline? "
                        "Transcribed from player.cpp by expand_check.py and compared against the "
                        "reference walk, per track."),
        "inputSchema": {
            "type": "object",
            "properties": {
                "file": {"type": "string"},
                "max": {"type": "integer", "description": "events per track (default 4000)"},
            },
            "required": ["file"],
        },
        "handler": tool_expand_check,
    },
]

BY_NAME = {t["name"]: t for t in TOOLS}


# ---------------------------------------------------------------------------------------------
# JSON-RPC / MCP plumbing
# ---------------------------------------------------------------------------------------------

def reply(message_id, result):
    return {"jsonrpc": "2.0", "id": message_id, "result": result}


def error(message_id, code, message):
    return {"jsonrpc": "2.0", "id": message_id, "error": {"code": code, "message": message}}


def handle(request: dict):
    method = request.get("method")
    message_id = request.get("id")

    if method == "initialize":
        asked = (request.get("params") or {}).get("protocolVersion")
        return reply(message_id, {"protocolVersion": asked or PROTOCOL_VERSION,
                                  "capabilities": {"tools": {}},
                                  "serverInfo": SERVER_INFO})
    if method in ("notifications/initialized", "initialized"):
        return None
    if method == "ping":
        return reply(message_id, {})
    if method == "tools/list":
        return reply(message_id, {"tools": [{"name": t["name"], "description": t["description"],
                                             "inputSchema": t["inputSchema"]} for t in TOOLS]})
    if method == "tools/call":
        params = request.get("params") or {}
        tool = BY_NAME.get(params.get("name"))
        if tool is None:
            return error(message_id, -32602, f"unknown tool: {params.get('name')}")
        try:
            payload = tool["handler"](params.get("arguments") or {})
            text = json.dumps(payload, indent=2, ensure_ascii=False)
            return reply(message_id, {"content": [{"type": "text", "text": text}]})
        except Exception as exc:  # a tool failure is a result, not a transport failure
            return reply(message_id, {"content": [{"type": "text", "text": f"{type(exc).__name__}: {exc}"}],
                                      "isError": True})
    if message_id is None:
        return None  # an unknown notification: nothing to answer
    return error(message_id, -32601, f"method not found: {method}")


def main() -> int:
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            request = json.loads(line)
        except json.JSONDecodeError as exc:
            print(json.dumps(error(None, -32700, f"parse error: {exc}")), flush=True)
            continue
        response = handle(request)
        if response is not None:
            print(json.dumps(response, ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
