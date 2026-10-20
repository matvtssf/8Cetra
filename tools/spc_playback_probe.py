#!/usr/bin/env python3
"""spc_playback_probe.py - watch a real S-DSP play a .spc 8Cetra wrote.

WHY THIS EXISTS. docs/48 records that Mesen 2's MCP build loads a `.spc` snapshot directly, so an exported
file can be checked against an emulator instead of only against our own decoder. That is the difference
between "the file re-decodes" and "the file plays".

THE TWO RULES FROM docs/48 THAT SHAPE THIS TOOL, both measured there and not optional:
  * ONE socket for the whole session; newline-delimited JSON; decimal addresses only; never call `load_rom`
    (it wedges the fork);
  * LOADING A `.spc` RESTORES THE APU BUT LEAVES THE SNES CPU RUNNING, and the game may re-upload its own
    song over ARAM at any frame (docs/48 section 2b measured a song replaced 25 s in). So the file's own
    directory and sample payloads are compared IMMEDIATELY at connect, when the restore is still what ARAM
    holds; the later voice watch is evidence about the running driver, not about ARAM identity. The probe
    says which of the two it measured and never presents a CPU re-upload as a file defect.

USAGE
    pwsh -File tools\\mesen_launch.ps1 -Rom "<exported.spc>" -TimeoutSeconds 60 -NoAudio
    python tools\\spc_playback_probe.py --spc "<exported.spc>" --slots 64-79 --seconds 5

`--slots` (optional) names the S-DSP directory slots the export wrote; a sounding voice on one of them is
the strongest in-emulator evidence that the converted samples are being played. Exit codes: 0 = played,
1 = a check failed, 2 = the probe could not run (no socket / unreadable file).
"""

import argparse
import json
import socket
import struct
import sys
import time

PORT = 12345
MEMORY_TYPE_SPC_RAM = 21
MEMORY_TYPE_SPC_DSP_REGISTERS = 23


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

    def read(self, memory_type, address, size):
        response = self.call("read_memory", address=address, size=size, memory_type=memory_type)
        payload = response.get("result", {})
        if isinstance(payload, dict):
            return payload.get("data") or []
        return payload or []

    def read_aram(self):
        aram = bytearray()
        for base in range(0, 0x10000, 256):  # the server clamps size to 256 per request
            chunk = self.read(MEMORY_TYPE_SPC_RAM, base, 256)
            if not chunk:
                raise RuntimeError("ARAM read returned nothing at 0x%04X" % base)
            aram.extend(bytes(chunk))
        if len(aram) != 0x10000:
            raise RuntimeError("ARAM read is %d bytes, wanted 65536" % len(aram))
        return bytes(aram)

    def dsp(self):
        registers = self.read(MEMORY_TYPE_SPC_DSP_REGISTERS, 0, 128)
        if len(registers) != 128:
            raise RuntimeError("DSP register read is %d bytes, wanted 128" % len(registers))
        return bytes(registers)


def read_spc(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if len(data) < 0x10180 or data[:0x21] != b"SNES-SPC700 Sound File Data v0.30":
        raise RuntimeError("%s is not an SPC snapshot (need the 0x100+0x10000+0x80 layout)" % path)
    return data[0x100:0x10100], data[0x10100:0x10180]


def sample_payloads(aram, dsp):
    """(slot, start, loop) for every directory entry that addresses sample data.

    The directory entry is the S-DSP's 4-byte record: start address, loop address. A zero start means the
    slot is unused/unloaded, which is what the PS1 -> SNES transcode leaves for every sample the song does
    not use. The directory page is `$5D << 8` (docs/24, docs/48)."""
    directory = dsp[0x5D] << 8
    entries = []
    for slot in range(256):
        offset = directory + slot * 4
        if offset + 4 > len(aram):
            break
        start = struct.unpack_from("<H", aram, offset)[0]
        loop = struct.unpack_from("<H", aram, offset + 2)[0]
        if start != 0:
            entries.append((slot, start, loop))
    return entries


def parse_slot_range(text):
    slots = set()
    for part in text.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            lo, hi = part.split("-", 1)
            slots.update(range(int(lo, 0), int(hi, 0) + 1))
        else:
            slots.add(int(part, 0))
    return slots


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--spc", required=True, help="the .spc file to verify (written by 8Cetra)")
    parser.add_argument("--port", type=int, default=PORT)
    parser.add_argument("--seconds", type=float, default=6.0, help="how long to watch the S-DSP")
    parser.add_argument("--transient", type=float, default=1.5,
                        help="seconds of load transient to discard before judging voices (docs/48 §2)")
    parser.add_argument("--slots", default="",
                        help="the directory slots the export wrote, e.g. 64-79; a sounding voice on one of "
                             "them is direct evidence the converted samples play")
    args = parser.parse_args()

    try:
        file_aram, file_dsp = read_spc(args.spc)
    except (OSError, RuntimeError) as error:
        print("spc probe: FAIL - %s" % error)
        return 2

    try:
        mcp = Mcp(args.port)
    except OSError as error:
        print("spc probe: FAIL - no MCP socket on 127.0.0.1:%d (%s). Start tools/mesen_launch.ps1 first." %
              (args.port, error))
        return 2

    failures = []
    try:
        # ---- LOAD INTEGRITY, READ AS EARLY AS POSSIBLE ------------------------------------------------
        #
        # The APU restore must be read BEFORE the still-running SNES CPU has time to replace the song
        # (docs/48 section 2b measured a replacement 25 s in, and the transient at ~1 s). A full 64 KiB
        # ARAM read is 256 round trips, which is itself enough time to lose that window, so the identity
        # check reads only what proves the file loaded: the S-DSP directory page, and the 16-byte starts of
        # the slots the export wrote.
        entries = sample_payloads(file_aram, file_dsp)
        expected_slots = parse_slot_range(args.slots) if args.slots else set()
        directory = file_dsp[0x5D] << 8
        file_dir = file_aram[directory:directory + 1024]
        live_dir = bytearray()
        for at in range(0, 1024, 256):
            for _attempt in range(40):
                chunk = mcp.read(MEMORY_TYPE_SPC_RAM, directory + at, 256)
                if chunk:
                    live_dir.extend(bytes(chunk))
                    break
                time.sleep(0.05)
            else:
                break
        dir_diff = 0
        if len(live_dir) == len(file_dir):
            dir_diff = sum(1 for a, b in zip(live_dir, file_dir) if a != b)
        else:
            dir_diff = len(file_dir)
        payload_checked = 0
        payload_matching = 0
        for slot, start, _loop in entries:
            if expected_slots and slot not in expected_slots:
                continue
            chunk = mcp.read(MEMORY_TYPE_SPC_RAM, start, 16)
            if not chunk:
                continue
            payload_checked += 1
            if bytes(chunk) == file_aram[start:start + 16]:
                payload_matching += 1
        print("spc probe: load integrity: directory %s (%d byte(s) differ); %d of %d written sample start(s) "
              "match the file" % ("MATCHES" if dir_diff == 0 else "differs", dir_diff, payload_matching,
                                  payload_checked))
        # THE FILE'S OWN DIRECTORY MUST BE WHAT THE RESTORE LOADED. If it is not, either the CPU re-uploaded
        # before this probe connected (docs/48 §2b) or the file's directory is wrong - and a wrong directory
        # is the defect this probe exists to catch, so the difference is reported rather than excused.
        if dir_diff != 0:
            failures.append("the live directory is not the file's (%d byte(s) differ) - either the emulated "
                            "game replaced the song before this probe connected, or the exported directory "
                            "is wrong" % dir_diff)
        if payload_checked > 0 and payload_matching != payload_checked:
            failures.append("%d of %d written sample start(s) in live ARAM do not match the file" %
                            (payload_checked - payload_matching, payload_checked))

        # ---- THE VOICE WATCH: after the load transient, does the driver sound voices? ------------------
        time.sleep(args.transient)
        observed_srcn = set()
        best_sounding = 0
        samples = 0
        first_frames = mcp.state().get("frame_count")
        last_frames = first_frames
        end = time.time() + args.seconds
        while time.time() < end:
            dsp = mcp.dsp()
            envx = [dsp[voice * 0x10 + 8] for voice in range(8)]
            sounding = sum(1 for level in envx if level != 0)
            best_sounding = max(best_sounding, sounding)
            for voice in range(8):
                if envx[voice] != 0:
                    observed_srcn.add(dsp[voice * 0x10 + 4])
            last_frames = mcp.state().get("frame_count", last_frames)
            samples += 1
            time.sleep(0.05)

        if first_frames is None or last_frames is None or last_frames <= first_frames:
            failures.append("the emulated frame counter did not advance (%s -> %s)" %
                            (first_frames, last_frames))
        if best_sounding == 0:
            failures.append("no voice ever sounded after the load transient - the file is silent")
        if mcp.dsp()[0x0C] == 0:  # MVOL
            failures.append("the DSP main volume is zero")
        used_ours = sorted(observed_srcn & expected_slots) if expected_slots else []
        print("spc probe: frames %s -> %s over %d sample(s); voices sounding peak=%d; SRCN seen=%s" %
              (first_frames, last_frames, samples, best_sounding, sorted(observed_srcn)))
        if expected_slots:
            print("spc probe: exported slots %s; sounding voices that used them: %s" %
                  (sorted(expected_slots), used_ours if used_ours else "none"))
            if not used_ours:
                failures.append("no sounding voice used one of the exported slots (%s); the driver played "
                                "from %s" % (sorted(expected_slots), sorted(observed_srcn)))
    finally:
        mcp.close()

    if failures:
        for failure in failures:
            print("spc probe: FAIL - %s" % failure)
        return 1
    print("spc probe: PASS - the file loaded and the driver is sounding it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
