#!/usr/bin/env python3
"""ct_spc_corpus_probe.py - run every Chrono Trigger .spc through headless Mesen and record what the real
S-DSP does: the loaded slots, the SRCN every sounding voice uses, and whether any loaded sample's BRR bytes
CHANGE while the song plays (the CT driver's "PWM" mode updates sample data in ARAM in real time).

WHY EACH FILE GETS ITS OWN MESEN. Mesen 2's MCP fork loads a `.spc` from the command line, and its `load_rom`
RPC is forbidden (it wedges the fork, docs/47). So the corpus is a sequence of short headless instances; the
launcher bounds each one and a watcher stops it. One socket per instance, newline JSON, decimal addresses.

WHAT A RECORD IS (one JSON line per file):
    file, dir_page, echo_page, dir_matches
    chain: {slot, start, loop, length, endHeader}       -- the packed chain the import reads
    used_srcn: {voice: {srcn: polls}}                    -- what the voices actually played
    kon_edges: [[frame, voice, srcn, pitch], ...]        -- first N key-ons
    sample_changes: {slot: {firstOffset, bytesChanged, snapshots}}  -- non-empty => ARAM sample was REWRITTEN
    outside_chain_srcn: [srcn, ...]                      -- a voice played a slot the chain rule drops
    main_volume, frames

The sample-change check is the PWM detector: it compares each loaded sample's live ARAM bytes against the
file's bytes at the first read, then re-reads them; the CT PWM mode rewrites a short BRR waveform in ARAM
(the driver's own sample) while the voice loops it, so its bytes move while the song plays. Songs that only
play ordinary samples report no changes.

USAGE
    python tools/ct_spc_corpus_probe.py                 # whole CTSNES/, appends to scratch/ct/mesen_corpus.jsonl
    python tools/ct_spc_corpus_probe.py --limit 4       # a quick taste
    python tools/ct_spc_corpus_probe.py --report        # print the summary from the existing JSONL
"""
import argparse
import glob
import importlib.util
import json
import os
import socket
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
CT_DIR = os.path.join(REPO, "CTSNES")
OUT = os.path.join(REPO, "scratch", "ct", "mesen_corpus.jsonl")
LAUNCH = os.path.join(HERE, "mesen_launch.ps1")
PORT = 12345


def load_probe_module():
    path = os.path.join(HERE, "spc_playback_probe.py")
    spec = importlib.util.spec_from_file_location("spc_playback_probe", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


probe = load_probe_module()


def port_free(port=PORT):
    tester = socket.socket()
    try:
        tester.settimeout(0.3)
        tester.connect(("127.0.0.1", port))
        return False
    except OSError:
        return True
    finally:
        tester.close()


def wait_port_free(port=PORT, timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if port_free(port):
            return True
        time.sleep(0.3)
    return False


def walk_brr(aram, start, limit=0x2000):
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


def chain_slots(aram, dsp):
    directory = dsp[0x5D] << 8
    echo = dsp[0x6D] << 8
    walked = []
    for slot in range(256):
        at = directory + slot * 4
        if at + 4 > len(aram):
            break
        start = struct.unpack_from("<H", aram, at)[0]
        loop = struct.unpack_from("<H", aram, at + 2)[0]
        if start in (0, 0xFFFF):
            continue
        length, end_header = walk_brr(aram, start)
        if length == 0:
            continue
        if echo >= 0x200 and start + length > echo:
            continue
        walked.append({"slot": slot, "start": start, "loop": loop, "length": length,
                       "endHeader": end_header})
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
    return [deduped[i] for i in best]


def read_regions(mcp, ranges):
    out = {}
    for start, size in ranges:
        data = bytearray()
        at = 0
        while at < size:
            want = min(256, size - at)
            chunk = mcp.read(probe.MEMORY_TYPE_SPC_RAM, start + at, want)
            if not chunk:
                return None
            data.extend(bytes(chunk))
            at += want
        out[(start, size)] = bytes(data)
    return out


def read_dsp(mcp):
    for _attempt in range(10):
        registers = mcp.read(probe.MEMORY_TYPE_SPC_DSP_REGISTERS, 0, 128)
        if len(registers) == 128:
            return bytes(registers)
        time.sleep(0.02)
    return b""


def probe_one(path, timeout_seconds, transient, watch, sample_snapshots=12):
    full = os.path.abspath(path)
    started = subprocess.run(
        ["pwsh", "-NoProfile", "-File", LAUNCH, "-Rom", full, "-TimeoutSeconds", str(timeout_seconds),
         "-NoAudio"],
        capture_output=True, text=True, timeout=timeout_seconds + 60)
    if started.returncode != 0 or "MESEN_READY" not in started.stdout:
        return {"file": os.path.basename(path), "error": "mesen_launch failed",
                "tail": (started.stdout + started.stderr).strip().splitlines()[-4:]}
    record = {"file": os.path.basename(path)}
    mcp = None
    try:
        try:
            mcp = probe.Mcp(PORT, timeout=10.0)
        except OSError as error:
            record["error"] = "no socket: %s" % error
            return record
        # The file's own ARAM/DSP for comparison (read independently of the emulator).
        file_aram, file_dsp = probe.read_spc(full)
        slots = chain_slots(file_aram, file_dsp)
        record["dir_page"] = file_dsp[0x5D] << 8
        record["echo_page"] = file_dsp[0x6D] << 8
        record["chain"] = slots

        live_dir = bytearray()
        for at in range(0, 1024, 256):
            chunk = mcp.read(probe.MEMORY_TYPE_SPC_RAM, record["dir_page"] + at, 256)
            if chunk:
                live_dir.extend(bytes(chunk))
        record["dir_matches"] = (len(live_dir) == 1024 and
                                 bytes(live_dir) == file_aram[record["dir_page"]:record["dir_page"] + 1024])

        # THE DIRTY-FROM-THE-START ONE-SHOTS ARE POSSIBLE: wait for the song to begin before the baseline.
        time.sleep(transient)
        ranges = [(slot["start"], min(slot["length"], 512)) for slot in slots]
        baseline = read_regions(mcp, ranges) if ranges else {}
        if baseline is None:
            record["error"] = "sample baseline read failed"
            return record
        changes = {}
        snapshots = {}
        used = {voice: {} for voice in range(8)}
        kon_edges = []
        last_kon = 0
        frames0 = mcp.state().get("frame_count")
        deadline = time.time() + watch
        last_frame = frames0
        reset = False
        while time.time() < deadline:
            dsp = read_dsp(mcp)
            if len(dsp) != 128:
                continue
            frames = mcp.state().get("frame_count")
            # A RESET ENDS THE MEASUREMENT. Headless Mesen runs the SPC player fast-forwarded, and the
            # player reloads/resets the snapshot when the song ends; after that ARAM is a fresh transfer, so
            # its bytes no longer say anything about the playing song. The corpus taste run proved the point:
            # 101 Presentiment showed 12,305 "changed" bytes only after frame_count went 1439 -> 44, and the
            # "changes" were the post-reset reload, not a real-time sample rewrite. Stop before comparing.
            if last_frame is not None and frames is not None and frames < last_frame:
                reset = True
                record["reset_frame"] = frames
                break
            last_frame = frames
            sounded = [voice for voice in range(8) if dsp[voice * 0x10 + 8] != 0]
            for voice in sounded:
                srcn = dsp[voice * 0x10 + 4]
                used[voice][srcn] = used[voice].get(srcn, 0) + 1
            kon = dsp[0x4C]
            for voice in range(8):
                if (kon >> voice) & 1 and not ((last_kon >> voice) & 1):
                    kon_edges.append([frames, voice, dsp[voice * 0x10 + 4],
                                      dsp[voice * 0x10 + 2] | (dsp[voice * 0x10 + 3] << 8)])
            last_kon = kon
            now = read_regions(mcp, ranges)
            if now is None:
                continue
            frames_after = mcp.state().get("frame_count")
            if frames_after is not None and frames is not None and frames_after < frames:
                reset = True
                record["reset_frame"] = frames_after
                break
            for (start, size), data in now.items():
                base = baseline.get((start, size))
                if base is None or not sounded:
                    continue      # a write with no voice sounding is a load, not a real-time sample rewrite
                differing = sum(1 for a, b in zip(data, base) if a != b)
                if differing == 0:
                    continue
                slot = next((s["slot"] for s in slots if s["start"] == start), None)
                entry = changes.setdefault(slot, {"firstOffset": None, "bytesChanged": 0, "reads": 0})
                entry["reads"] += 1
                entry["bytesChanged"] = max(entry["bytesChanged"], differing)
                if entry["firstOffset"] is None:
                    entry["firstOffset"] = next(i for i, (a, b) in enumerate(zip(data, base)) if a != b)
                shots = snapshots.setdefault(slot, [])
                if len(shots) < sample_snapshots:
                    shots.append(list(data[:256]))
            time.sleep(0.03)
        record["reset"] = reset
        frames1 = mcp.state().get("frame_count")
        chain_slots_set = {slot["slot"] for slot in slots}
        outside = sorted({srcn for counts in used.values() for srcn in counts
                          if srcn not in chain_slots_set})
        record.update({
            "used_srcn": {str(v): used[v] for v in range(8)},
            "outside_chain_srcn": outside,
            "kon_edges": kon_edges[:24],
            "sample_changes": {str(k): v for k, v in changes.items()},
            "pwm_snapshots": {str(k): v for k, v in snapshots.items()},
            "main_volume": None if len(dsp) != 128 else dsp[0x0C],
            "frames": [frames0, frames1],
        })
        return record
    except Exception as error:  # keep the corpus run going: one snapshot is not worth the batch
        record["error"] = "%s: %s" % (type(error).__name__, error)
        return record
    finally:
        if mcp is not None:
            mcp.close()


def report(path):
    if not os.path.exists(path):
        print("no corpus records at %s" % path)
        return 2
    records = [json.loads(line) for line in open(path, encoding="utf-8") if line.strip()]
    pwm = [r for r in records if r.get("sample_changes")]
    outside = [r for r in records if r.get("outside_chain_srcn")]
    print("corpus: %d record(s), %d with sample bytes changed while playing (PWM candidates), "
          "%d playing a SRCN the chain rule drops" % (len(records), len(pwm), len(outside)))
    for record in pwm:
        slots = ", ".join(sorted(record["sample_changes"], key=lambda s: int(s)))
        print("  PWM? %-34s changed slot(s) %s" % (record["file"], slots))
    for record in outside:
        print("  OUTSIDE-CHAIN %-28s SRCN %s" % (record["file"], record["outside_chain_srcn"]))
    errors = [r for r in records if r.get("error")]
    for record in errors:
        print("  ERROR %-30s %s" % (record["file"], record["error"]))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dir", default=CT_DIR)
    parser.add_argument("--out", default=OUT)
    parser.add_argument("--timeout-seconds", type=int, default=11)
    parser.add_argument("--transient", type=float, default=0.3)
    parser.add_argument("--watch", type=float, default=1.5)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--report", action="store_true")
    parser.add_argument("--resume", action="store_true")
    args = parser.parse_args()
    if args.report:
        return report(args.out)
    files = sorted(glob.glob(os.path.join(args.dir, "*.spc")))
    if args.limit:
        files = files[:args.limit]
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    done = set()
    if args.resume and os.path.exists(args.out):
        for line in open(args.out, encoding="utf-8"):
            try:
                done.add(json.loads(line)["file"])
            except (ValueError, KeyError):
                pass
    with open(args.out, "a", encoding="utf-8") as out:
        for index, path in enumerate(files):
            name = os.path.basename(path)
            if name in done:
                continue
            if not wait_port_free():
                print("port %d never freed before %s; stopping" % (PORT, name))
                return 1
            record = probe_one(path, args.timeout_seconds, args.transient, args.watch)
            out.write(json.dumps(record) + "\n")
            out.flush()
            mark = ""
            if record.get("sample_changes"):
                mark = " PWM!"
            elif record.get("outside_chain_srcn"):
                mark = " OUTSIDE"
            elif record.get("error"):
                mark = " ERROR " + record["error"][:60]
            print("[%3d/%3d] %-34s%s" % (index + 1, len(files), name, mark))
    return 0


if __name__ == "__main__":
    sys.exit(main())
