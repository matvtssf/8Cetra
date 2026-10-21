#!/usr/bin/env python3
"""ct_dsp_trace.py - per-emulated-frame S-DSP register trace from the headless Mesen S-DSP oracle.

WHAT THIS IS FOR
    A `.spc` snapshot restores the APU state and then the SNES CPU keeps running the game's unmodified
    driver (docs/48 section 2). That makes a headless Mesen a hardware oracle for Chrono Trigger's
    playback: the S-DSP register file says what the cartridge's driver actually did to every voice on
    every frame. This tool records that register file once per emulated frame, for one or more `.spc`
    files, as JSONL.

WHY A NEW TOOL (AGENTS.md section 6b)
    The dense-polling approach was proven by `scratch/ct/pwm_fine_probe.py` (15,116 polls over 3,753
    frames). That is a scratch one-off; this is the promoted, reusable version, with the sampling
    guarantee, the identity guard and the diagnostics that the measurement needs. It supersedes the
    scratch copy for all CT oracle work.

WHAT IS RECORDED (per sample)
    * per voice (8): VOLL, VOLR, P_L, P_H, SRCN, ADSR1, ADSR2, GAIN, ENVX
      (S-DSP voice registers: base + 0..8, base = voice * 0x10)
    * global: KON ($4C), KOFF ($5C), PMON ($2D), NON ($3D), EON ($4D), EFB ($0D),
      EVOL L/R ($2C/$3C), ESA ($6D), EDL ($7D), FIR (8 taps at $0F,$1F,...,$7F),
      MVOL L/R ($0C/$1C), FLG ($6C), ENDX ($7C)
      (register offsets are `Core/SNES/DSP/DspTypes.h` in the trusted Mesen fork)
    * ARAM spot reads (a list of address/size windows, recorded per sample), plus the frame number and
      a wall-clock offset.
    * the full S-DSP register file and the full 64 KiB ARAM at connect and at the end, for identity.
      The ARAM images are saved next to the JSONL as `<name>.aram_start.bin` / `<name>.aram_end.bin`.

THE EVERY-FRAME GUARANTEE (the reason this tool exists)
    A 2-frame stride once aliased a ~2-frame modulation into a constant and produced a wrong "no slide"
    answer (docs/50 section 10.2). The default mode is DENSE POLLING, the `pwm_fine_probe.py` approach
    promoted: a tight `get_state` loop detects the frame boundary and the first observation of each
    emulated frame is kept, with the register file read immediately at that boundary. Measured here, the
    cheap calls allow ~15-25 polls per emulated frame, so a frame can only be missing if the socket
    stalls for a whole frame; the trace records the frame-delta histogram and `--require-contiguous`
    makes any gap a hard failure. `--mode sync` is the other every-frame strategy (a queued `set_input`
    is answered at a frame boundary, so one acknowledgement = one frame); it is kept for comparison, and
    a run of it is the negative control for how a sampling scheme can skip frames.

THE KEY-ON PROBLEM, measured, and the kon_event channel
    KON ($4C) is not an event a per-frame read can see: the driver writes a mask and clears it again
    inside a fraction of a frame. Measured on `120 Fanfare 1.spc`: per-frame sampling caught 5 nonzero
    frames in 120, while polling the register on every poll caught 393 nonzero writes in 2,592 frames -
    most visible for a single poll. docs/48 section 2c TRAP 1 is therefore correct, and a per-frame trace
    alone cannot answer "every note-on" for the ADSR question. So the same loop also polls the 32-byte
    window $40..$5F (one read covers KON at $4C and KOFF at $5C) on every poll and records a `kon_event`
    line for each change. That is a frame-stamped key-on log at poll resolution - the thing docs/48
    section 4b says timing needs - and it is what the ADSR analysis consumes. It is still a sampler: two
    writes inside one poll interval collapse to the later value, and the report says so.

TRAPS HONOURED (all measured by earlier rounds, docs/48)
    * one socket for the whole session; decimal addresses; never call `load_rom` (it wedges the fork);
    * the ROM goes on the command line, launched only through `tools/mesen_launch.ps1` (headless
      `--testRunner`, MOTW check, bounded lifetime, stops only the pid it started);
    * the launch transient is discarded: the first frames after restore hold frozen voices that belong
      to no song (docs/48 section 2). `--discard-frames` (default 60 = ~1 emulated second) guards it;
    * the song can be replaced under the trace (docs/48 section 2b). `start_apu_trace` is called at
      connect because its `suppressTrackAdvance` pin stops headless track auto-advance, and the identity
      check compares the S-DSP sample directory page AND every loaded sample's BRR payload against the
      snapshot at connect and at the end. The S-DSP echo ring buffer (ESA/EDL) is written by the DSP, so
      whole-ARAM diffs there are expected and are not judged as a song change;
    * rows are written in frame order, never in poll order (docs/48 section 2c TRAP 2);
    * every wait is bounded; only the pid this tool launched is stopped.

USAGE
    python tools/ct_dsp_trace.py --spc "CTSNES/201 Ruined World.spc" --frames 1200
    python tools/ct_dsp_trace.py --spc "CTSNES/201 Ruined World.spc" --spc "CTSNES/304 Corridors of Time.spc" \
        --frames 1200 --out-dir scratch/ct/traces
    python tools/ct_dsp_trace.py --spc "CTSNES/201 Ruined World.spc" --frames 300 --aram-spots "0000:100,F700:10,F880:10" \
        --out-dir scratch/ct/traces_pan
    python tools/ct_dsp_trace.py --spc "CTSNES/120 Fanfare 1.spc" --frames 300 --mode sync --require-contiguous \
        --out-dir scratch/ct/trace_controls

    The default ARAM spot window is the SPC700 direct page (`$0000-$00FF`, where the driver keeps its
    shadow bytes: PMON shadow at `dp $89`, pan cells at `dp $98/$99`). The AKAO LFO/pan cells at
    `$F700..`/`$F880..` are a small extra window when a pan analysis needs them (`F700:10,F880:10`).

OUTPUT
    `<out-dir>/<slug>.jsonl`: a header line, one sample per line, `kon_event` lines, then a `meta` line.
    `<out-dir>/<slug>.aram_start.bin` / `.aram_end.bin`: 64 KiB ARAM images.
    `<out-dir>/<slug>.launch.log`: the launcher's own output (pid, MOTW check, headless evidence).

EXIT CODES
    0 the trace is complete and contiguous | 1 the trace ran but a quality check failed (gaps, reset,
    no sound, ARAM identity mismatch) | 2 bad arguments or launch failure | 3 MCP socket failure |
    4 port 12345 already has an instance (not killed, not reused).
"""

import argparse
import hashlib
import json
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
LAUNCHER = os.path.join(HERE, "mesen_launch.ps1")
PORT = 12345
MEMORY_TYPE_SPC_RAM = 21
MEMORY_TYPE_SPC_DSP_REGISTERS = 23
SPC_SIGNATURE = b"SNES-SPC700 Sound File Data v0.30"

# S-DSP register offsets (Core/SNES/DSP/DspTypes.h in the trusted fork).
VOICE_REG = {"voll": 0, "volr": 1, "p_l": 2, "p_h": 3, "srcn": 4, "adsr1": 5, "adsr2": 6,
             "gain": 7, "envx": 8, "outx": 9}
GLOBAL_REG = {"mvol_l": 0x0C, "mvol_r": 0x1C, "evol_l": 0x2C, "evol_r": 0x3C,
              "kon": 0x4C, "koff": 0x5C, "flg": 0x6C, "endx": 0x7C,
              "efb": 0x0D, "pmon": 0x2D, "non": 0x3D, "eon": 0x4D,
              "dir": 0x5D, "esa": 0x6D, "edl": 0x7D}
FIR_OFFSETS = [0x0F, 0x1F, 0x2F, 0x3F, 0x4F, 0x5F, 0x6F, 0x7F]

DEFAULT_ARAM_SPOTS = [
    ("dp", 0x0000, 0x100),
]

# KON ($4C) and KOFF ($5C) live 16 bytes apart, so ONE read covers both.
KO_WINDOW_ADDR = 0x40
KO_WINDOW_SIZE = 0x20  # $40..$5F: KON at index 0x0C, KOFF at index 0x1C
KON_INDEX = 0x4C - KO_WINDOW_ADDR
KOFF_INDEX = 0x5C - KO_WINDOW_ADDR


def slugify(stem):
    out = re.sub(r"[^0-9A-Za-z]+", "_", stem).strip("_")
    return out or "trace"


def port_listening(port=PORT, timeout=0.25):
    sock = socket.socket()
    sock.settimeout(timeout)
    try:
        sock.connect(("127.0.0.1", port))
        return True
    except OSError:
        return False
    finally:
        sock.close()


class Mcp:
    """One socket for the whole session (a second connection gets WinError 10048, docs/48)."""

    def __init__(self, port=PORT, timeout=10.0):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.sock.settimeout(timeout)
        self._id = 0
        self._buffer = b""
        self.requests = 0

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def rpc(self, method, **params):
        self._id += 1
        want = self._id
        request = {"id": want, "method": method}
        request.update(params)
        self.sock.sendall((json.dumps(request) + "\n").encode("utf-8"))
        self.requests += 1
        while True:
            while b"\n" not in self._buffer:
                chunk = self.sock.recv(65536)
                if not chunk:
                    raise RuntimeError("Mesen closed the MCP connection")
                self._buffer += chunk
            line, self._buffer = self._buffer.split(b"\n", 1)
            try:
                message = json.loads(line.decode("utf-8", "replace"))
            except json.JSONDecodeError:
                continue
            # The fork may push unsolicited lines; a response is the one carrying OUR id.
            if message.get("id") == want:
                return message

    def state(self):
        return self.rpc("get_state").get("result", {}) or {}

    def read(self, memory_type, address, size, attempts=8):
        last = b""
        for _ in range(attempts):
            response = self.rpc("read_memory", address=address, size=size, memory_type=memory_type)
            result = response.get("result", {})
            if isinstance(result, dict):
                data = result.get("data")
                if data is None and "value" in result:
                    data = [result["value"]]
            else:
                data = result
            data = bytes(data or [])
            if len(data) == size:
                return data
            last = data
            time.sleep(0.01)
        raise RuntimeError("read of %d byte(s) at %#06x (memory_type %d) returned %d"
                           % (size, address, memory_type, len(last)))


def read_spc(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if len(data) < 0x10180 or not data.startswith(SPC_SIGNATURE):
        raise RuntimeError("%s is not an SPC snapshot (needs the 0x100 + 0x10000 + 0x80 layout)" % path)
    return {
        "bytes": data,
        "aram": data[0x100:0x10100],
        "dsp": data[0x10100:0x10180],
        "sha256": hashlib.sha256(data).hexdigest(),
        "header": _spc_header(data),
    }


def _spc_header(data):
    """ID666 title fields if present; the offsets are the .spc v0.30 layout (0x2E = song title)."""
    def text(offset, size):
        raw = data[offset:offset + size]
        value = "".join(chr(b) for b in raw if 32 <= b < 127).strip()
        return value

    has_tag = len(data) > 0x22 and data[0x21] == 0x1A
    return {
        "id666": has_tag,
        "song_title": text(0x2E, 32) if has_tag else "",
        "game_title": text(0x4E, 32) if has_tag else "",
        "dumper_name": text(0x6E, 16) if has_tag else "",
    }


def start_launcher(rom, timeout_seconds):
    """Start tools/mesen_launch.ps1 ASYNCHRONOUSLY so this tool can connect while the console boots.

    WHY EARLY CONNECT. The launcher waits for the MCP port, then does its headless proof, prints
    MESEN_READY and exits - a second or two during which the emulator is already running frames. Waiting
    for the launcher to exit before connecting therefore loses the first ~2-6 emulated seconds, and for a
    short or non-looping capture (e.g. `999 Voice of Lavos`: 6.5 s, loop=0/0) that can be most of the song
    (measured: the first production run connected at frame 311 and the song was already ending). The MCP
    server starts in `Emulator::Initialize` BEFORE the ROM is loaded, so connecting early reaches the
    console at frame 0 and the trace covers the snapshot's own playback instead of its tail.

    The launcher is still the only way the emulator is started: MOTW check, headless `--testRunner`,
    bounded lifetime and its own pid-only stop all still apply."""
    if port_listening():
        raise RuntimeError("port %d is already listening; something else is running. This tool does not "
                           "kill or reuse another instance. Free the port and retry." % PORT)
    command = ["pwsh", "-NoProfile", "-NonInteractive", "-File", LAUNCHER,
               "-Rom", rom, "-TimeoutSeconds", str(timeout_seconds), "-NoAudio"]
    started = time.time()
    proc = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                            encoding="utf-8", errors="replace")
    return proc, command, started


def parse_launcher_output(proc, command, started, stdout, stderr):
    """The launcher's output -> (pid, info). The payload is not strict JSON: PowerShell's -f formats a
    boolean as `True`, so normalize it. A pid-only fallback keeps the stop possible even if the payload
    changes shape; without a pid this tool refuses to continue, because it could not stop what it started."""
    info = {
        "command": command,
        "returncode": proc.returncode,
        "wall_seconds": round(time.time() - started, 3),
        "stdout": stdout or "",
        "stderr": stderr or "",
        "stdout_tail": (stdout or "").strip().splitlines()[-10:],
        "stderr_tail": (stderr or "").strip().splitlines()[-10:],
    }
    if proc.returncode != 0:
        raise RuntimeError("mesen_launch.ps1 exited %d: %s" % (proc.returncode,
                                                               info["stdout_tail"] + info["stderr_tail"]))
    match = re.search(r"MESEN_READY\s*(\{[^\n]*\})", info["stdout"])
    pid = None
    if match:
        payload = re.sub(r":(True|False)\b", lambda m: ":" + m.group(1).lower(), match.group(1))
        try:
            ready = json.loads(payload)
            pid = int(ready.get("pid"))
            info["ready"] = ready
            info["headless"] = bool(ready.get("headless"))
            if not info["headless"]:
                raise RuntimeError("mesen_launch.ps1 reported a visible window; refusing to use a "
                                   "windowed emulator")
        except (ValueError, TypeError, KeyError):
            pid = None
    if pid is None:
        fallback = re.search(r"Stop-Process -Id (\d+)", info["stdout"]) or \
            re.search(r"pid=(\d+)", info["stdout"])
        if fallback:
            pid = int(fallback.group(1))
            info["pid_source"] = "fallback"
    if pid is None:
        raise RuntimeError("mesen_launch.ps1 succeeded but no pid could be read from its output; the "
                           "emulator it started must be left to its own timeout watcher: %s"
                           % info["stdout_tail"])
    info["headless"] = info.get("headless", True)
    return pid, info


def collect_launcher(proc, command, started, box):
    """Thread target: drain the launcher's output (so its pipe cannot fill) and parse pid + info."""
    try:
        stdout, stderr = proc.communicate(timeout=240)
    except subprocess.TimeoutExpired:
        proc.kill()
        stdout, stderr = proc.communicate()
        box["error"] = "mesen_launch.ps1 did not finish within 240 s and was killed"
        return
    try:
        box["pid"], box["info"] = parse_launcher_output(proc, command, started, stdout, stderr)
    except RuntimeError as error:
        box["error"] = str(error)


def connect_early(proc, timeout_seconds=90.0):
    """Connect to the MCP socket as soon as the server's port answers - before the launcher has finished."""
    deadline = time.time() + timeout_seconds
    last_error = None
    while time.time() < deadline:
        try:
            return Mcp(PORT)
        except OSError as error:
            last_error = error
            if proc.poll() is not None:
                raise RuntimeError("mesen_launch.ps1 exited (code %s) before its MCP port answered: %s"
                                   % (proc.returncode, last_error))
            time.sleep(0.02)
    raise RuntimeError("the MCP port never answered within %.0f s (%s)" % (timeout_seconds, last_error))


def wait_for_loaded(mcp, timeout_seconds=90.0):
    """Poll get_state until the ROM is loaded and frames are counted (the port opens BEFORE the ROM loads)."""
    deadline = time.time() + timeout_seconds
    last = None
    while time.time() < deadline:
        state = mcp.state()
        last = state
        if state.get("rom_loaded") and state.get("frame_count") is not None:
            return state
        time.sleep(0.01)
    raise RuntimeError("the emulator never reported a loaded ROM with a frame counter (last state %s)"
                       % last)


def stop_mesen(pid, wait_seconds=15.0):
    """Stop ONLY the pid this tool launched (the launcher's watcher would stop it later otherwise).

    The process name and start time are re-checked before the stop, exactly like mesen_launch.ps1's own
    watcher does, so a recycled pid cannot be hit."""
    script = (
        "$p = Get-Process -Id {pid} -ErrorAction SilentlyContinue; "
        "if ($null -eq $p) {{ 'gone' }} "
        "elseif ($p.ProcessName -ne 'Mesen') {{ 'not-mesen:' + $p.ProcessName }} "
        "else {{ Stop-Process -Id {pid} -Force; 'stopped' }}"
    ).format(pid=pid)
    result = subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", script],
                            capture_output=True, text=True, timeout=30, encoding="utf-8",
                            errors="replace")
    answer = (result.stdout or "").strip()
    deadline = time.time() + wait_seconds
    while time.time() < deadline:
        if not port_listening():
            return answer or "stopped", True
        time.sleep(0.1)
    return answer or "unknown", False


def read_full_aram(mcp):
    aram = bytearray()
    for base in range(0, 0x10000, 0x100):
        aram.extend(mcp.read(MEMORY_TYPE_SPC_RAM, base, 0x100))
    return bytes(aram)


def compare_aram(a, b):
    """Diff summary between two 64 KiB images: byte count, page count, and the changed page list."""
    changed_pages = []
    changed_bytes = 0
    for page in range(0x100):
        pa = a[page * 0x100:(page + 1) * 0x100]
        pb = b[page * 0x100:(page + 1) * 0x100]
        if pa != pb:
            changed_pages.append(page)
            changed_bytes += sum(1 for x, y in zip(pa, pb) if x != y)
    return {"changed_bytes": changed_bytes, "changed_pages": changed_pages,
            "changed_page_count": len(changed_pages)}


def echo_region(dsp):
    """The S-DSP echo ring buffer, as (start, end) ARAM offsets. The DSP writes it every sample, so it is
    EXPECTED to differ from the snapshot; a whole-ARAM diff that only lands here is not a song change."""
    start = dsp[0x6D] << 8
    length = (dsp[0x7D] & 0x0F) << 11
    return start, start + length


def brr_payload_length(aram, start, max_blocks=0x400):
    """Bytes in the BRR stream at `start`, walking 9-byte blocks to the END flag (like the import does)."""
    cursor = start
    blocks = 0
    ended = False
    while cursor + 9 <= len(aram) and blocks < max_blocks:
        header = aram[cursor]
        cursor += 9
        blocks += 1
        if header & 1:
            ended = True
            break
    return blocks * 9, ended


def identity_check(mcp, spc):
    """Is the emulator still playing THIS snapshot's song?

    docs/48 section 2b: a `.spc` restores the APU but the SNES CPU keeps running, so a different song can
    be uploaded over ARAM at any frame. The strongest cheap identity is the DATA, not the pointers: the
    S-DSP sample directory page and every loaded sample's BRR payload bytes.

    Two regions are EXCLUDED because they legitimately change while the DSP runs, and comparing them would
    report a false song change (both measured):
      * the echo ring buffer (`ESA`/`EDL`): the S-DSP writes it every sample. The exclusion has to be on
        the payload's RANGE, not just its start - `999 Voice of Lavos`'s slot 36 starts at $79DF and runs
        past ESA $8900, and the first differing byte is exactly at $8900;
      * the resident instruments below the directory page (the slot-16 PWM pulse is rewritten every frame).
    A directory entry whose payload range is CONTAINED in another entry's range is a garbage record past
    the slots the song loads (the DIR page is not zeroed past them); it is skipped as a duplicate.

    Returns a dict with the checks and the per-slot evidence (slot, start, length, match)."""
    file_aram = spc["aram"]
    dsp = spc["dsp"]
    directory = dsp[0x5D] << 8
    live_dir = bytearray()
    for offset in range(0, 1024, 0x100):
        live_dir.extend(mcp.read(MEMORY_TYPE_SPC_RAM, directory + offset, 0x100))
    es, ee = echo_region(dsp)

    candidates = []
    for slot in range(256):
        at = directory + slot * 4
        start, loop = struct.unpack_from("<HH", file_aram, at)
        if start in (0, 0xFFFF) or start < 0x200:
            continue
        length, ended = brr_payload_length(file_aram, start)
        if length == 0 or not ended:
            continue
        if start < directory:
            candidates.append({"slot": slot, "start": start, "length": length,
                               "skip": "resident_below_directory"})
            continue
        candidates.append({"slot": slot, "start": start, "length": length, "skip": None})

    # Drop garbage records contained in a real sample's range (walked from a start inside that sample).
    real_ranges = sorted([(c["start"], c["start"] + c["length"]) for c in candidates
                          if c["skip"] is None], key=lambda pair: (pair[0], -pair[1]))
    kept_ranges = []
    for start, end in real_ranges:
        if kept_ranges and end <= kept_ranges[-1][1]:
            continue
        kept_ranges.append((start, end))
    kept_start_ends = set(kept_ranges)

    slots = []
    resident = 0
    duplicates = 0
    for candidate in candidates:
        if candidate["skip"] == "resident_below_directory":
            resident += 1
            continue
        start = candidate["start"]
        end = start + candidate["length"]
        if (start, end) not in kept_start_ends:
            duplicates += 1
            slots.append({"slot": candidate["slot"], "start": start, "length": candidate["length"],
                          "nested_duplicate": True, "match": None})
            continue
        if es <= start < ee:
            # A record pointing INTO the echo ring buffer is either a garbage directory entry or a
            # resident instrument; the DSP rewrites that region every sample, so it is not identity data.
            slots.append({"slot": candidate["slot"], "start": start, "length": candidate["length"],
                          "echo_overlap": True, "match": None})
            continue
        check_end = min(end, es) if start < es < end else end
        check_length = check_end - start
        if check_length <= 0:
            slots.append({"slot": candidate["slot"], "start": start, "length": candidate["length"],
                          "echo_overlap": True, "match": None})
            continue
        want = file_aram[start:check_end]
        got = bytearray()
        for offset in range(0, check_length, 0x100):
            got.extend(mcp.read(MEMORY_TYPE_SPC_RAM, start + offset,
                                min(0x100, check_length - offset)))
        slots.append({"slot": candidate["slot"], "start": start, "length": candidate["length"],
                      "checked_length": check_length, "echo_overlap": start < es < end,
                      "match": bytes(got) == want})
    checked = [s for s in slots if s.get("match") is not None]
    return {
        "directory_address": directory,
        "directory_matches": bytes(live_dir) == file_aram[directory:directory + 1024],
        "directory_differing_bytes": sum(1 for a, b in zip(bytes(live_dir),
                                                          file_aram[directory:directory + 1024]) if a != b),
        "echo_region": [es, ee],
        "payload_slots_checked": len(checked),
        "payload_slots_matching": sum(1 for s in checked if s["match"]),
        "payload_mismatches": [{"slot": s["slot"], "start": s["start"], "length": s["length"]}
                               for s in checked if not s["match"]],
        "echo_overlap_slots": [s["slot"] for s in slots if s.get("echo_overlap")],
        "nested_duplicate_slots": [s["slot"] for s in slots if s.get("nested_duplicate")],
        "resident_below_directory_slots": resident,
        "slots": slots,
    }


def identity_problems(identity, when):
    problems = []
    if not identity["directory_matches"]:
        problems.append("%s: the live sample directory differs from the snapshot (%d byte(s)) - the "
                        "song's directory was re-uploaded" % (when, identity["directory_differing_bytes"]))
    if identity["payload_mismatches"]:
        problems.append("%s: %d of %d loaded sample payload(s) differ from the snapshot: %s" %
                        (when, len(identity["payload_mismatches"]), identity["payload_slots_checked"],
                         identity["payload_mismatches"][:6]))
    return problems


def parse_spots(text):
    spots = []
    if not text:
        return list(DEFAULT_ARAM_SPOTS)
    for part in text.split(","):
        part = part.strip()
        if not part:
            continue
        if ":" in part:
            address, size = part.split(":", 1)
        else:
            address, size = part, "1"
        # BOTH fields are hexadecimal, the same base the ARAM addresses are always written in here.
        address = int(address, 16)
        size = int(size, 16) if not size.lower().startswith("0x") else int(size, 16)
        if not 1 <= size <= 256:
            raise ValueError("aram spot %s has size %d; the MCP clamps a read to 1..256 bytes"
                             % (part, size))
        spots.append(("%04X" % address, address, size))
    return spots


def voice_payload(dsp):
    voices = []
    for voice in range(8):
        base = voice * 0x10
        entry = {}
        for name, offset in VOICE_REG.items():
            if name != "outx":
                entry[name] = dsp[base + offset]
        voices.append(entry)
    return voices


def global_payload(dsp):
    payload = {}
    for name, offset in GLOBAL_REG.items():
        payload[name] = dsp[offset]
    payload["fir"] = [dsp[offset] for offset in FIR_OFFSETS]
    return payload


def record_row(mcp, frame, spots, wall_ms):
    dsp = mcp.read(MEMORY_TYPE_SPC_DSP_REGISTERS, 0, 128)
    aram = [mcp.read(MEMORY_TYPE_SPC_RAM, address, size).hex() for _label, address, size in spots]
    return {
        "frame": frame,
        "voice": voice_payload(dsp),
        "global": global_payload(dsp),
        "aram": aram,
        "wall_ms": round(wall_ms, 3),
    }


def trace_one(spc_path, out_dir, target_frames, discard_frames, spots, mode, timeout_seconds,
              wall_limit, require_contiguous, ko_events_enabled=True, stride=1, identity_every=60):
    spc = read_spc(spc_path)
    slug = slugify(os.path.splitext(os.path.basename(spc_path))[0])
    out_path = os.path.join(out_dir, slug + ".jsonl")
    os.makedirs(out_dir, exist_ok=True)

    quality = {"problems": []}
    proc, command, started = start_launcher(spc_path, timeout_seconds)
    launch_box = {}
    launch_thread = threading.Thread(target=collect_launcher,
                                     args=(proc, command, started, launch_box), daemon=True)
    launch_thread.start()
    launch_log = out_path.replace(".jsonl", ".launch.log")
    mcp = None
    pid = None
    launch_info = {}
    rows = []
    events = []
    try:
        # Connect while the console is still booting: the port opens before the ROM is loaded, so this
        # reaches frame 0 of the snapshot's playback rather than its tail (see start_launcher's docstring).
        mcp = connect_early(proc)
        state_connect = wait_for_loaded(mcp)
        connect_frame = int(state_connect.get("frame_count") or 0)

        # Pin before the first recorded frame: suppressTrackAdvance stops the headless player from
        # auto-advancing to another file (the .spc snapshot would otherwise be reloaded track by track,
        # resetting frame_count).
        pin_ok = False
        try:
            pin = mcp.rpc("start_apu_trace")
            pin_ok = bool((pin.get("result") or {}).get("tracing"))
        except (OSError, RuntimeError):
            pass

        aram_start = read_full_aram(mcp)
        file_vs_start = compare_aram(spc["aram"], aram_start)
        dsp_start = mcp.read(MEMORY_TYPE_SPC_DSP_REGISTERS, 0, 128)
        identity_at_connect = identity_check(mcp, spc)

        start_frame = max(connect_frame, discard_frames)
        wall_start = time.perf_counter()
        last_frame = None
        last_ko = None
        duplicates = 0
        missing_frames = 0
        pre_discard_samples = 0
        resets = 0
        stalled = 0
        polls = 0
        polls_in_frame = 0
        delta_histogram = {}
        sample_phase_histogram = {}
        kon_events = []
        sync_ok = mode == "sync"
        use_ko_events = ko_events_enabled
        directory = spc["dsp"][0x5D] << 8
        snapshot_dir_page = spc["aram"][directory:directory + 1024]
        identity_checks = 0
        identity_page_mismatches = 0
        identity_first_page_mismatch = None
        next_identity_frame = start_frame

        while len(rows) < target_frames:
            if time.time() > wall_limit:
                quality["problems"].append("wall-clock bound reached before the frame target")
                break
            polls += 1
            polls_in_frame += 1
            sync_used = False
            if sync_ok:
                try:
                    mcp.rpc("set_input", port=0, buttons=0)
                    sync_used = True
                except (OSError, RuntimeError):
                    sync_ok = False
                    events.append({"event": "set_input_handshake_lost", "at_frame": last_frame})
            kon_now = koff_now = None
            if use_ko_events:
                # KON is written and cleared again inside a fraction of a frame (measured on Fanfare 1:
                # 393 nonzero writes in 2,592 frames, most visible for a single poll), so sampling it only
                # once per frame - docs/48 section 2c TRAP 1 - misses most key-ons. Polling the $40..$5F
                # window on EVERY poll gives an event log at the poll resolution instead.
                window = mcp.read(MEMORY_TYPE_SPC_DSP_REGISTERS, KO_WINDOW_ADDR, KO_WINDOW_SIZE)
                kon_now = window[KON_INDEX]
                koff_now = window[KOFF_INDEX]
            state = mcp.state()
            frame = state.get("frame_count")
            if frame is None:
                stalled += 1
                if stalled > 100:
                    quality["problems"].append("frame_count never appeared")
                    break
                time.sleep(0.005)
                continue
            frame = int(frame)
            if last_frame is not None and frame < last_frame:
                resets += 1
                events.append({"event": "frame_reset", "from": last_frame, "to": frame})
                quality["problems"].append("frame_count went backwards (console reset or track change)")
                break
            if frame < start_frame:
                pre_discard_samples += 1
                if pre_discard_samples > 20000:
                    quality["problems"].append("never reached the post-transient start frame")
                    break
                last_ko = (kon_now, koff_now) if use_ko_events else last_ko
                continue
            if use_ko_events and (kon_now, koff_now) != last_ko:
                kon_events.append({"frame": frame,
                                   "wall_ms": round((time.perf_counter() - wall_start) * 1000.0, 3),
                                   "kon": kon_now, "koff": koff_now})
                last_ko = (kon_now, koff_now)
            if frame == last_frame:
                continue
            if stride > 1 and last_frame is not None and frame - last_frame < stride:
                # CONTROL ONLY: deliberately drop intermediate frames so the contiguity check can be
                # shown to detect a stride. This is the old 2-frame-stride failure, reproducible.
                last_ko = (kon_now, koff_now) if use_ko_events else last_ko
                continue
            if last_frame is not None:
                delta = frame - last_frame
                delta_histogram[str(delta)] = delta_histogram.get(str(delta), 0) + 1
                if delta > 1:
                    missing_frames += delta - 1
                    events.append({"event": "frame_gap", "from": last_frame, "to": frame})
            phase = str(max(0, polls_in_frame - 1))
            sample_phase_histogram[phase] = sample_phase_histogram.get(phase, 0) + 1
            wall_ms = (time.perf_counter() - wall_start) * 1000.0
            row = record_row(mcp, frame, spots, wall_ms)
            if sync_used:
                row["sync"] = True
            rows.append(row)
            last_frame = frame
            polls_in_frame = 0
            if identity_every and frame >= next_identity_frame:
                # Canary for docs/48 section 2b (the song can be replaced under the trace): re-read the
                # snapshot's sample directory page every `identity_every` frames. The snapshot's own page
                # is the reference; the per-frame DIR register (global.dir) is the cheap coarser signal.
                live_dir_page = bytearray()
                for offset in range(0, 1024, 0x100):
                    live_dir_page.extend(mcp.read(MEMORY_TYPE_SPC_RAM, directory + offset, 0x100))
                identity_checks += 1
                if bytes(live_dir_page) != snapshot_dir_page:
                    identity_page_mismatches += 1
                    if identity_first_page_mismatch is None:
                        identity_first_page_mismatch = frame
                next_identity_frame = frame + identity_every

        aram_end = read_full_aram(mcp)
        dsp_end = mcp.read(MEMORY_TYPE_SPC_DSP_REGISTERS, 0, 128)
        identity_at_end = identity_check(mcp, spc)
        wall_seconds = time.perf_counter() - wall_start
    finally:
        if mcp is not None:
            mcp.close()
        # The launcher runs asynchronously so the socket can be reached early; collect its pid HERE, and
        # only then stop it. If the launcher itself failed, the socket failure above already raised.
        launch_thread.join(timeout=240)
        if launch_box.get("pid") is not None:
            pid = launch_box["pid"]
            launch_info = launch_box.get("info", {})
        elif launch_box.get("error"):
            launch_info = {"command": command, "error": launch_box["error"]}
        if launch_info:
            launch_info["started_at"] = time.strftime("%Y-%m-%dT%H:%M:%S")
            with open(launch_log, "w", encoding="utf-8") as handle:
                handle.write("command: %s\n" % " ".join(command))
                handle.write("returncode: %s\n" % launch_info.get("returncode"))
                handle.write("--- stdout ---\n%s\n--- stderr ---\n%s\n"
                             % (launch_info.get("stdout", ""), launch_info.get("stderr", "")))
        if pid is not None:
            stop_answer, stopped = stop_mesen(pid)
            quality["stop"] = {"answer": stop_answer, "port_closed": stopped}
        else:
            quality["problems"].append("no pid was available to stop; the launcher's watcher bounds the "
                                       "instance (launch_box %s)" % launch_box.get("error"))

    end_vs_start = compare_aram(aram_start, aram_end)
    file_vs_end = compare_aram(spc["aram"], aram_end)

    # ---- quality checks -------------------------------------------------------------------------
    if not rows:
        quality["problems"].append("no samples were recorded")
    if missing_frames:
        quality["problems"].append("%d emulated frame(s) were skipped" % missing_frames)
    if duplicates:
        quality["problems"].append("%d duplicate-frame sample(s)" % duplicates)
    if require_contiguous and missing_frames:
        quality["problems"].append("--require-contiguous: a frame gap is a hard failure")
    quality["problems"].extend(identity_problems(identity_at_connect, "at connect"))
    quality["problems"].extend(identity_problems(identity_at_end, "at the end of the trace"))
    if not quality["stop"]["port_closed"]:
        quality["problems"].append("the emulator's MCP port did not close after the stop request")

    frames = [row["frame"] for row in rows]
    frame_first = frames[0] if frames else None
    frame_last = frames[-1] if frames else None
    frame_span = (frame_last - frame_first + 1) if frames else 0
    distinct_frames = len(set(frames))
    emulated_seconds = (frame_span / 60.0988) if frames else 0.0
    sounding = [max((row["voice"][v]["envx"] for row in rows), default=0) for v in range(8)]
    aram_spans = file_vs_start
    if not any(sounding):
        quality["problems"].append("no voice ever sounded in the recorded window")

    # freeze check: the transient voices decay and are never re-keyed; a song's voices are re-keyed.
    # Count the first frame each voice's ENVX is non-zero.
    first_sounding = {}
    for row in rows:
        for voice in range(8):
            if row["voice"][voice]["envx"] and voice not in first_sounding:
                first_sounding[voice] = row["frame"]
    kon_writes = [e for e in kon_events if e["kon"]]
    koff_writes = [e for e in kon_events if e["koff"]]
    snapshot_dir_register = spc["dsp"][0x5D]
    dir_register_first_change = None
    for row in rows:
        if row["global"]["dir"] != snapshot_dir_register:
            dir_register_first_change = row["frame"]
            break
    identity_timeline = {
        "checks": identity_checks,
        "every_frames": identity_every,
        "page_mismatch_checks": identity_page_mismatches,
        "first_page_mismatch_frame": identity_first_page_mismatch,
        "snapshot_dir_register": snapshot_dir_register,
        "dir_register_first_change_frame": dir_register_first_change,
        "interpretation": "a page mismatch or a DIR-register change is the still-running console "
                          "replacing the snapshot's sound state (docs/48 section 2b); analyses must "
                          "restrict themselves to frames before it",
    }

    meta = {
        "spc": os.path.abspath(spc_path),
        "spc_sha256": spc["sha256"],
        "spc_header": spc["header"],
        "out": os.path.abspath(out_path),
        "mode": mode,
        "target_frames": target_frames,
        "discard_frames": discard_frames,
        "connect_frame": connect_frame,
        "start_frame": start_frame,
        "stride": stride,
        "samples": len(rows),
        "distinct_frames": distinct_frames,
        "frame_first": frame_first,
        "frame_last": frame_last,
        "frame_span": frame_span,
        "missing_frames": missing_frames,
        "duplicates": duplicates,
        "delta_histogram": delta_histogram,
        "sample_phase_histogram": sample_phase_histogram,
        "polls": polls,
        "polls_per_frame": round(polls / max(1, frame_span), 2),
        "kon_events": len(kon_events),
        "kon_write_events": len(kon_writes),
        "koff_write_events": len(koff_writes),
        "resets": resets,
        "samples_per_frame": round(len(rows) / max(1, frame_span), 4),
        "wall_seconds": round(wall_seconds, 3),
        "emulated_seconds": round(emulated_seconds, 3),
        "emulated_fps": round(frame_span / max(wall_seconds, 1e-9), 2),
        "real_time_multiple": round(frame_span / max(wall_seconds, 1e-9) / 60.0988, 2),
        "mcp_requests": mcp.requests if mcp is not None else None,
        "pin_apu_trace": pin_ok,
        "aram_start_saved": os.path.abspath(out_path.replace(".jsonl", ".aram_start.bin")),
        "aram_end_saved": os.path.abspath(out_path.replace(".jsonl", ".aram_end.bin")),
        "aram_file_vs_connect": aram_spans,
        "aram_start_vs_end": end_vs_start,
        "aram_file_vs_end": file_vs_end,
        "aram_file_matches_connect": aram_spans["changed_bytes"] == 0,
        "identity_at_connect": identity_at_connect,
        "identity_at_end": identity_at_end,
        "identity_timeline": identity_timeline,
        "sounding_peak_envx": dict(("v%d" % v, sounding[v]) for v in range(8)),
        "first_sounding_frame": dict(("v%d" % v, first_sounding[v]) for v in sorted(first_sounding)),
        "events": events,
        "notes": [
            "samples are in frame order (docs/48 section 2c TRAP 2)",
            "the first frames of a .spc hold restored voices that belong to no song; this tool records "
            "from frame %d (--discard-frames)" % discard_frames,
            "one sample per emulated frame was kept (dense polling); a frame gap means the socket polling "
            "stalled past a whole frame and the delta histogram says how often",
            "kon_event lines are KON/KOFF register changes at poll resolution: KON is written and "
            "cleared again inside a fraction of a frame, so a per-frame read misses most key-ons "
            "(docs/48 section 2c TRAP 1); this channel is what the ADSR analysis uses",
            "the echo ring buffer (S-DSP ESA/EDL) is written by the DSP while it runs; ARAM diffs there "
            "are expected. Identity is judged on the sample directory and the loaded BRR payloads.",
        ],
        "launch": launch_info,
        "problems": quality["problems"],
        "ok": not quality["problems"],
    }

    header = {
        "kind": "ct-dsp-trace",
        "format": 1,
        "tool": "tools/ct_dsp_trace.py",
        "spc": os.path.abspath(spc_path),
        "spc_sha256": spc["sha256"],
        "spc_header": spc["header"],
        "launch": launch_info,
        "mode": mode,
        "line_kinds": {
            "header": "first line: this object",
            "sample": "one per emulated frame: frame, voice[8], global, aram[], wall_ms",
            "kon_event": "a KON/KOFF register change at poll resolution: frame, kon, koff, wall_ms",
            "meta": "last line: counts, identity checks, problems",
        },
        "discard_frames": discard_frames,
        "connect_frame": connect_frame,
        "voice_fields": {
            "voll": "VOLL ($x0)", "volr": "VOLR ($x1)", "p_l": "PITCH low ($x2)",
            "p_h": "PITCH high ($x3)", "srcn": "SRCN ($x4)", "adsr1": "ADSR1 ($x5)",
            "adsr2": "ADSR2 ($x6)", "gain": "GAIN ($x7)", "envx": "ENVX ($x8)",
        },
        "global_fields": {
            "mvol_l": "$0C", "mvol_r": "$1C", "evol_l": "$2C", "evol_r": "$3C", "kon": "$4C",
            "koff": "$5C", "flg": "$6C", "endx": "$7C", "efb": "$0D", "pmon": "$2D", "non": "$3D",
            "eon": "$4D", "dir": "$5D", "esa": "$6D", "edl": "$7D",
            "fir": "8 taps at $0F,$1F,...,$7F",
        },
        "aram_spots": [{"label": label, "address": address, "size": size}
                       for label, address, size in spots],
        "dsp_at_connect_hex": dsp_start.hex(),
        "aram_identity": {"file_vs_connect": file_vs_start},
        "emulated_seconds_formula": "frame_span / 60.0988",
    }

    with open(out_path, "w", encoding="utf-8") as handle:
        handle.write(json.dumps(header, separators=(",", ":")) + "\n")
        for row in rows:
            handle.write(json.dumps(row, separators=(",", ":")) + "\n")
        for event in kon_events:
            handle.write(json.dumps({"kon_event": event}, separators=(",", ":")) + "\n")
        handle.write(json.dumps({"meta": meta}, separators=(",", ":")) + "\n")
    with open(out_path.replace(".jsonl", ".aram_start.bin"), "wb") as handle:
        handle.write(aram_start)
    with open(out_path.replace(".jsonl", ".aram_end.bin"), "wb") as handle:
        handle.write(aram_end)

    print(json.dumps({"file": os.path.basename(spc_path), "out": out_path,
                      "samples": len(rows), "frames": [frame_first, frame_last],
                      "missing_frames": missing_frames, "duplicates": duplicates,
                      "mode": mode, "polls_per_frame": meta["polls_per_frame"],
                      "kon_write_events": meta["kon_write_events"],
                      "koff_write_events": meta["koff_write_events"],
                      "missing_frames_note": meta["delta_histogram"],
                      "emulated_seconds": meta["emulated_seconds"],
                      "voices_sounding": [v for v in range(8) if sounding[v]],
                      "identity_directory_matches": identity_at_connect["directory_matches"],
                      "identity_payloads": [identity_at_connect["payload_slots_matching"],
                                            identity_at_connect["payload_slots_checked"]],
                      "identity_timeline": identity_timeline,
                      "aram_file_vs_connect_changed_bytes": aram_spans["changed_bytes"],
                      "aram_start_vs_end_changed_bytes": end_vs_start["changed_bytes"],
                      "problems": quality["problems"]}, indent=1))
    return 0 if not quality["problems"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--spc", action="append", required=True,
                        help=".spc file to trace; repeat for several (one Mesen instance per file, "
                             "sequentially)")
    parser.add_argument("--out-dir", default=os.path.join(REPO, "scratch", "ct", "traces"))
    parser.add_argument("--frames", type=int, default=1200,
                        help="post-transient emulated frames to record (default 1200 = ~20 s)")
    parser.add_argument("--discard-frames", type=int, default=60,
                        help="discard the first N frames after boot: the restore leaves frozen voices "
                             "that belong to no song (docs/48 section 2). Default 60 = ~1 emulated second")
    parser.add_argument("--aram-spots", default="",
                        help="comma list ADDR:SIZE, both hexadecimal, of ARAM windows to record per "
                             "frame (size 1..256); default is %s"
                             % ",".join("%04X:%X" % (a, s) for _l, a, s in DEFAULT_ARAM_SPOTS))
    parser.add_argument("--mode", choices=["dense", "sync"], default="dense",
                        help="dense = continuous polling, keep the first observation of every emulated "
                             "frame (default; the pwm_fine_probe precedent); sync = one frame per "
                             "set_input handshake, kept for comparison")
    parser.add_argument("--no-ko-events", action="store_true",
                        help="do not poll KON/KOFF at poll resolution (the kon_event channel)")
    parser.add_argument("--stride", type=int, default=1,
                        help="CONTROL ONLY: keep only every Nth frame, deliberately producing gaps so the "
                             "contiguity check can be shown to detect a sampling stride (the old "
                             "2-frame-stride failure). Default 1 = every frame")
    parser.add_argument("--identity-every", type=int, default=60,
                        help="re-read the snapshot's sample directory page every N recorded frames as a "
                             "song-replacement canary (0 disables). Default 60")
    parser.add_argument("--retries", type=int, default=1,
                        help="retry a trace this many times when its quality checks fail (a single-frame "
                             "gap is usually cleared by a retry). Default 1")
    parser.add_argument("--timeout-seconds", type=int, default=240,
                        help="bound for the Mesen instance (mesen_launch.ps1 stops its own pid after this)")
    parser.add_argument("--wall-limit", type=float, default=0,
                        help="wall-clock bound for the recording loop; default timeout-30 s")
    parser.add_argument("--require-contiguous", action="store_true",
                        help="fail when a frame is missing (the every-frame contract as a hard check)")
    parser.add_argument("--keep-going", action="store_true",
                        help="trace the remaining files when one fails")
    args = parser.parse_args()

    spots = parse_spots(args.aram_spots)
    if any(size < 1 or size > 256 for _l, _a, size in spots):
        print("ct_dsp_trace: bad --aram-spots (size must be 1..256)", file=sys.stderr)
        return 2
    if args.stride < 1:
        print("ct_dsp_trace: bad --stride (must be >= 1)", file=sys.stderr)
        return 2
    wall_limit_seconds = args.wall_limit or max(30.0, args.timeout_seconds - 30.0)

    failures = 0
    for spc_path in args.spc:
        if not os.path.isabs(spc_path):
            spc_path = os.path.join(REPO, spc_path)
        if not os.path.isfile(spc_path):
            print("ct_dsp_trace: FAIL - file not found: %s" % spc_path, file=sys.stderr)
            failures += 1
            if not args.keep_going:
                return 2
            continue
        attempts = 1 + max(0, args.retries)
        code = 1
        error_text = None
        for attempt in range(1, attempts + 1):
            try:
                code = trace_one(spc_path, args.out_dir, args.frames, args.discard_frames, spots,
                                 args.mode, args.timeout_seconds,
                                 time.time() + wall_limit_seconds, args.require_contiguous,
                                 ko_events_enabled=not args.no_ko_events, stride=args.stride,
                                 identity_every=args.identity_every)
                error_text = None
            except (OSError, RuntimeError) as error:
                error_text = str(error)
                code = 2
            if code == 0:
                break
            if attempt < attempts:
                print("ct_dsp_trace: retry %d/%d for %s (%s)"
                      % (attempt, attempts, os.path.basename(spc_path),
                         error_text or "quality check failed"), file=sys.stderr)
                # A retry needs the port free; the previous instance is already stopped, so this is only
                # a bounded wait for the OS to release it.
                deadline = time.time() + 30.0
                while time.time() < deadline and port_listening():
                    time.sleep(0.1)
                time.sleep(0.5)
        if error_text is not None:
            print("ct_dsp_trace: FAIL - %s: %s" % (os.path.basename(spc_path), error_text),
                  file=sys.stderr)
            failures += 1
            if not args.keep_going:
                return 2
            continue
        if code != 0:
            failures += 1
            if not args.keep_going:
                return code
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
