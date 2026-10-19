// Akao Sequencer -- the TARGET-DRIVER BAKE, FF6 (AKAO SNES V4) gate.
//
// =============================================================================================
// WHAT THIS TEST IS FOR
// =============================================================================================
//
// The user's 2026-10-18 report: selecting an FF4/FF5/FF6 driver must make the sequencer SOUND like that
// driver. `bakeForTargetDriver` (core/include/akseq/play/target_bake.h) returns a copy of the FF7-shaped
// model in the target driver's vocabulary; each SNES driver owns its rules. This test pins FF6's:
//
//   1. ADSR, SLUR and TREMOLO are KEPT, because AKAO SNES V4 has real commands for them (docs/49
//      Section 4, docs/77 Section 5.6, docs/55). This is the opposite of FF4 (no ADSR command, no
//      slur) and of V3's slur, so the assertion also catches a bake that copied FF4's rules.
//   2. LEGATO is DROPPED and named: `$E6 LegatoOn` exists but `$E7` is a ret stub and only a rest clears
//      the flag (docs/49 Section 8.2), so an FF7 legato span cannot be carried.
//   3. DRUMS AS SEQUENCES: an `0xEC` drum-mode track's hits become explicit `0xA1 ProgramChange` + note
//      pairs on the target bank's percussion rows (FF6 has no drum mode: the program IS the sample,
//      docs/49 Section 10A). Unmapped hits are dropped and named.
//   4. What V4 cannot carry at all is dropped with a named, counted class: the encoder's own measured
//      drop list (0xB2 release, 0xF2 no-attack program change, 0xF4 overlay, 0xEF CPU jump, 0xFD meter,
//      ...), and the baked model no longer contains any of them.
//   5. The bail-outs: a non-SNES writer and a same-game FF6 -> FF6 pair must come back `baked == false`
//      with a named diagnostic and an unchanged copy.
//
// PLUS the invariants the contract states: the INPUT IS NOT MUTATED, the result owns its copy, and two
// bakes of the same input are deterministic (event for event and diagnostic for diagnostic).
//
// A BROKEN DISPATCHER would show up here as: an FF6 bake reached with the FF4 rules (ADSR folded to
// GAIN, slur rewritten) -> checks 1 fail; the FF6 entry not registered -> `baked` false or the
// non-SNES/same-game bail-outs return the wrong id; a bake that mutates its input -> the input check
// fails (the original would have lost its 0xEC/legato events); a non-deterministic bake (unordered
// iteration over the drop map, say) -> the determinism comparison fails.
#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/target_bake.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// A TARGET BANK SHAPED LIKE THE FF6 ONE: a sample section (so `empty()` is false), six articulations
// with the four percussion rows FIRST (the positional drum convention maps kit record k to percussion
// row k), a per-program map as `buildFf6BankForImport` fills it (program -> articulation), and unity
// keys for the drum rows.
std::shared_ptr<akseq::play::AkaoBank> makeFf6StyleBank() {
  auto bank = std::make_shared<akseq::play::AkaoBank>();
  bank->samples = {0};  // non-empty: AkaoBank::empty() is "no articulations OR no samples"
  bank->articulations.resize(6);
  bank->articulationNames = {"kick", "snare", "chh", "crash", "piano", "strings"};
  const std::array<int, 6> unityKeys{60, 62, 64, 65, 72, 72};
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    bank->articulations[i].unityKey = unityKeys[i];
    bank->articulations[i].adsrFields = {10, 5, 8, 20, 6, 0, 0, 0};
  }
  // The FF6 bank's map is per song: program -> articulation index. 32..35 select the four drum rows.
  bank->programMap.assign(128, -1);
  bank->programMap[32] = 0;
  bank->programMap[33] = 1;
  bank->programMap[34] = 2;
  bank->programMap[35] = 3;
  bank->programMap[40] = 4;
  bank->programMap[41] = 5;
  bank->programMapIsPerSong = true;
  return bank;
}

// A bank with NO percussion row, i.e. what an FF7 bank looks like to this bake: every drum hit must be
// reported unmapped rather than silently sent to an arbitrary sample.
std::shared_ptr<akseq::play::AkaoBank> makeMelodicOnlyBank() {
  auto bank = std::make_shared<akseq::play::AkaoBank>();
  bank->samples = {0};
  bank->articulations.resize(4);
  bank->articulationNames = {"piano", "strings", "flute", "bass"};
  for (auto& articulation : bank->articulations) articulation.unityKey = 72;
  return bank;
}

Event makeEvent(std::uint32_t offset, std::uint8_t opcode, Category category, const char* mnemonic,
                std::int32_t tick, std::int32_t key = -1, std::int32_t deltaTime = 0,
                std::int32_t duration = 0) {
  Event event;
  event.offset = offset;
  event.opcode = opcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.tick = tick;
  event.key = key;
  event.deltaTime = deltaTime;
  event.duration = duration;
  return event;
}

Event makeControl(std::uint32_t offset, std::uint8_t opcode, const char* mnemonic, std::int32_t tick,
                  std::initializer_list<std::uint8_t> operands, std::uint32_t target = 0) {
  Event event = makeEvent(offset, opcode, Category::Control, mnemonic, tick);
  event.operandBytes = static_cast<std::uint8_t>(operands.size());
  std::size_t i = 0;
  for (const std::uint8_t value : operands) {
    if (i < event.raw.size()) event.raw[i] = value;
    ++i;
  }
  if (!operands.size()) event.operand = 0;
  event.target = target;
  return event;
}

// THE SYNTHETIC FF7-SHAPED MODEL: one melodic track carrying every feature this bake classifies, one
// drum-mode track with mapped and unmapped hits, and a loop jump so the offset renumbering is exercised.
Sequence makeSyntheticModel() {
  Sequence sequence;
  sequence.id = 1;
  sequence.ppqn = 48;
  sequence.tracks.resize(2);

  Track& melodic = sequence.tracks[0];
  std::uint32_t offset = 0;
  melodic.events.push_back(makeControl(offset++, 0xA1, "ProgramChange", 0, {5}));
  melodic.events.push_back(makeControl(offset++, 0xAD, "AdsrAttackRate", 0, {10}));
  melodic.events.push_back(makeControl(offset++, 0xAF, "AdsrSustainLevel", 0, {7}));
  melodic.events.push_back(makeControl(offset++, 0xB2, "AdsrReleaseRate", 0, {3}));  // V4 drops it
  melodic.events.push_back(makeControl(offset++, 0xFD, "TimeSignature", 0, {4, 4}));  // V4 drops it
  melodic.events.push_back(makeControl(offset++, 0xCC, "SlurOn", 48, {}));
  melodic.events.push_back(makeEvent(offset++, 0x20, Category::Note, "Note", 48, 60, 96, 94));
  melodic.events.push_back(makeControl(offset++, 0xCD, "SlurOff", 144, {}));
  melodic.events.push_back(makeControl(offset++, 0xB8, "Tremolo", 144, {0, 40, 0}));
  melodic.events.push_back(makeControl(offset++, 0xB9, "TremoloDepth", 144, {32}));
  melodic.events.push_back(makeControl(offset++, 0xD0, "LegatoOn", 240, {}));
  melodic.events.push_back(makeEvent(offset++, 0x22, Category::Note, "Note", 240, 62, 96, 94));
  melodic.events.push_back(makeControl(offset++, 0xD1, "LegatoOff", 336, {}));
  melodic.events.push_back(makeControl(offset++, 0xF2, "ProgramChangeNoAttack", 336, {7}));
  melodic.events.push_back(makeControl(offset++, 0xF4, "OverlayVoiceOn", 336, {0}));
  melodic.events.push_back(makeControl(offset++, 0xEF, "CpuConditionalJump", 336, {0, 0, 0},
                                       /*target=*/offset));  // names the END below
  melodic.events.push_back(makeEvent(offset++, 0xA0, Category::End, "End", 432));
  melodic.endTick = 432;
  melodic.reachedEnd = true;

  Track& drums = sequence.tracks[1];
  offset = 0;
  drums.events.push_back(makeControl(offset++, 0xEC, "DrumOn", 0, {0, 0}));
  drums.events.push_back(makeControl(offset++, 0xA1, "ProgramChange", 0, {9}));
  // Kit records 0, 1 and 2 -> the bank's kick, snare and chh; key 28 selects record 4, which this bank
  // does not have, so that hit must be reported unmapped (the kit record is `key - 24`, so only keys
  // 24..35 are drum hits at all; a pitched key would leave drum mode instead of being an unmapped hit).
  drums.events.push_back(makeEvent(offset++, 0x30, Category::Note, "Note", 0, 24, 48, 46));
  drums.events.push_back(makeEvent(offset++, 0x31, Category::Note, "Note", 48, 25, 48, 46));
  drums.events.push_back(makeEvent(offset++, 0x32, Category::Note, "Note", 96, 26, 48, 46));
  drums.events.push_back(makeEvent(offset++, 0x28, Category::Note, "Note", 144, 28, 48, 46));
  drums.events.push_back(makeControl(offset++, 0xED, "DrumOff", 192, {}));
  // A loop jump back to the track's first byte: the bake removes 0xEC and inserts program changes, so
  // the destination must be renumbered onto the first surviving event or the loop would be unwired.
  Event jump = makeControl(offset++, 0xEE, "Jump", 240, {0, 0});
  jump.category = Category::Jump;
  jump.target = 0;
  drums.events.push_back(jump);
  drums.events.push_back(makeEvent(offset++, 0xA0, Category::End, "End", 240));
  drums.endTick = 240;
  drums.reachedEnd = true;
  drums.loops = true;
  drums.loopPoint = 0;    // the 0xEC byte
  drums.loopEnd = 7;      // the 0xA0 end byte, i.e. the last event's old offset
  return sequence;
}

std::size_t countOpcode(const Sequence& sequence, std::uint8_t opcode) {
  std::size_t count = 0;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode == opcode) ++count;
    }
  }
  return count;
}

bool containsOpcode(const Track& track, std::uint8_t opcode) {
  for (const Event& event : track.events) {
    if (event.opcode == opcode) return true;
  }
  return false;
}

bool sameSequenceEvents(const Sequence& a, const Sequence& b) {
  if (a.tracks.size() != b.tracks.size()) return false;
  for (std::size_t t = 0; t < a.tracks.size(); ++t) {
    if (a.tracks[t].events.size() != b.tracks[t].events.size()) return false;
    for (std::size_t i = 0; i < a.tracks[t].events.size(); ++i) {
      const Event& x = a.tracks[t].events[i];
      const Event& y = b.tracks[t].events[i];
      if (x.opcode != y.opcode || x.key != y.key || x.tick != y.tick ||
          x.deltaTime != y.deltaTime || x.duration != y.duration || x.offset != y.offset ||
          x.target != y.target || x.operandBytes != y.operandBytes || x.raw != y.raw) {
        return false;
      }
    }
  }
  return true;
}

bool diagnosticsName(const akseq::play::TargetBakeReport& report, const std::string& needle) {
  for (const std::string& line : report.diagnostics) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

}  // namespace

int main() {
  using namespace akseq::play;
  const std::shared_ptr<AkaoBank> bank = makeFf6StyleBank();
  const Sequence model = makeSyntheticModel();
  const Sequence modelBefore = model;  // for the input-unchanged assertion
  const std::size_t inputEvents = model.tracks[0].events.size() + model.tracks[1].events.size();

  std::printf("== 1. FF7 -> FF6: a real bake, and it says what it did ==\n");
  TargetBakeResult baked = bakeForTargetDriver(model, bank, "ff6", "ff7");
  Check(baked.report.baked, "the FF6 bake reports baked=true");
  Check(baked.report.targetDriverId == "ff6", "the report names the FF6 target");
  Check(baked.sequence.tracks.size() == model.tracks.size(),
        "the track count is unchanged (" + std::to_string(baked.sequence.tracks.size()) + ")");
  Check(!baked.report.diagnostics.empty(), "the report is never empty when baked");
  Check(diagnosticsName(baked.report, "AKAO SNES V4 target"),
        "the report says what the baked model is in V4 vocabulary");

  std::printf("== 2. ADSR, slur and tremolo are KEPT (unlike FF4/FF5) ==\n");
  {
    const Track& track = baked.sequence.tracks[0];
    Check(containsOpcode(track, 0xAD), "the ADSR attack-rate command is kept");
    Check(containsOpcode(track, 0xAF), "the ADSR sustain-level command is kept");
    Check(baked.report.adsrEventsBaked == 0,
          "no ADSR event was folded into an instrument envelope (FF4's GAIN bake does not apply)");
    Check(baked.report.adsrReleaseKept == 0,
          "no release override is left as an FF4-style release-only bake");
    Check(containsOpcode(track, 0xCC) && containsOpcode(track, 0xCD),
          "the slur on/off pair is kept (V4's $E4 is a real slur, docs/55)");
    Check(baked.report.slursToPitchShift == 0,
          "no slur was rewritten as a pitch shift (that is FF4/FF5's rule)");
    Check(containsOpcode(track, 0xB8) && containsOpcode(track, 0xB9),
          "the tremolo command and its depth are kept (V4 has a real $CB)");
    Check(baked.report.tremoloBakedToVolume == 0,
          "no tremolo was baked to volume commands (FF4's rule)");
    Check(diagnosticsName(baked.report, "ADSR field command(s) KEPT"),
          "the report says the ADSR commands were kept");
    Check(diagnosticsName(baked.report, "slur command(s) KEPT"), "the report says the slur was kept");
  }

  std::printf("== 3. Legato is dropped, counted and named ==\n");
  {
    Check(!containsOpcode(baked.sequence.tracks[0], 0xD0) &&
              !containsOpcode(baked.sequence.tracks[0], 0xD1),
          "the legato on/off commands are gone");
    Check(baked.report.legatoDropped == 2,
          "both legato commands are counted (" + std::to_string(baked.report.legatoDropped) + ")");
    Check(diagnosticsName(baked.report, "legato"), "the diagnostic names the legato drop");
  }

  std::printf("== 4. Drums become ProgramChange + note pairs on the FF6 percussion rows ==\n");
  {
    const Track& drums = baked.sequence.tracks[1];
    Check(!containsOpcode(drums, 0xEC) &&
              !containsOpcode(drums, 0xED),
          "the drum-mode markers are gone (FF6 has no drum mode)");
    Check(baked.report.drumHitsBaked == 3,
          "the three mapped hits are baked (" + std::to_string(baked.report.drumHitsBaked) + ")");
    Check(baked.report.drumHitsUnmapped == 1,
          "the hit with no FF6 percussion row is reported unmapped (" +
              std::to_string(baked.report.drumHitsUnmapped) + ")");
    Check(diagnosticsName(baked.report, "drum hit(s) baked"), "the report says drums were baked");
    Check(diagnosticsName(baked.report, "drum mapping:") &&
              diagnosticsName(baked.report, "could not select an FF6 percussion row"),
          "the report names the unmapped hit and why it had no target row");
    // Every baked hit is a 0xA1 (program 32/33/34 -> the bank's kick/snare/chh) immediately before a
    // note at that percussion articulation's unity key.
    int checked = 0;
    bool programsOk = true;
    bool keysOk = true;
    for (std::size_t i = 0; i + 1 < drums.events.size(); ++i) {
      if (drums.events[i].opcode != 0xA1) continue;
      if (drums.events[i + 1].category != Category::Note) continue;
      const int expectedProgram = 32 + static_cast<int>(checked);
      if (drums.events[i].raw[0] != expectedProgram) programsOk = false;
      if (drums.events[i + 1].key != bank->articulations[static_cast<std::size_t>(checked)].unityKey) {
        keysOk = false;
      }
      ++checked;
    }
    Check(checked == 3, "all three baked hits are program-change + note pairs (" +
                            std::to_string(checked) + ")");
    Check(programsOk, "each hit selects its FF6 percussion row through the bank's program map");
    Check(keysOk, "each hit's note is at the percussion articulation's unity key (a drum has no pitch)");
    // The loop jump's destination was the first byte, which was the removed 0xEC: it must now point at
    // the first surviving event, not at nothing.
    const Event* jump = nullptr;
    for (const Event& event : drums.events) {
      if (event.opcode == 0xEE) jump = &event;
    }
    Check(jump != nullptr, "the loop jump survived the bake");
    if (jump != nullptr) {
      Check(jump->target < drums.events.size(),
            "the jump destination is renumbered onto a surviving event (target " +
                std::to_string(jump->target) + " of " + std::to_string(drums.events.size()) + ")");
      if (jump->target < drums.events.size()) {
        Check(drums.events[jump->target].tick == 0,
              "the renumbered destination is the first surviving content of the loop body (tick 0)");
      }
    }
    Check(drums.loopPoint < drums.events.size(),
          "the loop point is renumbered onto a surviving event (" +
              std::to_string(drums.loopPoint) + ")");
  }

  std::printf("== 5. What V4 cannot carry is dropped, counted and named ==\n");
  {
    Check(countOpcode(baked.sequence, 0xB2) == 0, "the ADSR release-rate override is dropped");
    Check(countOpcode(baked.sequence, 0xF2) == 0, "ProgramChangeNoAttack is dropped");
    Check(countOpcode(baked.sequence, 0xF4) == 0, "the overlay-voice command is dropped");
    Check(countOpcode(baked.sequence, 0xEF) == 0, "the CPU conditional jump is dropped");
    Check(countOpcode(baked.sequence, 0xFD) == 0, "the meter event is dropped");
    Check(baked.report.droppedEvents >= 5,
          "every drop is counted (" + std::to_string(baked.report.droppedEvents) + ")");
    Check(diagnosticsName(baked.report, "ADSR release-rate override"),
          "the report names the release-rate drop in V4 terms");
    Check(diagnosticsName(baked.report, "AdsrReleaseRate") ||
              diagnosticsName(baked.report, "release-rate"),
          "the dropped class is named");
  }

  std::printf("== 6. The input is untouched, the copy is owned, and the bake is deterministic ==\n");
  {
    Check(model.tracks.size() == modelBefore.tracks.size(),
          "the input's track count is unchanged");
    Check(model.tracks[0].events.size() + model.tracks[1].events.size() == inputEvents,
          "the input's event count is unchanged");
    Check(countOpcode(model, 0xEC) == 1 && countOpcode(model, 0xD0) == 1 &&
              countOpcode(model, 0xF2) == 1,
          "the input still carries its drum mode, legato and dropped classes");
    Check(sameSequenceEvents(model, modelBefore), "the input is byte-identical to before the bake");
    TargetBakeResult again = bakeForTargetDriver(model, bank, "ff6", "ff7");
    Check(sameSequenceEvents(baked.sequence, again.sequence),
          "two bakes of the same input produce the same events");
    Check(baked.report.diagnostics == again.report.diagnostics,
          "two bakes of the same input produce the same diagnostics");
    Check(baked.report.drumHitsBaked == again.report.drumHitsBaked &&
              baked.report.drumHitsUnmapped == again.report.drumHitsUnmapped &&
              baked.report.droppedEvents == again.report.droppedEvents,
          "two bakes of the same input produce the same counts");
  }

  std::printf("== 7. A bank with no percussion rows maps nothing and says so ==\n");
  {
    TargetBakeResult melodic = bakeForTargetDriver(model, makeMelodicOnlyBank(), "ff6", "ff7");
    Check(melodic.report.baked, "the bake still runs (the target is FF6)");
    Check(melodic.report.drumHitsBaked == 0, "no hit is baked when the bank has no percussion row");
    Check(melodic.report.drumHitsUnmapped == 4,
          "all four hits are reported unmapped (" +
              std::to_string(melodic.report.drumHitsUnmapped) + ")");
    Check(countOpcode(melodic.sequence, 0xEC) == 0,
          "no drum-mode event is left behind even when nothing could be mapped");
    Check(diagnosticsName(melodic.report, "drum mapping:") &&
              diagnosticsName(melodic.report, "classifies as a drum"),
          "the report explains WHY nothing mapped");
  }

  std::printf("== 8. The bail-outs: non-SNES target, and same-game FF6 ==\n");
  {
    TargetBakeResult psx = bakeForTargetDriver(model, bank, "ff7", "ff7");
    Check(!psx.report.baked, "a PlayStation target is not baked (baked=false)");
    Check(!psx.report.diagnostics.empty(), "the PlayStation bail-out is named");
    Check(sameSequenceEvents(psx.sequence, model), "the bail-out returns the model unchanged");

    TargetBakeResult same = bakeForTargetDriver(model, bank, "ff6", "ff6");
    Check(!same.report.baked, "an FF6 -> FF6 pair is not baked (the target is the model's own driver)");
    Check(!same.report.diagnostics.empty() && diagnosticsName(same.report, "own driver"),
          "the same-game bail-out is named");
    Check(sameSequenceEvents(same.sequence, model), "the same-game bail-out returns the model unchanged");
  }

  std::printf("target_bake_ff6: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}


