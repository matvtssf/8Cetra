#!/usr/bin/env python3
"""capture_streamed_sample.py - does the game's SPC700 driver rewrite SAMPLE PAYLOAD bytes in ARAM at
runtime, and if so, what exactly does it write on every emulated frame?

WHAT THIS IS FOR
    A `.spc` snapshot restores the APU state and then the SPC700 keeps running the game's unmodified
    driver (docs/48 section 2), so a headless Mesen is a hardware oracle for the cartridge's playback.
    The open question this tool answers: the S-DSP sample directory (DIR page) maps 128 sample slots to
    BRR payloads in ARAM; does the driver REWRITE the bytes of any of those payloads while the song
    plays - the way Chrono Trigger's driver animates the resident PWM pulse (docs/94 section 6) - or is
    every music sample byte-static for the whole song?

    The measurement is per fixture, per DIR slot:
      * which slots exist (start/loop from the live DIR page, span = 9-byte BRR blocks walked to the
        END flag, capped at 0x400 blocks; entries whose start is 0/0xFFFF are empty by definition);
      * the full payload bytes of EVERY listed slot on every observed emulated frame, hashed, with the
        exact bytes kept for every distinct state;
      * every ~30 frames the WHOLE 64 KiB ARAM, diffed against the previous full image, so a write
        outside any DIR payload (driver tables, sequence data, echo ring) cannot hide;
      * all 8 voices per frame (SRCN, ENVX, PITCH, VOLL/VOLR), so a changed slot can be tied to the
        voice that was playing it;
      * a verdict per slot: "static" (payload never changed in the window) or "animated" (it did, with
        the frame-stamped change list, the distinct states, the byte ranges that changed and the
        measured update interval). Silence is data: a static slot is reported as static, never dressed
        up as animation.

TWO MODES, AND WHY (measured, 2026-10-20)
    `survey` (default): one complete state sample per observed emulated frame - DSP register file, DIR
    page, and the union of every DIR-listed payload span - plus a full-ARAM sweep every N frames.
    `focus` (`--focus-from survey.json`): a second, deterministic replay of the SAME window (the .spc
    restores the APU and the SPC700 runs the same code from the same state, so a replay reproduces the
    song) that reads ONLY the slots the survey found changing, every frame. That is how the exact
    per-frame payload states of an animated slot are captured at true frame resolution.

    Why two runs: headless Mesen free-runs at about 465-650 emulated frames per second here (measured
    idle: 649; under a loaded host: 465), i.e. about eight to eleven times real time, while one
    pipelined 256-byte MCP read costs about 47 us (21,162 reads/s). A 64 KiB full-ARAM sweep alone takes
    12 ms = about 7 emulated frames, so no tool can read every payload span of a whole song on every
    emulated frame while the console free-runs. The survey therefore samples the full state as fast as
    the socket allows and RECORDS the resulting frame-delta histogram rather than pretending the samples
    are one-per-frame; the focus pass then pins the slots that changed.

    THE REPLAY IS NOT FRAME-LOCKED (measured 2026-10-20, this file's `--focus-from` design was built on
    the assumption and the assumption is wrong at register level): two runs of the same `.spc` with an
    IDENTICAL read pattern and the same frame_count matched only 89 of 261 per-frame voice rows (34%),
    while the DIR page matched 261/261 and the payload state sequence kept the same shape. The
    differences are sub-frame register values (volume/ENVX ramp positions), i.e. the emulator's phase
    between the SNES frame boundary and the SPC700's writes is not reproduced run to run. CONSEQUENCE: a
    survey frame number cannot be joined to a focus run's frame number; each run's own per-frame
    payload-state sequence is valid (that is what the interval/rate comes from), but "the same frame" in
    two runs is not the same song phase. The focus pass writes the measured determinism check into its
    JSON (`determinism`) instead of claiming alignment.

MEASURED TRAPS HONOURED
    * one socket for the whole session (a second connection gets WinError 10048); decimal addresses;
      never call `load_rom` (it wedges the fork); the ROM/snapshot goes on the launcher's command line;
    * only `tools/mesen_launch.ps1` starts Mesen (MOTW precheck, headless `--testRunner`, bounded
      lifetime with a watcher that stops only the pid it started). This tool additionally refuses to run
      while 127.0.0.1:12345 listens, never kills a process it did not start, and stops only the pid the
      launcher reported;
    * the boot transient: the first frames after a `.spc` restore hold frozen voices that belong to no
      song (docs/48 section 2). `--discard-frames` (default 60) is the first frame trusted; the ENVX
      of every discarded frame is recorded as evidence, and the first recorded frame is stated;
    * the song can be replaced under the trace (docs/48 section 2b), so `start_apu_trace` is pinned at
      connect (its suppressTrackAdvance stops headless track auto-advance) and the DIR page, the loaded
      payloads and the whole ARAM are compared against the snapshot at the start and at the end;
    * the S-DSP echo ring buffer (ESA/EDL from the DSP register file) is written by the hardware every
      sample. A DIR entry pointing into it is not sample data: those slots are read and reported, but
      their bytes are marked echo noise instead of being kept as "sample states" (they would be
      megabytes of the echo unit's output). The full-ARAM diff reports the ring explicitly and says
      which changed ranges it explains;
    * FF6/FF5 DIR pages are NOT clean: past the slots a song loads they hold stale entries from
      earlier songs, pointing into the driver image, the SPC700 zero page/stack, or the echo ring. The
      tool reports where every changed byte of a slot lives (address regions) rather than calling a
      garbage entry "a streamed sample";
    * a payload whose BRR walk reaches 0x400 blocks without an END flag is not a BRR sample; it is
      recorded as `unterminated` and its bytes are not read (the precedent is `identity_check` in
      tools/ct_dsp_trace.py);
    * the fork's own `--timeout` is not honoured, so `--timeout-seconds` (the launcher's watcher bound)
      must exceed the whole run: `--wall-budget` is capped below it and the tool refuses a bad pairing.
    * the first row is taken at the first observable emulated frame because there is no full-ARAM read
      before the loop: a sweep is 256 reads = about 7 frames, and a 2-4 s sound effect (FF6 `999 Strong
      Wind` / `ff6-s03`) must be recorded from frame 1. The first sweep of the run then uses the
      SNAPSHOT as its diff baseline and says so (`full_aram.sweeps[0].baseline == "snapshot"`).
    * span walking uses the SNAPSHOT ARAM, not the live image, and aram_map.live_walk_differences shows
      why: on `999 Voice of Lavos`, slot 34's chain is 1,449 bytes in the snapshot and 18 bytes walked
      live, because the S-DSP had overwritten that slot's BRR headers inside the echo ring.
    * a payload span that intersects the echo ring is still read (so a repoint or a write outside the
      ring is not missed), but the ring's own bytes are NOT byte-diffed or stored as states: the S-DSP
      rewrites the ring every sample and the per-byte bookkeeping was measured to be 90% of a 154-read
      sample's wall time on `127 Musica Machina` (191 samples over 7,797 frames before the fix, 1,130
      after). `changed_bytes_outside_echo` is still accumulated for every one of those slots.

USAGE
    python tools/capture_streamed_sample.py --spc FF6SNES/ff6-s03.spc --frames 1200 --discard-frames 0
    python tools/capture_streamed_sample.py --spc FF6SNES/ff6-s03.spc --spc "FF5SNES/127 Musica Machina.spc"
    python tools/capture_streamed_sample.py --spc "CTSNES/999 Voice of Lavos.spc" --frames 3600
    python tools/capture_streamed_sample.py --focus-from scratch/stream/ff6_s03.json
    python tools/capture_streamed_sample.py --focus-from scratch/stream/ff6_s03.json --focus-slots 16,102

OUTPUT
    scratch/stream/<slug>.json          survey evidence (see the "notes" field for the full schema)
    scratch/stream/<slug>.aram_first_sweep.bin / .aram_end.bin   the first and last full ARAM image
    scratch/stream/<slug>.focus.json    per-frame focus evidence for the slots the survey found changing
    scratch/stream/<slug>.launch.log    the launcher's own output (pid, MOTW check, headless evidence)

EXIT CODES
    0 the capture completed and its quality checks passed | 1 it ran but a quality check failed (song
    replaced, port not closed, no samples) | 2 bad arguments or launch failure | 3 MCP socket failure |
    4 port 12345 already has an instance (not killed, not reused).
"""

import argparse
import hashlib
import importlib.util
import json
import os
import subprocess
import sys
import threading
import time
import bisect


HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)


def _load_ct():
    spec = importlib.util.spec_from_file_location("cttrace", os.path.join(HERE, "ct_dsp_trace.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


ct = _load_ct()

PORT = ct.PORT
MEM_RAM = ct.MEMORY_TYPE_SPC_RAM
MEM_DSP = ct.MEMORY_TYPE_SPC_DSP_REGISTERS
FPS = 60.0988

DIR_PAGE_BYTES = 128 * 4          # 128 directory entries x 4 bytes = 0x200 (two 256-byte reads)
MAX_READ = 256                    # the fork clamps one read_memory to 256 bytes
MAX_BLOCKS = 0x400                # BRR walk cap (same cap as ct_dsp_trace.brr_payload_length)
DSP_VOICE_FIELDS = ("srcn", "envx", "pitch", "voll", "volr")
MAX_RUNS_PER_SWEEP = 400          # cap on stored changed ranges per full-ARAM sweep
STATIC_HEX_LIMIT = 128            # store a static payload's bytes when it is this short
DEFAULT_MAX_STATE_HEX = 262144    # bytes of payload hex kept per animated slot's state table


class PortBusy(RuntimeError):
    pass


# ---------------------------------------------------------------------------------------------
# small helpers
# ---------------------------------------------------------------------------------------------
def payload_hash(data):
    return hashlib.blake2b(data, digest_size=16).hexdigest()


def read_spc_file(path):
    return ct.read_spc(path)


def walk_brr(aram, start):
    """Walk 9-byte BRR blocks from `start` to the block whose header bit 0 is set (END).

    Returns (end_address, blocks, terminated). A walk that reaches MAX_BLOCKS or runs off ARAM is not a
    BRR sample (the same test ct_dsp_trace.identity_check uses) and its bytes are not read."""
    at = start
    blocks = 0
    while blocks < MAX_BLOCKS:
        if at + 9 > len(aram):
            return at, blocks, False
        header = aram[at]
        at += 9
        blocks += 1
        if header & 1:
            return at, blocks, True
    return at, blocks, False


def union_ranges(spans):
    """Merge [lo, hi) payload spans into the disjoint ranges read per frame (shared bytes once)."""
    union = []
    for lo, hi in sorted(spans):
        if union and lo <= union[-1][1]:
            union[-1][1] = max(union[-1][1], hi)
        else:
            union.append([lo, hi])
    return union


def union_reads(union):
    """The 256-byte read list for a union, plus (lo, hi, first_buffer, buffer_count) per range.

    WHY THE SECOND LIST: 256-byte reads are the MCP's clamp, so a range longer than 256 bytes becomes
    several reads and the buffer index of a later range is NOT its union index. The mapping from a
    slot's (union index, offset) is resolved through this list, never through the buffer index."""
    reads = []
    range_reads = []
    for lo, hi in union:
        first = len(reads)
        at = lo
        while at < hi:
            reads.append((at, min(MAX_READ, hi - at)))
            at += MAX_READ
        range_reads.append((lo, hi, first, len(reads) - first))
    return reads, range_reads


def gather_from(buffers, range_reads, mapping):
    """Reassemble each union range from its chunked reads, then slice every slot's payload out of it."""
    union_data = []
    for _lo, _hi, first, count in range_reads:
        union_data.append(b"".join(buffers[first:first + count]))
    observed = {}
    for slot, (uindex, offset, length) in mapping.items():
        observed[slot] = union_data[uindex][offset:offset + length]
    return observed


def parse_aram_map(aram, dir_bytes, dsp):
    """The DIR page -> slots -> payload spans -> the union of spans actually read per frame.

    `aram` is the image the BRR chains are walked in: the SNAPSHOT's own ARAM. That matters and was
    measured: the live echo ring (ESA/EDL) overwrites the block headers of any stale DIR entry that
    points into it, so a live walk truncates those chains (on `999 Voice of Lavos`, slot 34's chain is
    1,449 bytes in the snapshot and 18 bytes walked live). The DIR entry words themselves come from
    `dir_bytes` (the live page), so a repoint is seen. Returns a context dict: dir page, echo ring,
    per-slot records, merged union ranges with their read list and buffer mapping."""
    dir_page = dsp[0x5D] << 8
    esa = dsp[0x6D] << 8
    edl = dsp[0x7D] & 0x0F
    echo_end = min(0x10000, esa + edl * 0x800)
    slots = []
    for slot in range(128):
        at = 4 * slot
        start = dir_bytes[at] | (dir_bytes[at + 1] << 8)
        loop = dir_bytes[at + 2] | (dir_bytes[at + 3] << 8)
        if start in (0, 0xFFFF):
            continue
        end, blocks, terminated = walk_brr(aram, start)
        length = (end - start) if terminated else 0
        if not terminated:
            kind = "unterminated"
        elif start < 0x100:
            kind = "zero_page"
        elif start < 0x200:
            kind = "stack"
        elif start < dir_page:
            kind = "below_dir_page"
        elif start < dir_page + DIR_PAGE_BYTES:
            kind = "dir_page"
        elif esa <= start < echo_end:
            kind = "echo"
        else:
            kind = "data_area"
        slots.append({
            "slot": slot, "start": start, "loop": loop, "end": end, "length": length,
            "blocks": blocks, "terminated": terminated, "kind": kind,
            "echo_overlap": terminated and start < echo_end and end > esa,
            "below_dir_page": terminated and start < dir_page,
            "in_dir_page": terminated and dir_page <= start < dir_page + DIR_PAGE_BYTES,
        })
    readable = [s for s in slots if s["terminated"] and s["length"] > 0]
    union = union_ranges((s["start"], s["start"] + s["length"]) for s in readable)
    mapping = {}
    for entry in readable:
        lo = entry["start"]
        hi = lo + entry["length"]
        for uindex, (rlo, rhi) in enumerate(union):
            if rlo <= lo and hi <= rhi:
                mapping[entry["slot"]] = (uindex, lo - rlo, entry["length"])
                break
    reads, range_reads = union_reads(union)
    regions = [
        ("zero_page", 0x0000, 0x0100),
        ("stack", 0x0100, 0x0200),
        ("below_dir_page", 0x0200, dir_page),
        ("dir_page", dir_page, dir_page + DIR_PAGE_BYTES),
        ("echo", esa, echo_end),
    ]
    return {
        "dir_page": dir_page,
        "echo": {"esa": esa, "edl": edl, "start": esa, "end": echo_end},
        "slots": slots,
        "readable_slots": readable,
        "unterminated_slots": [s["slot"] for s in slots if not s["terminated"]],
        "union": [[lo, hi] for lo, hi in union],
        "reads": reads,
        "range_reads": range_reads,
        "mapping": mapping,
        "regions": regions,
    }


def classes_for_range(lo, hi, ctx):
    """Which ARAM regions a [lo, hi) range touches: zero_page/stack/below_dir_page/dir_page/echo, and
    data_area for any byte not covered by those named regions."""
    tags = []
    covered = 0
    for name, a, b in sorted(ctx["regions"], key=lambda item: item[1]):
        s = max(a, lo)
        e = min(b, hi)
        if e > s:
            tags.append(name)
            covered += e - s
    if covered < hi - lo:
        tags.append("data_area")
    return tags


def slots_intersecting(lo, hi, slots):
    hits = []
    for entry in slots:
        if entry["terminated"] and entry["start"] < hi and entry["start"] + entry["length"] > lo:
            hits.append(entry["slot"])
    return hits


def diff_runs(previous, current, merge_gap=0):
    """[(lo, hi)] ranges where two 64 KiB images differ; a gap of <= merge_gap is folded into one run."""
    runs = []
    index = 0
    size = len(current)
    while index < size:
        if previous[index] == current[index]:
            index += 1
            continue
        start = index
        while index < size and previous[index] != current[index]:
            index += 1
        if runs and start - runs[-1][1] <= merge_gap:
            runs[-1] = (runs[-1][0], index)
        else:
            runs.append((start, index))
    return runs


def interval_stats(frames):
    if len(frames) < 2:
        return None
    deltas = [b - a for a, b in zip(frames, frames[1:])]
    ordered = sorted(deltas)
    histogram = {}
    for delta in deltas:
        key = str(delta)
        histogram[key] = histogram.get(key, 0) + 1
    return {
        "count": len(deltas),
        "min": deltas and min(deltas),
        "max": max(deltas),
        "mean": round(sum(deltas) / len(deltas), 4),
        "median": ordered[len(ordered) // 2],
        "histogram": dict(sorted(histogram.items(), key=lambda item: int(item[0]))),
    }


def voice_tuple(dsp):
    """Per voice [srcn, envx, pitch, voll, volr] from the 128-byte S-DSP register file."""
    rows = []
    for voice in range(8):
        base = voice * 0x10
        rows.append([dsp[base + 4], dsp[base + 8], dsp[base + 2] | (dsp[base + 3] << 8),
                     dsp[base + 0], dsp[base + 1]])
    return rows


class RangeSet:
    """Merged [lo, hi) ranges of changed byte addresses, inserted incrementally."""

    def __init__(self):
        self.ranges = []

    def add(self, address):
        ranges = self.ranges
        at = bisect.bisect_left(ranges, [address, address + 1])
        merged = [address, address + 1]
        if at > 0 and ranges[at - 1][1] >= address:
            at -= 1
            merged = ranges.pop(at)
        while at < len(ranges) and ranges[at][0] <= merged[1]:
            other = ranges.pop(at)
            merged[1] = max(merged[1], other[1])
        ranges.insert(at, merged)

    def as_list(self):
        return [[lo, hi] for lo, hi in self.ranges]


class SlotTracker:
    """Per-slot payload state machine: hashes every sampled frame, keeps the distinct states (with the
    exact bytes) for non-echo slots, and accumulates which BYTES changed so a garbage DIR entry that
    aliases driver state can be told apart from a streamed sample."""

    def __init__(self, entry, file_aram, max_state_hex=DEFAULT_MAX_STATE_HEX):
        self.slot = entry["slot"]
        self.start = entry["start"]
        self.loop = entry["loop"]
        self.length = entry["length"]
        self.kind = entry["kind"]
        self.echo_overlap = entry["echo_overlap"]
        file_at = self.start
        if file_at + self.length <= len(file_aram):
            self.file_bytes = bytes(file_aram[file_at:file_at + self.length])
        else:
            self.file_bytes = None
        self.file_sha256 = (hashlib.sha256(self.file_bytes).hexdigest()
                            if self.file_bytes is not None else None)
        self.states = []                 # non-echo: list of state entries
        self.state_index = {}            # non-echo: sha -> index
        self.echo_distinct = set()       # echo: distinct payload hashes (count only)
        self.prev_sha = None
        self.prev_bytes = None
        self.change_frames = []
        self.changed = RangeSet()
        self.changed_count = 0
        self.changed_outside_echo = 0
        self.hex_used = 0
        self.hex_truncated = False
        self.max_state_hex = max_state_hex
        self.sampled = 0
        self.first_sampled = None
        self.last_sampled = None
        self.last_observed_sha = None

    @property
    def distinct_states(self):
        return len(self.echo_distinct) if self.echo_overlap else len(self.states)

    def observe(self, frame, data, ctx):
        """Record one sampled payload. Returns (state index for non-echo slots, changed flag for echo
        slots)."""
        sha = payload_hash(data)
        changed = self.prev_sha is not None and sha != self.prev_sha
        if self.first_sampled is None:
            self.first_sampled = frame
        self.last_sampled = frame
        self.sampled += 1
        echo_start = ctx["echo"]["start"]
        echo_end = ctx["echo"]["end"]
        if changed:
            self.change_frames.append(frame)
            # Byte-level bookkeeping is skipped for the echo ring itself: the S-DSP rewrites every
            # byte of it every sample, so inserting tens of thousands of addresses into RangeSet on
            # every sample is pure cost (measured: it was 90% of a 154-read sample's wall time on
            # `127 Musica Machina`). What still matters for an echo-overlap span is the part that
            # falls OUTSIDE the ring (a stale chain can run past the ring into driver state), and
            # that part is compared here.
            previous = self.prev_bytes or b""
            limit = min(len(previous), len(data))
            if self.echo_overlap:
                span = range(limit)
                offsets = [(offset for offset in span
                            if not (echo_start <= self.start + offset < echo_end))]
            else:
                offsets = [range(limit)]
            for group in offsets:
                for offset in group:
                    if previous[offset] != data[offset]:
                        address = self.start + offset
                        self.changed.add(address)
                        self.changed_count += 1
                        if not (echo_start <= address < echo_end):
                            self.changed_outside_echo += 1
        self.prev_sha = sha
        self.prev_bytes = data
        if self.echo_overlap:
            if changed:
                self.echo_distinct.add(sha)
            return 1 if changed else 0
        index = self.state_index.get(sha)
        if index is None:
            index = len(self.states)
            entry = {"sha": sha, "sha256": hashlib.sha256(data).hexdigest(),
                     "first_frame": frame, "last_frame": frame, "count": 0,
                     "matches_file": self.file_bytes is not None and data == self.file_bytes}
            if self.hex_used + len(data) <= self.max_state_hex:
                entry["hex"] = data.hex()
                self.hex_used += len(data)
            else:
                self.hex_truncated = True
            self.state_index[sha] = index
            self.states.append(entry)
        state = self.states[index]
        state["last_frame"] = frame
        state["count"] += 1
        return index

    def summary(self, ctx, voice_stats):
        intervals = interval_stats(self.change_frames)
        animated = bool(self.change_frames)
        record = {
            "slot": self.slot, "start": self.start, "loop": self.loop,
            "end": self.start + self.length, "length": self.length,
            "blocks": (self.length + 8) // 9, "kind": self.kind,
            "echo_overlap": self.echo_overlap, "below_dir_page": self.below_dir_page_flag(),
            "changed_bytes": self.changed_count,
            "changed_bytes_outside_echo": self.changed_outside_echo,
            "spc_payload_sha256": self.file_sha256,
            "changed_ranges": [
                {"lo": lo, "hi": hi, "bytes": hi - lo, "classes": classes_for_range(lo, hi, ctx)}
                for lo, hi in self.changed.as_list()
            ],
            "change_count": len(self.change_frames),
            "change_frames": self.change_frames,
            "intervals": intervals,
            "update_rate_hz": (round(FPS / intervals["mean"], 4)
                               if intervals and intervals["mean"] else None),
            "verdict": "animated" if animated else "static",
            "sampled_frames": self.sampled,
            "first_sampled_frame": self.first_sampled,
            "last_sampled_frame": self.last_sampled,
            "voices_played": voice_stats,
        }
        if self.echo_overlap:
            record["distinct_states"] = len(self.echo_distinct)
            record["states"] = [
                {"sha": sha, "first_frame": None, "last_frame": None, "count": None,
                 "note": "echo ring bytes: the S-DSP rewrites this region every sample; not sample data"}
                for sha in list(self.echo_distinct)[:3]
            ]
            record["states_hex_note"] = ("payload bytes deliberately not stored: the span intersects the "
                                         "S-DSP echo ring (ESA/EDL), which the hardware rewrites every "
                                         "sample; see the full-ARAM diff for the ring")
        else:
            record["distinct_states"] = len(self.states)
            if self.hex_truncated:
                record["states_hex_truncated"] = True
            record["states"] = self.states
            if not animated and self.length <= STATIC_HEX_LIMIT and self.states:
                record["static_payload_hex"] = self.states[0].get("hex")
            if not animated and self.states:
                record["static_payload_sha256"] = self.states[0]["sha256"]
                record["static_matches_file"] = self.states[0]["matches_file"]
            elif self.states:
                record["static_payload_sha256"] = None
                record["first_state_matches_file"] = self.states[0]["matches_file"]
        return record

    def below_dir_page_flag(self):
        return self.start < 0x200 or self.kind in ("below_dir_page", "zero_page", "stack", "dir_page")


# ---------------------------------------------------------------------------------------------
# MCP with request pipelining
# ---------------------------------------------------------------------------------------------
class CaptureMcp(ct.Mcp):
    """ct.Mcp plus pipelining: send N read_memory requests, then read the N responses in order.

    MEASURED 2026-10-20 on this fork (FF6SNES/ff6-205.spc): a 256-byte read round trip is 0.126 ms
    sequentially and 0.047 ms when pipelined (21,162 reads/s), and a 64 KiB full-ARAM sweep costs 12 ms
    pipelined = about 7 emulated frames at the measured 650 emulated fps. The fork answers in request
    order with our id, which is what makes this safe; a short response is retried by the sequential
    reader rather than trusted."""

    def send_request(self, method, **params):
        self._id += 1
        want = self._id
        request = {"id": want, "method": method}
        request.update(params)
        self.sock.sendall((json.dumps(request) + "\n").encode("utf-8"))
        self.requests += 1
        return want

    def receive_for(self, want):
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
            if message.get("id") == want:
                return message

    def read_batch(self, requests):
        """requests: [(memory_type, address, size)] -> [bytes] in the same order."""
        pending = []
        for memory_type, address, size in requests:
            pending.append((self.send_request("read_memory", memory_type=memory_type,
                                              address=address, size=size),
                            memory_type, address, size))
        out = []
        for want, memory_type, address, size in pending:
            response = self.receive_for(want)
            result = response.get("result", {})
            if isinstance(result, dict):
                data = result.get("data")
                if data is None and "value" in result:
                    data = [result["value"]]
            else:
                data = result
            data = bytes(data or [])
            if len(data) != size:
                data = self.read(memory_type, address, size)
            out.append(data)
        return out

    def frame(self):
        state = self.state()
        value = state.get("frame_count")
        return int(value) if value is not None else None


def full_sweep(mcp):
    requests = [(MEM_RAM, base, MAX_READ) for base in range(0, 0x10000, MAX_READ)]
    return b"".join(mcp.read_batch(requests))


def gather_payload(mcp, ctx):
    buffers = mcp.read_batch([(MEM_RAM, address, size) for address, size in ctx["reads"]])
    return gather_from(buffers, ctx["range_reads"], ctx["mapping"])


# ---------------------------------------------------------------------------------------------
# emulator lifetime
# ---------------------------------------------------------------------------------------------
class MesenRun:
    """One headless Mesen instance, started only through tools/mesen_launch.ps1, stopped by pid only."""

    def __init__(self, rom, timeout_seconds, launch_log=None):
        self.rom = rom
        self.timeout_seconds = timeout_seconds
        self.launch_log = launch_log
        self.proc = None
        self.command = None
        self.thread = None
        self.box = {}
        self.mcp = None
        self.pid = None
        self.launch_info = {}
        self.started = None

    def __enter__(self):
        if ct.port_listening(PORT):
            raise PortBusy("port %d is already listening; refusing to start a second instance (nothing "
                           "is killed or reused)" % PORT)
        self.proc, self.command, self.started = ct.start_launcher(self.rom, self.timeout_seconds)
        self.thread = threading.Thread(target=ct.collect_launcher,
                                       args=(self.proc, self.command, self.started, self.box),
                                       daemon=True)
        self.thread.start()
        deadline = time.time() + 120.0
        last_error = None
        while time.time() < deadline:
            if ct.port_listening(PORT):
                try:
                    self.mcp = CaptureMcp(PORT)
                    break
                except OSError as error:
                    last_error = error
            if self.proc.poll() is not None and not ct.port_listening(PORT):
                raise RuntimeError("mesen_launch.ps1 exited before its MCP port answered")
            time.sleep(0.02)
        if self.mcp is None:
            raise RuntimeError("the MCP port never answered within 120 s (%s)" % last_error)
        ct.wait_for_loaded(self.mcp)
        self.launch_info = {}
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        self.problems = self.close()
        return False

    def close(self):
        """Close the socket, collect the launcher's pid, stop ONLY that pid, verify the port is free."""
        problems = []
        if self.mcp is not None:
            try:
                self.mcp.close()
            except (OSError, RuntimeError):
                pass
        if self.thread is not None:
            self.thread.join(timeout=240)
        if self.box.get("info"):
            self.launch_info = self.box["info"]
        if self.box.get("pid"):
            self.pid = self.box["pid"]
        if self.box.get("error"):
            problems.append("launcher: %s" % self.box["error"])
        if self.launch_log and self.launch_info:
            try:
                with open(self.launch_log, "w", encoding="utf-8") as handle:
                    handle.write("command: %s\n" % " ".join(self.command or []))
                    handle.write("returncode: %s\n" % self.launch_info.get("returncode"))
                    handle.write("--- stdout ---\n%s\n--- stderr ---\n%s\n"
                                 % (self.launch_info.get("stdout", ""),
                                    self.launch_info.get("stderr", "")))
            except OSError:
                pass
        if self.pid is not None:
            try:
                answer, closed = ct.stop_mesen(self.pid)
            except (OSError, RuntimeError, subprocess.SubprocessError) as error:
                answer, closed = "stop failed: %s" % error, ct.port_listening(PORT)
            if not closed:
                problems.append("the emulator's MCP port did not close after the stop request")
            self.stop_result = {"answer": answer, "port_closed": closed}
        else:
            problems.append("no pid was available to stop; the launcher's watcher bounds the instance")
            self.stop_result = {"answer": None, "port_closed": not ct.port_listening(PORT)}
        return problems

    def pin_trace(self):
        try:
            response = self.mcp.rpc("start_apu_trace")
            return response.get("result", {})
        except (OSError, RuntimeError) as error:
            return {"error": str(error)}


# ---------------------------------------------------------------------------------------------
# survey
# ---------------------------------------------------------------------------------------------
def survey_one(spc_path, args):
    spc = read_spc_file(spc_path)
    slug = ct.slugify(os.path.splitext(os.path.basename(spc_path))[0])
    out_path = os.path.join(args.out_dir, slug + ".json")
    os.makedirs(args.out_dir, exist_ok=True)
    launch_log = os.path.join(args.out_dir, slug + ".launch.log")
    start_frame = args.discard_frames
    target_end = None
    wall_deadline = time.time() + args.wall_budget
    problems = []
    result = {
        "kind": "streamed-sample-capture",
        "format": 1,
        "tool": "tools/capture_streamed_sample.py",
        "mode": "survey",
        "fixture": {
            "path": os.path.abspath(spc_path),
            "size": len(spc["bytes"]),
            "sha256": spc["sha256"],
            "spc_header": spc["header"],
        },
        "parameters": {
            "frames": args.frames, "discard_frames": args.discard_frames,
            "aram_every": args.aram_every, "wall_budget_seconds": args.wall_budget,
            "timeout_seconds": args.timeout_seconds, "silence_stop_frames": args.silence_stop,
            "mode": "survey",
        },
    }
    run = MesenRun(spc_path, args.timeout_seconds, launch_log)
    with run:
        mcp = run.mcp
        state0 = ct.wait_for_loaded(mcp)
        connect_frame = int(state0.get("frame_count") or 0)
        if connect_frame > start_frame:
            problems.append("connected at frame %d, later than --discard-frames %d; the window starts "
                            "there" % (connect_frame, start_frame))
            start_frame = connect_frame
        pin = run.pin_trace()
        # WHY THERE IS NO INITIAL FULL-ARAM SWEEP: a sweep is 256 reads = about 12 ms = about 7 emulated
        # frames, and a short fixture (`ff6-s03` is a 2-4 s sound effect) must be recorded from frame 0.
        # The DIR page is 2 reads, so the map is built from the SNAPSHOT's own ARAM (the correct image to
        # walk BRR chains in, see parse_aram_map) plus the live DIR page read here; the first full-ARAM
        # sweep of the loop then uses the snapshot as its baseline and is labelled as such.
        dsp0 = mcp.read(MEM_DSP, 0, 128)
        dir_page0 = dsp0[0x5D] << 8
        dir0 = b"".join(mcp.read_batch([(MEM_RAM, dir_page0, 0x100),
                                        (MEM_RAM, dir_page0 + 0x100, 0x100)]))
        ctx = parse_aram_map(spc["aram"], dir0, dsp0)
        # Evidence for the span source is computed after the first full-ARAM sweep (it would cost about
        # 7 emulated frames to read a full image here, and the window must start at frame 0): walking the
        # chains in a LIVE image truncates any DIR entry that points into the echo ring, because the
        # S-DSP has overwritten those BRR headers, so the spans are walked in the snapshot's own ARAM.
        live_walk_differences = []
        trackers = {}
        for entry in ctx["readable_slots"]:
            trackers[entry["slot"]] = SlotTracker(entry, spc["aram"],
                                                  max_state_hex=args.max_state_hex)
        sample_order = [entry["slot"] for entry in ctx["readable_slots"]
                        if not entry["echo_overlap"]]
        echo_order = [entry["slot"] for entry in ctx["readable_slots"] if entry["echo_overlap"]]

        # identity at the first readable frame: the live DIR page against the snapshot's page
        snapshot_dir = spc["aram"][ctx["dir_page"]:ctx["dir_page"] + DIR_PAGE_BYTES]
        dir_matches_file = dir0 == snapshot_dir

        boot = []
        last_frame = None
        rows = []
        sweeps = []
        wall_start = time.perf_counter()
        prev_image = None
        prev_dir_bytes = dir0
        dir_states = [prev_dir_bytes.hex()]
        dir_changes = []
        next_sweep_frame = start_frame + args.aram_every
        sounding_seen = False
        last_sound_frame = None
        stop_reason = None
        stalled = 0
        frame = connect_frame
        first_recorded = None
        window_end = start_frame + args.frames
        target_end = window_end
        first_sweep_image = None

        while True:
            if time.time() > wall_deadline:
                stop_reason = "wall_budget"
                break
            frame = mcp.frame()
            if frame is None:
                stalled += 1
                if stalled > 1000:
                    problems.append("get_state never reported a frame counter")
                    stop_reason = "no_frame_count"
                    break
                time.sleep(0.002)
                continue
            if last_frame is not None and frame <= last_frame:
                continue
            last_frame = frame
            if frame < start_frame:
                transient = mcp.read(MEM_DSP, 0, 128)
                boot.append({"f": frame, "envx": [transient[voice * 0x10 + 8] for voice in range(8)],
                             "srcn": [transient[voice * 0x10 + 4] for voice in range(8)]})
                continue
            if frame >= window_end:
                stop_reason = "frame_target"
                break
            # ---- one complete state sample, starting at `frame` ----
            first = mcp.read_batch([(MEM_DSP, 0, 128),
                                    (MEM_RAM, ctx["dir_page"], 0x100),
                                    (MEM_RAM, ctx["dir_page"] + 0x100, 0x100)])
            dsp_now = first[0]
            dir_now = first[1] + first[2]
            if dir_now != prev_dir_bytes:
                changed_slots = []
                old = prev_dir_bytes
                for slot in range(128):
                    at = 4 * slot
                    before = (old[at] | (old[at + 1] << 8), old[at + 2] | (old[at + 3] << 8))
                    after = (dir_now[at] | (dir_now[at + 1] << 8),
                             dir_now[at + 2] | (dir_now[at + 3] << 8))
                    if before != after:
                        changed_slots.append({"slot": slot, "before": list(before),
                                              "after": list(after)})
                dir_changes.append({"frame": frame, "slots": changed_slots,
                                    "dir_page_sha256": payload_hash(dir_now)})
                ctx = parse_aram_map(spc["aram"], dir_now, dsp_now)
                for entry in ctx["readable_slots"]:
                    if entry["slot"] not in trackers:
                        trackers[entry["slot"]] = SlotTracker(
                            entry, spc["aram"], max_state_hex=args.max_state_hex)
                sample_order = [entry["slot"] for entry in ctx["readable_slots"]
                                if not entry["echo_overlap"]]
                echo_order = [entry["slot"] for entry in ctx["readable_slots"]
                              if entry["echo_overlap"]]
                slot_lookup = dict((entry["slot"], entry) for entry in ctx["slots"])
                dir_states.append(dir_now.hex())
                prev_dir_bytes = dir_now
            observed = gather_payload(mcp, ctx)
            frame_end = mcp.frame()
            if frame_end is None:
                frame_end = frame
            row = {"f": frame, "e": frame_end, "v": voice_tuple(dsp_now),
                   "s": [0] * len(sample_order), "x": [0] * len(echo_order),
                   "d": len(dir_states) - 1,
                   "g": [dsp_now[0x2D], dsp_now[0x3D], dsp_now[0x4D], dsp_now[0x6C],
                         dsp_now[0x7C]],
                   "w": round((time.perf_counter() - wall_start) * 1000.0, 1)}
            for position, slot in enumerate(sample_order):
                data = observed.get(slot)
                if data is None:
                    continue
                row["s"][position] = trackers[slot].observe(frame, data, ctx)
            for position, slot in enumerate(echo_order):
                data = observed.get(slot)
                if data is None:
                    continue
                row["x"][position] = trackers[slot].observe(frame, data, ctx)
            rows.append(row)
            if first_recorded is None:
                first_recorded = frame
            sounding = any(voice[1] for voice in row["v"])
            if sounding:
                sounding_seen = True
                last_sound_frame = frame
            elif sounding_seen and args.silence_stop and last_sound_frame is not None \
                    and frame - last_sound_frame >= args.silence_stop:
                stop_reason = "song_end_silence"
                break
            if frame >= next_sweep_frame:
                s0 = mcp.frame()
                image = full_sweep(mcp)
                s1 = mcp.frame()
                if prev_image is None:
                    # the first sweep diffs against the SNAPSHOT: it also answers "what has the
                    # emulator changed since the .spc was restored", which is the identity baseline
                    sweep = build_sweep_record(spc["aram"], image, s0, s1, ctx, baseline="snapshot")
                    first_sweep_image = image
                else:
                    sweep = build_sweep_record(prev_image, image, s0, s1, ctx, baseline="previous_sweep")
                sweeps.append(sweep)
                prev_image = image
                next_sweep_frame = (s1 if s1 is not None else frame) + args.aram_every
                if len(sweeps) == 1:
                    for entry in ctx["readable_slots"]:
                        live_end, _live_blocks, live_ended = walk_brr(image, entry["start"])
                        live_length = (live_end - entry["start"]) if live_ended else 0
                        if live_length != entry["length"]:
                            live_walk_differences.append(
                                {"slot": entry["slot"], "snapshot_length": entry["length"],
                                 "live_length_at_first_sweep": live_length,
                                 "echo_overlap": entry["echo_overlap"]})
            if args.progress_every and len(rows) % args.progress_every == 0:
                print("  ... frame %d, %d samples, %d sweep(s)" % (frame, len(rows), len(sweeps)),
                      flush=True)
        window_last = rows[-1]["f"] if rows else None
        window_wall_seconds = time.perf_counter() - wall_start
        # end identity: a final full ARAM image
        aram_end = full_sweep(mcp)
        dsp_end = mcp.read(MEM_DSP, 0, 128)
    problems.extend(run.problems)

    if not rows:
        problems.append("no frames were sampled")
        stop_reason = stop_reason or "no_samples"
    # ---- identity ----
    first_sweep_image_used = first_sweep_image if first_sweep_image is not None else aram_end
    file_vs_first_sweep = diff_runs(spc["aram"], first_sweep_image_used, merge_gap=8)
    file_vs_live_end = diff_runs(spc["aram"], aram_end, merge_gap=8)
    payload_mismatches_at_end = []
    for entry in ctx["readable_slots"]:
        start = entry["start"]
        end = start + entry["length"]
        if end <= 0x10000 and aram_end[start:end] != spc["aram"][start:end]:
            payload_mismatches_at_end.append(entry["slot"])
    final_dir = aram_end[ctx["dir_page"]:ctx["dir_page"] + DIR_PAGE_BYTES]
    dir_matches_file_end = final_dir == snapshot_dir
    if not dir_matches_file:
        problems.append("the live sample directory differs from the snapshot at the first read")
    if not dir_matches_file_end:
        problems.append("the live sample directory differs from the snapshot at the end of the window "
                        "(the song can be replaced under a trace, docs/48 section 2b)")
    frame_numbers = [row["f"] for row in rows]
    deltas = [b - a for a, b in zip(frame_numbers, frame_numbers[1:])]
    delta_histogram = {}
    for delta in deltas:
        key = str(delta)
        delta_histogram[key] = delta_histogram.get(key, 0) + 1
    mean_delta = (sum(deltas) / len(deltas)) if deltas else None
    # ---- voice stats and per-slot analysis ----
    voice_stats = voice_usage(rows, ctx)
    slot_records = [add_static_representative(
        trackers[entry["slot"]].summary(ctx, voice_stats.get(entry["slot"], [])))
        for entry in ctx["readable_slots"]]
    # per-frame detail for the slots that changed: was a voice selecting this DIR slot while its bytes
    # were being rewritten? (SRCN == the DIR slot number; the S-DSP reads the payload at that entry.)
    change_frame_sets = dict((record["slot"], set(record["change_frames"])) for record in slot_records)
    for record in slot_records:
        if record["verdict"] != "animated":
            record["played_while_changing"] = 0
            record["voice_series_at_changes"] = []
            continue
        frames = change_frame_sets[record["slot"]]
        played = 0
        series = []
        for row in rows:
            if row["f"] not in frames:
                continue
            voices_now = [{"voice": index, "srcn": voice[0], "envx": voice[1], "pitch": voice[2]}
                          for index, voice in enumerate(row["v"]) if voice[0] == record["slot"]]
            if any(voice["envx"] for voice in voices_now):
                played += 1
            if len(series) < 240:
                series.append({"frame": row["f"], "voices": voices_now})
        record["played_while_changing"] = played
        record["voice_series_at_changes"] = series
    # a slot the live DIR stopped listing after a repoint keeps its earlier evidence, out of the main table
    dropped_slots = [trackers[slot].summary(ctx, voice_stats.get(slot, []))
                     for slot in trackers
                     if slot not in set(entry["slot"] for entry in ctx["readable_slots"])]
    animated = [record for record in slot_records if record["verdict"] == "animated"]
    static = [record for record in slot_records if record["verdict"] == "static"]
    payload_mismatches_at_first_sample = [
        record["slot"] for record in slot_records
        if not record["echo_overlap"] and record["states"] and not record["states"][0]["matches_file"]]
    focus_candidates = []
    for record in animated:
        if record["echo_overlap"]:
            continue
        if record["changed_bytes_outside_echo"] <= 0:
            continue
        focus_candidates.append({"slot": record["slot"], "length": record["length"],
                                 "kind": record["kind"],
                                 "changed_bytes_outside_echo": record["changed_bytes_outside_echo"]})
    # ---- which slots did a VOICE actually play, and is the payload of such a slot rewritten? ----
    # The decisive question for the streaming hypothesis. "Played" means some frame had a voice whose
    # SRCN is this DIR slot and whose ENVX was non-zero (the voice was sounding), which is the only way
    # the bytes can be heard. A slot is "decisive_animated" when it was played, its payload changed, the
    # changed bytes are NOT the echo ring's, and the entry is not a stale record pointing into the
    # zero page / stack / driver image (whose bytes are driver variables, not sample data).
    played_slots = []
    for record in slot_records:
        players = [voice for voice in record["voices_played"] if voice.get("sounding_frames")]
        if not players:
            continue
        entry = {
            "slot": record["slot"], "start": record["start"], "loop": record["loop"],
            "length": record["length"], "kind": record["kind"],
            "verdict": record["verdict"],
            "spc_payload_sha256": record["spc_payload_sha256"],
            "static_payload_sha256": record.get("static_payload_sha256"),
            "changed_bytes_outside_echo": record["changed_bytes_outside_echo"],
            "voices": players,
        }
        played_slots.append(entry)
    played_slots.sort(key=lambda item: item["slot"])
    decisive_animated = [entry for entry in played_slots
                         if entry["verdict"] == "animated"
                         and entry["kind"] == "data_area"
                         and entry["changed_bytes_outside_echo"] > 0]
    played_animated_non_echo = [entry for entry in played_slots
                                if entry["verdict"] == "animated"
                                and not any(record["slot"] == entry["slot"] and record["echo_overlap"]
                                            for record in slot_records)]
    playable_spec = dict((entry["slot"], entry) for entry in played_slots)
    for record in slot_records:
        if record["verdict"] == "animated" and not record["echo_overlap"]:
            record["rate_aliased"] = bool(mean_delta is not None and mean_delta > 1.1)
            record["rate_note"] = (
                "the survey samples the whole state every %.2f emulated frames on average, so this "
                "observed interval is an upper bound and the rate a lower bound; the focus pass replays "
                "the window and reads the changed slots every frame, which pins the true interval"
                % (mean_delta if mean_delta is not None else 0.0))
    # ---- voice summary: which SRCN each voice played, so a named channel can be tied to a DIR slot ----
    per_voice = {}
    for row in rows:
        for voice_index, voice in enumerate(row["v"]):
            if not voice[1]:
                continue
            entry = per_voice.setdefault(voice_index, {}).setdefault(
                voice[0], {"voice": voice_index, "srcn": voice[0], "sounding_frames": 0,
                           "first_frame": row["f"], "last_frame": row["f"], "pitch_min": None,
                           "pitch_max": None, "envx_max": 0})
            entry["sounding_frames"] += 1
            entry["last_frame"] = row["f"]
            entry["envx_max"] = max(entry["envx_max"], voice[1])
            pitch = voice[2]
            entry["pitch_min"] = pitch if entry["pitch_min"] is None else min(entry["pitch_min"], pitch)
            entry["pitch_max"] = pitch if entry["pitch_max"] is None else max(entry["pitch_max"], pitch)
    voice_summary = []
    for voice_index in sorted(per_voice):
        for srcn in sorted(per_voice[voice_index]):
            item = per_voice[voice_index][srcn]
            slot_record = next((record for record in slot_records
                                if record["slot"] == srcn), None)
            item = dict(item)
            item["slot_verdict"] = slot_record["verdict"] if slot_record else "not_a_Dir_slot"
            item["slot_kind"] = slot_record["kind"] if slot_record else None
            item["spc_payload_sha256"] = slot_record["spc_payload_sha256"] if slot_record else None
            voice_summary.append(item)
    voice_summary.sort(key=lambda item: (item["voice"], item["srcn"]))
    # ---- S-DSP global registers seen (PMON/NON/EON/FLG/ENDX), for the noise/modulation story ----
    globals_summary = {}
    for index, name in enumerate(("pmon", "non", "eon", "flg", "endx")):
        counts = {}
        for row in rows:
            key = "%02X" % row["g"][index]
            counts[key] = counts.get(key, 0) + 1
        globals_summary[name] = dict(sorted(counts.items()))
    # ---- compact sha256 join table: the snapshot's payload bytes for every watched slot ----
    payload_sha256_by_slot = {}
    for record in slot_records:
        payload_sha256_by_slot[str(record["slot"])] = {
            "start": record["start"], "loop": record["loop"], "length": record["length"],
            "kind": record["kind"], "echo_overlap": record["echo_overlap"],
            "verdict": record["verdict"],
            "spc_payload_sha256": record["spc_payload_sha256"],
            "static_payload_sha256": record.get("static_payload_sha256"),
        }
    # ---- full-ARAM sweep aggregates ----
    sweep_aggregate = aggregate_sweeps(sweeps, ctx)
    emulated_seconds = ((window_last - first_recorded + 1) / FPS) if rows else 0.0
    song_activity = song_activity_summary(rows, first_recorded, window_last, last_sound_frame,
                                          sounding_seen)
    launch_info = run.launch_info
    result["launch"] = {
        "command": run.command, "returncode": launch_info.get("returncode"),
        "headless": launch_info.get("headless"), "pid": run.pid,
        "stop": getattr(run, "stop_result", None),
        "stdout_tail": launch_info.get("stdout_tail"), "stderr_tail": launch_info.get("stderr_tail"),
    }
    result["window"] = {
        "connect_frame": connect_frame, "discard_frames": args.discard_frames,
        "first_recorded_frame": first_recorded, "last_recorded_frame": window_last,
        "target_end_frame": target_end,
        "frames_covered": (window_last - first_recorded + 1) if rows else 0,
        "emulated_seconds": round(emulated_seconds, 3),
        "wall_seconds": round(window_wall_seconds, 3),
        "emulated_fps": round(((window_last - first_recorded + 1) / window_wall_seconds)
                              if rows and window_wall_seconds else 0.0, 1),
        "samples": len(rows), "stop_reason": stop_reason,
        "frame_delta_histogram": dict(sorted(delta_histogram.items(), key=lambda item: int(item[0]))),
        "mean_frame_delta": round(mean_delta, 3) if mean_delta is not None else None,
        "sample_interval_note": ("a row's payload reads are smeared across the row's capture window "
                                 "[f, e]; the frame-delta histogram is the honesty check on how "
                                 "contiguous the sampling was"),
        "seconds_per_sample": round(mean_delta / FPS, 4) if mean_delta else None,
        "pin_apu_trace": pin,
        "boot_transient_frames": boot,
        "first_frame_note": ("recording starts at the first emulated frame observed after the DIR page "
                             "read (--discard-frames %d); the per-frame payload evidence does not depend "
                             "on the voice transient, but voices in the first ~60 frames may still be "
                             "the snapshot's captured voices" % args.discard_frames),
        "song_activity": song_activity,
    }
    result["aram_map"] = {
        "dir_page": ctx["dir_page"], "echo": ctx["echo"],
        "walk_image": "the .spc snapshot's own ARAM (the live echo ring overwrites BRR headers, so a live "
                      "walk truncates chains that point into it)",
        "live_walk_differences": live_walk_differences,
        "slots": [strip_slot(entry) for entry in ctx["slots"]],
        "unterminated_slots": ctx["unterminated_slots"],
        "payload_union": {"ranges": ctx["union"],
                          "bytes": sum(hi - lo for lo, hi in ctx["union"]),
                          "reads_per_sample": len(ctx["reads"])},
        "regions": [{"name": name, "start": start, "end": end} for name, start, end in ctx["regions"]],
        "slot_order_sample": sample_order, "slot_order_echo": echo_order,
    }
    result["identity"] = {
        "file_vs_first_sweep": {"first_sweep_frames": ([sweeps[0]["f0"], sweeps[0]["f1"]]
                                                       if sweeps else None),
                                "baseline": "snapshot" if sweeps else None,
                                "changed_bytes": exact_changed_bytes(spc["aram"],
                                                                     first_sweep_image_used),
                                "runs": [list(run) for run in file_vs_first_sweep]},
        "file_vs_live_at_end": {"changed_bytes": exact_changed_bytes(spc["aram"], aram_end),
                                "runs": [list(run) for run in file_vs_live_end]},
        "dir_page_matches_file_at_first_read": dir_matches_file,
        "dir_page_matches_file_at_end": dir_matches_file_end,
        "payload_slots_mismatching_file_at_first_sample": payload_mismatches_at_first_sample,
        "payload_slots_mismatching_file_at_end": payload_mismatches_at_end,
        "payload_slots_mismatching_file_at_end_animated": [
            slot for slot in payload_mismatches_at_end
            if any(record["slot"] == slot and record["verdict"] == "animated"
                   for record in slot_records)],
        "song_replace_suspected": not dir_matches_file_end,
        "note": ("the .spc restores the APU state but does not pin it (docs/48 section 2b); the DIR page "
                 "is compared against the snapshot's own page at the first and last read, and every "
                 "watched payload at the end, so a slot the sampler saw as static that differs from the "
                 "snapshot is a song-replacement warning, while a difference on an animated slot is that "
                 "slot's own animation"),
    }
    result["payload"] = {
        "slot_order_sample": sample_order, "slot_order_echo": echo_order,
        "slots": slot_records,
        "slots_no_longer_listed_after_repoint": dropped_slots,
        "static_slots": [record["slot"] for record in static],
        "animated_slots": [record["slot"] for record in animated],
        "focus_candidates": focus_candidates,
        "played_slots": played_slots,
        "decisive_animated_played_slots": [entry["slot"] for entry in decisive_animated],
        "played_animated_non_echo_slots": [entry["slot"] for entry in played_animated_non_echo],
        "payload_sha256_by_slot": payload_sha256_by_slot,
        "rows_legend": {
            "f": "the first emulated frame observed for this sample",
            "e": "the frame count when the sample's last read returned (the capture window is [f, e])",
            "v": "8 voices x [srcn, envx, pitch, voll, volr]",
            "s": "payload state index per slot in slot_order_sample (non-echo slots)",
            "x": "1 when the payload differs from the previous sampled row, else 0, per slot in "
                 "slot_order_echo (their bytes are the S-DSP echo ring)",
            "d": "index into dir.states (the DIR page bytes; 0 is unchanged)",
            "g": "[PMON, NON, EON, FLG, ENDX] of the S-DSP global register file at this frame",
            "w": "wall-clock milliseconds since the recording loop started",
        },
    }
    result["voices"] = {"per_voice_srcn": voice_summary,
                        "globals_histogram": globals_summary}
    result["dir"] = {
        "state_count": len(dir_states),
        "states": dir_states,
        "changes": dir_changes,
    }
    result["full_aram"] = {
        "every_frames": args.aram_every,
        "sweeps": sweeps,
        "aggregate": sweep_aggregate,
        "sweep_note": ("one sweep is 256 pipelined 256-byte reads = about 12 ms = about 7 emulated "
                       "frames, so a sweep's image is smeared across [f0, f1]; a diff against the "
                       "previous sweep proves a range changed somewhere in that span, not on one frame"),
        "final_image_sha256": payload_hash(aram_end),
        "first_sweep_image_sha256": payload_hash(first_sweep_image_used),
        "first_sweep_frames": [sweeps[0]["f0"], sweeps[0]["f1"]] if sweeps else None,
    }
    result["voice_rows"] = rows
    result["identity"]["final_dsp_hex"] = dsp_end.hex()
    result["problems"] = problems
    result["ok"] = not problems
    result["notes"] = scheme_notes()
    if rows:
        with open(out_path.replace(".json", ".aram_first_sweep.bin"), "wb") as handle:
            handle.write(first_sweep_image_used)
        with open(out_path.replace(".json", ".aram_end.bin"), "wb") as handle:
            handle.write(aram_end)
    with open(out_path, "w", encoding="utf-8") as handle:
        json.dump(result, handle, indent=1)
    print(json.dumps({
        "fixture": os.path.basename(spc_path), "mode": "survey", "out": out_path,
        "frames": [first_recorded, window_last], "samples": len(rows),
        "stop_reason": stop_reason, "mean_frame_delta": result["window"]["mean_frame_delta"],
        "slots_watched": len(slot_records),
        "animated_slots": [{"slot": record["slot"], "kind": record["kind"],
                            "distinct": record["distinct_states"],
                            "changed_outside_echo": record["changed_bytes_outside_echo"]}
                           for record in animated][:20],
        "static_count": len(static),
        "echo_slots": len(echo_order),
        "focus_candidates": focus_candidates,
        "song_replaced": not dir_matches_file_end,
        "problems": problems,
    }, indent=1))
    return 0 if not problems else 1


def add_static_representative(record):
    """Record which distinct states equal the snapshot's own payload bytes (the state an exporter can
    choose as the static one), with the frame each state was first seen at."""
    states = record.get("states") or []
    record["states_matching_file"] = [
        {"state_index": index, "sha256": state.get("sha256"), "first_frame": state.get("first_frame"),
         "count": state.get("count")}
        for index, state in enumerate(states) if state.get("matches_file")]
    if record.get("verdict") == "animated" and not record.get("echo_overlap"):
        record["has_static_representative"] = bool(record["states_matching_file"])
    return record


def strip_slot(entry):
    return {key: entry[key] for key in ("slot", "start", "loop", "end", "length", "blocks",
                                        "terminated", "kind", "echo_overlap",
                                        "below_dir_page", "in_dir_page")}


def exact_changed_bytes(a, b):
    return sum(1 for x, y in zip(a, b) if x != y)


def voice_usage(rows, ctx):
    """Which voice ever named each DIR slot (SRCN == slot), and its ENVX/PITCH range while doing so."""
    span = {}
    for entry in ctx["slots"]:
        span[entry["slot"]] = {"voice": None, "frames": 0, "sounding_frames": 0,
                               "first_frame": None, "last_frame": None,
                               "pitch_min": None, "pitch_max": None, "envx_max": 0,
                               "played_while_changed": 0}
    usage = {}
    for row in rows:
        for voice_index, voice in enumerate(row["v"]):
            srcn = voice[0]
            if srcn not in span:
                continue
            record = usage.setdefault(srcn, {})
            entry = record.setdefault(voice_index, {"voice": voice_index, "frames": 0,
                                                    "sounding_frames": 0, "first_frame": row["f"],
                                                    "last_frame": row["f"], "pitch_min": None,
                                                    "pitch_max": None, "envx_max": 0,
                                                    "played_while_changed": 0})
            entry["frames"] += 1
            entry["last_frame"] = row["f"]
            if voice[1]:
                entry["sounding_frames"] += 1
                entry["envx_max"] = max(entry["envx_max"], voice[1])
            pitch = voice[2]
            entry["pitch_min"] = pitch if entry["pitch_min"] is None else min(entry["pitch_min"], pitch)
            entry["pitch_max"] = pitch if entry["pitch_max"] is None else max(entry["pitch_max"], pitch)
    return dict((slot, list(entries.values())) for slot, entries in usage.items())


def song_activity_summary(rows, start_frame, last_frame, last_sound_frame, sounding_seen):
    first_sound = None
    sounding_frames = 0
    per_voice = {}
    for row in rows:
        active = False
        for voice_index, voice in enumerate(row["v"]):
            if voice[1]:
                active = True
                per_voice.setdefault(voice_index, {"first": row["f"], "last": row["f"], "frames": 0})
                per_voice[voice_index]["last"] = row["f"]
                per_voice[voice_index]["frames"] += 1
        if active:
            sounding_frames += 1
            if first_sound is None:
                first_sound = row["f"]
    return {
        "first_recorded_frame": start_frame,
        "last_recorded_frame": last_frame,
        "first_sounding_frame_recorded": first_sound,
        "last_sounding_frame_recorded": last_sound_frame,
        "frames_with_any_voice_sounding": sounding_frames,
        "voices": dict(("v%d" % key, per_voice[key]) for key in sorted(per_voice)),
        "still_playing_at_window_end": last_frame is not None and last_sound_frame is not None
                                        and last_frame - last_sound_frame < 120,
        "note": ("'still playing at window end' means some voice sounded within 120 emulated frames of "
                 "the last recorded frame, i.e. the song had not gone quiet before the window ended"),
    }


def build_sweep_record(previous, current, frame0, frame1, ctx, baseline="previous_sweep"):
    runs = diff_runs(previous, current, merge_gap=8)
    changed_pages = [page for page in range(0x100)
                     if previous[page * 0x100:(page + 1) * 0x100] != current[page * 0x100:(page + 1) * 0x100]]
    changed_bytes = sum(1 for a, b in zip(previous, current) if a != b)
    echo_start = ctx["echo"]["start"]
    echo_end = ctx["echo"]["end"]
    echo_changed = 0
    inside_payload = 0
    outside_payload = 0
    payload_runs = []
    outside_runs = []
    for lo, hi in runs:
        hits = slots_intersecting(lo, hi, ctx["slots"])
        if lo < echo_end and hi > echo_start:
            echo_changed += min(hi, echo_end) - max(lo, echo_start)
        if hits:
            inside_payload += hi - lo
            if len(payload_runs) < MAX_RUNS_PER_SWEEP:
                payload_runs.append({"lo": lo, "hi": hi, "bytes": hi - lo, "slots": hits,
                                     "classes": classes_for_range(lo, hi, ctx)})
        else:
            outside_payload += hi - lo
            if len(outside_runs) < MAX_RUNS_PER_SWEEP:
                outside_runs.append({"lo": lo, "hi": hi, "bytes": hi - lo,
                                     "classes": classes_for_range(lo, hi, ctx),
                                     "echo_explained": classes_for_range(lo, hi, ctx) == ["echo"]})
    return {
        "f0": frame0, "f1": frame1, "baseline": baseline,
        "changed_bytes": changed_bytes, "changed_pages": changed_pages,
        "echo_bytes_changed": echo_changed,
        "runs_total": len(runs),
        "runs_in_payload": len(payload_runs),
        "runs_outside_payload": len(outside_runs),
        "runs": outside_runs,
        "payload_runs": payload_runs,
        "dropped_runs": max(0, (len(runs) - MAX_RUNS_PER_SWEEP * 2)),
    }


def aggregate_sweeps(sweeps, ctx):
    """Aggregate the per-sweep diffs: which ranges changed in how many sweeps, split by class."""
    class_bytes = {}
    class_counts = {}
    page_counts = {}
    range_counts = {}
    range_echo = {}
    range_slots = {}
    for sweep in sweeps:
        for run in sweep["runs"] + sweep["payload_runs"]:
            key = (run["lo"], run["hi"])
            range_counts[key] = range_counts.get(key, 0) + 1
            range_echo[key] = run.get("echo_explained") or run["classes"] == ["echo"]
            if "slots" in run:
                range_slots[key] = run["slots"]
            for name in run["classes"]:
                class_bytes[name] = class_bytes.get(name, 0) + run["bytes"]
                class_counts[name] = class_counts.get(name, 0) + 1
        for page in sweep["changed_pages"]:
            page_counts[page] = page_counts.get(page, 0) + 1
    total = max(1, len(sweeps))
    hot_pages = sorted(page for page, count in page_counts.items() if count >= max(2, total * 0.5))
    top_ranges = sorted(range_counts.items(), key=lambda item: -item[1])[:80]
    return {
        "sweeps": len(sweeps),
        "changed_bytes_by_class": dict(sorted(class_bytes.items())),
        "run_count_by_class": dict(sorted(class_counts.items())),
        "hot_pages": hot_pages,
        "page_change_counts": dict((str(page), page_counts[page]) for page in sorted(page_counts)),
        "top_changed_ranges": [
            {"lo": lo, "hi": hi, "bytes": hi - lo, "sweeps_changed": count,
             "echo_explained": range_echo.get((lo, hi)),
             "payload_slots": range_slots.get((lo, hi), []),
             "classes": classes_for_range(lo, hi, ctx)}
            for (lo, hi), count in top_ranges
        ],
        "note": ("a range that changed in every sweep is a continuously written region; hot_pages lists "
                 "pages that changed in at least half of the sweeps (the echo ring and the driver's own "
                 "state qualify and are named in the report)"),
    }


def scheme_notes():
    return [
        "The first emulated frames after a .spc restore hold frozen voices that belong to no song "
        "(docs/48 section 2), so --discard-frames defaults to 60. A SHORT fixture (a 2-4 s sound effect) "
        "must pass --discard-frames 0: the tool then records from the first emulated frame it can observe "
        "(there is no full-ARAM read before the first row, because such a read costs about 7 frames). The "
        "discarded frames' ENVX/SRCN, when any, are in window.boot_transient_frames, and "
        "window.first_recorded_frame is the first frame any slot evidence is recorded from.",
        "A DIR entry is only a sample if its BRR walk terminates: the walk is 9-byte blocks until the "
        "header's bit 0 (END) is set, capped at 0x400 blocks; unterminated entries are listed in "
        "aram_map.unterminated_slots and their bytes are not read.",
        "The spans are walked in the SNAPSHOT's ARAM, not in the live image: the S-DSP echo ring has "
        "overwritten the BRR headers of any stale DIR entry that points into it, so a live walk truncates "
        "those chains (measured on `999 Voice of Lavos`: slot 34 is 1,449 bytes in the snapshot and 18 "
        "bytes walked live). aram_map.live_walk_differences lists every slot where the two walks disagree.",
        "FF6/FF5 DIR pages hold stale entries past the slots a song loads; payload.changed_ranges "
        "names the ARAM region of every changed byte (zero_page/stack/below_dir_page/dir_page/echo/"
        "data_area), so an entry aliasing the driver's own variables is not reported as a streamed sample.",
        "A slot whose payload span intersects the S-DSP echo ring (ESA/EDL) is marked echo_overlap: its "
        "bytes are read and its change count is reported, but the bytes themselves are the hardware's "
        "echo output, so they are not stored as sample states and its voice audibility is not claimed.",
        "The survey samples the full state as fast as the MCP allows (mean_frame_delta says how "
        "contiguous it was); a change interval measured there is an upper bound on the true interval "
        "because sampling is sparse. The focus pass replays the window and reads the changed slots every "
        "frame, which is where exact per-frame payload states and true update rates come from.",
        "Every wait is bounded: --wall-budget bounds the capture loop, --timeout-seconds bounds the "
        "emulator (the launcher's watcher stops only the pid it started), the MCP socket has a 10 s "
        "timeout, and the tool stops its own pid and verifies port 12345 is free before returning.",
        "Full-ARAM sweeps exclude nothing: the echo ring, the driver image and the zero page are all in "
        "the diff, and every changed range says whether it is inside the echo ring and which DIR payload "
        "spans (if any) it intersects.",
    ]


def aggregate_arguments(args):
    return args


# ---------------------------------------------------------------------------------------------
# focus
# ---------------------------------------------------------------------------------------------
def focus_one(survey_path, args):
    with open(survey_path, "r", encoding="utf-8") as handle:
        survey = json.load(handle)
    if survey.get("mode") != "survey":
        raise RuntimeError("%s is not a survey capture" % survey_path)
    fixture = survey["fixture"]
    spc_path = fixture["path"]
    spc = read_spc_file(spc_path)
    if spc["sha256"] != fixture["sha256"]:
        raise RuntimeError("the fixture file changed since the survey (%s)" % spc_path)
    slug = ct.slugify(os.path.splitext(os.path.basename(spc_path))[0])
    out_path = os.path.join(args.out_dir, slug + ".focus.json")
    os.makedirs(args.out_dir, exist_ok=True)
    launch_log = os.path.join(args.out_dir, slug + ".focus.launch.log")
    problems = []
    survey_window = survey["window"]
    start_frame = survey_window["first_recorded_frame"] or args.discard_frames
    end_frame = survey_window["last_recorded_frame"] or (start_frame + args.frames)
    # choose slots
    candidates = survey["payload"]["focus_candidates"]
    if args.focus_slots is not None:
        wanted = set(args.focus_slots)
        candidates = [candidate for candidate in candidates if candidate["slot"] in wanted]
        missing = wanted - set(candidate["slot"] for candidate in candidates)
        if missing:
            problems.append("focus slots %s are not animated non-echo candidates in the survey"
                            % sorted(missing))
    # drop echo-overlapping spans and cap the read cost
    chosen = []
    dropped = []
    used = 0
    for candidate in sorted(candidates, key=lambda item: item["length"]):
        if candidate["kind"] in ("echo",) or candidate.get("echo_overlap"):
            dropped.append({"slot": candidate["slot"], "reason": "echo ring"})
            continue
        if used + candidate["length"] > args.max_focus_bytes:
            dropped.append({"slot": candidate["slot"],
                            "reason": "over --max-focus-bytes (%d)" % args.max_focus_bytes})
            continue
        chosen.append(candidate)
        used += candidate["length"]
    chosen.sort(key=lambda item: item["slot"])
    if not chosen:
        print(json.dumps({"fixture": os.path.basename(spc_path), "mode": "focus",
                          "focused_slots": [], "dropped": dropped,
                          "note": "the survey found no animated sample-area payload to focus on",
                          "survey": survey_path}, indent=1))
        return 0
    run = MesenRun(spc_path, args.timeout_seconds, launch_log)
    with run:
        mcp = run.mcp
        state0 = ct.wait_for_loaded(mcp)
        connect_frame = int(state0.get("frame_count") or 0)
        pin = run.pin_trace()
        dsp0 = mcp.read(MEM_DSP, 0, 128)
        dir_page0 = dsp0[0x5D] << 8
        dir0 = b"".join(mcp.read_batch([(MEM_RAM, dir_page0, 0x100),
                                        (MEM_RAM, dir_page0 + 0x100, 0x100)]))
        ctx = parse_aram_map(spc["aram"], dir0, dsp0)
        # a focus slot's span comes from the survey (the live DIR may have been repointed since)
        focus_entries = []
        for candidate in chosen:
            survey_slot = None
            for record in survey["payload"]["slots"]:
                if record["slot"] == candidate["slot"]:
                    survey_slot = record
                    break
            if survey_slot is None:
                problems.append("survey has no record for focus slot %d" % candidate["slot"])
                continue
            focus_entries.append({
                "slot": candidate["slot"], "start": survey_slot["start"],
                "loop": survey_slot["loop"], "length": survey_slot["length"],
                "kind": survey_slot["kind"],
            })
        union = union_ranges((entry["start"], entry["start"] + entry["length"])
                             for entry in focus_entries)
        mapping = {}
        for entry in focus_entries:
            lo = entry["start"]
            hi = lo + entry["length"]
            for uindex, (rlo, rhi) in enumerate(union):
                if rlo <= lo and hi <= rhi:
                    mapping[entry["slot"]] = (uindex, lo - rlo, entry["length"])
                    break
        reads, range_reads = union_reads(union)
        trackers = {}
        for entry in focus_entries:
            slot_lookup_entry = {"slot": entry["slot"], "start": entry["start"],
                                 "loop": entry["loop"], "length": entry["length"],
                                 "kind": entry["kind"], "echo_overlap": False}
            trackers[entry["slot"]] = SlotTracker(slot_lookup_entry, spc["aram"],
                                                  max_state_hex=args.max_state_hex)
        focus_order = [entry["slot"] for entry in focus_entries]
        rows = []
        wall_start = time.perf_counter()
        last_frame = None
        first_recorded = None
        stop_reason = None
        stalled = 0
        dir_page = ctx["dir_page"]
        prev_dir = dir0
        wall_deadline = time.time() + args.wall_budget
        while True:
            if time.time() > wall_deadline:
                stop_reason = "wall_budget"
                break
            frame = mcp.frame()
            if frame is None:
                stalled += 1
                if stalled > 1000:
                    problems.append("get_state never reported a frame counter")
                    stop_reason = "no_frame_count"
                    break
                time.sleep(0.002)
                continue
            if last_frame is not None and frame <= last_frame:
                continue
            last_frame = frame
            if frame < start_frame:
                continue
            if frame > end_frame:
                stop_reason = "survey_window_end"
                break
            batch = [(MEM_DSP, 0, 128),
                     (MEM_RAM, dir_page, 0x100), (MEM_RAM, dir_page + 0x100, 0x100)]
            batch.extend((MEM_RAM, address, size) for address, size in reads)
            buffers = mcp.read_batch(batch)
            dsp_now = buffers[0]
            dir_now = buffers[1] + buffers[2]
            frame_end = mcp.frame() or frame
            observed = gather_from(buffers[3:], range_reads, mapping)
            row = {"f": frame, "e": frame_end, "v": voice_tuple(dsp_now),
                   "s": [0] * len(focus_order), "d": 0,
                   "g": [dsp_now[0x2D], dsp_now[0x3D], dsp_now[0x4D], dsp_now[0x6C],
                         dsp_now[0x7C]],
                   "w": round((time.perf_counter() - wall_start) * 1000.0, 1)}
            if dir_now != prev_dir:
                row["d"] = 1
                prev_dir = dir_now
            for position, slot in enumerate(focus_order):
                row["s"][position] = trackers[slot].observe(frame, observed[slot], ctx)
            rows.append(row)
            if first_recorded is None:
                first_recorded = frame
            if args.progress_every and len(rows) % args.progress_every == 0:
                print("  ... frame %d, %d focus samples" % (frame, len(rows)), flush=True)
        window_last = rows[-1]["f"] if rows else None
        window_wall_seconds = time.perf_counter() - wall_start
        aram_end = full_sweep(mcp)
        dsp_end = mcp.read(MEM_DSP, 0, 128)
    problems.extend(run.problems)

    if not rows:
        problems.append("no frames were sampled")
        stop_reason = stop_reason or "no_samples"
    focus_frame_numbers = [row["f"] for row in rows]
    focus_deltas = [b - a for a, b in zip(focus_frame_numbers, focus_frame_numbers[1:])]
    focus_mean_delta = (sum(focus_deltas) / len(focus_deltas)) if focus_deltas else None
    slot_records = []
    for entry in focus_entries:
        tracker = trackers[entry["slot"]]
        record = add_static_representative(tracker.summary(ctx, []))
        record["survey_verdict"] = next((item["verdict"] for item in survey["payload"]["slots"]
                                         if item["slot"] == entry["slot"]), None)
        record["first_sampled_frame"] = tracker.first_sampled
        record["last_sampled_frame"] = tracker.last_sampled
        record["rate_aliased"] = bool(focus_mean_delta is not None and focus_mean_delta > 1.1)
        if focus_mean_delta is not None:
            record["rate_note"] = ("per-frame focus: the mean sample interval is %.3f emulated frames, so "
                                   "an interval of 1 is one emulated frame at 60.0988 Hz" % focus_mean_delta)
        slot_records.append(record)
    # voice usage in the focus window
    for record in slot_records:
        players = voice_usage(rows, {"slots": [{"slot": record["slot"], "start": record["start"],
                                                "length": record["length"]}],
                                     "readable_slots": []})
        record["voices_played"] = players.get(record["slot"], [])
        series = []
        change_frames = set(record["change_frames"])
        for row in rows:
            if row["f"] not in change_frames:
                continue
            voices_now = [{"voice": index, "srcn": voice[0], "envx": voice[1], "pitch": voice[2]}
                          for index, voice in enumerate(row["v"]) if voice[0] == record["slot"]]
            series.append({"frame": row["f"], "voices": voices_now})
            if len(series) >= 240:
                break
        record["voice_series_at_changes"] = series
    # determinism against the survey: same frame -> same voice rows and same payload state hashes
    determinism = compare_replay(survey, rows, slot_records)
    deltas = focus_deltas
    delta_histogram = {}
    for delta in deltas:
        key = str(delta)
        delta_histogram[key] = delta_histogram.get(key, 0) + 1
    result = {
        "kind": "streamed-sample-capture",
        "format": 1,
        "tool": "tools/capture_streamed_sample.py",
        "mode": "focus",
        "survey": os.path.abspath(survey_path),
        "fixture": fixture,
        "parameters": {
            "start_frame": start_frame, "end_frame": max(end_frame, window_last or end_frame),
            "wall_budget_seconds": args.wall_budget, "timeout_seconds": args.timeout_seconds,
            "max_focus_bytes": args.max_focus_bytes, "max_state_hex": args.max_state_hex,
        },
        "window": {
            "connect_frame": connect_frame, "first_recorded_frame": first_recorded,
            "last_recorded_frame": window_last, "frames_covered": (
                window_last - first_recorded + 1) if rows else 0,
            "emulated_seconds": round(((window_last - first_recorded + 1) / FPS) if rows else 0.0, 3),
            "wall_seconds": round(window_wall_seconds, 3),
            "emulated_fps": round(((window_last - first_recorded + 1) / window_wall_seconds)
                                  if rows and window_wall_seconds else 0.0, 1),
            "samples": len(rows), "stop_reason": stop_reason,
            "frame_delta_histogram": dict(sorted(delta_histogram.items(), key=lambda item: int(item[0]))),
            "mean_frame_delta": round(sum(deltas) / len(deltas), 3) if deltas else None,
            "pin_apu_trace": pin,
        },
        "focus_slots": focus_order,
        "dropped_slots": dropped,
        "payload": {
            "slots": slot_records,
            "payload_sha256_by_slot": dict((str(record["slot"]), {
                "start": record["start"], "loop": record["loop"], "length": record["length"],
                "spc_payload_sha256": record["spc_payload_sha256"],
                "static_payload_sha256": record.get("static_payload_sha256"),
                "distinct_states": record["distinct_states"],
                "state_sha256": [state.get("sha256") for state in (record.get("states") or [])],
            }) for record in slot_records),
        },
        "determinism": determinism,
        "identity": {
            "final_image_sha256": payload_hash(aram_end),
            "start_dsp_hex": dsp0.hex(),
            "dir_change_frames": [row["f"] for row in rows if row["d"]],
            "final_dsp_hex": dsp_end.hex(),
        },
        "voice_rows": rows,
        "launch": {
            "command": run.command, "returncode": run.launch_info.get("returncode"),
            "headless": run.launch_info.get("headless"), "pid": run.pid,
            "stop": getattr(run, "stop_result", None),
        },
        "problems": problems,
        "ok": not problems,
        "rows_legend": {"f": "first emulated frame observed", "e": "frame count when the capture's last "
                        "read returned", "v": "8 voices x [srcn, envx, pitch, voll, volr]",
                        "s": "payload state index per slot in focus_slots", "d": "1 when the DIR page "
                        "changed at this frame",
                        "g": "[PMON, NON, EON, FLG, ENDX] at this frame",
                        "w": "wall-clock milliseconds since the recording loop started"},
        "notes": [
            "focus mode replays the survey's window on a fresh instance; determinism compares the two "
            "runs' voice rows and payload state hashes at the frames both sampled",
            "every row here reads the focused payload spans on every observed emulated frame, so the "
            "change intervals and the update rate are frame-exact when mean_frame_delta is ~1",
        ],
    }
    with open(out_path, "w", encoding="utf-8") as handle:
        json.dump(result, handle, indent=1)
    print(json.dumps({
        "fixture": os.path.basename(spc_path), "mode": "focus", "out": out_path,
        "frames": [first_recorded, window_last], "samples": len(rows),
        "mean_frame_delta": result["window"]["mean_frame_delta"],
        "stop_reason": stop_reason,
        "slots": [{"slot": record["slot"], "verdict": record["verdict"],
                   "distinct_states": record["distinct_states"],
                   "update_rate_hz": record["update_rate_hz"],
                   "interval_mean": (record["intervals"] or {}).get("mean")}
                  for record in slot_records],
        "determinism": determinism,
        "problems": problems,
    }, indent=1))
    return 0 if not problems else 1


def compare_replay(survey, rows, slot_records):
    """Compare the focus replay against the survey at the frames both sampled."""
    survey_rows = {}
    for row in survey["voice_rows"]:
        survey_rows[row["f"]] = row
    survey_states = {}
    for record in survey["payload"]["slots"]:
        if record["echo_overlap"]:
            continue
        survey_states[record["slot"]] = [state["sha"] for state in record["states"]]
    focus_states = {}
    focus_position = {}
    for index, record in enumerate(slot_records):
        focus_position[record["slot"]] = index
        if record["echo_overlap"]:
            continue
        focus_states[record["slot"]] = [state["sha"] for state in record["states"]]
    common = 0
    voice_match = 0
    state_slots_compared = 0
    state_match = 0
    for row in rows:
        other = survey_rows.get(row["f"])
        if other is None:
            continue
        common += 1
        if other["v"] == row["v"]:
            voice_match += 1
        for position, slot in enumerate(survey["payload"]["slot_order_sample"]):
            if slot not in focus_states:
                continue
            focus_index = focus_position.get(slot)
            if focus_index is None:
                continue
            survey_state = survey_states[slot][other["s"][position]]
            focus_state = focus_states[slot][row["s"][focus_index]]
            state_slots_compared += 1
            if survey_state == focus_state:
                state_match += 1
    return {
        "common_frames": common,
        "voice_rows_identical": voice_match,
        "voice_rows_mismatched": common - voice_match,
        "payload_state_checks": state_slots_compared,
        "payload_state_matches": state_match,
        "note": ("MEASURED, this is why the check exists: the replay is NOT frame-locked. An identical-"
                 "pattern two-run probe matched 89 of 261 voice rows at the same frame_count (34%) while "
                 "the DIR page matched 261/261, because the emulator's sub-frame phase between the SNES "
                 "frame boundary and the SPC700's writes is not reproduced between runs. So a survey frame "
                 "number cannot be joined to a focus frame number; within ONE run every observed frame is "
                 "captured once, and that is what the interval/rate evidence uses"),
    }


# ---------------------------------------------------------------------------------------------
# arguments
# ---------------------------------------------------------------------------------------------
def parse_args(argv):
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--spc", action="append", default=None,
                        help=".spc fixture for survey mode; repeat for several (one Mesen instance per "
                             "file, sequentially). The path is passed to the launcher as -Rom.")
    parser.add_argument("--out-dir", default=os.path.join(REPO, "scratch", "stream"),
                        help="output directory for <slug>.json (default scratch/stream)")
    parser.add_argument("--frames", type=int, default=7200,
                        help="survey window in emulated frames after --discard-frames (default 7200 = "
                             "about 2 emulated minutes)")
    parser.add_argument("--discard-frames", type=int, default=60,
                        help="first emulated frame trusted after a .spc restore; earlier frames hold "
                             "frozen voices that belong to no song (default 60)")
    parser.add_argument("--aram-every", type=int, default=30,
                        help="read all 64 KiB ARAM every N emulated frames (default 30)")
    parser.add_argument("--silence-stop", type=int, default=600,
                        help="stop when no voice has sounded for this many emulated frames after music "
                             "started (0 disables; default 600 = 10 s)")
    parser.add_argument("--wall-budget", type=float, default=240.0,
                        help="wall-clock bound for one capture loop in seconds (default 240)")
    parser.add_argument("--timeout-seconds", type=int, default=900,
                        help="bound for the Mesen instance passed to mesen_launch.ps1 (must exceed "
                             "--wall-budget plus startup; default 900)")
    parser.add_argument("--focus-from", default=None,
                        help="focus mode: replay the survey JSON's window and read only its animated "
                             "sample slots every frame")
    parser.add_argument("--focus-slots", default=None,
                        help="comma list of DIR slots to focus on (default: every animated non-echo slot "
                             "in the survey)")
    parser.add_argument("--max-focus-bytes", type=int, default=16384,
                        help="cap on the focused payload bytes read per frame (default 16384)")
    parser.add_argument("--max-state-hex", type=int, default=DEFAULT_MAX_STATE_HEX,
                        help="cap in bytes on the payload hex kept per animated slot (default %d)"
                             % DEFAULT_MAX_STATE_HEX)
    parser.add_argument("--keep-going", action="store_true",
                        help="survey the remaining fixtures when one fails")
    parser.add_argument("--progress-every", type=int, default=600,
                        help="print a progress line every N samples (0 disables; default 600)")
    args = parser.parse_args(argv)
    if args.focus_slots is not None:
        try:
            args.focus_slots = set(int(part) for part in args.focus_slots.split(",") if part.strip())
        except ValueError:
            parser.error("--focus-slots takes comma-separated decimal slot numbers")
    if args.focus_from:
        if args.spc:
            parser.error("--focus-from replays the survey's own fixture; do not pass --spc")
    elif not args.spc:
        parser.error("either --spc (survey) or --focus-from (focus) is required")
    if args.timeout_seconds <= 60:
        parser.error("--timeout-seconds must be at least 61")
    if args.wall_budget <= 0 or args.wall_budget > args.timeout_seconds - 60:
        parser.error("--wall-budget must be positive and at most --timeout-seconds - 60 (the launcher's "
                     "watcher stops the emulator at --timeout-seconds, so the bound must outlast the run)")
    if args.frames < 1:
        parser.error("--frames must be at least 1")
    if args.aram_every < 1:
        parser.error("--aram-every must be at least 1")
    return args


def main(argv):
    args = parse_args(argv)
    if ct.port_listening(PORT):
        print("capture_streamed_sample: port %d is already listening; refusing to start a second "
              "instance (nothing is killed)" % PORT, file=sys.stderr)
        return 4
    if args.focus_from is None:
        for path in args.spc:
            resolved = path if os.path.isabs(path) else os.path.join(REPO, path)
            if not os.path.isfile(resolved):
                print("capture_streamed_sample: file not found: %s" % resolved, file=sys.stderr)
                return 2
    if args.focus_from:
        if not os.path.isfile(args.focus_from):
            print("capture_streamed_sample: survey file not found: %s" % args.focus_from, file=sys.stderr)
            return 2
        try:
            return focus_one(args.focus_from, args)
        except PortBusy as error:
            print("capture_streamed_sample: %s" % error, file=sys.stderr)
            return 4
        except (OSError, RuntimeError) as error:
            print("capture_streamed_sample: FAIL - %s" % error, file=sys.stderr)
            return 2
    failures = 0
    for spc_path in args.spc:
        if not os.path.isabs(spc_path):
            spc_path = os.path.join(REPO, spc_path)
        if not os.path.isfile(spc_path):
            print("capture_streamed_sample: FAIL - file not found: %s" % spc_path, file=sys.stderr)
            failures += 1
            if not args.keep_going:
                return 2
            continue
        try:
            code = survey_one(spc_path, args)
        except PortBusy as error:
            print("capture_streamed_sample: %s" % error, file=sys.stderr)
            return 4
        except (OSError, RuntimeError) as error:
            print("capture_streamed_sample: FAIL - %s: %s"
                  % (os.path.basename(spc_path), error), file=sys.stderr)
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
    sys.exit(main(sys.argv[1:]))
