#!/usr/bin/env python3
"""Generate `core/include/akseq/codec/snes/ct_sfx_names_generated.h`: the Chrono Trigger (SNES)
sound-effect names, from the Chrono Compendium pack's `soundfx.txt`.

PROVENANCE OF THE NAMES (research, not cartridge data). The cartridge names none of its sound effects
and has no table an importer can read names out of. The pack is
`I:\\Music Work\\SPC\\CTSoundFX` -- "CHRONO TRIGGER SOUND EFFECTS PACK, Compiled by Dirtie, named by
JLukas, Released through the Chrono Compendium, http://www.chronocompendium.com" (v1, 11/7/05; v1.01,
12/8/05). Every name in the generated header is the pack's word for an effect id: a claim, documented
as such (docs/130 section 6), never presented as the game's own data.

WHAT IS BAKED AND WHY THE COUNTS ARE HARD CHECKS.
  * The effect ids are READ FROM THE ROM (`CTSNES/Chrono Trigger (USA).sfc`, effect table ROM 0x07430B,
    ARAM $2F00): an id is listed when EITHER of its two little-endian u16 stream words lands inside
    the resident stream area ARAM $3300-$46FF. MEASURED: 183 of 256 ids -- 181 with a valid FIRST
    word plus 0x67, 0x80, whose first word is null and whose SECOND word is the effect (their oracle
    captures show the driver's live cursor inside that second stream; docs/130 section 3). The 183
    ids are EXACTLY the 183 `.spc` files the pack ships, which is the cross-check that the id -> file
    mapping the names come through is the right one.
  * EDITORIAL MARKERS ARE FACTS, NOT NAMES. `[LOOPS]`, "- NOT USED IN EVENTS" and "- REQUIRES SONG n"
    are stripped from the title and baked as fields: a title the user reads should be the effect's
    name, and each marker is a separate claim (the loop especially is MEASURED by the decode -- 53
    ids carry an infinite `$E2 00` after `$E9`/`$EA` flattening; the pack marks 51, and 0xE3/0xF4 are
    the documented extras).
  * THE MARKERS' COUNTS ARE PINNED: 51 [LOOPS], 9 NOT-USED-IN-EVENTS, 2 REQUIRES-SONG (0x45 -> song
    11, 0x7E -> song 17). A drift means the oracle file changed, so this generator fails rather than
    baking a different table silently.

PROVENANCE STAMP. The header's second line is the standard
`// GENERATED-PROVENANCE generator-sha256=<digest> generators=tools/make_ct_sfx_names.py` line that
`tools/check_generated_provenance.py` verifies, with the same digest law it uses (sha256 over the
generator's repository-relative path, a NUL, and its bytes). Editing this tool without regenerating
the header is therefore detected.

Regenerate (fixtures are gitignored; this needs the ROM and the pack on this machine):
    python tools/make_ct_sfx_names.py
The header is deterministic: no timestamps, ids ascending, names in the pack's own order.
"""
import hashlib
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROM = os.path.join(REPO, "CTSNES", "Chrono Trigger (USA).sfc")
ORACLE = r"I:\Music Work\SPC\CTSoundFX\soundfx.txt"
OUT = os.path.join(REPO, "core", "include", "akseq", "codec", "snes",
                   "ct_sfx_names_generated.h")
GENERATOR_REL = "tools/make_ct_sfx_names.py"
PREFIX = "// GENERATED-PROVENANCE generator-sha256="

TABLE_ROM = 0x07430B
STREAM_LO, STREAM_HI = 0x3300, 0x4700

# Measured by the probes; a change here is a change of evidence.
EXPECTED_LISTED = 183
EXPECTED_LOOPS = 51
EXPECTED_NOT_IN_EVENTS = 9
EXPECTED_REQUIRES_SONG = [(0x45, 11), (0x7E, 17)]
EXPECTED_SECOND_ONLY = [0x67, 0x80]


def provenance_line():
    """The standard stamp, computed exactly as tools/check_generated_provenance.py does."""
    digest = hashlib.sha256()
    digest.update(GENERATOR_REL.encode("utf-8") + b"\0")
    with open(os.path.join(REPO, GENERATOR_REL), "rb") as f:
        digest.update(f.read())
    return PREFIX + digest.hexdigest() + " generators=" + GENERATOR_REL


def cpp_string(text):
    out = []
    for ch in text:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif 32 <= ord(ch) < 127:
            out.append(ch)
        else:
            # The pack is 2005 ASCII; anything else would be a surprise and must not slip into the
            # product as a non-portable literal.
            raise SystemExit("non-ASCII character %r in name %r" % (ch, text))
    return '"' + "".join(out) + '"'


def main():
    if not os.path.exists(ROM):
        raise SystemExit("missing fixture: %s (fixtures are gitignored)" % ROM)
    if not os.path.exists(ORACLE):
        raise SystemExit("missing oracle pack: %s" % ORACLE)
    rom = open(ROM, "rb").read()
    oracle = open(ORACLE, encoding="latin-1").read()
    oracle_sha = hashlib.sha256(oracle.encode("latin-1")).hexdigest()

    # Every numbered line of section 2. The categorized list repeats ids; the FIRST section is the
    # oracle, so the first occurrence wins.
    names = {}
    for line in oracle.splitlines():
        m = re.match(r"^([0-9A-F]{2}) (.*)$", line)
        if not m:
            continue
        eid = int(m.group(1), 16)
        names.setdefault(eid, m.group(2).strip())

    # The listed ids, from the cartridge's own table: either word inside the resident stream area.
    def word(eid, second):
        at = TABLE_ROM + 4 * eid + (2 if second else 0)
        return rom[at] | (rom[at + 1] << 8)

    listed = [eid for eid in range(256)
              if STREAM_LO <= word(eid, False) < STREAM_HI
              or STREAM_LO <= word(eid, True) < STREAM_HI]
    second_only = [eid for eid in listed if not (STREAM_LO <= word(eid, False) < STREAM_HI)]

    # The pack's file set: the id prefix of every .spc in the folder. This is the id-mapping check.
    folder = os.path.dirname(ORACLE)
    files = sorted({int(n[:2], 16) for n in os.listdir(folder) if n.lower().endswith(".spc")})
    if listed != files:
        raise SystemExit("id mismatch: listed-but-no-file %s; file-but-not-listed %s"
                         % (["%02X" % i for i in listed if i not in files],
                            ["%02X" % i for i in files if i not in listed]))

    entries = []
    loops = []
    not_in_events = []
    requires_song = []
    for eid in listed:
        if eid not in names:
            raise SystemExit("the pack has no name for listed id %02X" % eid)
        raw = names[eid]
        loops_flag = "[LOOPS]" in raw
        not_events = "NOT USED IN EVENTS" in raw
        song_match = re.search(r"REQUIRES SONG (\d+)", raw)
        song = int(song_match.group(1)) if song_match else 0
        # The title is the effect's NAME: strip the pack's editorial markers (they are baked as
        # facts) and nothing else.
        title = re.sub(r"\[LOOPS\]", "", raw)
        title = re.sub(r"\s*-\s*NOT USED IN EVENTS", "", title)
        title = re.sub(r"\s*-\s*REQUIRES SONG \d+", "", title)
        title = re.sub(r"\s{2,}", " ", title).strip()
        if not title:
            raise SystemExit("id %02X has an empty title after stripping markers (raw %r)" % (eid, raw))
        if loops_flag:
            loops.append(eid)
        if not_events:
            not_in_events.append(eid)
        if song:
            requires_song.append((eid, song))
        entries.append((eid, title, loops_flag, not_events, song))

    if len(entries) != EXPECTED_LISTED:
        raise SystemExit("expected %d listed ids, measured %d" % (EXPECTED_LISTED, len(entries)))
    if len(loops) != EXPECTED_LOOPS:
        raise SystemExit("expected %d [LOOPS] ids, measured %d" % (EXPECTED_LOOPS, len(loops)))
    if len(not_in_events) != EXPECTED_NOT_IN_EVENTS:
        raise SystemExit("expected %d NOT-USED-IN-EVENTS ids, measured %d"
                         % (EXPECTED_NOT_IN_EVENTS, len(not_in_events)))
    if requires_song != EXPECTED_REQUIRES_SONG:
        raise SystemExit("expected REQUIRES SONG %s, measured %s"
                         % (EXPECTED_REQUIRES_SONG, requires_song))
    if second_only != EXPECTED_SECOND_ONLY:
        raise SystemExit("expected second-word-only ids %s, measured %s"
                         % (["%02X" % i for i in EXPECTED_SECOND_ONLY],
                            ["%02X" % i for i in second_only]))

    lines = []
    app = lines.append
    app("// GENERATED FILE -- do not edit by hand. Regenerate with")
    app(provenance_line())
    app("//     python tools/make_ct_sfx_names.py")
    app("// Provenance: generated from the Chrono Compendium sound-effect pack's `soundfx.txt`")
    app("// (sha256 %s), and from the effect table of" % oracle_sha)
    app("// `CTSNES/Chrono Trigger (USA).sfc` (ROM 0x%06X, ARAM $2F00). Both fixtures are gitignored;" % TABLE_ROM)
    app("// the measured evidence is docs/130-chrono-trigger-sound-effects.md.")
    app("//")
    app("// WHERE THE NAMES COME FROM, STATED AS A CLAIM. The cartridge names none of its sound")
    app("// effects. These names are the pack's -- \"CHRONO TRIGGER SOUND EFFECTS PACK, Compiled by")
    app("// Dirtie, named by JLukas, Released through the Chrono Compendium,")
    app("// http://www.chronocompendium.com\" (v1.01, 12/8/05) -- and are research, not cartridge data.")
    app("// A caller MUST keep `Sound Effect XX` as the fallback when a name is empty, because an empty")
    app("// name is what an id outside the pack's list gets.")
    app("//")
    app("// THE PACK'S EDITORIAL MARKERS ARE BAKED AS FACTS, NOT TITLES.")
    app("//   * `loops` is the pack's `[LOOPS]` marker (51 ids). The loop itself is MEASURED by the")
    app("//     decode: 53 ids carry an infinite `$E2 00` after `$E9`/`$EA` flattening, the pack marks 51")
    app("//     of them, and 0xE3/0xF4 are the documented extras. A title that also said `[LOOPS]` would")
    app("//     state the same fact twice, once as text and once as a sequence property.")
    app("//   * `notInEvents` is the pack's \"- NOT USED IN EVENTS\" (9 ids): the effect exists in the")
    app("//     cartridge but no game event triggers it.")
    app("//   * `requiresSong` is the pack's \"- REQUIRES SONG n\" (0x45 -> 11, 0x7E -> 17): the capture")
    app("//     only works in a song's context. These are exactly two of the ids whose streams select")
    app("//     non-resident sample programs, which the decode reports (docs/130 section 5).")
    app("//")
    app("// WHICH IDS EXIST. Ids are listed when EITHER of the table's two little-endian u16 stream")
    app("// words lands inside the resident stream area ARAM $3300-$46FF: 183 ids, which is exactly the")
    app("// 183 `.spc` files the pack ships. 0x67 and 0x80 have a NULL first word and a valid SECOND")
    app("// word (`secondWordOnlyId`); their captures show the driver playing that second stream, so")
    app("// they are effects and not omissions. The pack also names 0x3F; its table entry is fully null,")
    app("// so it is not listed -- there is no effect the name could belong to.")
    app("//")
    app("// Counts: 183 listed ids, 183 named, 51 [LOOPS], 9 NOT-USED-IN-EVENTS, 2 REQUIRES-SONG,")
    app("// 0x67/0x80 second-word-only. The header is expected to compile warning-free as C++20.")
    app("")
    app("#pragma once")
    app("")
    app("#include <cstddef>")
    app("#include <cstdint>")
    app("")
    app("namespace akseq::codec::snes {")
    app("")
    app("// One sound effect the pack names. `loops` / `notInEvents` / `requiresSong` are the pack's")
    app("// editorial markers, kept as facts so the title is only the effect's name.")
    app("struct CtSfxOracleName {")
    app("  std::uint8_t id = 0;")
    app("  const char* name = \"\";")
    app("  bool loops = false;")
    app("  bool notInEvents = false;")
    app("  // The pack's REQUIRES SONG number (0 = no such marker).")
    app("  std::uint8_t requiresSong = 0;")
    app("  // True for 0x67/0x80: the table's first stream word is null and the SECOND word starts the")
    app("  // effect. The list still offers the id; the decode starts the one voice that exists.")
    app("  bool secondWordOnlyId = false;")
    app("};")
    app("")
    app("inline constexpr CtSfxOracleName kCtSfxOracleNames[] = {")
    for eid, title, loops_flag, not_events, song in entries:
        app("    {0x%02X, %s, %s, %s, %d, %s}," % (
            eid, cpp_string(title), "true" if loops_flag else "false",
            "true" if not_events else "false", song,
            "true" if eid in second_only else "false"))
    app("};")
    app("")
    app("inline constexpr std::size_t kCtSfxOracleNameCount =")
    app("    sizeof(kCtSfxOracleNames) / sizeof(kCtSfxOracleNames[0]);")
    app("inline constexpr std::size_t kCtSfxOracleLoopCount = %d;" % len(loops))
    app("inline constexpr std::size_t kCtSfxOracleNotInEventsCount = %d;" % len(not_in_events))
    app("inline constexpr std::size_t kCtSfxOracleRequiresSongCount = %d;" % len(requires_song))
    app("")
    app("// The pack's name for an effect id, or nullptr when the pack has none (never listed, but a")
    app("// caller that has only an id must not be handed an invented name).")
    app("[[nodiscard]] inline const char* ctSfxOracleNameFor(int id) noexcept {")
    app("  for (const CtSfxOracleName& entry : kCtSfxOracleNames) {")
    app("    if (entry.id == id) return entry.name;")
    app("  }")
    app("  return nullptr;")
    app("}")
    app("")
    app("// The pack's [LOOPS] marker for an effect id. Research, not a measurement: the decode is what")
    app("// establishes the loop (docs/130 section 4).")
    app("[[nodiscard]] inline bool ctSfxOracleLoopsFor(int id) noexcept {")
    app("  for (const CtSfxOracleName& entry : kCtSfxOracleNames) {")
    app("    if (entry.id == id) return entry.loops;")
    app("  }")
    app("  return false;")
    app("}")
    app("")
    app("}  // namespace akseq::codec::snes")
    app("")

    text = "\n".join(lines)
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("wrote %s: %d ids, %d [LOOPS], %d not-in-events, %d requires-song, second-only %s"
          % (OUT, len(entries), len(loops), len(not_in_events), len(requires_song),
             ["%02X" % i for i in second_only]))
    print("oracle sha256:", oracle_sha)
    print("provenance:", provenance_line())
    print("first:", entries[0], "| last:", entries[-1])
    missing = [eid for eid in range(256) if eid not in listed and eid in names]
    print("pack-named ids not listed: %s" % ["%02X" % eid for eid in missing])
    return 0


if __name__ == "__main__":
    sys.exit(main())
