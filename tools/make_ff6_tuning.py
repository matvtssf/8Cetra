#!/usr/bin/env python3
"""Generate FF6's per-sample tuning words -- the cartridge's OWN base pitch, one per library row.

WHY THIS TABLE EXISTS
=====================
Every FF6 instrument is pitched by a 16-bit word the driver reads at key-on:

    ARAM $1502  mov a,!$1a00+y      ; y = program * 2
                mov !$f740+x,a      ; the voice's per-program tuning word
    ...
    ARAM $0554  pitchTable[semitone] * (1 + tuning/65536) ...  (the driver's own pitch routine)

so the word IS the game's tuning for that sample, and a bank that does not apply it plays every
instrument at one arbitrary pitch. Measured on "118 Gau": the song's seven instruments need unity keys
75, 71, 63, 76, 69, 76, 69 -- a range of THIRTEEN semitones -- and the bank shipped unity key 72 for
every one of the 71 articulations, so `nguit2` played **9 semitones sharp** and `cello` 3 semitones flat.

WHERE THE WORDS COME FROM, AND WHY ONE PER SAMPLE IS EXACT
==========================================================
`FF6SNES/*.spc` are ARAM at the moment a song plays, so `$1A00` there holds the words the game had just
loaded. This reads every snapshot, joins slot -> library row through the library's own `slotsBySong`,
and REQUIRES the row's word to be unanimous: measured over 166 snapshots and 818 (song, slot) pairs,
**every one of the 71 rows carries exactly one word** (0 rows disagree, 0 (song, slot) pairs where one
sample carries two words). The word is therefore a property of the SAMPLE, not of the song or the slot,
and a 71-entry table is exact rather than an approximation. If that ever stops being true this script
REFUSES rather than averaging, because an averaged tuning word is a wrong pitch for both parties.

WHY THE ROM CANNOT ANSWER THIS. Measured, not assumed: the whole 64-entry `$1A00` table, and the
non-null prefix of it, occur ZERO times in the 3 MiB image (`scratch/ff6/gau_romsearch.py`). The APU
table is built at run time. The snapshots are the ORACLE for this NUMBER and never an import input --
exactly the position `make_ff6_slot_map.py` takes for the slot join, and the reason the words live in a
generated header rather than in the bank builder.
"""

from __future__ import annotations

import argparse
import glob
import json
import math
import pathlib
import sys

DEFAULT_LIBRARY = pathlib.Path("library/banks/ff6.sample_library.json")
DEFAULT_SPC_DIR = pathlib.Path("FF6SNES")
DEFAULT_OUT = pathlib.Path("core/include/akseq/codec/snes/ff6_tuning_generated.h")

TUNING_TABLE_ARAM = 0x1A00
SPC_ARAM_OFFSET = 0x100


def multiplier(word: int) -> float:
    """The driver's own law for a tuning word, as measured against the hardware.

    Two readings were tested and this one wins on two independent measurements:

      * 1149 live DSP pitch registers across the 166 snapshots: this law leaves a median residual of
        3.06 cents against a value that must land on the driver's pitch table; the plain signed-16-bit
        reading of the same words leaves 22.08 (scratch/ff6/gau_law.py).
      * 27 samples whose fundamental was measured off the sample itself: under this law every one lands
        on a semitone of A440 with unity key 69 -- the same base key FF5's bank was measured to have
        against a live Mesen capture (docs/44 section 9.1). The other reading smears them across all
        twelve classes (scratch/ff6/gau_physics2.py).

    The law is `1 + signed(low byte)/256 + high byte/65536`: the low byte is a signed fraction in
    1/256 steps and the high byte refines it. `0x0000` and `0xFFFF` both read as unity.
    """
    low = word & 0xFF
    if low >= 0x80:
        low -= 0x100
    high = (word >> 8) & 0xFF
    return 1.0 + low / 256.0 + high / 65536.0


def base_key(word: int) -> float:
    """The key, in the decoder's own numbering, that plays the sample at its recorded rate.

    The driver's pitch table ends at `$1000` (the S-DSP unity rate) at its own (octave 4, semitone 11),
    and we play key K as `4096 * 2^((K - unityKey + fine/100)/12)`. Matching the two gives
    `unityKey = 69 - 12*log2(m)`: 69 because FF5's bank was measured against a live Mesen capture with
    that base and the two drivers share the table, the law and the routine.
    """
    return 69.0 - 12.0 * math.log2(multiplier(word))


def split_key(value: float) -> tuple[int, int]:
    """(unityKey, fineTuneCents) for a key, in the code's own normalisation."""
    coarse = math.floor(value)
    fine = value - coarse
    if fine >= 0.5:
        coarse += 1
        fine -= 1.0
    return int(coarse), int(round(fine * 100.0))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--library", type=pathlib.Path, default=DEFAULT_LIBRARY)
    ap.add_argument("--spc-dir", type=pathlib.Path, default=DEFAULT_SPC_DIR)
    ap.add_argument("--out", type=pathlib.Path, default=DEFAULT_OUT)
    args = ap.parse_args()

    if not args.library.exists():
        print(f"missing {args.library}", file=sys.stderr)
        return 1

    library = json.loads(args.library.read_text(encoding="utf-8"))
    rows = sorted(library["samples"], key=lambda r: r["index"])
    count = len(rows)

    snapshots: dict[str, pathlib.Path] = {}
    for path in sorted(args.spc_dir.glob("*.spc")):
        stem = path.stem
        snapshots[stem] = path
        if " " in stem:
            snapshots.setdefault(stem.split(" ", 1)[1], path)

    words: dict[int, dict[int, list[str]]] = {r["index"]: {} for r in rows}
    unresolved: list[str] = []
    for row in rows:
        for song, slots in (row.get("slotsBySong") or {}).items():
            path = snapshots.get(song) or snapshots.get(song.split(" ", 1)[-1])
            if path is None:
                unresolved.append(song)
                continue
            data = path.read_bytes()
            aram = data[SPC_ARAM_OFFSET:SPC_ARAM_OFFSET + 0x10000]
            for slot in slots:
                word = aram[TUNING_TABLE_ARAM + 2 * slot] | (aram[TUNING_TABLE_ARAM + 2 * slot + 1] << 8)
                words[row["index"]].setdefault(word, []).append(f"{song}#{slot}")

    missing = [r["index"] for r in rows if not words[r["index"]]]
    disagree = {i: w for i, w in words.items() if len(w) > 1}
    if missing or disagree or unresolved:
        print("REFUSING to generate: the per-sample invariant does not hold", file=sys.stderr)
        for i in missing:
            print(f"  row {i}: NO tuning word in any snapshot", file=sys.stderr)
        for i, w in list(disagree.items())[:20]:
            print(f"  row {i}: {len(w)} different words -> "
                  + ", ".join(f"{word:04X} x{len(where)}" for word, where in
                              sorted(w.items(), key=lambda kv: -len(kv[1]))), file=sys.stderr)
        for song in sorted(set(unresolved))[:20]:
            print(f"  song '{song}': no snapshot found", file=sys.stderr)
        return 1

    table = [next(iter(words[r["index"]])) for r in rows]

    lines: list[str] = []
    lines.append("// Akao Sequencer - FF6's per-SAMPLE tuning word, straight from the cartridge's own table.")
    lines.append("// GENERATED by tools/make_ff6_tuning.py from library/banks/ff6.sample_library.json + the snapshots.")
    lines.append("//")
    lines.append("// DO NOT EDIT. Regenerate with: python tools/make_ff6_tuning.py")
    lines.append("//")
    lines.append("// WHAT THE WORD IS. `$DC ProgramChange` loads `$1A00 + program*2` into the voice's tuning cell")
    lines.append("// (`$F740+x`) and the driver's pitch routine multiplies the note's pitch-table entry by")
    lines.append("// `1 + word/65536` -- read from the driver image at ARAM `$0554` and `$1502` (docs/49 section 7).")
    lines.append("// So this is the GAME'S OWN tuning, not a fit: the bank's unity key is `69 - 12*log2(scale)`,")
    lines.append("// which is the same law and the same base key FF5's bank uses and which was measured against a")
    lines.append("// live Mesen capture there (docs/44 section 9.1).")
    lines.append("//")
    lines.append("// WHERE IT IS FROM. Each snapshot's ARAM `$1A00`, joined slot -> row through the library's own")
    lines.append("// `slotsBySong`. ONE WORD PER SAMPLE IS EXACT, and that is measured rather than assumed: over 166")
    lines.append("// snapshots and 818 (song, slot) occurrences every one of the 71 rows carries exactly one word.")
    lines.append("// The generator REFUSES to write this file if that ever stops being true.")
    lines.append("//")
    lines.append("// WHY IT IS NOT READ FROM THE ROM. It is not there: the whole 64-entry table and the non-null")
    lines.append("// prefix of it occur zero times in the 3 MiB image. The APU builds `$1A00` at run time, which is")
    lines.append("// why the snapshots are the oracle for this number -- the same position `make_ff6_slot_map.py`")
    lines.append("// takes for the slot join.")
    lines.append("//")
    lines.append("// THE DEFECT THIS REPLACES: the bank gave all 71 articulations unity key 72, so `118 Gau`'s")
    lines.append("// instruments were up to 9 semitones sharp and 13 semitones apart from each other.")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append(f"inline constexpr std::size_t kFf6TuningRows = {count};")
    lines.append("")
    lines.append("// Library-row order: entry i is the word for `kFf6LibrarySamples[i]` (the library's own 1-based")
    lines.append("// `index` order, 0-based here, which is the order the bank builder walks).")
    lines.append(f"inline constexpr std::uint16_t kFf6SampleTuning[{count}] = {{")
    for i in range(0, count, 6):
        chunk = table[i:i + 6]
        lines.append("    " + " ".join(f"0x{w:04X}," for w in chunk))
    lines.append("};")
    lines.append("")
    lines.append("// The word for a library row, or `0xFFFF` (unity) for an index outside the table. `0xFFFF` is the")
    lines.append("// driver's own sentinel and reads as scale 1.0 under the law, so an out-of-range ask degrades to")
    lines.append("// 'the sample at its recorded rate' rather than to silence or to a random transposition.")
    lines.append("[[nodiscard]] constexpr std::uint16_t ff6SampleTuningWord(std::size_t libraryRow) noexcept {")
    lines.append("  return libraryRow < kFf6TuningRows ? kFf6SampleTuning[libraryRow]")
    lines.append("                                     : static_cast<std::uint16_t>(0xFFFF);")
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text("\n".join(lines), encoding="utf-8")

    print(f"wrote {args.out}: {count} row(s)")
    print("  distinct words: %d" % len(set(table)))
    keys = sorted(split_key(base_key(w)) for w in set(table))
    print("  unity keys in play: %s" % ", ".join(f"{k}{f:+d}c" for k, f in keys))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

