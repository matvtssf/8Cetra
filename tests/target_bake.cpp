// Akao Sequencer — the TARGET-DRIVER BAKE: the shared rule checks and the FF4 cases.
//
// WHAT THIS PROVES. The user's 2026-10-18 report (quoted in `target_bake.h`) says a selected output driver
// must CHANGE HOW THE MODEL IS PLAYED: "if I am importing FF6 music, and choosing the FF4 driver, I am
// expecting: the drums to be baked as sequences; all samples that have ADSRs typically applied to them
// converted to GAIN envelope, and for the ADSR to be used as release like FF4 does it; no legato or
// slurring, but slurs being converted to pitch shifts and legatos to be ignored; if there's tremolo and
// that's not supported by the driver, those baked as volume commands". So this file builds ONE synthetic
// FF7-shaped model carrying exactly those classes, bakes it for `ff4`, and asserts the CONTRACT rather than
// the implementation:
//
//   * every rule is APPLIED and COUNTED (the report's per-class fields are non-zero);
//   * the baked sequence no longer contains a class the FF4 driver cannot express (no SlurOn/Off, no
//     LegatoOn/Off, no Tremolo/TremoloDepth/TremoloOff, no DrumOn/Off, no per-note ADSR field command),
//     and it DOES contain the target's replacements (PitchSlide 0xA4 events, Expression 0xA8 volume events,
//     ProgramChange+Note pairs for drum hits, and only the RELEASE event kept);
//   * the drum bake re-selects the track's melodic program after the kit (the regression ff5-encoder
//     caught: otherwise a later melodic note plays the last percussion instrument);
//   * the RETURNED BANK has the FF4 GAIN envelopes (the input bank is untouched - `const`-safe and asserted
//     field-by-field, and the returned bank is a different object when something changed);
//   * the INPUT SEQUENCE is unchanged (the bake is a copy) and the bake is DETERMINISTIC (two bakes agree
//     event-for-event);
//   * a non-SNES target and an unknown target return `baked=false` with the model unchanged, and a song
//     whose own driver is the target is native (no bake).
//
// WHAT A DELIBERATELY BROKEN BUILD DOES TO THIS TEST, per rule (also recorded in the round report):
//   * slur helper removed   -> the "no 0xCC/0xCD left" and "a 0xA4 pitch slide exists" checks fail;
//   * legato helper removed -> the "no 0xD0/0xD1 left" check fails and legatoDropped is 0;
//   * tremolo bake removed  -> tremoloBakedToVolume is 0 and no 0xA8 event appears in the 0xB8 span;
//   * drum bake removed     -> drumHitsBaked is 0 and 0xEC/0xED survive;
//   * ADSR fold removed     -> adsrEventsBaked is 0, the field commands survive, adsrReleaseKept is 0;
//   * bank envelope rewrite removed -> the returned bank's fields equal the input bank's and the
//     "GAIN envelope approximated" diagnostic is absent;
//   * program restore removed -> the note after the drum region is preceded by the last percussion program
//     instead of the melodic program, and the explicit check fails.
//
// FIXTURE-FREE: a synthetic bank and model, so this runs everywhere. (The target ctest target still carries
// SKIP_RETURN_CODE 3 per the round's convention for rule tests; it never returns it.)
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/target_bake.h"
#include "test_harness.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace akao = akseq::codec::akao;
using akseq::play::AkaoArticulation;
using akseq::play::AkaoBank;
using akseq::play::TargetBakeReport;
using akseq::play::TargetBakeResult;

// --- builders -----------------------------------------------------------------------------------------
int lengthIndexFor(int ticks) {
  const std::span<const std::uint16_t> table = akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
  }
  return -1;
}

akao::Event makeControl(std::uint8_t opcode, std::int32_t tick,
                        std::initializer_list<std::uint8_t> raw) {
  akao::Event event;
  event.opcode = opcode;
  event.category = akao::Category::Control;
  event.mnemonic = "Control";
  event.tick = tick;
  event.operandBytes = static_cast<std::uint8_t>(raw.size());
  std::size_t index = 0;
  for (const std::uint8_t byte : raw) {
    if (index < event.raw.size()) event.raw[index] = byte;
    ++index;
  }
  return event;
}

akao::Event makeNote(std::int32_t tick, int key, int deltaTime) {
  const int index = lengthIndexFor(deltaTime);
  akao::Event event;
  event.opcode = static_cast<std::uint8_t>((key % 12) * 11 + (index < 0 ? 0 : index));
  event.category = akao::Category::Note;
  event.mnemonic = "Note";
  event.tick = tick;
  event.deltaTime = static_cast<std::uint8_t>(deltaTime);
  event.duration = static_cast<std::uint8_t>(std::max(deltaTime - 2, 0));
  event.key = key;
  return event;
}

akao::Event makeEnd(std::int32_t tick) {
  akao::Event event;
  event.opcode = 0xA0;
  event.category = akao::Category::End;
  event.mnemonic = "End";
  event.tick = tick;
  return event;
}

void add(akao::Track& track, akao::Event event) { track.events.push_back(std::move(event)); }

// THE SYNTHETIC SONG carries every class the FF4 bake must rewrite, on two tracks:
//   track 0: a flute program; one ADSR release (kept) plus attack/decay/sustain field overrides (folded);
//            a slur span (two retunes); a legato pair; a tremolo span;
//   track 1: a melodic program, a drum region of three hits (two mapped, one with no target row), then a
//            pitched note that ends the unclosed region (the program-restore regression).
akao::Sequence makeSyntheticSong() {
  akao::Sequence sequence;
  sequence.ppqn = 48;
  sequence.tracks.resize(2);
  akao::Track& melodic = sequence.tracks[0];
  // 120 BPM: the FF7 player's period law, so the tremolo rate converts through the same ticks-per-second.
  const int period = 25800;
  add(melodic, makeControl(0xE8, 0, {static_cast<std::uint8_t>(period & 0xFF),
                                      static_cast<std::uint8_t>((period >> 8) & 0xFF)}));
  add(melodic, makeControl(0xA1, 0, {0}));  // flute (bank program 0)
  add(melodic, makeNote(0, 60, 48));
  add(melodic, makeControl(0xAD, 0, {0x10}));  // attack rate: folded to FF4's instant attack
  add(melodic, makeControl(0xAE, 0, {0x08}));  // decay field: folded into the GAIN rate
  add(melodic, makeControl(0xAF, 0, {0x0F}));  // sustain level 100%
  add(melodic, makeControl(0xB1, 0, {0x60}));  // sustain rate: the GAIN rate's PSX expression
  add(melodic, makeControl(0xB2, 0, {0x0E}));  // release: KEPT (FF4's $DD GainRelease)
  // The slur span: the first note attacks, the second and third are retunes (no new attack).
  add(melodic, makeControl(0xCC, 48, {}));
  add(melodic, makeNote(48, 62, 48));
  add(melodic, makeNote(96, 64, 48));
  add(melodic, makeControl(0xCD, 144, {}));
  // Legato: dropped, the note itself kept.
  add(melodic, makeControl(0xD0, 144, {}));
  add(melodic, makeNote(144, 65, 24));
  add(melodic, makeControl(0xD1, 168, {}));
  // Tremolo: an arm at 192 and an off at 288, with notes sounding across the span.
  add(melodic, makeControl(0xB8, 192, {0x00, 0x02, 0x00}));  // delay, rate code, shape
  add(melodic, makeControl(0xB9, 192, {0x40}));              // depth 64
  add(melodic, makeNote(192, 67, 48));
  add(melodic, makeNote(240, 69, 48));
  add(melodic, makeControl(0xBA, 288, {}));
  add(melodic, makeEnd(288));

  akao::Track& drums = sequence.tracks[1];
  add(drums, makeControl(0xA1, 0, {0}));  // the melodic program the kit must be restored TO
  add(drums, makeControl(0xEC, 0, {0x00, 0x00}));
  add(drums, makeNote(0, 24, 24));   // kit record 0 -> first percussion row (kick)
  add(drums, makeNote(24, 25, 24));  // kit record 1 -> second percussion row (snare)
  add(drums, makeNote(48, 30, 24));  // kit record 6: no target row -> unmapped, dropped
  add(drums, makeNote(72, 40, 24));  // a PITCHED note: the region was never closed -> restore + keep
  add(drums, makeEnd(96));
  sequence.noteCount = 8;
  return sequence;
}

// The target bank: one melodic row and six percussion rows (the names the config classifier knows as
// drums), with FF4-style envelopes; the program map is what a real target bank carries.
std::shared_ptr<AkaoBank> makeTargetBank() {
  auto bank = std::make_shared<AkaoBank>();
  bank->samples = {0x00, 0x00, 0x00, 0x00};  // a bank is "not empty" only with samples, docs AkaoBank
  bank->sampleSize = 4;
  const std::vector<std::string> names = {"flute", "kick", "snare", "hihat", "crash", "tom", "maracas"};
  for (std::size_t index = 0; index < names.size(); ++index) {
    AkaoArticulation articulation;
    articulation.spuStart = static_cast<std::uint32_t>(index * 16u);
    articulation.spuLoop = articulation.spuStart;
    articulation.unityKey = index == 0 ? 72 : 60;
    // The SOURCE envelope: a decaying flute for row 0, FF4's neutral hold for the percussion rows. The bake
    // is expected to rewrite row 0 into the FF4 GAIN shape and to leave the already-FF4 rows alone.
    const std::array<std::uint8_t, 8> fields = index == 0
        ? std::array<std::uint8_t, 8>{0x03, 0x09, 0x0F, 0x50, 0x08, 0x01, 0x06, 0x04}
        : akseq::play::ff4AdsrFields();
    articulation.adsrFields = fields;
    articulation.adsr = akseq::play::adsrFromFields(fields.data());
    bank->articulations.push_back(articulation);
    bank->articulationNames.push_back(names[index]);
  }
  // Program 0 = flute, programs 1..6 = the percussion rows in articulation order. (A real FF4 bank keys
  // its map by sample id; the bake only requires that SOME program selects each row.)
  bank->programMap.assign(8, -1);
  for (int program = 0; program < 7; ++program) {
    bank->programMap[static_cast<std::size_t>(program)] = program;
  }
  return bank;
}

// --- helpers ------------------------------------------------------------------------------------------
std::vector<const akao::Event*> eventsWithOpcode(const akao::Sequence& sequence, std::uint8_t opcode) {
  std::vector<const akao::Event*> found;
  for (const akao::Track& track : sequence.tracks) {
    for (const akao::Event& event : track.events) {
      if (event.opcode == opcode) found.push_back(&event);
    }
  }
  return found;
}

int countDiagonsticLines(const TargetBakeReport& report, const std::string& needle) {
  int count = 0;
  for (const std::string& line : report.diagnostics) {
    if (line.find(needle) != std::string::npos) ++count;
  }
  return count;
}

// Does the track contain an event sequence `program change to p` immediately before the next Note, and is
// that Note at `key`? Used for the drum bake and the program restore.
bool hasProgramThenNote(const akao::Track& track, int program, int key, int tick) {
  for (std::size_t i = 0; i + 1u < track.events.size(); ++i) {
    if (track.events[i].opcode != 0xA1 || track.events[i].raw[0] != program) continue;
    if (track.events[i].tick != tick) continue;
    const akao::Event& next = track.events[i + 1u];
    if (next.category == akao::Category::Note && next.key == key && next.tick == tick) return true;
  }
  return false;
}

bool sequencesEqual(const akao::Sequence& a, const akao::Sequence& b) {
  if (a.tracks.size() != b.tracks.size()) return false;
  for (std::size_t t = 0; t < a.tracks.size(); ++t) {
    const akao::Track& left = a.tracks[t];
    const akao::Track& right = b.tracks[t];
    if (left.events.size() != right.events.size()) return false;
    for (std::size_t i = 0; i < left.events.size(); ++i) {
      const akao::Event& le = left.events[i];
      const akao::Event& re = right.events[i];
      if (le.opcode != re.opcode || le.tick != re.tick || le.deltaTime != re.deltaTime ||
          le.key != re.key || le.operandBytes != re.operandBytes || le.raw != re.raw) {
        return false;
      }
    }
  }
  return true;
}

bool banksEqual(const AkaoBank& a, const AkaoBank& b) {
  if (a.articulations.size() != b.articulations.size()) return false;
  for (std::size_t i = 0; i < a.articulations.size(); ++i) {
    if (a.articulations[i].adsrFields != b.articulations[i].adsrFields) return false;
    if (a.articulations[i].spuStart != b.articulations[i].spuStart) return false;
    if (a.articulations[i].unityKey != b.articulations[i].unityKey) return false;
  }
  return true;
}

// =====================================================================================================
// [1] THE FF4 BAKE: every rule applied, counted, and visible in the baked model
// =====================================================================================================
void testFf4Bake() {
  std::printf("\n[1] FF4 target bake: the user's report rules, one by one\n");
  const akao::Sequence original = makeSyntheticSong();
  const akao::Sequence inputCopy = original;
  std::shared_ptr<AkaoBank> bank = makeTargetBank();
  const std::array<std::uint8_t, 8> inputFluteFields = bank->articulations[0].adsrFields;
  const std::shared_ptr<const AkaoBank> inputBankAlias = bank;

  const TargetBakeResult result =
      akseq::play::bakeForTargetDriver(original, bank, "ff4", "ff6");
  std::printf("  baked=%d target='%s' diagnostics=%zu\n", result.report.baked ? 1 : 0,
              result.report.targetDriverId.c_str(), result.report.diagnostics.size());
  for (const std::string& line : result.report.diagnostics) {
    std::printf("    %s\n", line.c_str());
  }

  AKSEQ_CHECK(result.report.baked);
  AKSEQ_CHECK(result.report.targetDriverId == "ff4");
  AKSEQ_CHECK(!result.report.diagnostics.empty());

  // ---- 1a. THE COUNTS -------------------------------------------------------------------------------
  AKSEQ_CHECK(result.report.slursToPitchShift >= 1);
  AKSEQ_CHECK(result.report.legatoDropped >= 1);
  AKSEQ_CHECK(result.report.tremoloBakedToVolume >= 1);
  AKSEQ_CHECK_EQ(result.report.drumHitsBaked, 2);
  AKSEQ_CHECK_EQ(result.report.drumHitsUnmapped, 1);
  AKSEQ_CHECK(result.report.adsrEventsBaked >= 4);   // attack + decay + sustain level + sustain rate
  AKSEQ_CHECK_EQ(result.report.adsrReleaseKept, 1);  // the only envelope override FF4 permits
  AKSEQ_CHECK(result.report.droppedEvents >= 1);     // the unmapped drum hit

  // ---- 1b. THE CLASSES FF4 CANNOT EXPRESS ARE GONE --------------------------------------------------
  const auto gone = [&result](std::uint8_t opcode, const char* name) {
    const bool absent = eventsWithOpcode(result.sequence, opcode).empty();
    if (!absent) std::printf("    FAIL: %s (0x%02X) survived the FF4 bake\n", name,
                             static_cast<unsigned>(opcode));
    AKSEQ_CHECK(absent);
  };
  gone(0xCC, "SlurOn");
  gone(0xCD, "SlurOff");
  gone(0xD0, "LegatoOn");
  gone(0xD1, "LegatoOff");
  gone(0xB8, "Tremolo");
  gone(0xB9, "TremoloDepth");
  gone(0xBA, "TremoloOff");
  gone(0xEC, "DrumOn");
  gone(0xED, "DrumOff");
  gone(0xAD, "AdsrAttackRate");
  gone(0xAE, "AdsrDecayRate");
  gone(0xAF, "AdsrSustainLevel");
  gone(0xB1, "AdsrSustainRate");
  // ... and the RELEASE stays (it is FF4's $DD GainRelease).
  AKSEQ_CHECK_EQ(eventsWithOpcode(result.sequence, 0xB2).size(), std::size_t{1});

  // ---- 1c. THE TARGET'S REPLACEMENTS ARE THERE ------------------------------------------------------
  const std::vector<const akao::Event*> slides = eventsWithOpcode(result.sequence, 0xA4);
  AKSEQ_CHECK(slides.size() >= 1);
  if (!slides.empty()) {
    std::printf("  slur -> %zu PitchSlide event(s); first semitones %d over %d tick(s)\n", slides.size(),
                slides.front()->signedOperand, static_cast<int>(slides.front()->raw[0]));
    AKSEQ_CHECK(slides.front()->raw[0] >= 1);  // a ramp length, not a whole-note glissando
  }
  const std::vector<const akao::Event*> volumes = eventsWithOpcode(result.sequence, 0xA8);
  int tremoloVolumes = 0;
  for (const akao::Event* event : volumes) {
    if (event->tick >= 192 && event->tick < 288) ++tremoloVolumes;
  }
  AKSEQ_CHECK(tremoloVolumes >= 2);
  std::printf("  tremolo -> %d Expression volume event(s) inside the 0xB8..0xBA span\n", tremoloVolumes);

  // ---- 1d. DRUMS: program+note pairs, and the KIT IS LEFT AGAIN -------------------------------------
  AKSEQ_CHECK_EQ(result.sequence.tracks.size(), original.tracks.size());
  const akao::Track& drumTrack = result.sequence.tracks[1];
  // Record 0 -> "kick" row: program 1, unity key 60. Record 1 -> "snare": program 2, key 60.
  AKSEQ_CHECK(hasProgramThenNote(drumTrack, 1, 60, 0));
  AKSEQ_CHECK(hasProgramThenNote(drumTrack, 2, 60, 24));
  // The pitched note after the unclosed region is kept, and the MELODIC program (0) is re-selected before
  // it - not the last percussion program.
  AKSEQ_CHECK(hasProgramThenNote(drumTrack, 0, 40, 72));
  const auto program0 = eventsWithOpcode(result.sequence, 0xA1);
  AKSEQ_CHECK(std::count_if(program0.begin(), program0.end(), [](const akao::Event* event) {
                return event->tick == 72 && event->raw[0] == 0;
              }) >= 1);

  // ---- 1e. THE RETURNED BANK: FF4 GAIN ENVELOPES, INPUT BANK UNTOUCHED -------------------------------
  AKSEQ_CHECK(result.bank != nullptr);
  if (result.bank != nullptr) {
    const std::array<std::uint8_t, 8> after = result.bank->articulations[0].adsrFields;
    std::printf("  flute envelope: source %s -> FF4 GAIN approx %s\n",
                "03 09 0F 50 08 01 06 04",
                (std::to_string(after[0]) + " " + std::to_string(after[1]) + " " +
                 std::to_string(after[2]) + " " + std::to_string(after[3]) + " " +
                 std::to_string(after[4]) + " " + std::to_string(after[5]) + " " +
                 std::to_string(after[6]) + " " + std::to_string(after[7]))
                    .c_str());
    // The bake always writes FF4's instant attack and its quick-cut release; the sustain rate is the GAIN
    // rate's own expression. The source's decay/sustain fields cannot survive as fields.
    AKSEQ_CHECK_EQ(after[0], std::uint8_t{0x00});
    AKSEQ_CHECK_EQ(after[4], std::uint8_t{0x04});
    AKSEQ_CHECK(after != inputFluteFields);
    // The reference to the INPUT bank stayed the same and its fields were never touched.
    AKSEQ_CHECK(bank == inputBankAlias);
    AKSEQ_CHECK(bank->articulations[0].adsrFields == inputFluteFields);
    // The percussion rows were already FF4's hold shape, so they are left alone.
    AKSEQ_CHECK(banksEqual(*bank, *makeTargetBank()));
    // One diagnostic per approximated instrument, as the contract asks.
    AKSEQ_CHECK(countDiagonsticLines(result.report, "GAIN envelope approximated as ADSR") >= 1);
  }

  // ---- 1f. THE INPUT SEQUENCE IS UNCHANGED, AND THE BAKE IS DETERMINISTIC ---------------------------
  AKSEQ_CHECK(sequencesEqual(original, inputCopy));
  const std::shared_ptr<const AkaoBank> secondBank = makeTargetBank();
  const TargetBakeResult second = akseq::play::bakeForTargetDriver(inputCopy, secondBank, "ff4", "ff6");
  AKSEQ_CHECK(second.report.baked);
  std::printf("  determinism: sequence %s, bank %s, counts %s\n",
              sequencesEqual(result.sequence, second.sequence) ? "equal" : "DIFFERENT",
              result.bank != nullptr && second.bank != nullptr
                  ? (banksEqual(*result.bank, *second.bank) ? "equal" : "DIFFERENT")
                  : "(null)",
              result.report.slursToPitchShift == second.report.slursToPitchShift &&
                      result.report.drumHitsBaked == second.report.drumHitsBaked &&
                      result.report.adsrEventsBaked == second.report.adsrEventsBaked
                  ? "equal"
                  : "DIFFERENT");
  AKSEQ_CHECK(sequencesEqual(result.sequence, second.sequence));
  AKSEQ_CHECK(result.bank != nullptr && second.bank != nullptr && banksEqual(*result.bank, *second.bank));
  AKSEQ_CHECK_EQ(result.report.slursToPitchShift, second.report.slursToPitchShift);
  AKSEQ_CHECK_EQ(result.report.drumHitsBaked, second.report.drumHitsBaked);
  AKSEQ_CHECK_EQ(result.report.adsrEventsBaked, second.report.adsrEventsBaked);
}

// =====================================================================================================
// [2] THE DISPATCH CONTRACT: native songs, non-SNES targets, unknown ids, and no bank
// =====================================================================================================
void testDispatchContract() {
  std::printf("\n[2] dispatch: native, non-SNES, unknown, and the no-bank path\n");
  const akao::Sequence original = makeSyntheticSong();
  const akao::Sequence inputCopy = original;
  std::shared_ptr<AkaoBank> bank = makeTargetBank();

  // A song whose own driver is the target is native: baked=false, the model unchanged.
  const TargetBakeResult native = akseq::play::bakeForTargetDriver(original, bank, "ff4", "ff4");
  AKSEQ_CHECK(!native.report.baked);
  AKSEQ_CHECK(!native.report.diagnostics.empty());
  AKSEQ_CHECK(sequencesEqual(native.sequence, inputCopy));

  // A PlayStation target needs no SNES bake; it is reported, not applied.
  const TargetBakeResult psx = akseq::play::bakeForTargetDriver(original, bank, "ff7", "ff6");
  AKSEQ_CHECK(!psx.report.baked);
  AKSEQ_CHECK(!psx.report.diagnostics.empty());
  AKSEQ_CHECK(sequencesEqual(psx.sequence, inputCopy));
  std::printf("  ff7 target: %s\n", psx.report.diagnostics.front().c_str());

  // An unknown driver id is named, not guessed at.
  const TargetBakeResult unknown = akseq::play::bakeForTargetDriver(original, bank, "no-such-driver", "ff6");
  AKSEQ_CHECK(!unknown.report.baked);
  AKSEQ_CHECK(!unknown.report.diagnostics.empty());

  // No bank: the sequence-side rules still apply, and the envelope/drum parts are reported incomplete
  // rather than pretended (target_bake.h says the bake reports that).
  const TargetBakeResult noBank =
      akseq::play::bakeForTargetDriver(original, nullptr, "ff4", "ff6");
  AKSEQ_CHECK(noBank.report.baked);
  AKSEQ_CHECK(noBank.bank == nullptr);
  bool incompleteNamed = false;
  for (const std::string& line : noBank.report.diagnostics) {
    if (line.find("could not be completed") != std::string::npos) incompleteNamed = true;
  }
  AKSEQ_CHECK(incompleteNamed);
  // With no bank the drum hits cannot map, so every hit is dropped and counted (not silently kept).
  AKSEQ_CHECK_EQ(noBank.report.drumHitsUnmapped, 3);
  // ... and the pitch-shift/legato rules still ran.
  AKSEQ_CHECK(noBank.report.slursToPitchShift >= 1);
  AKSEQ_CHECK(noBank.report.legatoDropped >= 1);
}

// =====================================================================================================
// [4] THE V4 VARIANT TARGETS: `ct` (Chrono Trigger's rearranged V4-CT) and `rd` (Radical Dreamers'
//     V4-BSGAME) take the SAME V4 rule set as FF6, and the ONE public predicate answers for them.
// =====================================================================================================
//
// WHAT THIS PINS, and what a deliberately broken build does to it. On 2026-12-06 a Chrono Trigger
// conversion played the wrong samples: measured in the app on Xenogears `103 Bonds of Sea and Fire` under
// `--output-driver ct`, the session reported `target bake target=ct source=xgpsx baked=no` while the same
// song under `ff6` reported `baked=yes`. The dispatcher refused `ct` by name ("the 'ct' driver is not a
// Super Nintendo AKAO writer this bake owns"), so the FF7-shaped model -- whose `0xEC` drum kits index FF7
// kit records -- was played and exported against Chrono Trigger's own library rows.
//
//   * `ct` removed from the bake's target list  -> `baked` is false and the "not a Super Nintendo AKAO
//     writer" diagnostic appears: the first two checks fail;
//   * `ct` routed to a rule set that is not V4  -> the dropped-class counts stop matching FF6's;
//   * the public predicate left out of the header -> the file does not compile, which is the point of
//     having ONE list instead of the playback funnel's own `ff4 || ff5 || ff6` chain.
void testV4VariantTargets() {
  std::printf("\n[4] V4 variant targets: ct and rd take the V4 bake, and the shared predicate answers\n");

  // THE PREDICATE: the AKAO Super Famicom writers are in it; the non-AKAO SPC700 writers (whose documents
  // carry their own bytes and have no rule file here) and every PlayStation / tracker target are not.
  for (const char* id : {"ff4", "ff5", "ff6", "ct", "rd"}) {
    if (!akseq::play::isAkaoSnesBakeTarget(id)) {
      std::printf("    FAIL: isAkaoSnesBakeTarget(\"%s\") is false; this module owns a bake for it\n", id);
    }
    AKSEQ_CHECK(akseq::play::isAkaoSnesBakeTarget(id));
  }
  for (const char* id : {"ff7", "ff8", "ff9", "it", "n64", "gc", "actraiser", "actraiser2", "smw", "sd2",
                         "sd3", "smrpg", "lufia1", "lufia2", "no-such-driver", ""}) {
    if (akseq::play::isAkaoSnesBakeTarget(id)) {
      std::printf("    FAIL: isAkaoSnesBakeTarget(\"%s\") is true; this module owns no bake for it\n", id);
    }
    AKSEQ_CHECK(!akseq::play::isAkaoSnesBakeTarget(id));
  }

  // THE BAKE ITSELF, on the synthetic song, for a Chrono Trigger target from a foreign source.
  const akao::Sequence original = makeSyntheticSong();
  const akao::Sequence inputCopy = original;
  std::shared_ptr<AkaoBank> bank = makeTargetBank();
  const TargetBakeResult ct = akseq::play::bakeForTargetDriver(original, bank, "ct", "xgpsx");
  std::printf("  ct: baked=%d target='%s' dropped=%d legato=%d drums=%d/%d\n", ct.report.baked ? 1 : 0,
              ct.report.targetDriverId.c_str(), ct.report.droppedEvents, ct.report.legatoDropped,
              ct.report.drumHitsBaked, ct.report.drumHitsUnmapped);
  for (const std::string& line : ct.report.diagnostics) std::printf("    %s\n", line.c_str());

  AKSEQ_CHECK(ct.report.baked);
  AKSEQ_CHECK(ct.report.targetDriverId == "ct");
  AKSEQ_CHECK(!ct.report.diagnostics.empty());
  // The V4 rule set ran: legato dropped, the FF7 drum mode rewritten as program-change + note pairs on the
  // target bank's percussion rows, and the classes V4 cannot express removed.
  AKSEQ_CHECK(ct.report.legatoDropped >= 1);
  AKSEQ_CHECK_EQ(ct.report.drumHitsBaked, 2);
  AKSEQ_CHECK_EQ(ct.report.drumHitsUnmapped, 1);
  AKSEQ_CHECK(ct.report.droppedEvents >= 1);
  AKSEQ_CHECK(eventsWithOpcode(ct.sequence, 0xB2).empty());  // AdsrReleaseRate: V4 has no release operand
  AKSEQ_CHECK(eventsWithOpcode(ct.sequence, 0xD0).empty());
  AKSEQ_CHECK(eventsWithOpcode(ct.sequence, 0xD1).empty());
  AKSEQ_CHECK(eventsWithOpcode(ct.sequence, 0xEC).empty());
  AKSEQ_CHECK(eventsWithOpcode(ct.sequence, 0xED).empty());
  // ... and what V4 DOES carry is kept: the slur span and the tremolo span survive a ct bake.
  AKSEQ_CHECK(!eventsWithOpcode(ct.sequence, 0xCC).empty());
  AKSEQ_CHECK(!eventsWithOpcode(ct.sequence, 0xCD).empty());
  AKSEQ_CHECK(!eventsWithOpcode(ct.sequence, 0xB8).empty());
  // THE REPORT NAMES THIS DRIVER, not FF6, and it is not the old refusal.
  AKSEQ_CHECK(countDiagonsticLines(ct.report, "AKAO SNES V4-CT") >= 1);
  AKSEQ_CHECK_EQ(countDiagonsticLines(ct.report, "is not a Super Nintendo AKAO writer"), 0);
  // The input model is untouched (the bake is a copy).
  AKSEQ_CHECK(sequencesEqual(original, inputCopy));

  // THE SAME RULE SET AS FF6: identical counts and an identical baked model, so `ct` cannot drift into a
  // second rule set of its own.
  const TargetBakeResult ff6 =
      akseq::play::bakeForTargetDriver(original, makeTargetBank(), "ff6", "xgpsx");
  AKSEQ_CHECK(ff6.report.baked);
  AKSEQ_CHECK_EQ(ct.report.droppedEvents, ff6.report.droppedEvents);
  AKSEQ_CHECK_EQ(ct.report.legatoDropped, ff6.report.legatoDropped);
  AKSEQ_CHECK_EQ(ct.report.drumHitsBaked, ff6.report.drumHitsBaked);
  AKSEQ_CHECK(sequencesEqual(ct.sequence, ff6.sequence));

  // `rd` shares the rule set under its own label.
  const TargetBakeResult rd = akseq::play::bakeForTargetDriver(original, makeTargetBank(), "rd", "xgpsx");
  AKSEQ_CHECK(rd.report.baked);
  AKSEQ_CHECK(countDiagonsticLines(rd.report, "AKAO SNES V4-BSGAME") >= 1);

  // A CHRONO TRIGGER SONG ON A CHRONO TRIGGER TARGET IS NATIVE: no bake, the model unchanged.
  const TargetBakeResult native = akseq::play::bakeForTargetDriver(original, bank, "ct", "ct");
  AKSEQ_CHECK(!native.report.baked);
  AKSEQ_CHECK(sequencesEqual(native.sequence, inputCopy));
}

// =====================================================================================================
// [3] THE NAME CLASSIFIER THE DRUM RULE LEANS ON (fixture-free, and pinned so a rename cannot rot it)
// =====================================================================================================
void testPercussionClassification() {
  std::printf("\n[3] bank-name classification the drum bake uses\n");
  AKSEQ_CHECK(akseq::config::inferInstrumentKindFromName("kick", -1,
                                                         akseq::config::InstrumentKind::Melodic) ==
              akseq::config::InstrumentKind::Drum);
  AKSEQ_CHECK(akseq::config::inferInstrumentKindFromName("snare", -1,
                                                         akseq::config::InstrumentKind::Melodic) ==
              akseq::config::InstrumentKind::Drum);
  AKSEQ_CHECK(akseq::config::inferInstrumentKindFromName("crash", -1,
                                                         akseq::config::InstrumentKind::Melodic) ==
              akseq::config::InstrumentKind::Drum);
  AKSEQ_CHECK(akseq::config::inferInstrumentKindFromName("flute", -1,
                                                         akseq::config::InstrumentKind::Melodic) ==
              akseq::config::InstrumentKind::Melodic);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("target-driver bake: shared rules and FF4\n");
  testFf4Bake();
  testDispatchContract();
  testPercussionClassification();
  testV4VariantTargets();
  return akseq::chip::test::finish("target_bake");
}
