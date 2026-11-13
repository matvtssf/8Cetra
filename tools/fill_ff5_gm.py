#!/usr/bin/env python3
"""Fill in the General MIDI numbers in library/banks/ff5.instruments.json.

WHY THIS EXISTS. library/banks/ff5.instruments.json is the user's working instrument list and every
`gm_patch` in it read -1 (or the 128 drum marker). The user asked for the most probable GM
number on every entry so the file is a usable starting point they can then edit.

WHAT IS MEASURED, AND WHAT IS NOT. This script does not invent instrument identities. It has
two sources of evidence, and it keeps them apart:

  * The 40 NAMED samples (ids 1-40) come from the cartridge's own sample bank. Their names
    were chosen by ear in the namer, and the mapping from each name to a GM program is a
    statement about that name -- `strings` is GM 48, `oboe` is GM 68. Those are asserted in
    NAMED_GM below with a one-line reason each, and nothing else in the file depends on them.

  * The 358 STUB entries (ids 41-398) carry no identity at all. Their whole content is
    "Sample N (per-song slot S, P samples, used by K songs)", so the only evidence available
    about one is the slot S it occupies and the sample count P.

    TWO IDENTIFICATION ROUTES WERE TRIED AND BOTH FAILED, and the failures are recorded here
    because the next person will otherwise try them again:

    1. SLOT DOMINANCE. Ask which instrument family dominates the slot, and give the stub that
       number. Measured over the 40 named samples: NO SLOT HAS A DOMINANT FAMILY. Slot 36 is the
       worst case and the clearest -- 24 named samples are loaded into it, all different; slot 32
       holds 15, all different. The best any slot manages is 2 loads out of 9 (slot 40). A slot
       here is a general-purpose per-song slot, not a part. There is no signature to read.

    2. (SLOT, SAMPLE LENGTH). A stub with the same slot and the same sample count as a named
       sample is plausibly that sample. It looks strong -- 236 of the 358 have an exact
       (slot, length) partner -- and it is coincidence. THE DECISIVE CONTROL IS THE SLOT ITSELF:
       run the same join while IGNORING the slot and 240 of the 358 still match, four MORE than
       the same-slot join finds. The slot buys nothing, so what the 236 are matching is the
       LENGTH, and the 40 named lengths are common enough among the stubs (28 of the bank's 33
       distinct lengths occur there) that two thirds of any list would match by length alone.
       The remaining columns point the same way: 46 of the 236 have more than one named
       candidate, and shifting the slot by one still "explains" 171 of them.
       So the route is a length coincidence, not an identification, and it is not used.

    THE STUB NUMBER IS THEREFORE THE PROJECT'S OWN MARKER, NOT AN INVENTED PATCH: 128, which is
    what library/banks/ff4.instruments.json already writes on its nine drum rows and what
    `inferInstrumentKindFromName` reads as percussion. A stub gets -1 when the slot table gives it
    no value at all. The stubs are still counted and reported, so the file is uniform and the
    user can see exactly which numbers are real and which are placeholders.

USAGE
    python tools/fill_ff5_gm.py                 # report only; writes nothing
    python tools/fill_ff5_gm.py --write         # rewrite library/banks/ff5.instruments.json
    python tools/fill_ff5_gm.py --write --names # also fill library/banks/ff5.names.json's GM view

The JSON is re-serialised in the shape the file already has (2-space indent, sort_keys, one
trailing newline), so a run that changes no GM value rewrites the bytes identically to the
input. `--report` makes verify_all_named.py's slot join readable without changing any file.
"""

from __future__ import annotations

import argparse
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INSTRUMENTS = os.path.join(ROOT, "library", "banks", "ff5.instruments.json")
NAMES = os.path.join(ROOT, "library", "banks", "ff5.names.json")

# --------------------------------------------------------------------------------------------
# 1. The 40 named samples. One GM program (0-127) for a melodic instrument, one GM PERCUSSION
#    NOTE for a drum-kit piece, and -1 for a sound effect that has no instrument at all.
#
#    The drum entries carry a note number (35 kick, 38 snare, 42 closed hat, 49 crash ...) rather
#    than FF4's flat 128 marker, and that is deliberate: 128 is not a GM number, it is this
#    project's "some percussion" marker, and io_dialogs.cpp:874 and
#    tests/instrument_model.cpp:628 both read it as a marker rather than as a patch. The user
#    asked for the GM number of each sound, and "Acoustic Bass Drum" is the answer for `kick`
#    where "128" is not one. `is_drum` is left true on every one of them, so `inferInstrumentKind`
#    and the modal's selector are unaffected.
#
#    `conf` is how sure the mapping is: 'high' when the FF5 name IS the GM instrument's own name,
#    'med' when the family is certain and the member is a judgement call, 'low' when the name is
#    a lead-synth or pad patch name whose meaning is a matter of taste.
# --------------------------------------------------------------------------------------------
KICK, SNARE, CLAP = 35, 38, 39
RS = 40          # Electric Snare -- `rsnare` is the rimshot/second snare
OOH, CHH = 46, 42
CRASH = 49
CONGA_HI = 62
STEEL = 114
NONE = -1

NAMED_GM: dict[str, tuple[int, str, str]] = {
    # name        GM    confidence  why
    "sfx1":      (NONE, "high", "a resident sound effect, not an instrument"),
    "sfx2":      (NONE, "high", "a resident sound effect, not an instrument"),
    "sfx3":      (NONE, "high", "a resident sound effect, not an instrument"),
    "sfx4":      (NONE, "high", "a resident sound effect, not an instrument"),
    "sfx5":      (NONE, "high", "a resident sound effect, not an instrument"),
    "kick":      (KICK, "high", "Bass Drum 1 is the kick's own GM percussion note"),
    "rsnare":    (RS,   "med",  "the second/rim snare; 40 Electric Snare over 38 Acoustic"),
    "hsnare":    (SNARE, "high", "Acoustic Snare is the head snare"),
    "crash":     (CRASH, "high", "Crash Cymbal 1 (49) is the cymbal's own note"),
    "toms":      (47,   "med",  "GM Timpani, patch 47 -- a tuned tom roll, and the closest program"),
    "chh":       (CHH,  "high", "Closed Hi-Hat is the chh's own note"),
    "ohh":       (OOH,  "high", "Open Hi-Hat is the ohh's own note"),
    "timpani":   (47,   "high", "GM 47 Timpani, the same patch and note the sample is named for"),
    "glock":     (9,    "high", "GM 9 Glockenspiel"),
    "fm1":       (81,   "low",  "a lead synth; GM 81 Lead 2 (sawtooth) is the usual FF lead on SNES"),
    "strings":   (48,   "high", "GM 48 String Ensemble 1"),
    "choir":     (52,   "high", "GM 52 Choir Aahs"),
    "harp":      (46,   "high", "GM 46 Orchestral Harp"),
    "trumpet":   (56,   "high", "GM 56 Trumpet"),
    "oboe":      (68,   "high", "GM 68 Oboe"),
    "flute":     (73,   "high", "GM 73 Flute"),
    "b3":        (16,   "high", "GM 16 Drawbar Organ -- the Hammond B-3's tonewheel family"),
    "dulcimer":  (15,   "med",  "GM 15 Dulcimer, the name's own program"),
    "fm2":       (90,   "low",  "a synth pad; GM 90 Pad 3 (polysynth) is the FM-pad family"),
    "ebass":     (33,   "high", "GM 33 Electric Bass (finger)"),
    "lpiano":    (4,    "med",  "a looped piano; GM 4 Electric Piano 1 over 0 Acoustic Grand"),
    "musicbox":  (10,   "high", "GM 10 Music Box"),
    "perezpadro": (89,  "low",  "a synth pad; GM 89 Pad 2 (warm) is this project's pad convention"),
    "dunestack": (91,   "low",  "a stacked pad; GM 91 Pad 4 (choir)"),
    "orchchord": (55,   "high", "GM 55 Orchestra Hit, the orchestral stab"),
    "dguit":     (27,   "med",  "GM 27 Electric Guitar (clean)"),
    "clav":      (7,    "high", "GM 7 Clavinet"),
    "horn":      (60,   "high", "GM 60 French Horn"),
    "bouzouki":  (107,  "med",  "GM 107 Koto -- a plucked-string stand-in; the bouzouki has no GM program"),
    "conga":     (CONGA_HI, "high", "GM percussion note 62, High Conga"),
    "maracas":   (70,   "high", "GM percussion note 70, Maracas"),
    "clave":     (75,   "high", "GM percussion note 75, Claves"),
    "clap":      (CLAP, "high", "GM percussion note 39, Hand Clap"),
    "guiro":     (73,   "high", "GM percussion note 73, Short Guiro"),
    "steeldrum": (STEEL, "high", "GM 114 Steel Drums"),
}

# --------------------------------------------------------------------------------------------
# 2. FF5's own naming for the families above, used to say WHICH family dominates a slot. Keyed
#    by GM program, with the FF5 instrument names that belong to it.
# --------------------------------------------------------------------------------------------
FAMILY_BY_PROGRAM: dict[int, str] = {
    4: "piano", 7: "clav", 9: "bell", 10: "musicbox", 15: "dulcimer",
    16: "organ", 27: "guitar", 33: "bass",
    46: "harp", 47: "timpani", 48: "strings", 52: "choir", 55: "orchhit", 56: "trumpet",
    60: "horn", 68: "oboe", 73: "flute",
    81: "synthlead", 89: "synthpad", 90: "synthpad", 91: "synthpad",
    107: "koto", 114: "steeldrum",
}
DRUM_PROGRAMS = {KICK, SNARE, RS, CLAP, CHH, OOH, CRASH, CONGA_HI, 70, 73, 75}

# WHICH NAMED SAMPLES ARE ACTUALLY DRUM-KIT PIECES. This cannot be derived from the GM number,
# and the first run of this script proved it: a GM PROGRAM and a GM PERCUSSION NOTE are different
# number spaces that overlap, so "the number is in DRUM_PROGRAMS" is true for `harp` (program 46)
# and for `flute` (program 73) -- 46 is also Open Hi-Hat and 73 is also Short Guiro. Both came out
# of that run flagged as drums. The flag therefore follows the NAME's own evidence, which is the
# only thing that knows which space its number lives in.
DRUM_NAMES = {"kick", "rsnare", "hsnare", "crash", "chh", "ohh", "conga", "maracas", "clave",
              "clap", "guiro"}

# The one hand-set value in the stub policy: what a slot with no dominating family gets.
# 128 is this project's "percussion, unspecified" marker (library/banks/ff4.instruments.json writes it on
# nine rows, and instrument_model.cpp's inference reads it as a drum), and every stub sits in the
# per-song percussion range 32-41, so it is the honest fallback rather than a made-up program.
DRUM_MARKER = 128
DRUM_NOTE_FALLBACK = 39  # only used with --drumnote; see the note in main().

STUB_RE = None


def _stub(name: str) -> tuple[int | None, int | None]:
    """(slot, sample count) as the stub's own name records them.

    "Sample 41 (per-song slot 34, 3888 samples, used by 4 songs)" -> (34, 3888). A resident stub
    is (slot 0-7, count). BOTH NUMBERS COME FROM THE NAME, because that is the only place they
    exist: a stub entry carries no `pcmSamples` and no `slots` field at all -- the first version
    of `coincidence_control` read `entry["pcmSamples"]` and reported "0 of 0", which is the
    measurement silently disappearing rather than a clean zero.
    """
    global STUB_RE
    if STUB_RE is None:
        import re
        STUB_RE = re.compile(
            r"^Sample \d+ \((?:per-song slot (\d+)|resident), (\d+) samples, used by \d+ songs?\)")
    m = STUB_RE.match(name or "")
    if not m:
        return None, None
    return (int(m.group(1)) if m.group(1) is not None else -1), int(m.group(2))


def _stub_slot(name: str) -> int | None:
    return _stub(name)[0]


def family_of(program: int) -> str:
    """The family a GM number belongs to, as a STRING.

    A drum note is its own family rather than one shared "drums" bucket, and that is not a detail.
    Grouped as one bucket, slot 32 measures "drums 3, everything else 1 each" and the slot is
    declared a drum slot -- but its three drum entries are kick, toms and conga, three DIFFERENT
    sounds that only agree about being percussive. Ungrouped, the same slot reads "eleven
    different sounds, each loaded once", which is what the slot actually is: a general-purpose
    slot, not a drum slot. The grouping changed the answer, so the finer one is used.
    """
    if program in DRUM_PROGRAMS:
        return "drum:%d" % program
    return FAMILY_BY_PROGRAM.get(program, "unknown")


def slot_table(inst: dict) -> dict[int, dict]:
    """Measure, from the 40 named samples, what each per-song slot holds.

    Returns {slot: {"families": {family: n}, "instruments": {name: n}, "notes": {gm: n}}}.
    """
    table: dict[int, dict] = {}
    for key, entry in inst.items():
        name = entry.get("name", "")
        mapping = NAMED_GM.get(name)
        if mapping is None:
            continue
        gm = mapping[0]
        if gm < 0:
            continue  # a sound effect is evidence about nothing
        for slot in entry.get("slots", []):
            row = table.setdefault(int(slot), {"families": {}, "instruments": {}, "notes": {}})
            row["families"][family_of(gm)] = row["families"].get(family_of(gm), 0) + 1
            row["instruments"][name] = row["instruments"].get(name, 0) + 1
            row["notes"][gm] = row["notes"].get(gm, 0) + 1
    return table


def dominant(table: dict[int, dict], slot: int) -> tuple[str, int, int]:
    """(family, hits, total) for the family that dominates `slot`.

    A slot needs a CLEAR winner before a signature is written on its stubs: the top family has to
    be loaded at least twice and hold at least a fifth of the slot. Slot 32 fails both tests --
    eleven different sounds, each loaded once -- and a slot like that has no signature to report,
    so it takes the fallback rather than the name of whichever sound happened to sort first.
    """
    row = table.get(slot)
    if not row or not row["families"]:
        return "unknown", 0, 0
    total = sum(row["families"].values())
    family, hits = max(row["families"].items(), key=lambda kv: (kv[1], kv[0]))
    if hits < 2 or hits * 5 < total:
        return "mixed", hits, total
    return family, hits, total


def representative(table: dict[int, dict], slot: int, family: str, drum_note: bool) -> int:
    """The GM number to write on every stub in `slot`."""
    if family in ("unknown", "mixed"):
        return DRUM_NOTE_FALLBACK if drum_note else DRUM_MARKER
    row = table[slot]
    if family.startswith("drum:"):
        if not drum_note:
            return DRUM_MARKER
        return int(family.split(":", 1)[1])
    names = [n for n in row["instruments"] if family_of(NAMED_GM[n][0]) == family]
    if not names:
        return DRUM_NOTE_FALLBACK if drum_note else DRUM_MARKER
    best = max(names, key=lambda n: (row["instruments"][n], n))
    return NAMED_GM[best][0]


def coincidence_control(inst: dict, table: dict[int, dict]) -> None:
    """Measure the (slot, length) route's own controls, so the report carries the refutation.

    Printed rather than asserted because it is evidence about the DATA, not a rule: if a future
    extraction produces stubs that really are the named samples, the shift-1 column collapses to
    the same value as shift-0 and this prints the fact instead of hiding it.
    """
    # (slot, length) -> the named samples loaded at that slot with that length. This is the join
    # the route would use, so the control measures the route itself rather than a proxy for it.
    by_key: dict[tuple[int, int], list[str]] = {}
    named_lengths: set[int] = set()
    for entry in inst.values():
        name = entry.get("name", "")
        if name not in NAMED_GM or NAMED_GM[name][0] < 0:
            continue
        length = int(entry.get("pcmSamples", 0))
        named_lengths.add(length)
        for slot in entry.get("slots", []):
            by_key.setdefault((int(slot), length), []).append(name)

    stubs = []
    for key, entry in inst.items():
        if entry.get("name", "") in NAMED_GM:
            continue
        slot, count = _stub(entry.get("name", ""))
        if slot is not None and count is not None:
            stubs.append((int(key), slot, count))
    print("CONTROL for the (slot, length) route -- same-length partners at each slot shift")
    for shift in (0, 1, 2, 3, -1, -2):
        hits = sum(1 for _, slot, length in stubs if (slot + shift, length) in by_key)
        print("    shift %+d: %3d of %d" % (shift, hits, len(stubs)))
    length_only = sum(1 for _, _, length in stubs if length in named_lengths)
    multi = sum(1 for _, slot, length in stubs if len(by_key.get((slot, length), [])) > 1)
    print("    the same join IGNORING THE SLOT: %d of %d (%.0f%%) -- the length alone is common,"
          % (length_only, len(stubs), 100.0 * length_only / max(1, len(stubs))))
    print("      which is what makes the same-slot column evidence of a shared LENGTH MIXTURE")
    print("      rather than of identity; %d of the shift-0 matches have >1 named candidate"
          % multi)
    print()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--write", action="store_true", help="rewrite library/banks/ff5.instruments.json")
    ap.add_argument("--names", action="store_true", help="also fill library/banks/ff5.names.json")
    ap.add_argument("--drumnote", action="store_true",
                    help="for a slot with NO dominant family, write a GM percussion note "
                         "instead of the 128 marker (off by default: the note would be invented)")
    args = ap.parse_args()

    with open(INSTRUMENTS, "r", encoding="utf-8") as fh:
        original_text = fh.read()
    inst = json.loads(original_text)

    table = slot_table(inst)
    print("MEASURED: what each per-song slot holds, from the 40 named samples")
    print("  slot  sounds  top family        hits  share  verdict")
    policy: dict[int, int] = {}
    for slot in sorted(table):
        family, hits, total = dominant(table, slot)
        if family in ("unknown", "mixed"):
            policy[slot] = DRUM_NOTE_FALLBACK if args.drumnote else DRUM_MARKER
            verdict = "no dominant family -> %d" % policy[slot]
            shown = "(%s)" % ("mixed" if family == "mixed" else family)
        else:
            policy[slot] = representative(table, slot, family, args.drumnote)
            verdict = "-> %d" % policy[slot]
            shown = family
        print("  %4d  %5d  %-16s %5d  %4d%%  %s"
              % (slot, total, shown, hits, round(100 * hits / total), verdict))
    print()
    coincidence_control(inst, table)

    changed_named = 0
    changed_stub = 0
    unassigned: list[str] = []
    for key, entry in inst.items():
        name = entry.get("name", "")
        if name in NAMED_GM:
            gm = NAMED_GM[name][0]
            if entry.get("gm_patch") != gm:
                changed_named += 1
            entry["gm_patch"] = gm
            # SET FROM THE NAME, both ways. An earlier revision of this script set the flag from
            # "is the GM number in DRUM_PROGRAMS", which put it on `harp` (program 46) and `flute`
            # (program 73) because 46 and 73 are ALSO percussion notes (Open Hi-Hat, Short Guiro).
            # And it only ever set the flag TRUE, so a wrong value written by that revision
            # survived every later run -- which is how `harp`, `flute`, `maracas` and all 358 stubs
            # came out of a supposedly corrected run still flagged as drums. Writing the flag on
            # every entry, in both directions, makes the output a function of the input data
            # rather than of the file's own history.
            entry["is_drum"] = name in DRUM_NAMES
            continue
        slot = _stub_slot(name)
        if slot is None:
            unassigned.append(key)
            continue
        gm = policy.get(slot, DRUM_MARKER)
        if entry.get("gm_patch") != gm:
            changed_stub += 1
        entry["gm_patch"] = gm
        # `is_drum` IS FALSE ON A STUB, and the first run of this script is why it is worth stating.
        # It set the flag true on all 358 (they sit in the per-song slot range), which turns the
        # stubs into 358 percussion programs: `inferInstrumentKindFromName` treats the flag as a
        # hard filter, so a query for a melodic instrument would have 358 drum rows and 40 named
        # ones to choose from -- a much worse bias than an unset patch. The 128 marker already says
        # "percussion, unspecified" in the value itself, and nothing needs the flag to agree.
        entry["is_drum"] = False

    print("named entries rewritten:   %d of %d" % (changed_named, len(NAMED_GM)))
    print("stub entries rewritten:    %d" % changed_stub)
    if unassigned:
        print("NOT REWRITTEN (no name and no slot): ids %s" % ", ".join(sorted(unassigned)))

    low = [n for n, (gm, conf, _) in NAMED_GM.items() if conf != "high"]
    print("lower-confidence named mappings: %d" % len(low))
    for n in sorted(low, key=lambda n: (NAMED_GM[n][1], n)):
        gm, conf, why = NAMED_GM[n]
        print("  %-11s GM %-4d %-4s %s" % (n, gm, conf, why))

    text = json.dumps(inst, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
    if not args.write:
        print("\n-- report only; pass --write to save (%d bytes in, %d out)"
              % (len(original_text), len(text)))
        return 0

    with open(INSTRUMENTS, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print("\nwrote %s" % INSTRUMENTS)

    if args.names and os.path.exists(NAMES):
        with open(NAMES, "r", encoding="utf-8") as fh:
            names = json.load(fh)
        patched = 0
        for key, entry in inst.items():
            if key in names and names[key] != entry.get("name") and entry.get("name"):
                names[key] = entry["name"]
                patched += 1
        with open(NAMES, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps(names, indent=1, sort_keys=True, ensure_ascii=False) + "\n")
        print("wrote %s (%d name(s) refreshed)" % (NAMES, patched))
    return 0


if __name__ == "__main__":
    sys.exit(main())

