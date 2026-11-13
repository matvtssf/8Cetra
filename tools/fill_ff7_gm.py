#!/usr/bin/env python3
"""Fill the GM drum NOTE numbers in library/banks/ff7.instruments.json.

WHY. FF7's instrument list marks 26 rows as drums and gives every one of them a `gm_patch` in
115..119 -- General MIDI's PERCUSSIVE PROGRAMS (115 Woodblock, 116 Taiko, 117 Melodic Tom, 118 Synth
Drum, 119 Reverse Cymbal). Those are programs, not kit pieces: channel 10 ignores the program and
keys the kit by PERCUSSION NOTE, so `kick` at program 116 still has no note that makes it a kick.
The user: "the GM Notes for FF7's samples are not filled in for the drums, can you please do that and
I'll audit everything later".

WHAT IS MEASURED AND WHAT IS A JUDGEMENT

  * `drum_note` is written from the row's NAME where the name is General MIDI's own word for a kit
    piece -- kick, snare, Chh, Ohh, crash, ride, tom, rim, congaL/H, maracas, woodblock. Those are
    'high' confidence and are the bulk of the list.
  * Where a name says only "percussion" (`per1`, `per2`, `per3`) or nothing at all (`drum1`, `drum2`,
    `cnoise`), a note is still assigned -- the user asked for every drum to have one so it can be
    auditioned -- but each is listed in the report as LOW confidence, so the audit has a short list
    to look at instead of 26 rows.
  * `gm_patch` IS NOT TOUCHED. Those 115..119 values are real GM programs and the rows are marked
    `is_drum`; rewriting them would throw away what the file's author put there. The note is added
    beside them, which is exactly the split `config::Instrument::drumNote` exists for.

USAGE
    python tools/fill_ff7_gm.py              # report only
    python tools/fill_ff7_gm.py --write      # rewrite library/banks/ff7.instruments.json
"""

from __future__ import annotations

import argparse
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INSTRUMENTS = os.path.join(ROOT, "library", "banks", "ff7.instruments.json")

# General MIDI Level 1 percussion, channel 10. The numbers are the standard ones and everything in
# this file is named by them; tests/instrument_model.cpp pins the handful the export test uses.
KICK, RIM, SNARE, RS, CLAP = 35, 37, 38, 40, 39
TOM_FLOOR_LOW, CHH, TOM_FLOOR_HIGH, PHH = 41, 42, 43, 44
TOM_LOW, OHH, TOM_LOW_MID, TOM_HIGH_MID, TOM_HIGH = 45, 46, 47, 48, 50
CRASH, RIDE, CHINA, RIDE_BELL, TAMB, SPLASH, COWBELL, VIBRASLAP = 49, 51, 52, 53, 54, 55, 56, 58
BONGO_HI, BONGO_LOW, CONGA_HI, CONGA_LOW = 60, 61, 62, 64
TIMBALE_HI, TIMBALE_LOW, AGOGO_HI, AGOGO_LOW, CABASA, MARACAS = 65, 66, 67, 68, 69, 70
WHISTLE_SHORT, WHISTLE_LONG, GUIRO_SHORT, GUIRO_LONG, CLAVES = 71, 72, 73, 74, 75
WOODBLOCK_HI, WOODBLOCK_LOW, CUICA_MUTE, CUICA_OPEN, TRIANGLE_MUTE, TRIANGLE_OPEN = 76, 77, 78, 79, 80, 81

# NOTE 118 AND 119 ARE NOT IN THIS TABLE, AND THAT IS THE POINT. GM's 118 Synth Drum and 119 Reverse
# Cymbal are PERCUSSIVE PROGRAMS, not kit pieces -- they are outside 35..81, so a note of 118 plays
# nothing on channel 10. The script first wrote them for `drum1`, `drum2` and `Ocym2` and the FF7 pin
# test in tests/instrument_model.cpp caught it ("23 of 26" rows carried a playable note). Each of
# those three now takes a real kit piece instead, with the reasoning on its row.

# name -> (note, confidence, why)
FF7_DRUM_NOTES: dict[str, tuple[int, str, str]] = {
    "kick":      (KICK, "high", "Bass Drum 1 is the kick's own note"),
    "snare":     (SNARE, "high", "Acoustic Snare"),
    "Rsnare":    (RS, "med", "a second snare voicing: 40 Electric Snare, not 38 again"),
    "Vsnare":    (CLAP, "low", "a snare variant; 39 Hand Clap keeps it distinct from snare and Rsnare, "
                               "which is a judgement rather than a reading"),
    "rim":       (RIM, "high", "37 Side Stick -- the rim"),
    "Chh":       (CHH, "high", "42 Closed Hi-Hat"),
    "Ohh":       (OHH, "high", "46 Open Hi-Hat"),
    "crash":     (CRASH, "high", "49 Crash Cymbal 1"),
    "ride":      (RIDE, "high", "51 Ride Cymbal 1"),
    "tom":       (TOM_HIGH, "med", "50 High Tom; the row is the kit's single tom, and 50 is what a "
                                   "kit plays for a bare 'tom'"),
    "drumroll":  (TOM_LOW_MID, "low", "a roll, not a single piece: 47 Low-Mid Tom, the tom a roll is "
                                      "usually built on"),
    "congaH":    (CONGA_HI, "high", "62 High Conga"),
    "congaL":    (CONGA_LOW, "high", "64 Low Conga"),
    "maracas":   (MARACAS, "high", "70 Maracas"),
    "block":     (WOODBLOCK_HI, "high", "76 Hi Wood Block"),
    "tamb":      (TAMB, "high", "54 Tambourine -- the row's own name is the GM word for it"),
    "Mdaiko":    (TOM_FLOOR_LOW, "med", "a daiko is a large drum: 41 Low Floor Tom"),
    # GENERIC NAMES: a note is assigned so the row can be auditioned, and every one is LOW confidence
    # and listed for the audit. They are the only inventions in this file.
    "cnoise":    (RS, "low", "a noise source, not a pitched drum; 40 Electric Snare is the kit's "
                             "nearest noise-ish piece"),
    "snap":      (CLAP, "low", "a snap is a hand sound: 39 Hand Clap"),
    "pop":       (RS, "low", "a pop is a rim/snare crack: 40 Electric Snare"),
    "per1":      (CABASA, "low", "generic percussion; 69 Cabasa"),
    "per2":      (COWBELL, "low", "generic percussion; 56 Cowbell -- 54 Tambourine belongs to `tamb`, "
                                  "which says so in its own name"),
    "per3":      (AGOGO_HI, "low", "generic percussion; 67 High Agogo"),
    "drum1":     (TOM_HIGH, "low", "the row's own program is 116 Taiko, and 118 Synth Drum is also a "
                                   "PROGRAM; there is no kit NOTE that plays a synth drum, so 50 High "
                                   "Tom is the kit piece a synthesised drum stands in for"),
    "drum2":     (TOM_LOW_MID, "low", "its program is 117 Melodic Tom; 47 Low-Mid Tom is the kit "
                                      "piece for a melodic tom"),
    "Ocym2":     (CHINA, "low", "its program is 119 Reverse Cymbal, which is a PROGRAM with no kit "
                                "NOTE; 52 Chinese Cymbal is the kit's other cymbal, chosen to stay "
                                "distinct from crash 49 and ride 51"),
}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--write", action="store_true", help="rewrite library/banks/ff7.instruments.json")
    args = ap.parse_args()

    with open(INSTRUMENTS, "r", encoding="utf-8") as fh:
        text = fh.read()
    data = json.loads(text)

    drums = [(k, v) for k, v in data.items() if v.get("is_drum") and v.get("name")]
    drums.sort(key=lambda kv: int(kv[0]))
    print("FF7 drum rows: %d of %d entries" % (len(drums), len(data)))
    print()
    print("  id  name        gm_patch/bank   drum_note  conf  why")
    changed = 0
    unknown: list[str] = []
    low: list[str] = []
    for key, entry in drums:
        name = entry["name"]
        mapping = FF7_DRUM_NOTES.get(name)
        if mapping is None:
            unknown.append("%s (%s)" % (key, name))
            continue
        note, conf, why = mapping
        if entry.get("drum_note") != note:
            changed += 1
        entry["drum_note"] = note
        if conf != "high":
            low.append("%-10s %-4d %-4s %s" % (name, note, conf, why))
        print("  %3s  %-11s %3s/%-11s %-10d %-5s %s"
              % (key, name, entry.get("gm_patch"), entry.get("gm_bank"), note, conf, why))

    if unknown:
        print()
        print("NOT ASSIGNED -- a drum row this table does not know, left with no note rather than")
        print("guessed at: %s" % ", ".join(unknown))
    print()
    print("rows given a note: %d (%d changed)  low/med confidence: %d" % (len(drums) - len(unknown), changed, len(low)))
    for line in low:
        print("    " + line)

    out = json.dumps(data, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
    if not args.write:
        print("\n-- report only; pass --write to save (%d bytes in, %d out)" % (len(text), len(out)))
        return 0
    with open(INSTRUMENTS, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(out)
    print("\nwrote %s" % INSTRUMENTS)
    return 0


if __name__ == "__main__":
    sys.exit(main())

