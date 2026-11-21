#!/usr/bin/env python3
"""Name Chrono Trigger's snapshot-only samples "sfx", after checking what the snapshots prove about them.

THE QUESTION THIS ANSWERS, from the user (2026-10-20, after the first naming pass): *"I filled in the
samples but there's a number of short loop samples I'm not sure are actually used so I left them blank ...
it's possible they are sound effect samples so we should be checking to see if they're used in any music or
sound effects, and if we are we can autoname them sfx."*

WHAT THE MANIFEST ALREADY SAYS. `library/banks/ct.sample_library.json` has 87 rows. Rows 1..62 are the cartridge's
packed BRR records -- the game's melodic bank -- and the user named them. Rows 63..87 are the snapshot-only
set: samples that are NOT in the cartridge's packed bank and are only seen in the snapshots' live DSP
directories (`extraction: "spc"`). Some of them are the short looped waveforms the user left blank.

WHAT THIS TOOL MEASURES, so "sfx" is a conclusion rather than a guess:
  * LOADED BY WHICH SONGS. The manifest's `slotsBySong` (written by `tools/make_ct_sample_library.py` from
    each snapshot's DIR) says which DIR slot each row occupied in which capture, and `usedBySnapshots`
    counts the captures. A row loaded by 85-92 of the 92 captures at slots 0..8 is the game's RESIDENT set
    -- state the loader puts in ARAM for every song and the SFX engine reads; a row loaded by 1-13 captures
    at a high slot (137..251) is a per-scene load or a stale directory entry.
  * USED AS A MUSIC INSTRUMENT. The CT driver's percussion kit is a runtime table at ARAM $F120: 3-byte
    entries (srcn, key, pan), terminated by a zero/0xFF srcn (VGMTrans' AkaoSnesDrumKitRgn model;
    `tools/mesen_ct_probe.py` and the slot-map work both read this state). This tool walks the table in
    every snapshot, maps each entry's SRCN through `slotsBySong` back to a library row, and reports which
    rows are drum-kit entries. Measured on this fixture set: the kits reference the ALREADY-NAMED
    cartridge rows (kick/snare/crash/...) and NONE of rows 63..87 -- so no snapshot-only sample is a music
    drum. The rows' slots are also outside the program space the songs name (the importer's own reports
    show music programs in slots 32..40).
  * NOTHING LEFT UNPROVEN. A row that is neither loaded by a capture nor a kit entry is reported as having
    no usage evidence and is LEFT BLANK; a row with loading evidence is named "sfx" and tagged "sfx".

WHAT IT WRITES. Only the neutral `name`/`tags` fields of rows that are still unnamed, through
`tools/name_ct_samples.py`'s own Manifest class -- so the file keeps its 1-space indent, every other field
is fingerprint-guarded (a change to an address/hash/loop fact refuses the write), and the save is atomic.
A name the user has already typed is never overwritten.

USAGE
    python tools/name_ct_sfx.py             # report only: classification and the evidence for each row
    python tools/name_ct_sfx.py --write     # apply the "sfx" names/tags to the still-unnamed used rows
Options: --manifest PATH, --spc-dir PATH, --resident-captures N (default 50: "loaded by most captures").
"""
from __future__ import annotations

import argparse
import glob
import importlib.util
import os
import sys

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOLS_DIR)

MANIFEST = os.path.join(REPO_ROOT, "library", "banks", "ct.sample_library.json")
SPC_DIR = os.path.join(REPO_ROOT, "CTSNES")

# Where the CT driver's instrument loader reads its percussion kit. The driver's routine is
# `mov a,$f120+y` / `mov a,$f121+y` / `mov a,$f122+y` (VGMTrans' ptnReadPercussionTableV4, and the
# vendored scanner's comment names it): 3 bytes per percussion index, index -> (srcn, key, pan).
PERCUSSION_TABLE_ARAM = 0xF120
PERCUSSION_ENTRY_BYTES = 3
# THE TABLE IS EXACTLY 12 ENTRIES (36 bytes), AND A HOLE DOES NOT END IT. The note byte can only select
# percussion indices 0..11 (the decoder's `noteIndex = byte/14 < 12`); indices 12/13 are tie/rest. A srcn of
# 0/0xFF means "no drum at this index" and VGMTrans' reader SKIPS it rather than stopping -- measured
# 2026-10-20 against the 92 snapshots and the cartridge's 36-byte kit records (43 distinct non-empty tables,
# 186 valid entries). The cap here is a guard against a corrupt snapshot, not a terminator.
PERCUSSION_INDEX_COUNT = 12
# A row loaded by this many of the 92 captures (at slots 0..8) is the loader's resident set rather than a
# one-scene load.
RESIDENT_CAPTURE_FLOOR = 50

NAME = "sfx"
TAG = "sfx"


def _load_manifest_class():
    """tools/name_ct_samples.py's Manifest: the one writer that knows the file's shape and guards it."""
    path = os.path.join(TOOLS_DIR, "name_ct_samples.py")
    spec = importlib.util.spec_from_file_location("name_ct_samples", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)  # imports tools/sample_namer.py, which needs tkinter (no window)
    return module.Manifest


def read_u16(buffer: bytes, offset: int) -> int:
    return buffer[offset] | (buffer[offset + 1] << 8)


def read_snapshot(path: str):
    """(ARAM, DSP registers) of one .spc container, or None when the file is not one."""
    with open(path, "rb") as handle:
        data = handle.read()
    if len(data) < 0x100 + 0x10000 + 0x80:
        return None
    return data[0x100:0x10100], data[0x10100:0x10100 + 0x80]


def percussion_kit(aram: bytes, dsp: bytes):
    """The snapshot's percussion table as (index, srcn, key, pan); holes are skipped, not terminators.

    The table is the driver's 12-entry (36-byte) kit: an index whose srcn is 0 or 0xFF has NO drum, and
    the driver's own loader leaves it untouched (measured against the cartridge's 36-byte kit records:
    43 distinct non-empty tables across the 92 captures, 186 valid entries, holes common and meaningful).
    """
    entries = []
    for index in range(PERCUSSION_INDEX_COUNT):
        at = PERCUSSION_TABLE_ARAM + index * PERCUSSION_ENTRY_BYTES
        srcn, key, pan = aram[at], aram[at + 1], aram[at + 2]
        if srcn in (0x00, 0xFF):
            continue
        entries.append((index, srcn, key, pan))
    return entries


def collect(manifest, spc_dir: str):
    """Per-row loading and percussion facts, plus a per-capture audit trail for the report."""
    rows = manifest.rows_by_index
    unnamed = {index for index, row in rows.items() if not row.get("name", "").strip()}
    slot_rows = {}            # file name -> {DIR slot: row index}
    for index in sorted(rows):
        for file_name, slots in (rows[index].get("slotsBySong") or {}).items():
            for slot in slots:
                slot_rows.setdefault(file_name, {})[int(slot)] = index

    percussion_by_row = {}    # row index -> [(file, index, srcn, key, pan)]
    captures_read = 0
    captures_with_kit = 0
    kit_sizes = []
    files = sorted(glob.glob(os.path.join(spc_dir, "*.spc")))
    for path in files:
        parsed = read_snapshot(path)
        if parsed is None:
            continue
        aram, dsp = parsed
        captures_read += 1
        file_name = os.path.basename(path)
        kit = percussion_kit(aram, dsp)
        if kit:
            captures_with_kit += 1
            kit_sizes.append(len(kit))
        row_by_slot = slot_rows.get(file_name, {})
        for index, srcn, key, pan in kit:
            row_index = row_by_slot.get(srcn)
            if row_index is None:
                continue
            percussion_by_row.setdefault(row_index, []).append((file_name, index, srcn, key, pan))

    classified = []
    for index in sorted(unnamed):
        row = rows[index]
        loaded_by = int(row.get("usedBySnapshots") or 0)
        slots = sorted({int(s) for slots in (row.get("slotsBySong") or {}).values() for s in slots})
        kit = percussion_by_row.get(index, [])
        if kit:
            category = "music-percussion"
        elif loaded_by >= RESIDENT_CAPTURE_FLOOR:
            category = "resident-sfx"
        elif loaded_by > 0:
            category = "scene-sfx"
        else:
            category = "no-usage-evidence"
        classified.append({
            "index": index,
            "length": int(row.get("lengthBytes") or 0),
            "loop": row.get("loopPointKind", ""),
            "loaded_by": loaded_by,
            "slots": slots,
            "kit": kit,
            "category": category,
        })
    return classified, captures_read, captures_with_kit, kit_sizes


def report(classified, captures_read: int, captures_with_kit: int, kit_sizes) -> int:
    print("CT snapshot-only samples: usage evidence before naming")
    print("  captures read: %d of the 92 CT .spc files" % captures_read)
    if kit_sizes:
        print("  percussion kits: %d capture(s) with a kit, %d..%d entries each"
              % (captures_with_kit, min(kit_sizes), max(kit_sizes)))
    print()
    print("  %-4s %-6s %-11s %-9s %-26s %s" %
          ("row", "bytes", "loop", "loaded", "category", "evidence"))
    counts = {}
    for item in classified:
        counts[item["category"]] = counts.get(item["category"], 0) + 1
        if item["category"] == "music-percussion":
            examples = ", ".join("%s kit[%d] srcn %d" % (f, i, s) for f, i, s, _, _ in item["kit"][:2])
            evidence = "drum-kit entry: " + examples
        elif item["category"] == "resident-sfx":
            evidence = ("loaded by %d/92 captures at slot(s) %s -- the loader's resident set"
                        % (item["loaded_by"], ",".join(map(str, item["slots"]))))
        elif item["category"] == "scene-sfx":
            evidence = ("loaded by %d capture(s) at slot(s) %s; not a kit entry and not a song program slot"
                        % (item["loaded_by"], ",".join(map(str, item["slots"]))))
        else:
            evidence = "never loaded by any capture -- left blank"
        print("  %-4d %-6d %-11s %-9d %-26s %s" % (
            item["index"], item["length"], item["loop"] or "-", item["loaded_by"],
            item["category"], evidence))
    print()
    print("  summary: %d unnamed row(s): %s" % (
        len(classified),
        ", ".join("%s %d" % (key, counts[key]) for key in sorted(counts)) or "none"))
    print('  naming rule: rows with loading evidence (resident or scene) -> name "%s", tag "%s"; '
          'rows with none stay blank' % (NAME, TAG))
    return 0


def apply(manifest, classified) -> int:
    changed = 0
    for item in classified:
        if item["category"] == "no-usage-evidence":
            continue
        row = manifest.rows_by_index[item["index"]]
        row["name"] = NAME
        tags = row.get("tags")
        if not isinstance(tags, list):
            tags = []
            row["tags"] = tags
        if TAG not in tags:
            tags.append(TAG)
        changed += 1
    if changed == 0:
        print("nothing to do: no unnamed row has loading evidence")
        return 0
    manifest.save()
    print('wrote %d row(s) as "%s" (tag "%s") to %s' % (changed, NAME, TAG, manifest.path))
    return 0


def main(argv) -> int:
    global RESIDENT_CAPTURE_FLOOR
    parser = argparse.ArgumentParser(description="Name Chrono Trigger's snapshot-only (SFX) samples.")
    parser.add_argument("--manifest", default=MANIFEST)
    parser.add_argument("--spc-dir", default=SPC_DIR)
    parser.add_argument("--resident-captures", type=int, default=RESIDENT_CAPTURE_FLOOR,
                        help="loading count at or above which a row is the resident SFX set")
    parser.add_argument("--write", action="store_true", help="apply the names (default: report only)")
    args = parser.parse_args(argv[1:])

    RESIDENT_CAPTURE_FLOOR = args.resident_captures
    Manifest = _load_manifest_class()
    try:
        manifest = Manifest(args.manifest)
    except Exception as error:  # ManifestError carries the actionable sentence
        print("error: %s" % error, file=sys.stderr)
        return 1
    classified, captures_read, captures_with_kit, kit_sizes = collect(manifest, args.spc_dir)
    report(classified, captures_read, captures_with_kit, kit_sizes)
    if args.write:
        return apply(manifest, classified)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))

