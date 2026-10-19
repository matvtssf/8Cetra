#!/usr/bin/env python3
"""measure_spc_lfo.py -- poll the S-DSP PITCH registers through Mesen's MCP while an
.spc snapshot plays, and write the per-voice series as JSONL.

This is the SNES twin of the PS1 rig: the .spc runs the UNMODIFIED game driver in
Mesen 2 (headless, tools/mesen_launch.ps1), and this script samples the DSP register
file over emulated time. PITCH is a playback-rate multiplier (0x1000 = unity), so the
LFO's excursion and period fall straight out of the series.

Usage:
    python tools/lfo_oracle/measure_spc_lfo.py --port 12345 --seconds 45 --out scratch/lfo/ff6_gau.jsonl

The socket is ONE connection for the whole run (a second connection gets WinError
10048 - docs/48); addresses are decimal (a hex string reads as 0 - docs/48).

Exit codes: 0 ok | 2 bad arguments | 3 socket/MCP failure.
"""
from __future__ import annotations

import argparse
import json
import socket
import sys
import time


class Mesen:
    def __init__(self, port: int) -> None:
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.buf = b""
        self.next_id = 0

    def rpc(self, method: str, **params):
        self.next_id += 1
        want = self.next_id
        req = {"id": want, "method": method}
        req.update(params)
        self.sock.sendall((json.dumps(req) + "\n").encode())
        while True:
            while b"\n" not in self.buf:
                chunk = self.sock.recv(65536)
                if not chunk:
                    raise SystemExit(3)
                self.buf += chunk
            line, self.buf = self.buf.split(b"\n", 1)
            try:
                msg = json.loads(line.decode())
            except json.JSONDecodeError:
                continue
            # The fork may push unsolicited events; a response is the one carrying OUR id (measured
            # 2026-10-19: a mixed stream made a naive reader return an event and index off the end).
            if msg.get("id") == want:
                return msg

    def dsp_registers(self) -> list[int]:
        res = self.rpc("read_memory", address=0, size=128, memory_type=23)
        result = res.get("result", {})
        # The fork answers `data`; some builds have answered `value`. Accept both rather than bind to
        # one (measured 2026-10-19 on the F: rig: `data`).
        value = result.get("data", result.get("value", []))
        return value if isinstance(value, list) else []

    def frame_count(self) -> int:
        res = self.rpc("get_state")
        return int(res.get("result", {}).get("frame_count", 0))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=12345)
    ap.add_argument("--seconds", type=float, default=45.0)
    ap.add_argument("--out", required=True)
    ap.add_argument("--poll-hz", type=float, default=100.0, help="register polls per second")
    args = ap.parse_args()

    m = Mesen(args.port)
    state = m.rpc("get_state").get("result", {})
    if not state.get("rom_loaded"):
        print("no snapshot loaded", file=sys.stderr)
        return 3
    print(f"snapshot loaded, console {state.get('console_type')}, frame {state.get('frame_count')}")

    period = 1.0 / args.poll_hz
    start = time.perf_counter()
    n = 0
    with open(args.out, "w", encoding="utf-8") as fh:
        while time.perf_counter() - start < args.seconds:
            t = time.perf_counter() - start
            regs = m.dsp_registers()
            if len(regs) < 128:
                time.sleep(0.005)
                continue
            frame = m.frame_count()
            rec = {"t": round(t, 4), "frame": frame}
            for v in range(8):
                rec[f"p{v}"] = regs[v * 16 + 2] | (regs[v * 16 + 3] << 8)
                rec[f"e{v}"] = regs[v * 16 + 8]   # ENVX (regs +9 is OUTX)
            rec["kon"] = regs[0x4C]
            fh.write(json.dumps(rec) + "\n")
            n += 1
            time.sleep(max(0.0, period - (time.perf_counter() - start - t)))
    print(f"wrote {n} polls to {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
