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
#include <vector>

#include "akseq/codec/nes/nes_bank.h"

namespace akseq::codec::nes {

// THE VOICE A SEQUENCER PROGRAM BELONGS TO, INCLUDING THE OCTAVE COPIES.
//
// `nesVoiceOfProgram` is the INSTRUMENT CONTRACT's answer (program / 16) and calls 97..106 "Kick" because
// that is the block the copies borrow. A mapper that trusts that answer sends a pulse track's high notes to
// the kick row. The copy's own number says which voice it was built from (`nesHighProgramNumber`), so the
// mapper reads the copies back here and gets Pulse12..Triangle for them, and leaves the contract's answer
// alone for every other slot (0..95, the kick's own 96, and the noise-periodic block 112..127).
[[nodiscard]] constexpr NesVoiceIndex nesMappedVoiceOfProgram(std::int32_t program) noexcept {
  const int high = program - kNesHighProgramBase;
  if (high >= 0 && high < kNesHighProgramCount) {
    return static_cast<NesVoiceIndex>(high % kNesHighProgramOctaveStep);
  }
  return nesVoiceOfProgram(program);
}

// One default: which NES voice, which program of the OUTPUT driver, and the name it had when it was chosen so
// a reviewer can check the number against the manifest.
struct NesDefaultTarget {
  NesVoiceIndex voice;
  // WHAT THE ROW IS CALLED IN THE MAPPER, which is the SOURCE's name — "pulse12", "triangle", "kick" — not the
  // target's: the input column lists what the song plays, and the output column beside it lists what it would
  // become. Keeping it here means the shell does not carry a second list of voices.
  const char* sourceName;
  std::int32_t program;
  const char* targetName;
  // IS THIS A DECISION THE USER MAKES? Every row is offered except one kind: the noise channel, which the user
  // has ruled out of the mapping entirely: *"noise shouldn't have to be mapped by the way, it should stay the
  // sine wave with the noise flag enabled"*. A fixed entry is still written into the program map (a MAPPED
  // import must not leave the noise track pointing at a NES bank number that the running bank cannot honour)
  // but it is not offered as a row, so the question is never put.
  bool userChoice;
  // THE NOISE ROW CARRIES A "NOISE" CHECKBOX. The user's refinement: *"nah let it be mapped. You can put a
  // little noise checkbox beside the instrument they choose and keep it enabled."* So the noise channel IS a
  // mapper row — the user picks its instrument like any other — and the checkbox decides whether the import
  // keeps the hardware's noise flag: checked (the default) the SPU's noise generator replaces the sample's data
  // and the chosen instrument is the voice it is built around, unchecked the chosen instrument plays as an
  // ordinary tone. The flag reaches the codec as `NesTargetOptions::keepNoiseFlag`.
  bool noiseRow;
  // THE DEFAULT TRANSPOSE FOR THIS VOICE, in semitones — the mapper's transpose column, pre-filled. The user
  // read these off their own screenshot: *"based on this screenshot can you make these the default transpose
  // numbers?"*, with the standing condition *"default ONLY FOR FF123 PLEASE"* — so they live in THIS table (the
  // NES importer's, per output driver) and the FF4 path passes none, exactly as it did before.
  //
  // THE NES PULSES SIT HIGH: the 2A03's own parts are written near the top of the chip's range, and the FF7
  // instruments they map to are sampled lower, so -12 on pulses 25/50/75 and -24 on the triangle puts the
  // imported line where those samples actually sound. It is a transposition of the NOTATION, not a retune of
  // the source: the input audition still plays the 2A03 voice at its own pitch (the dialog's contract).
  int transpose;
};

// ===================== THE TABLES, ONE PER OUTPUT DRIVER =====================
//
// FF7 ("ff7" is `config::kDefaultDriverId`), from FF7PSF/instruments.json and names.json.
inline constexpr NesDefaultTarget kNesDefaultsFf7[] = {
    {NesVoiceIndex::Pulse12, "pulse12", 3, "moog", true, false, 0},        // the spec
    {NesVoiceIndex::Pulse25, "pulse25", 2, "prophet", true, false, -12},   // the spec
    {NesVoiceIndex::Pulse50, "pulse50", 1, "Bsine", true, false, -12},     // "more interesting than square"
    {NesVoiceIndex::Pulse75, "pulse75", 2, "prophet", true, false, -12},   // the spec
    {NesVoiceIndex::Triangle, "triangle", 21, "triS", true, false, -24},   // the spec's "tri5": 21, triS
    // THE NOISE CHANNEL IS A ROW, WITH A NOISE CHECKBOX BESIDE IT (the user's refinement above). Its default
    // instrument is the driver's own sine — "Sine Wave Mid", program 0 — because that is the arrangement the
    // user asked for first: "it should stay the sine wave with the noise flag enabled". Mapping it elsewhere
    // (cnoise, a snare) is the user's to do, and the checkbox is what keeps the hardware's noise behaviour.
    {NesVoiceIndex::Noise, "noise", 0, "Sine Wave Mid", true, true, 0},
    {NesVoiceIndex::NoisePeriodic, "noise (periodic)", 0, "Sine Wave Mid", true, true, 0},
    {NesVoiceIndex::Kick, "kick", 64, "kick", true, false, 24},  // the spec, at the user's +24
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

// ===================== THE IMPORT'S REVERB, PER OUTPUT DRIVER =====================
//
// The user: *"please turn on the reverb for all 5 tracks and make the default reverb for FF123 reverb template
// setting 2 (Studio Medium)"*. Setting 2 is `chip::spu::reverbPresetForType(2)` — "Studio Medium" in
// spu_reverb.h's own table, which is the FF7 driver's own reverb vocabulary, not a new list. The per-track
// switch is the sequence's own `0xC2 ReverbOn`, which is what the player reads (`player.cpp`'s
// `reverbOnOfTrack_`).
//
// PER DRIVER, like the mapping table above and for the same reason: a driver whose reverb vocabulary differs
// gets its own entry rather than having FF7's number applied to it. A driver with no entry leaves both alone,
// which is what keeps every other caller's conversion byte-for-byte what it was.
struct NesImportDefaults {
  std::int32_t reverbType;        // the sequence header's preset; < 0 leaves the header untouched
  bool reverbOnAllTracks;         // emit `0xC2 ReverbOn` on every track
};

[[nodiscard]] inline NesImportDefaults nesImportDefaultsFor(std::string_view driverId) noexcept {
  if (driverId == "ff7") return NesImportDefaults{2, true};  // Studio Medium, on for every track
  return NesImportDefaults{-1, false};
}

// THE ROWS THE MAPPER OFFERS: the entries the user is asked about, in table order. The shell builds its dialog
// from THIS rather than from a list of its own, so "which voices does the mapper ask about" has one answer and
// a new output driver's table decides it.
[[nodiscard]] inline std::vector<const NesDefaultTarget*> nesMapperRows(std::string_view driverId) {
  std::vector<const NesDefaultTarget*> out;
  if (driverId != "ff7") return out;
  for (const NesDefaultTarget& entry : kNesDefaultsFf7) {
    if (entry.userChoice) out.push_back(&entry);
  }
  return out;
}

// THE ROWS THAT CARRY A "NOISE" CHECKBOX, in table order: the ones whose hardware behaviour the user may keep
// or drop. The shell uses this to put the checkbox on exactly those rows and to read it back.
[[nodiscard]] inline std::vector<const NesDefaultTarget*> nesNoiseRows(std::string_view driverId) {
  std::vector<const NesDefaultTarget*> out;
  if (driverId != "ff7") return out;
  for (const NesDefaultTarget& entry : kNesDefaultsFf7) {
    if (entry.noiseRow) out.push_back(&entry);
  }
  return out;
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
