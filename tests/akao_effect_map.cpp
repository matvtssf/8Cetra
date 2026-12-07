// Akao Sequencer — the FF7-model -> FF8/FF9 EFFECT MAP, event class by event class (docs/83 Section 5).
//
// WHAT THIS PINS, AND WHY IT IS NOT A SONG EXPORT.
//
// The effect map is the single place where a converted song can silently lose music: an opcode that
// moves into the V3.x `0xFE` space, a tempo divisor that is rescaled, a tuning law that changes unit, an
// event with no V3.x representation at all. Exporting a song and listening would not tell the difference
// between "mapped correctly" and "mapped to something that happens to make a sound", so this test is
// table-driven: one track carries one event of EVERY class, and the assertions are on
//   * the reported counts (identity / relocated / converted / approximated / dropped),
//   * the target opcode and operands of each mapped event,
//   * the exact tempo rescale and the tuning-law conversion,
//   * the branch-destination semantics (identities, dropped-destination retargeting),
//   * and the names of every dropped class in the diagnostics.
//
// FIXTURE-FREE by design: the sequence and the bank are built inside the test, so it runs on any machine.
//
// Provenance: docs/83 Section 5 (the table), docs/77 Section 2 (the byte-level matrix), docs/64
// Section 4/6 (FF8's handlers, the tuning law), docs/71 Sections 3-4 (FF9's), docs/11 Section 11.18.3
// (the measured FF7 `0xD8` unit).
#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::EffectMapReport;
using akseq::codec::akao::Event;
using akseq::codec::akao::MappedSequence;
using akseq::codec::akao::mapEffects;
using akseq::codec::akao::rescaleTempoToFf7;
using akseq::codec::akao::rescaleTempoToV3;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::codec::akao::tuningToFf7;
using akseq::codec::akao::tuningToV3;
using akseq::config::AkaoVersion;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

Event makeEvent(std::uint8_t opcode, std::uint8_t operandBytes,
                std::initializer_list<std::uint8_t> operands, std::int32_t deltaTime = 0,
                std::uint32_t offset = 0) {
  Event event;
  event.opcode = opcode;
  event.operandBytes = operandBytes;
  std::size_t i = 0;
  for (const std::uint8_t byte : operands) {
    if (i < event.raw.size()) event.raw[i++] = byte;
  }
  event.deltaTime = deltaTime;
  event.offset = offset;
  event.category = Category::Control;
  event.mnemonic = "Test";
  return event;
}

Track makeTrack(std::vector<Event> events, std::uint32_t byteOffset = 0) {
  Track track;
  track.offset = byteOffset;
  track.events = std::move(events);
  return track;
}

Sequence makeSequence(std::vector<Track> tracks) {
  Sequence sequence;
  sequence.id = 7;
  sequence.reverbType = 4;
  sequence.ppqn = 48;
  sequence.driver = akseq::codec::akao::SourceDriver::Akao;
  sequence.tracks = std::move(tracks);
  return sequence;
}

const Event* findOpcode(const MappedSequence& mapped, std::uint8_t opcode, std::uint8_t sub = 0,
                        bool needSub = false) {
  for (const Track& track : mapped.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode != opcode) continue;
      if (needSub && event.raw[0] != sub) continue;
      return &event;
    }
  }
  return nullptr;
}

bool hasDiagnostic(const EffectMapReport& report, const std::string& needle) {
  for (const std::string& line : report.diagnostics) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

// One of every class, in one track. This is the table the assertions below are about.
Track everyClassTrack() {
  std::vector<Event> events;
  // notes / ties / rests: the same 11-entry table and the same bytes in V3.x (identity).
  events.push_back(makeEvent(0x00, 0, {}, 192));  // note, duration index 0
  events.push_back(makeEvent(0x84, 0, {}, 192));  // tie, duration index 0
  events.push_back(makeEvent(0x8F, 0, {}, 192));  // rest, duration index 0
  // the shared command block, identity.
  events.push_back(makeEvent(0xA1, 1, {0}));
  events.push_back(makeEvent(0xA2, 1, {96}));
  events.push_back(makeEvent(0xA3, 1, {127}));
  events.push_back(makeEvent(0xA4, 2, {4, 1}));
  events.push_back(makeEvent(0xA8, 1, {100}));
  events.push_back(makeEvent(0xAA, 1, {64}));
  events.push_back(makeEvent(0xB3, 0, {}));
  events.push_back(makeEvent(0xB4, 3, {0, 1, 0}));
  events.push_back(makeEvent(0xC0, 1, {0}));
  events.push_back(makeEvent(0xC8, 0, {}));
  events.push_back(makeEvent(0xC9, 1, {2}));
  events.push_back(makeEvent(0xCB, 0, {}));
  events.push_back(makeEvent(0xCC, 0, {}));
  // slur/legato OFF: identity, not a drop. Measured on the real V3_2 driver 2026-10-20 (docs/109): the
  // note boundary after CD writes KEYOFF+KEYON (a release and re-attack) while a CC slurred boundary only
  // writes PITCH (a retune). Dropping CD made a converted slur stick for the rest of the track.
  events.push_back(makeEvent(0xCD, 0, {}));
  // dropped: no representation in V3.x.
  events.push_back(makeEvent(0xD0, 0, {}));  // legato on (V3.x no-op)
  events.push_back(makeEvent(0xD1, 0, {}));  // legato off (V3.x no-op)
  // converted: the tuning law and the tempo divisor.
  events.push_back(makeEvent(0xD8, 1, {60}));
  events.push_back(makeEvent(0xD9, 1, {0xFF}));  // -1
  events.push_back(makeEvent(0xE8, 2, {0x44, 0x44}));
  events.push_back(makeEvent(0xE9, 3, {10, 0x44, 0x44}));
  // relocated into the FE space, operands carried.
  events.push_back(makeEvent(0xEA, 2, {0x12, 0x34}));
  events.push_back(makeEvent(0xEB, 3, {10, 0x12, 0x34}));
  // dropped: the V3.x drum kit is not written.
  events.push_back(makeEvent(0xEC, 2, {0x01, 0x00}));
  events.push_back(makeEvent(0xED, 0, {}));
  // relocated: branches.
  events.push_back(makeEvent(0xEE, 2, {0, 0}));
  events.push_back(makeEvent(0xEF, 3, {2, 0, 0}));
  events.push_back(makeEvent(0xF0, 3, {4, 0, 0}));
  events.push_back(makeEvent(0xF1, 3, {4, 0, 0}));
  events.push_back(makeEvent(0xF2, 1, {1}));
  // dropped: overlay / alternate voices.
  events.push_back(makeEvent(0xF4, 2, {1, 2}));
  events.push_back(makeEvent(0xF8, 1, {0x0B}));
  // relocated: time signature / measure.
  events.push_back(makeEvent(0xFD, 2, {4, 4}));
  events.push_back(makeEvent(0xFE, 2, {0x00, 0x10}));
  events.push_back(makeEvent(0xA0, 0, {}));
  return makeTrack(std::move(events));
}

void testTempoLaws() {
  std::printf("[1] tempo rescale: exact integer ratio, within one LSB of the double shim\n");
  const std::uint16_t values[] = {0, 1, 2, 0x0100, 0x3333, 0x4444, 0x4CCD, 0x5DDE, 0x6666, 0x7FFF,
                                  0xABCD, 0xFFFF};
  for (const std::uint16_t ff7 : values) {
    const std::uint16_t v3 = rescaleTempoToV3(ff7);
    // The exact integer conversion is the reference; the double shim is what the importers use, and the
    // assertion is that the integer path agrees with it to within one LSB (clamped at the u16 range).
    const long shimRaw =
        ff7 == 0 ? 0 : std::lround(static_cast<double>(ff7) * 218.453333 / 214.998204);
    const long shim = std::clamp<long>(shimRaw, 0, 65535);
    check(std::abs(static_cast<long>(v3) - shim) <= 1,
          "rescaleTempoToV3(" + std::to_string(ff7) + ") = " + std::to_string(v3) + " vs shim " +
              std::to_string(shim));
    // The round trip back must land within one LSB of the exact double inverse; for an unclamped pair
    // that is the original value, and for a clamped one it is the inverse of what was actually written.
    const long backShim =
        v3 == 0 ? 0 : std::lround(static_cast<double>(v3) * 214.998204 / 218.453333);
    const std::uint16_t back = rescaleTempoToFf7(v3);
    check(std::abs(static_cast<long>(back) - std::clamp<long>(backShim, 0, 65535)) <= 1,
          "tempo round trip " + std::to_string(ff7) + " -> " + std::to_string(v3) + " -> " +
              std::to_string(back) + " vs " + std::to_string(backShim));
    if (shimRaw == shim) {
      check(ff7 == 0 ? back == 0 : std::abs(static_cast<int>(back) - static_cast<int>(ff7)) <= 1,
            "an unclamped tempo round trips to its original: " + std::to_string(ff7) + " -> " +
                std::to_string(back));
    }
  }
  // The measured corpus anchors (docs/70 Section 4 / docs/77): 120 BPM is 0x6666 in FF9's law and
  // 0x654C-ish in FF7's, so the rescale must move 0x6666 DOWN and 0x3333 (60 BPM) UP.
  check(rescaleTempoToV3(0x4444) > 0x4444, "80 BPM rescales upward (V3 divisor is larger)");
  check(rescaleTempoToFf7(0x4444) < 0x4444, "the inverse rescales downward");
}

void testTuningLaws() {
  std::printf("[2] tuning law: FF7 octave exponent <-> V3 signed pitch multiplier\n");
  check(tuningToV3(0) == 0, "zero tuning stays zero");
  check(tuningToFf7(0) == 0, "zero tuning stays zero (inverse)");
  // The measured anchor: a D8 of 60 is 2^(60/128) = 1.383 = +5.625 semitones (docs/11 11.18.3).
  const std::uint8_t v3Of60 = tuningToV3(60);
  const int expected = static_cast<int>(std::lround(128.0 * (std::pow(2.0, 60.0 / 128.0) - 1.0)));
  check(static_cast<int>(v3Of60) == expected,
        "D8 60 -> V3 unit " + std::to_string(v3Of60) + " (expected " + std::to_string(expected) + ")");
  const std::uint8_t ff7Of60 = tuningToFf7(v3Of60);
  check(std::abs(static_cast<int>(ff7Of60) - 60) <= 1,
        "D8 60 round trips within one unit (" + std::to_string(ff7Of60) + ")");
  for (int raw = -128; raw <= 127; raw += 17) {
    const auto byte = static_cast<std::uint8_t>(static_cast<std::int8_t>(raw));
    const std::uint8_t mapped = tuningToV3(byte);
    const int mappedSigned = static_cast<int>(static_cast<std::int8_t>(mapped));
    const bool sameDirection = (raw == 0) || ((raw > 0) && (mappedSigned > 0)) ||
                               ((raw < 0) && (mappedSigned < 0));
    check(sameDirection,
          "the tuning conversion preserves the direction for raw " + std::to_string(raw));
    const int back = static_cast<int>(static_cast<std::int8_t>(tuningToFf7(mapped)));
    check(std::abs(back - raw) <= 2,
          "tuning unit round trip raw=" + std::to_string(raw) + " -> " + std::to_string(mappedSigned) +
              " -> " + std::to_string(back));
  }
}

void testEveryClass(bool v3_2) {
  std::printf("[3] every event class%s: counts, target opcodes, diagnostics\n",
              v3_2 ? " (V3_2)" : " (V3_1)");
  std::vector<Track> tracks;
  tracks.push_back(everyClassTrack());
  std::vector<Event> explicitEvents;
  // A note and a tie whose written duration is not in the 11-entry table: V3.x has explicit-length
  // forms (0xF0..0xFB / 0xFC / 0xFD) for exactly this, and the map must use them (converted).
  explicitEvents.push_back(makeEvent(0x00, 0, {}, 100));
  explicitEvents.push_back(makeEvent(0x84, 0, {}, 50));
  // Over the explicit byte's 256 ticks: V3.x expresses this as a chain of explicit-length rest bytes
  // (docs/71 Section 2), so the map EXPANDS it instead of dropping it.
  explicitEvents.push_back(makeEvent(0x8F, 0, {}, 300));
  explicitEvents.push_back(makeEvent(0xA0, 0, {}));
  tracks.push_back(makeTrack(std::move(explicitEvents)));
  const Sequence source = makeSequence(std::move(tracks));

  const AkaoVersion target = v3_2 ? AkaoVersion::V3_2 : AkaoVersion::V3_1;
  const MappedSequence mapped = mapEffects(source, target, nullptr);

  // 19 identity = 18 in track 1 (3 notes/ties/rests, 13 shared commands, CC and CD, the terminator) +
  // track 2's terminator; 9 relocated; 7 converted (4 laws + 2 explicit-length + the expanded long rest);
  // 6 dropped; 0 approximated.
  check(mapped.report.identity == 19,
        "identity count " + std::to_string(mapped.report.identity) + " (expected 19)");
  check(mapped.report.relocated == 9,
        "relocated count " + std::to_string(mapped.report.relocated) + " (expected 9)");
  check(mapped.report.converted == 7,
        "converted count " + std::to_string(mapped.report.converted) + " (expected 7)");
  check(mapped.report.approximated == 0,
        "approximated count " + std::to_string(mapped.report.approximated) + " (expected 0)");
  check(mapped.report.dropped == 6,
        "dropped count " + std::to_string(mapped.report.dropped) + " (expected 6)");
  check(mapped.sequence.tracks.size() == 2, "two mapped tracks");
  check(mapped.sequence.trackBits == 3, "track mask is 0b11");
  std::size_t mappedEvents = 0;
  for (const Track& track : mapped.sequence.tracks) mappedEvents += track.events.size();
  // 35 before CD became identity (the 300-tick rest is two 0xFD chunks instead of a dropped event);
  // CD is now a survivor too, so 36.
  check(mappedEvents == 36,
        "mapped event count " + std::to_string(mappedEvents) + " (expected 36 surviving events)");

  // Each FE command carries the shape the encoder documents.
  const Event* tempo = findOpcode(mapped, 0xFE, 0x00, true);
  check(tempo != nullptr, "E8 became FE 00");
  if (tempo != nullptr) {
    check(tempo->operandBytes == 3, "FE 00 carries the sub-opcode and a u16 period");
    const std::uint16_t period = static_cast<std::uint16_t>(tempo->raw[1] | (tempo->raw[2] << 8));
    check(period == rescaleTempoToV3(0x4444),
          "FE 00 period is the exact rescaled value " + std::to_string(period));
  }
  const Event* reverb = findOpcode(mapped, 0xFE, 0x02, true);
  check(reverb != nullptr && reverb->raw[1] == 0x12 && reverb->raw[2] == 0x34,
        "EA became FE 02 with the same u16 depth");
  const Event* jump = findOpcode(mapped, 0xFE, 0x06, true);
  check(jump != nullptr && jump->operandBytes == 3, "EE became FE 06");
  const Event* condJump = findOpcode(mapped, 0xFE, 0x07, true);
  check(condJump != nullptr && condJump->raw[1] == 2, "EF became FE 07 carrying the condition byte");
  const Event* loopBranch = findOpcode(mapped, 0xFE, 0x08, true);
  check(loopBranch != nullptr && loopBranch->raw[1] == 4, "F0 became FE 08 carrying the count byte");
  const Event* noAttack = findOpcode(mapped, 0xFE, 0x0A, true);
  check(noAttack != nullptr && noAttack->raw[1] == 1, "F2 became FE 0A carrying the art id");
  const Event* timeSignature = findOpcode(mapped, 0xFE, 0x15, true);
  check(timeSignature != nullptr && timeSignature->raw[1] == 4 && timeSignature->raw[2] == 4,
        "FD became FE 15 with the two signed/unsigned operands carried");
  const Event* measure = findOpcode(mapped, 0xFE, 0x16, true);
  check(measure != nullptr && measure->raw[1] == 0x00 && measure->raw[2] == 0x10,
        "FE (measure) became FE 16 with the u16 carried");

  // The tuning byte was rescaled, not copied.
  const Event* tuning = findOpcode(mapped, 0xD8);
  check(tuning != nullptr && tuning->raw[0] == tuningToV3(60), "D8 tuning rescaled by the law");
  const Event* slurOff = findOpcode(mapped, 0xCD);
  check(slurOff != nullptr && slurOff->operandBytes == 0 && slurOff->category == Category::Control,
        "0xCD slur off is written as identity (measured to end the slur on V3_2, docs/109)");
  check(findOpcode(mapped, 0xD0) == nullptr && findOpcode(mapped, 0xD1) == nullptr,
        "0xD0/0xD1 are not written");
  check(findOpcode(mapped, 0xEC) == nullptr && findOpcode(mapped, 0xED) == nullptr,
        "0xEC/0xED drum mode is not written");
  check(findOpcode(mapped, 0xF4) == nullptr && findOpcode(mapped, 0xF8) == nullptr,
        "overlay/alternate voices are not written");

  // Explicit-length forms: the note is 0xF0 + pitch class with the tick byte; the tie is 0xFC.
  const Event* explicitNote = findOpcode(mapped, 0xF0);
  check(explicitNote != nullptr && explicitNote->raw[0] == 100,
        "note with a 100-tick written duration became F0 64");
  const Event* explicitTie = findOpcode(mapped, 0xFC);
  check(explicitTie != nullptr && explicitTie->raw[0] == 50,
        "tie with a 50-tick written duration became FC 32");

  // THE LONG REST IS EXPANDED INTO A REST CHAIN, NOT DROPPED: 300 ticks = a 256-tick chunk (byte 0)
  // plus a 44-tick remainder, each carrying its own tick so a re-import folds them into one 300-tick
  // rest (docs/71 Section 2's explicit-length family).
  std::vector<const Event*> longRests;
  for (const Event& event : mapped.sequence.tracks[1].events) {
    if (event.opcode == 0xFD) longRests.push_back(&event);
  }
  check(longRests.size() == 2, "a 300-tick rest becomes two explicit-length rest chunks");
  if (longRests.size() == 2) {
    check(longRests[0]->raw[0] == 0, "the first rest chunk carries the 256-tick byte (0)");
    check(longRests[1]->raw[0] == 44, "the second rest chunk carries the 44-tick remainder");
    check(longRests[0]->tick == 0 && longRests[1]->tick == 256,
          "the rest chunks carry their own tick (the chain costs no clock drift)");
  }

  // Every dropped class is named, with its count, in the diagnostics.
  check(hasDiagnostic(mapped.report, "dropped 2 x 0xD0/0xD1 full-length-note mode"),
        "0xD0/0xD1 named and counted (the class groups both bytes)");
  check(hasDiagnostic(mapped.report, "dropped 2 x 0xEC/0xED drum mode"), "drum mode named and counted");
  check(hasDiagnostic(mapped.report, "dropped 1 x 0xF4..0xF7 overlay voice"), "overlay named");
  check(hasDiagnostic(mapped.report, "dropped 1 x 0xF8/0xF9 alternate voice"), "alternate named");
  check(hasDiagnostic(mapped.report, "expanded 0 long note(s), 0 long tie(s) and 1 long rest(s)"),
        "the long-rest expansion is reported (not dropped)");
  check(!hasDiagnostic(mapped.report, "over 256 ticks"),
        "no diagnostic calls a long span unrepresentable any more");
  check(hasDiagnostic(mapped.report, "identity=19") && hasDiagnostic(mapped.report, "dropped=6"),
        "the report ends with a summary line a UI can print");
  check(hasDiagnostic(mapped.report, "tempo rescaled by the measured divisor pair"),
        "the tempo rescale is stated in the report");
  check(hasDiagnostic(mapped.report, "V3.x centre is INFERRED"),
        "the tuning law's uncertainty is stated rather than hidden");
}

// The measured V3_2 laws this pins (docs/109): every modulator byte, the pitch slide and the slur pair
// travel with EXACTLY the FF7 model's opcode and operands. That is what the round-trip test in
// tests/v3_encode.cpp then encodes and re-imports; here the mapping half is asserted directly, for both
// V3 targets, so a future "cleanup" that drops or rescales one of these fails immediately.
void testModulators() {
  std::printf("[3b] vibrato/tremolo/pan-LFO/pitch-slide/slur bytes are identity\n");
  struct Expect {
    std::uint8_t opcode;
    std::uint8_t operandBytes;
    std::uint8_t b0;
    std::uint8_t b1;
    std::uint8_t b2;
  };
  const Expect expected[] = {
      {0xA4, 2, 42, 0x0C, 0},    // pitch slide: length 42, +12 semitones
      {0xB4, 3, 48, 1, 6},       // vibrato: delay 48, rate 1, shape 6
      {0xB5, 1, 15, 0, 0},       // vibrato depth
      {0xB6, 0, 0, 0, 0},        // vibrato off
      {0xB8, 3, 24, 24, 14},     // tremolo: delay 24, rate 24, shape 14
      {0xB9, 1, 64, 0, 0},       // tremolo depth
      {0xBA, 0, 0, 0, 0},        // tremolo off
      {0xBC, 2, 48, 0, 0},       // pan LFO: rate 48, shape 0
      {0xBD, 1, 24, 0, 0},       // pan LFO depth
      {0xBE, 0, 0, 0, 0},        // pan LFO off
      {0xCC, 0, 0, 0, 0},        // slur on
      {0xCD, 0, 0, 0, 0},        // slur off
  };
  for (const AkaoVersion target : {AkaoVersion::V3_1, AkaoVersion::V3_2}) {
    std::vector<Event> events;
    for (const Expect& e : expected) {
      events.push_back(makeEvent(e.opcode, e.operandBytes, {e.b0, e.b1, e.b2}));
    }
    events.push_back(makeEvent(0xA0, 0, {}));
    std::vector<Track> tracks;
    tracks.push_back(makeTrack(std::move(events)));
    const Sequence source = makeSequence(std::move(tracks));
    const MappedSequence mapped = mapEffects(source, target, nullptr);
    const std::string versionName = target == AkaoVersion::V3_1 ? "V3_1" : "V3_2";
    check(mapped.report.dropped == 0,
          versionName + ": no modulator/slide/slur byte is dropped (" +
              std::to_string(mapped.report.dropped) + ")");
    check(mapped.report.identity == static_cast<int>(sizeof(expected) / sizeof(expected[0])) + 1,
          versionName + ": every modulator/slide/slur byte is identity (" +
              std::to_string(mapped.report.identity) + ")");
    for (const Expect& e : expected) {
      const Event* found = findOpcode(mapped, e.opcode);
      char label[64];
      std::snprintf(label, sizeof(label), "%s: 0x%02X survives with its operands", versionName.c_str(),
                    static_cast<unsigned>(e.opcode));
      check(found != nullptr && found->operandBytes == e.operandBytes && found->raw[0] == e.b0 &&
                (e.operandBytes < 2 || found->raw[1] == e.b1) &&
                (e.operandBytes < 3 || found->raw[2] == e.b2),
            label);
    }
  }
}

void testBranchDestinations() {
  std::printf("[4] branch destinations: identities survive, dropped destinations retarget forward\n");
  // Track start 0x100. EE at 0x102 (opcode + 2 operands), targeting the A0 at 0x105.
  std::vector<Event> events;
  events.push_back(makeEvent(0xC8, 0, {}, 0, 0x100));
  events.push_back(makeEvent(0xA8, 1, {100}, 0, 0x101));
  Event jump = makeEvent(0xEE, 2, {0, 0}, 0, 0x102);
  jump.target = 0x105;
  jump.category = Category::Jump;
  events.push_back(jump);
  events.push_back(makeEvent(0xA0, 0, {}, 0, 0x105));
  std::vector<Track> tracks;
  tracks.push_back(makeTrack(std::move(events), 0x100));
  const Sequence source = makeSequence(std::move(tracks));

  const MappedSequence mapped = mapEffects(source, AkaoVersion::V3_1, nullptr);
  const Event* mappedJump = findOpcode(mapped, 0xFE, 0x06, true);
  check(mappedJump != nullptr, "the jump mapped to FE 06");
  if (mappedJump != nullptr) {
    // Identities are 1-based and assigned in track order: C8=1, A8=2, EE=3, A0=4.
    check(mappedJump->target == 4, "the destination identity is the A0's identity (4), not a byte offset: " +
                                       std::to_string(mappedJump->target));
  }
  const Event* first = mapped.sequence.tracks.empty() || mapped.sequence.tracks[0].events.empty()
                           ? nullptr
                           : &mapped.sequence.tracks[0].events.front();
  check(first != nullptr && first->offset == 1, "the first surviving event's identity is 1");

  // A branch whose destination was dropped retargets to the next SURVIVING event, which is the only
  // behaviour that keeps the stream walkable: D0 (legato on) is dropped, so a jump to it lands on the A8
  // after it. (This used to use CD; CD is identity now that the real V3_2 driver was measured to honour
  // it, docs/109.)
  std::vector<Event> second;
  second.push_back(makeEvent(0xC8, 0, {}, 0, 0x200));
  second.push_back(makeEvent(0xD0, 0, {}, 0, 0x201));  // dropped
  second.push_back(makeEvent(0xA8, 1, {100}, 0, 0x202));
  Event retarget = makeEvent(0xEE, 2, {0, 0}, 0, 0x203);
  retarget.target = 0x201;  // the dropped D0
  retarget.category = Category::Jump;
  second.push_back(retarget);
  second.push_back(makeEvent(0xA0, 0, {}, 0, 0x206));
  std::vector<Track> tracks2;
  tracks2.push_back(makeTrack(std::move(second), 0x200));
  const MappedSequence mapped2 = mapEffects(makeSequence(std::move(tracks2)), AkaoVersion::V3_2,
                                            nullptr);
  const Event* jump2 = findOpcode(mapped2, 0xFE, 0x06, true);
  check(jump2 != nullptr && jump2->target == 2,
        "a jump to a dropped destination lands on the next surviving event (identity 2)");
}

void testUnsupportedTarget() {
  std::printf("[5] a non-V3.x target is refused rather than fake-converted\n");
  std::vector<Track> tracks;
  tracks.push_back(everyClassTrack());
  const Sequence source = makeSequence(std::move(tracks));
  std::size_t sourceEvents = 0;
  for (const Track& track : source.tracks) sourceEvents += track.events.size();
  const MappedSequence mapped = mapEffects(source, AkaoVersion::V1_0, nullptr);
  check(mapped.report.dropped == static_cast<int>(sourceEvents),
        "every event is counted dropped for V1_0 (" + std::to_string(mapped.report.dropped) + "/" +
            std::to_string(sourceEvents) + ")");
  check(hasDiagnostic(mapped.report, "is not a V3.x vocabulary"), "the refusal is explained");
  check(mapped.sequence.tracks.size() == source.tracks.size(), "the source model is copied, not lost");
}

}  // namespace

int main() {
  std::printf("akao_effect_map: FF7-model -> FF8/FF9 effect mapping (docs/83 Section 5)\n");
  testTempoLaws();
  testTuningLaws();
  testEveryClass(false);
  testEveryClass(true);
  testModulators();
  testBranchDestinations();
  testUnsupportedTarget();
  std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
