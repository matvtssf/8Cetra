#!/usr/bin/env python3
"""vgmtrans_check.py - measure what VGMTrans makes of an SPC, and compare two MIDIs.

WHY THIS EXISTS
    The user's verification demand was: "if it works, you should be able to use VGMTrans
    to extract the song to midi and you can check to see if the export was successful."
    This script is that check, made repeatable. It runs a locally built VGMTrans CLI on a
    .spc snapshot, then reads the exported Standard MIDI File(s) with nothing but the
    Python standard library and reports the numbers that tell a good decode from a bad one.

WHAT IT MEASURES (and why each number matters)
    tracks        MIDI MTrk chunks in the file. VGMTrans writes one per decoded AKAO track,
                  so a header with eight track pointers should give eight tracks (some empty).
    notes         note-on events with velocity > 0, per track and total. A "jumbled" AKAO
                  decode almost always changes this number: desynced command parsing eats
                  note bytes as operands or turns operands into notes.
    channels      MIDI channels used per track. VGMTrans assigns one per AKAO track; a track
                  that jumps channels mid-song means the decoder changed instrument context.
    first/second  absolute tick of the first two events in the file. These expose a wrong
    event tick    PPQN/tempo or a track that starts at a bad byte offset: the two known-good
                  FF4 songs and a correct re-export start their note streams at the same ticks.
    tempo         the MIDI set_tempo meta events as BPM. FF4's driver timer gives VGMTrans a
                  fixed BPM; a different BPM means the decoder read the wrong timer constant
                  (or a different format fingerprint).
    duration      last event tick, so a decode that stops early (first End opcode reached when
                  parsing got desynced) shows up as a short file.

USAGE
    # 1. Run VGMTrans on one or more .spc files, then measure the MIDIs it wrote.
    python tools/vgmtrans_check.py convert --cli scratch\\vgmtrans-build\\src\\ui\\cli\\Release\\vgmtrans-cli.exe ^
        -o scratch\\vgmtrans-work\\out_good "FF4SNES\\01 The Prelude.spc"

    # 2. Just measure existing MIDI files.
    python tools/vgmtrans_check.py midi scratch\\vgmtrans-work\\out_good\\*.mid

    # 3. Compare a reference MIDI against a candidate (note count + first/second event ticks
    #    + per-track table + tempo). Exit code 1 when the headline numbers differ.
    python tools/vgmtrans_check.py compare reference.mid candidate.mid

    The VGMTrans CLI is located with --cli, else $VGMTRANS_CLI, else it is looked up as
    "vgmtrans-cli" on PATH. No third-party Python packages are used.
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
from collections import Counter


# ----------------------------------------------------------------------------
# Standard MIDI File reader (stdlib only)
# ----------------------------------------------------------------------------

def _read_varlen(data, pos):
    """Read a MIDI variable-length quantity; return (value, new_pos)."""
    value = 0
    while True:
        if pos >= len(data):
            raise ValueError("truncated variable-length quantity")
        b = data[pos]
        pos += 1
        value = (value << 7) | (b & 0x7F)
        if not (b & 0x80):
            return value, pos


def _bpm(us_per_quarter):
    if us_per_quarter <= 0:
        return 0.0
    return 60000000.0 / us_per_quarter


def parse_midi(path):
    """Parse a Standard MIDI File. Returns a dict of the numbers this checker reports."""
    with open(path, "rb") as f:
        data = f.read()

    if len(data) < 14 or data[0:4] != b"MThd":
        raise ValueError("%s: not a Standard MIDI File (no MThd header)" % path)

    header_len = struct.unpack(">I", data[4:8])[0]
    fmt, ntracks, division = struct.unpack(">HHH", data[8:14])
    pos = 8 + header_len

    tracks = []
    global_ticks = []  # (tick, order_index) for the first-events report
    tempos = []        # (tick, bpm, us_per_quarter)
    order = 0

    for track_index in range(ntracks):
        if data[pos:pos + 4] != b"MTrk":
            raise ValueError("%s: expected MTrk for track %d at offset %d, found %r"
                             % (path, track_index, pos, data[pos:pos + 4]))
        chunk_len = struct.unpack(">I", data[pos + 4:pos + 8])[0]
        chunk = data[pos + 8:pos + 8 + chunk_len]
        pos += 8 + chunk_len

        tick = 0
        i = 0
        running_status = None
        notes = 0
        note_events = []   # (tick, pitch, velocity) for note-ons
        channels = set()
        event_count = 0
        name = ""
        programs = []
        first_event_tick = None
        last_tick = 0

        while i < len(chunk):
            delta, i = _read_varlen(chunk, i)
            tick += delta

            if i >= len(chunk):
                break
            status = chunk[i]

            if status == 0xFF:  # meta event
                i += 1
                meta_type = chunk[i]
                i += 1
                mlen, i = _read_varlen(chunk, i)
                payload = chunk[i:i + mlen]
                i += mlen
                if meta_type == 0x03 and not name:
                    name = payload.decode("latin-1", "replace").strip()
                elif meta_type == 0x51 and mlen == 3:
                    us = (payload[0] << 16) | (payload[1] << 8) | payload[2]
                    tempos.append((tick, _bpm(us), us))
                event_count += 1
            elif status in (0xF0, 0xF7):  # sysex
                i += 1
                slen, i = _read_varlen(chunk, i)
                i += slen
                event_count += 1
            else:
                if status & 0x80:
                    running_status = status
                    i += 1
                else:
                    if running_status is None:
                        raise ValueError("%s: running status with no prior status at track %d"
                                         % (path, track_index))
                    status = running_status

                kind = status & 0xF0
                channel = status & 0x0F
                channels.add(channel)

                if kind in (0xC0, 0xD0):  # program change / channel pressure: 1 data byte
                    data1 = chunk[i]
                    i += 1
                    if kind == 0xC0:
                        programs.append(data1)
                    event_count += 1
                elif kind in (0x80, 0x90, 0xA0, 0xB0, 0xE0):  # 2 data bytes
                    data1 = chunk[i]
                    data2 = chunk[i + 1]
                    i += 2
                    event_count += 1
                    if kind == 0x90 and data2 > 0:
                        notes += 1
                        note_events.append((tick, data1, data2))
                        if first_event_tick is None:
                            first_event_tick = tick
                    if kind == 0x80 and first_event_tick is None:
                        first_event_tick = tick
                else:
                    raise ValueError("%s: bad status 0x%02X in track %d at offset %d"
                                     % (path, status, track_index, i - 1))

            if first_event_tick is None:
                first_event_tick = tick
            global_ticks.append((tick, order))
            order += 1
            last_tick = max(last_tick, tick)

        tracks.append({
            "index": track_index,
            "name": name,
            "notes": notes,
            "note_events": note_events,
            "channels": sorted(channels),
            "events": event_count,
            "first_event_tick": 0 if first_event_tick is None else first_event_tick,
            "last_tick": last_tick,
            "programs": programs,
        })

    global_ticks.sort(key=lambda t: (t[0], t[1]))
    first_ticks = [t for t, _ in global_ticks[:2]]

    return {
        "path": path,
        "format": fmt,
        "tracks": tracks,
        "division": division,
        "tempos": tempos,
        "total_notes": sum(t["notes"] for t in tracks),
        "total_events": sum(t["events"] for t in tracks),
        "first_two_event_ticks": first_ticks,
        "duration_ticks": max((t["last_tick"] for t in tracks), default=0),
    }


# ----------------------------------------------------------------------------
# Reporting
# ----------------------------------------------------------------------------

def describe(info):
    """Return a human-readable multi-line description of one parsed MIDI."""
    lines = []
    name = os.path.basename(info["path"])
    lines.append("FILE          %s" % name)
    lines.append("format %d, %d track chunk(s), division %d ticks/quarter"
                 % (info["format"], len(info["tracks"]), info["division"]))
    lines.append("total notes   %d" % info["total_notes"])
    lines.append("total events  %d" % info["total_events"])
    lines.append("duration      %d ticks" % info["duration_ticks"])
    lines.append("first/second event ticks  %s"
                 % (info["first_two_event_ticks"] if info["first_two_event_ticks"] else "none"))
    if info["tempos"]:
        bpm_list = ", ".join("%.2f BPM @ tick %d" % (bpm, tick)
                             for tick, bpm, _ in info["tempos"])
        lines.append("tempo         %s" % bpm_list)
    else:
        lines.append("tempo         (none - default 120 BPM assumed)")
    lines.append("")
    lines.append("  %-5s %-24s %6s %5s %8s %10s %10s"
                 % ("trk", "name", "notes", "chans", "events", "firstTick", "lastTick"))
    for t in info["tracks"]:
        lines.append("  %-5d %-24s %6d %5s %8d %10d %10d"
                     % (t["index"],
                        (t["name"] or "-")[:24],
                        t["notes"],
                        ",".join(str(c) for c in t["channels"]) or "-",
                        t["events"],
                        t["first_event_tick"],
                        t["last_tick"]))
    return "\n".join(lines)


def note_signature(info):
    """(track, tick, pitch) note-on tuples, used to check whether two MIDIs share a note stream."""
    out = []
    for t in info["tracks"]:
        for tick, pitch, _vel in t["note_events"]:
            out.append((t["index"], tick, pitch))
    return out


def compare(a_info, b_info):
    """Print headline deltas between a reference MIDI and a candidate MIDI."""
    lines = []
    lines.append("REFERENCE  %s" % os.path.basename(a_info["path"]))
    lines.append("CANDIDATE  %s" % os.path.basename(b_info["path"]))
    lines.append("")

    rows = [
        ("track chunks", len(a_info["tracks"]), len(b_info["tracks"])),
        ("total notes", a_info["total_notes"], b_info["total_notes"]),
        ("total events", a_info["total_events"], b_info["total_events"]),
        ("duration ticks", a_info["duration_ticks"], b_info["duration_ticks"]),
    ]
    for label, ref, cand in rows:
        flag = "" if ref == cand else "   <-- DIFFERS"
        lines.append("  %-16s reference=%-8s candidate=%-8s%s" % (label, ref, cand, flag))

    at = a_info["first_two_event_ticks"] or []
    bt = b_info["first_two_event_ticks"] or []
    flag = "" if at == bt else "   <-- DIFFERS"
    lines.append("  %-16s reference=%-8s candidate=%-8s%s"
                 % ("first 2 ev ticks", at, bt, flag))

    a_tempos = [round(bpm, 2) for _, bpm, _ in a_info["tempos"]]
    b_tempos = [round(bpm, 2) for _, bpm, _ in b_info["tempos"]]
    flag = "" if a_tempos == b_tempos else "   <-- DIFFERS"
    lines.append("  %-16s reference=%-20s candidate=%-20s%s"
                 % ("tempo BPM", a_tempos, b_tempos, flag))

    lines.append("")
    lines.append("  per-track notes:")
    lines.append("  %-5s %-10s %-10s" % ("trk", "reference", "candidate"))
    n = max(len(a_info["tracks"]), len(b_info["tracks"]))
    for i in range(n):
        a = a_info["tracks"][i]["notes"] if i < len(a_info["tracks"]) else "-"
        b = b_info["tracks"][i]["notes"] if i < len(b_info["tracks"]) else "-"
        marker = "" if a == b else "  <--"
        lines.append("  %-5d %-10s %-10s%s" % (i, a, b, marker))

    a_sig = note_signature(a_info)
    b_sig = note_signature(b_info)
    if a_sig or b_sig:
        common = Counter(a_sig) & Counter(b_sig)
        lines.append("")
        lines.append("  identical (track,tick,pitch) note-ons: %d of %d reference / %d candidate"
                     % (sum(common.values()), len(a_sig), len(b_sig)))
        if a_sig != b_sig:
            lines.append("  first 12 reference note-ons: %s" % (a_sig[:12],))
            lines.append("  first 12 candidate note-ons: %s" % (b_sig[:12],))

    same = (a_info["total_notes"] == b_info["total_notes"]
            and at == bt
            and a_tempos == b_tempos
            and len(a_info["tracks"]) == len(b_info["tracks"]))
    lines.append("")
    lines.append("VERDICT: %s" % ("MIDIs match on the headline numbers"
                                  if same else "MIDIs DIFFER on the headline numbers"))
    return "\n".join(lines), same


# ----------------------------------------------------------------------------
# VGMTrans runner
# ----------------------------------------------------------------------------

def find_cli(explicit):
    if explicit:
        return explicit
    env = os.environ.get("VGMTRANS_CLI")
    if env:
        return env
    found = shutil.which("vgmtrans-cli")
    if found:
        return found
    raise SystemExit("error: VGMTrans CLI not found; pass --cli <path-to-vgmtrans-cli.exe>")


def run_conversions(cli, inputs, outdir):
    """Run the VGMTrans CLI on inputs, writing MIDI/SF2/DLS into outdir. Returns (rc, text)."""
    os.makedirs(outdir, exist_ok=True)
    cmd = [cli] + list(inputs) + ["-o", outdir]
    print("$ %s" % " ".join('"%s"' % c if " " in c else c for c in cmd))
    proc = subprocess.run(cmd, capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    print(text.rstrip())
    print("VGMTrans exit code: %d" % proc.returncode)

    mids = sorted(
        os.path.join(outdir, f) for f in os.listdir(outdir)
        if f.lower().endswith(".mid")
    )
    # Only report MIDIs whose mtime was refreshed by this run is hard to know; report all.
    infos = []
    for mid in mids:
        try:
            info = parse_midi(mid)
        except ValueError as exc:
            print("error parsing %s: %s" % (mid, exc))
            continue
        infos.append(info)
        print("")
        print(describe(info))
    if not infos:
        print("\nNo MIDI files were produced in %s" % outdir)
    return proc.returncode, infos


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Run VGMTrans on SPC snapshots and measure/compare the exported MIDI.")
    sub = parser.add_subparsers(dest="command", required=True)

    p_convert = sub.add_parser("convert", help="run VGMTrans and measure the MIDIs it writes")
    p_convert.add_argument("inputs", nargs="+", help=".spc file(s) to convert")
    p_convert.add_argument("-o", "--outdir", required=True, help="output directory for MIDI/SF2/DLS")
    p_convert.add_argument("--cli", default=None, help="path to vgmtrans-cli executable")

    p_midi = sub.add_parser("midi", help="measure existing MIDI file(s)")
    p_midi.add_argument("inputs", nargs="+", help=".mid file(s)")

    p_cmp = sub.add_parser("compare", help="compare a reference MIDI against a candidate MIDI")
    p_cmp.add_argument("reference", help="reference .mid")
    p_cmp.add_argument("candidate", help="candidate .mid")

    args = parser.parse_args(argv)

    if args.command == "convert":
        cli = find_cli(args.cli)
        rc, infos = run_conversions(cli, args.inputs, args.outdir)
        return rc

    if args.command == "midi":
        for path in args.inputs:
            info = parse_midi(path)
            print(describe(info))
            print("")
        return 0

    if args.command == "compare":
        a = parse_midi(args.reference)
        b = parse_midi(args.candidate)
        text, same = compare(a, b)
        print(text)
        return 0 if same else 1

    return 2


if __name__ == "__main__":
    sys.exit(main())
