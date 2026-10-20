#!/usr/bin/env python3
"""measure_spc_lfo.py -- sample the S-DSP PITCH registers through Mesen's MCP while a
.spc snapshot plays, and write the per-voice series as JSONL.

THE SNES TWIN OF THE PS1 RIG. A `.spc` snapshot runs the UNMODIFIED game driver in the
Mesen 2 MCP build (headless, `--testRunner`, no window, no MOTW). The driver's per-tick
LFO steps write the S-DSP PITCH register ($x2/$x3), so the modulator's period, depth
and waveform fall straight out of that register's series -- measured against EMULATED
time, never wall time.

TIMESTAMPS ARE FRAME_COUNT ONLY. The fork's `--testRunner` sets EmulationFlags::
MaximumSpeed (UI/Utilities/TestRunner.cs:49), so the process runs ~9-11x real time and
wall-clock seconds are NOT emulated seconds. Each sample records `get_state.frame_count`;
emulated seconds = frames / 60.0988. A run that advanced N frames between its first and
last sample covered (N / 60.0988) emulated seconds regardless of how long that took in
wall time. The frame rate is MEASURED for every run and reported, so no real-time
assumption is made anywhere.

CONNECT AND PIN BEFORE THE ROM IS LOADED. The MCP server starts in Emulator::Initialize,
before TestRunner loads the ROM, so the client connects within a few-frames of the console
starting and calls `start_apu_trace` FIRST. That matters twice:
  * the pin sets ApuRegisterTrace::suppressTrackAdvance, making AudioPlayerHud::
    MoveToNextTrack a no-op (Core/Shared/Audio/AudioPlayerHud.cpp:178). Without it a
    headless fork sees every track as silent and reloads the console every few seconds,
    resetting frame_count -- the failure this rig exists to avoid;
  * a one-note fixture plays from frame 0, so attaching late can miss the whole note.
The trace method itself records NES APU writes only and is empty for an SPC: it is used
purely as the pin.

THE SOCKET IS ONE CONNECTION FOR THE WHOLE RUN (a second connection gets WinError 10048 -
docs/48) and addresses are decimal (a hex string reads as 0). Responses are matched by id
because the fork can push unsolicited events onto the same stream.

Usage (launch mode: this tool starts the trusted headless build itself):
    python tools/lfo_oracle/measure_spc_lfo.py --fixture scratch/lfo/ff6-sweeps/ff6_d0_r23_x18.spc ^
        --out scratch/lfo/trace_d0_r23_x18.jsonl --wall-seconds 12
Usage (attach to an already-running instance):
    python tools/lfo_oracle/measure_spc_lfo.py --port 12345 --out trace.jsonl --wall-seconds 10

Exit codes: 0 ok | 2 bad arguments | 3 socket/MCP/launch failure | 4 port already busy |
5 emulator still running after its own timeout.

Output: one JSON header line, then one sample per line, then a final `{"meta":...}` line.
Sample line (compact array, keeps a 12 s run ~4 MB):
    [poll_index, frame_count, wall_seconds, pitch0, envx0, kon, pitch1, pitch2, pitch3]
"pitch" is the 14-bit S-DSP PITCH value ($x2 | (($x3 & 0x3F) << 8)); "envx" is ENVX.
"""
from __future__ import annotations

import argparse
import json
import os
import socket
import subprocess
import sys
import time
from pathlib import Path

EXE = Path(r"F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe")
DOTNET_ROOT = Path(r"F:\InfinityTester\SNES Version\.dotnet")
DEFAULT_LOG_DIR = Path(__file__).resolve().parents[2] / "scratch" / "lfo" / "logs"
PORT = 12345


def port_listening(port: int) -> bool:
    s = socket.socket()
    s.settimeout(0.2)
    try:
        s.connect(("127.0.0.1", port))
        return True
    except OSError:
        return False
    finally:
        s.close()


def motw_clean(exe: Path) -> bool:
    """The launch MUST be refused if the binary carries a Zone.Identifier: Windows would raise
    a SmartScreen prompt that needs a human to click Run, and an unattended run must never
    produce one (AGENTS.md section 7)."""
    if not exe.is_file():
        print(f"FATAL: Mesen MCP build not found: {exe}", file=sys.stderr)
        return False
    out = subprocess.run(
        ["powershell", "-NoProfile", "-NonInteractive", "-Command",
         f"$s = Get-Item -LiteralPath '{exe}' -Stream Zone.Identifier -ErrorAction SilentlyContinue; "
         f"if ($null -eq $s) {{ 'CLEAN' }} else {{ 'MOTW' }}"],
        capture_output=True, text=True, timeout=60)
    if out.stdout.strip() != "CLEAN":
        print(f"FATAL: {exe} carries a Mark of the Web (or could not be checked: "
              f"{out.stdout.strip()!r}); refusing to launch.", file=sys.stderr)
        return False
    return True


class Mesen:
    def __init__(self, port: int = PORT) -> None:
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.buf = b""
        self.next_id = 0
        self.requests = 0

    def rpc(self, method: str, **params):
        self.next_id += 1
        want = self.next_id
        req = {"id": want, "method": method}
        req.update(params)
        self.sock.sendall((json.dumps(req) + "\n").encode())
        self.requests += 1
        while True:
            while b"\n" not in self.buf:
                chunk = self.sock.recv(65536)
                if not chunk:
                    raise ConnectionError("MCP socket closed")
                self.buf += chunk
            line, self.buf = self.buf.split(b"\n", 1)
            try:
                msg = json.loads(line.decode())
            except json.JSONDecodeError:
                continue
            # The fork may push unsolicited events; a response is the one carrying OUR id.
            if msg.get("id") == want:
                return msg

    def state(self) -> dict:
        return self.rpc("get_state").get("result", {})

    def dsp(self) -> list[int]:
        res = self.rpc("read_memory", address=0, size=128, memory_type=23)
        result = res.get("result", {})
        # The fork answers `data`; accept `value` too rather than bind to one.
        value = result.get("data", result.get("value", []))
        return value if isinstance(value, list) else []

    def aram(self, address: int, size: int = 256) -> list[int]:
        """SPC ARAM (memory_type 21 = SpcRam): the driver's own state cells. The server clamps
        a single read to 256 bytes, so pages are read separately."""
        res = self.rpc("read_memory", address=address, size=size, memory_type=21)
        result = res.get("result", {})
        value = result.get("data", result.get("value", []))
        return value if isinstance(value, list) else []

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


def launch(fixture: Path, timeout_s: int, log_dir: Path):
    if not fixture.is_file():
        print(f"FATAL: fixture not found: {fixture}", file=sys.stderr)
        raise SystemExit(2)
    if not motw_clean(EXE):
        raise SystemExit(3)
    if not DOTNET_ROOT.is_dir():
        print(f"FATAL: DOTNET_ROOT not found: {DOTNET_ROOT}", file=sys.stderr)
        raise SystemExit(3)
    if port_listening(PORT):
        print(f"FATAL: port {PORT} is already listening; not killing anything, retry when free.",
              file=sys.stderr)
        raise SystemExit(4)
    log_dir.mkdir(parents=True, exist_ok=True)
    stamp = time.strftime("%H%M%S")
    tag = f"{fixture.stem}_{stamp}"
    out_log = log_dir / f"{tag}_out.log"
    err_log = log_dir / f"{tag}_err.log"
    env = dict(os.environ)
    env["DOTNET_ROOT"] = str(DOTNET_ROOT)
    # `--testRunner` returns before any Avalonia window is created (UI/Program.cs:74-76) and
    # sets MaximumSpeed. The two --audio switches and repeat=true keep the SPC player's
    # folder playlist from changing tracks on top of the pin (SnesConsole builds a playlist
    # from the folder of the loaded file).
    cmd = [
        str(EXE), "--testRunner", f"--timeout={timeout_s}", "--doNotSaveSettings", "--novideo",
        "--noaudio", "--audio.audioPlayerEnableTrackLength=false",
        "--audio.audioPlayerAutoDetectSilence=false", "--audioPlayer.repeat=true",
        str(fixture.resolve()),
    ]
    fo = open(out_log, "wb")
    fe = open(err_log, "wb")
    proc = subprocess.Popen(cmd, stdout=fo, stderr=fe, env=env,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    return proc, cmd, out_log, err_log


def connect_early(proc: subprocess.Popen, ready_s: float = 45.0):
    """Poll the port as soon as the process starts (the MCP server comes up before the ROM is
    loaded) and pin immediately. Returns (mcp, state_at_pin, wall_seconds_to_connect)."""
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < ready_s:
        if proc.poll() is not None:
            raise SystemExit(f"emulator exited during startup, code={proc.returncode}")
        if port_listening(PORT):
            try:
                m = Mesen()
            except OSError:
                time.sleep(0.01)
                continue
            dt = time.perf_counter() - t0
            st = m.state()
            try:
                pin = m.rpc("start_apu_trace")
            except ConnectionError:
                m.close()
                time.sleep(0.01)
                continue
            return m, st, pin, dt
        time.sleep(0.01)
    raise SystemExit("MCP port never became usable")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--fixture", help="launch this .spc in the trusted headless Mesen build")
    ap.add_argument("--port", type=int, default=PORT, help="attach to this MCP port")
    ap.add_argument("--out", required=True, help="JSONL output path")
    ap.add_argument("--wall-seconds", type=float, default=12.0,
                    help="how long to poll; emulated coverage is frames/60.0988 at whatever speed the fork runs")
    ap.add_argument("--timeout", type=int, default=0,
                    help="Mesen --testRunner timeout (s); default wall_seconds + 12")
    ap.add_argument("--log-dir", default=str(DEFAULT_LOG_DIR))
    ap.add_argument("--aram-cells", action="store_true",
                    help="also record the FF6 driver's own vibrato state cells per poll (SPC ARAM "
                         "$0151 control, $0111 delay countdown, $F6C0/1 rate/depth word, "
                         "$F7C0/1 phase word, $F8C0/1 output word) - 4 extra ARAM page reads/sample, "
                         "so the poll rate roughly halves")
    args = ap.parse_args()

    wall = args.wall_seconds
    timeout_s = args.timeout or int(wall + 12)
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    log_dir = Path(args.log_dir)
    launch_info = {}
    proc = None
    if args.fixture:
        proc, cmd, out_log, err_log = launch(Path(args.fixture), timeout_s, log_dir)
        launch_info = {"cmd": cmd, "stdout_log": str(out_log), "stderr_log": str(err_log),
                       "pid": proc.pid}
        m, state_connect, pin, connect_wall = connect_early(proc)
        launch_info["connect_wall_seconds"] = round(connect_wall, 4)
        launch_info["frame_at_connect"] = state_connect.get("frame_count")
    else:
        m = Mesen(args.port)
        state_connect = m.state()
        pin = m.rpc("start_apu_trace")
    pinned = bool(pin.get("result", {}).get("tracing"))
    state1 = m.state()

    rows = []
    f_first = None
    t0 = time.perf_counter()
    pending_meta = None
    try:
        while True:
            elapsed = time.perf_counter() - t0
            if elapsed > wall:
                break
            if proc is not None and proc.poll() is not None:
                pending_meta = {"emulator_exited": True, "exit_code": proc.returncode}
                break
            regs = m.dsp()
            cells = None
            if args.aram_cells:
                # The FF6 driver's own vibrato state, voice 0: $0151 control (nonzero = armed),
                # $0111 delay countdown, $F6C0/1 = (rate operand, depth operand) as stored by the
                # handler, $F7C0/1 = the phase word the step advances, $F8C0/1 = the output the
                # pitch law consumes. Pages are read whole because the server clamps to 256 B.
                pg0 = m.aram(0x0100, 0x100)
                pg6 = m.aram(0xF600, 0x100)
                pg7 = m.aram(0xF700, 0x100)
                pg8 = m.aram(0xF800, 0x100)
                if len(pg0) == 0x100 and len(pg6) == 0x100 and len(pg7) == 0x100 and len(pg8) == 0x100:
                    cells = [pg0[0x51], pg0[0x11], pg6[0xC0], pg6[0xC1], pg6[0xC2], pg6[0xC3],
                             pg7[0xC0], pg7[0xC1], pg7[0xC2], pg7[0xC3],
                             pg8[0xC0], pg8[0xC1], pg8[0xC2], pg8[0xC3]]
            st = m.state()
            frame = st.get("frame_count", -1)
            if len(regs) < 128 or not st.get("rom_loaded"):
                time.sleep(0.001)
                continue
            if f_first is None:
                f_first = frame
            row = [
                len(rows), frame, round(time.perf_counter() - t0, 6),
                regs[2] | ((regs[3] & 0x3F) << 8), regs[0x08], regs[0x4C],
                regs[0x12] | ((regs[0x13] & 0x3F) << 8),
                regs[0x22] | ((regs[0x23] & 0x3F) << 8),
                regs[0x32] | ((regs[0x33] & 0x3F) << 8),
            ]
            if args.aram_cells:
                row.append(cells if cells is not None else [-1] * 14)
            rows.append(row)
    finally:
        m.close()

    t_end = time.perf_counter()
    frame_last = rows[-1][1] if rows else (f_first or 0)
    f_first = f_first if f_first is not None else frame_last
    frames = frame_last - f_first
    meta = {
        "fixture": str(Path(args.fixture).resolve()) if args.fixture else None,
        "out": str(out_path),
        "pinned": pinned,
        "pin_response": pin,
        "state_at_connect": state_connect,
        "state_after_pin": state1,
        "samples": len(rows),
        "wall_seconds": round(t_end - t0, 4),
        "frame_first": f_first,
        "frame_last": frame_last,
        "frames": frames,
        "emulated_seconds": round(frames / 60.0988, 4),
        "emulated_fps": round(frames / max(t_end - t0, 1e-9), 2),
        "real_time_multiple": round(frames / max(t_end - t0, 1e-9) / 60.0988, 2),
        "polls_per_second": round(len(rows) / max(t_end - t0, 1e-9), 1),
        "polls_per_frame": round(len(rows) / max(frames, 1), 3),
        "mcp_requests": m.requests,
        "launch": launch_info,
    }
    if pending_meta:
        meta.update(pending_meta)
    with open(out_path, "w", encoding="utf-8") as fh:
        header = {"header": {"fixture": meta["fixture"], "pinned": pinned,
                             "state_at_connect": state_connect, "launch": launch_info,
                             "sample_fields": ["i", "frame", "wall", "pitch0", "envx0", "kon",
                                               "pitch1", "pitch2", "pitch3"],
                             "aram_cells": args.aram_cells,
                             "aram_cell_fields": ["$0151", "$0111", "$F6C0", "$F6C1", "$F6C2",
                                                  "$F6C3", "$F7C0", "$F7C1", "$F7C2", "$F7C3",
                                                  "$F8C0", "$F8C1", "$F8C2", "$F8C3"],
                             "emulated_seconds_formula": "frames / 60.0988"}}
        fh.write(json.dumps(header) + "\n")
        for row in rows:
            fh.write(json.dumps(row, separators=(",", ":")) + "\n")
        fh.write(json.dumps({"meta": meta}) + "\n")
    print(json.dumps(meta, indent=2))

    if proc is not None:
        # Let the TestRunner's own --timeout stop it; never kill the process.
        try:
            code = proc.wait(timeout=timeout_s + 20)
            print(f"mesen exited on its own code={code}")
        except subprocess.TimeoutExpired:
            print("WARNING: mesen still running past timeout+20s; leaving it (do not kill what you did not start)")
            return 5
    return 0


if __name__ == "__main__":
    sys.exit(main())
