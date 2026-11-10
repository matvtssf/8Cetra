#!/usr/bin/env python3
"""ff5_live_stream_watch - watch the RUNNING (visible) Mesen for driver-rewritten sample payloads.

The user drives the game; this only observes. It polls the DIR-listed payload spans (256-byte MCP reads,
so small spans only) and reports, per slot, every distinct payload state the DRIVER wrote, with the frame
number and the bytes -- the measurement a `.spc` snapshot cannot give, because the game side that streams
is absent from a snapshot.

    python tools/ff5_live_stream_watch.py --seconds 300 --out scratch/ff5_stream/states.json
"""
import argparse
import json
import os
import socket
import time

PORT = 12345
MEM_ARAM = 21
MEM_DSP = 23


class Mcp:
    def __init__(self, port=PORT, timeout=20.0):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.buf = b""
        self._id = 0

    def call(self, method, **params):
        self._id += 1
        req = {"id": self._id, "method": method}
        if params:
            req["params"] = params
        self.sock.sendall((json.dumps(req) + "\n").encode())
        while b"\n" not in self.buf:
            chunk = self.sock.recv(262144)
            if not chunk:
                raise RuntimeError("socket closed")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line.decode("utf-8", "replace"))

    def read(self, mtype, addr, size):
        out = b""
        while len(out) < size:
            n = min(256, size - len(out))
            r = self.call("read_memory", memory_type=mtype, address=addr + len(out), size=n)
            data = r["result"]["data"]
            out += bytes(data) if isinstance(data, list) else bytes.fromhex(data)
        return out

    def frame(self):
        try:
            return int(self.call("get_state")["result"]["frame_count"])
        except Exception:
            return 0


def walk_brr(aram, start, limit=0x2000):
    blocks, at = 0, start
    while at + 9 <= len(aram) and blocks < limit:
        hdr = aram[at]
        blocks += 1
        at += 9
        if hdr & 1:
            break
    return blocks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=300.0)
    ap.add_argument("--out", default="scratch/ff5_stream/states.json")
    ap.add_argument("--slots", default="")  # optional "0-7"
    args = ap.parse_args()

    mcp = Mcp()
    dsp = mcp.read(MEM_DSP, 0, 0x80)
    dir_base = dsp[0x5D] << 8
    print(f"DIR base ${dir_base:04X}")
    entry = mcp.read(MEM_ARAM, dir_base, 512)
    wanted = None
    if args.slots:
        lo, _, hi = args.slots.partition("-")
        wanted = set(range(int(lo), int(hi or lo) + 1))
    spans = []
    for i in range(8):  # the resident kit: the streamed-noise instrument lives here
        if wanted is not None and i not in wanted:
            continue
        start = entry[i * 4] | (entry[i * 4 + 1] << 8)
        loop = entry[i * 4 + 2] | (entry[i * 4 + 3] << 8)
        if start in (0, 0xFFFF):
            continue
        head = mcp.read(MEM_ARAM, start, 256)
        blocks = walk_brr(head, 0) if False else None
        # walk from a first read; BRR spans here are small (<= 63 bytes), so one read covers them
        blocks = 0
        at = 0
        while at + 9 <= len(head) and blocks < 64:
            hdr = head[at]
            blocks += 1
            at += 9
            if hdr & 1:
                break
        spans.append({"slot": i, "start": start, "loop": loop, "bytes": blocks * 9})
    for sp in spans:
        print(f"  slot {sp['slot']}: start ${sp['start']:04X} loop ${sp['loop']:04X} {sp['bytes']} B")

    states = {sp["slot"]: [] for sp in spans}
    seen = {sp["slot"]: {} for sp in spans}
    f0 = mcp.frame()
    end = time.time() + args.seconds
    polls = 0
    last_report = 0
    while time.time() < end:
        buf = mcp.read(MEM_ARAM, min(s["start"] for s in spans), 512)
        base = min(s["start"] for s in spans)
        f = mcp.frame()
        polls += 1
        for sp in spans:
            payload = buf[sp["start"] - base: sp["start"] - base + sp["bytes"]]
            h = hash(payload)
            if h not in seen[sp["slot"]]:
                seen[sp["slot"]][h] = len(states[sp["slot"]])
                states[sp["slot"]].append({"frame": f, "hex": payload.hex()})
                if len(states[sp["slot"]]) <= 8:
                    print(f"  slot {sp['slot']} STATE {len(states[sp['slot']])} at frame {f} "
                          f"({sp['bytes']} B) {payload[:12].hex()}")
        if polls - last_report >= 2000:
            last_report = polls
            moving = {k: len(v) for k, v in states.items() if len(v) > 1}
            print(f"  ... {polls} polls, frame {f}, animated so far: {moving}")
        time.sleep(0.001)

    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w") as fh:
        json.dump({"spans": spans, "frames_watched": mcp.frame() - f0, "polls": polls,
                   "states": {str(k): v for k, v in states.items()}}, fh)
    print("animated slots:", {k: len(v) for k, v in states.items() if len(v) > 1})
    print("wrote", args.out)


if __name__ == "__main__":
    main()
