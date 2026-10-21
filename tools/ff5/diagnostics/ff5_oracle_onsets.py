"""tools/ff5/diagnostics/ff5_oracle_onsets.py -- the CARTRIDGE's note onsets, per instrument.

WHY IT EXISTS. Three of the user's FF5 reports name LAYERS ("the harp should delay a bit", "the strings play
longer than they should", "the flute plays different notes at the ending"), and every one of them is a claim
about WHEN notes start and HOW LONG they last. The S-DSP register file answers that directly: `$x2/$x3` is the
voice's pitch, `$x4` its SRCN, `$x9` its envelope level and `$4C` the key-on register. Recording those with a
timestamp per read gives, per instrument, the onset list and the sounding spans.

The instrument names come from the project's own tables: `instruments/ff5.names.json` keyed by the slot map, so for
`218 The Silent Beyond` slot 32 is the flute, 34 the harp and 36 the strings.

USAGE (with Mesen already launched by tools/mesen_launch.ps1):
    python tools/ff5/diagnostics/ff5_oracle_onsets.py --seconds 60 --skip 0.5
"""
from __future__ import annotations

import argparse
import json
import math
import socket
import sys
import time
from collections import defaultdict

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

    def frame(self) -> int:
        """The EMULATED frame count, which is the only honest clock here.

        MEASURED: the headless fork runs at ~675 fps -- 11.24x real time -- so a wall-clock timestamp
        compresses every interval by that factor and reported the strings' notes as 0.083 s when they are
        0.93 s of music. Frame counts are the emulator's own progress and need no calibration.
        """
        r = self.call("get_state")
        return int((r.get("result") or {}).get("frame_count") or 0)

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=60.0)
    ap.add_argument("--skip", type=float, default=0.5)
    ap.add_argument("--srcn", type=int, default=-1, help="restrict the report to one SRCN")
    ap.add_argument("--rows", type=int, default=24)
    ap.add_argument("--pitches", action="store_true", help="print the note-centre sequence only")
    a = ap.parse_args()

    mcp = Mcp()
    # Per voice: the pitch the CURRENT NOTE is centred on, and when it started. A read counts as a new note
    # only when it leaves that centre by more than `kNoteSemitones`; anything smaller is the vibrato, which on
    # these instruments steps every ~8 ms and would otherwise be reported as a note (MEASURED: 1263 "onsets"
    # in 40 s on the flute, which is the vibrato, not the music).
    centre: dict[int, float] = {}
    last_srcn: dict[int, int] = {}
    note_started: dict[int, float] = {}
    onsets: dict[int, list[tuple[float, int, int]]] = defaultdict(list)   # srcn -> (t, voice, pitch)
    spans: dict[int, list[float]] = defaultdict(list)                     # srcn -> note lengths
    reads = 0
    kNoteSemitones = 0.6
    kMinNoteSeconds = 0.03
    frames0 = mcp.frame()
    if a.skip > 0:
        # `skip` is in EMULATED seconds, converted from frames, because the fork runs ~11x fast.
        while (mcp.frame() - frames0) / 60.0988 < a.skip:
            time.sleep(0.02)
        frames0 = mcp.frame()
    start_frames = frames0
    try:
        while True:
            frame = mcp.frame()
            now = (frame - start_frames) / 60.0988
            if now >= a.seconds:
                break
            d = mcp.regs()
            if d is None:
                continue
            reads += 1
            for v in range(8):
                base = v << 4
                srcn = d[base | 0x04]
                pitch = d[base | 0x02] | (d[base | 0x03] << 8)
                envx = d[base | 0x08]
                if envx <= 0 or pitch <= 0:
                    if v in centre:
                        spans[last_srcn.get(v, srcn)].append(now - note_started.get(v, now))
                        centre.pop(v, None)
                    continue
                prev = centre.get(v)
                if prev is None:
                    centre[v] = float(pitch)
                    note_started[v] = now
                    last_srcn[v] = srcn
                    onsets[srcn].append((now, v, pitch))
                    continue
                if abs(12.0 * math.log2(pitch / prev)) >= kNoteSemitones and \
                        now - note_started.get(v, 0.0) >= kMinNoteSeconds:
                    spans[last_srcn.get(v, srcn)].append(now - note_started.get(v, now))
                    centre[v] = float(pitch)
                    note_started[v] = now
                    last_srcn[v] = srcn
                    onsets[srcn].append((now, v, pitch))
    except Exception as exc:  # noqa: BLE001
        print(f"  (fork died after {now:.1f} emulated s: {type(exc).__name__}: {exc})")
    finally:
        mcp.close()

    print(f"  {reads} register reads over {now:.1f} EMULATED s (the fork runs ~11x real time)\n")
    wanted = sorted(onsets) if a.srcn < 0 else [a.srcn]
    for srcn in wanted:
        rows = onsets.get(srcn, [])
        if not rows:
            continue
        row0 = rows[:a.rows]
        print(f"SRCN {srcn}: {len(rows)} note(s)")
        if a.pitches:
            # The note-centre sequence alone, as pitch registers: enough to compare a layer's melodic
            # content with another without any timing model in the way.
            print("   " + " ".join(str(p) for _t, _v, p in rows))
            if spans.get(srcn):
                ss = sorted(spans[srcn])
                print(f"   note spans: n={len(ss)} min={ss[0]:.3f}s median={ss[len(ss)//2]:.3f}s "
                      f"max={ss[-1]:.3f}s")
            print()
            continue
        print("   t(s)      voice  pitch   gap-to-previous(s)")
        prev_t = None
        for t, v, pitch in row0:
            gap = "" if prev_t is None else f"{t - prev_t:.4f}"
            print(f"   {t:8.4f}  {v:5d}  {pitch:5d}   {gap}")
            prev_t = t
        if len(rows) > len(row0):
            gaps = [round(rows[i + 1][0] - rows[i][0], 4) for i in range(len(rows) - 1)]
            common = sorted(set(gaps))[:8]
            print(f"   ... {len(rows) - len(row0)} more; distinct gaps seen: {common}")
        if spans.get(srcn):
            ss = sorted(spans[srcn])
            print(f"   sounding spans: n={len(ss)} min={ss[0]:.3f}s median={ss[len(ss)//2]:.3f}s "
                  f"max={ss[-1]:.3f}s")
        print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
