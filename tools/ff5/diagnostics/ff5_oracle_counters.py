#!/usr/bin/env python3
"""Measure the FF5 driver's OWN note spacing, from its duration counters -- not from pitch.

WHY THIS EXISTS, and it is the lesson that cost the most in this project's FF5 work. Every timing number
before this tool came from sampling the DSP's pitch registers and treating a pitch CHANGE as a note. That is
wrong in both directions: a bend or a tie holds one pitch across several notes (so several notes read as one
long "note"), and a repeated pitch inside a phrase reads as two notes that never started. MEASURED, the
strings of `218 The Silent Beyond` came out 0.9152 s apart by that detector -- 54 ticks at the song's own
59.03 ticks/s -- against 96-tick notes in the sequence, a factor of 1.78 that looked like a real defect and
was not one.

THE AUTHORITATIVE SOURCE IS THE DRIVER'S OWN COUNTER. `sub_03E7` (note byte) does

    $03F5  CD 0F     MOV X,#$0F
    $03F7  9E        DIV             ; A = op / 15 (the note index), Y = op % 15 (the duration index)
    $03F8  F8 05     MOV X,$05       ; X = this voice's index * 2
    $03FA  F6 2F 19  MOV A,$192F+Y   ; the duration table lives at ARAM $192F
    $03FD  D4 3C     MOV $3C+X,A     ; ...into THIS VOICE's counter at $3C + 2*voice

and the per-tick routine decrements `$3C + 2*voice` once per musical tick. So the counter's RELOAD VALUE is
the note's written length and the GAP BETWEEN RELOADS is the spacing the cartridge actually plays. Both are
in ticks, so neither the tempo nor an onset model is involved.

WHAT IT PRINTS: per voice, the reload values and the gap between reloads, in emulated seconds AND in ticks at
the song's own rate. The gap equalling the value is the driver saying "the spacing is the duration", which is
what a faithful conversion must reproduce.

USAGE (a Mesen MCP instance must already be on --mcp-port, see tools/mesen_launch.ps1):

    python tools/ff5/diagnostics/ff5_oracle_counters.py --seconds 150
    python tools/ff5/diagnostics/ff5_oracle_counters.py --seconds 150 --voice 4 --ticks-per-second 59.03
"""

from __future__ import annotations

import argparse
import collections
import json
import socket
import sys

# Mesen's own memory-type id for the SPC's 64 KiB of ARAM. IDENTIFIED RATHER THAN GUESSED: the duration table
# at ARAM $192F is `C0 90 60 40 48 30 20 24 18 10 0C 08 06 04 03`, and searching the memory types for that
# byte pattern finds it under type 1 -- which also proves the emulator is running the same song the snapshot
# holds, because the table matches byte for byte.
ARAM_MEMORY_TYPE = 1
DURATION_TABLE = 0x192F
COUNTER_BASE = 0x3C  # $3C + 2*voice
COUNTER_STRIDE = 2
DSP_FRAMES_PER_SECOND = 60.0988


class Mcp:
    def __init__(self, host: str, port: int) -> None:
        self.sock = socket.create_connection((host, port), timeout=30)
        self.next_id = 1

    def call(self, method: str, **params):
        req = {"id": self.next_id, "method": method}
        self.next_id += 1
        if params:
            req["params"] = params
        self.sock.sendall((json.dumps(req) + "\n").encode())
        buf = b""
        while b"\n" not in buf:
            chunk = self.sock.recv(1 << 20)
            if not chunk:
                raise RuntimeError("the MCP connection closed")
            buf += chunk
        return json.loads(buf.split(b"\n")[0].decode())

    def frame(self) -> int:
        return int((self.call("get_state").get("result") or {}).get("frame_count") or 0)

    def read(self, address: int, size: int):
        for _ in range(4):
            r = self.call("read_memory", address=address, size=size, memory_type=ARAM_MEMORY_TYPE)
            data = (r.get("result") or {}).get("data")
            if data and len(data) == size:
                return bytes(data)
        return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=12345)
    ap.add_argument("--seconds", type=float, default=60.0,
                    help="how many EMULATED seconds to sample (the fork runs ~11x real time)")
    ap.add_argument("--voice", type=int, default=-1, help="one voice, or -1 for all eight")
    ap.add_argument("--ticks-per-second", type=float, default=59.03,
                    help="the song's rate, from its `dp $7D` through the law in docs/57 section 9")
    ap.add_argument("--rows", type=int, default=24)
    a = ap.parse_args()

    mcp = Mcp(a.host, a.port)
    voices = range(8) if a.voice < 0 else [a.voice]

    # A POSITIVE CONTROL, and it is not decoration: if the table is not where the driver reads it, this is not
    # an FF5 snapshot and every number below would be a reading of something else.
    table = mcp.read(DURATION_TABLE, 15)
    want = bytes([0xC0, 0x90, 0x60, 0x40, 0x48, 0x30, 0x20, 0x24, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03])
    if table is None or table != want:
        print(f"REFUSING: the duration table at ARAM ${DURATION_TABLE:04X} does not match FF5's.")
        print(f"  got      {table.hex(' ') if table else '(unreadable)'}")
        print(f"  expected {want.hex(' ')}")
        return 2
    print(f"the FF5 duration table is live at ARAM ${DURATION_TABLE:04X} and matches the snapshot byte for byte\n")

    prev = None
    events: dict[int, list[tuple[float, int]]] = collections.defaultdict(list)
    seconds_at: dict[int, list[float]] = collections.defaultdict(list)
    ticks_at: dict[int, list[float]] = collections.defaultdict(list)
    start = mcp.frame()
    samples = 0
    while True:
        t = (mcp.frame() - start) / DSP_FRAMES_PER_SECOND
        if t >= a.seconds:
            break
        data = mcp.read(COUNTER_BASE, 16)
        if data is None:
            continue
        samples += 1
        if prev is not None:
            for v in voices:
                i = v * COUNTER_STRIDE
                if data[i] > prev[i]:
                    events[v].append((t, data[i]))
        prev = data
    elapsed = (mcp.frame() - start) / DSP_FRAMES_PER_SECOND

    print(f"{samples} samples over {elapsed:.1f} EMULATED seconds "
          f"(the fork runs ~11x real time, so this is ~{elapsed / 11.24:.1f} s of wall clock)\n")
    for v in voices:
        ev = events.get(v) or []
        if not ev:
            print(f"voice {v} (${COUNTER_BASE + v * COUNTER_STRIDE:02X}): no reloads seen")
            continue
        values = collections.Counter(value for _, value in ev)
        print(f"voice {v} (${COUNTER_BASE + v * COUNTER_STRIDE:02X}): {len(ev)} reloads, values "
              f"{dict(values.most_common(4))}")
        # A GAP IS ONLY MEANINGFUL BETWEEN RELOADS OF THE SAME VALUE, because two different lengths in a row
        # would otherwise be compared as though they were the same note.
        for value, _count in values.most_common(2):
            same = [t for t, val in ev if val == value]
            gaps = [same[i + 1] - same[i] for i in range(len(same) - 1)]
            if not gaps:
                continue
            ticks = sorted(g * a.ticks_per_second for g in gaps)
            median = ticks[len(ticks) // 2]
            print(f"    value {value:<4} -> {len(gaps):<4} gaps, median {median:6.1f} ticks "
                  f"(min {ticks[0]:.1f}, max {ticks[-1]:.1f})")
        print(f"    first {a.rows} reloads: " +
              ", ".join(f"{value}@{t:.2f}s" for t, value in ev[:a.rows]))
        print()

    print("READ IT LIKE THIS: the gap's median should EQUAL the reload value, because the driver reloads the")
    print("counter as the next note byte is processed. A gap that is shorter than its value means the voice is")
    print("being re-keyed early; a gap that is longer means notes are being skipped.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
