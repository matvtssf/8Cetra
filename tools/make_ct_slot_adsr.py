#!/usr/bin/env python3
"""Bake Chrono Trigger's PER-PROGRAM ENVELOPE table for the ROM route.

WHY THIS TABLE EXISTS. A CT note's envelope shape on the cartridge comes from the S-DSP
(ADSR1, ADSR2) pair the driver's instrument loader copies out of ARAM `$1F80 + 2*program`
into the voice cells at `$F540/$F541` at note start (docs/94 section 2.5; the snapshot's live
per-voice shadow agrees with the captured DSP registers). The `.spc` route reads that page out
of the snapshot it loaded, so it needs nothing baked. The ROM route has no ARAM: the cartridge
holds the song's BYTES but the per-song view of which sample (and therefore which envelope)
sits in which slot is runtime state -- the same finding that made `ct_rom_slot_map_generated.h`
bake the per-slot tuning words from the snapshots. This table is the envelope half of that
same join, and it is what makes `--rom ... --snes-song N` play a CT song with the cartridge's
envelope instead of the bank's neutral `$FF/$E0` (sustain rate 0 = "hold for ever", the
reported "missing ADSR").

WHERE THE DATA COMES FROM, AND WHY THE INPUT IS THE PLAN. For every ROM song the slot plan
(`scratch/ct/ct_rom_plan.json`, written by `tools/make_ct_rom_slot_map.py`) records the
CANONICAL snapshot capture and the slots that song's programs name. This generator reads each
canonical capture's ARAM page at `$1F80` and transcribes the pair per slot. It does NOT re-run
the canonical-capture choice: that choice is the slot map's own decision, already committed in
`ct_rom_song_titles_generated.h` / `ct_rom_slot_map_generated.h`, and re-deriving it here would
mean two places could disagree about which capture a title (and this table) came from. The plan
JSON is a generated artifact of the same tool run, so the workflow is:

    python tools/make_ct_rom_slot_map.py     # the plan (needs the CTSNES fixtures)
    python tools/make_ct_slot_adsr.py        # this table, from that plan + the snapshots
    python tools/check_generated_provenance.py --write

THE FILLER RULE, MEASURED. The page's unused tail holds `00 00` (an unloaded slot), `FF FF` (an
untouched page area) or a repeated `C2 1F` word (the value `$1FC2`, the sequence-init pointer).
None of those is an envelope: a `$C2/$1F` envelope would mean sustain level 0 with sustain rate
31, an instant drop to silence, which no cartridge instrument uses. They are written as the
sentinel and the ROM route then keeps the bank row's envelope for that program, which is the
honest answer for the seven captures whose page is filler throughout (the `999` ambient/SFX
rips: Blackbird Outside, Strong Wind, Earthquake, Rain and Flowing Water, Tsunami, Fall of Zeal,
Ocean Waves).

THE HARD CHECKS ARE THE POINT. A fixture restore can silently swap a capture's content (this
round found exactly that: `999 Lavos Stirs.spc` came back from a foreign rip pack during the
2026-10-20 fixture restore, with a different ID666 title). The checks below catch a changed
snapshot set, a changed page address or a changed filler pattern by failing the generator.
"""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import sys

DEFAULT_PLAN = pathlib.Path("scratch/ct/ct_rom_plan.json")
DEFAULT_SNAPSHOTS = pathlib.Path("CTSNES")
DEFAULT_OUT = pathlib.Path("core/include/akseq/codec/snes/ct_rom_slot_adsr_generated.h")

SPC_ARAM_OFFSET = 0x100
SPC_ARAM_BYTES = 0x10000
INSTRUMENT_LOADER_PREFIX = bytes((0x1C, 0xFD, 0xF6, 0x00))
INSTRUMENT_LOADER_BYTES = 24
EXPECTED_LOADER_TUNING = 0x1F00
EXPECTED_LOADER_ADSR = 0x1F80
SLOT_ADSR_SLOTS = 64          # the S-DSP SRCN operand is six bits
SLOT_ENVELOPE_SENTINEL = 0xFFFF
SLOT_ENVELOPE_FILLER = ((0x00, 0x00), (0xFF, 0xFF), (0xC2, 0x1F))
EXPECTED_ROM_SONGS = 95
EXPECTED_MATCHED_SONGS = tuple(range(1, 83))
# MEASURED: these seven canonical captures hold no real pair in any of their plan slots; the page
# is filler there. A new index appearing here means the fixture set or the canonical choice
# changed -- update this tuple deliberately after measuring, never let it drift unreported.
EXPECTED_NO_ENVELOPE_SONGS = (26, 34, 53, 67, 71, 74, 75)
# MEASURED: real pairs over the 82 matched songs' 64 slots.
EXPECTED_ENVELOPE_PAIRS = 1372
# MEASURED pairs the S-DSP field order rests on (102 Chrono Trigger.spc, song 24): program 32 is
# $FE/$E0 (attack 14, decay 7, sustain level 7, sustain rate 0) and program 33 is $FF/$E0.
EXPECTED_SONG24_PAIR32 = 0xE0FE
EXPECTED_SONG24_PAIR33 = 0xE0FF


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit("error: " + message)


def read_u16(aram: bytes, at: int) -> int:
    return aram[at] | (aram[at + 1] << 8)


def find_instrument_tables(aram: bytes) -> dict:
    """`findV4InstrumentTables` transcribed: locate the loader and read its two page immediates."""
    if len(aram) < INSTRUMENT_LOADER_BYTES:
        return {"tuning": 0, "adsr": 0, "loaderAt": -1}
    for at in range(0, len(aram) - INSTRUMENT_LOADER_BYTES + 1):
        if aram[at:at + 4] != INSTRUMENT_LOADER_PREFIX:
            continue
        if (aram[at + 5] != 0xD5 or aram[at + 8] != 0xF6 or aram[at + 9] != 0x01
                or aram[at + 11] != 0xD5 or aram[at + 14] != 0xF6 or aram[at + 15] != 0x80
                or aram[at + 20] != 0xF6 or aram[at + 21] != 0x81):
            continue
        return {"tuning": read_u16(aram, at + 3), "adsr": read_u16(aram, at + 15),
                "loaderAt": at}
    return {"tuning": 0, "adsr": 0, "loaderAt": -1}


def read_slot_envelopes(aram: bytes, adsr_page: int, slots: int = SLOT_ADSR_SLOTS) -> list:
    """The (ADSR1, ADSR2) pair per slot, packed as `adsr2 << 8 | adsr1`; sentinel = no envelope."""
    out = [SLOT_ENVELOPE_SENTINEL] * slots
    if not adsr_page:
        return out
    for slot in range(slots):
        at = adsr_page + 2 * slot
        if at + 2 > len(aram):
            break
        adsr1, adsr2 = aram[at], aram[at + 1]
        if (adsr1, adsr2) in SLOT_ENVELOPE_FILLER:
            continue
        out[slot] = (adsr2 << 8) | adsr1
    return out


def load_plan(path: pathlib.Path) -> dict:
    require(path.exists(), "the slot plan is missing: %s (run tools/make_ct_rom_slot_map.py "
                           "first; it needs the CTSNES fixtures)" % path)
    return json.loads(path.read_text(encoding="utf-8"))


def build_rows(plan: dict, snapshots: pathlib.Path) -> tuple:
    songs = plan.get("songs") or []
    require(len(songs) == EXPECTED_ROM_SONGS,
            "the plan holds %d song entries, expected %d" % (len(songs), EXPECTED_ROM_SONGS))
    matched = [song for song in songs if song.get("matched")]
    require(tuple(sorted(song["index"] for song in matched)) == EXPECTED_MATCHED_SONGS,
            "the plan's matched songs are %r, expected 1..82"
            % (sorted(song["index"] for song in matched),))
    rows = {}
    total_pairs = 0
    no_envelope = []
    for song in songs:
        index = song["index"]
        if not song.get("matched"):
            rows[index] = [SLOT_ENVELOPE_SENTINEL] * SLOT_ADSR_SLOTS
            continue
        name = song["snapshot"]
        path = snapshots / name
        require(path.exists(), "song %d's canonical snapshot %r is absent from %s"
                % (index, name, snapshots))
        blob = path.read_bytes()
        require(len(blob) >= SPC_ARAM_OFFSET + SPC_ARAM_BYTES,
                "%r is too short to be an .spc" % name)
        aram = blob[SPC_ARAM_OFFSET:SPC_ARAM_OFFSET + SPC_ARAM_BYTES]
        tables = find_instrument_tables(aram)
        require(tables["tuning"] == EXPECTED_LOADER_TUNING,
                "%r: the instrument loader names tuning page 0x%04X, expected 0x%04X"
                % (name, tables["tuning"], EXPECTED_LOADER_TUNING))
        require(tables["adsr"] == EXPECTED_LOADER_ADSR,
                "%r: the instrument loader names envelope page 0x%04X, expected 0x%04X"
                % (name, tables["adsr"], EXPECTED_LOADER_ADSR))
        values = read_slot_envelopes(aram, tables["adsr"])
        rows[index] = values
        total_pairs += sum(1 for value in values if value != SLOT_ENVELOPE_SENTINEL)
        missing = [slot for slot in song["slots"]
                   if slot < SLOT_ADSR_SLOTS and values[slot] == SLOT_ENVELOPE_SENTINEL]
        if missing:
            no_envelope.append(index)
    require(tuple(sorted(no_envelope)) == EXPECTED_NO_ENVELOPE_SONGS,
            "songs whose plan slots carry no envelope are %r, expected %r"
            % (sorted(no_envelope), EXPECTED_NO_ENVELOPE_SONGS))
    require(total_pairs == EXPECTED_ENVELOPE_PAIRS,
            "%d real pair(s) over the matched songs' %d slots, expected %d"
            % (total_pairs, len(matched) * SLOT_ADSR_SLOTS, EXPECTED_ENVELOPE_PAIRS))
    require(rows[24][32] == EXPECTED_SONG24_PAIR32,
            "song 24 program 32 is 0x%04X, expected 0x%04X ($FE/$E0)" % (rows[24][32],
                                                                        EXPECTED_SONG24_PAIR32))
    require(rows[24][33] == EXPECTED_SONG24_PAIR33,
            "song 24 program 33 is 0x%04X, expected 0x%04X ($FF/$E0)" % (rows[24][33],
                                                                        EXPECTED_SONG24_PAIR33))
    return rows, total_pairs, no_envelope


PROSE = """\
// GENERATED FILE -- do not edit by hand. Regenerate with
//     python tools/make_ct_slot_adsr.py
// (input: the slot plan tools/make_ct_rom_slot_map.py writes at scratch/ct/ct_rom_plan.json plus
// the 92 CTSNES/*.spc snapshots -- fixtures are gitignored, so this header is the only form the
// data can ship in).
//
// CHRONO TRIGGER'S PER-PROGRAM ENVELOPE TABLE, for the ROM route.
//
// THE DEFECT THIS CLOSES. A CT note's envelope comes from the S-DSP (ADSR1, ADSR2) pair the
// driver's instrument loader copies out of ARAM `$1F80 + 2*program` into the voice cells at
// `$F540/$F541` when the note starts (docs/94 section 2.5; the snapshot's live per-voice shadow
// agrees with the captured DSP registers). The `.spc` route reads that page from the snapshot it
// loaded. The ROM route has no ARAM and no per-song view of which sample sat in which slot -- that
// is runtime state the cartridge does not carry -- so before this table every ROM-route CT note
// kept the bank's neutral `$FF/$E0`: instant attack and sustain rate 0, which the S-DSP's rate
// table defines as HOLD FOR EVER. The reported "some songs are missing adsr" was exactly that,
// and the cartridge's sustain rate is the audible decay of a CT instrument.
//
// WHAT A VALUE MEANS. `adsr2 << 8 | adsr1`, the two raw S-DSP bytes: AR = ADSR1 bits 3-0,
// DR = bits 6-4 (bit 7 is the ADSR/GAIN mode select), SL = ADSR2 bits 7-5, SR = bits 4-0
// (docs/46 section 2.1). `kCtRomNoEnvelope` marks a slot the page carries no pair for: `00 00`
// an unloaded slot, `FF FF` an untouched page area, or the repeated `C2 1F` pointer filler (the
// value `$1FC2`) -- none of which is an envelope. Seven `999` ambient captures have only filler
// in every plan slot (Blackbird Outside, Strong Wind, Earthquake, Rain and Flowing Water,
// Tsunami, Fall of Zeal, Ocean Waves); their ROM songs keep the bank default and say so.
//
// WHERE IT COMES FROM. Every ROM song's canonical snapshot capture, as recorded by the slot plan
// (the same join `ct_rom_slot_map_generated.h` bakes the tuning words from), read at the page the
// driver's own instrument loader names. MEASURED: the page is `$1F80` and the tuning page
// `$1F00` in all 92 captures, and a CT song's programs are 32+ (slots 0..9 hold the resident
// set's `$FF/$E0`). The example the S-DSP field order rests on: song 24 / `102 Chrono
// Trigger.spc` program 32 = `$FE/$E0` (attack 14, decay 7, sustain level 7, sustain rate 0).
//
// The header is expected to compile warning-free as C++20.
"""


def render(rows: dict) -> str:
    lines = PROSE.splitlines()
    lines.append("")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append("// One table entry per ROM probe song index (the same 95 headers the slot map covers).")
    lines.append("inline constexpr std::size_t kCtRomSlotAdsrSongs = %d;" % EXPECTED_ROM_SONGS)
    lines.append("")
    lines.append("// The S-DSP SRCN operand is six bits, so no program above 63 exists to key this table.")
    lines.append("inline constexpr std::size_t kCtRomSlotAdsrSlots = %d;" % SLOT_ADSR_SLOTS)
    lines.append("")
    lines.append("// The slot holds no envelope: the snapshot's page carries filler there.")
    lines.append("inline constexpr std::uint16_t kCtRomNoEnvelope = 0x%04X;" % SLOT_ENVELOPE_SENTINEL)
    lines.append("")
    lines.append("// `adsr2 << 8 | adsr1` per (ROM song, program); kCtRomNoEnvelope when absent.")
    lines.append("inline constexpr std::uint16_t kCtRomSongSlotAdsr[kCtRomSlotAdsrSongs]"
                 "[kCtRomSlotAdsrSlots] = {")
    for index in range(EXPECTED_ROM_SONGS):
        values = rows[index]
        require(len(values) == SLOT_ADSR_SLOTS,
                "song %d carries %d slot(s), expected %d" % (index, len(values), SLOT_ADSR_SLOTS))
        row = ", ".join("0x%04X" % value for value in values)
        lines.append("    {%s},  // song %d" % (row, index))
    lines.append("};")
    lines.append("")
    lines.append("// The S-DSP (ADSR1, ADSR2) pair for one song's program, false when that slot holds no")
    lines.append("// envelope. `program` is the sequence's $DC operand, i.e. the S-DSP SRCN slot.")
    lines.append("[[nodiscard]] constexpr bool ctRomSlotAdsrFor(int songIndex, int program,")
    lines.append("                                            std::uint8_t* adsr1,")
    lines.append("                                            std::uint8_t* adsr2) noexcept {")
    lines.append("  if (adsr1 == nullptr || adsr2 == nullptr) return false;")
    lines.append("  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kCtRomSlotAdsrSongs) {")
    lines.append("    return false;")
    lines.append("  }")
    lines.append("  if (program < 0 || static_cast<std::size_t>(program) >= kCtRomSlotAdsrSlots) {")
    lines.append("    return false;")
    lines.append("  }")
    lines.append("  const std::uint16_t pair =")
    lines.append("      kCtRomSongSlotAdsr[static_cast<std::size_t>(songIndex)]")
    lines.append("                         [static_cast<std::size_t>(program)];")
    lines.append("  if (pair == kCtRomNoEnvelope) return false;")
    lines.append("  *adsr1 = static_cast<std::uint8_t>(pair & 0xFFu);")
    lines.append("  *adsr2 = static_cast<std::uint8_t>(pair >> 8);")
    lines.append("  return true;")
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")
    return "\n".join(lines)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--plan", type=pathlib.Path, default=DEFAULT_PLAN)
    ap.add_argument("--snapshots", type=pathlib.Path, default=DEFAULT_SNAPSHOTS)
    ap.add_argument("--out", type=pathlib.Path, default=DEFAULT_OUT)
    args = ap.parse_args(argv)

    plan = load_plan(args.plan)
    rows, total_pairs, no_envelope = build_rows(plan, args.snapshots)
    text = render(rows)
    os.makedirs(os.path.dirname(str(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="ascii", newline="\n") as handle:
        handle.write(text)
    print("wrote %s: %d ROM songs x %d slots, %d real pair(s), %d song(s) with no envelope (%s)"
          % (args.out, EXPECTED_ROM_SONGS, SLOT_ADSR_SLOTS, total_pairs, len(no_envelope),
             ", ".join(str(index) for index in no_envelope)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
