#!/usr/bin/env python3
"""Capture the FF5 driver as it runs: DSP registers and ARAM windows, timestamped by EMULATED FRAMES.

WHY FRAMES AND NOT WALL CLOCK. This Mesen fork runs at ~11.24x real time (measured: `frame_count` 4757 ->
8134 in 5.00 s of wall clock). A wall-clock timestamp therefore compresses every interval by that factor and
reported a 0.9 s note as 0.08 s in an earlier round of this project. `get_state`'s `frame_count` is the
emulator's own progress and needs no calibration.

WHY IT SAMPLES IN CHUNKS. One `get_state` per sample halves the rate. The emulator's speed is stable over a
few milliseconds, so N samples between two `frame_count` reads are timestamped by linear interpolation inside
the chunk -- thousands of emulated samples per second, which resolves a 6-25 Hz LFO and a 10-tick delay.

USAGE (Mesen must already be running headless; start it with tools/mesen_launch.ps1 -Rom <file>):

    python tools/ff5/diagnostics/ff5_probe.py --seconds 6 --out run.json
    python tools/ff5/diagnostics/ff5_probe.py --seconds 6 --aram 0x3C:16 --out run.json
    python tools/ff5/diagnostics/ff5_probe.py --sheet run.json --voice 0 --pitch

THE OUTPUT is JSON so an analysis can be re-run without re-measuring:
    {"frames": [...], "dsp": [[128 bytes] per sample], "aram": {"60": [[n bytes] per sample]}}
"""

from __future__ import annotations

import argparse
import json
import socket
import sys

HOST, PORT = "127.0.0.1", 12345
ARAM_MEMORY_TYPE = 1     # identified, not guessed: the duration table at ARAM $192F is found under this id
DSP_MEMORY_TYPE = 23     # the 128-byte S-APU register file
FRAMES_PER_SECOND = 60.0988
CHUNK = 40               # samples between two frame_count reads


class Mcp:
    def __init__(self, host: str = HOST, port: int = PORT) -> None:
        self.sock = socket.create_connection((host, port), timeout=30)
        self.next_id = 1

    def call(self, method: str, **params):
        request = {"id": self.next_id, "method": method}
        self.next_id += 1
        if params:
            request["params"] = params
        self.sock.sendall((json.dumps(request) + "\n").encode())
        buffer = b""
        while b"\n" not in buffer:
            chunk = self.sock.recv(1 << 20)
            if not chunk:
                raise RuntimeError("the MCP connection closed")
            buffer += chunk
        return json.loads(buffer.split(b"\n")[0].decode())

    def frame(self) -> int:
        return int((self.call("get_state").get("result") or {}).get("frame_count") or 0)

    def read(self, address: int, size: int, memory_type: int):
        for _ in range(4):
            reply = self.call("read_memory", address=address, size=size, memory_type=memory_type)
            data = (reply.get("result") or {}).get("data")
            if data and len(data) == size:
                return bytes(data)
        return None


def parse_window(text: str):
    """'0x3C:16' -> (0x3C, 16)."""
    address, _, size = text.partition(":")
    return int(address, 0), int(size, 16) if size.lower().startswith("0x") else int(size or "16", 0)


def capture(mcp: Mcp, seconds: float, windows) -> dict:
    samples = {"frames": [], "dsp": [], "aram": {str(address): [] for address, _ in windows}}
    start = mcp.frame()
    while True:
        # One frame read per chunk, then the samples, with the timestamps interpolated between them.
        begin = mcp.frame()
        raw = []
        for _ in range(CHUNK):
            dsp = mcp.read(0, 128, DSP_MEMORY_TYPE)
            aram = [(address, mcp.read(address, size, ARAM_MEMORY_TYPE)) for address, size in windows]
            if dsp is None or any(data is None for _, data in aram):
                continue
            raw.append((dsp, aram))
        end = mcp.frame()
        if not raw:
            continue
        step = (end - begin) / float(len(raw)) if end > begin else 0.0
        for index, (dsp, aram) in enumerate(raw):
            samples["frames"].append(begin + step * index)
            samples["dsp"].append(list(dsp))
            for (address, _), (_, data) in zip(windows, aram):
                samples["aram"][str(address)].append(list(data))
        if (end - start) / FRAMES_PER_SECOND >= seconds:
            break
    return samples


def seconds_since_start(samples: dict) -> list:
    frames = samples["frames"]
    first = frames[0] if frames else 0
    return [(frame - first) / FRAMES_PER_SECOND for frame in frames]


def print_sheet(samples: dict, voice: int, show_pitch: bool) -> int:
    """A compact sheet: time, the voice's pitch, envelope, volume -- enough to eyeball an onset."""
    times = seconds_since_start(samples)
    base = voice << 4
    print(f"{'t(s)':>9} {'frame':>7} {'pitch':>6} {'envx':>5} {'volL':>5} {'volR':>5} {'srcn':>4}  pitch-cents")
    last = None
    for index, dsp in enumerate(samples["dsp"]):
        pitch = dsp[base | 0x02] | (dsp[base | 0x03] << 8)
        if not show_pitch:
            print(f"{times[index]:9.4f} {int(samples['frames'][index]):7d} {pitch:6d} {dsp[base | 0x08]:5d} "
                  f"{dsp[base | 0x00]:5d} {dsp[base | 0x01]:5d} {dsp[base | 0x04]:4d}")
            continue
        cents = ""
        if last and pitch > 0 and last > 0:
            import math
            cents = f"{1200.0 * math.log2(pitch / last):+8.2f}"
        if pitch != last:
            print(f"{times[index]:9.4f} {int(samples['frames'][index]):7d} {pitch:6d} {dsp[base | 0x08]:5d} "
                  f"{dsp[base | 0x00]:5d} {dsp[base | 0x01]:5d} {dsp[base | 0x04]:4d} {cents}")
        last = pitch
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default=HOST)
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--seconds", type=float, default=6.0,
                    help="how long to sample, in EMULATED seconds (the fork runs ~11x real time)")
    ap.add_argument("--aram", action="append", default=[], metavar="ADDR:SIZE",
                    help="an ARAM window to sample as well, e.g. --aram 0x3C:16")
    ap.add_argument("--out", default="")
    ap.add_argument("--sheet", default="", help="read a capture back and print a sheet instead of capturing")
    ap.add_argument("--voice", type=int, default=0)
    ap.add_argument("--pitch", action="store_true", help="sheet: only rows where the pitch changes")
    args = ap.parse_args()

    if args.sheet:
        with open(args.sheet, "r", encoding="utf-8") as handle:
            return print_sheet(json.load(handle), args.voice, args.pitch)

    windows = [parse_window(text) for text in args.aram]
    mcp = Mcp(args.host, args.port)
    samples = capture(mcp, args.seconds, windows)
    elapsed = (samples["frames"][-1] - samples["frames"][0]) / FRAMES_PER_SECOND if samples["frames"] else 0.0
    print(f"{len(samples['frames'])} samples over {elapsed:.2f} EMULATED seconds "
          f"({len(samples['frames']) / elapsed:.0f}/s)" if elapsed > 0 else "no samples")
    if args.out:
        with open(args.out, "w", encoding="utf-8") as handle:
            json.dump(samples, handle)
        print(f"wrote {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
