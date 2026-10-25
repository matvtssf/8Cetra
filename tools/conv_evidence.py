#!/usr/bin/env python3
"""conv_evidence.py -- drive the four conversion/export flows through the application's own seams.

This is the ACCEPTANCE-EVIDENCE harness, not a product tool: it launches `akseq-qt.exe` with exactly
the flags a headless verification uses, talks to the in-app MCP seam while the process is alive,
captures the `--report` / `--export-psf` / `--spc` output verbatim, and then hands the produced
`.spc` files to `tools/conv_brr_probe.py` for the byte-level sample-bank comparison. It never edits
the sequence and never trusts a summary line it can check against the bytes.

WHY THE PROCESS MANAGEMENT LOOKS LIKE THIS. `--report` and `--rail` hang without `--exit-after`
(AGENTS.md §7), and an MCP call has to arrive while the app is running, so the lifetime is a
timed window: start with `--mcp-port <free>` and `--exit-after <ms>`, wait for the port, make the
calls, then let the app's own timer run its normal teardown. No process is ever killed when the
window ran as asked, so an exit code is the application's own answer.

USAGE

  python tools/conv_evidence.py --exe build-ui/ui/akseq-qt.exe \
      --outroot scratch/conv/evidence/baseline --label "baseline build-ui 01:54"

Every run writes, under `<outroot>/<flow>/`, the app's stdout/stderr for each launch and one JSON
file per MCP tool result; `<outroot>/results.json` holds the parsed facts (bank names, bake lines,
ARAM lines, export reports, re-import counts, probe summaries) so a report can quote them without
re-deriving anything.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
from akseq_mcp_client import McpClient, free_port, port_is_open  # noqa: E402

FF7_SONG = REPO / "FF7PSF" / "FF7 999 Unused.psf"
FF7_MANY_TRACKS = REPO / "FF7PSF" / "107 Hurry!.minipsf"  # 16 tracks: bug 2's >8-voice case
FF6_ROM = REPO / "FF6SNES" / "Final Fantasy VI (Japan).sfc"
FF4_ROM = REPO / "FF4SNES" / "Final Fantasy IV (Japan).sfc"
# WHERE EACH SUPPLIED BASE'S SAMPLE MEMORY BEGINS, from the generated headers' own comments:
#   ff4: song region ARAM $2010..$2FFF, "first sample-directory start above the region: $3000"
#   ff5: song region ARAM $1C14..$47FF, "first present sample start: $4800"
#   ff6: song region ARAM $1C24..$4045 (its header states no first sample; 0x4046 is the first
#        address after the song region, and the report says which address was used).
SAMPLE_START = {"ff4": "0x3000", "ff5": "0x4800", "ff6": "0x4046"}

# THE REAL GAME SNAPSHOT FOR EACH IMPORTED SONG, used as the source-sample reference:
#   FF6 ROM song 0 imports as '316 The Prelude'; there is a fixture dump of that song.
#   FF4 ROM song 7 imports as 'The Final Battle'; there is a fixture dump of that song.
SOURCE_SPC = {
    ("ff6", 0): REPO / "FF6SNES" / "316 The Prelude.spc",
    ("ff4", 7): REPO / "FF4SNES" / "43 The Final Battle.spc",
}

PSFINFO = REPO / "build-ui" / "tools" / "psfinfo.exe"

# INTERESTING REPORT LINES. Captured by prefix so the evidence quotes the app rather than a parser's
# interpretation of it, and so a line that disappears between builds is visible in the diff.
REPORT_PREFIXES = (
    "target bake",
    "target fold",
    "hardware limits:",
    "psf export:",
    "spc export:",
    "spc:",
    "spc-label",
    "spc-tracks",
    "spc-length-ticks",
    "spc-track-bits",
    "spc-track ",
    "spc-diag",
    "spc-mapping",
    "rom:",
    "snes-song:",
    "rom-song",
    "import",
    "mapping",
    "driver=",
    "events:",
    "  playing=",
    "output-driver:",
)


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def file_facts(path: Path) -> dict:
    if not path.exists():
        return {"path": str(path), "exists": False}
    stat = path.stat()
    return {
        "path": str(path),
        "exists": True,
        "size": stat.st_size,
        "last_write_time": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(stat.st_mtime)),
        "sha256": sha256_of(path),
    }


def report_lines(text: str) -> list[str]:
    out: list[str] = []
    for line in text.splitlines():
        stripped = line.strip()
        if any(stripped.startswith(prefix) or prefix in stripped for prefix in REPORT_PREFIXES):
            out.append(line.rstrip())
    return out


def unique(lines: list[str]) -> list[str]:
    seen: set[str] = set()
    out: list[str] = []
    for line in lines:
        if line not in seen:
            seen.add(line)
            out.append(line)
    return out


def clear_check_settings() -> None:
    """Remove the repo-local settings file a check run leaves behind.

    MEASURED (baseline binary): passing `--mcp-port` persists `mcpActive=1` into the settings file,
    and the next launch then starts the seam from the stored switch as well as from the flag. The
    second start fails and the process fast-fails at exit with 0xC0000409, so the EXIT CODE of a
    later run stops being the application's own answer. The file is a check artifact written only
    because the working directory is the checkout; the user's real settings live in
    %APPDATA%/8Cetra/settings.txt, which this function never touches.
    """
    for candidate in (REPO / "akseq-settings.txt",):
        try:
            if candidate.exists():
                candidate.unlink()
        except OSError:
            pass


BUILD_PROCESSES = ("cl.exe", "link.exe", "msbuild.exe", "cmake.exe", "mspdbsrv.exe")


def build_running() -> tuple[bool, list[str]]:
    """Whether a build is in flight, by the compiler/linker processes it runs.

    MEASURED (Lead, 2026-10-19): an `akseq-qt.exe` run concurrent with two `-j2` builds exited
    -1073740791 (0xC0000409, a UCRT fastfail) at teardown even though the same command exits 0 on
    an idle machine. That is a load-sensitive shutdown race, not a result, so evidence runs must
    not overlap a build.
    """
    try:
        listing = subprocess.run(["tasklist", "/NH", "/FO", "CSV"], capture_output=True, text=True,
                                 timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return False, []
    found = [name for name in BUILD_PROCESSES if f'"{name}"' in listing.lower()]
    return bool(found), found


def wait_for_idle_build(exe: Path, timeout_s: float = 2400.0) -> None:
    """Block until no build process is running and the executable has stopped changing.

    Two conditions, because they catch different things: the process listing catches a build that is
    still compiling or linking, and the mtime window catches the moment just after a link finished,
    when starting the exe would race the file being written.
    """
    deadline = time.monotonic() + timeout_s
    announced = False
    while True:
        busy, names = build_running()
        fresh = exe.exists() and (time.time() - exe.stat().st_mtime) < 45.0
        if not busy and not fresh:
            return
        if time.monotonic() > deadline:
            print(f"WARN: a build still appears to be running ({', '.join(names) or 'fresh exe'}); "
                  f"launching anyway after {timeout_s:.0f}s", file=sys.stderr)
            return
        if not announced:
            print(f"waiting for the build to finish before launching ({', '.join(names) or 'fresh exe'})...",
                  file=sys.stderr)
            announced = True
        time.sleep(10.0)


def run_app(exe: Path, args: list[str], outdir: Path, tag: str, calls: list[tuple[str, dict]],
            exit_ms: int, ready_timeout: float = 30.0, settle_ms: int = 1500) -> dict:
    """Launch the app with --mcp-port/--exit-after, call the seam, and return what it said.

    stdout and stderr go straight to files (not pipes): a report run can print for seconds and a pipe
    nobody drains would block it, manufacturing a failure. The readiness line is therefore read from
    the file after the run, while the port poll is what decides when the server is up.
    """
    outdir.mkdir(parents=True, exist_ok=True)
    clear_check_settings()
    wait_for_idle_build(exe)
    port = free_port()
    stdout_path = outdir / f"{tag}.stdout.txt"
    stderr_path = outdir / f"{tag}.stderr.txt"
    command = [str(exe), *args, "--mcp-port", str(port), "--exit-after", str(exit_ms)]
    with stdout_path.open("w", encoding="utf-8", errors="replace") as out, \
            stderr_path.open("w", encoding="utf-8", errors="replace") as err:
        process = subprocess.Popen(command, cwd=str(REPO), stdout=out, stderr=err)
        deadline = time.monotonic() + ready_timeout
        while time.monotonic() < deadline:
            if process.poll() is not None:
                break
            if port_is_open(port):
                break
            time.sleep(0.05)
        mcp: dict[str, object] = {}
        if process.poll() is None and port_is_open(port):
            # LET THE LOAD AND --play SETTLE first: the snapshot's SOUNDING fields are published per
            # rendered block, and a call made the instant the socket accepts can predate the first one.
            time.sleep(settle_ms / 1000.0)
            client = McpClient(port)
            try:
                client.initialize()
                for name, arguments in calls:
                    try:
                        mcp[name] = client.call(name, **arguments)
                    except Exception as exc:  # noqa: BLE001 - a refused tool is evidence, not a crash
                        mcp[name] = {"ERROR": str(exc)}
            except Exception as exc:  # noqa: BLE001
                mcp["_init_error"] = str(exc)
        else:
            mcp["_no_server"] = True
        try:
            exit_code = process.wait(timeout=max(30.0, exit_ms / 1000.0 + 30.0))
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=15)
            exit_code = -1
    stdout_text = stdout_path.read_text(encoding="utf-8", errors="replace")
    stderr_text = stderr_path.read_text(encoding="utf-8", errors="replace")
    clear_check_settings()
    for name, payload in mcp.items():
        (outdir / f"{tag}.mcp-{name}.json").write_text(json.dumps(payload, indent=2), encoding="utf-8")
    return {
        "tag": tag,
        "command": command,
        "port": port,
        "exit": exit_code,
        "exe": file_facts(exe),
        "stdout": str(stdout_path),
        "stderr": str(stderr_path),
        "stdout_text": stdout_text,
        "stderr_text": stderr_text,
        "report_lines": report_lines(stdout_text),
        "mcp": mcp,
    }


def track_indices(snapshot_payload: dict | None, fallback: int) -> list[int]:
    if isinstance(snapshot_payload, dict):
        tracks = snapshot_payload.get("tracks")
        if isinstance(tracks, list) and tracks:
            indices = [t.get("index") for t in tracks if isinstance(t, dict) and isinstance(t.get("index"), int)]
            if indices:
                return indices
            return list(range(len(tracks)))
    return list(range(fallback))


def page_tracks(client: McpClient, indices: list[int], limit: int = 512, max_pages: int = 3) -> list[dict]:
    out: list[dict] = []
    for track in indices:
        for page in range(max_pages):
            try:
                result = client.call("akseq_track", track=track, offset=page * limit, limit=limit)
            except Exception as exc:  # noqa: BLE001
                out.append({"track": track, "offset": page * limit, "ERROR": str(exc)})
                break
            out.append({"track": track, "offset": page * limit, "result": result})
            events = result.get("events") if isinstance(result, dict) else None
            if not isinstance(events, list) or len(events) < limit:
                break
    return out


def capture_source_drum_census(psf: Path, outdir: Path) -> dict:
    """Count the SOURCE song's drum-mode hits, from psfinfo's own disassembly.

    A `--disasm` dump is the source model's own event stream; counting the `DrumOn` mnemonic is how
    the number of drum hits that the bake must convert is established, independently of the app's
    own `drums=` report line.
    """
    outdir.mkdir(parents=True, exist_ok=True)
    path = outdir / "psfinfo-disasm-ff7-999.txt"
    with path.open("w", encoding="utf-8", errors="replace") as handle:
        process = subprocess.run([str(PSFINFO), "--disasm", str(psf)], cwd=str(REPO),
                                 stdout=handle, stderr=subprocess.STDOUT, timeout=300)
    text = path.read_text(encoding="utf-8", errors="replace")
    return {
        "exit": process.returncode,
        "path": str(path),
        "drum_on": len(re.findall(r"\bDrumOn\b", text)),
        "note_on": len(re.findall(r"\bNote\b", text)),
        "program_change": len(re.findall(r"\bProgramChange\b", text)),
        "truncated_lines": len(re.findall(r"TRUNCATED", text)),
    }


# --------------------------------------------------------------------------------------------------
# The probe calls. Each returns the text the probe printed, kept verbatim so a report can quote it.
# --------------------------------------------------------------------------------------------------

def probe(*args: str) -> dict:
    process = subprocess.run([sys.executable, str(REPO / "tools" / "conv_brr_probe.py"), *args],
                             cwd=str(REPO), capture_output=True, text=True, timeout=600)
    return {"args": list(args), "exit": process.returncode,
            "stdout": process.stdout, "stderr": process.stderr}


def save_probe(outdir: Path, name: str, result: dict) -> dict:
    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / f"{name}.txt").write_text(
        f"$ python tools/conv_brr_probe.py {' '.join(result['args'])}\n"
        f"[exit {result['exit']}]\n{result['stdout']}{result['stderr']}", encoding="utf-8")
    return {"name": name, "exit": result["exit"], "command": f"python tools/conv_brr_probe.py "
            f"{' '.join(result['args'])}", "stdout": result["stdout"]}


def run_export(exe: Path, args: list[str], outdir: Path, tag: str, export_path: Path,
               exit_ms: int = 8000) -> dict:
    export_path.parent.mkdir(parents=True, exist_ok=True)
    if export_path.exists():
        export_path.unlink()
    run = run_app(exe, [*args, "--export-psf", str(export_path)], outdir, tag, [], exit_ms)
    run["export_exists"] = export_path.exists()
    if export_path.exists():
        stat = export_path.stat()
        run["export_size"] = stat.st_size
        run["export_sha256"] = sha256_of(export_path)
    return run


def run_reimport(exe: Path, export_path: Path, outdir: Path, tag: str, exit_ms: int = 10000) -> dict:
    """Re-import the exported .spc into a fresh process and decode the drum program+note pairs."""
    port = free_port()
    # The snapshot has to come first because the track count is dynamic; a small two-phase run would
    # double the launch cost, so the calls are made in one window: status, snapshot, then the tracks
    # the snapshot names.
    calls_first = [("akseq_status", {}), ("akseq_snapshot", {})]
    run = run_app(exe, ["--spc", str(export_path), "--play", "--report"], outdir, tag, calls_first, exit_ms)
    track_count = 0
    if isinstance(run["mcp"].get("akseq_status"), dict):
        track_count = int(run["mcp"]["akseq_status"].get("tracks") or 0)
    if track_count == 0 and isinstance(run["mcp"].get("akseq_snapshot"), dict):
        tracks = run["mcp"]["akseq_snapshot"].get("tracks")
        track_count = len(tracks) if isinstance(tracks, list) else 0
    # A second window fetches every decoded event: the drum bake's ProgramChange+Note pairs are only
    # visible in the decoded event stream, not in a per-track count.
    if track_count > 0:
        port2 = free_port()
        clear_check_settings()
        wait_for_idle_build(exe)
        stdout_path = outdir / f"{tag}.tracks.stdout.txt"
        stderr_path = outdir / f"{tag}.tracks.stderr.txt"
        legacy = dict(run)
        with stdout_path.open("w", encoding="utf-8", errors="replace") as out, \
                stderr_path.open("w", encoding="utf-8", errors="replace") as err:
            process = subprocess.Popen([str(exe), "--spc", str(export_path), "--play", "--report",
                                        "--mcp-port", str(port2), "--exit-after", str(exit_ms)],
                                       cwd=str(REPO), stdout=out, stderr=err)
            deadline = time.monotonic() + 30.0
            while time.monotonic() < deadline:
                if process.poll() is not None or port_is_open(port2):
                    break
                time.sleep(0.05)
            pages: list[dict] = []
            if process.poll() is None and port_is_open(port2):
                client = McpClient(port2)
                try:
                    client.initialize()
                    indices = track_indices(None, track_count)
                    indices = list(range(track_count)) if not indices else indices
                    pages = page_tracks(client, indices)
                except Exception as exc:  # noqa: BLE001
                    pages = [{"ERROR": str(exc)}]
            try:
                process.wait(timeout=max(30.0, exit_ms / 1000.0 + 30.0))
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=15)
        clear_check_settings()
        run["tracks_stdout"] = str(stdout_path)
        run["track_pages"] = pages
        (outdir / f"{tag}.tracks.json").write_text(json.dumps(pages, indent=2), encoding="utf-8")
        run["tracks_stdout_text"] = stdout_path.read_text(encoding="utf-8", errors="replace")
        _ = legacy
    return run


# --------------------------------------------------------------------------------------------------
# Flows
# --------------------------------------------------------------------------------------------------

def export_probes(flowdir: Path, export_path: Path, target: str, source: str | None = None,
                  song: int | None = None) -> dict:
    """The byte-level probes for one exported .spc, written under <flowdir>/04-probe."""
    probes: dict[str, dict] = {}
    if not export_path.exists():
        return probes
    probe_dir = flowdir / "04-probe"
    probes["spc-info"] = save_probe(probe_dir, "spc-info", probe("spc-info", str(export_path)))
    probes["spc-vs-base"] = save_probe(
        probe_dir, f"spc-vs-base-{target}",
        probe("spc-vs-base", str(export_path), "--driver", target,
              "--sample-start", SAMPLE_START[target]))
    probes["digest"] = save_probe(probe_dir, "digest", probe("digest", str(export_path)))
    if target == "ff4":
        # THE FF4 SEQUENCE CENSUS. The application refuses to import an FF4 .spc, so the decoded
        # command stream (ProgramChange / $DD GainRelease / $DC VolumeEnvelope) is read by the probe's
        # static reader of the driver's documented layout. Calibrated in REPORT.md against the writer's
        # own counts (73 and 15 "below 0x40" warnings reproduced exactly).
        probes["ff4-census"] = save_probe(probe_dir, "ff4-census", probe("ff4-census", str(export_path)))
    if source is not None:
        probes["spc-vs-rom-source"] = save_probe(
            probe_dir, f"spc-vs-rom-{source}",
            probe("spc-vs-rom", str(export_path),
                  str(FF6_ROM if source == "ff6" else FF4_ROM), "--game", source))
        reference = SOURCE_SPC.get((source, song)) if song is not None else None
        if reference is not None and reference.exists():
            probes["spc-vs-source-spc"] = save_probe(
                probe_dir, f"spc-vs-source-{source}-song{song}",
                probe("spc-vs-spc", str(export_path), str(reference)))
    return probes


def flow1(exe: Path, outroot: Path, targets: list[str]) -> dict:
    results: dict[str, object] = {}
    for target in targets:
        flowdir = outroot / f"flow1-ff7-{target}"
        flowdir.mkdir(parents=True, exist_ok=True)
        base_args = [str(FF7_SONG), "--output-driver", target]
        run = run_app(exe, [*base_args, "--play", "--report"], flowdir, f"01-report-{target}",
                      [("akseq_status", {}),
                       ("akseq_snapshot", {}),
                       ("akseq_bank", {"path": str(FF7_SONG)})], 12000)
        export_path = flowdir / f"ff7-999-{target}-export.spc"
        export = run_export(exe, base_args, flowdir, f"02-export-{target}", export_path)
        reimport = run_reimport(exe, export_path, flowdir, f"03-reimport-{target}", 12000)
        probes = export_probes(flowdir, export_path, target)
        results[target] = {
            "report": run, "export": export, "reimport": reimport, "probes": probes,
            "export_path": str(export_path),
        }
    return results


def snes_flow(exe: Path, outroot: Path, flow_name: str, rom: Path, song: int, source: str,
              target: str, soc_dir: str) -> dict:
    flowdir = outroot / flow_name
    flowdir.mkdir(parents=True, exist_ok=True)
    base_args = ["--rom", str(rom), "--snes-song", str(song), "--output-driver", target]
    run = run_app(exe, [*base_args, "--play", "--report"], flowdir, "01-report",
                  [("akseq_status", {}), ("akseq_snapshot", {})], 14000)
    export_path = flowdir / f"{source}-song{song}-to-{target}.spc"
    export = run_export(exe, base_args, flowdir, "02-export", export_path)
    reimport = run_reimport(exe, export_path, flowdir, "03-reimport", 12000)
    probes = export_probes(flowdir, export_path, target, source.lower(), song)
    return {"report": run, "export": export, "reimport": reimport, "probes": probes,
            "export_path": str(export_path), "source": source, "target": target,
            "rom": str(rom), "song": song, "display_dir": soc_dir}


def flow4(exe: Path, outroot: Path) -> dict:
    flowdir = outroot / "flow4-ff4-back-to-ff4"
    flowdir.mkdir(parents=True, exist_ok=True)
    base_args = ["--rom", str(FF4_ROM), "--snes-song", "7"]
    run = run_app(exe, [*base_args, "--play", "--report"], flowdir, "01-report",
                  [("akseq_status", {}), ("akseq_snapshot", {})], 14000)
    export_path = flowdir / "ff4-song7-back-to-ff4.spc"
    export = run_export(exe, [*base_args, "--output-driver", "ff4"], flowdir, "02-export", export_path)
    reimport = run_reimport(exe, export_path, flowdir, "03-reimport", 12000)
    probes = export_probes(flowdir, export_path, "ff4", "ff4", 7)
    # THE EDIT-THEN-RE-EXPORT STORY. `--selftest-edit` edits the loaded song through the shell's own
    # verbs and then quits; `--export-psf` is a separate exit-driven timer. Both are registered in
    # main.cpp, so whether the export runs at all is a fact to record rather than assume.
    edit_export_path = flowdir / "ff4-song7-edited-back-to-ff4.spc"
    edit_export = run_export(exe, [*base_args, "--selftest-edit"], flowdir, "05-edit-export",
                             edit_export_path)
    return {"report": run, "export": export, "reimport": reimport, "probes": probes,
            "export_path": str(export_path), "edit_export": edit_export,
            "edit_export_path": str(edit_export_path)}


def probes_only(outroot: Path) -> dict:
    """Re-run just the byte-level probes for the exports a previous run left on disk.

    This exists because the probe set is refined as the evidence questions sharpen, and re-running
    every application launch to add one probe would re-measure things that cannot have changed. The
    .spc files are the artifacts; the probes read them, so regenerating them is sound.
    """
    results = json.loads((outroot / "results.json").read_text(encoding="utf-8"))
    for target, row in (results.get("flow1") or {}).items():
        export_path = Path(row["export_path"])
        row["probes"] = export_probes(export_path.parent, export_path, target)
    flow_sources = {"flow2": ("ff4", "ff6", 0), "flow3": ("ff6", "ff4", 7),
                    "flow4": ("ff4", "ff4", 7), "flow6": ("ff6", "ff6", 0)}
    for key, (target, source, song) in flow_sources.items():
        row = results.get(key)
        if not isinstance(row, dict) or "export_path" not in row:
            continue
        export_path = Path(row["export_path"])
        row["probes"] = export_probes(export_path.parent, export_path, target, source, song)
    return results


def flow6(exe: Path, outroot: Path) -> dict:
    """FF6 song 0 imported from ROM and exported BACK to ff6 (the same-game ROM sample case).

    This is the FF6 counterpart of flow 4: the export must carry the source song's own 5 used BRR
    samples (21,060 bytes) verbatim into the FF6 base snapshot, whatever the base's own song loaded.
    """
    flowdir = outroot / "flow6-ff6-back-to-ff6"
    flowdir.mkdir(parents=True, exist_ok=True)
    base_args = ["--rom", str(FF6_ROM), "--snes-song", "0"]
    run = run_app(exe, [*base_args, "--play", "--report"], flowdir, "01-report",
                  [("akseq_status", {}), ("akseq_snapshot", {})], 14000)
    export_path = flowdir / "ff6-song0-back-to-ff6.spc"
    export = run_export(exe, [*base_args, "--output-driver", "ff6"], flowdir, "02-export", export_path)
    reimport = run_reimport(exe, export_path, flowdir, "03-reimport", 12000)
    probes = export_probes(flowdir, export_path, "ff6", "ff6", 0)
    return {"report": run, "export": export, "reimport": reimport, "probes": probes,
            "export_path": str(export_path), "source": "ff6", "target": "ff6",
            "rom": str(FF6_ROM), "song": 0}


def flow7(exe: Path, outroot: Path) -> dict:
    """Bug 2: a >8-track song under a SNES target keeps its tracks (no fold), silent and red.

    The user's report: "Convert must CONVERT, not arrange; tracks >8 voices stay editable, silent,
    red". The measurable facts are the report's own lines: no `target fold` line at all, `song N
    track(s)` unchanged for a 16-track song, `VU channels 1-8 normal, 9-24 RED`, and a track beyond
    the eighth still selectable (`--track 16` moves the selection).
    """
    flowdir = outroot / "flow7-bug2-manytracks"
    flowdir.mkdir(parents=True, exist_ok=True)
    base_args = [str(FF7_MANY_TRACKS), "--output-driver", "ff5"]
    run = run_app(exe, [*base_args, "--play", "--report"], flowdir, "01-report",
                  [("akseq_status", {}), ("akseq_snapshot", {})], 12000)
    selected = run_app(exe, [*base_args, "--report", "--track", "16"], flowdir, "02-track16", [], 8000)
    return {"report": run, "track16": selected, "song": str(FF7_MANY_TRACKS),
            "target": "ff5", "expected_tracks": 16}


def env_facts(exe: Path, outroot: Path) -> dict:
    outroot.mkdir(parents=True, exist_ok=True)
    facts = {
        "exe": file_facts(exe),
        "psfinfo": file_facts(PSFINFO),
        "fixtures": {
            "ff7_song": file_facts(FF7_SONG),
            "ff6_rom": file_facts(FF6_ROM),
            "ff4_rom": file_facts(FF4_ROM),
        },
        "probe_validation": {},
    }
    validation_dir = outroot / "00-probe-validation"
    facts["probe_validation"]["ff4_08_fight1_vs_rom"] = save_probe(
        validation_dir, "ff4-08-fight1-vs-rom",
        probe("spc-vs-rom", str(REPO / "FF4SNES" / "08 Fight 1.spc"), str(FF4_ROM), "--game", "ff4"))
    facts["probe_validation"]["ff6_102_mines_vs_rom"] = save_probe(
        validation_dir, "ff6-102-mines-vs-rom",
        probe("spc-vs-rom", str(REPO / "FF6SNES" / "102 The Mines of Narshe.spc"), str(FF6_ROM),
              "--game", "ff6"))
    (outroot / "env.json").write_text(json.dumps(facts, indent=2), encoding="utf-8")
    return facts


def write_results(outroot: Path, results: dict) -> None:
    outroot.mkdir(parents=True, exist_ok=True)
    (outroot / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")


def compact(run: dict) -> dict:
    """The run record without its full text, so results.json stays readable; the text stays on disk."""
    return {key: value for key, value in run.items()
            if key not in ("stdout_text", "stderr_text", "mcp", "track_pages", "tracks_stdout_text")}


def main() -> int:
    parser = argparse.ArgumentParser(description="Drive the four conversion flows through the app's seams.")
    parser.add_argument("--exe", default=str(REPO / "build-ui" / "ui" / "akseq-qt.exe"))
    parser.add_argument("--outroot", default=str(REPO / "scratch" / "conv" / "evidence" / "baseline"))
    parser.add_argument("--label", default="")
    parser.add_argument("--flows", default="1,2,3,4", help="comma list: 1,2,3,4; 1 runs ff4,ff5,ff6")
    parser.add_argument("--flow1-targets", default="ff4,ff5,ff6")
    args = parser.parse_args()

    exe = Path(args.exe)
    outroot = Path(args.outroot)
    if not exe.exists():
        print(f"FAIL: no executable at {exe}", file=sys.stderr)
        return 2
    flows = [f.strip() for f in args.flows.split(",") if f.strip()]
    results: dict = {"label": args.label, "requested": {"exe": str(exe), "flows": flows}}
    results["env"] = env_facts(exe, outroot)
    if "0" in flows:
        results = probes_only(outroot)
        results.setdefault("label", args.label)
        write_results(outroot, results)
        print(f"probes regenerated for the exports in {outroot / 'results.json'}")
        return 0

    if "1" in flows:
        targets = [t.strip() for t in args.flow1_targets.split(",") if t.strip()]
        results["flow1"] = flow1(exe, outroot, targets)
        write_results(outroot, results)
        for target in targets:
            row = results["flow1"][target]
            print(f"flow1 {target}: exit={row['report']['exit']} "
                  f"export={'yes' if row['export'].get('export_exists') else 'NO'} "
                  f"reimport-exit={row['reimport']['exit']}")
    if "2" in flows:
        results["flow2"] = snes_flow(exe, outroot, "flow2-ff6-to-ff4", FF6_ROM, 0, "FF6", "ff4",
                                     "FF6SNES")
        write_results(outroot, results)
        print(f"flow2: exit={results['flow2']['report']['exit']} "
              f"export={'yes' if results['flow2']['export'].get('export_exists') else 'NO'}")
    if "3" in flows:
        results["flow3"] = snes_flow(exe, outroot, "flow3-ff4-to-ff6", FF4_ROM, 7, "FF4", "ff6",
                                     "FF4SNES")
        write_results(outroot, results)
        print(f"flow3: exit={results['flow3']['report']['exit']} "
              f"export={'yes' if results['flow3']['export'].get('export_exists') else 'NO'}")
    if "4" in flows:
        results["flow4"] = flow4(exe, outroot)
        write_results(outroot, results)
        print(f"flow4: exit={results['flow4']['report']['exit']} "
              f"export={'yes' if results['flow4']['export'].get('export_exists') else 'NO'} "
              f"edit-export={'yes' if results['flow4']['edit_export'].get('export_exists') else 'NO'}")
    if "6" in flows:
        results["flow6"] = flow6(exe, outroot)
        write_results(outroot, results)
        print(f"flow6: exit={results['flow6']['report']['exit']} "
              f"export={'yes' if results['flow6']['export'].get('export_exists') else 'NO'}")
    if "7" in flows:
        results["flow7"] = flow7(exe, outroot)
        write_results(outroot, results)
        print(f"flow7 (bug 2): exit={results['flow7']['report']['exit']} "
              f"track16-exit={results['flow7']['track16']['exit']}")

    print(f"\nresults: {outroot / 'results.json'}")
    clear_check_settings()
    return 0


if __name__ == "__main__":
    sys.exit(main())
