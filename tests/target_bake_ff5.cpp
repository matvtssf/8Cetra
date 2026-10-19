// Akao Sequencer — the FF5 (AKAO SNES V3) target-driver bake test.
//
// WHY THIS EXISTS. The user's 2026-10-18 driver-fidelity report: a selected FF4/FF5/FF6 output driver must
// change how the song SOUNDS, "disabling features that the specific selected driver does not use, and
// utilizing the quirks that the selected drivers utilize". `bakeForTargetDriver` (target_bake.h) returns a
// copy of the FF7-shaped model in which FF5's own rules hold. This file pins FF5's rules:
//
//   * ADSR PER-NOTE OVERRIDES ARE KEPT — the opposite of the FF4 case, and the test asserts BOTH sides of
//     that difference when the FF4 rule file is linked (FF4 folds them into the instrument envelope and
//     removes the events; FF5 leaves them in the sequence because V3 has $EB-$EE/$EF);
//   * a SLUR SPAN (0xCC..0xCD) becomes the pitch shift it produces: the 0xCC/0xCD commands are gone, the
//     retune is a PitchSlide (0xA4) plus a held note (Tie), counted in `slursToPitchShift`;
//   * LEGATO (0xD0/0xD1) is dropped, counted in `legatoDropped` and named;
//   * TREMOLO IS KEPT (`tremoloBakedToVolume == 0`) — V3 has $D9/$DA;
//   * DRUM MODE (0xEC..0xED) is baked as explicit ProgramChange + Note pairs on the target bank's
//     percussion rows, with the melodic program restored after the kit; unmapped hits are counted in
//     `drumHitsUnmapped` and `droppedEvents` and named;
//   * every class V3 cannot express is dropped, counted once per class and named — including the ADSR
//     release rate (V3's release is the hardwired KOFF) and the FF7 tuning (the FF5 converter's measured
//     drop list);
//   * the input is NOT mutated, the result owns its copy, two bakes are identical, the bank comes back
//     unchanged, and a non-SNES target / unknown driver / same-driver pair returns `baked=false` with a
//     named reason.
//
// FIXTURE-FREE ON PURPOSE: the model and the bank are synthesized here, so the test runs on every machine
// and cannot silently skip. A deliberately broken dispatch (returning the input unbaked, or baking for
// FF7) fails the `baked` and count assertions; a broken FF5 rule (folding ADSR, keeping legato, leaving
// 0xEC, or dropping the drum hit instead of mapping it) fails a per-rule assertion.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/target_bake.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::play::AkaoBank;
using akseq::play::TargetBakeReport;
using akseq::play::TargetBakeResult;

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  } else {
    std::printf("  ok    %s\n", what.c_str());
  }
}

// The model's own delta-time ladder, so a note can be built with the length index its ticks mean.
int lengthIndexForTicks(int ticks) {
  const auto table = akseq::codec::akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
  }
  return 0;
}

std::uint8_t noteOpcodeFor(int key, int ticks) {
  return static_cast<std::uint8_t>(((key % 12) + 12) % 12 * 11 + lengthIndexForTicks(ticks));
}

Event makeNote(int tick, int key, int deltaTicks) {
  Event event;
  event.opcode = noteOpcodeFor(key, deltaTicks);
  event.category = Category::Note;
  event.mnemonic = "Note";
  event.tick = tick;
  event.deltaTime = deltaTicks;
  event.duration = deltaTicks;
  event.key = key;
  return event;
}

Event makeCommand(std::uint8_t opcode, Category category, const char* mnemonic, int tick,
                  std::initializer_list<std::uint8_t> operands = {}) {
  Event event;
  event.opcode = opcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.tick = tick;
  event.operandBytes = static_cast<std::uint8_t>(operands.size());
  std::size_t index = 0;
  for (const std::uint8_t operand : operands) {
    if (index < event.raw.size()) event.raw[index] = operand;
    ++index;
  }
  if (!operands.empty()) event.operand = event.raw[0];
  event.key = -1;
  return event;
}

// The synthetic FF7-shaped model: one melodic track carrying ADSR overrides, a slur span, a legato run,
// tremolo, and one event of every V3-inexpressible class this test pins; one drum-mode track with three
// mappable kit records and one that is past the synthetic bank's percussion rows; one untouched track.
Sequence makeModel() {
  Track melodic;
  melodic.events = {
      makeCommand(0xAD, Category::Control, "AdsrAttackRate", 0, {3}),
      makeCommand(0xB0, Category::Control, "AdsrDecaySustain", 0, {6, 9}),
      makeCommand(0xB1, Category::Control, "AdsrSustainRate", 0, {40}),
      makeCommand(0xB2, Category::Control, "AdsrReleaseRate", 0, {5}),
      makeCommand(0xB7, Category::Control, "AdsrAttackMode", 0, {0}),
      makeCommand(0xB3, Category::Control, "ResetAdsr", 0),
      // slur span: 0xCC, attack, retune (+4 semitones), 0xCD
      makeCommand(0xCC, Category::Control, "SlurOn", 0),
      makeNote(0, 60, 24),
      makeNote(24, 64, 24),
      makeCommand(0xCD, Category::Control, "SlurOff", 48),
      // legato run around one note
      makeCommand(0xD0, Category::Control, "LegatoOn", 48),
      makeNote(48, 67, 12),
      makeCommand(0xD1, Category::Control, "LegatoOff", 60),
      // tremolo: V3 has $D9/$DA, so it must stay
      makeCommand(0xB8, Category::Control, "Tremolo", 60, {0, 20, 10}),
      makeCommand(0xB9, Category::Control, "TremoloDepth", 60, {40}),
      // V3-inexpressible classes
      makeCommand(0xA2, Category::Control, "NextNoteLength", 60, {1}),
      makeCommand(0xDC, Category::Control, "FixNoteLength", 60, {1}),
      makeCommand(0xD8, Category::Control, "Tuning", 60, {0}),
      makeCommand(0xCB, Category::Control, "ResetVoiceEffects", 60),
      makeCommand(0xFD, Category::Meter, "TimeSignature", 60, {4, 4}),
      makeCommand(0xFE, Category::Meter, "Measure", 60, {0, 0}),
      makeCommand(0xA0, Category::End, "End", 72),
  };

  Track drums;
  drums.events = {
      makeCommand(0xA1, Category::Control, "ProgramChange", 0, {5}),  // the melodic program to restore
      makeCommand(0xEC, Category::Control, "DrumOn", 0, {0x10, 0x00}),
      makeNote(0, 24, 12),   // kit record 0 -> bank percussion row 0
      makeNote(12, 25, 12),  // kit record 1 -> bank percussion row 1
      makeNote(24, 26, 12),  // kit record 2 -> bank percussion row 2
      makeNote(36, 30, 12),  // kit record 6 -> past the three rows: unmapped
      makeCommand(0xED, Category::Control, "DrumOff", 48),
      makeNote(48, 60, 12),  // melodic again, must play program 5, not the last percussion program
      makeCommand(0xA0, Category::End, "End", 60),
  };

  Track untouched;
  untouched.events = {
      makeNote(0, 72, 24),
      makeCommand(0xA0, Category::End, "End", 24),
  };

  Sequence sequence;
  sequence.tracks = {melodic, drums, untouched};
  return sequence;
}

// A synthetic FF5 bank with three percussion rows (named the way a real FF4/FF5 bank names its drums) and
// three melodic rows. programMap maps programs 40/41/42 to the percussion articulations, as
// buildFf5BankForImport does for a song's own sample slots.
std::shared_ptr<const AkaoBank> makeBank() {
  auto bank = std::make_shared<AkaoBank>();
  bank->spuDest = 0x2000;
  bank->samples.assign(32, 0);
  bank->articulations.resize(6);
  bank->articulationNames = {"piano", "strings", "flute", "kick", "snare", "hihat"};
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    bank->articulations[i].spuStart = static_cast<std::uint32_t>(i * 16);
    bank->articulations[i].unityKey = 60 + static_cast<int>(i);  // percussion rows: 63, 64, 65
  }
  bank->programMap.assign(128, -1);
  bank->programMap[40] = 3;
  bank->programMap[41] = 4;
  bank->programMap[42] = 5;
  return bank;
}

int countOpcode(const Track& track, std::uint8_t opcode) {
  int count = 0;
  for (const Event& event : track.events) {
    if (event.opcode == opcode) ++count;
  }
  return count;
}

int countOpcode(const Sequence& sequence, std::uint8_t opcode) {
  int count = 0;
  for (const Track& track : sequence.tracks) count += countOpcode(track, opcode);
  return count;
}

int countNotes(const Track& track) {
  int count = 0;
  for (const Event& event : track.events) {
    if (event.category == Category::Note) ++count;
  }
  return count;
}

bool sameEvent(const Event& a, const Event& b) {
  return a.opcode == b.opcode && a.category == b.category && a.tick == b.tick &&
         a.deltaTime == b.deltaTime && a.duration == b.duration && a.key == b.key &&
         a.operandBytes == b.operandBytes && a.raw == b.raw;
}

bool sameSequence(const Sequence& a, const Sequence& b) {
  if (a.tracks.size() != b.tracks.size()) return false;
  for (std::size_t t = 0; t < a.tracks.size(); ++t) {
    if (a.tracks[t].events.size() != b.tracks[t].events.size()) return false;
    for (std::size_t e = 0; e < a.tracks[t].events.size(); ++e) {
      if (!sameEvent(a.tracks[t].events[e], b.tracks[t].events[e])) return false;
    }
  }
  return true;
}

bool sameReport(const TargetBakeReport& a, const TargetBakeReport& b) {
  return a.targetDriverId == b.targetDriverId && a.baked == b.baked &&
         a.drumHitsBaked == b.drumHitsBaked && a.drumHitsUnmapped == b.drumHitsUnmapped &&
         a.adsrEventsBaked == b.adsrEventsBaked && a.adsrReleaseKept == b.adsrReleaseKept &&
         a.slursToPitchShift == b.slursToPitchShift && a.legatoDropped == b.legatoDropped &&
         a.tremoloBakedToVolume == b.tremoloBakedToVolume && a.droppedEvents == b.droppedEvents &&
         a.diagnostics == b.diagnostics;
}

bool contains(const TargetBakeReport& report, const std::string& needle) {
  for (const std::string& line : report.diagnostics) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

// The drum track's baked shape: ProgramChange/Note pairs at the hit ticks, then the restored program.
void checkDrumPairs(const Sequence& baked, const std::string& label) {
  const Track& drums = baked.tracks[1];
  struct ExpectedProgram {
    int tick;
    int program;
    int unityKey;
  };
  const ExpectedProgram expected[] = {{0, 40, 63}, {12, 41, 64}, {24, 42, 65}};
  std::size_t index = 0;
  for (std::size_t i = 0; i + 1 < drums.events.size() && index < 3; ++i) {
    if (drums.events[i].opcode != 0xA1) continue;
    const Event& program = drums.events[i];
    const Event& note = drums.events[i + 1];
    if (!(note.category == Category::Note && program.tick == expected[index].tick)) continue;
    check(program.raw[0] == expected[index].program,
          label + ": hit " + std::to_string(index) + " program is " +
              std::to_string(expected[index].program) + " (got " +
              std::to_string(program.raw[0]) + ")");
    check(note.key == expected[index].unityKey,
          label + ": hit " + std::to_string(index) + " note uses the row's unity key " +
              std::to_string(expected[index].unityKey) + " (got " + std::to_string(note.key) + ")");
    check(note.deltaTime == 12, label + ": hit " + std::to_string(index) + " keeps its 12-tick length");
    ++index;
  }
  check(index == 3, label + ": all three mappable drum hits became ProgramChange + Note pairs");
}

}  // namespace

int main() {
  // Unbuffered so a crash inside a bake still shows which check was reached (this test allocates a
  // synthetic model/bank and calls three rule files; an abort must not swallow its own diagnosis).
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("FF5 (AKAO SNES V3) target-driver bake test\n");

  const Sequence original = makeModel();
  const std::shared_ptr<const AkaoBank> bank = makeBank();

  // ---- the bake itself ----------------------------------------------------------------------------
  const TargetBakeResult baked = akseq::play::bakeForTargetDriver(original, bank, "ff5", "ff7");
  check(baked.report.baked, "a foreign (source ff7) model baked for ff5 reports baked=true");
  check(baked.report.targetDriverId == "ff5", "the report names the ff5 target");
  check(baked.sequence.tracks.size() == original.tracks.size(),
        "the baked model keeps every track (3)");
  check(!baked.report.diagnostics.empty(), "the baked report carries diagnostics");

  // ---- 1. ADSR is KEPT (the opposite of the FF4 rule) ---------------------------------------------
  check(countOpcode(baked.sequence, 0xAD) == 1 && countOpcode(baked.sequence, 0xB0) == 1 &&
            countOpcode(baked.sequence, 0xB1) == 1 && countOpcode(baked.sequence, 0xB3) == 1,
        "per-note ADSR field overrides are KEPT in the baked sequence (AD/B0/B1/B3)");
  check(countOpcode(baked.sequence, 0xB2) == 0, "the ADSR release-rate override is dropped (V3 has no "
                                               "release command; its release is the hardwired KOFF)");
  check(countOpcode(baked.sequence, 0xB7) == 0, "the ADSR mode command is dropped (V3 has no mode command)");
  check(baked.report.adsrEventsBaked == 0,
        "adsrEventsBaked == 0: no FF4-style GAIN/envelope fold happened for FF5");
  check(baked.report.adsrReleaseKept == 0,
        "adsrReleaseKept == 0: nothing is kept as release-only on V3 (the release is not a command)");
  check(contains(baked.report, "ADSR field override(s) KEPT"),
        "the report says the ADSR overrides were kept, in V3 vocabulary");
  check(contains(baked.report, "GAIN-envelope bake does NOT apply"),
        "the report names the FF4 GAIN bake as not applying");

  // ---- the FF4 difference, asserted only when the FF4 rule file is linked --------------------------
  const TargetBakeResult ff4 = akseq::play::bakeForTargetDriver(original, bank, "ff4", "ff7");
  if (ff4.report.baked) {
    check(ff4.report.adsrEventsBaked > 0,
          "FF4 folds the ADSR overrides (adsrEventsBaked > 0) while FF5 keeps them: the drivers differ");
    check(countOpcode(ff4.sequence, 0xAD) == 0,
          "FF4's baked sequence no longer carries the per-note attack field (folded into the bank)");
  } else {
    std::printf("  note  the FF4 rule file is not linked in this build (%s); the difference is pinned by "
                "the FF5 side above\n",
                ff4.report.diagnostics.empty() ? "no diagnostic" : ff4.report.diagnostics.front().c_str());
  }
  // ---- 2. slur -> pitch shift ----------------------------------------------------------------------
  check(countOpcode(baked.sequence, 0xCC) == 0 && countOpcode(baked.sequence, 0xCD) == 0,
        "the slur commands (0xCC/0xCD) are gone from the baked model");
  check(baked.report.slursToPitchShift == 1, "report.slursToPitchShift == 1 (one slur span)");
  check(countOpcode(baked.sequence, 0xA4) == 1,
        "the slur's retune became one 0xA4 PitchSlide (the pitch shift it produces)");
  check(countOpcode(baked.sequence, 0x84) + countOpcode(baked.sequence, 0x85) +
                countOpcode(baked.sequence, 0x86) + countOpcode(baked.sequence, 0x87) +
                countOpcode(baked.sequence, 0x88) + countOpcode(baked.sequence, 0x89) +
                countOpcode(baked.sequence, 0x8A) + countOpcode(baked.sequence, 0x8B) +
                countOpcode(baked.sequence, 0x8C) + countOpcode(baked.sequence, 0x8D) +
                countOpcode(baked.sequence, 0x8E) ==
            1,
        "the slur's retune became a held note (one Tie), so the voice is not re-attacked");
  {
    int slideCount = 0;
    int slideSemitones = 0;
    int slideRamp = 0;
    for (const Event& event : baked.sequence.tracks[0].events) {
      if (event.opcode != 0xA4) continue;
      ++slideCount;
      slideSemitones = static_cast<int>(static_cast<std::int8_t>(event.raw[1]));
      slideRamp = event.raw[0];
    }
    check(slideCount == 1 && slideSemitones == 4,
          "the pitch slide carries the slur's +4 semitones (key 60 -> 64)");
    check(slideRamp >= 1 && slideRamp <= 6, "the pitch slide ramps over a short 1..6 tick transition");
  }
  check(contains(baked.report, "slur(s) written as pitch shifts"),
        "the report explains the slur conversion in V3 vocabulary (no slur command)");

  // ---- 2b. legato dropped --------------------------------------------------------------------------
  check(countOpcode(baked.sequence, 0xD0) == 0 && countOpcode(baked.sequence, 0xD1) == 0,
        "the legato commands (0xD0/0xD1) are gone from the baked model");
  check(baked.report.legatoDropped == 2,
        "report.legatoDropped == 2 (both commands of the legato pair are counted, the same accounting the FF6 "
        "bake test pins)");
  check(contains(baked.report, "legato command(s) dropped"),
        "the report explains the legato drop in V3 vocabulary (no legato command)");

  // ---- 3. tremolo kept -----------------------------------------------------------------------------
  check(countOpcode(baked.sequence, 0xB8) == 1 && countOpcode(baked.sequence, 0xB9) == 1,
        "tremolo is KEPT in the baked model (V3 has $D9/$DA)");
  check(baked.report.tremoloBakedToVolume == 0,
        "report.tremoloBakedToVolume == 0: no volume bake happened for FF5");
  check(contains(baked.report, "tremolo KEPT"), "the report says tremolo was kept, not baked");

  // ---- 4. drums as sequences -----------------------------------------------------------------------
  check(countOpcode(baked.sequence, 0xEC) == 0 && countOpcode(baked.sequence, 0xED) == 0,
        "the drum-mode commands (0xEC/0xED) are gone from the baked model");
  check(baked.report.drumHitsBaked == 3, "report.drumHitsBaked == 3 (three mappable hits)");
  check(baked.report.drumHitsUnmapped == 1, "report.drumHitsUnmapped == 1 (kit record past the target rows)");
  check(countNotes(baked.sequence.tracks[1]) == 4,
        "the drum track keeps 4 notes (3 baked hits + the melodic note; the unmapped hit is dropped)");
  checkDrumPairs(baked.sequence, "drums");
  check(countOpcode(baked.sequence.tracks[1], 0xA1) >= 5,
        "the drum track has a ProgramChange per hit plus the restored melodic program");
  {
    bool restored = false;
    for (const Event& event : baked.sequence.tracks[1].events) {
      if (event.opcode == 0xA1 && event.tick == 48 && event.raw[0] == 5) restored = true;
    }
    check(restored, "the melodic program (5) is restored after the kit, so later notes do not inherit a "
                    "percussion program");
  }
  check(contains(baked.report, "drum hit(s) baked"), "the report explains the drum bake in V3 vocabulary");
  check(contains(baked.report, "drum hit(s) dropped"), "the report names the unmapped drum hit");

  // ---- 5. every V3-inexpressible class is dropped, counted and named -------------------------------
  check(countOpcode(baked.sequence, 0xA2) == 0 && countOpcode(baked.sequence, 0xDC) == 0,
        "the FF7 timing forms (A2/DC) are dropped as events (the notes already carry their lengths)");
  check(countOpcode(baked.sequence, 0xD8) == 0, "FF7 tuning is dropped (V3's $E9 scale is not established)");
  check(countOpcode(baked.sequence, 0xCB) == 0, "the combined effect reset is dropped (V3 resets per effect)");
  check(countOpcode(baked.sequence, 0xFD) == 0 && countOpcode(baked.sequence, 0xFE) == 0,
        "the time-signature/measure markers are dropped (V3 has neither command)");
  check(baked.report.droppedEvents == 9,
        "report.droppedEvents == 9 (8 unexpressible events + 1 unmapped drum hit), got " +
            std::to_string(baked.report.droppedEvents));
  check(contains(baked.report, "AdsrReleaseRate") && contains(baked.report, "TimeSignature") &&
            contains(baked.report, "NextNoteLength") && contains(baked.report, "FineTuningAbsolute"),
        "the report names each dropped class");
  check(contains(baked.report, "AKAO SNES V3"), "the report speaks the V3 driver's vocabulary");

  // ---- invariants ----------------------------------------------------------------------------------
  check(sameSequence(original, makeModel()), "the input model is not mutated by the bake");
  check(baked.bank.get() == bank.get(), "the FF5 bake returns the caller's bank unchanged (no envelope "
                                        "fold needs a copy)");
  check(bank->articulationNames[3] == "kick" && bank->programMap[40] == 3,
        "the input bank is not mutated");
  {
    const TargetBakeResult again = akseq::play::bakeForTargetDriver(original, bank, "ff5", "ff7");
    check(sameSequence(baked.sequence, again.sequence) && sameReport(baked.report, again.report),
          "the bake is deterministic: two runs produce identical sequences and reports");
  }

  // ---- refusals / no-bake cases --------------------------------------------------------------------
  {
    const TargetBakeResult sameGame = akseq::play::bakeForTargetDriver(original, bank, "ff5", "ff5");
    check(!sameGame.report.baked && !sameGame.report.diagnostics.empty(),
          "a same-game ff5 -> ff5 pair returns baked=false with a named reason");

    const TargetBakeResult playstation =
        akseq::play::bakeForTargetDriver(original, bank, "ff7", "ff5");
    check(!playstation.report.baked && !playstation.report.diagnostics.empty(),
          "a non-SNES target (ff7) returns baked=false with a named reason");

    const TargetBakeResult unknown = akseq::play::bakeForTargetDriver(original, bank, "bogus", "ff7");
    check(!unknown.report.baked && !unknown.report.diagnostics.empty(),
          "an unknown target id returns baked=false with a named reason");
  }

  // ---- a bank with no names at all: report, never pretend ------------------------------------------
  {
    auto anonymousBank = std::make_shared<AkaoBank>();
    anonymousBank->spuDest = 0x2000;
    anonymousBank->samples.assign(32, 0);
    anonymousBank->articulations.resize(6);
    anonymousBank->programMap.assign(128, -1);
    const TargetBakeResult noRows =
        akseq::play::bakeForTargetDriver(original, anonymousBank, "ff5", "ff7");
    check(noRows.report.baked, "a bank with no percussion names still bakes (it does not fail)");
    check(noRows.report.drumHitsBaked == 0 && noRows.report.drumHitsUnmapped == 4,
          "with no percussion rows every drum hit is unmapped and counted");
    check(noRows.report.droppedEvents == 12,
          "the four unmapped hits join the 8 dropped classes in droppedEvents (12)");
    check(contains(noRows.report, "drum hit(s) dropped"),
          "the report says the target bank has no percussion articulation for the hits");
  }

  std::printf("\n%d of %d check(s) passed\n", g_checks - g_failures, g_checks);
  if (g_failures > 0) {
    std::printf("FAILED: %d check(s)\n", g_failures);
    return 1;
  }
  std::printf("PASS\n");
  return 0;
}
