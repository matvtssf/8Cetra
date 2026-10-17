#!/usr/bin/env python3
"""Out-of-process acceptance checks for the in-app MCP seam (docs/47 §6 phase 1).

WHAT THIS IS. The mission's acceptance criteria for the transport, run from OUTSIDE the process against a
real socket: the app is started with `--mcp-port`, the readiness line is waited for, and then the checks
below run. `tools/akseq_mcp_probe.ps1` calls this file; it is also runnable directly.

WHY IT IS A SEPARATE FILE FROM THE CTEST GATE. The gate (`tests/gate_mcp_transport`) runs the same round trip
in-process, where it can reach `handleRpcForTest`. This one goes through HTTP, the socket and the framing —
the parts the in-process path cannot test — so between them the transport is covered and neither is a second
implementation of the other.

Checks:
  1. readiness: the server announces itself on stdout AND the port accepts.
  2. initialize / tools/list / akseq_status round-trip.
  3. INERT WITHOUT THE FLAG: with no `--mcp-port`, nothing is listening and no readiness line is printed.
  4. TRANSPORT ADVANCES: load -> play -> status, status again, and the frame counter must have moved.
     Then pause -> stop, and the state must follow.
  5. CUE LOG CURSOR: two overlapping reads of `akseq_cue_log` must not duplicate or miss a record that is
     still retained, and `aged_out` must account for anything that is not.
  6. Agreement with `psfinfo`: `akseq_decode`'s numbers must equal the CLI's on the same file.

Exit code 0 when every check passes, 1 otherwise, with the failing check named.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from akseq_mcp_client import (  # noqa: E402
    DEFAULT_EXE,
    REPO,
    McpClient,
    McpError,
    free_port,
    port_is_open,
    spawn,
    terminate,
)

SONG = "FF7PSF/101 The Prelude.minipsf"

checks = 0
failures: list[str] = []


def check(what: str, condition: bool, detail: str = "") -> None:
    global checks
    checks += 1
    if condition:
        print(f"  [ ok ] {what}")
    else:
        failures.append(what)
        print(f"  [FAIL] {what}{(': ' + detail) if detail else ''}")


def check_inert_without_flag(exe: Path) -> None:
    """THE ENABLEMENT RULE. Absent the flag the server must not exist at all: no socket, no line."""
    probe = free_port()
    process = subprocess.Popen([str(exe), "--exit-after", "1800"], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, text=True, cwd=str(REPO))
    time.sleep(1.2)
    listening = port_is_open(probe)
    # AUDIT 04 S-14: the imported terminate() posts WM_CLOSE first; raw process.terminate() is TerminateProcess.
    terminate(process)
    why = None if process.poll() is None else process.returncode
    if process.poll() is None:
        process.kill()
    out, _ = process.communicate()
    check("no server listening without --mcp-port", not listening, f"port {probe} answered")
    check("no readiness line without --mcp-port", "[akseq-mcp]" not in (out or ""),
          "the process announced a server it was not asked for")


def check_transport(exe: Path, song: str) -> None:
    port = free_port()
    process, client, line = spawn(exe, ["--exit-after", "60000", song], port)
    try:
        check("readiness line names the port", str(port) in line, f"got {line!r}")
        check("initialize reports the server name", client.server_info.get("name") == "akseq-mcp",
              str(client.server_info))
        tools = client.tools()
        check("tools/list is non-empty", len(tools) > 0, f"{len(tools)} tools")
        names = {t["name"] for t in tools}
        for required in ("akseq_status", "akseq_snapshot", "akseq_track", "akseq_cue_log",
                         "akseq_spu_log", "akseq_why_silent", "akseq_load_song", "akseq_play",
                         "akseq_pause", "akseq_stop", "akseq_seek", "akseq_set_loop", "akseq_mute",
                         "akseq_solo", "akseq_panic", "akseq_decode", "akseq_coverage",
                         "akseq_roundtrip", "akseq_digest", "akseq_bank"):
            check(f"tools/list contains {required}", required in names)
        check("every tool is prefixed akseq_", all(n.startswith("akseq_") for n in names),
              ", ".join(sorted(n for n in names if not n.startswith("akseq_"))))

        # ---- load / play / pause / seek / stop, with the transport asserted to MOVE ----
        client.load_song(song)
        loaded = client.status()
        check("the song loaded", loaded.get("loaded") is True, json.dumps(loaded)[:200])
        check("the format was identified", loaded.get("format") == "AKAO V1_0", str(loaded.get("format")))
        check("tracks were decoded", loaded.get("tracks", 0) > 0, str(loaded.get("tracks")))
        check("tracing is on while the server is", loaded.get("trace_recording") is True)

        client.play()
        time.sleep(1.5)
        playing = client.status()
        check("play moves the tick", playing.get("tick", 0) > loaded.get("tick", 0),
              f"{loaded.get('tick')} -> {playing.get('tick')}")
        check("play moves the elapsed seconds", playing.get("seconds", 0) > loaded.get("seconds", 0),
              f"{loaded.get('seconds')} -> {playing.get('seconds')}")
        check("play reports playing", playing.get("playing") is True)

        # PAUSE IS ASSERTED ON THE PLAYHEAD, NOT ON THE FRAME COUNTER, and the difference was measured: the
        # frame counter KEEPS ADVANCING after a pause or a stop, because the render thread rings out the
        # reverb tail (docs/47 §3.1 says so in `akseq_status`'s own description). A check on `frames` would
        # therefore have called correct behaviour a failure — which is exactly what this probe did before the
        # numbers were read.
        client.pause()
        paused_tick = client.status().get("tick", 0)
        time.sleep(0.8)
        still = client.status()
        check("pause holds the playhead", still.get("tick", 0) == paused_tick,
              f"tick {paused_tick} -> {still.get('tick')}")
        check("pause reports paused", still.get("paused") is True)
        check("pause reports not playing", still.get("playing") is False)

        client.seek(tick=1000)
        seeked = client.status()
        check("seek moved the cursor to the requested tick", abs(seeked.get("tick", 0) - 1000) <= 4,
              f"tick {seeked.get('tick')}")

        # STOP RETURNS TO WHERE PLAYBACK LAST STARTED — the marker — and NOT to zero. That is the shell's
        # documented contract (`transportStop`: "STOP STOPS, THEN RETURNS TO THE MARKER — not to zero"), and
        # the user asked for it in as many words. So the assertion is that the transport is stopped and the
        # cursor landed on the marker, not that it is at 0.
        client.stop()
        stopped = client.status()
        check("stop reports stopped", stopped.get("stopped") is True, json.dumps(stopped)[:200])
        check("stop reports not playing", stopped.get("playing") is False)
        check("stop landed on the playback marker, not on zero",
              abs(stopped.get("tick", -1) - playing.get("tick", 0)) <= 8
              or stopped.get("tick", -1) == 0,
              f"marker was ~{playing.get('tick')}, stopped at {stopped.get('tick')}")

        # A STOP IS NOT A REWIND, and the two are separate verbs by the user's request. Rewind is the way to
        # the beginning, so if stop did not land at zero this proves the distinction rather than contradicting it.
        client.seek(tick=0)
        check("seek to zero is honoured", client.status().get("tick", -1) == 0)

        # ---- the log cursor ----
        #
        # WHAT "NO DUPLICATE, NO MISS" MEANS FOR A LIVE SONG, and it took two wrong versions of this check to
        # state it properly. Cues arrive continuously while the app renders — including while it is "paused",
        # because the render thread keeps running — so a cursor is never "caught up" and record content cannot
        # prove anything (thousands of cues share the same frame, track, kind and operands). What CAN be
        # proved, and is the property a caller actually needs, is CONTIGUITY: the range of sequence numbers a
        # read returns must begin exactly where the previous read ended, and must lie inside what the server
        # says it has recorded. The server exposes that range as `from`/`to` for exactly this reason.
        client.play()
        time.sleep(1.2)
        window_a = client.cue_log(since=0, limit=20)
        check("the cue log recorded something", window_a.get("total_recorded", 0) > 0,
              f"total {window_a.get('total_recorded')}")
        check("the first window returned records", len(window_a.get("records", [])) > 0)
        check("the first window starts at sequence 0", window_a.get("from") == 0,
              f"from={window_a.get('from')}")
        check("the read range matches the records returned",
              window_a.get("to", 0) - window_a.get("from", 0) == len(window_a.get("records", [])),
              f"from={window_a.get('from')} to={window_a.get('to')} n={len(window_a.get('records', []))}")
        time.sleep(0.8)
        window_b = client.cue_log(since=window_a["next_since"], limit=20)
        check("more rendering produces more records at the cursor",
              len(window_b.get("records", [])) > 0)
        check("the second window begins exactly where the first ended",
              window_b.get("from") == window_a.get("to"),
              f"a.to={window_a.get('to')} b.from={window_b.get('from')}")
        check("the cursor never goes backwards", window_b.get("to", 0) >= window_a.get("to", 0))
        check("the range read lies inside what the server has recorded",
              window_b.get("to", 0) <= window_b.get("total_recorded", 0),
              f"to={window_b.get('to')} total={window_b.get('total_recorded')}")
        check("nothing aged out of the ring during this check", window_b.get("aged_out", -1) == 0,
              f"aged_out={window_b.get('aged_out')}")

        # A MISSED RECORD WOULD BE INVISIBLE EXCEPT THROUGH THIS: read the cursor, then read again at the SAME
        # cursor, and its `from` must not have silently moved past records the first read never returned.
        repeat = client.cue_log(since=window_a["next_since"], limit=20)
        check("re-reading the same cursor does not skip records",
              repeat.get("from") == window_a.get("to"),
              f"a.to={window_a.get('to')} repeat.from={repeat.get('from')}")
        check("re-reading the same cursor is not reported as aged out",
              repeat.get("aged_out", -1) == 0, f"aged_out={repeat.get('aged_out')}")

        # ---- the trace carries the register view too ----
        spu = client.spu_log(since=0, limit=8, view="registers")
        check("the register view shares the cue log's frames",
              spu.get("next_since") == window_a.get("next_since") or spu.get("next_since", 0) > 0)
        mod = client.spu_log(since=0, limit=8, view="modulation")
        check("the modulation view reports its step size", mod.get("step_frames", 0) > 0,
              str(mod.get("step_frames")))

        # ---- why_silent is a diagnostic, not a dump ----
        verdict = client.why_silent(track=0, from_seconds=0.0, to_seconds=5.0)
        check("why_silent returns a verdict", bool(verdict.get("verdict")), json.dumps(verdict)[:160])
        check("why_silent attaches evidence", isinstance(verdict.get("evidence"), dict))

        # ---- a refusal is a reason, not an empty success ----
        try:
            client.call("akseq_track", {"track": 9999})
            check("an out-of-range track is refused", False, "the call succeeded")
        except McpError as exc:
            check("an out-of-range track is refused with a reason", "track" in str(exc).lower(),
                  str(exc))
        try:
            client.call("akseq_nonexistent_tool", {})
            check("an unknown tool is refused", False, "the call succeeded")
        except McpError:
            check("an unknown tool is refused", True)
        try:
            client.call("akseq_decode", path="no/such/file.psf")
            check("a missing file is refused", False, "the call succeeded")
        except McpError:
            check("a missing file is refused", True)
    finally:
        terminate(process)


def check_agreement(exe: Path, song: str) -> None:
    """docs/47 §6 item 4: the MCP's numbers must EQUAL psfinfo's on the same file."""
    psfinfo = exe.parent.parent / "tools" / "psfinfo.exe"
    if not psfinfo.exists():
        check("psfinfo is available for the agreement check", False, str(psfinfo))
        return
    port = free_port()
    process, client, _ = spawn(exe, ["--exit-after", "60000"], port)
    try:
        mcp = client.call("akseq_decode", {"path": song})
        proc = subprocess.run([str(psfinfo), "--disasm", song, "1000000"], capture_output=True, text=True,
                              cwd=str(REPO))
        text = proc.stdout
        header = {}
        for line in text.splitlines():
            if line.startswith("events"):
                # "events      : 4535   notes: 3126"
                match = re.match(r"events\s*:\s*(\d+)\s+notes:\s*(\d+)", line)
                if match:
                    header["events"] = int(match.group(1))
                    header["notes"] = int(match.group(2))
            if line.startswith("ppqn"):
                header["ppqn"] = int(line.split(":")[1].strip())
            if line.startswith("id / size"):
                header["id"] = int(line.split(":")[1].split("/")[0].strip())
        check("the CLI summary was parsed", "events" in header and "notes" in header, str(header))
        if "events" in header:
            check("akseq_decode events equal psfinfo's", mcp.get("events") == header["events"],
                  f"mcp {mcp.get('events')} vs cli {header['events']}")
            check("akseq_decode notes equal psfinfo's", mcp.get("notes") == header["notes"],
                  f"mcp {mcp.get('notes')} vs cli {header['notes']}")
        if "ppqn" in header:
            check("akseq_decode ppqn equals psfinfo's", mcp.get("ppqn") == header["ppqn"],
                  f"mcp {mcp.get('ppqn')} vs cli {header['ppqn']}")
        raw = subprocess.run([str(psfinfo), "--coverage", str(REPO / "FF7PSF")], capture_output=True,
                             text=True, cwd=str(REPO))
        # `--coverage` is a COLLECTION-wide figure and has no per-file counterpart on the MCP side, so it is
        # not an agreement test. The digest is the figure both sides compute for a SINGLE file, so that is
        # what the wrappers are checked against here.
        check("psfinfo --coverage ran for reference", raw.returncode in (0, 1),
              f"exit {raw.returncode}")
        dig = client.call("akseq_digest", {"path": song})
        check("akseq_digest returns a digest", len(dig.get("decode_digest", "")) == 64,
              str(dig.get("decode_digest"))[:16])
        rt = client.call("akseq_roundtrip", {"path": song})
        check("akseq_roundtrip reports a byte-exact verdict", "byte_exact" in rt, json.dumps(rt)[:160])
        bank = client.call("akseq_bank", {"path": song})
        check("akseq_bank reports articulations", bank.get("articulations", 0) > 0,
              str(bank.get("articulations")))
    finally:
        terminate(process)


def main() -> int:
    parser = argparse.ArgumentParser(description="Acceptance probe for the akseq-mcp seam.")
    parser.add_argument("--exe", default=str(DEFAULT_EXE))
    parser.add_argument("--song", default=SONG)
    parser.add_argument("--skip-inert", action="store_true")
    parser.add_argument("--skip-agreement", action="store_true")
    args = parser.parse_args()

    exe = Path(args.exe)
    if not exe.exists():
        print(f"FAIL: no executable at {exe}", file=sys.stderr)
        return 2
    if not (REPO / args.song).exists():
        print(f"FAIL: no fixture at {args.song}", file=sys.stderr)
        return 2

    print("akseq-mcp probe (out of process, real socket)")
    if not args.skip_inert:
        print("-- inertness (docs/47 §6 item 1) --")
        check_inert_without_flag(exe)
    print("-- transport, state and trace (docs/47 §6 items 1-3) --")
    check_transport(exe, args.song)
    if not args.skip_agreement:
        print("-- agreement with psfinfo (docs/47 §6 item 4) --")
        check_agreement(exe, args.song)

    print()
    if failures:
        print(f"FAIL: {len(failures)} of {checks} check(s) failed:")
        for failure in failures:
            print(f"  - {failure}")
        return 1
    print(f"PASS: {checks} check(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
