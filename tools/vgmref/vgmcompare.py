"""Compare VGMTrans' AKAO event walk (this directory's port) against psfinfo's.

  python tools/vgmref/vgmcompare.py "<song>.minipsf" [--max N] [--flow]
  python tools/vgmref/vgmcompare.py "<song>.minipsf" --summary
  python tools/vgmref/vgmcompare.py --sweep FF7PSF [--align-single-pass]

The reference side is `vgmref_akao.py`, transcribed from VGMTrans' AkaoSeq.cpp.
The "ours" side is `build/tools/psfinfo.exe --disasm`, i.e. this project's
decoder. Nothing here reads our decoder's source: the comparison is between two
separately produced event streams.

Tiers, in order of usefulness:
  T1  does our walk read the same bytes in the same order (offset + opcode)?
  T2  on the aligned pairs, are key / duration / delta the same?
  T3  are the tick *deltas* between events the same? (loop-model independent)
  T4  are absolute ticks the same? (differs once the reference unrolls a loop)

Our decoder deliberately records each byte once; VGMTrans re-reads a counted
loop `count` times. T1-T3 therefore compare against the reference's first-visit
events. `--align-single-pass` applies VGMTrans' parse rules but refuses to
re-read loop bodies (this project's model): a T1/T2 difference *there* is a
parse-level bug, while a difference only in unroll mode is the loop model.

Exit code 0 = no disagreement, 1 = divergence, 2 = tool/IO error.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import psf  # noqa: E402
import vgmref_akao as ref  # noqa: E402

TRACK_RE = re.compile(
    r"^track\s+(\d+)\s+offset \+0x([0-9A-Fa-f]+)\s+events\s+(\d+)\s+endTick\s+(-?\d+)\s*(.*)$")
EVENT_RE = re.compile(
    r"^\s+\+0x([0-9A-Fa-f]+)\s+op ([0-9A-Fa-f]{2})\s+(\S+)\s+tick\s+(\d+)\s*(.*)$")

BRANCH_OPS = {0xC8, 0xC9, 0xCA, 0xEE, 0xEF, 0xF0, 0xF1}


class OurEvent:
    __slots__ = ("offset", "opcode", "mnemonic", "tick", "key", "dur", "delta", "tail")

    def __init__(self, offset, opcode, mnemonic, tick, tail):
        self.offset = offset
        self.opcode = opcode
        self.mnemonic = mnemonic
        self.tick = tick
        self.tail = tail
        self.key = self.dur = self.delta = None
        m = re.search(r"key (-?\d+)\s+dur (-?\d+)\s+d (-?\d+)", tail)
        if m:
            self.key, self.dur, self.delta = (int(x) for x in m.groups())
        else:
            m = re.search(r"dur (-?\d+)\s+d (-?\d+)", tail)
            if m:
                self.dur, self.delta = (int(x) for x in m.groups())
            else:
                m = re.match(r"d (-?\d+)", tail)
                if m:
                    self.delta = int(m.group(1))


def run_psfinfo(psfinfo: Path, song: Path, max_events: int) -> tuple[dict, dict, str]:
    proc = subprocess.run([str(psfinfo), "--disasm", str(song), str(max_events)],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"psfinfo exited {proc.returncode}: {proc.stdout}{proc.stderr}")
    header, tracks = {}, {}
    cur = None
    for line in proc.stdout.splitlines():
        m = TRACK_RE.match(line)
        if m:
            cur = int(m.group(1))
            tracks[cur] = {"offset": int(m.group(2), 16), "events": int(m.group(3)),
                           "endTick": int(m.group(4)), "term": m.group(5).strip(), "ev": []}
            continue
        if line.startswith("    ..."):
            continue
        m = EVENT_RE.match(line)
        if m and cur is not None:
            tracks[cur]["ev"].append(
                OurEvent(int(m.group(1), 16), int(m.group(2), 16), m.group(3),
                         int(m.group(4)), m.group(5).strip()))
            continue
        if ":" in line and not line.startswith(" "):
            k, v = line.split(":", 1)
            header[k.strip()] = v.strip()
    return header, tracks, proc.stdout


def load_reference(song: Path, version: str, max_events: int, seq_offset=None,
                   single_pass: bool = False):
    image, order = psf.flatten(song)
    offs = psf.find_akao(image)
    if not offs:
        raise RuntimeError(f"no AKAO signature in the flattened image of {song.name}")
    off = offs[0] if seq_offset is None else seq_offset
    info = ref.parse_akaofile(image, off, version=version)
    tracks = ref.walk_sequence(image, info, max_events=max_events, single_pass=single_pass)
    return image, order, info, tracks


def note_value_mismatch(o: OurEvent, r: ref.Event) -> str | None:
    if o.key is not None and r.category == "note":
        if o.key != r.key or o.dur != r.dur or o.delta != r.delta:
            return (f"note ours key {o.key} dur {o.dur} d {o.delta} | "
                    f"ref key {r.key} dur {r.dur} d {r.delta}")
    elif o.dur is not None and r.category == "tie":
        if o.dur != r.dur or o.delta != r.delta:
            return f"tie ours dur {o.dur} d {o.delta} | ref dur {r.dur} d {r.delta}"
    elif o.delta is not None and r.category == "rest":
        if o.delta != r.delta:
            return f"rest ours d {o.delta} | ref d {r.delta}"
    return None


def analyze(song: Path, psfinfo: Path, max_events: int, version: str,
            single_pass: bool):
    image, order, info, rtracks = load_reference(song, version, max_events,
                                                 single_pass=single_pass)
    header, otracks, raw = run_psfinfo(psfinfo, song, max_events)
    rows = {}
    for t in sorted(otracks):
        ours = otracks[t]["ev"]
        ref_all = rtracks[t - 1].events if t - 1 < len(rtracks) else []
        ref_new = [e for e in ref_all if e.is_new]
        n = min(len(ours), len(ref_new))
        t1bad = next(((i, ours[i], ref_new[i]) for i in range(n)
                      if ours[i].offset != ref_new[i].offset
                      or ours[i].opcode != ref_new[i].opcode), None)
        t2bad = next(((i, ours[i], ref_new[i], note_value_mismatch(ours[i], ref_new[i]))
                      for i in range(n)
                      if note_value_mismatch(ours[i], ref_new[i]) is not None), None)
        t1count = sum(1 for i in range(n) if ours[i].offset != ref_new[i].offset
                      or ours[i].opcode != ref_new[i].opcode)
        t3bad = next(((i, ours[i + 1].tick - ours[i].tick, ref_new[i + 1].tick - ref_new[i].tick)
                      for i in range(n - 1)
                      if ours[i + 1].tick - ours[i].tick != ref_new[i + 1].tick - ref_new[i].tick), None)
        t4bad = next((i for i in range(n) if ours[i].tick != ref_new[i].tick), None)
        keydiff = next(((i, ours[i].key, ref_new[i].key) for i in range(n)
                        if ours[i].key is not None and ref_new[i].category == "note"
                        and ours[i].key != ref_new[i].key), None)
        back = [b for b in rtracks[t - 1].branches if b.decision == "backjump"]
        rows[t] = {
            "ours": ours, "ref_all": ref_all, "ref_new": ref_new, "n": n,
            "t1bad": t1bad, "t2bad": t2bad, "t1count": t1count, "t3bad": t3bad,
            "t4bad": t4bad, "keydiff": keydiff, "backedges": back,
            "deficit": (ref_new[n - 1].tick - ours[n - 1].tick) if n else 0,
            "endTick": otracks[t]["endTick"], "term": otracks[t]["term"],
        }
    return {"image": image, "order": order, "info": info, "rtracks": rtracks,
            "header": header, "otracks": otracks, "rows": rows, "raw": raw}


def fmt_ours(e: OurEvent) -> str:
    return f"+0x{e.offset:X} op {e.opcode:02X} {e.mnemonic} tick {e.tick} {e.tail}"


def fmt_ref(e: ref.Event) -> str:
    return (f"+0x{e.offset:X} op {e.opcode:02X} {e.name} tick {e.tick} "
            f"key {e.key} dur {e.dur} d {e.delta} {e.detail}")


def print_detail(res, args) -> int:
    info = res["info"]
    print(f"song        : {args.song.name}")
    print(f"flattened   : {len(res['image'])} bytes at VMA 0x{psf.PSF_BASE:08X}")
    for o in res["order"]:
        print(f"  layer     : {o}")
    print(f"AKAO        : +0x{info.offset:X} vma 0x{psf.PSF_BASE + info.offset:08X} "
          f"id={info.id} size=0x{info.size:X} reverb={info.reverb_type} "
          f"timestamp={info.timestamp} version={info.version}")
    print(f"tracks      : {len(info.tracks)} (bits 0x{info.track_bits:06X})")
    print(f"reference   : VGMTrans-derived walk, READMODE_ADD_TO_UI semantics"
          + ("  [ALIGN MODE: single-pass traversal, parse-difference attribution only]"
             if args.align_single_pass else ""))
    print(f"ours        : {res['header'].get('sequence', '?')} "
          f"tracks={len(res['otracks'])}")

    disagreements = 0
    for t, row in sorted(res["rows"].items()):
        ours, ref_new, n = row["ours"], row["ref_new"], row["n"]
        ref_all = row["ref_all"]
        print(f"\n--- track {t}  ours {len(ours)} events (endTick {row['endTick']}, "
              f"{row['term']}) | ref {len(ref_all)} visits = {len(ref_new)} first-visit "
              f"+ {len(ref_all) - len(ref_new)} repeat | deficit {row['deficit']} ticks")

        if row["t1bad"] is None:
            print(f"    T1 decode order : IDENTICAL over {n} first-visit events (offset+opcode)")
        else:
            disagreements += 1
            i, o, r = row["t1bad"]
            print(f"    T1 FIRST DECODE DIVERGENCE at index {i} ({row['t1count']} mismatched):")
            print(f"       ours: {fmt_ours(o)}")
            print(f"       ref : {fmt_ref(r)}")
            for k in range(max(0, i - args.context), min(n, i + args.context + 1)):
                mark = "  <<<" if k == i else ""
                print(f"       {k:5d} ours {fmt_ours(ours[k])}")
                print(f"             ref  {fmt_ref(ref_new[k])}{mark}")

        if row["t2bad"] is None:
            print(f"    T2 event values : IDENTICAL (key/dur/delta on all {n} aligned events)")
        else:
            disagreements += 1
            i, o, r, msg = row["t2bad"]
            print(f"    T2 FIRST VALUE DIVERGENCE at index {i}: {msg}")
            print(f"       ours: {fmt_ours(o)}")
            print(f"       ref : {fmt_ref(r)}")

        if row["t3bad"] is None:
            print(f"    T3 tick deltas  : IDENTICAL over {max(n - 1, 0)} steps")
        else:
            disagreements += 1
            i, od, rd = row["t3bad"]
            print(f"    T3 FIRST TICK-DELTA DIVERGENCE after index {i} "
                  f"(+{od} ours vs +{rd} ref):")
            print(f"       ours {fmt_ours(ours[i])} -> {fmt_ours(ours[i+1])}")
            print(f"       ref  {fmt_ref(ref_new[i])} -> {fmt_ref(ref_new[i+1])}")

        if row["t4bad"] is None:
            print("    T4 absolute tick: identical on every aligned event")
        else:
            i = row["t4bad"]
            print(f"    T4 absolute tick: first differs at index {i} "
                  f"(ours tick {ours[i].tick} vs ref tick {ref_new[i].tick})")
        print(f"    timeline deficit: {row['deficit']} ticks at the last aligned event "
              f"(ours {ours[n-1].tick if n else 0}, ref {ref_new[n-1].tick if n else 0})")

        if row["backedges"]:
            b0 = row["backedges"][0]
            print(f"    reference counted-loop back-edges: {len(row['backedges'])} "
                  f"(first at +0x{b0.offset:X} tick {b0.tick} count {b0.count} "
                  f"-> +0x{b0.dest:X})")
        rb = res["rtracks"][t - 1].branches
        if rb:
            print("    reference branch decisions:")
            for b in (rb if args.flow else rb[:12]):
                print(f"      0x{b.offset:X} {b.name:16s} tick {b.tick:<6d} count {b.count:<4d} "
                      f"dest +0x{b.dest:X} layer {b.loop_layer} counter {b.loop_counter} "
                      f"-> {b.decision} ({b.reason})")
            if not args.flow and len(rb) > 12:
                print(f"      ... {len(rb) - 12} more (use --flow)")
        ob = [e for e in ours if e.opcode in BRANCH_OPS]
        if ob:
            print("    our branch/loop events:")
            for e in (ob if args.flow else ob[:12]):
                print(f"      0x{e.offset:X} op {e.opcode:02X} {e.mnemonic:16s} tick {e.tick:<6d} "
                      f"{e.tail}")
            if not args.flow and len(ob) > 12:
                print(f"      ... {len(ob) - 12} more (use --flow)")

    if args.out:
        out = args.out
        if out.is_dir():
            out = out / (args.song.stem.replace(" ", "_") + ".vgmref.csv")
        out.parent.mkdir(parents=True, exist_ok=True)
        with out.open("w", encoding="utf-8", newline="\n") as fh:
            fh.write(ref.csv_header())
            for tr in res["rtracks"]:
                for e in tr.events:
                    fh.write(e.as_row() + "\n")
        print(f"\nreference CSV written to {out}")

    print(f"\nresult: {'DIVERGENCE FOUND' if disagreements else 'no divergence'} "
          f"({disagreements} reported)")
    return 1 if disagreements else 0


def print_summary(res, label: str) -> int:
    bad = 0
    print(f"\n{'track':>5} {'oursEv':>6} {'endTick':>8} {'refVis':>7} {'rep':>6} "
          f"{'T1bad':>5} {'T2bad':>5} {'T3bad':>5} {'T4bad':>5} {'deficit':>8} "
          f"{'loops':>5}  first divergence")
    for t, row in sorted(res["rows"].items()):
        n = row["n"]
        t2count = 0
        if row["t2bad"] is not None:
            t2count = sum(1 for i in range(n)
                          if note_value_mismatch(row["ours"][i], row["ref_new"][i]) is not None)
        first = []
        if row["t1bad"] is not None:
            i, o, r = row["t1bad"]
            first.append(f"T1 idx {i}: ours +0x{o.offset:X} op {o.opcode:02X} vs "
                         f"ref +0x{r.offset:X} op {r.opcode:02X}")
        if row["t2bad"] is not None:
            i, o, r, msg = row["t2bad"]
            first.append(f"T2 idx {i} +0x{o.offset:X}: {msg}")
        if row["t3bad"] is not None and not first:
            i, od, rd = row["t3bad"]
            first.append(f"T3 after idx {i}: +{od} vs +{rd} ticks (tick "
                         f"{row['ours'][i].tick} -> ours {row['ours'][i+1].tick} / "
                         f"ref {row['ref_new'][i+1].tick})")
        if row["t4bad"] is not None and not first:
            i = row["t4bad"]
            first.append(f"T4 idx {i}: ours tick {row['ours'][i].tick} vs "
                         f"ref {row['ref_new'][i].tick} "
                         f"(at +0x{row['ref_new'][i].offset:X})")
        if row["t1bad"] or row["t2bad"] or row["t3bad"] or row["t4bad"]:
            bad += 1
        print(f"{t:>5} {len(row['ours']):>6} {row['endTick']:>8} {len(row['ref_all']):>7} "
              f"{len(row['ref_all'])-len(row['ref_new']):>6} "
              f"{'DIVERGE' if row['t1bad'] else 'ok':>5} "
              f"{(t2count if t2count else ('DIVERGE' if row['t2bad'] else 'ok')):>5} "
              f"{'DIVERGE' if row['t3bad'] else 'ok':>5} "
              f"{'DIVERGE' if row['t4bad'] else 'ok':>5} {row['deficit']:>8} "
              f"{len(row['backedges']):>5}  {'; '.join(first) if first else '-'}")
    print(f"\nresult[{label}]: {'DIVERGENCE FOUND' if bad else 'no divergence'} "
          f"({bad} track(s))")
    return 1 if bad else 0


def do_sweep(args) -> int:
    psfinfo = args.psfinfo if args.psfinfo.is_absolute() else Path.cwd() / args.psfinfo
    files = sorted(args.sweep.glob("*.minipsf"))
    if not files:
        print(f"error: no .minipsf under {args.sweep}", file=sys.stderr)
        return 2
    hits = 0
    print(f"sweep of {len(files)} file(s) under {args.sweep} "
          f"[{'single-pass alignment' if args.align_single_pass else 'VGMTrans unroll'} mode]")
    for f in files:
        res = analyze(f, psfinfo, args.max, args.version, args.align_single_pass)
        rows = res["rows"]
        t1 = [(t, r) for t, r in sorted(rows.items()) if r["t1bad"]]
        t2 = [(t, r) for t, r in sorted(rows.items()) if r["t2bad"]]
        if not t1 and not t2:
            continue
        hits += 1
        print(f"\n{f.name}  id={res['info'].id} tracks={len(rows)}")
        for t, r in t1:
            i, o, rr = r["t1bad"]
            print(f"  track {t:>2} T1 {r['t1count']} mismatched; first at idx {i}: "
                  f"ours +0x{o.offset:X} op {o.opcode:02X} {o.mnemonic} tick {o.tick} | "
                  f"ref +0x{rr.offset:X} op {rr.opcode:02X} {rr.name} tick {rr.tick}")
        for t, r in t2:
            i, o, rr, msg = r["t2bad"]
            n2 = sum(1 for k in range(r["n"])
                     if note_value_mismatch(r["ours"][k], r["ref_new"][k]) is not None)
            print(f"  track {t:>2} T2 {n2} mismatched; first at idx {i} +0x{o.offset:X} "
                  f"op {o.opcode:02X}: {msg}  [tick {o.tick}, op {o.opcode:02X}]")
    print(f"\nsweep result: {hits} of {len(files)} file(s) with a parse-level divergence")
    return 1 if hits else 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("song", type=Path, nargs="?")
    ap.add_argument("--sweep", type=Path, default=None,
                    help="compare every *.minipsf under this directory")
    ap.add_argument("--max", type=int, default=4000,
                    help="events per track to compare (default 4000)")
    ap.add_argument("--psfinfo", type=Path, default=Path("build/tools/psfinfo.exe"))
    ap.add_argument("--version", default=ref.VERSION_1_0, choices=ref.VERSION_ORDER)
    ap.add_argument("--align-single-pass", action="store_true",
                    help="apply VGMTrans' parse rules without re-reading loop bodies "
                         "(this project's model): isolates PARSE differences from "
                         "loop-model differences. Not the reference; see vgmref_akao.py")
    ap.add_argument("--flow", action="store_true", help="print the full branch table")
    ap.add_argument("--context", type=int, default=4)
    ap.add_argument("--out", type=Path, default=None,
                    help="write the reference CSV here (or a directory)")
    ap.add_argument("--summary", action="store_true", help="one line per track")
    args = ap.parse_args(argv)

    psfinfo = args.psfinfo if args.psfinfo.is_absolute() else Path.cwd() / args.psfinfo
    if not psfinfo.exists():
        print(f"error: {psfinfo} not found", file=sys.stderr)
        return 2

    if args.sweep:
        return do_sweep(args)
    if args.song is None:
        ap.error("a song or --sweep is required")

    res = analyze(args.song, psfinfo, args.max, args.version, args.align_single_pass)
    if args.summary:
        return print_summary(res, "single-pass align" if args.align_single_pass else "unroll")
    return print_detail(res, args)


if __name__ == "__main__":
    raise SystemExit(main())
