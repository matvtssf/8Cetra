#!/usr/bin/env python3
"""Generate the Chrono Trigger ROM import slot map and song-title tables from the game fixtures.

WHY THESE TWO HEADERS EXIST. The CT cartridge is the authority for a song's BYTES, but it does not say
which samples the game's loader had put in which S-DSP slot when a song played, where the loops were, or
how each slot was tuned. The 92 `CTSNES/*.spc` snapshots are that oracle: each was captured while the
game played one song, so its live DSP directory and the driver's per-slot tuning table record exactly
what the S-DSP was told. This generator matches every ROM song to the snapshot that plays it, reads the
snapshot's loaded sample chain under the same rules the C++ import path uses, and bakes the result:

  * core/include/akseq/codec/snes/ct_rom_slot_map_generated.h   -- per-song slot plan, with the BRR
    payload's cartridge offset, its loop point in BRR bytes, the raw per-slot tuning word, and the two
    flags the import path needs (looped, resident).
  * core/include/akseq/codec/snes/ct_rom_song_titles_generated.h -- the song title from the matched
    canonical snapshot's ID666 header, plus that snapshot's filename, so a UI can name a ROM song.

WHAT IS MEASURED (and re-checked on every run -- a mismatch is an error, not a warning):
  * The ROM's V4 song-header scan (the same predicate as `v4HeaderAt` in akao_snes_v4_rom.cpp) finds 95
headers. Songs 1..82 are real; index 0 and the last 12 (83..94) are garbage headers kept as
placeholders.
  * 82 ROM songs match a snapshot, for 90 (song, snapshot) pairs: 89 byte-identical and one pair
    (song 50 / "314 Last Battle.spc") whose track region differs in exactly 8 relocated 2-byte absolute
    pointers (16 bytes) by the same delta 0x8015. 13 headers match nothing; the two snapshot files that
    match nothing are "999 Ozzie Laugh.spc" and "999 Unknown Fanfare.spc".
  * The cartridge's packed sample bank is 62 length-prefixed BRR records in the region
    0x7730D..0xA8ACC. The snapshots also load resident SFX samples that live elsewhere in the ROM
    (the contiguous run at 0x740B6 and a few tiny blocks whose bytes recur); those rows are marked
    `resident` and located with `bytes.find`, which is exact by construction.
  * Exactly two chain payloads exist nowhere in the cartridge (an 18-byte and a 9-byte one); they cost
    exactly 7 songs one omitted row each, and are listed in both headers and the report.

USAGE (no positional arguments; fixtures are gitignored and present on the development machine):
    python tools/make_ct_rom_slot_map.py
    python tools/make_ct_rom_slot_map.py --rom PATH --spc-dir DIR --library PATH
    python tools/make_ct_rom_slot_map.py --out PATH --titles-out PATH --json PATH --report PATH

Outputs are deterministic: running twice produces byte-identical files. Nothing under scratch/ is read
at generation time; `scratch/ct/ct_rom_map.json` from an earlier analysis round is NOT an input.
"""
from __future__ import annotations

import argparse
import glob
import hashlib
import importlib.util
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXTURES = os.path.join(ROOT, "CTSNES")
DEFAULT_ROM = os.path.join(FIXTURES, "Chrono Trigger (USA).sfc")
DEFAULT_LIBRARY = os.path.join(ROOT, "library", "banks", "ct.sample_library.json")
DEFAULT_SPC_DIR = FIXTURES
DEFAULT_OUT = os.path.join(ROOT, "core", "include", "akseq", "codec", "snes",
                           "ct_rom_slot_map_generated.h")
DEFAULT_TITLES_OUT = os.path.join(ROOT, "core", "include", "akseq", "codec", "snes",
                                  "ct_rom_song_titles_generated.h")
DEFAULT_JSON = os.path.join(ROOT, "scratch", "ct", "ct_rom_plan.json")
DEFAULT_REPORT = os.path.join(ROOT, "scratch", "ct", "ct_slot_map_report.txt")

# .spc layout: 0x100-byte container header, then the 64 KiB ARAM image, then the 0x80-byte DSP registers.
SPC_HEADER_BYTES = 0x100
SPC_ARAM_BYTES = 0x10000
SPC_DSP_OFFSET = SPC_HEADER_BYTES + SPC_ARAM_BYTES
SPC_DSP_BYTES = 0x80
SPC_MIN_SIZE = SPC_DSP_OFFSET + SPC_DSP_BYTES
SPC_TITLE_OFFSET = 0x2E
SPC_TITLE_BYTES = 32
SPC_SONG_HEADER_ARAM = 0x2000  # the V4 header the driver keeps at ARAM $2000 in CT
SPC_TRACK_REGION_ARAM = 0x2024
SPC_DIR_REG_PAGE = 0x5D
SPC_ECHO_REG_PAGE = 0x6D

# The common import floor. `buildSnesAutoBankForImport` skips any sample that decodes to fewer than
# kAutoMinPcmSamples (32) PCM frames; S-DSP BRR blocks are 16 frames each, so that floor is one 9-byte
# block (16 frames). The `.spc` slot bank never turns such a chain entry into an articulation.
MIN_PLAN_PAYLOAD_BYTES = 18
EXPECTED_SKIPPED_SHORT = ((4, 1), (14, 2), (22, 1), (34, 1), (41, 1), (44, 1), (65, 1), (70, 1))

# The V4 header predicate's bounds (`v4HeaderAt` in akao_snes_v4_rom.cpp).
V4_HEADER_BYTES = 0x24
V4_MIN_SPAN = 0x10

# The instrument-loader fingerprint (`findV4InstrumentTables` in ff6_spc_encode.cpp).
INSTRUMENT_LOADER_PREFIX = bytes((0x1C, 0xFD, 0xF6, 0x00))
INSTRUMENT_LOADER_BYTES = 24

# The product forbids non-ASCII output; generated headers are ASCII by contract.
MAX_HEADER_LINE = 120

# ---- the fixture's expected identities; any delta is a hard failure -----------------------------
EXPECTED_ROM_BYTES = 4 * 1024 * 1024
EXPECTED_SNAPSHOT_FILES = 92
EXPECTED_HEADER_COUNT = 95
EXPECTED_MATCHED_SONGS = tuple(range(1, 83))
EXPECTED_UNMATCHED_SONGS = (0,) + tuple(range(83, 95))
EXPECTED_PAIR_COUNT = 90
EXPECTED_EXACT_PAIRS = 89
EXPECTED_RELOCATED_PAIRS = 1
EXPECTED_RELOCATED_SONG = 50
EXPECTED_RELOCATED_SNAPSHOT = "314 Last Battle.spc"
EXPECTED_RELOCATED_DELTA = 0x8015
EXPECTED_RELOCATED_CHANGING_BYTES = 16
EXPECTED_NEVER_MATCHED_FILES = ("999 Ozzie Laugh.spc", "999 Unknown Fanfare.spc")
EXPECTED_SONG24_SNAPSHOT = "102 Chrono Trigger.spc"
EXPECTED_SONG24_TITLE = "Chrono Trigger"
# The refined canonical-capture rule's expected outcome for every capture-annotated family: the plain
# base capture must win over the ripper's "(Extended)"/"(Variant N)"/"(No Water)"/"(Faster)" take.
EXPECTED_CANONICAL_CHOICES = (
    (13, "205 Lavos' Theme.spc", "Lavos' Theme"),
    (24, "102 Chrono Trigger.spc", "Chrono Trigger"),
    (45, "204 People Without Hope.spc", "People Without Hope"),
    (47, "216 Underground Sewer.spc", "Underground Sewer"),
    (52, "999 Lavos Stirs.spc", "Lavos Stirs"),
)
# A baked title may keep parentheses only where they are part of the rip's track name: the Blackbird
# pair, whose only captures ARE "(Inside)" and "(Outside)".
EXPECTED_PARENTHESIZED_TITLES = ((25, "Blackbird (Inside)"), (26, "Blackbird (Outside)"))
EXPECTED_CART_RECORDS = 62
EXPECTED_CART_REGION = (0x7730D, 0xA8ACC)  # [region start, region end) in the cartridge image
EXPECTED_CART_FIRST_RECORD = 0x7730D
EXPECTED_CART_PAYLOAD_BYTES = 202563
EXPECTED_LIBRARY_ROWS = 87
EXPECTED_LIBRARY_COUNTS = {"snapshotsRead": 92, "cartridgeRecords": 62, "snapshotOnly": 25,
                           "samples": 87}
EXPECTED_PWM_SNAPSHOTS = 92
EXPECTED_TITLE_COUNT = 82
# The import-floor correction: 9 single-BRR-block (9-byte) chain rows are skipped, all resident, in the
# songs below; the plan row total drops from 1262 (pre-short-filter, pre-canonical-refinement) to 1252.
EXPECTED_PLAN_ROWS = 1252
EXPECTED_RESIDENT_ROWS = 749
EXPECTED_SKIPPED_SHORT_ROWS = 9
EXPECTED_SKIPPED_SHORT = ((4, 1), (14, 2), (22, 1), (34, 1), (41, 1), (44, 1), (65, 1), (70, 1))
EXPECTED_OMITTED_SONGS = ((1, 1), (11, 1), (17, 1), (21, 1), (23, 1), (39, 1), (75, 1))
EXPECTED_OMITTED_PAYLOADS = (
    # sha256, payload bytes, the songs that lose one row to it
    ("ef288a580a039be5346ef74b9dd53156a74785a26922672be31fe131030007f7", 18, (1, 17, 75)),
    ("475b01d45a623f372d4d617cc0c310fed36136242ec8fb5aa0ed6b3d82cad0be", 9, (11, 21, 23, 39)),
)


class GeneratorError(Exception):
    """A measured fact contradicts the fixture contract: stop and report, never adjust the data."""


def require(condition, message):
    if not condition:
        raise GeneratorError(message)


def read_u16(data, at):
    return data[at] | (data[at + 1] << 8)


def sha256_hex(data):
    return hashlib.sha256(data).hexdigest()


# ------------------------------------------------------------------------------------------------
# Fixtures
# ------------------------------------------------------------------------------------------------
def load_sample_library_tool():
    """The reviewed Python ports of the C++ sample-bank algorithms (cart_bank/spc_samples/spc_title).

    `tools/make_ct_sample_library.py` is the committed generator of library/banks/ct.sample_library.json and holds
    the reviewed representations of `extractSnesBrrBankFromRom`, `extractSnesBrrBankFromSpc` and the
    ID666 title read. This generator reuses them instead of re-deriving the algorithms a second time --
    one implementation, one place to keep the import rules in step with the C++.
    """
    path = os.path.join(ROOT, "tools", "make_ct_sample_library.py")
    require(os.path.exists(path), "the reviewed sample-bank tool is missing: %s" % path)
    spec = importlib.util.spec_from_file_location("make_ct_sample_library", path)
    require(spec is not None and spec.loader is not None,
            "could not load %s as a Python module" % path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_rom(path):
    require(os.path.exists(path), "the CT cartridge fixture is missing: %s" % path)
    with open(path, "rb") as handle:
        rom = handle.read()
    require(len(rom) == EXPECTED_ROM_BYTES,
            "the cartridge is %d bytes, expected the 4 MiB (USA) image (%d bytes): %s"
            % (len(rom), EXPECTED_ROM_BYTES, path))
    return rom


def load_snapshots(spc_dir):
    paths = sorted(glob.glob(os.path.join(spc_dir, "*.spc")))
    require(len(paths) == EXPECTED_SNAPSHOT_FILES,
            "found %d .spc snapshot(s) under %s, expected %d"
            % (len(paths), spc_dir, EXPECTED_SNAPSHOT_FILES))
    snapshots = []
    for path in paths:
        with open(path, "rb") as handle:
            data = handle.read()
        require(len(data) >= SPC_MIN_SIZE,
                "snapshot %s is %d bytes, shorter than a .spc container (%d)"
                % (os.path.basename(path), len(data), SPC_MIN_SIZE))
        snapshots.append({
            "name": os.path.basename(path),
            "path": path,
            "data": data,
            "aram": data[SPC_HEADER_BYTES:SPC_HEADER_BYTES + SPC_ARAM_BYTES],
            "dsp": data[SPC_DSP_OFFSET:SPC_DSP_OFFSET + SPC_DSP_BYTES],
        })
    return snapshots


def load_library(path, rom):
    require(os.path.exists(path), "the sample-library manifest is missing: %s" % path)
    with open(path, "r", encoding="utf-8") as handle:
        library = json.load(handle)
    rows = library.get("samples")
    require(isinstance(rows, list), "the sample library has no `samples` list: %s" % path)
    require(len(rows) == EXPECTED_LIBRARY_ROWS,
            "the sample library has %d rows, expected %d" % (len(rows), EXPECTED_LIBRARY_ROWS))
    counts = library.get("counts") if isinstance(library.get("counts"), dict) else {}
    for key, expected in EXPECTED_LIBRARY_COUNTS.items():
        require(counts.get(key) == expected,
                "the sample library's counts.%s is %r, expected %d"
                % (key, counts.get(key), expected))
    rom_entry = library.get("rom") if isinstance(library.get("rom"), dict) else {}
    require(rom_entry.get("sha256") == sha256_hex(rom),
            "the sample library's rom.sha256 does not match the fixture cartridge; the manifest was "
            "generated from a different image")
    by_sha = {}
    by_file_slots = {}
    for row in rows:
        require(isinstance(row, dict), "a sample-library row is not an object")
        sha = row.get("sha256")
        require(isinstance(sha, str) and len(sha) == 64,
                "a sample-library row has no usable sha256: %r" % (row.get("key"),))
        by_sha[sha] = row
        for file_name, slots in (row.get("slotsBySong") or {}).items():
            by_file_slots.setdefault(file_name, set()).update(int(slot) for slot in slots)
    return library, by_sha, by_file_slots


# ------------------------------------------------------------------------------------------------
# The cartridge side
# ------------------------------------------------------------------------------------------------
def scan_rom_songs(rom):
    """Every V4 header the ROM holds, in ROM offset order -- `v4HeaderAt` transcribed exactly.

    `window = headerAt + 0x24 - regionAddr` must be a positive multiple of 0x10000, which is equivalent
    to `regionAddr == (headerAt + 0x24) & 0xFFFF`; the cheap equality prunes the four-million-candidate
    byte-at-a-time scan before the rest of the predicate runs.
    """
    songs = []
    for at in range(0, len(rom) - V4_HEADER_BYTES + 1):
        region_addr = read_u16(rom, at)
        if region_addr != (at + V4_HEADER_BYTES) & 0xFFFF:
            continue
        end_addr = read_u16(rom, at + 2)
        span = (end_addr - region_addr) & 0xFFFF
        if span < V4_MIN_SPAN:
            continue
        window = at + V4_HEADER_BYTES - region_addr
        if window <= 0:
            continue
        if window + region_addr + span > len(rom):
            continue
        track_count = 0
        pointers_ok = True
        for track in range(8):
            pointer = read_u16(rom, at + 4 + 2 * track)
            if pointer == end_addr:
                continue  # a pointer equal to the end address is this format's NULL track
            if ((pointer - region_addr) & 0xFFFF) >= span:
                pointers_ok = False
                break
            track_count += 1
        if not pointers_ok or track_count == 0:
            continue
        songs.append({
            "index": len(songs),
            "headerAt": at,
            "regionAddr": region_addr,
            "endAddr": end_addr,
            "span": span,
            "window": window,
            "trackCount": track_count,
            "trackBytes": rom[at + V4_HEADER_BYTES:at + V4_HEADER_BYTES + span],
        })
    return songs


def relocation_evidence(rom_track, spc_track):
    """None unless the two regions are equal up to one constant 16-bit relocation delta.

    The one measured non-identity pair in this fixture set ("314 Last Battle.spc") is the same song with
    8 absolute pointers relocated by 0x0015 on load, so its bytes differ in 16 positions. Every differing
    byte must belong to a 2-byte little-endian pair, each differing pair must be the same word delta, and
    the delta must be non-zero (a zero delta would be an identity the caller already tested).
    """
    if len(rom_track) != len(spc_track):
        return None
    delta = None
    changing_bytes = 0
    pairs = []
    at = 0
    size = len(rom_track)
    while at < size:
        if rom_track[at] == spc_track[at]:
            at += 1
            continue
        if at + 1 >= size:
            return None
        difference = (read_u16(spc_track, at) - read_u16(rom_track, at)) & 0xFFFF
        if difference == 0:
            return None
        if delta is None:
            delta = difference
        elif difference != delta:
            return None
        pairs.append((at, read_u16(rom_track, at), read_u16(spc_track, at)))
        changing_bytes += 2
        at += 2
    if delta is None:
        return None
    return {"delta": delta, "changingBytes": changing_bytes, "pairs": pairs}


def track_hash(track_bytes):
    return sha256_hex(track_bytes)[:12]


# ------------------------------------------------------------------------------------------------
# Snapshot readings: title, matching, DSP directory, tuning table, PWM
# ------------------------------------------------------------------------------------------------
def spc_title(data):
    """The ID666 title (bytes 0x2E..0x4D, NUL-trimmed, stripped). ASCII: the corpus is ASCII."""
    raw = data[SPC_TITLE_OFFSET:SPC_TITLE_OFFSET + SPC_TITLE_BYTES].split(b"\x00")[0]
    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError as exc:
        raise GeneratorError("a snapshot's ID666 title is not ASCII: %s" % (raw,)) from exc
    return text.strip()


def title_fallback(filename):
    """The filename stem with the leading catalogue number and one space removed."""
    stem = os.path.splitext(filename)[0]
    match = re.match(r"^\d+\s+(.*)$", stem)
    return match.group(1) if match else stem


def read_snapshot_facts(snapshot, sample_tool):
    """Everything this generator reads from one snapshot's header/ARAM/DSP."""
    data = snapshot["data"]
    aram = snapshot["aram"]
    dsp = snapshot["dsp"]
    span = (read_u16(aram, SPC_SONG_HEADER_ARAM + 2) - read_u16(aram, SPC_SONG_HEADER_ARAM)) & 0xFFFF
    track = aram[SPC_TRACK_REGION_ARAM:SPC_TRACK_REGION_ARAM + span] if span else b""
    snapshot["span"] = span
    snapshot["trackBytes"] = track
    snapshot["trackHash"] = track_hash(track)
    snapshot["title"] = spc_title(data)
    snapshot["chain"] = sample_tool.spc_samples(data)
    snapshot["tuning"] = find_instrument_tables(aram)
    snapshot["pwm"] = resident_pwm_state(data)


def find_instrument_tables(aram):
    """`findV4InstrumentTables` transcribed: locate the loader, return its tuning-table address.

    The loader copies a u16 tuning word and a u16 ADSR pair per slot. Its own bytes name the tuning
    table; the ADSR table is not needed by the slot plan and is only reported.
    """
    if len(aram) < INSTRUMENT_LOADER_BYTES:
        return {"tuning": 0, "adsr": 0, "loaderAt": -1}
    for at in range(0, len(aram) - INSTRUMENT_LOADER_BYTES + 1):
        if aram[at:at + 4] != INSTRUMENT_LOADER_PREFIX:
            continue
        if (aram[at + 5] != 0xD5 or aram[at + 8] != 0xF6 or aram[at + 9] != 0x01
                or aram[at + 11] != 0xD5 or aram[at + 14] != 0xF6 or aram[at + 15] != 0x80
                or aram[at + 20] != 0xF6 or aram[at + 21] != 0x81):
            continue
        return {"tuning": read_u16(aram, at + 3), "adsr": read_u16(aram, at + 15), "loaderAt": at}
    return {"tuning": 0, "adsr": 0, "loaderAt": -1}


def resident_pwm_state(data):
    """`buildSnesSpcSlotBankForImport`'s slot-16 resident-PWM test, transcribed exactly.

    CT's driver keeps instrument 16's pulse in its own variable area, not in the song's packed chain:
    DIR slot 16 points at a 45-byte BRR stream whose loop is block 1 (start + 9) and whose last block is
    END with the LOOP bit set. Returns the facts, including a `residentPwm` boolean.
    """
    aram = data[SPC_HEADER_BYTES:SPC_HEADER_BYTES + SPC_ARAM_BYTES]
    dsp = data[SPC_DSP_OFFSET:SPC_DSP_OFFSET + SPC_DSP_BYTES]
    dir_page = dsp[SPC_DIR_REG_PAGE] << 8
    at = dir_page + 16 * 4
    state = {"start": 0, "loop": 0, "walkBytes": 0, "lastHeader": 0, "residentPwm": False}
    if at + 4 > len(aram):
        return state
    start = read_u16(aram, at)
    loop = read_u16(aram, at + 2)
    walk_at = start
    walk_bytes = 0
    last_header = 0
    while walk_at + 9 <= len(aram) and walk_bytes < 0x400:
        last_header = aram[walk_at]
        walk_at += 9
        walk_bytes += 9
        if last_header & 1:
            break
    state.update({
        "start": start,
        "loop": loop,
        "walkBytes": walk_bytes,
        "lastHeader": last_header,
        "residentPwm": (start >= 0x1000 and start + walk_bytes <= 0x10000
                        and walk_bytes % 9 == 0 and (last_header & 3) == 3 and loop == start + 9),
    })
    return state


def find_song_matches(snapshots, songs):
    """The 90 (song, snapshot) pairs, plus the files that match nothing.

    A snapshot matches a song when their track regions are byte-identical OR relocation-equal. Exactly
    one candidate song per matching file is required: an ambiguous capture means the matching rule (or
    the fixture set) changed and must be looked at, not resolved by a heuristic.
    """
    pairs = []
    never_matched = []
    candidates = []
    for snapshot in snapshots:
        hits = []
        for song in songs:
            if song["trackBytes"] == snapshot["trackBytes"]:
                hits.append({"song": song["index"], "kind": "exact", "delta": 0,
                             "changingBytes": 0, "pairs": []})
                continue
            relocation = relocation_evidence(song["trackBytes"], snapshot["trackBytes"])
            if relocation is not None:
                hits.append({"song": song["index"], "kind": "relocated", **relocation})
        snapshot["matchedSongs"] = [hit["song"] for hit in hits]
        if not hits:
            never_matched.append(snapshot["name"])
            continue
        require(len(hits) == 1,
                "snapshot %s matches %d ROM song(s) %s; the fixture expects exactly one pair per file"
                % (snapshot["name"], len(hits), [hit["song"] for hit in hits]))
        hit = hits[0]
        hit.update({
            "snapshot": snapshot["name"],
            "span": snapshot["span"],
            "trackHash": track_hash(songs[hit["song"]]["trackBytes"]),
            "trackHashSpc": snapshot["trackHash"],
        })
        pairs.append(hit)
        candidates.append(hit["song"])
    pairs.sort(key=lambda item: (item["song"], item["snapshot"]))
    never_matched.sort()
    return pairs, never_matched


def choose_canonical_snapshot(candidate_names, snapshot_by_name):
    """The deterministic capture choice, in order (a capture annotation is the ripper's word, not the
    game's name, so it must not become the user-visible title unless it is all there is):

      1. exclude captures whose ID666 title contains "(Looped)" (case-insensitive);
      2. prefer a title with no parentheses at all -- the plain base capture over an annotated
         "(Extended)"/"(Variant N)"/"(No Water)"/"(Faster)" take;
      3. prefer a filename that does not start with "999";
      4. smallest filename lexicographically.

    If every surviving candidate is annotated, step 2 is skipped and (3)/(4) decide, so an all-annotated
    capture family is still resolved deterministically instead of failing.
    """
    def title_of(name):
        return snapshot_by_name[name]["title"]

    def is_looped(name):
        return "(looped)" in title_of(name).lower()

    def is_annotated(name):
        title = title_of(name)
        return "(" in title or ")" in title

    def filename_rank(name):
        return (1 if name.startswith("999") else 0, name)

    candidates = sorted(name for name in candidate_names if not is_looped(name))
    if not candidates:  # never exclude every capture: fall back to the old ordering over all of them
        candidates = sorted(candidate_names)
    plain = [name for name in candidates if not is_annotated(name)]
    mode = "plain-title" if plain else "annotated-fallback"
    ranked = sorted(plain if plain else candidates, key=filename_rank)
    selected = ranked[0]
    evidence = [{
        "snapshot": name,
        "title": title_of(name),
        "looped": 1 if is_looped(name) else 0,
        "annotated": 1 if is_annotated(name) else 0,
        "selected": 1 if name == selected else 0,
    } for name in sorted(candidate_names)]
    return selected, evidence, mode


# ------------------------------------------------------------------------------------------------
# The per-song plan
# ------------------------------------------------------------------------------------------------
def build_slot_plan(song_index, canonical, snapshot, rom, records_by_sha, sample_tool):
    """One matched song's plan, read from the canonical snapshot's live DSP directory."""
    data = snapshot["data"]
    aram = snapshot["aram"]
    dsp = snapshot["dsp"]
    dir_page = dsp[SPC_DIR_REG_PAGE] << 8
    require(dir_page + 0x400 <= SPC_ARAM_BYTES,
            "snapshot %s names a DSP directory page outside ARAM (0x%04X)"
            % (snapshot["name"], dir_page))

    # One DIR slot per distinct start, first slot wins: the C++ slot bank maps chain samples to slots
    # the same way (ascending slot order, `setdefault`).
    slot_by_start = {}
    for slot in range(256):
        at = dir_page + slot * 4
        if at + 4 > SPC_ARAM_BYTES:
            break
        start = read_u16(aram, at)
        if start in (0, 0xFFFF):
            continue
        slot_by_start.setdefault(start, slot)

    tuning = snapshot["tuning"]
    rows = []
    omitted_rows = []
    skipped_rows = []
    for sample in snapshot["chain"]:
        start = sample["start"]
        length = sample["length"]
        slot = slot_by_start.get(start)
        require(slot is not None,
                "snapshot %s: chain sample at ARAM 0x%04X has no DSP directory slot"
                % (snapshot["name"], start))
        require(slot != 16,
                "snapshot %s: chain sample at ARAM 0x%04X maps to slot 16, which the driver reserves for "
                "its resident PWM pulse" % (snapshot["name"], start))
        payload = aram[start:start + length]
        payload_sha = sha256_hex(payload)
        looped = bool((sample["endHeader"] & 2) != 0
                      and start < sample["loop"] < start + length)
        table = tuning["tuning"]
        if table and table + 2 * slot + 2 <= SPC_ARAM_BYTES:
            tuning_word = read_u16(aram, table + 2 * slot)
        else:
            tuning_word = 0xFFFF
        row = {
            "slot": slot,
            "aramStart": start,
            "aramLoop": sample["loop"],
            "endHeader": sample["endHeader"],
            "loopOffsetBytes": (sample["loop"] - start) if looped else 0xFFFF,
            "looped": 1 if looped else 0,
            "tuningWord": tuning_word,
            "brrBytes": length,
            "sha256": payload_sha,
        }
        record = records_by_sha.get(payload_sha)
        if record is not None:
            row["romOffset"] = record["payloadOffset"]
            row["resident"] = 0
            row["recordLengthBytes"] = record["lengthBytes"]
            row["recordOffset"] = record["recordOffset"]
        else:
            found = rom.find(payload)
            if found < 0:
                # `omitted`: the payload's bytes appear NOWHERE in the cartridge image, so no ROM route
                # can serve it. This keeps its historic meaning and is NOT the import floor below.
                omitted_rows.append({
                    "slot": slot,
                    "aramStart": start,
                    "brrBytes": length,
                    "sha256": payload_sha,
                    "loopOffsetBytes": row["loopOffsetBytes"],
                })
                continue
            row["romOffset"] = found
            row["resident"] = 1
        # THE SHARED IMPORT FLOOR. `buildSnesAutoBankForImport` skips any sample that decodes to fewer
        # than kAutoMinPcmSamples (32) PCM frames, i.e. a single 9-byte BRR block (16 frames). The `.spc`
        # slot bank therefore never turns such a stale DIR chain entry into an articulation, and the ROM
        # plan must not transcribe one either, or its rows stop lining up with that bank row for row.
        if length < MIN_PLAN_PAYLOAD_BYTES:
            skipped_rows.append({
                "slot": slot,
                "aramStart": start,
                "brrBytes": length,
                "sha256": payload_sha,
                "resident": row["resident"],
            })
            continue
        rows.append(row)
    rows.sort(key=lambda item: item["slot"])
    require(len(rows) + len(omitted_rows) + len(skipped_rows) == len(snapshot["chain"]),
            "snapshot %s: chain row accounting lost a sample" % snapshot["name"])
    require(len({row["slot"] for row in rows}) == len(rows),
            "snapshot %s: two plan rows claim the same slot" % snapshot["name"])
    return {
        "matched": 1,
        "snapshot": canonical,
        "title": snapshot["title"] or title_fallback(canonical),
        "trackSpan": 0,  # filled by the caller from the ROM header
        "pwm": 1 if snapshot["pwm"]["residentPwm"] else 0,
        "omitted": len(omitted_rows),
        "skippedShort": len(skipped_rows),
        "rows": rows,
        "omittedRows": omitted_rows,
        "skippedShortRows": skipped_rows,
        "loadedSlots": sorted([row["slot"] for row in rows] + [row["slot"] for row in omitted_rows]),
    }


def plan_songs(songs, snapshots, pairs, rom, records_by_sha, sample_tool):
    snapshot_by_name = {snapshot["name"]: snapshot for snapshot in snapshots}
    candidates_by_song = {}
    for pair in pairs:
        candidates_by_song.setdefault(pair["song"], []).append(pair["snapshot"])
    plans = {}
    for song in songs:
        index = song["index"]
        names = candidates_by_song.get(index)
        if not names:
            plans[index] = {
                "matched": 0, "snapshot": "", "title": "", "trackSpan": 0, "pwm": 0,
                "omitted": 0, "skippedShort": 0, "rows": [], "omittedRows": [],
                "skippedShortRows": [], "loadedSlots": [],
                "canonicalRanking": [], "canonicalMode": "",
            }
            continue
        canonical, ranking, mode = choose_canonical_snapshot(names, snapshot_by_name)
        plan = build_slot_plan(index, canonical, snapshot_by_name[canonical], rom, records_by_sha,
                               sample_tool)
        plan["trackSpan"] = song["span"]
        plan["canonicalRanking"] = ranking
        plan["canonicalMode"] = mode
        plans[index] = plan
    return plans


# ------------------------------------------------------------------------------------------------
# Validation: every number below is an assertion, not a comment
# ------------------------------------------------------------------------------------------------
def validate_fixture(songs, snapshots, pairs, never_matched, plans, records, records_by_sha, region,
                     library_by_sha, library_file_slots, rom):
    checks = []

    def passed(text):
        checks.append(text)

    # -- the ROM scan and the match census --------------------------------------------------------
    require(len(songs) == EXPECTED_HEADER_COUNT,
            "the ROM scan found %d V4 header(s), expected %d" % (len(songs), EXPECTED_HEADER_COUNT))
    passed("ROM V4 header scan: %d headers" % len(songs))
    require(tuple(sorted({pair["song"] for pair in pairs})) == EXPECTED_MATCHED_SONGS,
            "matched song indices are %r, expected 1..82"
            % (sorted({pair["song"] for pair in pairs}),))
    passed("matched songs: exactly indices 1..82 (82 songs)")
    unmatched = [index for index in range(len(songs))
                 if index not in {pair["song"] for pair in pairs}]
    require(tuple(unmatched) == EXPECTED_UNMATCHED_SONGS,
            "unmatched song indices are %r, expected %r" % (unmatched, EXPECTED_UNMATCHED_SONGS))
    passed("unmatched headers: index 0 and indices 83..94 (13 placeholders)")
    require(len(pairs) == EXPECTED_PAIR_COUNT,
            "%d (song, snapshot) pair(s), expected %d" % (len(pairs), EXPECTED_PAIR_COUNT))
    exact = [pair for pair in pairs if pair["kind"] == "exact"]
    relocated = [pair for pair in pairs if pair["kind"] == "relocated"]
    require(len(exact) == EXPECTED_EXACT_PAIRS,
            "%d byte-identical pair(s), expected %d" % (len(exact), EXPECTED_EXACT_PAIRS))
    require(len(relocated) == EXPECTED_RELOCATED_PAIRS,
            "%d relocated pair(s), expected %d" % (len(relocated), EXPECTED_RELOCATED_PAIRS))
    moved = relocated[0]
    require(moved["song"] == EXPECTED_RELOCATED_SONG
            and moved["snapshot"] == EXPECTED_RELOCATED_SNAPSHOT,
            "the relocated pair is song %d / %s, expected song %d / %s"
            % (moved["song"], moved["snapshot"], EXPECTED_RELOCATED_SONG,
               EXPECTED_RELOCATED_SNAPSHOT))
    require(moved["delta"] == EXPECTED_RELOCATED_DELTA,
            "the relocated pair's constant delta is 0x%04X, expected 0x%04X"
            % (moved["delta"], EXPECTED_RELOCATED_DELTA))
    require(moved["changingBytes"] == EXPECTED_RELOCATED_CHANGING_BYTES,
            "the relocated pair changes %d bytes, expected %d"
            % (moved["changingBytes"], EXPECTED_RELOCATED_CHANGING_BYTES))
    passed("90 pairs = 89 byte-identical + 1 pointer-relocated "
           "(song 50 / 314 Last Battle.spc, delta 0x8015, 16 bytes)")
    require(tuple(never_matched) == EXPECTED_NEVER_MATCHED_FILES,
            "snapshot files that match no ROM song are %r, expected %r"
            % (never_matched, list(EXPECTED_NEVER_MATCHED_FILES)))
    passed("never-matching snapshot files: 999 Ozzie Laugh.spc, 999 Unknown Fanfare.spc")

    # -- the canonical choice and the titles ------------------------------------------------------
    song24 = plans[24]
    require(song24["snapshot"] == EXPECTED_SONG24_SNAPSHOT,
            "song 24's canonical snapshot is %r, expected %r"
            % (song24["snapshot"], EXPECTED_SONG24_SNAPSHOT))
    require(song24["title"] == EXPECTED_SONG24_TITLE,
            "song 24's title is %r, expected %r" % (song24["title"], EXPECTED_SONG24_TITLE))
    require(len(song24["rows"]) == 17,
            "song 24's plan has %d row(s), expected its 17 chain samples" % len(song24["rows"]))
    require(song24["skippedShort"] == 0,
            "song 24 has %d skipped-short row(s), expected none" % song24["skippedShort"])
    require(all(row["tuningWord"] != 0xFFFF for row in song24["rows"]),
            "song 24 has a slot whose tuning word is the 0xFFFF sentinel; the snapshot's table has "
            "entries for all 17 rows, so the plan must bake them")
    slot32 = [row for row in song24["rows"] if row["slot"] == 32]
    require(len(slot32) == 1 and slot32[0]["tuningWord"] == 0x00D3,
            "song 24 slot 32's tuning word is %r, expected the 0x00D3 the C++ slot-bank test pins for "
            "102 Chrono Trigger.spc (ARAM 0x1F00 + 32*2)"
            % ([row["tuningWord"] for row in slot32],))
    passed("song 24 canonical snapshot: 102 Chrono Trigger.spc (title 'Chrono Trigger', 17 rows, "
           "all 17 tuning words present; slot 32 = 0x00D3, the value tests/ct_snes.cpp pins)")
    for song_index, expected_snapshot, expected_title in EXPECTED_CANONICAL_CHOICES:
        plan = plans[song_index]
        require(plan["snapshot"] == expected_snapshot,
                "song %d's canonical snapshot is %r, expected the plain base capture %r"
                % (song_index, plan["snapshot"], expected_snapshot))
        require(plan["title"] == expected_title,
                "song %d's title is %r, expected the plain base capture's name %r"
                % (song_index, plan["title"], expected_title))
    passed("canonical rule (no '(Looped)', then a title with no parentheses, then non-'999', then "
           "smallest filename) picks the plain base capture for the annotated families: "
           "song 13 -> 205 Lavos' Theme.spc, 45 -> 204 People Without Hope.spc, "
           "47 -> 216 Underground Sewer.spc, 52 -> 999 Lavos Stirs.spc")
    titles = [plan["title"] for plan in plans.values() if plan["matched"]]
    require(len(titles) == EXPECTED_TITLE_COUNT,
            "%d non-empty title(s), expected %d" % (len(titles), EXPECTED_TITLE_COUNT))
    require(len(set(titles)) == len(titles),
            "duplicate song titles across different ROM songs: %r"
            % sorted([title for title in set(titles) if titles.count(title) > 1]))
    parenthesized = [(index, plans[index]["title"]) for index in range(len(plans))
                     if plans[index]["matched"]
                     and ("(" in plans[index]["title"] or ")" in plans[index]["title"])]
    require(tuple(parenthesized) == EXPECTED_PARENTHESIZED_TITLES,
            "parenthesized titles are %r, expected exactly the Blackbird pair %r"
            % (parenthesized, list(EXPECTED_PARENTHESIZED_TITLES)))
    for plan in plans.values():
        if plan["matched"]:
            require("(looped)" not in plan["title"].lower(),
                    "canonical snapshot %s has a '(Looped)' title: %r"
                    % (plan["snapshot"], plan["title"]))
            require(all(ord(character) < 128 for character in plan["title"]),
                    "song title is not ASCII: %r" % plan["title"])
            require(plan["snapshot"] != "", "a matched song lost its snapshot filename")
        else:
            require(plan["title"] == "" and plan["snapshot"] == "",
                    "an unmatched header was given a title/snapshot")
    passed("titles: 82 non-empty and unique; the only baked titles containing parentheses are the "
           "Blackbird pair (25, 26), whose parentheses are part of the rip's track name; 13 unmatched "
           "headers keep ''")

    # -- the cartridge sample bank ----------------------------------------------------------------
    require(len(records) == EXPECTED_CART_RECORDS,
            "the packed cartridge bank has %d record(s), expected %d"
            % (len(records), EXPECTED_CART_RECORDS))
    require((region[0], region[1]) == EXPECTED_CART_REGION,
            "the packed cartridge bank spans 0x%X..0x%X, expected 0x%X..0x%X"
            % (region[0], region[1], EXPECTED_CART_REGION[0], EXPECTED_CART_REGION[1]))
    require(records[0]["recordOffset"] == EXPECTED_CART_FIRST_RECORD,
            "the first packed record starts at 0x%X, expected 0x%X"
            % (records[0]["recordOffset"], EXPECTED_CART_FIRST_RECORD))
    payload_bytes = sum(record["lengthBytes"] for record in records)
    require(payload_bytes == EXPECTED_CART_PAYLOAD_BYTES,
            "the packed bank's payload is %d bytes, expected %d"
            % (payload_bytes, EXPECTED_CART_PAYLOAD_BYTES))
    require(len(records_by_sha) == EXPECTED_CART_RECORDS,
            "the 62 cartridge records do not have 62 distinct payloads")
    passed("cartridge packed bank: 62 BRR records, region 0x7730D..0xA8ACC, first record 0x7730D "
           "(first payload 0x7730F), %d payload bytes" % payload_bytes)

    # -- every plan row is a real, ROM-servable payload -------------------------------------------
    total_rows = 0
    resident_rows = 0
    looped_rows = 0
    snapshot_by_name = {snapshot["name"]: snapshot for snapshot in snapshots}
    for song in songs:
        plan = plans[song["index"]]
        if not plan["matched"]:
            require(plan["rows"] == [] and plan["omitted"] == 0 and plan["skippedShort"] == 0,
                    "unmatched song %d has plan rows, omissions or skipped-short rows" % song["index"])
            continue
        require(plan["rows"], "matched song %d has an empty plan" % song["index"])
        total_rows += len(plan["rows"])
        slots = [row["slot"] for row in plan["rows"]]
        require(slots == sorted(slots) and len(set(slots)) == len(slots),
                "song %d's plan rows are not in unique ascending slot order" % song["index"])
        for row in plan["rows"]:
            require(row["brrBytes"] % 9 == 0,
                    "song %d slot %d: BRR payload length %d is not a multiple of 9"
                    % (song["index"], row["slot"], row["brrBytes"]))
            # THE SHARED IMPORT FLOOR: no plan row may be below it (the .spc slot bank drops those).
            require(row["brrBytes"] >= MIN_PLAN_PAYLOAD_BYTES,
                    "song %d slot %d: plan row is %d bytes, below the %d-byte import floor (one 9-byte "
                    "BRR block = 16 frames, and the .spc auto bank skips < 32 frames)"
                    % (song["index"], row["slot"], row["brrBytes"], MIN_PLAN_PAYLOAD_BYTES))
            if row["looped"]:
                require(1 <= row["loopOffsetBytes"] < row["brrBytes"],
                        "song %d slot %d: loop offset %d is outside the %d-byte payload"
                        % (song["index"], row["slot"], row["loopOffsetBytes"], row["brrBytes"]))
                looped_rows += 1
            else:
                require(row["loopOffsetBytes"] == 0xFFFF,
                        "song %d slot %d: a non-looping row's loop offset is not the sentinel"
                        % (song["index"], row["slot"]))
            resident_rows += row["resident"]
            offset = row["romOffset"]
            require(offset + row["brrBytes"] <= len(rom),
                    "song %d slot %d: ROM offset 0x%X + %d bytes runs past the image"
                    % (song["index"], row["slot"], offset, row["brrBytes"]))
            require(sha256_hex(rom[offset:offset + row["brrBytes"]]) == row["sha256"],
                    "song %d slot %d: the bytes at ROM 0x%X are not the planned payload"
                    % (song["index"], row["slot"], offset))
            if row["resident"] == 0:
                require(row["recordLengthBytes"] == row["brrBytes"],
                        "song %d slot %d: cartridge record length %d != plan payload %d"
                        % (song["index"], row["slot"], row["recordLengthBytes"], row["brrBytes"]))
            else:
                require(row["sha256"] not in records_by_sha,
                        "song %d slot %d: a resident row's payload is a packed record after all"
                        % (song["index"], row["slot"]))
    require(total_rows == EXPECTED_PLAN_ROWS,
            "%d plan row(s) after the import floor, expected %d" % (total_rows, EXPECTED_PLAN_ROWS))
    require(resident_rows == EXPECTED_RESIDENT_ROWS,
            "%d resident plan row(s), expected %d" % (resident_rows, EXPECTED_RESIDENT_ROWS))
    passed("plan rows: %d across 82 songs (%d resident, %d looped, none below the %d-byte import "
           "floor); every row's bytes verified at its ROM offset"
           % (total_rows, resident_rows, looped_rows, MIN_PLAN_PAYLOAD_BYTES))

    # -- the shared import floor: skipped-short rows, and .spc slot-bank parity --------------------
    skipped_by_song = [(song["index"], plans[song["index"]]["skippedShort"]) for song in songs
                       if plans[song["index"]]["skippedShort"]]
    require(tuple(skipped_by_song) == EXPECTED_SKIPPED_SHORT,
            "songs with skipped-short rows are %r, expected %r"
            % (skipped_by_song, EXPECTED_SKIPPED_SHORT))
    total_skipped = 0
    for song in songs:
        plan = plans[song["index"]]
        if not plan["matched"]:
            continue
        chain = snapshot_by_name[plan["snapshot"]]["chain"]
        require(len(plan["rows"]) + plan["omitted"] + plan["skippedShort"] == len(chain),
                "song %d (%s): rows %d + omitted %d + skippedShort %d != chain samples %d"
                % (song["index"], plan["snapshot"], len(plan["rows"]), plan["omitted"],
                   plan["skippedShort"], len(chain)))
        # The C++ `.spc` slot bank (buildSnesAutoBankForImport) drops exactly the short samples, so its
        # articulation count for this snapshot is the chain length minus the skipped rows; the ROM plan
        # holds that count minus the payloads the cartridge does not contain (its `omitted` rows).
        spc_bank_rows = len(chain) - plan["skippedShort"]
        require(len(plan["rows"]) + plan["omitted"] == spc_bank_rows,
                "song %d (%s): plan rows %d + omitted %d != .spc slot-bank articulation count %d"
                % (song["index"], plan["snapshot"], len(plan["rows"]), plan["omitted"],
                   spc_bank_rows))
        for row in plan["skippedShortRows"]:
            total_skipped += 1
            require(row["brrBytes"] < MIN_PLAN_PAYLOAD_BYTES,
                    "song %d slot %d: a skippedShort row is %d bytes, not below the import floor"
                    % (song["index"], row["slot"], row["brrBytes"]))
            require(row["resident"] in (0, 1), "a skippedShort row has a bad resident flag")
            require(library_by_sha.get(row["sha256"]) is not None,
                    "song %d slot %d: a skippedShort payload is not in the sample library"
                    % (song["index"], row["slot"]))
    require(total_skipped == EXPECTED_SKIPPED_SHORT_ROWS,
            "%d skipped-short row(s), expected %d" % (total_skipped, EXPECTED_SKIPPED_SHORT_ROWS))
    passed("import floor: %d single-block (9-byte) stale DIR row(s) skipped in songs %r; no plan row "
           "is under %d bytes; every song's rows+omitted equals the .spc slot bank's articulation count"
           % (total_skipped, [index for index, _count in skipped_by_song], MIN_PLAN_PAYLOAD_BYTES))

    # -- the library join -------------------------------------------------------------------------
    plan_payloads = 0
    for song in songs:
        plan = plans[song["index"]]
        for row in plan["rows"]:
            plan_payloads += 1
            library_row = library_by_sha.get(row["sha256"])
            require(library_row is not None,
                    "song %d slot %d: payload sha256 %s is not one of the library's 87 rows"
                    % (song["index"], row["slot"], row["sha256"][:16]))
            require(library_row.get("lengthBytes") == row["brrBytes"],
                    "song %d slot %d: library length %r != plan payload %d"
                    % (song["index"], row["slot"], library_row.get("lengthBytes"), row["brrBytes"]))
    passed("every one of the %d plan payload sha256 values joins a library row with the same length"
           % plan_payloads)

    for song in songs:
        plan = plans[song["index"]]
        if not plan["matched"]:
            continue
        library_slots = library_file_slots.get(plan["snapshot"])
        require(library_slots is not None,
                "the sample library has no slotsBySong entry for canonical snapshot %s"
                % plan["snapshot"])
        # The library records EVERY chain sample, including the short stale DIR entries. The C++ .spc
        # slot bank drops those, so the plan's loaded-slot set is the library set MINUS the skipped slots.
        skipped_slots = {row["slot"] for row in plan["skippedShortRows"]}
        require(skipped_slots <= library_slots,
                "song %d (%s): a skippedShort slot is not in the library's slotsBySong set"
                % (song["index"], plan["snapshot"]))
        expected_slots = library_slots - skipped_slots
        require(set(plan["loadedSlots"]) == expected_slots,
                "song %d (%s): the plan's loaded slot set differs from the library's slotsBySong "
                "minus skipped-short slots: %r vs %r"
                % (song["index"], plan["snapshot"], sorted(plan["loadedSlots"]),
                   sorted(expected_slots)))
    passed("82 canonical snapshots: the plan's loaded-slot set equals the library's slotsBySong minus "
           "the skipped-short slots (the library records every chain sample; the .spc bank drops the "
           "short ones)")

    # -- omissions are the only gap ---------------------------------------------------------------
    omitted_by_song = []
    omitted_payloads = {}
    for song in songs:
        plan = plans[song["index"]]
        if plan["omitted"]:
            omitted_by_song.append((song["index"], plan["omitted"]))
        for row in plan["omittedRows"]:
            omitted_payloads.setdefault(row["sha256"], []).append(
                {"song": song["index"], "snapshot": plan["snapshot"], "slot": row["slot"],
                 "brrBytes": row["brrBytes"]})
    require(tuple(omitted_by_song) == EXPECTED_OMITTED_SONGS,
            "songs with omitted rows are %r, expected %r"
            % (omitted_by_song, EXPECTED_OMITTED_SONGS))
    measured = []
    for sha, entries in sorted(omitted_payloads.items(), key=lambda item: -len(item[1])):
        measured.append((sha, entries[0]["brrBytes"], tuple(sorted({e["song"] for e in entries}))))
    expected = [(sha, length, songs_for) for sha, length, songs_for in EXPECTED_OMITTED_PAYLOADS]
    require(sorted(measured) == sorted(expected),
            "omitted payloads are %r, expected %r" % (measured, expected))
    for sha, _length, _songs in expected:
        library_row = library_by_sha.get(sha)
        require(library_row is not None and library_row.get("extraction") == "spc",
                "an omitted payload is not a snapshot-only library row: %s" % sha[:16])
    passed("omissions: 7 songs, 1 row each; only the two documented payloads "
           "(18-byte ef288a58..., 9-byte 475b01d4...)")

    # -- tuning table and PWM ---------------------------------------------------------------------
    tuning_histogram = {}
    for snapshot in snapshots:
        address = snapshot["tuning"]["tuning"]
        require(address != 0,
                "snapshot %s: the driver's instrument loader was not found, so there is no tuning "
                "table" % snapshot["name"])
        tuning_histogram[address] = tuning_histogram.get(address, 0) + 1
    pwm_true = sum(1 for snapshot in snapshots if snapshot["pwm"]["residentPwm"])
    require(pwm_true == EXPECTED_PWM_SNAPSHOTS,
            "%d of %d snapshot(s) pass the slot-16 resident-PWM test, expected all %d"
            % (pwm_true, len(snapshots), EXPECTED_PWM_SNAPSHOTS))
    passed("slot-16 resident PWM: %d/%d snapshots; tuning table found in all %d (histogram %r)"
           % (pwm_true, len(snapshots), len(snapshots),
              {"0x%04X" % key: value for key, value in sorted(tuning_histogram.items())}))

    return checks, {
        "totalRows": total_rows,
        "residentRows": resident_rows,
        "loopedRows": looped_rows,
        "skippedShortRows": total_skipped,
        "skippedShortBySong": [index for index, _count in skipped_by_song],
        "tuningHistogram": {"0x%04X" % key: value for key, value in sorted(tuning_histogram.items())},
        "pwmSnapshots": pwm_true,
        "omittedSongs": [index for index, _count in omitted_by_song],
        "omittedPayloads": [
            {"sha256": sha, "lengthBytes": length, "songs": list(songs_for)}
            for sha, length, songs_for in measured
        ],
        "exactPairs": len(exact),
        "relocatedPairs": len(relocated),
        "neverMatched": never_matched,
        "planPayloadCount": plan_payloads,
    }


# ------------------------------------------------------------------------------------------------
# Header rendering
# ------------------------------------------------------------------------------------------------
SLOT_MAP_PROSE = """\
// GENERATED FILE -- do not edit by hand. Regenerate with
//     python tools/make_ct_rom_slot_map.py
// (fixtures gitignored: CTSNES/Chrono Trigger (USA).sfc and the 92 CTSNES/*.spc snapshots; the evidence,
// including the 90 (song, snapshot) pairs, is in scratch/ct/ct_slot_map_report.txt).
//
// WHERE THIS DATA COMES FROM. The cartridge holds a song's BYTES, but not the live S-DSP state: which
// sample sat in which S-DSP directory slot when the loader ran, where each loop was, and how each slot
// was tuned. The 92 SPC snapshots are the oracle for that state -- each was captured while the game
// played one song -- and the cartridge is the destination. This table joins the two: for every matched
// ROM song it lists the slots the song's programs can name, and for each slot the BRR payload's byte
// range in the cartridge image, its loop point in BRR bytes, and the raw per-slot tuning word.
//
// THE MATCHING EVIDENCE. The ROM scan finds 95 V4 song headers (the `v4HeaderAt` predicate). Headers
// 1..82 are the game's real songs; header 0 (a stray 2977-byte candidate) and headers 83..94 (near-64-KiB
// garbage spans) are false positives kept as placeholders so an index means the same thing here and in
// the ROM probe. 82 songs match a snapshot for 90 (song, snapshot) pairs: 89 snapshots carry a
// byte-identical track region, and one pair -- song 50 with "314 Last Battle.spc" -- differs in exactly
// 8 relocated 2-byte absolute pointers (16 changing bytes), every one the ROM word plus the same
// constant delta 0x8015. The 13 unmatched headers are 0 and 83..94; the two snapshot files that match no
// ROM song are "999 Ozzie Laugh.spc" and "999 Unknown Fanfare.spc" (special captures, not songs).
//
// THE PER-SONG PLAN. Each matched song takes ONE canonical snapshot, chosen deterministically from its
// captures. The rule, in order: exclude titles containing "(Looped)" (case-insensitive); prefer a title
// with NO parentheses at all, so the plain base capture wins over a ripper-annotated "(Extended)" /
// "(Variant N)" / "(No Water)" / "(Faster)" take; then prefer a filename without the "999" prefix; then
// the smallest filename. If every surviving capture is annotated, the "no parentheses" preference is
// skipped and the filename ordering decides, so a family is never unresolvable. Song 24 picks
// "102 Chrono Trigger.spc", never the "(Looped)" variant; songs 13/45/47/52 pick the plain captures
// "205 Lavos' Theme.spc", "204 People Without Hope.spc", "216 Underground Sewer.spc" and
// "999 Lavos Stirs.spc"; the only baked titles that keep parentheses are the "Blackbird (Inside)" /
// "Blackbird (Outside)" rips, whose parentheses are part of the track name. The plan is
// the canonical snapshot's longest packed DSP-directory chain, read under the same rules as the C++
// import path: DIR page from register $5D, 9-byte BRR walks to the END block, echo-ring ($6D) entries
// rejected, one row per distinct start. Rows are in ascending slot order because in this driver the
// sequence's $DC ProgramChange operand IS the S-DSP slot.
//
// UNMATCHED SONGS HAVE NO PLAN. For them `matched == 0`, `firstSlot == 0`, `slotCount == 0`,
// `omitted == 0` and `skippedShort == 0`; a consumer keeps its positional placeholder and must not
// invent samples.
//
// TWO KINDS OF NO-ROW, AND THEY ARE NOT THE SAME GAP. `omitted` is a chain row whose exact BRR payload
// appears NOWHERE in the cartridge image, so no ROM route can serve it. Exactly two such payloads exist,
// the 18-byte sha256 ef288a580a039be5346ef74b9dd53156a74785a26922672be31fe131030007f7 (songs 1, 17, 75)
// and the 9-byte sha256 475b01d45a623f372d4d617cc0c310fed36136242ec8fb5aa0ed6b3d82cad0be (songs 11, 21,
// 23, 39): one-BRR-block edge samples the S-DSP built at run time, not cartridge data.
//
// `skippedShort` IS THE SHARED IMPORT FLOOR. The C++ `.spc` slot bank is built on
// `buildSnesAutoBankForImport`, which skips any sample that decodes to fewer than
// `kAutoMinPcmSamples` (32) PCM frames; S-DSP BRR blocks are 16 frames each, so a single 9-byte block is
// below the floor and never becomes an articulation. The snapshots still list those stale DIR chain
// entries, so this plan drops them too and counts them here instead of transcribing rows the `.spc`
// route would not have: 9 rows in songs 4, 14 (two rows), 22, 34, 41, 44, 65 and 70, all resident
// single-block entries. Chain rows = rows + omitted + skippedShort. After the floor every plan row is at
// least 18 bytes (two BRR blocks, 32 decoded frames), so a song's rows + omitted equal the `.spc` slot
// bank's articulation count for that snapshot and the two routes can be compared row for row.
//
// LOOP OFFSETS ARE BRR BYTE OFFSETS. `loopOffsetBytes` is the snapshot directory's loop ARAM address
// minus the sample's start, i.e. a byte offset into the row's `brrBytes` payload (the S-DSP loop point
// in BRR-byte units) -- NOT an ARAM address and NOT an absolute ROM address. `kCtRomNoLoop` means the
// directory's loop is not inside the stream or the END block's LOOP flag is clear; play it one-shot.
//
// `resident` ROWS ARE CARTRIDGE DATA OUTSIDE THE PACKED BANK. The cartridge's 62 packed
// length-prefixed BRR records (region 0x7730D..0xA8ACC, 202563 payload bytes) are the main sample bank.
// Some samples the snapshots load are not in that chain: the driver's resident SFX run at 0x740B6 and a
// few tiny blocks whose bytes recur elsewhere in the image. `resident == 1` means exactly that -- the
// bytes ARE in the cartridge and are byte-identical at `romOffset`, but the row is not one of the 62
// packed records. Both kinds are playable from the ROM by content.
//
// `trackSpan` is the ROM song header's own track-region span, (end - region) & 0xFFFF exactly as the
// probe computes it (0 for an unmatched plan). A consumer should compare its own discovered span with
// this field before applying the plan, so a different or patched cartridge dump cannot silently read
// wrong ROM offsets.
//
// `tuningWord` is the RAW 16-bit word the CT driver's per-slot tuning table holds for the slot. The
// driver's instrument loader names the table (ARAM 0x1F00 in all 92 snapshots; the loader itself is at
// ARAM 0x1AD2 in 91 snapshots and at 0x1ABA in "314 Last Battle.spc", whose driver image sits 0x18
// lower, and it still names table page 0x1F00), and tuningWord = u16le[table + 2*slot].
// `kCtRomNoTuning` is the driver's own "no entry" sentinel; the app keeps the bank's default pitch for
// such a slot. This is a raw word, not a key: apply the AKAO SNES tuning law where a pitch is needed.
//
// The data below is plain constexpr aggregate data: no runtime construction, no allocations, and the
// header is expected to compile warning-free as C++20.
"""

TITLES_PROSE = """\
// GENERATED FILE -- do not edit by hand. Regenerate with
//     python tools/make_ct_rom_slot_map.py
// (fixtures gitignored: CTSNES/Chrono Trigger (USA).sfc and the 92 CTSNES/*.spc snapshots; the evidence
// is in scratch/ct/ct_slot_map_report.txt).
//
// WHERE THESE TITLES COME FROM. The ROM's V4 song headers carry no names. A title here is the ID666
// title (bytes 0x2E..0x4D of the .spc container, NUL-trimmed and space-trimmed) of the snapshot that
// plays that ROM song -- the user-visible name the capture carries. The canonical snapshot filename is
// baked beside it so a report or a test can name the capture a title (and its slot plan) came from.
//
// DUPLICATES ARE RESOLVED TO THE PLAIN BASE CAPTURE. This fixture set has several captures of the same
// song: looped variants ("102 Chrono Trigger (Looped).spc"), alternate takes ("205 Lavos' Theme
// (Extended).spc", "204 People Without Hope (Variant 1/2).spc", "216 Underground Sewer (No Water).spc",
// "999 Lavos Stirs (Faster).spc") and SFX-style "999" captures. The canonical choice is deterministic
// and prefers the capture whose ID666 title carries no capture annotation, because that annotation is
// the ripper's word, not the game's name: exclude "(Looped)" titles (case-insensitive); prefer a title
// with no parentheses at all; then prefer a filename without the "999" prefix; then the smallest
// filename. If every capture is annotated, the parentheses preference is skipped and the filename order
// decides (a capture family is never unresolvable). Song 24 therefore picks "102 Chrono Trigger.spc"
// with title "Chrono Trigger"; songs 13/45/47/52 pick the plain "Lavos' Theme", "People Without Hope",
// "Underground Sewer" and "Lavos Stirs" captures. The only baked titles that keep parentheses are the
// "Blackbird (Inside)"/"Blackbird (Outside)" rips, where the parentheses are part of the track name.
//
// TITLES ARE A CLAIM; UNMATCHED HEADERS KEEP "". Indices 0 and 83..94 are junk/false-positive V4 headers
// (a stray candidate and near-64-KiB garbage spans), not songs, so no name is invented for them: title
// "" and snapshot "". A UI must keep its positional placeholder for an empty title (e.g. "Song 84")
// instead of showing a blank.
//
// Counts: 95 slots, 82 matched songs, 82 non-empty and unique titles, 13 empty (unmatched).
// The header is expected to compile warning-free as C++20.
"""


def render_slot_map_header(plans):
    lines = SLOT_MAP_PROSE.splitlines()
    lines.append("")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append("// The ROM probe's song count: every V4 header, real song or placeholder.")
    lines.append("inline constexpr std::size_t kCtRomSongCount = %d;" % len(plans))
    lines.append("")
    lines.append("// loopOffsetBytes sentinel: the slot does not loop (play the row one-shot).")
    lines.append("inline constexpr std::uint16_t kCtRomNoLoop = 0xFFFF;")
    lines.append("")
    lines.append("// tuningWord sentinel: the snapshot's tuning table has no entry for this slot.")
    lines.append("inline constexpr std::uint16_t kCtRomNoTuning = 0xFFFF;")
    lines.append("")
    lines.append("struct CtRomSlotSample {")
    lines.append("  std::uint16_t slot = 0;                        // the $DC ProgramChange operand /")
    lines.append("                                                 // S-DSP DIR slot")
    lines.append("  std::uint16_t loopOffsetBytes = kCtRomNoLoop;  // loop start, BRR BYTE offset into")
    lines.append("                                                 // the payload; kCtRomNoLoop = no loop")
    lines.append("  std::uint16_t tuningWord = kCtRomNoTuning;     // raw per-slot tuning word from the")
    lines.append("                                                 // snapshot's table")
    lines.append("  std::uint32_t romOffset = 0;                   // BRR payload's file offset in the")
    lines.append("                                                 // cartridge image")
    lines.append("  std::uint32_t brrBytes = 0;                    // payload length (multiple of 9)")
    lines.append("  std::uint8_t looped = 0;                       // 1 = loop at loopOffsetBytes")
    lines.append("  std::uint8_t resident = 0;                     // 1 = not one of the 62 packed")
    lines.append("                                                 // records; bytes located elsewhere")
    lines.append("                                                 // in the ROM (still byte-identical)")
    lines.append("};")
    lines.append("")
    lines.append("struct CtRomSongPlan {")
    lines.append("  std::uint16_t firstSlot = 0;  // index into kCtRomSlotSamples")
    lines.append("  std::uint16_t slotCount = 0;  // rows for this song, ascending slot order")
    lines.append("  std::uint8_t matched = 0;     // 0 = no snapshot matched this ROM header")
    lines.append("  std::uint8_t pwm = 0;         // 1 = the driver-resident slot-16 PWM row applies")
    lines.append("  std::uint16_t omitted = 0;    // chain rows the cartridge does not hold")
    lines.append("  std::uint16_t skippedShort = 0;  // chain rows below the shared import floor")
    lines.append("                                   // (<32 decoded PCM frames: one 9-byte BRR")
    lines.append("                                   // block), which the .spc slot bank drops too")
    lines.append("  std::uint16_t trackSpan = 0;  // the ROM header's own track-region span (0 =")
    lines.append("                                // unmatched); compare before applying the plan")
    lines.append("};")
    lines.append("")
    lines.append("// One row per (song, slot), grouped by song and ascending slot within a song. The comment")
    lines.append("// on each row is: slot, the ROM payload location, and the loop point in BRR bytes.")
    lines.append("inline constexpr CtRomSlotSample kCtRomSlotSamples[] = {")
    cursor = 0
    for index in sorted(plans):
        plan = plans[index]
        if not plan["matched"]:
            continue
        lines.append("    // song %d, snapshot %s, span %d"
                     % (index, plan["snapshot"], plan["trackSpan"]))
        for row in plan["rows"]:
            loop_text = "loop 0x%04X" % row["loopOffsetBytes"] if row["looped"] else "one-shot"
            resident_text = ", resident" if row["resident"] else ""
            lines.append(
                "    {%uu, 0x%04Xu, 0x%04Xu, 0x%08Xu, 0x%08Xu, %uu, %uu},"
                "  // slot %d: ROM 0x%X%s, %s"
                % (row["slot"], row["loopOffsetBytes"], row["tuningWord"], row["romOffset"],
                   row["brrBytes"], row["looped"], row["resident"], row["slot"], row["romOffset"],
                   resident_text, loop_text))
        cursor += len(plan["rows"])
    lines.append("};")
    lines.append("")
    lines.append("// One plan per ROM header, in ROM offset order (the probe's index). Unmatched headers")
    lines.append("// carry all zeros; their comment says so instead of naming a song.")
    lines.append("inline constexpr CtRomSongPlan kCtRomSongPlans[kCtRomSongCount] = {")
    for index in sorted(plans):
        plan = plans[index]
        if plan["matched"]:
            comment = "song %d, snapshot %s, span %d" % (index, plan["snapshot"], plan["trackSpan"])
        else:
            comment = "song %d, unmatched (no snapshot), span 0" % index
        lines.append("    {%uu, %uu, %uu, %uu, %uu, %uu, %uu},  // %s"
                     % (plan["firstSlot"], len(plan["rows"]), plan["matched"], plan["pwm"],
                        plan["omitted"], plan["skippedShort"],
                        plan["trackSpan"] if plan["matched"] else 0, comment))
    lines.append("};")
    lines.append("")
    lines.append("// The plan for a ROM probe song index, or nullptr when the index is outside the table.")
    lines.append("[[nodiscard]] constexpr const CtRomSongPlan* ctRomSongPlan(int songIndex) noexcept {")
    lines.append("  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kCtRomSongCount) {")
    lines.append("    return nullptr;")
    lines.append("  }")
    lines.append("  return &kCtRomSongPlans[static_cast<std::size_t>(songIndex)];")
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")
    return "\n".join(lines)


def render_titles_header(plans):
    lines = TITLES_PROSE.splitlines()
    lines.append("")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append("// One title per ROM probe song index; \"\" when the header matched no snapshot.")
    lines.append("inline constexpr std::size_t kCtRomSongTitleCount = %d;" % len(plans))
    lines.append("")
    lines.append("inline constexpr const char* kCtRomSongTitles[kCtRomSongTitleCount] = {")
    for index in sorted(plans):
        plan = plans[index]
        lines.append("    %s,  // song %d"
                     % (c_string_literal(plan["title"]), index))
    lines.append("};")
    lines.append("")
    lines.append("// The canonical snapshot filename the title (and the slot plan) came from; \"\" when")
    lines.append("// the header matched no snapshot.")
    lines.append("inline constexpr const char* kCtRomSongSnapshots[kCtRomSongTitleCount] = {")
    for index in sorted(plans):
        plan = plans[index]
        lines.append("    %s,  // song %d"
                     % (c_string_literal(plan["snapshot"]), index))
    lines.append("};")
    lines.append("")
    lines.append("// The title for a ROM probe song index, or nullptr outside the table or when empty.")
    lines.append("[[nodiscard]] constexpr const char* ctRomSongTitle(int songIndex) noexcept {")
    lines.append("  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kCtRomSongTitleCount) {")
    lines.append("    return nullptr;")
    lines.append("  }")
    lines.append("  const char* const title = kCtRomSongTitles[static_cast<std::size_t>(songIndex)];")
    lines.append("  return title[0] == '\\0' ? nullptr : title;")
    lines.append("}")
    lines.append("")
    lines.append("// The canonical snapshot filename for a song index, or nullptr outside the table or")
    lines.append("// when empty.")
    lines.append("[[nodiscard]] constexpr const char* ctRomSongSnapshot(int songIndex) noexcept {")
    lines.append("  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kCtRomSongTitleCount) {")
    lines.append("    return nullptr;")
    lines.append("  }")
    lines.append("  const char* const snapshot = kCtRomSongSnapshots[static_cast<std::size_t>(songIndex)];")
    lines.append("  return snapshot[0] == '\\0' ? nullptr : snapshot;")
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")
    return "\n".join(lines)


def c_string_literal(text):
    pieces = ['"']
    for character in text:
        code = ord(character)
        require(code < 128, "non-ASCII text cannot be baked into a generated header: %r" % text)
        if character == '"':
            pieces.append('\\"')
        elif character == "\\":
            pieces.append("\\\\")
        elif character == "\n":
            pieces.append("\\n")
        elif character == "\t":
            pieces.append("\\t")
        elif code < 0x20:
            pieces.append("\\x%02X" % code)
        else:
            pieces.append(character)
    pieces.append('"')
    return "".join(pieces)


def validate_header_lines(name, text):
    lines = text.split("\n")
    for number, line in enumerate(lines, 1):
        require(len(line) <= MAX_HEADER_LINE,
                "%s line %d is %d characters (limit %d): %r"
                % (name, number, len(line), MAX_HEADER_LINE, line))
        require(all(ord(character) < 128 for character in line),
                "%s line %d contains non-ASCII text" % (name, number))
    require(text.endswith("\n"), "%s does not end with a newline" % name)


# ------------------------------------------------------------------------------------------------
# Evidence output
# ------------------------------------------------------------------------------------------------
def build_evidence(args, rom, songs, snapshots, pairs, never_matched, plans, records, region,
                   library_counts, checks, stats, library_by_sha, header_hashes):
    pair_records = []
    for pair in pairs:
        pair_records.append({
            "song": pair["song"],
            "snapshot": pair["snapshot"],
            "kind": pair["kind"],
            "delta": "0x%04X" % pair["delta"],
            "changingBytes": pair["changingBytes"],
            "span": pair["span"],
            "trackHash": pair["trackHash"],
            "trackHashSpc": pair["trackHashSpc"],
        })
    song_records = []
    chain_length_by_name = {snapshot["name"]: len(snapshot["chain"]) for snapshot in snapshots}
    for song in songs:
        plan = plans[song["index"]]
        chain_length = chain_length_by_name.get(plan["snapshot"], 0) if plan["matched"] else 0
        song_records.append({
            "index": song["index"],
            "headerAt": song["headerAt"],
            "headerAtHex": "0x%06X" % song["headerAt"],
            "trackRegionAddr": "0x%04X" % song["regionAddr"],
            "endAddr": "0x%04X" % song["endAddr"],
            "span": song["span"],
            "window": "0x%06X" % song["window"],
            "trackCount": song["trackCount"],
            "matched": plan["matched"],
            "snapshot": plan["snapshot"],
            "title": plan["title"],
            "trackSpan": plan["trackSpan"] if plan["matched"] else 0,
            "pwm": plan["pwm"],
            "omitted": plan["omitted"],
            "skippedShort": plan["skippedShort"],
            "slotCount": len(plan["rows"]),
            "spcBankRowCount": (chain_length - plan["skippedShort"]) if plan["matched"] else 0,
            "slots": [row["slot"] for row in plan["rows"]],
            "canonicalMode": plan.get("canonicalMode", ""),
            "canonicalRanking": plan["canonicalRanking"],
            "rows": [
                {
                    "slot": row["slot"],
                    "aramStart": "0x%04X" % row["aramStart"],
                    "aramLoop": "0x%04X" % row["aramLoop"],
                    "endBlockHeader": "0x%02X" % row["endHeader"],
                    "loopOffsetBytes": row["loopOffsetBytes"],
                    "looped": row["looped"],
                    "tuningWord": "0x%04X" % row["tuningWord"],
                    "romOffset": "0x%06X" % row["romOffset"],
                    "brrBytes": row["brrBytes"],
                    "resident": row["resident"],
                    "sha256": row["sha256"],
                }
                for row in plan["rows"]
            ],
            "omittedRows": [
                {
                    "slot": row["slot"],
                    "aramStart": "0x%04X" % row["aramStart"],
                    "brrBytes": row["brrBytes"],
                    "loopOffsetBytes": row["loopOffsetBytes"],
                    "sha256": row["sha256"],
                }
                for row in plan["omittedRows"]
            ],
            "skippedShortRows": [
                {
                    "slot": row["slot"],
                    "aramStart": "0x%04X" % row["aramStart"],
                    "brrBytes": row["brrBytes"],
                    "sha256": row["sha256"],
                    "resident": row["resident"],
                }
                for row in plan["skippedShortRows"]
            ],
        })
    snapshot_records = []
    for snapshot in snapshots:
        snapshot_records.append({
            "file": snapshot["name"],
            "id666Title": snapshot["title"],
            "titleFallback": title_fallback(snapshot["name"]),
            "songSpan": snapshot["span"],
            "matchedSongs": snapshot["matchedSongs"],
            "trackHash": snapshot["trackHash"],
            "tuningTable": "0x%04X" % snapshot["tuning"]["tuning"],
            "tuningLoaderAt": "0x%04X" % snapshot["tuning"]["loaderAt"],
            "adsrTable": "0x%04X" % snapshot["tuning"]["adsr"],
            "dirSlot16Start": "0x%04X" % snapshot["pwm"]["start"],
            "dirSlot16Loop": "0x%04X" % snapshot["pwm"]["loop"],
            "residentPwm": 1 if snapshot["pwm"]["residentPwm"] else 0,
            "chainSamples": len(snapshot["chain"]),
        })
    omissions = []
    for entry in stats["omittedPayloads"]:
        library_row = library_by_sha.get(entry["sha256"], {})
        omissions.append({
            "sha256": entry["sha256"],
            "lengthBytes": entry["lengthBytes"],
            "songs": entry["songs"],
            "libraryKey": library_row.get("key", ""),
            "librarySource": library_row.get("extraction", ""),
        })
    return {
        "_note": ("Generated by tools/make_ct_rom_slot_map.py from CTSNES/Chrono Trigger (USA).sfc and "
                  "the 92 CTSNES/*.spc snapshots; the sample library is a cross-check only. Not read "
                  "back by the generator."),
        "rom": {"file": os.path.basename(args.rom), "path": args.rom, "size": len(rom),
                "sha256": sha256_hex(rom)},
        "cartridge": {
            "records": len(records),
            "regionStart": "0x%06X" % region[0],
            "regionEnd": "0x%06X" % region[1],
            "firstRecordOffset": "0x%06X" % records[0]["recordOffset"],
            "firstPayloadOffset": "0x%06X" % records[0]["payloadOffset"],
            "payloadBytes": sum(record["lengthBytes"] for record in records),
            "recordOffsets": ["0x%06X" % record["recordOffset"] for record in records],
            "payloadOffsets": ["0x%06X" % record["payloadOffset"] for record in records],
            "payloadLengths": [record["lengthBytes"] for record in records],
        },
        "snapshotFiles": len(snapshots),
        "libraryCounts": library_counts,
        "counts": {
            "headers": len(songs),
            "matchedSongs": len({pair["song"] for pair in pairs}),
            "pairs": len(pairs),
            "exactPairs": stats["exactPairs"],
            "relocatedPairs": stats["relocatedPairs"],
            "unmatchedSongs": len(songs) - len({pair["song"] for pair in pairs}),
            "neverMatchedSnapshots": len(never_matched),
            "planRows": stats["totalRows"],
            "residentRows": stats["residentRows"],
            "loopedRows": stats["loopedRows"],
            "omittedRows": sum(len(plan["omittedRows"]) for plan in plans.values()),
            "songsWithOmissions": len(stats["omittedSongs"]),
            "skippedShortRows": stats["skippedShortRows"],
            "songsWithSkippedShort": len(stats["skippedShortBySong"]),
            "titles": sum(1 for plan in plans.values() if plan["matched"]),
            "uniqueTitles": len({plan["title"] for plan in plans.values() if plan["matched"]}),
            "pwmSnapshots": stats["pwmSnapshots"],
        },
        "matching": {
            "pairs": pair_records,
            "neverMatched": never_matched,
            "unmatchedSongs": [song["index"] for song in songs
                               if not plans[song["index"]]["matched"]],
        },
        "tuning": {
            "histogram": stats["tuningHistogram"],
            "snapshots": snapshot_records,
        },
        "omissions": omissions,
        "songs": song_records,
        "validation": {"checks": checks, "passed": True},
        "outputs": header_hashes,
    }


def build_report(args, rom, songs, snapshots, pairs, never_matched, plans, records, region,
                 checks, stats, library_counts, library_by_sha, header_hashes):
    lines = []
    add = lines.append

    def section(title):
        add("")
        add("=" * 100)
        add(title)
        add("=" * 100)

    add("CHRONO TRIGGER ROM IMPORT SLOT MAP -- GENERATED EVIDENCE")
    add("generator : tools/make_ct_rom_slot_map.py")
    add("fixtures  : %s" % args.rom)
    add("            %s\\*.spc (92 snapshots)" % args.spc_dir)
    add("oracle    : the snapshots' live DSP directories + driver tuning tables (the ROM holds the bytes)")
    add("rom       : %d bytes, sha256 %s" % (len(rom), sha256_hex(rom)))
    add("")
    add("counts: %d V4 headers, %d matched songs, %d (song, snapshot) pairs "
        "(%d exact + %d relocated), %d unmatched headers,"
        % (len(songs), len({pair["song"] for pair in pairs}), len(pairs), stats["exactPairs"],
           stats["relocatedPairs"], len(songs) - len({pair["song"] for pair in pairs})))
    add("        %d plan rows (%d resident, %d looped), %d omitted rows in %d songs, "
        "%d skipped-short rows in %d songs, %d titles."
        % (stats["totalRows"], stats["residentRows"], stats["loopedRows"],
           sum(len(plan["omittedRows"]) for plan in plans.values()),
           len(stats["omittedSongs"]), stats["skippedShortRows"],
           len(stats["skippedShortBySong"]), len({plan["title"] for plan in plans.values()
                                                   if plan["matched"]})))

    section("1. CARTRIDGE SAMPLE BANK (the packed length-prefixed BRR record chain)")
    add("records          : %d" % len(records))
    add("region           : 0x%06X .. 0x%06X (first record offset 0x%06X)"
        % (region[0], region[1], records[0]["recordOffset"]))
    add("first payload    : 0x%06X (record start + the 2-byte u16 length prefix)"
        % records[0]["payloadOffset"])
    add("payload bytes    : %d over %d records, each with a distinct payload (validated)"
        % (sum(record["lengthBytes"] for record in records), len(records)))
    add("payload lengths  : %d..%d bytes, all multiples of 9"
        % (min(record["lengthBytes"] for record in records),
           max(record["lengthBytes"] for record in records)))
    add("sample library   : %d rows (counts %r); used as a cross-check only"
        % (len(library_by_sha), library_counts))

    section("2. ROM V4 SONG HEADERS (95, in ROM offset order)")
    add("%4s  %-9s  %-7s  %-7s  %-6s  %-5s  %-7s  %s"
        % ("idx", "headerAt", "region", "end", "span", "tracks", "matched", "canonical snapshot"))
    for song in songs:
        plan = plans[song["index"]]
        add("%4d  0x%06X  0x%04X   0x%04X   %6d  %5d  %7s  %s"
            % (song["index"], song["headerAt"], song["regionAddr"], song["endAddr"], song["span"],
               song["trackCount"], "yes" if plan["matched"] else "no",
               plan["snapshot"] or ("<unmatched: junk/false-positive header, span %d>" % song["span"])))

    section("3. SNAPSHOT-TO-SONG MATCHING (track-region bytes)")
    add("pairs            : %d from %d matching snapshot files (%d exact, %d relocation-equal)"
        % (len(pairs), len(pairs), stats["exactPairs"], stats["relocatedPairs"]))
    add("matched songs    : %d (indices 1..82)" % len({pair["song"] for pair in pairs}))
    add("unmatched headers: %r" % [song["index"] for song in songs
                                   if not plans[song["index"]]["matched"]])
    add("never matched    : %r" % never_matched)
    add("")
    add("byte-identical pairs:")
    for pair in pairs:
        if pair["kind"] == "exact":
            add("  song %2d  span %4d  trackHash %s  %s"
                % (pair["song"], pair["span"], pair["trackHash"], pair["snapshot"]))
    add("")
    add("pointer-relocated pairs (differing bytes are whole 2-byte little-endian words sharing one")
    add("constant delta; the ROM words are the load-time relocation source):")
    for pair in pairs:
        if pair["kind"] != "relocated":
            continue
        add("  song %2d  span %4d  snapshot %s" % (pair["song"], pair["span"], pair["snapshot"]))
        add("    constant delta 0x%04X, %d changing bytes, %d differing words"
            % (pair["delta"], pair["changingBytes"], len(pair["pairs"])))
        for offset, rom_word, spc_word in pair["pairs"]:
            add("      track offset 0x%04X: ROM 0x%04X -> SPC 0x%04X (delta 0x%04X)"
                % (offset, rom_word, spc_word, pair["delta"]))
        add("    (the 90-pair census: 89 exact + this one relocated pair)")
    add("")
    add("duplicate captures per song (same track region, several snapshot files):")
    multi = {}
    for pair in pairs:
        multi.setdefault(pair["song"], []).append(pair["snapshot"])
    for song_index in sorted(multi):
        if len(multi[song_index]) > 1:
            add("  song %2d  %s" % (song_index, ", ".join(multi[song_index])))

    section("4. CANONICAL SNAPSHOT CHOICE (deterministic)")
    add("rule, in order (a capture annotation is the ripper's word, not the game's name):")
    add("  (1) exclude ID666 titles containing \"(Looped)\" (case-insensitive);")
    add("  (2) prefer a title with NO parentheses at all -- the plain base capture over an annotated")
    add("      \"(Extended)\"/\"(Variant N)\"/\"(No Water)\"/\"(Faster)\" take;")
    add("  (3) prefer a filename that does not start with \"999\";")
    add("  (4) smallest filename lexicographically.")
    add("fallback: if every surviving capture is annotated, (2) is skipped and (3)/(4) decide, so a")
    add("          capture family is never unresolvable.")
    add("songs with more than one matched capture:")
    for song_index in sorted(multi):
        if len(multi[song_index]) == 1:
            continue
        plan = plans[song_index]
        add("  song %2d -> %s (choice mode %s)"
            % (song_index, plan["snapshot"], plan["canonicalMode"]))
        for entry in plan["canonicalRanking"]:
            if entry["selected"]:
                decision = "SELECTED"
            elif entry["looped"]:
                decision = "excluded: (Looped) title"
            elif entry["annotated"] and plan["canonicalMode"] == "plain-title":
                decision = "not preferred: annotated title"
            else:
                decision = "not preferred: filename order"
            add("    %-44s title %-42s looped=%d annotated=%d  %s"
                % (repr(entry["snapshot"]), repr(entry["title"]), entry["looped"],
                   entry["annotated"], decision))
    add("plain base capture chosen for the annotated families:")
    for song_index in (13, 45, 47, 52):
        add("  song %2d -> %-42s title %r"
            % (song_index, plans[song_index]["snapshot"], plans[song_index]["title"]))
    add("song 24 (explicit spot check): canonical %r, title %r"
        % (plans[24]["snapshot"], plans[24]["title"]))

    section("5. PER-SONG PLAN SUMMARY")
    add("%4s  %-4s  %-5s  %-5s  %-5s  %-5s  %-6s  %-4s  %s"
        % ("idx", "span", "rows", "omit", "skip", "bank", "first", "loop", "snapshot"))
    for song in songs:
        plan = plans[song["index"]]
        if not plan["matched"]:
            continue
        loop_count = sum(1 for row in plan["rows"] if row["looped"])
        bank_rows = len(plan["rows"]) + plan["omitted"]
        add("%4d  %4d  %5d  %5d  %5d  %5d  %6d  %4d  %s"
            % (song["index"], plan["trackSpan"], len(plan["rows"]), plan["omitted"],
               plan["skippedShort"], bank_rows, plan["firstSlot"], loop_count, plan["snapshot"]))

    section("6. SLOT ROWS (the plan itself; loop offsets are BRR byte offsets)")
    add("columns: slot  ARAM start/loop (snapshot state)  ROM payload  length  loop  tuning  sha256")
    for song in songs:
        plan = plans[song["index"]]
        if not plan["matched"]:
            continue
        add("")
        add("song %d  %r  --  %s, track span %d, %d row(s), %d omitted, %d skipped-short, pwm=%d"
            % (song["index"], plans[song["index"]]["title"], plan["snapshot"], plan["trackSpan"],
               len(plan["rows"]), plan["omitted"], plan["skippedShort"], plan["pwm"]))
        for row in plan["rows"]:
            loop_text = ("0x%04X" % row["loopOffsetBytes"]) if row["looped"] else "none"
            add("  slot %3d  aram %04X/loop %04X  rom 0x%06X  len %5d  loop %-6s  tune 0x%04X  "
                "sha256 %s%s"
                % (row["slot"], row["aramStart"], row["aramLoop"], row["romOffset"],
                   row["brrBytes"], loop_text, row["tuningWord"], row["sha256"][:16],
                   "  resident" if row["resident"] else ""))
        for row in plan["omittedRows"]:
            add("  slot %3d  aram %04X  OMITTED: %d-byte payload sha256 %s is absent from the cartridge"
                % (row["slot"], row["aramStart"], row["brrBytes"], row["sha256"]))
        for row in plan["skippedShortRows"]:
            add("  slot %3d  aram %04X  SKIPPED (import floor): %d-byte payload sha256 %s, resident=%d"
                % (row["slot"], row["aramStart"], row["brrBytes"], row["sha256"], row["resident"]))

    section("7. OMITTED ROWS -- THE ONLY GAP")
    add("A row is omitted only when its exact BRR payload appears nowhere in the cartridge image.")
    add("%d song(s) lose exactly one row each: %r"
        % (len(stats["omittedSongs"]), stats["omittedSongs"]))
    for entry in stats["omittedPayloads"]:
        library_row = library_by_sha.get(entry["sha256"], {})
        add("")
        add("payload sha256 %s" % entry["sha256"])
        add("  length %d bytes (%d BRR block(s)), %d affected song(s): %r"
            % (entry["lengthBytes"], entry["lengthBytes"] // 9,
               len(entry["songs"]), entry["songs"]))
        add("  library row %r (source %r)"
            % (library_row.get("key", "?"), library_row.get("extraction", "?")))
        for song_index in entry["songs"]:
            plan = plans[song_index]
            slots = [row["slot"] for row in plan["omittedRows"]
                     if row["sha256"] == entry["sha256"]]
            add("    song %2d  %s  slot %s" % (song_index, plan["snapshot"], slots))

    section("8. SKIPPED-SHORT ROWS (THE SHARED IMPORT FLOOR, NOT AN OMISSION)")
    add("The C++ .spc slot bank is built on buildSnesAutoBankForImport, which skips any sample decoding")
    add("to fewer than kAutoMinPcmSamples (32) PCM frames. BRR blocks are 16 frames, so a 9-byte")
    add("single-block chain entry is below the floor: the snapshot's DIR still lists it, but the .spc")
    add("bank never makes an articulation from it. The ROM plan drops exactly the same rows, counted here.")
    add("result: %d skipped-short row(s) in %d song(s): %r"
        % (stats["skippedShortRows"], len(stats["skippedShortBySong"]),
           [(index, plans[index]["skippedShort"]) for index in stats["skippedShortBySong"]]))
    add("")
    add("NOTE: a row can be short AND absent from the cartridge (the 9-byte omitted payload in songs")
    add("11/21/23/39). That case is counted under `omitted`, never here: omission is about the")
    add("cartridge image and is decided first; this counter is about the import floor.")
    add("")
    for song in songs:
        plan = plans[song["index"]]
        if not plan["matched"] or not plan["skippedShortRows"]:
            continue
        add("song %2d  %s  (rows %d, omitted %d, skippedShort %d)"
            % (song["index"], plan["snapshot"], len(plan["rows"]), plan["omitted"],
               plan["skippedShort"]))
        for row in plan["skippedShortRows"]:
            add("  slot %3d  aram %04X  %d-byte payload sha256 %s  resident=%d"
                % (row["slot"], row["aramStart"], row["brrBytes"], row["sha256"], row["resident"]))

    section("9. RESIDENT ROWS (cartridge data outside the 62-record packed bank)")
    residents = {}
    for song in songs:
        plan = plans[song["index"]]
        for row in plan["rows"]:
            if not row["resident"]:
                continue
            key = (row["sha256"], row["romOffset"], row["brrBytes"])
            residents.setdefault(key, set()).add(song["index"])
    add("resident rows: %d over %d distinct payload placements"
        % (stats["residentRows"], len(residents)))
    for (sha, offset, length), song_set in sorted(residents.items(), key=lambda item: item[0][1]):
        add("  0x%06X  %5d bytes  sha256 %s  slots-seen-in %d song(s), first song %d"
            % (offset, length, sha[:16], len(song_set), min(song_set)))
    add("")
    add("The driver-resident run starts at ROM 0x740B6; a few tiny payloads are byte-identical")
    add("substrings elsewhere in the image (bytes.find's first occurrence is the plan's romOffset --")
    add("the content is identical, so the ROM route plays the same sample).")

    section("10. TUNING TABLE (driver instrument loader -> per-slot raw tuning word)")
    add("tuning-table address histogram: %r" % stats["tuningHistogram"])
    add("")
    add("Loader location histogram (the same fingerprint, moved 0x18 lower in one rip):")
    loader_histogram = {}
    for snapshot in snapshots:
        loader_histogram.setdefault(snapshot["tuning"]["loaderAt"], []).append(snapshot["name"])
    for loader_at in sorted(loader_histogram):
        names = loader_histogram[loader_at]
        add("  loader at ARAM 0x%04X in %d snapshot(s)%s"
            % (loader_at, len(names),
               "" if len(names) == 92 else ": %r" % names))
    add("")
    add("The one snapshot whose driver image sits 0x18 lower is:")
    for snapshot in snapshots:
        if snapshot["tuning"]["loaderAt"] != 0x1AD2:
            add("  %s: loader at ARAM 0x%04X (0x18 below the usual 0x1AD2), DIR slot 16 at 0x%04X,"
                " tuning table named by the loader = 0x%04X"
                % (snapshot["name"], snapshot["tuning"]["loaderAt"], snapshot["pwm"]["start"],
                   snapshot["tuning"]["tuning"]))
    add("")
    add("Measured delta from the task's expected values: the task predicted tuning table 0x1F00 for 91")
    add("snapshots and 0x1EE8 for the shifted one; MEASURED here the loader's immediate is page 0x1F00")
    add("in all 92 snapshots, including 314 Last Battle.spc (whose bytes at ARAM 0x1ABA are")
    add("'1c fd f6 00 1f ...' -> u16le(at+3) = 0x1F00). That is also what the C++ finder reads")
    add("(tests/ct_snes.cpp asserts 0x1F00; docs/94 section says the table is ARAM $1F00), so the")
    add("plan bakes the words read at table + 2*slot. Full per-snapshot table follows.")
    add("")
    add("%-43s %-8s %-8s %-8s %-6s %s"
        % ("snapshot", "table", "loader", "slot16", "pwm", "id666 title"))
    for snapshot in snapshots:
        add("%-43s 0x%04X   0x%04X   0x%04X   %-5s  %r"
            % (snapshot["name"], snapshot["tuning"]["tuning"], snapshot["tuning"]["loaderAt"],
               snapshot["pwm"]["start"], "yes" if snapshot["pwm"]["residentPwm"] else "NO",
               snapshot["title"]))

    section("11. SLOT-16 RESIDENT PWM")
    add("resident-PWM test (`buildSnesSpcSlotBankForImport`): DIR slot 16 (start,loop); walk 9-byte")
    add("blocks to an END bit; start >= 0x1000, start+walk <= 0x10000, walk multiple of 9,")
    add("(lastHeader & 3) == 3, loop == start + 9.")
    add("result: %d/%d snapshots pass" % (stats["pwmSnapshots"], len(snapshots)))
    add("slot-16 start histogram: %r"
        % {"0x%04X" % start: sum(1 for snapshot in snapshots
                                 if snapshot["pwm"]["start"] == start)
           for start in sorted({snapshot["pwm"]["start"] for snapshot in snapshots})})

    section("12. LIBRARY CROSS-CHECKS (library/banks/ct.sample_library.json as the oracle, not the source)")
    add("library counts: %r" % library_counts)
    add("every plan payload sha256 joins a library row with the same lengthBytes: yes "
        "(%d payload placements)" % stats["planPayloadCount"])
    add("for all 82 canonical snapshots the plan's loaded-slot set equals the library's slotsBySong set")
    add("MINUS the skipped-short slots: the library records every chain sample, while the .spc bank and")
    add("this plan drop the below-floor single-block entries (the omitted rows' slots stay in the set).")
    add("all 62 packed records appear in the plan; for every one the record's lengthBytes equals the")
    add("plan row's brrBytes, and the record payload is the library row the plan joins by sha256.")
    add("the two omitted payloads are snapshot-only library rows (source 'spc'), never cartridge rows.")

    section("13. TITLES (ID666 of the canonical snapshot)")
    add("%4s  %-42s  %s" % ("idx", "title", "canonical snapshot"))
    for song in songs:
        plan = plans[song["index"]]
        add("%4d  %-42r  %s"
            % (song["index"], plan["title"], plan["snapshot"] or "<unmatched: \"\" placeholder>"))
    add("")
    add("non-empty titles: %d, unique: %d, ASCII: yes, contains \"(Looped)\": no"
        % (sum(1 for plan in plans.values() if plan["matched"]),
           len({plan["title"] for plan in plans.values() if plan["matched"]})))
    parenthesized = [(song["index"], plans[song["index"]]["title"]) for song in songs
                     if plans[song["index"]]["matched"]
                     and ("(" in plans[song["index"]]["title"]
                          or ")" in plans[song["index"]]["title"])]
    add("titles containing parentheses: %r" % parenthesized)
    add("  only the Blackbird pair keeps parentheses, where they are part of the rip's track name;")
    add("  every other title is the plain base capture's name, with no capture annotation.")

    section("14. VALIDATION (hard checks: a failure stops the generator)")
    for check in checks:
        add("  PASS  %s" % check)

    section("15. OUTPUTS")
    for name in sorted(header_hashes):
        add("  %-8s sha256 %s" % (name, header_hashes[name]))
    add("  slot map header : %s" % args.out)
    add("  titles header   : %s" % args.titles_out)
    add("  plan json       : %s" % args.json)
    add("  this report     : %s" % args.report)

    section("16. FIXTURE NOTES (measured deltas from the task's stated expectations)")
    add("1) Cartridge offsets. The packed-bank REGION starts at 0x7730D and the first RECORD is at")
    add("   0x7730D; the first PAYLOAD byte is 0x7730F because each record is a 2-byte u16 length")
    add("   prefix followed by its payload (the library's row 1 romAddress is 0x7730F). This report")
    add("   validates region/first-record = 0x7730D and states the payload offset explicitly.")
    add("2) Tuning table address. The task expected 0x1F00 for 91 snapshots and 0x1EE8 for the")
    add("   shifted-driver snapshot; measured 0x1F00 in all 92 (see section 10). The shifted snapshot")
    add("   (314 Last Battle.spc) has its loader at ARAM 0x1ABA, 0x18 lower, and still names page")
    add("   0x1F00; the C++ finder therefore reads 0x1F00 + 2*slot for every snapshot, and the baked")
    add("   plan matches it.")
    add("3) Header index range. The table has 95 entries at indices 0..94, so the 13 unmatched headers")
    add("   are index 0 plus indices 83..94 (the task's \"83..95\" names the count, not the index range).")
    add("4) Canonical-capture rule refinement (added after the first delivery, at the Lead's request).")
    add("   The rule now excludes \"(Looped)\" titles (case-insensitive), then prefers a title with NO")
    add("   parentheses (the plain base capture), then a non-\"999\" filename, then the smallest")
    add("   filename; if every capture is annotated, the parentheses step is skipped. This changed the")
    add("   canonical snapshots of songs 13/45/47/52 from the annotated takes to the plain base")
    add("   captures (205 Lavos' Theme.spc, 204 People Without Hope.spc, 216 Underground Sewer.spc,")
    add("   999 Lavos Stirs.spc) and their titles to \"Lavos' Theme\", \"People Without Hope\",")
    add("   \"Underground Sewer\", \"Lavos Stirs\". Their plan rows come from the new snapshots (see")
    add("   sections 5 and 6); the only titles that keep parentheses are the Blackbird pair.")
    add("5) Import-floor correction (after the canonical refinement, at the Lead's request). The plan now")
    add("   drops chain rows below the C++ auto-bank floor (< 32 decoded PCM frames = one 9-byte BRR")
    add("   block) and counts them in `skippedShort`, because buildSnesAutoBankForImport never turns them")
    add("   into articulations and the built ROM bank refused song 52 over exactly such a row. Dropped: 9")
    add("   resident single-block rows in songs 4, 14 (two), 22, 34, 41, 44, 65, 70. Plan rows 1262 ->")
    add("   1252 (1262 was pre-canonical-refinement; 1261 -> 1252 from this filter), resident rows")
    add("   758 -> 749; omitted (cartridge-absent payloads) stays 7 songs. After the floor every plan")
    add("   row is at least 18 bytes, and a song's rows + omitted equals the .spc slot bank's")
    add("   articulation count for its canonical snapshot.")
    add("")
    return "\n".join(lines) + "\n"


# ------------------------------------------------------------------------------------------------
# Main
# ------------------------------------------------------------------------------------------------
def write_ascii(path, text):
    require(all(ord(character) < 128 for character in text),
            "refusing to write non-ASCII text to %s" % path)
    directory = os.path.dirname(os.path.abspath(path))
    if directory:
        os.makedirs(directory, exist_ok=True)
    temporary = path + ".tmp"
    with open(temporary, "w", encoding="ascii", newline="\n") as handle:
        handle.write(text)
    os.replace(temporary, path)


def generate(args):
    sample_tool = load_sample_library_tool()
    rom = load_rom(args.rom)
    snapshots = load_snapshots(args.spc_dir)
    library, library_by_sha, library_file_slots = load_library(args.library, rom)

    records, region = sample_tool.cart_bank(rom)
    require(len(records) > 0, "the cartridge's packed BRR bank was not found")
    records_by_sha = {}
    for record in records:
        payload = rom[record["payloadOffset"]:record["payloadOffset"] + record["lengthBytes"]]
        records_by_sha[sha256_hex(payload)] = record

    songs = scan_rom_songs(rom)
    for snapshot in snapshots:
        read_snapshot_facts(snapshot, sample_tool)
    pairs, never_matched = find_song_matches(snapshots, songs)
    plans = plan_songs(songs, snapshots, pairs, rom, records_by_sha, sample_tool)

    # Flatten the plan rows into one table: firstSlot is the flattened index.
    cursor = 0
    for song in songs:
        plan = plans[song["index"]]
        plan["firstSlot"] = cursor if plan["matched"] else 0
        cursor += len(plan["rows"])
    total_rows = cursor
    require(total_rows > 0, "no plan rows were produced")

    checks, stats = validate_fixture(songs, snapshots, pairs, never_matched, plans, records,
                                     records_by_sha, region, library_by_sha, library_file_slots, rom)
    require(stats["totalRows"] == total_rows,
            "internal row accounting mismatch (%d != %d)" % (stats["totalRows"], total_rows))

    slot_map_text = render_slot_map_header(plans)
    titles_text = render_titles_header(plans)
    validate_header_lines("ct_rom_slot_map_generated.h", slot_map_text)
    validate_header_lines("ct_rom_song_titles_generated.h", titles_text)

    header_hashes = {
        os.path.basename(args.out): sha256_hex(slot_map_text.encode("ascii")),
        os.path.basename(args.titles_out): sha256_hex(titles_text.encode("ascii")),
    }
    library_counts = library.get("counts", {})
    evidence = build_evidence(args, rom, songs, snapshots, pairs, never_matched, plans, records,
                              region, library_counts, checks, stats, library_by_sha, header_hashes)
    json_text = json.dumps(evidence, indent=1, sort_keys=True) + "\n"
    report_text = build_report(args, rom, songs, snapshots, pairs, never_matched, plans, records,
                               region, checks, stats, library_counts, library_by_sha, header_hashes)
    evidence["outputs"]["reportSha256"] = sha256_hex(report_text.encode("ascii"))
    evidence["outputs"]["jsonSha256"] = sha256_hex(json_text.encode("ascii"))

    write_ascii(args.out, slot_map_text)
    write_ascii(args.titles_out, titles_text)
    write_ascii(args.json, json_text)
    write_ascii(args.report, report_text)
    return {
        "songs": songs,
        "snapshots": snapshots,
        "pairs": pairs,
        "neverMatched": never_matched,
        "plans": plans,
        "stats": stats,
        "checks": checks,
        "sizes": {
            "slotMapLines": slot_map_text.count("\n"),
            "titlesLines": titles_text.count("\n"),
            "jsonBytes": len(json_text),
            "reportBytes": len(report_text),
        },
        "hashes": {
            "slotMap": header_hashes[os.path.basename(args.out)],
            "titles": header_hashes[os.path.basename(args.titles_out)],
            "json": evidence["outputs"]["jsonSha256"],
            "report": evidence["outputs"]["reportSha256"],
        },
        "paths": {"slotMap": args.out, "titles": args.titles_out, "json": args.json,
                  "report": args.report},
        "tuningHistogram": stats["tuningHistogram"],
        "omittedSongs": stats["omittedSongs"],
        "omittedPayloads": stats["omittedPayloads"],
        "skippedShortRows": stats["skippedShortRows"],
        "skippedShortBySong": stats["skippedShortBySong"],
        "loaderHistogram": {("0x%04X" % snapshot["tuning"]["loaderAt"]):
                            sum(1 for other in snapshots
                                if other["tuning"]["loaderAt"] == snapshot["tuning"]["loaderAt"])
                            for snapshot in snapshots},
    }


def print_summary(result):
    stats = result["stats"]
    relocated_pairs = [pair for pair in result["pairs"] if pair["kind"] == "relocated"]
    relocated_delta = relocated_pairs[0]["delta"] if relocated_pairs else 0
    print("CT ROM slot map generator")
    print("  headers        : %d (matched songs 1..82)" % len(result["songs"]))
    print("  pairs          : %d (%d exact + %d relocated delta 0x%04X)"
          % (len(result["pairs"]), stats["exactPairs"], stats["relocatedPairs"], relocated_delta))
    print("  unmatched      : %d headers; never-matched snapshots: %r"
          % (len(result["songs"]) - len({pair["song"] for pair in result["pairs"]}),
             result["neverMatched"]))
    print("  plan rows      : %d over %d songs (%d resident, %d looped)"
          % (stats["totalRows"], len({pair["song"] for pair in result["pairs"]}),
             stats["residentRows"], stats["loopedRows"]))
    print("  import floor   : %d skipped-short row(s) in songs %r (no plan row below %d bytes)"
          % (stats["skippedShortRows"], stats["skippedShortBySong"], 18))
    print("  omissions      : %d rows in songs %r"
          % (sum(len(plan["omittedRows"]) for plan in result["plans"].values()),
             result["omittedSongs"]))
    for entry in result["omittedPayloads"]:
        print("                   %d-byte sha256 %s -> songs %r"
              % (entry["lengthBytes"], entry["sha256"][:16], entry["songs"]))
    print("  tuning tables  : %r" % result["tuningHistogram"])
    print("  instrument loader at: %r"
          % {key: value for key, value in sorted(result["loaderHistogram"].items())})
    print("  pwm            : %d/%d snapshots" % (stats["pwmSnapshots"], len(result["snapshots"])))
    print("  titles         : %d non-empty, %d unique"
          % (sum(1 for plan in result["plans"].values() if plan["matched"]),
             len({plan["title"] for plan in result["plans"].values() if plan["matched"]})))
    choice_modes = {}
    for plan in result["plans"].values():
        if plan["matched"]:
            key = plan.get("canonicalMode", "")
            choice_modes[key] = choice_modes.get(key, 0) + 1
    print("  canonical mode : %r" % choice_modes)
    print("  wrote %s" % result["paths"]["slotMap"])
    print("  wrote %s" % result["paths"]["titles"])
    print("  wrote %s" % result["paths"]["json"])
    print("  wrote %s" % result["paths"]["report"])
    print("  sha256 slot map: %s" % result["hashes"]["slotMap"])
    print("  sha256 titles  : %s" % result["hashes"]["titles"])
    print("  sha256 json    : %s" % result["hashes"]["json"])
    print("  sha256 report  : %s" % result["hashes"]["report"])
    print("  sizes          : slot map %d lines, titles %d lines, json %d bytes, report %d bytes"
          % (result["sizes"]["slotMapLines"], result["sizes"]["titlesLines"],
             result["sizes"]["jsonBytes"], result["sizes"]["reportBytes"]))


def build_parser():
    parser = argparse.ArgumentParser(
        description="Generate the CT ROM import slot map and song-title headers from the fixtures.")
    parser.add_argument("--rom", default=DEFAULT_ROM,
                        help="the CT (USA) cartridge image (default: %(default)s)")
    parser.add_argument("--spc-dir", default=DEFAULT_SPC_DIR,
                        help="directory holding the 92 .spc snapshots (default: %(default)s)")
    parser.add_argument("--library", default=DEFAULT_LIBRARY,
                        help="the committed sample-library manifest (cross-check only; "
                             "default: %(default)s)")
    parser.add_argument("--out", default=DEFAULT_OUT,
                        help="slot-map header to write (default: %(default)s)")
    parser.add_argument("--titles-out", default=DEFAULT_TITLES_OUT,
                        help="song-titles header to write (default: %(default)s)")
    parser.add_argument("--json", default=DEFAULT_JSON,
                        help="analysis dump to write (default: %(default)s)")
    parser.add_argument("--report", default=DEFAULT_REPORT,
                        help="evidence report to write (default: %(default)s)")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        result = generate(args)
    except GeneratorError as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    print_summary(result)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

