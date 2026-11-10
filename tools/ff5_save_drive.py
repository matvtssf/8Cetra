#!/usr/bin/env python3
"""ff5_save_drive - boot the FF5 cartridge headless, load the battery save, and watch the S-DSP.

WHY THIS EXISTS. The FF5 streamed-noise instrument (the resident SFX noise sample whose contents the game
writes into ARAM in real time) cannot be captured from a `.spc` snapshot: the snapshot restores the APU and
the game side that does the streaming is absent, so every capture measured the payload static. The user
supplied a battery save (`FF5SNES/11 Lonka Ruins.srm`, installed as Mesen's
`Documents/Mesen2/Saves/Final Fantasy V (Japan).srm`) so the REAL game can be booted and driven.

WHAT IT DOES, in steps, each reported:
  1. connect to the MCP on 127.0.0.1:12345 (ONE socket per session);
  2. screenshot the boot/title state;
  3. press START, then A, with waits, screenshotting after each step, and watch the DSP for key-ons --
     music starting is the proof the save loaded;
  4. `--capture` then samples every DIR-listed payload span each poll and reports which slots the DRIVER
     rewrites, at what interval, with the distinct payload states saved to JSON.

SNES button bitmask (Mesen's SnesButton order): B=1 Y=2 Select=4 Start=8 Up=16 Down=32 Left=64 Right=128
A=256 X=512 L=1024 R=2048.

USAGE
    python tools/ff5_save_drive.py --boot-check
    python tools/ff5_save_drive.py --load-game
    python tools/ff5_save_drive.py --capture --seconds 20 --out scratch/ff5_stream/live.json
"""
import argparse
import json
import os
import socket
import struct
import sys
import time

PORT = 12345
MEM_SPC_RAM = 21
MEM_SPC_DSP = 23

BTN = {"b": 1, "y": 2, "select": 4, "start": 8, "up": 16, "down": 32, "left": 64, "right": 128,
       "a": 256, "x": 512, "l": 1024, "r": 2048}


class Mcp:
    def __init__(self, port=PORT, timeout=20.0):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.buf = b""
        self._id = 0

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def call(self, method, **params):
        self._id += 1
        req = {"id": self._id, "method": method}
        if params:
            req["params"] = params
        self.sock.sendall((json.dumps(req) + "\n").encode())
        while b"\n" not in self.buf:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise RuntimeError("socket closed")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line.decode("utf-8", "replace"))

    def state(self):
        return self.call("get_state").get("result", {})

    def read(self, memory_type, address, size):
        r = self.call("read_memory", memory_type=memory_type, address=address, size=size)
        res = r.get("result") or {}
        data = res.get("data")
        if isinstance(data, list):
            return bytes(data)
        if isinstance(data, str):
            return bytes.fromhex(data)
        raise RuntimeError("read_memory returned no data: %r" % (r,))

    def buttons(self, value, frames=6):
        self.call("set_input", port=0, buttons=value)
        self.wait_frames(frames)
        self.call("set_input", port=0, buttons=0)
        self.wait_frames(2)

    def wait_frames(self, n):
        start = self.frame()
        limit = time.time() + 20.0
        while self.frame() < start + n:
            if time.time() > limit:
                return False
            time.sleep(0.004)
        return True

    def frame(self):
        try:
            return int(self.state().get("frame_count", 0))
        except (TypeError, ValueError):
            return 0

    def dsp(self):
        return self.read(MEM_SPC_DSP, 0, 0x80)

    def shot(self, path):
        self.call("take_screenshot", path=path)


def music_watch(mcp, frames=600, label=""):
    """Watch KON ($4C) and ENVX ($x8) for key-on activity: the proof music is playing."""
    events = 0
    kon_seen = 0
    voices = set()
    end = mcp.frame() + frames
    while mcp.frame() < end:
        d = mcp.dsp()
        kon = d[0x4C]
        if kon:
            kon_seen += 1
            for v in range(8):
                if kon & (1 << v):
                    voices.add((v, d[v * 0x10 + 4]))
        for v in range(8):
            if d[v * 0x10 + 8] > 2:  # ENVX
                events += 1
                break
        time.sleep(0.002)
    print(f"  {label}kon writes {kon_seen}, frames with a sounding voice {events}, "
          f"voices/srcn {sorted(voices)[:8]}")
    return kon_seen, events


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--shot-dir", default=os.path.join("scratch", "ff5_stream"))
    ap.add_argument("--boot-check", action="store_true")
    ap.add_argument("--load-game", action="store_true")
    ap.add_argument("--capture", action="store_true")
    ap.add_argument("--seconds", type=float, default=20.0)
    ap.add_argument("--out", default=os.path.join("scratch", "ff5_stream", "live.json"))
    args = ap.parse_args()

    os.makedirs(args.shot_dir, exist_ok=True)
    mcp = Mcp(args.port)
    st = mcp.state()
    print("ROM loaded:", st.get("rom_loaded"), " frame:", st.get("frame_count"))

    if args.boot_check:
        p = os.path.join(args.shot_dir, "boot.png")
        mcp.shot(p)
        print("screenshot:", p, os.path.getsize(p) if os.path.exists(p) else "MISSING")
        print("music watch (title):")
        music_watch(mcp, 240, "title ")

    if args.load_game:
        print("press START ...")
        mcp.buttons(BTN["start"], 6)
        mcp.wait_frames(90)
        p1 = os.path.join(args.shot_dir, "after_start.png")
        mcp.shot(p1)
        print("  screenshot:", p1, os.path.getsize(p1) if os.path.exists(p1) else "MISSING")
        print("press A (load the save) ...")
        mcp.buttons(BTN["a"], 6)
        mcp.wait_frames(180)
        p2 = os.path.join(args.shot_dir, "after_a.png")
        mcp.shot(p2)
        print("  screenshot:", p2, os.path.getsize(p2) if os.path.exists(p2) else "MISSING")
        print("music watch (in game):")
        music_watch(mcp, 600, "game  ")

    if args.capture:
        capture(mcp, args)
    mcp.close()


def walk_brr(aram, start, limit=0x2000):
    blocks = 0
    at = start
    while at + 9 <= len(aram) and blocks < limit:
        hdr = aram[at]
        blocks += 1
        at += 9
        if hdr & 1:
            return blocks
    return blocks


def capture(mcp, args):
    """Sample every DIR-listed payload each poll; report which slots the DRIVER rewrites."""
    dsp = mcp.dsp()
    dir_base = dsp[0x5D] << 8
    aram = mcp.read(MEM_SPC_RAM, 0, 0x10000)
    slots = []
    for i in range(128):
        e = dir_base + i * 4
        start = aram[e] | (aram[e + 1] << 8)
        loop = aram[e + 2] | (aram[e + 3] << 8)
        if start in (0, 0xFFFF):
            continue
        blocks = walk_brr(aram, start)
        if blocks < 2:
            continue
        slots.append({"slot": i, "start": start, "loop": loop, "bytes": blocks * 9})
    print(f"DIR slots with payloads: {len(slots)}")

    states = {s["slot"]: set() for s in slots}
    changes = {s["slot"]: [] for s in slots}
    first_seen = {}
    frames = int(args.seconds * 60.0988)
    start_frame = mcp.frame()
    polls = 0
    while mcp.frame() - start_frame < frames:
        aram = mcp.read(MEM_SPC_RAM, 0, 0x10000)
        f = mcp.frame()
        polls += 1
        for s in slots:
            payload = aram[s["start"]:s["start"] + s["bytes"]]
            h = hash(payload)
            if h not in states[s["slot"]]:
                states[s["slot"]].add(h)
                if s["slot"] in first_seen:
                    changes[s["slot"]].append({"frame": f, "state": len(states[s["slot"]])})
                    if len(states[s["slot"]]) <= 6:
                        print(f"  slot {s['slot']:3d} changed at frame {f} "
                              f"(state {len(states[s['slot']])}, {s['bytes']} B)")
                else:
                    first_seen[s["slot"]] = True
        time.sleep(0.002)

    animated = {k: v for k, v in changes.items() if v}
    print(f"polls {polls}; slots rewritten by the driver: {sorted(animated)}")
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w") as fh:
        json.dump({"slots": slots, "animated": {str(k): v for k, v in animated.items()},
                   "distinct_states": {str(k): len(v) for k, v in states.items()}}, fh, indent=1)
    print("wrote", args.out)


if __name__ == "__main__":
    main()
