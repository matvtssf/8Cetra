#!/usr/bin/env python3
"""snes_dsp_capture - record what the S-DSP is doing while a Mesen 2 MCP instance plays.

WHY. Two questions could not be answered from our own decode: (a) does an FF4 effect use the S-DSP's
GAIN envelope, and with what rate, and (b) what pan (VOLL/VOLR) does the game set? The S-DSP register file
holds PITCH ($x2/$x3), SRCN ($x4), ADSR1 ($x5, bit 7 = GAIN mode), ADSR2 ($x6), GAIN ($x7), ENVX ($x8) and
the voice volumes ($x0/$x1) per voice, so polling it while the real game (or a .spc) plays gives the
hardware's answer directly.

USAGE
    python tools\\snes_dsp_capture.py --seconds 20 --out scratch\\cap.jsonl [--wav scratch\\cap.wav]
    python tools\\snes_dsp_capture.py --summary scratch\\cap.jsonl

The caller starts Mesen separately (tools\\mesen_launch.ps1 for a .spc/ROM, or a windowed MCP build the user
plays). This script only speaks the fork's newline-delimited JSON MCP on port 12345: one socket, one request
per line, `read_memory` (memory_type 23 = SPC DSP registers, 128 bytes), `get_state`, and optionally
`start_recording`/`stop_recording` for the mixed WAV.

THE OUTPUT is JSONL: a header line, then one object per poll with the emulated frame and all 128 DSP bytes.
It is deliberately raw: the analysis (and the comparison with our converted model) happens in `--summary`,
so a capture does not bake in today's interpretation of the registers.
"""
import argparse
import json
import os
import socket
import time
from collections import deque

PORT = 12345
SPC_DSP = 23
# FF4's music engine loads a song's samples at HIGH SRCN slots (a live capture showed 64..69), while the
# resident boot SFX bank the Effects tab plays from is the low bank (slots 0..6, docs/127 section 4). That
# makes the sample slot the cheapest way to tell a sound effect from music in the same DSP stream - no
# muting, no writes, nothing that can fight the driver.
SFX_SRCN_MAX = 8


class Mcp:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.next_id = 1

    def call(self, method, **params):
        request = {"id": self.next_id, "method": method}
        if params:
            request["params"] = params
        self.sock.sendall((json.dumps(request) + "\n").encode())
        buf = b""
        while b"\n" not in buf:
            chunk = self.sock.recv(1 << 20)
            if not chunk:
                raise RuntimeError("Mesen closed the connection")
            buf += chunk
        self.next_id += 1
        response = json.loads(buf.split(b"\n")[0])
        return response.get("result") or {}

    def dsp(self):
        result = self.call("read_memory", address=0, size=128, memory_type=SPC_DSP)
        data = result.get("data")
        if not data or len(data) != 128:
            raise RuntimeError("short DSP read: %r" % (result,))
        return bytes(data)

    def frame(self):
        return self.call("get_state").get("frame_count")

    def close(self):
        self.sock.close()


def capture(args):
    mcp = Mcp(args.port)
    if args.wav:
        started = mcp.call("start_recording", path=args.wav)
        if not started.get("recording"):
            raise SystemExit("Mesen refused to start the WAV recording: %r" % (started,))
    lines = []
    frames = []
    polls = 0
    deadline = time.time() + args.seconds
    try:
        while time.time() < deadline:
            frame = mcp.frame()
            dsp = mcp.dsp()
            frames.append(frame)
            lines.append({"f": frame, "dsp": list(dsp)})
            polls += 1
    finally:
        if args.wav:
            stopped = mcp.call("stop_recording")
            print("wav:", args.wav, "recording_was_active=", stopped.get("recording"))
        mcp.close()
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(json.dumps({"kind": "snes-dsp-capture", "polls": polls,
                            "first_frame": frames[0] if frames else None,
                            "last_frame": frames[-1] if frames else None,
                            "dsp_register_count": 128}) + "\n")
        for line in lines:
            f.write(json.dumps(line) + "\n")
    if frames:
        seconds = (frames[-1] - frames[0]) / 60.0988 if len(frames) > 1 else 0.0
        print("captured %d poll(s) over %s frame(s) (%.2f s emulated), poll rate %.0f/s -> %s" %
              (polls, frames[-1] - frames[0], seconds, polls / max(args.seconds, 0.001), args.out))
        print("emulated-frame advance per poll: %.2f (a poll below 1.0 is slower than the console)" %
              ((frames[-1] - frames[0]) / max(polls - 1, 1)))


def voice_name(v):
    return "v%d" % v


def is_sfx_voice(dsp, voice):
    """A resident-bank voice that is currently making sound: the low SRCN slots are the SFX bank."""
    srcn = dsp[voice * 0x10 + 4]
    envx = dsp[voice * 0x10 + 8]
    outx = dsp[voice * 0x10 + 9]
    return srcn < SFX_SRCN_MAX and (envx > 0 or outx > 0)


def _write_burst(path, burst):
    with open(path, "w", encoding="utf-8") as f:
        f.write(json.dumps({"kind": "snes-dsp-burst", "start_frame": burst["start_frame"],
                            "end_frame": burst["rows"][-1][0], "polls": len(burst["rows"])}) + "\n")
        for frame, dsp in burst["rows"]:
            f.write(json.dumps({"f": frame, "dsp": list(dsp)}) + "\n")


def watch(args):
    """Record only the windows where a resident-bank (SFX) voice sounds.

    The music keeps running; this does not write anything to the emulator, so it cannot freeze it. Effects
    are found by SRCN (the SFX bank is the low slots), so a 5-minute session costs a few small burst files
    instead of a 500 MB DSP dump. Start it, trigger effects, stop it, and read the bursts with
    --summary-bursts.
    """
    mcp = Mcp(args.port)
    if args.wav:
        started = mcp.call("start_recording", path=args.wav)
        if not started.get("recording"):
            raise SystemExit("Mesen refused to start the WAV recording: %r" % (started,))
    os.makedirs(args.out_dir, exist_ok=True)
    buffer = deque(maxlen=args.preroll)
    burst = None
    quiet = 0
    bursts = 0
    polls = 0
    previous_kon = 0
    deadline = time.time() + args.seconds
    poll_interval = (1.0 / args.poll_hz) if args.poll_hz > 0 else 0.0
    # THE DRIVER'S OWN WAY OF SAYING "THIS IS A SOUND EFFECT": the eight track pointers at dp $02..$11.
    # Music tracks point into the song region; the FF4 SFX start routine ($15AD) points a track into the
    # effect bank at ARAM $B300-$C9FF (docs/127 section 4). That is a far better discriminator than the
    # sample slot: music percussion also uses resident slots, so slot 0/2 bursts can be drums. A pointer in
    # the SFX bank can only be an effect. Read 16 bytes of ARAM per poll; no writes.
    sfx_bank_lo, sfx_bank_hi = 0xB300, 0xB300 + 0x1700
    previous_tracks = []

    def sfx_tracks_now():
        aram = mcp.call("read_memory", address=0x00, size=0x40, memory_type=21).get("data")
        if not aram or len(aram) < 0x40:
            return []
        tracks = []
        # The music song loader writes the eight song pointers to dp $02..$11. The FF4 effect start
        # routine ($15AD) writes its one or two SFX stream pointers through the same per-voice slot
        # pattern starting at X=$1C, i.e. dp $1E..$21, so both shapes are checked. Either way, a pointer
        # into the effect bank ($B300-$C9FF) cannot be music.
        offsets = [0x02 + index * 2 for index in range(8)] + [0x1E, 0x20]
        for offset in offsets:
            pointer = aram[offset] | (aram[offset + 1] << 8)
            if sfx_bank_lo <= pointer < sfx_bank_hi:
                tracks.append(("$%02X" % offset, pointer))
        return tracks

    try:
        while time.time() < deadline:
            frame = mcp.frame()
            dsp = mcp.dsp()
            buffer.append((frame, dsp))
            polls += 1
            if args.print_keyons:
                kon = dsp[0x4C]
                edge = kon & ~previous_kon & 0xFF
                previous_kon = kon
                for voice in range(8):
                    if edge & (1 << voice):
                        print("keyon frame=%s v%d srcn=%d pitch=%d envx=%d" %
                              (frame, voice, dsp[voice * 0x10 + 4],
                               dsp[voice * 0x10 + 2] | (dsp[voice * 0x10 + 3] << 8),
                               dsp[voice * 0x10 + 8]))
            else:
                kon = dsp[0x4C]
                edge = kon & ~previous_kon & 0xFF
                previous_kon = kon
            # A SOUND EFFECT IS THE DRIVER POINTING A TRACK INTO THE EFFECT BANK ($B300+). Music tracks
            # never do that, so this triggers on the game's own SFX start and not on music percussion (which
            # also uses resident sample slots and is why a slot-based trigger produced drum bursts).
            tracks = sfx_tracks_now()
            if burst is None:
                if tracks:
                    burst = {"start_frame": buffer[0][0], "rows": list(buffer), "last_active": frame,
                             "tracks": ["%s=$%04X" % (label, pointer) for label, pointer in tracks]}
                    print("sfx start at frame %s: %s" %
                          (frame, ", ".join("%s=$%04X" % (t[0], t[1]) for t in tracks)))
            else:
                burst["rows"].append((frame, dsp))
                if tracks:
                    burst["last_active"] = frame
                    burst["tracks"] = sorted(set(burst.get("tracks", []) +
                                                 ["%s=$%04X" % (label, pointer)
                                                  for label, pointer in tracks]))
                    quiet = 0
                else:
                    quiet += 1
                ended = quiet >= args.quiet_polls or (frame - burst["start_frame"]) >= args.max_frames
                if ended:
                    bursts += 1
                    path = os.path.join(args.out_dir, "burst_%03d_f%s.jsonl" %
                                        (bursts, burst["start_frame"]))
                    _write_burst(path, burst)
                    print("burst %d: frames %s..%s, %d polls, tracks %s -> %s" %
                          (bursts, burst["rows"][0][0], burst["rows"][-1][0], len(burst["rows"]),
                           burst.get("tracks", []), path))
                    burst = None
                    quiet = 0
                    buffer.clear()
            previous_tracks = [label for label, _ in tracks]
            if poll_interval:
                time.sleep(poll_interval)
    finally:
        if args.wav:
            stopped = mcp.call("stop_recording")
            print("wav:", args.wav, "recording_was_active=", stopped.get("recording"))
        mcp.close()
    if burst is not None:
        bursts += 1
        path = os.path.join(args.out_dir, "burst_%03d_f%s.jsonl" % (bursts, burst["start_frame"]))
        _write_burst(path, burst)
        print("burst %d (open at the end): %d polls -> %s" % (bursts, len(burst["rows"]), path))
    print("watched %d poll(s), %d burst(s), %d s emulated-free python time" %
          (polls, bursts, int(time.time() - (deadline - args.seconds))))


def summarize_bursts(directory):
    paths = sorted(os.path.join(directory, name) for name in os.listdir(directory)
                   if name.startswith("burst_") and name.endswith(".jsonl"))
    if not paths:
        print("no burst files in %s" % directory)
        return
    for path in paths:
        with open(path, encoding="utf-8") as f:
            header = json.loads(f.readline())
            rows = [json.loads(line) for line in f]
        print("\n%s: frames %s..%s, %d poll(s), tracks %s" %
              (os.path.basename(path), header.get("start_frame"), header.get("end_frame"),
               len(rows), header.get("tracks")))
        for voice in range(8):
            srcns = sorted({r["dsp"][voice * 0x10 + 4] for r in rows})
            if not srcns or min(srcns) >= SFX_SRCN_MAX:
                continue
            envx = [r["dsp"][voice * 0x10 + 8] for r in rows]
            if max(envx) == 0:
                continue
            voll = [r["dsp"][voice * 0x10 + 0] for r in rows]
            volr = [r["dsp"][voice * 0x10 + 1] for r in rows]
            pitch = [r["dsp"][voice * 0x10 + 2] | (r["dsp"][voice * 0x10 + 3] << 8) for r in rows]
            adsr1 = sorted({r["dsp"][voice * 0x10 + 5] for r in rows})
            adsr2 = sorted({r["dsp"][voice * 0x10 + 6] for r in rows})
            gain = sorted({r["dsp"][voice * 0x10 + 7] for r in rows})
            pairs = sorted({(r["dsp"][voice * 0x10], r["dsp"][voice * 0x10 + 1]) for r in rows})
            print("  %s srcn=%s pitch=%d..%d adsr1=%s GAIN_MODE=%s adsr2=%s gain=%s "
                  "pan_pairs=%s envx=%d..%d" %
                  (voice_name(voice), srcns, min(pitch), max(pitch),
                   ["0x%02X" % x for x in adsr1], any(x & 0x80 for x in adsr1),
                   ["0x%02X" % x for x in adsr2], ["0x%02X" % x for x in gain],
                   pairs, min(envx), max(envx)))



def summarize(path, only_voices=None):
    with open(path, encoding="utf-8") as f:
        header = json.loads(f.readline())
        rows = [json.loads(line) for line in f]
    print("%s: %d poll(s), frames %s..%s" %
          (path, len(rows), header.get("first_frame"), header.get("last_frame")))
    # S-DSP register map: voice v occupies $10v..$10v+9; globals at the $x0C..$x7F ladder.
    def regs(voice, base):
        return [r["dsp"][voice * 0x10 + base] for r in rows]
    kon = [r["dsp"][0x4C] for r in rows]
    keyon_edges = []
    previous = 0
    for row, value in zip(rows, kon):
        edge = value & ~previous & 0xFF
        if edge:
            keyon_edges.append((row["f"], edge))
        previous = value
    print("key-on frames: %d edge(s)" % len(keyon_edges))
    for voice in range(8):
        if only_voices and voice not in only_voices:
            continue
        envx = regs(voice, 8)
        outx = regs(voice, 9)
        if max(envx or [0]) == 0 and max(outx or [0]) == 0:
            continue
        srcn = sorted(set(regs(voice, 4)))
        voll = regs(voice, 0)
        volr = regs(voice, 1)
        pitch = [r["dsp"][voice * 0x10 + 2] | (r["dsp"][voice * 0x10 + 3] << 8) for r in rows]
        adsr1 = sorted(set(regs(voice, 5)))
        adsr2 = sorted(set(regs(voice, 6)))
        gain = sorted(set(regs(voice, 7)))
        # PITCH is $x2/$x3; a voice at 0x1000 plays its sample at 32000 Hz-equivalent.
        nonzero = [p for p in pitch if p > 0]
        print("%s srcn=%s pitch=%d..%d (range %d) adsr1=%s (GAIN mode: %s) adsr2=%s gain=%s "
              "voll=%s volr=%s envx=%d..%d" %
              (voice_name(voice), srcn, min(nonzero) if nonzero else 0, max(nonzero) if nonzero else 0,
               (max(nonzero) - min(nonzero)) if nonzero else 0,
               ["0x%02X" % x for x in adsr1], any(x & 0x80 for x in adsr1),
               ["0x%02X" % x for x in adsr2], ["0x%02X" % x for x in gain],
               (min(voll), max(voll)), (min(volr), max(volr)), min(envx), max(envx)))
    # voice volume history per voice: a voice's pan is VOLL vs VOLR, so print the distinct pairs.
    for voice in range(8):
        pairs = sorted({(r["dsp"][voice * 0x10], r["dsp"][voice * 0x10 + 1]) for r in rows})
        if len(pairs) > 1 or (pairs and pairs != [(0, 0)]):
            print("%s pan pairs (VOLL,VOLR): %s" % (voice_name(voice), pairs))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--seconds", type=float, default=20.0)
    parser.add_argument("--out", default="scratch/snes-dsp-capture.jsonl")
    parser.add_argument("--wav", default=None)
    parser.add_argument("--port", type=int, default=PORT)
    parser.add_argument("--summary", default=None, help="summarize an existing capture instead")
    parser.add_argument("--voices", default=None, help="comma-separated voice indices for --summary")
    # WATCH MODE: no writes to the emulator; records only the bursts in which a resident-bank (SFX) voice
    # sounds, so a whole play session costs a few small files instead of a giant DSP dump.
    parser.add_argument("--watch", action="store_true", help="record SFX-voice bursts instead of everything")
    parser.add_argument("--out-dir", default="scratch/snes-dsp-bursts")
    parser.add_argument("--preroll", type=int, default=150, help="polls of pre-roll kept per burst")
    parser.add_argument("--quiet-polls", type=int, default=1200, help="polls of silence that close a burst")
    parser.add_argument("--max-frames", type=int, default=300, help="burst cap in emulated frames")
    parser.add_argument("--summary-bursts", default=None, help="summarize burst files in a folder")
    # A WATCH THAT DOES NOT OUTRUN THE GAME: MCP is request/response on one socket; polling flat out makes
    # the emulator's own frame pacing stutter. 0 = as fast as possible (the old capture mode), >0 = a cap.
    parser.add_argument("--poll-hz", type=float, default=0.0)
    parser.add_argument("--print-keyons", action="store_true",
                        help="print every S-DSP key-on with voice/SRCN/pitch (watch mode; diagnostic)")
    args = parser.parse_args()
    if args.summary_bursts:
        summarize_bursts(args.summary_bursts)
        return 0
    if args.summary:
        only = [int(v) for v in args.voices.split(",")] if args.voices else None
        summarize(args.summary, only)
        return 0
    if args.watch:
        watch(args)
        return 0
    capture(args)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
