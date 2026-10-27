#!/usr/bin/env python3
"""Bake CONTENT keys for the Chrono Trigger ROM slot plan, its percussion array, and a content-keyed plan.

WHY THIS HEADER EXISTS (2026-10-27). `ct_rom_slot_map_generated.h` records, for every matched song,
which sample sat in which S-DSP slot and the payload's byte offset in the **US** cartridge the table
was built from. That is the right address for the US dump, and the import path read it literally. But
the Chrono Trigger PSX disc carries the **Japan** cartridge in its `ROM.BIN`, and that revision holds
the same music bytes moved: measured on the disc's own ROM, all 1252 plan payloads are byte-identical
and 1251 of them sit exactly 0x92 bytes lower than the US offsets (the one other row is a 36-byte
all-zero/0xFF edge sample that also occurs at its recorded offset). Reading the US offsets in that
image returned the neighbouring sample's bytes for every instrument -- the user's "it does play the
SNES songs, but with the wrong samples". Its percussion array is translated differently again
(0x46 lower), so the recorded drum base is wrong there too.

The fix is a CONTENT JOIN, and this header carries its keys:
  * slot-plan rows: anchorHash = FNV-1a 64 of payload[0..16) (search key) and
    contentHash = SHA-256(payload)[0..7) (verifier);
  * the 83 percussion records: contentHash = SHA-256(record)[0..7) each;
  * ONE CONTENT-KEYED PLAN for the capture that matches NO US V4 header -- "999 Unknown Fanfare.spc".
    The Japan cartridge holds that song at TWO headers (81 and 82, the same 681-byte track region),
    whose spans do not equal any US plan row, so an index-keyed table cannot describe them. The plan
    below is read from that snapshot's live DSP directory (the same rules as the slot map), keyed by
    the SHA-256 of the song's track region, and its rows are located by content in any image.

NO GAME BYTES SHIP: only 64-bit hashes, plan numbers (slot/loop/tuning) and the capture's own title.

DERIVATION (deterministic; needs the gitignored fixtures on the development machine):
  * CTSNES/Chrono Trigger (USA).sfc -- payload bytes for the slot-plan fingerprints;
  * the committed `ct_rom_slot_map_generated.h` -- the authority for (slot, romOffset, brrBytes,
     loops, tuning); this generator adds join keys and does not change a plan field;
  * CTSNES/999 Unknown Fanfare.spc -- the capture for the content-keyed plan.
Payloads are range-checked and walked as BRR streams (9-byte blocks, END only on the last block);
a damaged fixture is an error, not a warning.

USAGE:
    python tools/make_ct_rom_sample_fingerprints.py
    python tools/make_ct_rom_sample_fingerprints.py --rom PATH --slot-map PATH --content-spc PATH --out PATH

Then re-stamp provenance:  python tools/check_generated_provenance.py --write
Output is deterministic: running twice produces a byte-identical file.
"""
from __future__ import annotations

import argparse
import glob
import hashlib
import importlib.util
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXTURES = os.path.join(ROOT, "CTSNES")
DEFAULT_ROM = os.path.join(FIXTURES, "Chrono Trigger (USA).sfc")
DEFAULT_SLOT_MAP = os.path.join(ROOT, "core", "include", "akseq", "codec", "snes",
                                "ct_rom_slot_map_generated.h")
DEFAULT_CONTENT_SPC = os.path.join(FIXTURES, "999 Unknown Fanfare.spc")
DEFAULT_OUT = os.path.join(ROOT, "core", "include", "akseq", "codec", "snes",
                           "ct_rom_sample_fingerprints_generated.h")

EXPECTED_ROW_COUNT = 1252
EXPECTED_DISTINCT_SPANS = 77
MIN_PAYLOAD_BYTES = 18
# The percussion record array, measured (snes_auto_bank.cpp's kCtDrumRecord* constants).
DRUM_RECORD_BASE = 0x71871
DRUM_RECORD_STRIDE = 36
DRUM_RECORD_SONGS = 83
DRUM_RECORDS_EXPECTED_VALID_ENTRIES = 185
# The content-keyed plan: the one capture that matches no US header. Measured on the CT PSX disc's Japan
# ROM: headers 81 and 82 carry this exact 681-byte track region (both), and the snapshot's title is the
# fanfare's real name.
CONTENT_SNAPSHOT_BASENAME = "999 Unknown Fanfare.spc"
CONTENT_TRACK_HASH = 0x3CCFDAFA77D67DD8  # SHA-256(track bytes)[0..7], little-endian u64
CONTENT_TRACK_SPAN = 681
CONTENT_TITLE = "Unknown Fanfare"
CONTENT_EXPECTED_ROWS = 15
CONTENT_LOADER_ADSR_PAGE = 0x1F80
CONTENT_ADSR_FILLER = ((0x00, 0x00), (0xFF, 0xFF), (0xC2, 0x1F))
CONTENT_IMPORT_FLOOR = 18

FNV_OFFSET_BASIS = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3


def fail(message):
    sys.stderr.write("error: %s\n" % message)
    raise SystemExit(1)


def require(condition, message):
    if not condition:
        fail(message)


def fnv1a64(data):
    value = FNV_OFFSET_BASIS
    for byte in data:
        value ^= byte
        value = (value * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return value


def sha256_u64le(data):
    return int.from_bytes(hashlib.sha256(data).digest()[:8], "little")


ROW_RE = re.compile(
    r"\{\s*(\d+)u,\s*0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u,"
    r"\s*0x([0-9A-Fa-f]+)u,\s*(\d+)u,\s*(\d+)u\s*\}")


def parse_slot_map(text):
    body = text.split("kCtRomSlotSamples[] = {", 1)
    if len(body) != 2:
        fail("the slot map header does not contain kCtRomSlotSamples")
    body = body[1].split("};", 1)[0]
    rows = []
    for match in ROW_RE.finditer(body):
        slot, loop, tune, offset, length, looped, resident = match.groups()
        rows.append({
            "slot": int(slot),
            "loopOffsetBytes": int(loop, 16),
            "tuningWord": int(tune, 16),
            "romOffset": int(offset, 16),
            "brrBytes": int(length, 16),
            "looped": int(looped),
            "resident": int(resident),
        })
    return rows


def brr_stream_is_well_formed(payload):
    """9-byte blocks; the block HEADER byte carries END (bit 0), set only on the last block."""
    if len(payload) < MIN_PAYLOAD_BYTES or len(payload) % 9 != 0:
        return False
    blocks = len(payload) // 9
    for block in range(blocks):
        header = payload[block * 9]
        if (header & 0x01) != 0 and block != blocks - 1:
            return False
    return (payload[(blocks - 1) * 9] & 0x01) != 0


def fingerprint_rows(rom, rows):
    out = []
    for index, row in enumerate(rows):
        offset = row["romOffset"]
        length = row["brrBytes"]
        if offset + length > len(rom):
            fail("row %d: payload range 0x%X+%d is outside the ROM" % (index, offset, length))
        payload = rom[offset:offset + length]
        if not brr_stream_is_well_formed(payload):
            fail("row %d (slot %d): ROM 0x%X+%d is not a well-formed BRR stream"
                 % (index, row["slot"], offset, length))
        out.append({
            "anchorHash": fnv1a64(payload[0:16]),
            "contentHash": sha256_u64le(payload),
        })
    return out


def drum_fingerprints(rom):
    needed = DRUM_RECORD_BASE + DRUM_RECORD_STRIDE * DRUM_RECORD_SONGS
    if len(rom) < needed:
        fail("the ROM is too small for the measured percussion array")
    valid = 0
    out = []
    for song in range(DRUM_RECORD_SONGS):
        start = DRUM_RECORD_BASE + DRUM_RECORD_STRIDE * song
        record = rom[start:start + DRUM_RECORD_STRIDE]
        for index in range(12):
            srcn = record[3 * index]
            if srcn == 0:
                continue
            if srcn > 0x3F or record[3 * index + 1] > 0x7F or record[3 * index + 2] >= 0x80:
                fail("percussion record %d is not the measured array shape" % song)
            valid += 1
        out.append(sha256_u64le(record))
    if valid != DRUM_RECORDS_EXPECTED_VALID_ENTRIES:
        fail("%d valid percussion entries, expected the measured %d"
             % (valid, DRUM_RECORDS_EXPECTED_VALID_ENTRIES))
    return out


def load_reviewed_tools():
    """The reviewed Python ports of the sample-bank and snapshot algorithms (one implementation)."""
    path = os.path.join(ROOT, "tools", "make_ct_rom_slot_map.py")
    require(os.path.exists(path), "the reviewed slot-map tool is missing: %s" % path)
    spec = importlib.util.spec_from_file_location("make_ct_rom_slot_map", path)
    require(spec is not None and spec.loader is not None, "could not load %s" % path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module, module.load_sample_library_tool()


def content_plan(module, sample_tool, spc_path):
    """The capture's live DIR as a slot plan, plus its track hash. Mirrors the slot map's own rules."""
    with open(spc_path, "rb") as handle:
        data = handle.read()
    require(len(data) >= module.SPC_MIN_SIZE,
            "content capture %s is shorter than a .spc container" % spc_path)
    snapshot = {
        "name": os.path.basename(spc_path),
        "data": data,
        "aram": data[module.SPC_HEADER_BYTES:module.SPC_HEADER_BYTES + module.SPC_ARAM_BYTES],
        "dsp": data[module.SPC_DSP_OFFSET:module.SPC_DSP_OFFSET + module.SPC_DSP_BYTES],
    }
    module.read_snapshot_facts(snapshot, sample_tool)
    require(snapshot["span"] == CONTENT_TRACK_SPAN,
            "content capture's track span is %d, expected the measured %d"
            % (snapshot["span"], CONTENT_TRACK_SPAN))
    require(snapshot["title"] == CONTENT_TITLE,
            "content capture's ID666 title is %r, expected %r"
            % (snapshot["title"], CONTENT_TITLE))
    aram = snapshot["aram"]
    dsp = snapshot["dsp"]
    dir_page = dsp[module.SPC_DIR_REG_PAGE] << 8
    require(dir_page + 0x400 <= module.SPC_ARAM_BYTES,
            "content capture names a DSP directory page outside ARAM")
    slot_by_start = {}
    for slot in range(256):
        at = dir_page + slot * 4
        start = module.read_u16(aram, at)
        if start in (0, 0xFFFF):
            continue
        slot_by_start.setdefault(start, slot)
    tuning_table = snapshot["tuning"]["tuning"]
    require(tuning_table == 0x1F00,
            "content capture's tuning table is 0x%X, expected the measured 0x1F00" % tuning_table)
    rows = []
    for sample in snapshot["chain"]:
        start = sample["start"]
        length = sample["length"]
        slot = slot_by_start.get(start)
        require(slot is not None,
                "content capture: chain sample at ARAM 0x%04X has no DSP directory slot" % start)
        require(slot != 16, "content capture: a chain row maps to the driver's PWM slot 16")
        payload = aram[start:start + length]
        require(brr_stream_is_well_formed(payload),
                "content capture: slot %d's payload is not a well-formed BRR stream" % slot)
        require(length >= CONTENT_IMPORT_FLOOR,
                "content capture: slot %d's payload is below the shared import floor" % slot)
        looped = bool((sample["endHeader"] & 2) != 0 and start < sample["loop"] < start + length)
        adsr = module.read_u16(aram, CONTENT_LOADER_ADSR_PAGE + 2 * slot) if slot < 64 else 0xFFFF
        adsr_valid = adsr != 0xFFFF and (aram[CONTENT_LOADER_ADSR_PAGE + 2 * slot],
                                         aram[CONTENT_LOADER_ADSR_PAGE + 2 * slot + 1]) not in CONTENT_ADSR_FILLER
        rows.append({
            "slot": slot,
            "loopOffsetBytes": (sample["loop"] - start) if looped else 0xFFFF,
            "tuningWord": module.read_u16(aram, tuning_table + 2 * slot),
            "romOffset": 0,  # unknown in any image; the content join supplies it
            "brrBytes": length,
            "looped": 1 if looped else 0,
            "resident": 0,  # a content-joined row is not one of the US plan's packed/resident rows
            "anchorHash": fnv1a64(payload[0:16]),
            "contentHash": sha256_u64le(payload),
            "adsr": adsr if adsr_valid else 0xFFFF,
        })
    rows.sort(key=lambda row: row["slot"])
    require(len(rows) == CONTENT_EXPECTED_ROWS,
            "content capture: %d plan row(s), expected the measured %d"
            % (len(rows), CONTENT_EXPECTED_ROWS))
    require(len({row["slot"] for row in rows}) == len(rows),
            "content capture: two plan rows claim the same slot")
    track_hash = sha256_u64le(snapshot["trackBytes"])
    require(track_hash == CONTENT_TRACK_HASH,
            "content capture: track hash 0x%016X, expected the measured 0x%016X"
            % (track_hash, CONTENT_TRACK_HASH))
    return {"trackHash": track_hash, "title": CONTENT_TITLE, "pwm": 1 if snapshot["pwm"]["residentPwm"] else 0,
            "rows": rows}


PROSE = """\
// GENERATED FILE -- do not edit by hand. Regenerate with
//     python tools/make_ct_rom_sample_fingerprints.py
//     python tools/check_generated_provenance.py --write
// (input fixtures gitignored: CTSNES/Chrono Trigger (USA).sfc, CTSNES/999 Unknown Fanfare.spc and the
// committed slot map header).
//
// WHY: CONTENT JOIN FOR A REGIONAL REVISION OF THE SAME CARTRIDGE (docs/124 section 124.6).
// `ct_rom_slot_map_generated.h`'s `romOffset` is where a sample sits in the US cartridge. The Japan
// cartridge on the Chrono Trigger PSX disc holds the same music bytes at different offsets (measured:
// 1251 of 1252 payloads exactly 0x92 bytes lower, the other a repeated edge sample), so the import path
// cannot read them by address. One fingerprint per slot-plan row -- index-aligned with
// `kCtRomSlotSamples` -- lets it find each payload by content instead.
//
// THE FIELDS (little-endian u64): `anchorHash` is FNV-1a 64 over the payload's first 16 bytes (a cheap
// search key); `contentHash` is SHA-256(payload)[0..7] (the verifier). A located candidate is accepted
// only when the whole payload's SHA-256 matches, so a coincidental anchor hit cannot select a wrong
// sample. NO GAME BYTES ARE BAKED -- only hashes, plan numbers and the capture's own title.
//
// THE PERCUSSION ARRAY: `kCtDrumRecordHashes` is one SHA-256[0..7] per 36-byte record of the measured
// 83-record array at ROM 0x71871. A regional revision translates the array (the Japan ROM: 0x46 lower)
// and may change a few records (2 of 83 there, past its 81 kits), so the import path locates the array by
// its measured shape AND by how many of its records match this table; a shape-valid lookalike table fails
// the hash count. It then reads the IMAGE's own records, not this table.
//
// THE CONTENT-KEYED PLAN: the Japan ROM holds the capture "999 Unknown Fanfare.spc" at two V4 headers
// (81/82) whose 681-byte track regions match no US plan row, so an index-keyed table cannot describe it.
// `kCtRomContentPlans` keys a plan by SHA-256(track region)[0..7]; its rows carry no romOffset (unknown in
// any image) and are located purely by the content join. `kCtRomContentSlotAdsrs` is the capture's own
// $1F80 envelope pair per row (kCtRomNoEnvelope = keep the bank default).
//
// A consumer must also keep its existing guards: probe the image as Chrono Trigger's V4-CT driver and
// require the song's track span to equal the plan's `trackSpan` before applying an INDEX plan. The US dump
// verifies at the recorded offsets and needs no scan.
//
// Counts: 1252 slot rows over 82 matched songs, 77 distinct payload spans, 83 percussion records, 1
// content-keyed plan (15 rows). The tables are plain constexpr aggregate data and are expected to compile
// warning-free as C++20.
"""


def render(rows, fingerprints, drum_hashes, content):
    lines = PROSE.splitlines()
    lines.append("")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append('#include "akseq/codec/snes/ct_rom_slot_map_generated.h"  // kCtRomSlotSamples, index-aligned')
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append("// One row per `kCtRomSlotSamples` row, in the same order.")
    lines.append("inline constexpr std::size_t kCtRomSampleFingerprintCount = %d;" % len(fingerprints))
    lines.append("")
    lines.append("struct CtRomSampleFingerprint {")
    lines.append("  std::uint64_t anchorHash = 0;   // FNV-1a 64 of payload[0..16): the search key")
    lines.append("  std::uint64_t contentHash = 0;  // SHA-256(payload)[0..7], little-endian: the verifier")
    lines.append("};")
    lines.append("")
    lines.append("inline constexpr CtRomSampleFingerprint kCtRomSampleFingerprints[] = {")
    for index, row in enumerate(rows):
        fingerprint = fingerprints[index]
        lines.append(
            "    {0x%016XULL, 0x%016XULL},  // row %d, slot %d: ROM 0x%X, %d byte(s)"
            % (fingerprint["anchorHash"], fingerprint["contentHash"],
               index, row["slot"], row["romOffset"], row["brrBytes"]))
    lines.append("};")
    lines.append("")
    lines.append("static_assert(std::size(kCtRomSampleFingerprints) == std::size(kCtRomSlotSamples),")
    lines.append('              "the fingerprint table must stay index-aligned with the slot plan");')
    lines.append("")
    lines.append("// The fingerprint for a `kCtRomSlotSamples` index, or nullptr when out of range.")
    lines.append("[[nodiscard]] constexpr const CtRomSampleFingerprint* ctRomSampleFingerprint(")
    lines.append("    std::size_t rowIndex) noexcept {")
    lines.append("  if (rowIndex >= std::size(kCtRomSampleFingerprints)) return nullptr;")
    lines.append("  return &kCtRomSampleFingerprints[rowIndex];")
    lines.append("}")
    lines.append("")
    lines.append("// One SHA-256(payload)[0..7] per percussion record of the measured 83-record array.")
    lines.append("inline constexpr std::size_t kCtDrumRecordHashCount = %d;" % len(drum_hashes))
    lines.append("")
    lines.append("inline constexpr std::uint64_t kCtDrumRecordHashes[] = {")
    for song, content_hash in enumerate(drum_hashes):
        lines.append("    0x%016XULL,  // record %d: ROM 0x%X"
                     % (content_hash, song, DRUM_RECORD_BASE + DRUM_RECORD_STRIDE * song))
    lines.append("};")
    lines.append("")
    lines.append("// ---- THE CONTENT-KEYED PLAN (a capture the US slot map has no index for) -------------------")
    lines.append("")
    lines.append("// kCtRomNoEnvelope (ct_rom_slot_adsr_generated.h): this row keeps the bank's default envelope, i.e.")
    lines.append("// the capture's page holds filler (00/00, FF/FF or the C2/1F pointer) for that slot.")
    lines.append("")
    lines.append("struct CtRomContentPlan {")
    lines.append("  std::uint64_t trackHash = 0;  // SHA-256(track region)[0..7], little-endian")
    lines.append("  std::uint32_t firstRow = 0;   // index into kCtRomContentSlotSamples")
    lines.append("  std::uint16_t rowCount = 0;")
    lines.append("  std::uint8_t pwm = 0;         // the driver-resident slot-16 PWM row applies")
    lines.append("  const char* title = \"\";      // the capture's own ID666 title")
    lines.append("};")
    lines.append("")
    lines.append("inline constexpr CtRomSlotSample kCtRomContentSlotSamples[] = {")
    for row in content["rows"]:
        loop_text = "loop 0x%04X" % row["loopOffsetBytes"] if row["looped"] else "one-shot"
        lines.append(
            "    {%uu, 0x%04Xu, 0x%04Xu, 0x%08Xu, 0x%08Xu, %uu, %uu},  // slot %d: content-joined, %s"
            % (row["slot"], row["loopOffsetBytes"], row["tuningWord"], row["romOffset"],
               row["brrBytes"], row["looped"], row["resident"], row["slot"], loop_text))
    lines.append("};")
    lines.append("")
    lines.append("inline constexpr CtRomSampleFingerprint kCtRomContentSlotFingerprints[] = {")
    for row in content["rows"]:
        lines.append("    {0x%016XULL, 0x%016XULL},  // slot %d"
                     % (row["anchorHash"], row["contentHash"], row["slot"]))
    lines.append("};")
    lines.append("")
    lines.append("static_assert(std::size(kCtRomContentSlotFingerprints) == std::size(kCtRomContentSlotSamples),")
    lines.append('              "the content plan rows and their fingerprints must stay index-aligned");')
    lines.append("")
    lines.append("inline constexpr std::uint16_t kCtRomContentSlotAdsrs[] = {")
    for row in content["rows"]:
        lines.append("    0x%04XU,  // slot %d" % (row["adsr"], row["slot"]))
    lines.append("};")
    lines.append("")
    lines.append("static_assert(std::size(kCtRomContentSlotAdsrs) == std::size(kCtRomContentSlotSamples),")
    lines.append('              "the content plan must carry one envelope pair per row");')
    lines.append("")
    lines.append("inline constexpr CtRomContentPlan kCtRomContentPlans[] = {")
    lines.append('    {0x%016XULL, 0u, %uu, %uu, "%s"},'
                 % (content["trackHash"], len(content["rows"]), content["pwm"], content["title"]))
    lines.append("};")
    lines.append("")
    lines.append("// The content-keyed plan for a song's track-region hash, or nullptr when none is baked.")
    lines.append("[[nodiscard]] constexpr const CtRomContentPlan* ctRomContentPlanForTrackHash(")
    lines.append("    std::uint64_t trackHash) noexcept {")
    lines.append("  for (const CtRomContentPlan& plan : kCtRomContentPlans) {")
    lines.append("    if (plan.trackHash == trackHash) return &plan;")
    lines.append("  }")
    lines.append("  return nullptr;")
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom", default=DEFAULT_ROM)
    parser.add_argument("--slot-map", default=DEFAULT_SLOT_MAP)
    parser.add_argument("--content-spc", default=DEFAULT_CONTENT_SPC)
    parser.add_argument("--out", default=DEFAULT_OUT)
    args = parser.parse_args()

    with open(args.rom, "rb") as handle:
        rom = handle.read()
    with open(args.slot_map, encoding="utf-8") as handle:
        slot_map = handle.read()
    rows = parse_slot_map(slot_map)
    require(len(rows) == EXPECTED_ROW_COUNT,
            "%d slot-plan row(s), expected %d -- the slot map changed; regenerate in step"
            % (len(rows), EXPECTED_ROW_COUNT))
    distinct = len({(row["romOffset"], row["brrBytes"]) for row in rows})
    require(distinct == EXPECTED_DISTINCT_SPANS,
            "%d distinct payload span(s), expected %d" % (distinct, EXPECTED_DISTINCT_SPANS))
    fingerprints = fingerprint_rows(rom, rows)
    drum_hashes = drum_fingerprints(rom)
    require(os.path.exists(args.content_spc),
            "the content capture is missing: %s" % args.content_spc)
    module, sample_tool = load_reviewed_tools()
    content = content_plan(module, sample_tool, args.content_spc)
    text = render(rows, fingerprints, drum_hashes, content)
    with open(args.out, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    print("wrote %s: %d slot row(s), %d distinct span(s), %d percussion record(s), %d content row(s)"
          % (args.out, len(fingerprints), distinct, len(drum_hashes), len(content["rows"])))


if __name__ == "__main__":
    main()
