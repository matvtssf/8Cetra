// THE NES VOICE -> OUTPUT DRIVER DEFAULT MAP: one table PER OUTPUT DRIVER.
//
// The user's request: *"FF1/2/3 only ever replaces, can we enable the mapper for it too? (and also the closest
// match defaults should be the specs listed below)"*, with this spec, plus the architectural note that earns
// this file its shape:
//
//   "NES instrument manifest > FF7 manifest (I dunno this might have to change when we add more drivers, which
//    means we'll have to build into our instrument manifest defaults for each output driver we start
//    supporting)"
//
//   pulse 12.5      -> moog
//   pulse 25 and 75 -> prophet
//   pulse 50        -> bsine      ("it's more interesting than going to square")
//   triangle        -> tri5
//   kick            -> kick
//
// So the mapping is not "the NES import's opinion about the FF7 bank": it is a property of the (NES source,
// output driver) pair, and the table below is keyed by the driver's STABLE ID. Adding an output driver means
// adding a table here — nothing else in the pipeline knows a program number — and a driver with no table
// simply gets no defaults, which leaves the existing replace-mode behaviour untouched.
//
// WHERE THE PROGRAM NUMBERS COME FROM. They are the output driver's OWN program numbers, read out of that
// driver's instrument manifest (`FF7PSF/instruments.json` / `names.json` today), not invented here.
//
// The user's spec says "triangle -> tri5" and the FF7 manifest spells program 21 `triS` — an S, in BOTH
// vocabularies, confirmed by reading the raw JSON rather than the rendered list. That is the instrument
// meant, so the triangle default is 21 and only the spelling in this comment needed correcting. (The
// triangle-family names in the FF7 manifest are `moveTri` at 15 and 24 and `triS` at 21; nothing else is
// close.) "prophet" appears TWICE (programs 2 and 11, same name and gm patch); the first is used.
//
// Instruments the user did not name — the noise channel and its periodic variant — take the closest noise
// program in the manifest (`cnoise`, 6), which is a choice rather than a reading and is marked as such.

#pragma once

#include <cstdint>
#include <map>
#include <string_view>

#include "akseq/codec/nes/nes_bank.h"

namespace akseq::codec::nes {

// One default: which NES voice, which program of the OUTPUT driver, and the name it had when it was chosen so
// a reviewer can check the number against the manifest.
struct NesDefaultTarget {
  NesVoiceIndex voice;
  std::int32_t program;
  const char* targetName;
};

// ===================== THE TABLES, ONE PER OUTPUT DRIVER =====================
//
// FF7 ("ff7" is `config::kDefaultDriverId`), from FF7PSF/instruments.json and names.json.
inline constexpr NesDefaultTarget kNesDefaultsFf7[] = {
    {NesVoiceIndex::Pulse12, 3, "moog"},          // the spec
    {NesVoiceIndex::Pulse25, 2, "prophet"},       // the spec
    {NesVoiceIndex::Pulse50, 1, "Bsine"},         // the spec: "more interesting than going to square"
    {NesVoiceIndex::Pulse75, 2, "prophet"},       // the spec
    {NesVoiceIndex::Triangle, 21, "triS"},        // the spec's "tri5" is this instrument: 21, spelled triS
    {NesVoiceIndex::Noise, 6, "cnoise"},          // not named by the user; closest noise program
    {NesVoiceIndex::NoisePeriodic, 6, "cnoise"},  // ditto
    {NesVoiceIndex::Kick, 64, "kick"},            // the spec
};

// ===================== THE LOOKUP =====================

// The default program for one voice on a driver, or -1 when that driver has no defaults.
[[nodiscard]] inline std::int32_t nesDefaultProgramFor(NesVoiceIndex voice,
                                                       std::string_view driverId) noexcept {
  if (driverId == "ff7") {
    for (const NesDefaultTarget& entry : kNesDefaultsFf7) {
      if (entry.voice == voice) return entry.program;
    }
  }
  return -1;
}

// EVERY program number of a voice maps to that voice's default, because the NES bank's program space is
// (voice, instrument) — sixteen instruments per voice, one per duty/pitch-table row — while the output driver
// has one program for the role. Filling only instrument 0 would leave fifteen of every voice's sixteen
// programs pointing at the NES bank's own numbers, which is the replace path.
//
// An empty result means "this driver has no NES defaults", and the import keeps its current behaviour.
[[nodiscard]] inline std::map<std::int32_t, std::int32_t> nesDefaultProgramMap(
    std::string_view driverId) {
  std::map<std::int32_t, std::int32_t> out;
  if (driverId != "ff7") return out;
  for (const NesDefaultTarget& entry : kNesDefaultsFf7) {
    for (int instrument = 0; instrument < kNesInstrumentsPerVoice; ++instrument) {
      out[nesProgramNumber(entry.voice, instrument)] = entry.program;
    }
  }
  return out;
}

}  // namespace akseq::codec::nes
