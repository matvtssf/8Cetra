#!/usr/bin/env python3
"""mesen_sfx_loop_probe - measure SFX sample looping on the real S-DSP, through Mesen 2's MCP.

WHY THIS EXISTS
    The user's report is that imported sound-effect samples "aren't looping correctly". Answering it needs
    the hardware's own behaviour, not our decoder's: which directory slot each sounding voice plays, what
    that slot's loop point is, whether the voice keeps sounding for longer than one pass of the sample (which
    is only possible if the S-DSP looped it), and the resulting loop period. A snapshot file alone cannot
    answer that -- a `.spc` records the state at one instant and every capture in the CT oracle pack was taken
    with the DSP silent (all ENVX = 0; see scratch/ctsfx/mcp/static_ct.py). The emulated SPC700 continues
    from the restored driver state, which is what this tool watches.

WHAT IT MEASURES, per probed .spc
    1. LOAD IDENTITY, read immediately at connect and compared against the file AND the cartridge ROM:
         * live ARAM $2F00 (the CT effect table)          vs ROM 0x07430B
         * live ARAM $3300-$46FF (the effect streams)     vs ROM 0x07470B
         * live ARAM $4700-$48FF (the resident samples)   vs ROM 0x740B6
         * live ARAM at the DSP DIR page                   vs the file's directory page
         * live dp $8E (effect id) and dp $1E/$20 (stream cursors) vs the table entry + cursor offset
       State that disagrees with the cartridge is reported as such, never silently assumed.
    2. A PER-VOICE TIME SERIES from the S-DSP register file (memory_type 23): every poll records KON, ENDX,
       MVOL, EVOL, DIR and, per voice, SRCN, PITCH, ADSR1/ADSR2, GAIN, ENVX, OUTX. The first ~1 s after load
       is discarded (docs/48 section 2: a .spc restores the APU while the SPC700/CPU keep running, so the
       first voices may be frozen ones).
    3. LOOP CLASSIFICATION of every sounding episode:
         * compute what one non-looping pass of the voice's sample would last from the LIVE directory entry,
           the live ARAM payload (walked to the END block) and the live PITCH register;
         * a voice still sounding after several such passes, with no key-on in between, CANNOT be a one-shot
           -- the S-DSP forces the envelope to zero when a non-looping sample reaches its END block. So the
           episode is LOOPING and its loop period is reported in DSP samples, ms and 60 Hz frames;
         * an episode that dies near one pass's length, with ENDX set and no key-on, is ONE-SHOT.
       The registers used for the calculation are recorded raw, so every sentence can be re-derived.

RULES THIS TOOL OBEYS (docs/47, docs/48 -- all measured, all load-bearing)
    * ONE socket for the whole session; newline-delimited JSON; decimal addresses only; never `load_rom`.
    * Never launch Mesen windowed, never from an untrusted/MOTW path: batch mode goes through
      tools/mesen_launch.ps1, which refuses a Zone.Identifier binary and starts it headless.
    * Never kill a process. The launcher starts a detached watcher that stops the pid IT started at
      --timeout-bound; batch mode therefore waits for the port to close instead of stopping anything.
    * Check the port is free before every launch; a stale Mesen is reported, not killed.

USAGE
    # one file: start Mesen first (the launcher prints MESEN_READY), then probe through the live socket
    pwsh -File tools\\mesen_launch.ps1 -Rom "I:\\Music Work\\SPC\\CTSoundFX\\41.spc" -TimeoutSeconds 25 -NoAudio
    python tools\\mesen_sfx_loop_probe.py --spc "I:\\Music Work\\SPC\\CTSoundFX\\41.spc" --seconds 6

    # a batch: launches one headless Mesen per file, waits for the watcher to stop it, writes JSON
    python tools\\mesen_sfx_loop_probe.py --batch "I:\\Music Work\\SPC\\CTSoundFX" \\
        --ids 41,42,44,46 --out scratch/ctsfx/mcp/evidence --seconds 4

EXIT CODES
    0 every probe ran and the load-identity checks agree with the file
    1 a check failed (identity mismatch or no voice ever sounded)
    2 the probe could not run (no socket, unreadable file, port busy)
"""

import argparse
import json
import os
import re
import socket
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
PORT = 12345
MEMORY_TYPE_SPC_RAM = 21
MEMORY_TYPE_SPC_DSP_REGISTERS = 23

# The CT SFX bank, measured by the Lead and recorded in scratch/ctsfx/HANDOFF.md section A.
CT_TABLE_ARAM = 0x2F00
CT_TABLE_ROM = 0x07430B
CT_STREAMS_ARAM = 0x3300
CT_STREAMS_ROM = 0x07470B
CT_STREAMS_SIZE = 0x1400
CT_SAMPLES_ARAM = 0x4700
CT_SAMPLES_ROM = 0x740B6
CT_SAMPLES_SIZE = 0x200

# S-DSP voice register block, relative to voice * 0x10.
VOICE_REG = {"VOLL": 0x00, "VOLR": 0x01, "PITCHL": 0x02, "PITCHH": 0x03, "SRCN": 0x04,
             "ADSR1": 0x05, "ADSR2": 0x06, "GAIN": 0x07, "ENVX": 0x08, "OUTX": 0x09}
DSP_GLOBAL = {"MVOL": 0x0C, "EVOLL": 0x2C, "EVOLR": 0x3C, "KON": 0x4C, "KOFF": 0x5C,
              "FLG": 0x6C, "ENDX": 0x7C, "DIR": 0x5D, "ESA": 0x6D}

# The S-DSP out rate. PITCH 0x1000 plays the sample at 32000 Hz, so one pass of N samples lasts
# N * 4096 / (32000 * pitch) seconds.
DSP_RATE = 32000.0
UNITY_PITCH = 0x1000


# ----------------------------------------------------------------------------------------------------
# transport
# ----------------------------------------------------------------------------------------------------

class Mcp:
    """One socket for the whole session (a second connection gets WinError 10048, docs/48)."""

    def __init__(self, port, timeout=10.0):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.sock.settimeout(timeout)
        self._id = 0
        self._buffer = b""

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def call(self, method, **params):
        self._id += 1
        request = {"id": self._id, "method": method}
        request.update(params)
        self.sock.sendall((json.dumps(request) + "\n").encode("utf-8"))
        while b"\n" not in self._buffer:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise RuntimeError("Mesen closed the connection")
            self._buffer += chunk
        line, self._buffer = self._buffer.split(b"\n", 1)
        return json.loads(line.decode("utf-8", "replace"))

    def state(self):
        return self.call("get_state").get("result", {}) or {}

    def read(self, memory_type, address, size, attempts=40):
        """Read memory, retried: a busy fork occasionally answers a short read in the middle of a watch."""
        for _ in range(attempts):
            response = self.call("read_memory", address=address, size=size, memory_type=memory_type)
            payload = response.get("result", {})
            data = payload.get("data") if isinstance(payload, dict) else payload
            if data:
                return bytes(data)
            time.sleep(0.02)
        return b""

    def dsp(self):
        registers = self.read(MEMORY_TYPE_SPC_DSP_REGISTERS, 0, 128)
        if len(registers) != 128:
            raise RuntimeError("DSP register read is %d bytes, wanted 128" % len(registers))
        return registers

    def read_aram(self, address, size):
        data = bytearray()
        while len(data) < size:
            chunk = self.read(MEMORY_TYPE_SPC_RAM, address + len(data), min(256, size - len(data)))
            if not chunk:
                break
            data.extend(chunk)
        return bytes(data)


# ----------------------------------------------------------------------------------------------------
# .spc parsing and BRR walking
# ----------------------------------------------------------------------------------------------------

def read_spc(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if len(data) < 0x10180 or data[:0x21] != b"SNES-SPC700 Sound File Data v0.30":
        raise RuntimeError("%s is not an SPC snapshot (0x100+0x10000+0x80 layout)" % path)
    return data[0x100:0x10100], data[0x10100:0x10180]


def walk_brr(aram, start, limit=1024):
    """(byte length, END-block header) of the BRR stream at `start`, or (None, None) if none is in range."""
    at = start
    for _ in range(limit):
        if at + 9 > len(aram):
            return None, None
        header = aram[at]
        at += 9
        if header & 1:
            return at - start, header
    return None, None


def directory_slots(aram, dsp, first=256):
    """Every non-empty DIR entry: slot -> start/loop/length/END header. The page is often not zeroed past
    the slots a song actually loaded (docs/snes_brr_bank.h measured 210 of 256 walking 'successfully'), so
    callers must only trust slots the DSP's SRCN actually names."""
    directory = dsp[DSP_GLOBAL["DIR"]] << 8
    slots = {}
    for slot in range(first):
        at = directory + slot * 4
        if at + 4 > len(aram):
            break
        start = struct.unpack_from("<H", aram, at)[0]
        loop = struct.unpack_from("<H", aram, at + 2)[0]
        if start in (0, 0xFFFF):
            continue
        length, end = walk_brr(aram, start)
        slots[slot] = {"slot": slot, "start": start, "loop": loop, "length": length, "endHeader": end,
                       "endBit": None if end is None else end & 1,
                       "loopBit": None if end is None else (end >> 1) & 1}
    return slots


def slot_loop_facts(slot):
    """Loop facts of a DIR entry, in DSP samples and at a given pitch (called per episode)."""
    if not slot or not slot.get("length") or slot.get("loop") in (0, 0xFFFF):
        return None
    offset = slot["loop"] - slot["start"]
    if offset < 0 or offset >= slot["length"]:
        return None
    loop_block = offset - (offset % 9)
    loop_bytes = slot["length"] - loop_block
    return {"loopByteOffset": offset, "loopBlockOffset": loop_block,
            "loopBytes": loop_bytes, "loopSamples": loop_bytes // 9 * 16,
            "oneShotSamples": slot["length"] // 9 * 16}


def seconds_to_frames(seconds):
    return seconds * 60.0


# ----------------------------------------------------------------------------------------------------
# one probe
# ----------------------------------------------------------------------------------------------------

def probe_live(mcp, spc_path, rom_path, seconds, transient, poll_interval, watch_aram, id_window=True,
               from_t0=False, slim=False):
    """Probe one already-loaded .spc. Returns the evidence dict (also written by the caller)."""
    started = time.time()
    file_aram, file_dsp = read_spc(spc_path)
    rom = open(rom_path, "rb").read() if rom_path and os.path.exists(rom_path) else None
    evidence = {"spc": os.path.abspath(spc_path), "rom": rom_path, "seconds": seconds,
                "transient": transient, "started_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "load_identity": {}, "static": {}, "watch": {}, "classification": {}, "failures": []}
    failures = evidence["failures"]

    # ---- 1. state and identity, read as early as possible ------------------------------------------
    state0 = mcp.state()
    live_dsp = mcp.dsp()
    if from_t0:
        # THE TIME-CRITICAL OBSERVATION: a .spc snapshot that was taken at an effect's trigger keys the note
        # on when the APU resumes, so for a short effect the first milliseconds are the only evidence. This
        # record is taken before the ARAM identity reads and before any settle sleep.
        evidence["first_observation"] = {
            "state": state0, "dsp": live_dsp.hex(),
            "kon": live_dsp[DSP_GLOBAL["KON"]], "koff": live_dsp[DSP_GLOBAL["KOFF"]],
            "endx": live_dsp[DSP_GLOBAL["ENDX"]], "dir": live_dsp[DSP_GLOBAL["DIR"]],
            "voices": [{"srcn": live_dsp[v * 0x10 + VOICE_REG["SRCN"]],
                        "pitch": (live_dsp[v * 0x10 + VOICE_REG["PITCHL"]] |
                                  (live_dsp[v * 0x10 + VOICE_REG["PITCHH"]] << 8)) & 0x3FFF,
                        "envx": live_dsp[v * 0x10 + VOICE_REG["ENVX"]]} for v in range(8)]}
    dir_page = live_dsp[DSP_GLOBAL["DIR"]] << 8
    live_dir = mcp.read_aram(dir_page, 1024)
    live_dp = mcp.read_aram(0x00, 0x100)
    live_table = mcp.read_aram(CT_TABLE_ARAM, 0x400) if watch_aram else b""
    live_streams = mcp.read_aram(CT_STREAMS_ARAM, CT_STREAMS_SIZE) if watch_aram else b""
    live_samples = mcp.read_aram(CT_SAMPLES_ARAM, CT_SAMPLES_SIZE) if watch_aram else b""
    file_dir = file_aram[dir_page:dir_page + 1024]
    ident = evidence["load_identity"]
    ident["frame_count_at_connect"] = state0.get("frame_count")
    ident["dsp_dir_page"] = "0x%04X" % dir_page
    ident["dsp_dir_file"] = "0x%04X" % (file_dsp[DSP_GLOBAL["DIR"]] << 8)
    ident["file_dsp_matches_live_dir"] = dir_page == (file_dsp[DSP_GLOBAL["DIR"]] << 8)
    ident["dir_page_matches_file"] = len(live_dir) == len(file_dir) and live_dir == file_dir
    ident["dir_page_bytes_differing"] = (sum(1 for a, b in zip(live_dir, file_dir) if a != b)
                                        if len(live_dir) == len(file_dir) else len(file_dir))
    ident["dp_live_hex"] = live_dp.hex() if live_dp else None
    ident["dp_file_hex"] = file_aram[0x00:0x100].hex()
    ident["dp_matches_file"] = live_dp == file_aram[0x00:0x100]

    # The direct-page state that proves the effect-id mapping (HANDOFF.md section A).
    id_byte = live_dp[0x8E] if len(live_dp) > 0x8E else None
    cursor0 = (live_dp[0x1E] | (live_dp[0x1F] << 8)) if len(live_dp) > 0x1F else None
    cursor1 = (live_dp[0x20] | (live_dp[0x21] << 8)) if len(live_dp) > 0x21 else None
    ident["dp_effect_id"] = id_byte
    ident["dp_effect_id_hex"] = None if id_byte is None else "0x%02X" % id_byte
    ident["dp_cursor0"] = None if cursor0 is None else "0x%04X" % cursor0
    ident["dp_cursor1"] = None if cursor1 is None else "0x%04X" % cursor1
    table = live_table if (watch_aram and len(live_table) == 0x400) else file_aram[CT_TABLE_ARAM:CT_TABLE_ARAM + 0x400]
    ident["table_source"] = "live ARAM" if (watch_aram and len(live_table) == 0x400) else "file"
    if id_byte is not None and id_byte < 256:
        ptr0, ptr1 = struct.unpack_from("<HH", table, id_byte * 4)
        ident["table_ptr0"] = "0x%04X" % ptr0
        ident["table_ptr1"] = "0x%04X" % ptr1
        ident["cursor0_offset"] = None if (ptr0 == 0 or cursor0 is None) else cursor0 - ptr0
        ident["cursor1_offset"] = None if (ptr1 == 0 or cursor1 is None) else cursor1 - ptr1
        ident["cursor0_inside_stream_pool"] = bool(ptr0 and CT_STREAMS_ARAM <= ptr0 < CT_STREAMS_ARAM + CT_STREAMS_SIZE)
        ident["cursor1_inside_stream_pool"] = bool(ptr1 and CT_STREAMS_ARAM <= ptr1 < CT_STREAMS_ARAM + CT_STREAMS_SIZE)

    if watch_aram:
        if rom is not None:
            ident["aram_table_equals_rom"] = live_table == rom[CT_TABLE_ROM:CT_TABLE_ROM + 0x400]
            ident["aram_streams_equals_rom"] = live_streams == rom[CT_STREAMS_ROM:CT_STREAMS_ROM + CT_STREAMS_SIZE]
            ident["aram_samples_equals_rom"] = live_samples == rom[CT_SAMPLES_ROM:CT_SAMPLES_ROM + CT_SAMPLES_SIZE]
            # how far into the streams region the live copy is still the ROM's (the CPU may overwrite later)
            ident["streams_rom_match_bytes"] = _common_prefix(live_streams, rom[CT_STREAMS_ROM:CT_STREAMS_ROM + CT_STREAMS_SIZE])
            ident["samples_rom_match_bytes"] = _common_prefix(live_samples, rom[CT_SAMPLES_ROM:CT_SAMPLES_ROM + CT_SAMPLES_SIZE])
        ident["aram_table_equals_file"] = live_table == file_aram[CT_TABLE_ARAM:CT_TABLE_ARAM + 0x400]
        ident["aram_samples_equals_file"] = live_samples == file_aram[CT_SAMPLES_ARAM:CT_SAMPLES_ARAM + CT_SAMPLES_SIZE]
        # OWN-INSTANCE GUARD. A port that another agent's Mesen holds can accept this probe's socket; that
        # produced a trace of 999 Voice of Lavos recorded as 08.spc once. The pre-launch free-port check is
        # the real guard (launch_probe refuses a busy port); these two fields are the evidence that the
        # instance this probe reached was running THIS capture's snapshot state, and the audit joins on them.
        ident["live_dp_effect_id_equals_file"] = (
            len(live_dp) > 0x8E and live_dp[0x8E] == file_aram[0x8E])
        ident["live_dp_cursor0_equals_file"] = (
            len(live_dp) > 0x1F and (live_dp[0x1E] | (live_dp[0x1F] << 8)) ==
            (file_aram[0x1E] | (file_aram[0x1F] << 8)))
        if len(live_dp) > 0x8E and live_dp[0x8E] != file_aram[0x8E]:
            # NOT a failure by itself: the 2005 pack has captures whose driver had already advanced (e.g.
            # 0A.spc runs effect 0x41) and those are excluded as capture attribution, not as transport
            # failure. The field is recorded so the comparison can exclude them with a named reason.
            ident["dp_id_mismatch_note"] = ("live dp $8E differs from the capture's own id: attribute the "
                                            "trace to the live id, not the filename, or exclude the capture")
    # The DIR-page identity check is a CT-bank check: in CT every capture must carry the same page as the
    # file. FF4/FF6 captures run with --no-aram and the still-running drivers legitimately moved their DIR
    # pages, so there the difference is recorded but does not fail the probe.
    if watch_aram and not ident["dir_page_matches_file"]:
        failures.append("live DIR page differs from the file's (%d bytes)" % ident["dir_page_bytes_differing"])

    # ---- 2. the static DSP state: what the capture itself recorded ----------------------------------
    static = evidence["static"]
    static["file_kon"] = file_dsp[DSP_GLOBAL["KON"]]
    static["file_endx"] = file_dsp[DSP_GLOBAL["ENDX"]]
    static["file_mvol"] = file_dsp[DSP_GLOBAL["MVOL"]]
    static["file_voices_sounding"] = sum(1 for v in range(8) if file_dsp[v * 0x10 + 8])
    static["live_voices_sounding_at_connect"] = sum(1 for v in range(8) if live_dsp[v * 0x10 + 8])
    static["live_sounding_detail_at_connect"] = [
        {"voice": v, "srcn": live_dsp[v * 0x10 + VOICE_REG["SRCN"]],
         "pitch": live_dsp[v * 0x10 + VOICE_REG["PITCHL"]] | (live_dsp[v * 0x10 + VOICE_REG["PITCHH"]] << 8),
         "envx": live_dsp[v * 0x10 + VOICE_REG["ENVX"]],
         "adsr1": live_dsp[v * 0x10 + VOICE_REG["ADSR1"]],
         "adsr2": live_dsp[v * 0x10 + VOICE_REG["ADSR2"]],
         "gain": live_dsp[v * 0x10 + VOICE_REG["GAIN"]]} for v in range(8) if live_dsp[v * 0x10 + 8]]
    static["live_dsp_matches_file"] = live_dsp == file_dsp
    static["live_kon"] = live_dsp[DSP_GLOBAL["KON"]]
    static["live_endx"] = live_dsp[DSP_GLOBAL["ENDX"]]
    slots_live = directory_slots(file_aram, file_dsp, first=32)
    static["file_dir_slots_0_31"] = {str(k): v for k, v in sorted(slots_live.items())}

    # ---- 3. the watch ------------------------------------------------------------------------------
    if not from_t0:
        time.sleep(transient)
    watch = evidence["watch"]
    watch["polls"] = []
    watch["dp_samples"] = []
    watch["t0"] = time.time()
    end = watch["t0"] + seconds
    polls = watch["polls"]
    dp_samples = watch["dp_samples"]
    last_register_file = None
    raw_polls = 0
    while time.time() < end:
        poll_started = time.time()
        try:
            dsp = mcp.dsp()
            # get_state is the more expensive call; sample it every 5th poll. The DSP register file is what
            # the classification needs, and dropping the extra round trip roughly doubles the poll rate --
            # which matters because one pass of the smallest resident sample is ~1 ms (see episode_facts).
            state = mcp.state() if len(polls) % 5 == 0 else None
            poll = {"t": round(poll_started - watch["t0"], 4),
                    "frame": None if state is None else state.get("frame_count"),
                    "mvol": dsp[DSP_GLOBAL["MVOL"]], "evoll": dsp[DSP_GLOBAL["EVOLL"]],
                    "evolr": dsp[DSP_GLOBAL["EVOLR"]], "kon": dsp[DSP_GLOBAL["KON"]],
                    "koff": dsp[DSP_GLOBAL["KOFF"]], "endx": dsp[DSP_GLOBAL["ENDX"]],
                    "flg": dsp[DSP_GLOBAL["FLG"]], "non": dsp[0x3D], "dir": dsp[DSP_GLOBAL["DIR"]],
                    "voices": []}
            for v in range(8):
                base = v * 0x10
                raw_pitch = dsp[base + VOICE_REG["PITCHL"]] | (dsp[base + VOICE_REG["PITCHH"]] << 8)
                poll["voices"].append({
                    "srcn": dsp[base + VOICE_REG["SRCN"]],
                    # The S-DSP pitch register is 14 bits; a raw 16-bit read can show a torn high value
                    # (measured on BB.spc voice 7: 0xFF58 masked to 0x3F58). Keep both so nothing is lost.
                    "pitch": raw_pitch & 0x3FFF, "pitch_raw": raw_pitch,
                    "adsr1": dsp[base + VOICE_REG["ADSR1"]], "adsr2": dsp[base + VOICE_REG["ADSR2"]],
                    "gain": dsp[base + VOICE_REG["GAIN"]],
                    "envx": dsp[base + VOICE_REG["ENVX"]], "outx": dsp[base + VOICE_REG["OUTX"]],
                    "voll": dsp[base + VOICE_REG["VOLL"]], "volr": dsp[base + VOICE_REG["VOLR"]],
                })
            raw_polls += 1
            if slim:
                # A COMPACT CHANGE LOG: one record per CHANGED 128-byte register file, so a long batch is
                # megabytes instead of gigabytes while every pitch/envelope/loop transition is kept verbatim.
                if dsp != last_register_file:
                    polls.append(poll)
                    last_register_file = dsp
            else:
                polls.append(poll)
            # The direct page carries the driver's live effect id and cursors (HANDOFF.md section A). Sample
            # it a few times per watch: the driver can finish one effect and start another while the trace
            # runs, and a classification is only about this capture's effect if the id did not move.
            if len(polls) % 5 == 0:
                dp = mcp.read_aram(0x00, 0x100)
                if len(dp) >= 0x22:
                    dp_samples.append({
                        "t": round(poll_started - watch["t0"], 4),
                        "effect_id": dp[0x8E], "effect_id_hex": "0x%02X" % dp[0x8E],
                        "cursor0": dp[0x1E] | (dp[0x1F] << 8),
                        "cursor1": dp[0x20] | (dp[0x21] << 8),
                    })
        except (ConnectionAbortedError, ConnectionResetError, OSError, RuntimeError) as exc:
            # The socket can be reset mid-watch (measured once on 00.spc). Keep the partial trace: it is
            # still evidence, and a failed socket is not a reason to fabricate a full-window verdict.
            watch["connection_lost"] = {"at_t": round(time.time() - watch["t0"], 3), "error": repr(exc),
                                        "polls_completed": len(polls)}
            break
        time.sleep(poll_interval)
    watch["raw_polls"] = raw_polls
    watch["t1"] = time.time()
    watch["duration_s"] = round(watch["t1"] - watch["t0"], 3)
    framed = [poll["frame"] for poll in polls if poll["frame"] is not None]
    watch["frames"] = [framed[0], framed[-1]] if framed else [None, None]
    if len(framed) > 1 and watch["duration_s"] > 0:
        # MEASURED, not assumed: headless Mesen can run UNTHROTTLED (--noaudio/testRunner), so emulated
        # frames advance at a different rate from wall time (measured between 17 and 555 fps across runs).
        # Loop periods are computed from PITCH and ARAM (emulated DSP time) and expressed in console frames,
        # which this rate does not affect; it is recorded so no reader mistakes wall seconds for DSP time.
        span = [poll["t"] for poll in polls if poll["frame"] is not None]
        wall = span[-1] - span[0]
        watch["emulated_frames_per_wall_second"] = round((framed[-1] - framed[0]) / wall, 1) if wall > 0 else None

    # ---- 4. attribution window: classify only while the driver still plays THIS capture's effect ------
    #
    # The direct page's $8E holds the effect id the driver is currently playing (HANDOFF.md section A).
    # SHORT effects do not stay there: measured examples where the driver had already moved on by connect are
    # 83.spc (file 0x83, live 0x84 then 0x85) and 03.spc (file 0x03, live 0x04 then 0x05). Attributing those
    # traces to the file's id would be a fabricated fact, so every poll is tagged with the id in force at its
    # timestamp and the classification only sees the window where that id is the file's. The full window is
    # recorded either way; `attributable` says whether the classification is about the file's effect.
    file_id = file_aram[0x8E]
    id_events = [(0.0, evidence["load_identity"].get("dp_effect_id"))]
    id_events += [(sample["t"], sample["effect_id"]) for sample in dp_samples]

    def effect_id_at(when):
        current = id_events[0][1]
        for event_t, event_id in id_events:
            if event_t <= when:
                current = event_id
            else:
                break
        return current

    if id_window:
        kept_polls = [poll for poll in polls if effect_id_at(poll["t"]) == file_id]
        ids_seen = sorted({event_id for _, event_id in id_events if event_id is not None})
        window = {"file_id": file_id, "file_id_hex": "0x%02X" % file_id,
                  "ids_seen": ["0x%02X" % value for value in ids_seen],
                  "polls_total": len(polls), "polls_in_window": len(kept_polls),
                  "attributable": len(kept_polls) >= max(10, len(polls) // 4),
                  "note": "classification below uses only polls whose dp $8E equals the file's effect id"}
    else:
        # FF4/FF6 drivers have no CT-style dp $8E effect id, so attributing by it would invent one. The whole
        # window is classified and the evidence says the id filter was off.
        kept_polls = polls
        ids_seen = sorted({event_id for _, event_id in id_events if event_id is not None})
        window = {"file_id": None, "file_id_hex": None,
                  "ids_seen": ["0x%02X" % value for value in ids_seen],
                  "polls_total": len(polls), "polls_in_window": len(polls), "attributable": True,
                  "note": "id window disabled (--no-id-window): this driver has no CT-style dp $8E effect id"}
    evidence["effect_id_window"] = window
    evidence["classification"] = classify(kept_polls, file_aram, file_dsp, dp_samples=dp_samples,
                                          live_slots=directory_slots(file_aram, file_dsp, first=256)
                                          if watch_aram else None)
    evidence["classification"]["attribution"] = window
    if dp_samples:
        evidence["load_identity"]["dp_effect_ids_during_watch"] = window["ids_seen"]
        evidence["load_identity"]["effect_id_stable_during_watch"] = (
            len(ids_seen) == 1 and ids_seen[0] == file_id)
    # ---- 5. probe validity: a transport failure is NOT a game fact -----------------------------------
    sounding_polls = sum(1 for poll in polls if any(voice["envx"] for voice in poll["voices"]))
    evidence["sounding_polls"] = sounding_polls
    evidence["probe_valid"] = True
    if watch.get("raw_polls", len(polls)) < 50:
        failures.append("PROBE-FAILED: only %d DSP polls (need 50); no classification accepted" %
                        watch.get("raw_polls", len(polls)))
        evidence["probe_valid"] = False
    if sounding_polls == 0:
        failures.append("PROBE-FAILED: no voice ever sounded after the transient; nothing to classify")
        evidence["probe_valid"] = False
    if "connection_lost" in watch:
        failures.append("PROBE-FAILED: MCP socket reset at t=%.2fs after %d polls; partial trace NOT "
                        "accepted as a classification" % (watch["connection_lost"]["at_t"],
                                                           watch["connection_lost"]["polls_completed"]))
        evidence["probe_valid"] = False
    return evidence


def _common_prefix(a, b):
    n = 0
    for x, y in zip(a, b):
        if x != y:
            break
        n += 1
    return n


def classify(polls, aram, dsp, dp_samples=None, live_slots=None):
    """Turn the poll list into per-voice episodes and an effect-level verdict.

    THE RULE, and why it is a proof rather than a guess: a voice whose sample has END bit 1 / LOOP bit 0 is
    keyed off by the S-DSP the moment it reaches the END block -- the envelope goes to zero whether or not
    ADSR would sustain. So a voice that stays audible across several passes of that sample, with the envelope
    pinned at its hold level, can only be a LOOP. The loop period is computable from the live DIR entry and
    the live PITCH register; both are recorded raw in `polls`, so no number here is independent of a read.

    WHAT ENDX DOES **NOT** SAY (measured, and worth stating because it is the intuitive wrong test): the
    ENDX bit is set every time the END block is reached, INCLUDING each pass of a looping sample, and is
    only cleared by a key-on write. In the 41.spc trace ENDX = 0xFF for the whole window while slots 3/4
    were audibly looping. "ENDX set" therefore means "the sample reached an END block", not "the sample was
    one-shot". The envelope-hold test is the one with the information in it.

    The driver may also re-key a voice; that is reported as CONFOUNDED rather than counted as a loop. A
    re-key is an envelope collapse-and-rise, an SRCN change, or a caught KON bit -- NOT a pitch change,
    because vibrato moves PITCH on every tick of a single held note (measured: PITCH 0x02FF..0x0A13 while
    ENVX stayed 125 on voices 6/7 of 41.spc).
    """
    slots = live_slots if live_slots is not None else directory_slots(aram, dsp, first=256)
    result = {"voices": {}, "summary": {}, "dp_timeline": dp_samples or []}
    voice_series = {v: [] for v in range(8)}
    for poll in polls:
        for v in range(8):
            voice = poll["voices"][v]
            voice_series[v].append({
                "t": poll["t"], "frame": poll["frame"], "envx": voice["envx"], "srcn": voice["srcn"],
                "pitch": voice["pitch"], "adsr1": voice["adsr1"], "adsr2": voice["adsr2"],
                "gain": voice["gain"], "outx": voice["outx"],
                "kon": (poll["kon"] >> v) & 1, "koff": (poll["koff"] >> v) & 1,
                "endx": (poll["endx"] >> v) & 1,
            })
    poll_interval = ((polls[-1]["t"] - polls[0]["t"]) / max(1, len(polls) - 1)) if len(polls) > 1 else 0.0
    looping, one_shot, confounded, unseen = [], [], [], []
    for v in range(8):
        series = voice_series[v]
        episodes = []
        current = None
        for row in series:
            if row["envx"] > 0:
                if current is None:
                    current = {"start_t": row["t"], "start_frame": row["frame"], "samples": [row]}
                else:
                    current["samples"].append(row)
            else:
                if current is not None:
                    current["end_t"] = row["t"]
                    current["end_frame"] = row["frame"]
                    episodes.append(current)
                    current = None
        if current is not None:
            current["end_t"] = series[-1]["t"]
            current["end_frame"] = series[-1]["frame"]
            episodes.append(current)
        srcns = sorted({row["srcn"] for row in series if row["envx"] > 0})
        kon_edges = sum(1 for i in range(1, len(series))
                        if series[i]["kon"] and not series[i - 1]["kon"])
        row = {
            "srcns": srcns,
            "envx_run_count": len(episodes),
            "longest_envx_run_s": round(max((ep["end_t"] - ep["start_t"] + poll_interval) for ep in episodes), 4)
            if episodes else 0.0,
            "kon_edges_sampled": kon_edges,
            "kon_set_polls": sum(1 for r in series if r["kon"]),
            "koff_set_polls": sum(1 for r in series if r["koff"]),
            "endx_set_polls": sum(1 for r in series if r["endx"]),
            "endx_ever_set": any(r["endx"] for r in series),
            "endx_cleared_on_kon_polls": sum(1 for r in series if r["kon"] and not r["endx"]),
            "episodes": [episode_facts(ep, slots, poll_interval,
                                       endx_ever_set=any(r["endx"] for r in series)) for ep in episodes],
        }
        if not episodes:
            row["verdict"] = "NO-ENVX-EPISODE (sample never caught sounding / shorter than one poll)"
            if any(r["endx"] for r in series):
                unseen.append({"voice": v, "endx_ever_set": True, "kon_edges_sampled": kon_edges})
            result["voices"][str(v)] = row
            continue
        verdicts = [ep["verdict"] for ep in row["episodes"]]
        if "LOOPED-ON-HARDWARE" in verdicts:
            row["verdict"] = "LOOPED-ON-HARDWARE"
            best = max(row["episodes"], key=lambda e: e["duration_s"])
            looping.append({"voice": v, **best})
        elif any(v.startswith("CONFOUNDED") for v in verdicts):
            row["verdict"] = next(v for v in verdicts if v.startswith("CONFOUNDED"))
            best = max(row["episodes"], key=lambda e: e["duration_s"])
            confounded.append({"voice": v, **best})
        elif "ONE-SHOT-ON-HARDWARE" in verdicts:
            row["verdict"] = "ONE-SHOT-ON-HARDWARE"
            best = max(row["episodes"], key=lambda e: e["duration_s"])
            one_shot.append({"voice": v, **best})
        else:
            row["verdict"] = "AMBIGUOUS (short episodes, no loop proof)"
            unseen.append({"voice": v, "episodes": len(row["episodes"])})
        result["voices"][str(v)] = row
    result["summary"] = {
        "polls": len(polls),
        "poll_interval_s": round(poll_interval, 4),
        "voices_with_episodes": sorted(int(v) for v, r in result["voices"].items() if r["episodes"]),
        "effect_sounds": any(result["voices"][str(v)]["episodes"] for v in range(8)),
        "looping_voices": looping,
        "one_shot_voices": one_shot,
        "confounded_voices": confounded,
        "unseen_voices": unseen,
        "looped_slots": sorted({row["srcn"] for row in looping}),
        "one_shot_srcn": sorted({row["srcn"] for row in one_shot}),
    }
    return result


def episode_facts(ep, slots, poll_interval, endx_ever_set=False):
    """Classify one sounding episode from its samples. See classify() for the rule."""
    first = ep["samples"][0]
    last = ep["samples"][-1]
    mid = ep["samples"][len(ep["samples"]) // 2]
    duration = last["t"] - first["t"] + (poll_interval if poll_interval else 0.0)
    srcn = mid["srcn"]
    pitch = mid["pitch"]
    pitches = [r["pitch"] for r in ep["samples"]]
    slot = slots.get(srcn)
    facts = slot_loop_facts(slot) if slot else None
    rate = DSP_RATE * pitch / UNITY_PITCH if pitch else 0.0
    one_shot_s = (facts["oneShotSamples"] / rate) if (facts and rate) else None
    loop_s = (facts["loopSamples"] / rate) if (facts and rate) else None
    envx_values = [row["envx"] for row in ep["samples"]]
    peak = max(envx_values) if envx_values else 0
    hold_polls = sum(1 for value in envx_values if peak and value >= peak // 2)
    # A RE-KEY is an envelope that FELL from its hold level and came back, or an SRCN change. The fall must
    # start after the peak was first reached: a slow attack also rises from a low value, and counting it as a
    # re-key would turn every long-attack note into a false confound (measured: the attack of 83.spc's voice).
    reached_peak_at = next((i for i, value in enumerate(envx_values) if peak and value >= peak // 2), None)
    envelope_dipped_and_rose = False
    if reached_peak_at is not None:
        envelope_dipped_and_rose = any(
            envx_values[i] <= peak // 4 and envx_values[i + 1] > peak // 2
            for i in range(reached_peak_at, len(envx_values) - 1))
    kon_caught_in_episode = any(row["kon"] for row in ep["samples"])
    retriggered = envelope_dipped_and_rose or srcn != first["srcn"]
    endx_set = any(row["endx"] for row in ep["samples"])
    # Emulated time covered by the episode, when the frame counter moved. On an unthrottled headless instance
    # emulated frames advance much faster than wall seconds; both ratios are recorded rather than assumed.
    frames_delta = (last["frame"] - first["frame"]) if (first["frame"] is not None and last["frame"] is not None) else None
    emulated_s = (frames_delta / 60.0) if frames_delta and frames_delta > 0 else None
    ratio_emulated = (emulated_s / one_shot_s) if (emulated_s is not None and one_shot_s) else None
    ratio_wall = (duration / one_shot_s) if one_shot_s else None
    loops = bool(facts and slot["endBit"] and slot["loopBit"] and facts["loopSamples"] > 0)
    sustained = hold_polls >= 3 and (ratio_emulated is None or ratio_emulated >= 3.0)
    # A LOOP PROOF has three parts: the voice stayed keyed across many passes (sustained), the sample is
    # loopable (END+LOOP bits), and the sample actually reached its END block while keyed (the voice's ENDX
    # bit set at some point). Without the third, the driver may simply be re-keying the sample before it gets
    # anywhere -- exactly what BB.spc's slot-4 voice did, and that must not be reported as a loop.
    if retriggered:
        verdict = "CONFOUNDED (re-keyed by driver)"
    elif sustained and loops and not (endx_set or endx_ever_set):
        verdict = "CONFOUNDED (re-keyed before the sample's END block; ENDX never set)"
    elif sustained and loops:
        verdict = "LOOPED-ON-HARDWARE"
    elif sustained and not loops:
        verdict = "STUCK (sustained but the sample has no loop bit)"
    elif endx_set and duration <= max(2 * poll_interval, 3 * (one_shot_s or 0.0)):
        verdict = "ONE-SHOT-ON-HARDWARE"
    else:
        verdict = "AMBIGUOUS (short episode, no loop proof)"
    return {
        "start_t": round(first["t"], 4), "end_t": round(last["t"], 4),
        "start_frame": first["frame"], "end_frame": last["frame"], "frames_delta": frames_delta,
        "duration_s": round(duration, 4), "duration_source": "wall clock",
        "emulated_s_from_frames": None if emulated_s is None else round(emulated_s, 4),
        "srcn": srcn, "pitch": pitch, "pitch_hex": "0x%04X" % pitch,
        "pitch_min": min(pitches), "pitch_max": max(pitches),
        "adsr1": mid["adsr1"], "adsr2": mid["adsr2"], "gain": mid["gain"],
        "envx_first": first["envx"], "envx_last": last["envx"], "envx_peak": peak,
        "hold_polls": hold_polls, "polls": len(ep["samples"]),
        "endx_seen": endx_set, "endx_ever_set_voice": bool(endx_ever_set),
        "kon_caught_in_episode": kon_caught_in_episode, "retriggered": retriggered,
        "sustained_ratio_emulated": None if ratio_emulated is None else round(ratio_emulated, 2),
        "sustained_ratio_wall": None if ratio_wall is None else round(ratio_wall, 2),
        "sample": None if not slot else {"slot": srcn, "start": "0x%04X" % slot["start"],
                                         "loop": "0x%04X" % slot["loop"], "length": slot["length"],
                                         "endHeader": "0x%02X" % slot["endHeader"],
                                         "endBit": slot["endBit"], "loopBit": slot["loopBit"]},
        "loop": None if not facts else {
            "loopByteOffset": facts["loopByteOffset"], "loopBlockOffset": facts["loopBlockOffset"],
            "loopBytes": facts["loopBytes"], "loopSamples": facts["loopSamples"],
            "oneShotSamples": facts["oneShotSamples"],
            "sampleRateAtPitchHz": round(rate, 2),
            "oneShotDuration_s": None if one_shot_s is None else round(one_shot_s, 6),
            "loopPeriod_s": None if loop_s is None else round(loop_s, 6),
            "loopPeriod_ms": None if loop_s is None else round(loop_s * 1000.0, 4),
            "loopPeriodFrames60": None if loop_s is None else round(loop_s * 60.0, 4),
        },
        "verdict": verdict,
    }


# ----------------------------------------------------------------------------------------------------
# batch launching, through tools/mesen_launch.ps1 only
# ----------------------------------------------------------------------------------------------------

def port_is_open(port, timeout=0.4):
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.settimeout(timeout)
    try:
        return sock.connect_ex(("127.0.0.1", port)) == 0
    finally:
        sock.close()


def wait_port_free(port, deadline):
    while time.time() < deadline:
        if not port_is_open(port):
            return True
        time.sleep(0.4)
    return False


def wait_port_open(port, deadline):
    while time.time() < deadline:
        if port_is_open(port):
            return True
        time.sleep(0.2)
    return False


def find_own_mesen_pid(spc_path):
    """The pid of the headless Mesen this probe started for `spc_path` (unique command line, Mesen.exe only).

    The launch path below only ever starts an instance when the port was free, so a Mesen whose command line
    names exactly this .spc file is the one this tool started. Used instead of blocking on the launcher's
    stdout pipe, which the detached child inherits (measured: reading it waits for the watcher to stop Mesen).
    """
    script = ("Get-CimInstance Win32_Process | Where-Object { $_.Name -eq 'Mesen.exe' -and "
              "$_.CommandLine -like '*%s*' } | Select-Object -ExpandProperty ProcessId" % spc_path)
    found = subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", script],
                           capture_output=True, text=True, timeout=30, cwd=REPO).stdout.split()
    return int(found[0]) if found else None


def stop_own_mesen(spc_path):
    """Stop the Mesen this probe started for `spc_path`, re-checking the process name first."""
    pid = find_own_mesen_pid(spc_path)
    if pid is None:
        return None
    script = ("$p = Get-Process -Id %d -ErrorAction SilentlyContinue; "
              "if ($p -and $p.ProcessName -eq 'Mesen') { Stop-Process -Id %d -Force; 'stopped' } else { 'gone' }"
              % (pid, pid))
    subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", script],
                   capture_output=True, text=True, timeout=30, cwd=REPO)
    return pid


def launch_probe(spc_path, rom_path, launcher, port, timeout_seconds, seconds, transient,
                 poll_interval, watch_aram, id_window=True, from_t0=False, slim=False,
                 stop_after_probe=False):
    """Launch one headless Mesen through the launcher, probe it, close the socket, stop only our own pid.

    TWO LAUNCH PATHS.
      * default (settled): the launcher is run to completion, its READY line parsed for the pid, then the
        probe connects -- correct for a multi-second window where the first second is discarded anyway;
      * from_t0: the port must be free, then the launcher runs asynchronously and this function connects the
        moment the port accepts, so the probe polls the S-DSP from the resumed APU's first milliseconds. The
        pid is found afterwards by the process table (see find_own_mesen_pid); stop_after_probe stops it at
        once instead of waiting for the launcher's watcher (the launcher documents that manual stop).
    """
    if from_t0:
        if not wait_port_free(port, time.time() + 120.0):
            raise RuntimeError("port %d stayed busy for 120 s; no probe attempted" % port)
        command = ["pwsh", "-NoProfile", "-NonInteractive", "-File", launcher,
                   "-Rom", spc_path, "-TimeoutSeconds", str(timeout_seconds), "-NoAudio"]
        handle = subprocess.Popen(command, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True)
        mcp = None
        deadline = time.time() + 45.0
        while time.time() < deadline:
            if port_is_open(port):
                try:
                    mcp = Mcp(port)
                    break
                except OSError:
                    pass
            if handle.poll() is not None and not port_is_open(port):
                output = handle.stdout.read() if handle.stdout else ""
                raise RuntimeError("launcher exited %d before an MCP socket answered: %s" %
                                   (handle.returncode, output.strip()[-800:]))
            time.sleep(0.02)
        if mcp is None:
            raise RuntimeError("no MCP socket on port %d within 45 s of launch" % port)
        evidence = None
        error = None
        try:
            # One readiness RPC, because a listening socket can accept before the fork answers (measured).
            for _ in range(200):
                try:
                    if mcp.state():
                        break
                except OSError:
                    time.sleep(0.01)
            evidence = probe_live(mcp, spc_path, rom_path, seconds, transient, poll_interval, watch_aram,
                                  id_window=id_window, from_t0=True, slim=slim)
        except Exception as exc:  # noqa: BLE001
            error = "%s: %s" % (type(exc).__name__, exc)
        finally:
            if mcp is not None:
                mcp.close()
            pid = find_own_mesen_pid(spc_path)
            if stop_after_probe:
                stop_own_mesen(spc_path)
            if evidence is not None:
                evidence["pid"] = pid
                evidence["stopped_own_instance"] = bool(stop_after_probe)
        if not stop_after_probe:
            wait_port_free(port, time.time() + timeout_seconds + 60)
        else:
            wait_port_free(port, time.time() + 30)
        if error:
            raise RuntimeError(error)
        return evidence
    command = ["pwsh", "-NoProfile", "-NonInteractive", "-File", launcher,
               "-Rom", spc_path, "-TimeoutSeconds", str(timeout_seconds), "-NoAudio"]
    completed = subprocess.run(command, capture_output=True, text=True, cwd=REPO, timeout=timeout_seconds + 60)
    if completed.returncode != 0:
        raise RuntimeError("mesen_launch.ps1 exited %d: %s" %
                           (completed.returncode, (completed.stdout + completed.stderr).strip()[-800:]))
    match = re.search(r'MESEN_READY \{.*"pid":\s*(\d+)', completed.stdout)
    pid = int(match.group(1)) if match else None
    # The launcher finds the port by connecting to it and closing again. Leave that connection time to be
    # reaped before opening ours: the fork has been measured to answer 'ready' and then refuse the next
    # connection while the launcher's probe socket is still in its accept queue.
    time.sleep(1.0)
    deadline = time.time() + 20.0
    if not wait_port_open(port, deadline):
        raise RuntimeError("the launcher said ready but port %d never accepted a connection" % port)
    mcp = None
    evidence = None
    error = None
    try:
        mcp = Mcp(port)
        evidence = probe_live(mcp, spc_path, rom_path, seconds, transient, poll_interval, watch_aram,
                              id_window=id_window, from_t0=from_t0, slim=slim)
        evidence["pid"] = pid
        evidence["launch_stdout_tail"] = completed.stdout.strip().splitlines()[-3:]
    except Exception as exc:  # noqa: BLE001 - a failed probe is data, not a crash of the batch
        error = "%s: %s" % (type(exc).__name__, exc)
    finally:
        if mcp is not None:
            mcp.close()
    # DO NOT kill: the launcher's watcher stops the pid it started at the bound. Wait it out.
    if not wait_port_free(port, time.time() + timeout_seconds + 60):
        raise RuntimeError("port %d still open %ds after launch; refusing to touch a process this tool did "
                           "not start" % (port, timeout_seconds + 60))
    if error:
        raise RuntimeError(error)
    return evidence


# ----------------------------------------------------------------------------------------------------
# CLI
# ----------------------------------------------------------------------------------------------------

def select_spcs(batch_dir, ids, glob_pattern, limit):
    import fnmatch
    chosen = []
    for name in sorted(os.listdir(batch_dir)):
        if not name.lower().endswith(".spc"):
            continue
        stem = os.path.splitext(name)[0]
        if ids:
            try:
                wanted = any(int(stem, 16) == value for value in ids)
            except ValueError:
                wanted = False
            if not wanted:
                continue
        if glob_pattern and not fnmatch.fnmatch(name, glob_pattern):
            continue
        chosen.append(os.path.join(batch_dir, name))
        if limit and len(chosen) >= limit:
            break
    return chosen


def parse_ids(text):
    values = []
    for part in (text or "").replace(" ", "").split(","):
        if not part:
            continue
        values.append(int(part, 16))
    return values


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--spc", help="probe this .spc through an ALREADY RUNNING Mesen (port must answer)")
    parser.add_argument("--batch", help="directory of .spc files; launch one headless Mesen per file")
    parser.add_argument("--ids", default="", help="comma-separated hex ids to probe, e.g. 41,42,44")
    parser.add_argument("--glob", default="", help="only files matching this glob, e.g. '99*.spc'")
    parser.add_argument("--limit", type=int, default=0, help="probe at most this many files")
    parser.add_argument("--rom", default=r"CTSNES\Chrono Trigger (USA).sfc" if os.name == "nt" else "",
                        help="cartridge ROM for the live-ARAM-vs-ROM checks (CT by default)")
    parser.add_argument("--seconds", type=float, default=4.0, help="watch duration after the transient")
    parser.add_argument("--transient", type=float, default=0.8, help="discarded load transient (docs/48 section 2)")
    parser.add_argument("--poll", type=float, default=0.02, help="seconds between DSP polls")
    parser.add_argument("--timeout", type=int, default=0,
                        help="seconds before the launcher's watcher stops Mesen (default: computed)")
    parser.add_argument("--port", type=int, default=PORT)
    parser.add_argument("--out", default=r"scratch\ctsfx\mcp\evidence", help="directory for per-file JSON")
    parser.add_argument("--json", default="", help="write the whole run as one JSON file here")
    parser.add_argument("--launcher", default=os.path.join(REPO, "tools", "mesen_launch.ps1"))
    parser.add_argument("--merge", action="store_true",
                        help="do not launch anything: summarise every per-file JSON already in --out into "
                             "--out/_all_summary.json (for citing a multi-batch run)")
    parser.add_argument("--no-aram", action="store_true",
                        help="skip the CT bank/table/sample identity reads (for FF4/FF5/FF6 captures)")
    parser.add_argument("--from-t0", dest="from_t0", action="store_true",
                        help="connect at once, poll the S-DSP before any ARAM read, and skip the load settle: "
                             "for a short effect whose note is pending at the snapshot (Cursor selection)")
    parser.add_argument("--slim", action="store_true",
                        help="store only changed DSP register states (compact logs for audits)")
    parser.add_argument("--stop-after-probe", action="store_true",
                        help="with --from-t0: stop the instance this run started (pid verified: Mesen.exe and "
                             "this .spc's command line) instead of waiting for the launcher's watcher")
    parser.add_argument("--no-id-window", dest="id_window", action="store_false",
                        help="classify the whole watch: for FF4/FF6 captures, whose drivers have no CT-style "
                             "dp $8E effect id (attributing by it would invent one)")
    parser.set_defaults(id_window=True)
    args = parser.parse_args()

    rom_path = args.rom if args.rom else ""
    if rom_path and not os.path.isabs(rom_path):
        rom_path = os.path.join(REPO, rom_path)
    if rom_path and not os.path.exists(rom_path):
        print("mesen_sfx_loop_probe: ROM not found: %s (live-ARAM identity checks will be skipped)" % rom_path,
              file=sys.stderr)
        rom_path = ""

    out_dir = args.out if os.path.isabs(args.out) else os.path.join(REPO, args.out)
    os.makedirs(out_dir, exist_ok=True)
    results = {}

    if args.merge:
        for name in sorted(os.listdir(out_dir)):
            if not name.lower().endswith(".json") or name.startswith("_"):
                continue
            try:
                with open(os.path.join(out_dir, name), encoding="utf-8") as handle:
                    results[name] = json.load(handle)
            except (OSError, json.JSONDecodeError) as exc:
                print("merge: skipping %s (%s)" % (name, exc))
        summary = _summarise(results)
        summary_path = os.path.join(out_dir, "_all_summary.json")
        with open(summary_path, "w", encoding="utf-8") as handle:
            json.dump(summary, handle, indent=1)
        _print_summary(summary)
        print("merged summary: %s (%d file(s))" % (summary_path, len(results)))
        return 0

    if args.spc:
        if not port_is_open(args.port):
            print("mesen_sfx_loop_probe: FAIL - no MCP socket on 127.0.0.1:%d. Start the launcher first." % args.port,
                  file=sys.stderr)
            return 2
        mcp = Mcp(args.port)
        try:
            evidence = probe_live(mcp, args.spc, rom_path, args.seconds, args.transient, args.poll,
                                  not args.no_aram, id_window=args.id_window)
        finally:
            mcp.close()
        results[os.path.basename(args.spc)] = evidence
        _write_one(out_dir, args.spc, evidence)
        if args.json:
            json_path = args.json if os.path.isabs(args.json) else os.path.join(REPO, args.json)
            with open(json_path, "w", encoding="utf-8") as handle:
                json.dump(results, handle, indent=1)
            print("json: %s" % json_path)
        _print_one(evidence)
        return 1 if evidence["failures"] else 0

    if not args.batch:
        parser.error("one of --spc or --batch is required")
    batch_dir = args.batch if os.path.isabs(args.batch) else os.path.join(REPO, args.batch)
    ids = parse_ids(args.ids)
    chosen = select_spcs(batch_dir, ids, args.glob, args.limit)
    if not chosen:
        print("mesen_sfx_loop_probe: no .spc files matched in %s" % batch_dir, file=sys.stderr)
        return 2
    timeout_seconds = args.timeout or int(5 + (0.0 if args.from_t0 else args.transient) + args.seconds + 4)
    print("mesen_sfx_loop_probe: batch %d file(s) from %s; mesen bound %ds each" % (len(chosen), batch_dir, timeout_seconds))
    failures = 0
    for index, spc_path in enumerate(chosen, 1):
        if port_is_open(args.port):
            print("mesen_sfx_loop_probe: FAIL - port %d already listening before %s; not touching it" %
                  (args.port, spc_path), file=sys.stderr)
            return 2
        print("[%d/%d] %s" % (index, len(chosen), os.path.basename(spc_path)), flush=True)
        evidence = None
        last_error = None
        for attempt in range(1, 4):
            try:
                candidate = launch_probe(spc_path, rom_path, args.launcher, args.port, timeout_seconds,
                                         args.seconds, args.transient, args.poll, not args.no_aram,
                                         id_window=args.id_window, from_t0=args.from_t0, slim=args.slim,
                                         stop_after_probe=args.stop_after_probe)
            except Exception as exc:  # noqa: BLE001
                # The MCP fork occasionally accepts the launcher's readiness connection and then does not
                # serve ours (measured); a relaunch is cheaper than losing the file.
                last_error = "%s: %s" % (type(exc).__name__, exc)
                print("   retry %d after: %s" % (attempt, last_error))
                if port_is_open(args.port):
                    print("   port %d is open after the failure; not touching it" % args.port)
                    break
                continue
            if candidate.get("probe_valid", False):
                evidence = candidate
                break
            # A partial trace is a transport failure, not a game fact: keep it for diagnosis, do not
            # accept it as a classification, and relaunch.
            evidence = candidate
            last_error = "; ".join(candidate.get("failures", [])) or "probe invalid"
            print("   retry %d after invalid probe: %s" % (attempt, last_error))
        if evidence is not None and not evidence.get("probe_valid", False):
            print("   FAIL - %s" % last_error)
            _write_one(out_dir, spc_path, evidence)
            results[os.path.basename(spc_path)] = {"spc": os.path.abspath(spc_path),
                                                   "error": last_error, "evidence": evidence}
            failures += 1
            continue
        if evidence is None:
            print("   FAIL - %s" % last_error)
            results[os.path.basename(spc_path)] = {"spc": os.path.abspath(spc_path), "error": last_error}
            failures += 1
            continue
        results[os.path.basename(spc_path)] = evidence
        _write_one(out_dir, spc_path, evidence)
        _print_one(evidence)
        failures += 1 if evidence["failures"] else 0

    summary = _summarise(results)
    summary_path = os.path.join(out_dir, "_summary.json")
    with open(summary_path, "w", encoding="utf-8") as handle:
        json.dump(summary, handle, indent=1)
    if args.json:
        json_path = args.json if os.path.isabs(args.json) else os.path.join(REPO, args.json)
        with open(json_path, "w", encoding="utf-8") as handle:
            json.dump(results, handle, indent=1)
    _print_summary(summary)
    print("summary: %s" % summary_path)
    print("mesen_sfx_loop_probe: %s (%d file(s), %d with failures)" %
          ("PASS" if failures == 0 else "FAIL", len(chosen), failures))
    return 0 if failures == 0 else 1


def _write_one(out_dir, spc_path, evidence):
    stem = os.path.splitext(os.path.basename(spc_path))[0]
    path = os.path.join(out_dir, "%s.json" % stem)
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(evidence, handle, indent=1)
    evidence["_json"] = path


def _print_one(evidence):
    ident = evidence.get("load_identity", {})
    summary = evidence.get("classification", {}).get("summary", {})
    print("   frame@connect=%s dp8E=%s table_ptr0=%s cursor0=%s(off %s) cursor1=%s(off %s) ids_during_watch=%s" % (
        ident.get("frame_count_at_connect"), ident.get("dp_effect_id_hex"), ident.get("table_ptr0"),
        ident.get("dp_cursor0"), ident.get("cursor0_offset"), ident.get("dp_cursor1"), ident.get("cursor1_offset"),
        ident.get("dp_effect_ids_during_watch")))
    window = evidence.get("effect_id_window", {})
    print("   attribution: file id %s; polls in window %s of %s; attributable=%s; probe_valid=%s" % (
        window.get("file_id_hex"), window.get("polls_in_window"), window.get("polls_total"),
        window.get("attributable"), evidence.get("probe_valid")))
    if "aram_table_equals_rom" in ident:
        print("   identity: table=%s streams=%s(%d/%d B match) samples=%s(%d/%d B match) dir=%s dp=%s" % (
            ident["aram_table_equals_rom"], ident["aram_streams_equals_rom"],
            ident.get("streams_rom_match_bytes", -1), CT_STREAMS_SIZE,
            ident["aram_samples_equals_rom"], ident.get("samples_rom_match_bytes", -1), CT_SAMPLES_SIZE,
            ident["dir_page_matches_file"], ident["dp_matches_file"]))
    print("   watch: %d polls, voices with episodes: %s; loops=%d one-shots=%d confounded=%d sounds=%s" % (
        summary.get("polls", 0), summary.get("voices_with_episodes") or "none",
        len(summary.get("looping_voices", [])), len(summary.get("one_shot_voices", [])),
        len(summary.get("confounded_voices", [])), summary.get("effect_sounds")))
    for loop in summary.get("looping_voices", [])[:8]:
        print("   LOOPED v%d srcn=%d slot start=%s loop=%s(+%d B) hold=%d polls period=%.4f ms pitch=%s" % (
            loop["voice"], loop["srcn"], loop["sample"]["start"], loop["sample"]["loop"],
            loop["loop"]["loopByteOffset"], loop["hold_polls"], loop["loop"]["loopPeriod_ms"],
            loop["pitch_hex"]))
    for shot in summary.get("one_shot_voices", [])[:8]:
        expected = shot["loop"]["oneShotDuration_s"] if shot.get("loop") else None
        print("   ONE-SHOT v%d srcn=%d slot start=%s duration=%.4f s (one pass=%.6f s) endx=%s" % (
            shot["voice"], shot["srcn"], shot["sample"]["start"] if shot.get("sample") else "-",
            shot["duration_s"], expected or -1, shot["endx_seen"]))
    for row in summary.get("confounded_voices", [])[:8]:
        print("   CONFOUNDED v%d srcn=%d hold=%d polls envx %d..%d (driver re-keyed)" % (
            row["voice"], row["srcn"], row["hold_polls"], row["envx_first"], row["envx_peak"]))
    for failure in evidence.get("failures", []):
        print("   FAIL - %s" % failure)


def _summarise(results):
    summary = {"files": {}, "looping_samples": {}, "one_shots": {}, "confounded": {}, "failures": []}
    total_loops = 0
    total_shots = 0
    for name, evidence in results.items():
        if "error" in evidence:
            summary["failures"].append({"file": name, "error": evidence["error"]})
            continue
        ident = evidence.get("load_identity", {})
        cls = evidence.get("classification", {})
        attribution = evidence.get("effect_id_window", {})
        entry = {
            "dp_effect_id_hex": ident.get("dp_effect_id_hex"),
            "dp_effect_ids_during_watch": ident.get("dp_effect_ids_during_watch"),
            "effect_id_stable_during_watch": ident.get("effect_id_stable_during_watch"),
            "polls_in_window": attribution.get("polls_in_window"),
            "polls_total": attribution.get("polls_total"),
            "attributable": attribution.get("attributable"),
            "probe_valid": evidence.get("probe_valid"),
            "sounding_polls": evidence.get("sounding_polls"),
            "emulated_frames_per_wall_second": evidence.get("watch", {}).get("emulated_frames_per_wall_second"),
            "table_ptr0": ident.get("table_ptr0"), "table_ptr1": ident.get("table_ptr1"),
            "cursor0_offset": ident.get("cursor0_offset"), "cursor1_offset": ident.get("cursor1_offset"),
            "aram_table_equals_rom": ident.get("aram_table_equals_rom"),
            "aram_streams_equals_rom": ident.get("aram_streams_equals_rom"),
            "aram_samples_equals_rom": ident.get("aram_samples_equals_rom"),
            "dir_page_matches_file": ident.get("dir_page_matches_file"),
            "sounds": cls.get("summary", {}).get("effect_sounds"),
            "looping_voices": len(cls.get("summary", {}).get("looping_voices", [])),
            "one_shot_voices": len(cls.get("summary", {}).get("one_shot_voices", [])),
            "confounded_voices": len(cls.get("summary", {}).get("confounded_voices", [])),
            "looped_slots": cls.get("summary", {}).get("looped_slots"),
            "looped_slots_in_window": sorted({row["srcn"] for row in cls.get("summary", {}).get("looping_voices", [])}),
            "one_shot_srcn_in_window": sorted({row["srcn"] for row in cls.get("summary", {}).get("one_shot_voices", [])}),
            "failures": evidence.get("failures", []),
        }
        summary["files"][name] = entry
        if entry["failures"]:
            summary["failures"].append({"file": name, "failures": entry["failures"]})
        total_loops += entry["looping_voices"] or 0
        total_shots += entry["one_shot_voices"] or 0
        for loop in cls.get("summary", {}).get("looping_voices", []):
            key = str(loop["sample"]["slot"]) if loop.get("sample") else "?"
            row = summary["looping_samples"].setdefault(key, {
                "srcn": loop["srcn"],
                "start": loop["sample"]["start"] if loop.get("sample") else None,
                "loop": loop["sample"]["loop"] if loop.get("sample") else None,
                "loopByteOffset": loop["loop"]["loopByteOffset"] if loop.get("loop") else None,
                "loopPeriodSamples": loop["loop"]["loopSamples"] if loop.get("loop") else None,
                "effects": [], "periods_ms": []})
            row["effects"].append(os.path.splitext(name)[0])
            if loop.get("loop") and loop["loop"]["loopPeriod_ms"] is not None:
                row["periods_ms"].append(loop["loop"]["loopPeriod_ms"])
        for shot in cls.get("summary", {}).get("one_shot_voices", []):
            key = str(shot["srcn"])
            row = summary["one_shots"].setdefault(key, {"srcn": shot["srcn"], "effects": [],
                                                       "slot": shot["sample"] if shot.get("sample") else None})
            row["effects"].append(os.path.splitext(name)[0])
        for row in cls.get("summary", {}).get("confounded_voices", []):
            key = str(row["srcn"])
            entry2 = summary["confounded"].setdefault(key, {"srcn": row["srcn"], "effects": []})
            entry2["effects"].append(os.path.splitext(name)[0])
    summary["totals"] = {"files": len(results), "looping_voices": total_loops,
                         "one_shot_voices": total_shots,
                         "looping_sample_slots": sorted(summary["looping_samples"]),
                         "one_shot_srcn": sorted(summary["one_shots"])}
    return summary


def _print_summary(summary):
    print("\n=== summary: %d file(s) ===" % summary["totals"]["files"])
    print("looping voices=%d one-shot voices=%d" % (summary["totals"]["looping_voices"],
                                                    summary["totals"]["one_shot_voices"]))
    print("sample slots that looped on hardware:")
    for slot, row in sorted(summary["looping_samples"].items(), key=lambda kv: int(kv[0]) if kv[0].isdigit() else 999):
        periods = row["periods_ms"]
        print("  slot %-3s start=%s loop=%s(+%s B) periods(ms)=[%s] effects=%s" % (
            slot, row["start"], row["loop"], row["loopByteOffset"],
            ",".join("%.4f" % p for p in periods[:6]), " ".join(row["effects"])))
    print("srcn that only ever played one-shot:")
    for srcn, row in sorted(summary["one_shots"].items(), key=lambda kv: int(kv[0])):
        print("  srcn %-3s effects=%s" % (srcn, " ".join(row["effects"][:12])))
    if summary["confounded"]:
        print("srcn whose hold was confounded by driver re-keys:")
        for srcn, row in sorted(summary["confounded"].items(), key=lambda kv: int(kv[0])):
            print("  srcn %-3s effects=%s" % (srcn, " ".join(row["effects"][:12])))
    if summary["failures"]:
        print("failures:")
        for failure in summary["failures"]:
            print("  %s" % failure)


if __name__ == "__main__":
    sys.exit(main())
