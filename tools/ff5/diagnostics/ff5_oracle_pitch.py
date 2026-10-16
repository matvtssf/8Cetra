"""scratch/lead/ff5_oracle_pitch.py -- the CARTRIDGE's own note pitches, voice by voice.

WHY IT EXISTS. Every pitch claim about FF5 in this round is currently an inference: our decoder's key
arithmetic, our bank's unity key, and the player's pitch register. `akseq_cue_log` reports what OUR player
does, and `akseq_bank` reports what OUR bank holds -- neither is the cartridge. The S-DSP register file is:
`$x2/$x3` is the voice's 14-bit pitch, `$x4` its SRCN, `$x9` its envelope level and `$4C` the key-on
register. Sampling them while a `.spc` runs gives the pitches the hardware actually played, in the same
units our player's register uses, with no table in between.

USAGE (with Mesen already launched headless by tools/mesen_launch.ps1):
    python scratch/lead/ff5_oracle_pitch.py --seconds 25 --voice 1
"""
from __future__ import annotations

import argparse
import json
import socket
import sys
import time

HOST, PORT = "127.0.0.1", 12345
DSP_REGS = 23


class Mcp:
    def __init__(self) -> None:
        self.sock = socket.create_connection((HOST, PORT), timeout=15)
        self.buf = b""
        self.next_id = 1

    def call(self, method, **params):
        req = {"id": self.next_id, "method": method}
        if params:
            req["params"] = params
        self.next_id += 1
        self.sock.sendall((json.dumps(req) + "\n").encode())
        while b"\n" not in self.buf:
            chunk = self.sock.recv(1 << 20)
            if not chunk:
                raise RuntimeError("closed")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line.decode())

    def regs(self):
        r = self.call("read_memory", address=0, size=128, memory_type=DSP_REGS)
        d = list((r.get("result") or {}).get("data") or [])
        return d if len(d) == 128 else None

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=25.0)
    ap.add_argument("--voice", type=int, default=-1)
    ap.add_argument("--skip", type=float, default=0.0,
                    help="discard this many seconds first (docs/48: the first ~1000 frames are snapshot state)")
    a = ap.parse_args()

    mcp = Mcp()
    voices = range(8) if a.voice < 0 else [a.voice]
    # Per voice: the run of (pitch, srcn) observed while the envelope is alive.
    runs: dict[int, list[tuple[int, int, int]]] = {v: [] for v in voices}
    samples = 0
    t0 = time.time()
    while time.time() - t0 < a.skip:
        time.sleep(0.02)
    start = time.time()
    try:
        while time.time() - start < a.seconds:
            d = mcp.regs()
            if d is None:
                continue
            samples += 1
            kon = d[0x4C]
            for v in voices:
                base = v << 4
                srcn = d[base | 0x04]
                pitch = (d[base | 0x02] | (d[base | 0x03] << 8)) & 0x3FFF
                envx = d[base | 0x08]
                if envx > 0 and pitch > 0:
                    runs[v].append((pitch, srcn, kon))
    except Exception as exc:  # noqa: BLE001
        print(f"  (fork died after {time.time() - start:.1f} s: {type(exc).__name__}: {exc})")
    finally:
        mcp.close()

    print(f"  {samples} register reads over {time.time() - start:.1f} s\n")
    for v in voices:
        rows = runs[v]
        if not rows:
            print(f"voice {v}: silent")
            continue
        # Collapse consecutive equal (pitch, srcn) into runs, which is what a note looks like from outside.
        collapsed: list[tuple[int, int, int]] = []
        for pitch, srcn, kon in rows:
            if collapsed and collapsed[-1][0] == pitch and collapsed[-1][1] == srcn:
                collapsed[-1] = (pitch, srcn, collapsed[-1][2] + 1)
            else:
                collapsed.append((pitch, srcn, 1))
        distinct = sorted({p for p, _, _ in rows})
        print(f"voice {v}: {len(rows)} reads, {len(collapsed)} distinct pitch segments, "
              f"{len(distinct)} distinct pitches, range ${min(distinct):04X}..${max(distinct):04X}")
        for pitch, srcn, count in collapsed[:60]:
            print(f"    pitch=${pitch:04X} ({pitch / 4096.0:.4f} x unity)  srcn={srcn:<3}  reads={count}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
