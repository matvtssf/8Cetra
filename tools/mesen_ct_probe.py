#!/usr/bin/env python3
"""mesen_ct_probe - read the S-DSP of a headless Mesen 2 playing a Chrono Trigger .spc.

WHAT IT ANSWERS, and why it is not the same question `tools/spc_playback_probe.py` asks. That probe verifies
a file WE wrote (does the directory we emitted load and sound?). This one verifies our IMPORT's reading of a
file WE DID NOT write: the user's report (2026-10-19) is that the imported samples "aren't looping correctly
or assigning correctly to imported music", so the emulator is used as the ORACLE for

  1. the DIR page and every slot's (start, loop) pair -- the loop points the import claims to use;
  2. which SRCN each sounding voice actually plays, over time -- the program -> sample assignment;
  3. the sample payload bytes in live ARAM versus the file (load integrity).

It prints the facts, in the same shape the import side can be compared against:
  * `dir:` one line per used slot: slot start loop loop_offset length brr_end_loop
  * `voice:` the SRCN values each of the 8 voices played while sounding, with a count
  * `kon:`  a timeline of key-on edges (frame, voice, srcn, pitch)
  * `payload:` how many used slots' payloads in live ARAM match the file

The song's own decoded program timeline (what the import believes) is printed by the app/`ff6_spc_dump`, so
the comparison is: the `voice:`/`kon:` SRCN stream here versus the ProgramChange operands there.

USAGE
    pwsh -File tools\\mesen_launch.ps1 -Rom "CTSNES\\102 Chrono Trigger.spc" -TimeoutSeconds 90 -NoAudio
    python tools\\mesen_ct_probe.py --spc "CTSNES\\102 Chrono Trigger.spc" --seconds 10 --json out.json
"""
import argparse
import importlib.util
import json
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
PORT = 12345


def load_probe_module():
    path = os.path.join(HERE, "spc_playback_probe.py")
    spec = importlib.util.spec_from_file_location("spc_playback_probe", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


probe = load_probe_module()


def walk_brr(aram, start, limit=0x2000):
    """Length of the BRR stream at `start`, in bytes (9-byte blocks to the END block)."""
    cursor = start
    blocks = 0
    last = 0
    while cursor + 9 <= len(aram) and blocks < limit:
        last = aram[cursor]
        cursor += 9
        blocks += 1
        if last & 1:
            break
    return blocks * 9, last


def file_slots(aram, dsp):
    """The song's LOADED SAMPLES: slot -> facts, using the same chain rule the import uses.

    THE DIRECTORY PAGE IS NOT ZEROED PAST THE SLOTS A SONG LOADS (docs/snes_brr_bank.h measured 210 of 256
    entries walking "successfully" on FF5). An unfiltered walk of CT 102 lists 123 entries, most of them
    tuning/ADSR table words and idle-page bytes; the import's extractor keeps the longest PACKED CHAIN, and
    this probe must compare like with like or every claim about assignment is against a different set.
    """
    directory = dsp[0x5D] << 8
    echo = dsp[0x6D] << 8
    walked = []
    for slot in range(256):
        at = directory + slot * 4
        if at + 4 > len(aram):
            break
        start, loop = struct.unpack_from("<H", aram, at)[0], struct.unpack_from("<H", aram, at + 2)[0]
        if start in (0, 0xFFFF):
            continue
        length, end_header = walk_brr(aram, start)
        if length == 0:
            continue
        if echo >= 0x200 and start + length > echo:
            continue
        walked.append({"slot": slot, "start": start, "loop": loop, "length": length,
                       "endHeader": end_header})
    if not walked:
        return {}
    # The packed chain: gap <= 64 bytes between one sample's end and the next start, >= 3 records.
    walked.sort(key=lambda s: s["start"])
    deduped = []
    for entry in walked:
        if not deduped or deduped[-1]["start"] != entry["start"]:
            deduped.append(entry)
    best = []
    for i in range(len(deduped)):
        chain = [i]
        end = deduped[i]["start"] + deduped[i]["length"]
        for j in range(i + 1, len(deduped)):
            if deduped[j]["start"] < end:
                continue
            if deduped[j]["start"] - end > 64:
                break
            chain.append(j)
            end = deduped[j]["start"] + deduped[j]["length"]
        if len(chain) > len(best):
            best = chain
    if len(best) < 3:
        return {}
    return {deduped[i]["slot"]: {k: deduped[i][k] for k in ("start", "loop", "length", "endHeader")}
            for i in best}


def read_dsp(mcp):
    """The 128 S-DSP registers, retried: a busy server sometimes answers a short/empty read, and an index
    error in the middle of a voice watch must not abort the measurement."""
    for _attempt in range(10):
        registers = mcp.read(probe.MEMORY_TYPE_SPC_DSP_REGISTERS, 0, 128)
        if len(registers) == 128:
            return bytes(registers)
        time.sleep(0.02)
    raise RuntimeError("DSP register read never returned 128 bytes")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--spc", required=True)
    parser.add_argument("--port", type=int, default=PORT)
    parser.add_argument("--seconds", type=float, default=8.0)
    parser.add_argument("--transient", type=float, default=1.5)
    parser.add_argument("--json")
    args = parser.parse_args()

    try:
        file_aram, file_dsp = probe.read_spc(args.spc)
    except (OSError, RuntimeError) as error:
        print("ct probe: FAIL - %s" % error)
        return 2
    slots = file_slots(file_aram, file_dsp)
    directory = file_dsp[0x5D] << 8
    echo = file_dsp[0x6D] << 8
    print("ct probe: file %s: DIR=$%04X ESA=$%04X, %d used slot(s)" %
          (os.path.basename(args.spc), directory, echo, len(slots)))
    for slot in sorted(slots):
        s = slots[slot]
        loop_offset = s["loop"] - s["start"] if s["start"] <= s["loop"] < s["start"] + s["length"] else None
        print("dir: slot=%3d start=%04X loop=%04X loopOffset=%s length=%d end=%02X brrLoop=%s" %
              (slot, s["start"], s["loop"], ("%d" % loop_offset) if loop_offset is not None else "none",
               s["length"], s["endHeader"], "1" if s["endHeader"] & 2 else "0"))

    try:
        mcp = probe.Mcp(args.port)
    except OSError as error:
        print("ct probe: FAIL - no MCP socket on 127.0.0.1:%d (%s). Start tools/mesen_launch.ps1 first." %
              (args.port, error))
        return 2

    failures = []
    observed = {voice: {} for voice in range(8)}   # voice -> {srcn: count}
    kon_edges = []
    per_voice_pitch = {voice: [] for voice in range(8)}
    try:
        # ---- 1. THE LOADED DIRECTORY, read as early as possible (the CPU may re-upload later) ----------
        live_dir = bytearray()
        for at in range(0, 1024, 256):
            for _attempt in range(40):
                chunk = mcp.read(probe.MEMORY_TYPE_SPC_RAM, directory + at, 256)
                if chunk:
                    live_dir.extend(bytes(chunk))
                    break
                time.sleep(0.05)
        same_dir = len(live_dir) == 1024 and bytes(live_dir) == file_aram[directory:directory + 1024]
        print("dir-live: %s (%d of 1024 byte(s) differ)" %
              ("MATCHES the file" if same_dir else "differs",
               sum(1 for a, b in zip(live_dir, file_aram[directory:directory + 1024]) if a != b)
               if len(live_dir) == 1024 else 1024))
        if not same_dir:
            failures.append("live DIR page is not the file's (CPU re-upload or a wrong file directory)")

        # ---- 2. LIVE PAYLOADS: every used slot's first blocks, for load integrity ----------------------
        matching = 0
        checked = 0
        live_payload_bytes = {}
        for slot in sorted(slots):
            s = slots[slot]
            want = 90 if s["length"] > 90 else s["length"]
            chunk = mcp.read(probe.MEMORY_TYPE_SPC_RAM, s["start"], want)
            if not chunk:
                continue
            checked += 1
            live_payload_bytes[slot] = bytes(chunk)
            if bytes(chunk) == file_aram[s["start"]:s["start"] + want]:
                matching += 1
        print("payload: %d of %d used slot(s)' first 90 byte(s) match the file" % (matching, checked))

        # ---- 3. THE VOICE WATCH: SRCN per sounding voice, key-on edges, pitch ---------------------------
        time.sleep(args.transient)
        frames0 = mcp.state().get("frame_count")
        last_kon = 0
        polls = 0
        end = time.time() + args.seconds
        while time.time() < end:
            dsp = read_dsp(mcp)
            frames = mcp.state().get("frame_count")
            envx = [dsp[voice * 0x10 + 8] for voice in range(8)]
            srcn = [dsp[voice * 0x10 + 4] for voice in range(8)]
            pitch = [dsp[voice * 0x10 + 2] | (dsp[voice * 0x10 + 3] << 8) for voice in range(8)]
            for voice in range(8):
                if envx[voice] != 0:
                    observed[voice][srcn[voice]] = observed[voice].get(srcn[voice], 0) + 1
                    per_voice_pitch[voice].append(pitch[voice])
            kon = dsp[0x4C]
            for voice in range(8):
                if (kon >> voice) & 1 and not ((last_kon >> voice) & 1):
                    kon_edges.append([frames, voice, srcn[voice], pitch[voice]])
            last_kon = kon
            polls += 1
            time.sleep(0.02)
        frames1 = mcp.state().get("frame_count")
        if frames0 is None or frames1 is None or frames1 <= frames0:
            failures.append("the emulated frame counter did not advance (%s -> %s)" % (frames0, frames1))

        print("frames: %s -> %s over %d poll(s)" % (frames0, frames1, polls))
        for voice in range(8):
            counts = observed[voice]
            if not counts:
                print("voice: v%d never sounded" % voice)
                continue
            top = sorted(counts.items(), key=lambda kv: -kv[1])
            pitches = per_voice_pitch[voice]
            print("voice: v%d SRCN %s (pitch %s..%s)" %
                  (voice, ", ".join("%d x%d" % (k, v) for k, v in top[:6]),
                   min(pitches) if pitches else "-", max(pitches) if pitches else "-"))
        print("kon: %d key-on edge(s)" % len(kon_edges))
        for edge in kon_edges[:24]:
            print("kon: frame=%s v%d srcn=%d pitch=%d" % (edge[0], edge[1], edge[2], edge[3]))
        if not any(observed.values()):
            failures.append("no voice sounded after the load transient")
        if dsp[0x0C] == 0:
            failures.append("DSP main volume is zero")

        if args.json:
            with open(args.json, "w", encoding="utf-8") as fh:
                json.dump({"file": args.spc, "directory": directory, "echo": echo,
                           "slots": {str(k): v for k, v in slots.items()},
                           "dir_matches": same_dir, "payload_matching": matching,
                           "payload_checked": checked, "frames": [frames0, frames1],
                           "voice_srcn": {str(v): observed[v] for v in range(8)},
                           "kon_edges": kon_edges,
                           "main_volume": dsp[0x0C]},
                          fh, indent=1)
            print("json: %s" % args.json)
    finally:
        mcp.close()

    if failures:
        for failure in failures:
            print("ct probe: FAIL - %s" % failure)
        return 1
    print("ct probe: PASS - the snapshot loaded and the driver is sounding it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
