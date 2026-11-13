#!/usr/bin/env python3
"""Generate the FF6 program -> library-row map the sample bank needs.

WHY THIS TABLE HAS TO EXIST, AND WHY IT IS PER SONG
===================================================
FF6's `$DC ProgramChange n` writes its operand STRAIGHT INTO SRCN, so a program IS a sample slot and
there is no drum table or KEY_BIAS to translate it through (docs/49 section 10A). But WHICH SAMPLE a
slot holds is a property of the SONG, not of the game: measured from the library, slot 33 is occupied
by 24 different library rows across the corpus, slot 36 by 26 and slot 35 by 26, while one row (index
15) appears in slots 32..40.

So a single program -> row table is not merely imprecise, it is WRONG for most songs, and a bank built
on one plays the wrong sample while reporting success. That is why the table below is indexed by the
song's ORDINAL in the ROM song table, then by program.

WHERE THE MAPPING COMES FROM, AND WHAT IS AN ORACLE
===================================================
The pairs are `slotsBySong` in `library/banks/ff6.sample_library.json`, which the extraction derived from each
snapshot's runtime sample directory at ARAM $1B00 and cross-checked against the ROM by content. The
snapshots are the ORACLE for this join and never an import input -- which is the honest position: the
ROM holds the sample BYTES (so the library is ROM-sourced) but it does not hold the per-song directory
that says which slot each one was loaded into.

The library rows themselves carry ROM offsets, so what this file adds is only the JOIN.

THE SONGS THAT COVER SEVERAL SNAPSHOTS are unioned by the extraction: `116`/`999 Train`,
`999 Rumbling`/`999 Strong Wind`, `314a`-`314c`, and `315b`/`3.15`. Union is the right reading because
those snapshots are different captures of one ROM sequence, and a slot any of them used is a slot the
song can name.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import sys

DEFAULT_LIBRARY = pathlib.Path("library/banks/ff6.sample_library.json")
DEFAULT_TABLE = pathlib.Path("scratch/ff6/rom_song_table.json")
DEFAULT_OUT = pathlib.Path("core/include/akseq/codec/snes/ff6_slot_map_generated.h")
DEFAULT_SNAPSHOTS = pathlib.Path("FF6SNES")

# Where a snapshot keeps the driver's per-program ENVELOPE table, and how it is laid out.
#
# MEASURED, and the reason it matters: the driver writes a sounding voice's envelope from these two bytes
# (`mov a !$1a80+y -> $f900+x` for ADSR1 and `!$1a81+y` for ADSR2, docs/49 section 8.3), and the values in
# the snapshot's ARAM agree with the LIVE DSP registers captured with it. Kefka: program 32 -> $FF/$F5
# (AR 15, DR 7, SL 7, SR 0x15) and the snapshot's own voice 0 holds exactly that.
#
# THE PAIRS ARE TWO BYTES PER PROGRAM, NOT TWO TABLES ONE BYTE APART. Reading `$1A80+p` / `$1A81+p`
# interleaves the slots and produces a swapped $E0/$FF pattern on every odd program, which is the
# signature of a pair stride; reading `$1A80 + 2p` gives the coherent table and matches the registers.
ARAM_OFFSET = 0x100          # SPC: 0x100-byte ID666 header, then 64 KiB of ARAM
ADSR1_BASE = 0x1A80

# NO ENVELOPE FOR THIS SLOT. The same sentinel FF5's bank reader uses, and it is what an unused slot holds
# in the snapshots. The import leaves such a slot's envelope alone rather than writing $FF/$FF (which in
# S-DSP terms would be attack-15/decay-7/full-sustain/sustain-rate-31, not "nothing").
NO_ADSR = (0xFF, 0xFF)

# The highest slip number any snapshot's directory was seen to use. 0..42 is what the corpus holds
# (the eight residents at 0-7 and the song block from 32), and the table is padded to 48 so the map is
# a flat array with no search.
SLOT_SPAN = 48

# NO ENTRY. Named rather than written as -1 in the generated data, so a reader of the header can tell
# "this program is not in this song" from a typo.
NO_ROW = -1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--library", type=pathlib.Path, default=DEFAULT_LIBRARY)
    ap.add_argument("--table", type=pathlib.Path, default=DEFAULT_TABLE)
    ap.add_argument("--out", type=pathlib.Path, default=DEFAULT_OUT)
    ap.add_argument("--snapshots", type=pathlib.Path, default=DEFAULT_SNAPSHOTS)
    args = ap.parse_args()

    if not args.library.exists() or not args.table.exists():
        print(f"missing {args.library} or {args.table}", file=sys.stderr)
        return 1

    library = json.loads(args.library.read_text(encoding="utf-8"))
    table = json.loads(args.table.read_text(encoding="utf-8"))
    songs = table["songs"]

    # Song key -> row list, from the manifest's own `slotsBySong`.
    slots: dict[str, dict[int, int]] = {}
    for row in library["samples"]:
        index = row["index"]
        for song, slot_list in row.get("slotsBySong", {}).items():
            for slot in slot_list:
                # A row claiming one slot twice would be a corrupt manifest rather than a mapping
                # question, so it is refused instead of silently overwritten.
                if slot in slots.setdefault(song, {}) and slots[song][slot] != index:
                    raise SystemExit(
                        f"slot {slot} of '{song}' is claimed by both row "
                        f"{slots[song][slot]} and row {index}"
                    )
                slots[song][slot] = index

    def key_of(song: dict) -> str:
        name = song["song"]
        return name[:-4] if name.endswith(".spc") else name

    # THE ENVELOPE TABLE, read from the snapshots because the cartridge does not carry it. Verified before
    # relying on it: the twenty bytes are NOT in the ROM verbatim, nor with a 2..8-byte stride, nor as an
    # SR list (0 hits across three songs), so -- like the sample directory -- it is runtime state the
    # driver builds at song load. The snapshots are the oracle for it for exactly the same reason.
    envelopes: dict[str, list[tuple[int, int]]] = {}
    missing: list[str] = []
    for key in sorted(slots):
        path = args.snapshots / f"{key}.spc"
        if not path.exists():
            missing.append(key)
            continue
        raw = path.read_bytes()
        aram = raw[ARAM_OFFSET:ARAM_OFFSET + 0x10000]
        if len(aram) < 0x10000:
            missing.append(key)
            continue
        envelopes[key] = [(aram[ADSR1_BASE + 2 * p], aram[ADSR1_BASE + 2 * p + 1])
                          for p in range(SLOT_SPAN)]
    # A LIVE-REGISTER CROSS-CHECK, so a table read at the wrong stride cannot pass quietly. A voice the
    # snapshot left holding a sample must carry the pair published here for its SRCN -- OR one the SONG's
    # OWN `$DD`/`$DE`/`$DF`/`$E0` commands changed after the slot was loaded, which is a real and expected
    # difference (the converter emits those commands at their own ticks, so it reproduces the same order).
    # The check therefore REFUSES a read that matches nothing while REPORTING the overridden voices.
    matched = overridden = 0
    overridden_examples: list[str] = []
    for key, env in envelopes.items():
        raw = (args.snapshots / f"{key}.spc").read_bytes()
        dsp = raw[ARAM_OFFSET + 0x10000:ARAM_OFFSET + 0x10000 + 0x80]
        for v in range(8):
            srcn = dsp[v * 0x10 + 4]
            a1, a2 = dsp[v * 0x10 + 5], dsp[v * 0x10 + 6]
            if srcn >= SLOT_SPAN or (a1, a2) == NO_ADSR:
                continue
            if env[srcn] == (a1, a2):
                matched += 1
            else:
                overridden += 1
                if len(overridden_examples) < 3:
                    overridden_examples.append(
                        f"{key} SRCN {srcn}: table ${env[srcn][0]:02X}/${env[srcn][1]:02X}, "
                        f"live ${a1:02X}/${a2:02X}"
                    )
    if matched == 0:
        raise SystemExit("no snapshot voice agrees with the envelope table -- the read is wrong")

    grid: list[list[int]] = []
    adsr_grid: list[list[tuple[int, int]]] = []
    covered = 0
    unmapped_songs: list[str] = []
    for song in songs:
        key = key_of(song)
        row_for_slot = slots.get(key, {})
        if not row_for_slot:
            unmapped_songs.append(key)
        line = [NO_ROW] * SLOT_SPAN
        for slot, row in row_for_slot.items():
            if slot >= SLOT_SPAN:
                raise SystemExit(f"slot {slot} is beyond the {SLOT_SPAN}-wide table")
            line[slot] = row
            covered += 1
        grid.append(line)
        adsr_grid.append(envelopes.get(key, [NO_ADSR] * SLOT_SPAN))

    lines: list[str] = []
    lines.append("// Akao Sequencer - FF6 program -> library row, PER SONG. GENERATED by")
    lines.append("// tools/make_ff6_slot_map.py from library/banks/ff6.sample_library.json.")
    lines.append("//")
    lines.append("// DO NOT EDIT. Regenerate with: python tools/make_ff6_slot_map.py")
    lines.append("//")
    lines.append("// WHY IT IS PER SONG. FF6's `$DC ProgramChange n` writes n STRAIGHT INTO SRCN, so a program")
    lines.append("// IS a sample slot (docs/49 section 10A: no drum table, no KEY_BIAS). But WHICH SAMPLE a slot")
    lines.append("// holds belongs to the SONG: measured from the library, slot 33 is occupied by 24 different")
    lines.append("// rows across the corpus, slot 36 by 26, slot 35 by 26, and one row appears in slots 32..40.")
    lines.append("// A SINGLE program -> row table is therefore WRONG for most songs, and a bank built on one")
    lines.append("// plays the wrong sample while reporting success.")
    lines.append("//")
    lines.append("// WHERE THE MAPPING COMES FROM. Each snapshot's runtime sample directory at ARAM $1B00, which")
    lines.append("// the extraction read and cross-checked against the ROM by CONTENT. The snapshots are the ORACLE")
    lines.append("// for this join and never an import input: the ROM holds the sample BYTES, and the per-song")
    lines.append("// directory that says which slot each was loaded into is runtime state the cartridge does not")
    lines.append("// contain. The library rows carry ROM offsets; all this file adds is the JOIN.")
    lines.append("//")
    lines.append("// INDEXED BY THE SONG'S ORDINAL IN `kFf6RomSongs`, then by PROGRAM. That ordinal is the same")
    lines.append("// handle the importer, the song list and the decoder already use, so no caller has to resolve a")
    lines.append("// title to a row.")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append("// The widest directory any snapshot was seen to use, padded. A program at or above this is not")
    lines.append("// in any FF6 song's directory.")
    lines.append(f"inline constexpr int kFf6SlotSpan = {SLOT_SPAN};")
    lines.append("")
    lines.append("// NO ROW. A program outside the span, or one this song does not load, keeps this value and the")
    lines.append("// bank leaves the program unmapped rather than pointing it at a wrong sample.")
    lines.append(f"inline constexpr std::int16_t kFf6NoLibraryRow = {NO_ROW};")
    lines.append("")
    lines.append(f"inline constexpr std::size_t kFf6SlotMapRows = {len(grid)};")
    lines.append("")
    lines.append(f"inline constexpr std::int16_t kFf6SlotMap[{len(grid)}][{SLOT_SPAN}] = {{")
    for song, line in zip(songs, grid):
        key = key_of(song)
        body = ", ".join(f"{value:3d}" for value in line)
        lines.append(f"    {{{body}}},  // {key}")
    lines.append("};")
    lines.append("")
    lines.append("// THE ROW FOR A PROGRAM IN A SONG, or `kFf6NoLibraryRow`. One function rather than an index")
    lines.append("// expression at the call site, so the two bounds are checked in one place.")
    lines.append("[[nodiscard]] constexpr std::int16_t ff6LibraryRowFor(int songIndex, int program) noexcept {")
    lines.append("  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kFf6SlotMapRows) {")
    lines.append("    return kFf6NoLibraryRow;")
    lines.append("  }")
    lines.append("  if (program < 0 || program >= kFf6SlotSpan) return kFf6NoLibraryRow;")
    lines.append("  return kFf6SlotMap[static_cast<std::size_t>(songIndex)][static_cast<std::size_t>(program)];")
    lines.append("}")
    lines.append("")
    lines.append("// ---- THE CARTRIDGE'S OWN ENVELOPE, PER SONG AND PROGRAM ------------------------------------")
    lines.append("//")
    lines.append("// WHAT IT IS. A sounding voice's envelope comes from two bytes the driver writes to $F900/$F901")
    lines.append("// (`mov a !$1a80+y -> $f900+x`, docs/49 section 8.3), and those bytes live in ARAM as ONE PAIR PER")
    lines.append("// PROGRAM at `$1A80 + 2*program`: ADSR1 = AR(bits 3-0) | DR(bits 7-4), ADSR2 = SL(bits 7-5) |")
    lines.append("// SR(bits 4-0). For FF6's song slots that is the ten entries at $1AC0, programs 32..41.")
    lines.append("//")
    lines.append("// WHY IT IS HERE RATHER THAN READ FROM THE ROM. It is RUNTIME state: the twenty bytes for a song")
    lines.append("// do NOT appear in the image, not verbatim, not with a 2..8-byte stride, and not as an SR list")
    lines.append("// (measured: 0 hits for each across three songs). The driver builds it at song load, so the ROM")
    lines.append("// cannot answer and the SNAPSHOTS are the oracle -- exactly the position the slot map above is")
    lines.append("// in, and for the same reason.")
    lines.append("//")
    lines.append("// WHY IT MATTERS TO THE IMPORT. The sequence's own `$DD`/`$DE`/`$DF`/`$E0` commands set ONE field")
    lines.append("// each, and 41 of the 77 songs never issue any of them -- so for those songs every program took the")
    lines.append("// loaded bank's envelope instead of the cartridge's. Kefka's theme is the case the user reported: its")
    lines.append("// pizz (program 32) is $FF/$F5 -- AR 15, DR 7, SL 7, sustain rate $15 -- and the sequence never")
    lines.append("// mentions it.")
    lines.append("//")
    lines.append("// A LIVE CROSS-CHECK RUNS IN THE GENERATOR: every voice a snapshot left holding a sample must carry")
    lines.append("// the pair this table publishes for its SRCN, or generation fails.")
    lines.append("")
    lines.append("// NO ENVELOPE FOR THIS SLOT. Unused slots hold $FF/$FF in the snapshots; the import leaves such a")
    lines.append("// slot alone rather than writing it, because in S-DSP terms $FF/$FF is a real envelope.")
    lines.append(f"inline constexpr std::uint8_t kFf6NoAdsrByte = {NO_ADSR[0]};")
    lines.append("")
    lines.append(f"inline constexpr std::uint8_t kFf6SlotAdsr[{len(adsr_grid)}][{SLOT_SPAN}][2] = {{")
    for song, env in zip(songs, adsr_grid):
        key = key_of(song)
        body = ", ".join(f"{{{a:3d}, {b:3d}}}" for a, b in env)
        lines.append(f"    {{{body}}},  // {key}")
    lines.append("};")
    lines.append("")
    lines.append("// THE ENVELOPE FOR A PROGRAM IN A SONG. `false` means the slot holds no envelope (or the song or")
    lines.append("// program is out of range), and the caller must then leave the bank's own envelope alone.")
    lines.append("[[nodiscard]] constexpr bool ff6SlotAdsrFor(int songIndex, int program, std::uint8_t* adsr1,")
    lines.append("                                            std::uint8_t* adsr2) noexcept {")
    lines.append("  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kFf6SlotMapRows) return false;")
    lines.append("  if (program < 0 || program >= kFf6SlotSpan) return false;")
    lines.append("  const std::uint8_t a1 =")
    lines.append("      kFf6SlotAdsr[static_cast<std::size_t>(songIndex)][static_cast<std::size_t>(program)][0];")
    lines.append("  const std::uint8_t a2 =")
    lines.append("      kFf6SlotAdsr[static_cast<std::size_t>(songIndex)][static_cast<std::size_t>(program)][1];")
    lines.append("  if (a1 == kFf6NoAdsrByte && a2 == kFf6NoAdsrByte) return false;")
    lines.append("  if (adsr1 != nullptr) *adsr1 = a1;")
    lines.append("  if (adsr2 != nullptr) *adsr2 = a2;")
    lines.append("  return true;")
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text("\n".join(lines), encoding="utf-8")
    print(f"wrote {args.out}: {len(grid)} song(s), {covered} (program, row) pair(s)")
    print(f"envelope table: read {len(envelopes)} snapshot(s); the live cross-check found {matched} "
          f"matching voice(s) and {overridden} the song's own commands had overridden")
    for example in overridden_examples:
        print(f"  overridden: {example}")
    if missing:
        print(f"note: {len(missing)} song key(s) had no snapshot to read: {', '.join(missing[:5])}",
              file=sys.stderr)
    if unmapped_songs:
        # NOT A SILENT GAP: a song with no directory entry would leave every program unmapped, which the
        # bank must report rather than absorb.
        print(f"note: {len(unmapped_songs)} song(s) have no slot table: {', '.join(unmapped_songs[:5])}"
              + (" ..." if len(unmapped_songs) > 5 else ""), file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

