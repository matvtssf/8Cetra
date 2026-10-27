#!/usr/bin/env python3
"""Bake Chrono Trigger's per-song S-DSP ECHO state for the ROM route.

WHY. The CT ROM import has no `.spc` register block, so `convertFf6SongToFf7` filled the echo state from
corpus defaults: EDL $05 (80 ms) for EVERY song (docs/50 9.2). The snapshots show that is wrong for most of
Chrono Trigger: over the 92 captures, EDL is 3..15 and only 24 songs are at $05, while EFB, EVOL, the FIR and
the EON mask vary too. The user's report, 2026-10-27: "there's a number of songs using the wrong echo delay
settings". This table fixes the ROM route with the same join the slot plan uses: each ROM song's CANONICAL
snapshot (the filename baked in `ct_rom_song_titles_generated.h`) supplies its live echo registers.

WHAT IS READ, from the snapshot's own DSP block (0x10100 + register):
  $7D & $0F  EDL (16 ms units)          $0D  EFB (signed feedback)
  $2C/$3C    EVOL (the louder side)      $0F..$7F (stride 0x10) FIR taps
  $4D        EON (per-voice echo mask)   $6C bit 5 = echo write DISABLE, so enabled = bit clear
This is `chip::snesEchoStateFromDsp` transcribed; it does not guess a value the snapshot does not hold.

USAGE: python tools/make_ct_rom_echo.py
       python tools/check_generated_provenance.py --write
"""
from __future__ import annotations

import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXTURES = os.path.join(ROOT, "CTSNES")
DEFAULT_TITLES = os.path.join(ROOT, "core", "include", "akseq", "codec", "snes",
                              "ct_rom_song_titles_generated.h")
DEFAULT_OUT = os.path.join(ROOT, "core", "include", "akseq", "codec", "snes",
                           "ct_rom_echo_generated.h")
EXPECTED_SONGS = 95
EXPECTED_PRESENT = 82


def fail(message):
    sys.stderr.write("error: %s\n" % message)
    raise SystemExit(1)


def parse_snapshots(text):
    body = text.split("kCtRomSongSnapshots[kCtRomSongTitleCount] = {", 1)
    if len(body) != 2:
        fail("the titles header does not contain kCtRomSongSnapshots")
    body = body[1].split("};", 1)[0]
    names = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
    if len(names) != EXPECTED_SONGS:
        fail("%d snapshot name(s), expected %d" % (len(names), EXPECTED_SONGS))
    return names


def echo_state(dsp):
    delay = dsp[0x7D] & 0x0F
    feedback = dsp[0x0D]
    signed = lambda value: value - 256 if value >= 128 else value
    volume = max(signed(dsp[0x2C]), signed(dsp[0x3C])) & 0xFF
    fir = [dsp[0x0F + tap * 0x10] for tap in range(8)]
    return {
        "edl": delay,
        "feedback": feedback,
        "volume": volume,
        "fir": fir,
        "routingMask": dsp[0x4D],
        "enabled": 0 if (dsp[0x6C] & 0x20) else 1,
    }


def program_tunings(aram):
    """The driver's per-program pitch words at ARAM $1F00 (docs/94 2.5): 64 u16, one per SRCN slot."""
    return [aram[0x1F00 + 2 * program] | (aram[0x1F00 + 2 * program + 1] << 8) for program in range(64)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--titles", default=DEFAULT_TITLES)
    parser.add_argument("--spc-dir", default=FIXTURES)
    parser.add_argument("--out", default=DEFAULT_OUT)
    args = parser.parse_args()
    with open(args.titles, encoding="utf-8") as handle:
        names = parse_snapshots(handle.read())
    states = []
    tunings = []
    present = 0
    for index, name in enumerate(names):
        if not name:
            states.append(None)
            tunings.append(None)
            continue
        path = os.path.join(args.spc_dir, name)
        if not os.path.isfile(path):
            fail("song %d's canonical snapshot is missing: %s" % (index, path))
        with open(path, "rb") as handle:
            data = handle.read()
        if len(data) < 0x10180:
            fail("%s is shorter than an .spc container" % path)
        aram = data[0x100:0x10100]
        states.append(echo_state(data[0x10100:0x10180]))
        tunings.append(program_tunings(aram))
        present += 1
    if present != EXPECTED_PRESENT:
        fail("%d song(s) with an echo state, expected %d" % (present, EXPECTED_PRESENT))

    lines = []
    lines.append("// GENERATED FILE -- do not edit by hand. Regenerate with")
    lines.append("//     python tools/make_ct_rom_echo.py")
    lines.append("//     python tools/check_generated_provenance.py --write")
    lines.append("//")
    lines.append("// Chrono Trigger's per-song S-DSP echo state for the ROM route, from each song's canonical")
    lines.append("// snapshot's own DSP registers ($7D EDL, $0D EFB, $2C/$3C EVOL, $0F..$7F FIR, $4D EON,")
    lines.append("// $6C bit 5 = write disable). The ROM import has no register block, so before this table every")
    lines.append("// CT song used EDL 5 (80 ms); measured across the 92 captures EDL is 3..15 and only 24 songs are")
    lines.append("// at 5, which is the reported wrong echo delay. `present == 0` keeps the old corpus default.")
    lines.append("//")
    lines.append("// Counts: 95 indices, %d with a state (the 13 unmatched headers claim nothing)." % present)
    lines.append("")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append("struct CtRomEchoState {")
    lines.append("  std::uint8_t present = 0;")
    lines.append("  std::uint8_t edl = 5;        // $7D & $0F, 16 ms units")
    lines.append("  std::uint8_t feedback = 0x64;  // $0D signed")
    lines.append("  std::uint8_t volume = 0x19;  // louder of $2C/$3C")
    lines.append("  std::uint8_t routingMask = 0;  // $4D EON")
    lines.append("  std::uint8_t enabled = 1;    // $6C bit 5 clear")
    lines.append("  std::uint8_t fir[8] = {0x7F, 0, 0, 0, 0, 0, 0, 0};")
    lines.append("};")
    lines.append("")
    lines.append("inline constexpr CtRomEchoState kCtRomEchoStates[%d] = {" % EXPECTED_SONGS)
    for index, state in enumerate(states):
        if state is None:
            lines.append("    {0u, 5u, 0x64u, 0x19u, 0x00u, 1u, {0x7F, 0, 0, 0, 0, 0, 0, 0}},  // song %d, unmatched" % index)
            continue
        fir = ", ".join("0x%02X" % tap for tap in state["fir"])
        lines.append(
            "    {1u, %uu, 0x%02Xu, 0x%02Xu, 0x%02Xu, %uu, {%s}},  // song %d: EDL %u (%u ms)"
            % (state["edl"], state["feedback"], state["volume"], state["routingMask"], state["enabled"],
               fir, index, state["edl"], state["edl"] * 16))
    lines.append("};")
    lines.append("")
    lines.append("[[nodiscard]] constexpr const CtRomEchoState* ctRomEchoStateFor(int songIndex) noexcept {")
    lines.append("  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= std::size(kCtRomEchoStates)) {")
    lines.append("    return nullptr;")
    lines.append("  }")
    lines.append("  const CtRomEchoState* state = &kCtRomEchoStates[static_cast<std::size_t>(songIndex)];")
    lines.append("  return state->present != 0 ? state : nullptr;")
    lines.append("}")
    lines.append("")
    lines.append("// THE DRIVER'S PER-PROGRAM PITCH TUNING WORDS (ARAM $1F00, one u16 per SRCN slot), one row per")
    lines.append("// ROM song from the same canonical capture. The `.spc` route reads this page live; the ROM route")
    lines.append("// had it nowhere, so `ff6AnnotateCtDriverPitchSlides` returned 0 and every CT ROM/SNES song kept the")
    lines.append("// old semitone-ratio bend model -- the reported \"Frog's Theme bends are far too deep / like a")
    lines.append("// transposition\". The words are the driver's own; `have` is 0 for the 13 unmatched headers.")
    lines.append("inline constexpr std::uint8_t kCtRomProgramTuningSongCount = %d;" % EXPECTED_SONGS)
    lines.append("inline constexpr std::uint8_t kCtRomProgramTuningCount = 64;")
    lines.append("inline constexpr std::uint16_t kCtRomProgramTunings[%d][64] = {" % EXPECTED_SONGS)
    for index, tuning in enumerate(tunings):
        if tuning is None:
            lines.append("    {0},  // song %d, unmatched" % index)
            continue
        words = ", ".join("0x%04X" % word for word in tuning)
        lines.append("    {%s},  // song %d" % (words, index))
    lines.append("};")
    lines.append("")
    lines.append("[[nodiscard]] constexpr const std::uint16_t* ctRomProgramTuningsFor(int songIndex) noexcept {")
    lines.append("  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= std::size(kCtRomProgramTunings)) {")
    lines.append("    return nullptr;")
    lines.append("  }")
    lines.append("  const std::uint16_t* words = kCtRomProgramTunings[static_cast<std::size_t>(songIndex)];")
    lines.append("  bool any = false;")
    lines.append("  for (std::size_t program = 0; program < 64 && !any; ++program) any = words[program] != 0;")
    lines.append("  return any ? words : nullptr;")
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")
    with open(args.out, "w", encoding="utf-8", newline="\n") as handle:
        handle.write("\n".join(lines))
    print("wrote %s: %d song(s) with an echo state" % (args.out, present))


if __name__ == "__main__":
    main()
