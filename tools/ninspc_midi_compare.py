# ninspc_midi_compare.py - the MIDI oracle comparison (the user's suggestion, 2026-10-23:
# "you can also export using VGMTrans' CLI and compare our imports to the midi files").
#
# WHAT IT COMPares: VGMTrans's NinSnes decode of an .spc, exported to MIDI by the CLI built from
# `scratch/ff6/vgmtrans_src/vgmtrans-master`, against 8Cetra's own decode of the same file (the
# LANDED source-byte model, read through the app's MCP `akseq_track`). Per track: note count,
# first note, pitch multiset, and tick spacing. The two decoders express time in different units
# (VGMTrans uses its own PPQN; we use N-SPC ticks), so the comparison is on RATIOS - intervals
# between successive note-on times normalised by the first interval - and on pitches exactly.
#
# Usage: python tools/ninspc_midi_compare.py <file.mid> <spc> [--mcp-port 43130]

import argparse
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(HERE))


def read_midi_notes(path):
    data = Path(path).read_bytes()
    assert data[:4] == b"MThd", "not a MIDI file"
    (header_len,) = struct.unpack(">I", data[4:8])
    fmt, ntrks, division = struct.unpack(">HHH", data[8:8 + header_len])
    pos = 8 + header_len
    notes = []  # (track_index, start_tick, end_tick, key)
    for ti in range(ntrks):
        assert data[pos:pos + 4] == b"MTrk", "expected MTrk"
        (length,) = struct.unpack(">I", data[pos + 4:pos + 8])
        chunk = data[pos + 8: pos + 8 + length]
        pos += 8 + length
        tick = 0
        running = None
        i = 0
        active = {}
        while i < len(chunk):
            # varlen delta
            delta = 0
            while True:
                b = chunk[i]
                i += 1
                delta = (delta << 7) | (b & 0x7F)
                if not (b & 0x80):
                    break
            tick += delta
            status = chunk[i]
            if status & 0x80:
                i += 1
                running = status
            else:
                status = running
            kind = status & 0xF0
            if kind == 0x90 or kind == 0x80:
                key, vel = chunk[i], chunk[i + 1]
                i += 2
                if kind == 0x90 and vel > 0:
                    active.setdefault(key, []).append(tick)
                else:
                    starts = active.get(key) or []
                    if starts:
                        start = starts.pop(0)
                        notes.append((ti, start, tick, key))
            elif kind in (0xC0, 0xD0):
                i += 1
            elif kind in (0x80, 0x90, 0xA0, 0xB0, 0xE0):
                i += 2
            elif status == 0xFF:
                i += 1
                meta_len = 0
                while True:
                    b = chunk[i]
                    i += 1
                    meta_len = (meta_len << 7) | (b & 0x7F)
                    if not (b & 0x80):
                        break
                i += meta_len
            elif status in (0xF0, 0xF7):
                meta_len = 0
                while True:
                    b = chunk[i]
                    i += 1
                    meta_len = (meta_len << 7) | (b & 0x7F)
                    if not (b & 0x80):
                        break
                i += meta_len
    return notes, division


def read_our_notes(spc, port):
    from akseq_mcp_client import spawn, terminate
    process, client, _ = spawn(Path(REPO / "build-ui" / "ui" / "akseq-qt.exe"),
                               ["--spc", str(Path(spc).resolve())], port, timeout=40)
    try:
        status = client.call("akseq_status", {})
        tracks = []
        for t in range(8):
            events = []
            offset = 0
            while True:
                page = client.call("akseq_track", {"track": t, "offset": offset, "limit": 512})
                batch = page.get("events", [])
                if not batch:
                    break
                events.extend(batch)
                if len(batch) < 512:
                    break
                offset = page.get("from", offset) + len(batch)
            tracks.append(events)
        return status, tracks
    finally:
        terminate(process)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("mid")
    parser.add_argument("spc")
    parser.add_argument("--mcp-port", type=int, default=43130)
    args = parser.parse_args()

    midi_notes, division = read_midi_notes(args.mid)
    status, tracks = read_our_notes(args.spc, args.mcp_port)
    print("status driver:", status.get("driver"), "notes:", status.get("note_count"))

    # Per MIDI track: notes, pitch multiset, and interval ratios of successive note-on times.
    by_track = {}
    for ti, start, end, key in midi_notes:
        by_track.setdefault(ti, []).append((start, key))
    print("\n== VGMTrans MIDI ==")
    midi_summary = {}
    for ti in sorted(by_track):
        evs = sorted(by_track[ti])
        keys = [k for _, k in evs]
        times = [t for t, _ in evs]
        uniq = sorted(set(times))
        intervals = [b - a for a, b in zip(uniq, uniq[1:]) if b - a > 0]
        base = intervals[0] if intervals else 1
        ratios = tuple(round(iv / base, 3) for iv in intervals[:8])
        midi_summary[ti] = {"count": len(evs), "pitches": keys, "ratios": ratios,
                            "first": evs[0][0], "span": uniq[-1] - uniq[0] if uniq else 0}
        print("  track %d: %d notes, pitch range %d..%d, interval ratios %s"
              % (ti, len(evs), min(keys) if keys else -1, max(keys) if keys else -1, ratios))

    print("\n== 8Cetra decode ==")
    for t, events in enumerate(tracks):
        notes = [e for e in events if e.get("category") == 0 and e.get("key", -1) >= 0]
        if not notes:
            continue
        keys = [e["key"] for e in notes]
        times = [e["tick"] for e in notes]
        uniq = sorted(set(times))
        intervals = [b - a for a, b in zip(uniq, uniq[1:]) if b - a > 0]
        base = intervals[0] if intervals else 1
        ratios = tuple(round(iv / base, 3) for iv in intervals[:8])
        print("  track %d: %d notes, pitch range %d..%d, interval ratios %s"
              % (t, len(notes), min(keys), max(keys), ratios))


if __name__ == "__main__":
    main()
