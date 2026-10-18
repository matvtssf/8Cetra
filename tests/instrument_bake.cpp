// THE BAKE (codec/akao/akao_instrument_bake.h): the FF8/FF9 instrument defaults written into an AKAO
// VERSION_1_0 stream as the FF7 driver's own control events.
//
// FIXTURE-FREE, deliberately: the writer's whole input is a `Sequence` and an `InstrumentModel`, so a
// synthetic pair is enough to assert the exact opcodes, operands, widths and ticks it emits. That matters
// here more than usual, because a WRONG OPERAND WIDTH does not merely sound wrong: the decoder consumes
// operands by the opcode table's widths, so one missing byte is read as the next opcode and the track
// desyncs from there on while still encoding and still playing (akao_seq.h, `OpcodeInfo`). Every section
// therefore checks the emitted command sequence, not just "an event appeared".
//
// The checks are written so a deliberately broken implementation fails them:
//   * an off-by-one `raw`/`operandBytes` pair changes the signature string;
//   * writing the A3 operand after a note (instead of before it) changes the order;
//   * scaling by the bake's OWN previous write instead of the sequence's volume changes the restore
//     assertion in `testVolumeWriterDedupsAndRestores`;
//   * ignoring 0xEC changes the drum-mode section's shape;
//   * writing the FF8 volume natively (or refusing to bake FF8's pan) changes the FF8 section.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_instrument_bake.h"

// The writer's refusals are stated in terms of the DRIVER REGISTRY's version (canBakeFor), so the test
// reads the registry to check them.
#include "akseq/config/driver.h"

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& what, const std::string& got, const std::string& want,
           const char* file, int line) {
  ++checks;
  if (!condition) {
    ++failures;
    std::printf("FAIL %s:%d  %s\n     got  %s\n     want %s\n", file, line, what.c_str(), got.c_str(),
                want.c_str());
  }
}

#define CHECK(cond, what, got, want) check((cond), (what), (got), (want), __FILE__, __LINE__)

using akseq::codec::akao::appendInstrumentEffectEvents;
using akseq::codec::akao::bakeInstrumentModel;
using akseq::codec::akao::bakedVolumeOperand;
using akseq::codec::akao::canBakeFor;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::InstrumentBakeNote;
using akseq::codec::akao::InstrumentBakeState;
using akseq::codec::akao::InstrumentBakeStats;
using akseq::codec::akao::opcodeInfo;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;
using akseq::config::DriverInstrumentProfile;
using akseq::config::Instrument;
using akseq::config::InstrumentEnvelope;
using akseq::config::InstrumentKind;
using akseq::config::InstrumentModel;
using akseq::config::InstrumentRegion;

// =============================================================================
// Harness helpers
// =============================================================================

std::string num(int value) { return std::to_string(value); }

std::string hexByte(std::uint8_t value) {
  static const char kDigits[] = "0123456789ABCDEF";
  std::string text;
  text += kDigits[(value >> 4) & 0x0F];
  text += kDigits[value & 0x0F];
  return text;
}

// ONE LINE FOR A WHOLE EMITTED COMMAND SEQUENCE, in order: opcode and operand. A FAIL line then shows the
// commands that WERE written, which is what makes an ordering or a missing-command defect readable.
std::string signature(const std::vector<Event>& events) {
  std::string text;
  for (const Event& event : events) {
    if (!text.empty()) text += " ";
    text += "0x" + hexByte(event.opcode) + "/";
    if (event.operandBytes == 0) {
      text += "-";
    } else {
      text += std::to_string(event.operand);
    }
  }
  return text;
}

std::string ticksOf(const std::vector<Event>& events) {
  std::string text;
  for (const Event& event : events) {
    if (!text.empty()) text += ",";
    text += std::to_string(event.tick);
  }
  return text;
}

// The mnemonic the writer must put on each opcode it emits (akao_instrument_bake.h names the set), or
// nullptr for an opcode this test is not looking at. Using one table means the width and mnemonic checks
// cannot silently disagree with what a section asserts.
const char* expectedMnemonic(std::uint8_t opcode) {
  switch (opcode) {
    case 0xA3: return "Volume";
    case 0xAA: return "Pan";
    case 0xC2: return "ReverbOn";
    case 0xC3: return "ReverbOff";
    case 0xAD: return "AttackRate";
    case 0xB7: return "AttackMode";
    case 0xB1: return "SustainRate";
    case 0xBB: return "SustainMode";
    case 0xB2: return "ReleaseRate";
    default: return nullptr;
  }
}

// EVERY event the writer produces must be encodable as written: opcode byte plus exactly `operandBytes`
// operand bytes (`emit()` in akao_encode.cpp writes `1 + operandBytes` bytes), the convenience `operand`
// field the decoder would fill from raw[0], a Control category, and the header's mnemonic. A wrong width
// here is a stream desync, so it is checked on every event every section emits.
void checkEventsAreEncodable(const std::vector<Event>& events, const char* what, const char* file,
                             int line) {
  for (std::size_t i = 0; i < events.size(); ++i) {
    const Event& event = events[i];
    const std::string at = std::string(what) + " event " + std::to_string(i);
    const char* mnemonic = expectedMnemonic(event.opcode);
    check(mnemonic != nullptr, at + ": opcode is one the bake writes", "0x" + hexByte(event.opcode),
          "one of the nine bake commands", file, line);
    if (mnemonic == nullptr) continue;
    const int wantedWidth = std::string(mnemonic) == "ReverbOn" || std::string(mnemonic) == "ReverbOff"
                                ? 0
                                : 1;
    check(event.operandBytes == wantedWidth, at + ": operand width",
          num(event.operandBytes), num(wantedWidth), file, line);
    check(event.category == Category::Control, at + ": category",
          std::to_string(static_cast<int>(event.category)),
          std::to_string(static_cast<int>(Category::Control)), file, line);
    check(std::string(event.mnemonic) == mnemonic, at + ": mnemonic", event.mnemonic, mnemonic, file,
          line);
    if (wantedWidth == 1) {
      check(event.raw[0] == static_cast<std::uint8_t>(event.operand),
            at + ": raw[0] is the operand the encoder writes", hexByte(event.raw[0]),
            hexByte(static_cast<std::uint8_t>(event.operand)), file, line);
      check(event.operand >= 0 && event.operand <= 127, at + ": operand fits the driver's 7-bit field",
            num(event.operand), "0..127", file, line);
      check(event.raw[1] == 0 && event.raw[2] == 0,
            at + ": no operand bytes past the recorded width", hexByte(event.raw[1]), "00", file, line);
    }
  }
}

#define CHECK_EVENTS(events, what) checkEventsAreEncodable((events), (what), __FILE__, __LINE__)

// The bake's own events out of a track that also holds music, so the well-formedness check sees only the
// commands this writer produced (a note/A1/End byte is not one of them).
std::vector<Event> bakedEventsOf(const Track& track) {
  std::vector<Event> baked;
  for (const Event& event : track.events) {
    if (expectedMnemonic(event.opcode) != nullptr) baked.push_back(event);
  }
  return baked;
}

bool anyDiagnosticContains(const std::vector<std::string>& diagnostics, const char* needle) {
  for (const std::string& text : diagnostics) {
    if (text.find(needle) != std::string::npos) return true;
  }
  return false;
}

const DriverInstrumentProfile& ff7Profile() { return akseq::config::defaultInstrumentProfile(); }

const DriverInstrumentProfile* profileNamed(const char* id) {
  const DriverInstrumentProfile* profile = akseq::config::instrumentProfileForDriver(id);
  CHECK(profile != nullptr, std::string("driver ") + id + " has a profile", "null", "a row");
  return profile;
}

// =============================================================================
// Synthetic model and note builders
// =============================================================================

InstrumentEnvelope envelope(int attack, int sustainRate, int sustainMode, int releaseRate) {
  InstrumentEnvelope value;
  value.attack = attack;
  value.sustainRate = sustainRate;
  value.sustainMode = sustainMode;
  value.releaseRate = releaseRate;
  return value;
}

// The default values a note with no instrument map resolves to: unity volume, inherit pan/reverb, no
// envelope override (`InstrumentEffectValues{}`).
InstrumentBakeNote noteAt(std::int32_t tick, int trackVolume, int volume, int pan = -1,
                          int reverb = -1) {
  InstrumentBakeNote note;
  note.tick = tick;
  note.trackVolume = trackVolume;
  note.values.volume = volume;
  note.values.pan = pan;
  note.values.reverb = reverb;
  return note;
}

// A MAP-CARRYING MELODIC INSTRUMENT (program 5) and a plain FF4-FF7 one (program 6) that must never be
// baked. The two regions deliberately disagree on every effect, so the second region's note must write
// the volume back up and change the envelope while inheriting nothing it can inherit.
InstrumentModel referenceModel() {
  InstrumentModel model;

  Instrument mapped;
  mapped.program = 5;
  mapped.name = "strings";
  mapped.kind = InstrumentKind::Melodic;

  InstrumentRegion low;
  low.lowKey = 0;
  low.highKey = 71;
  low.volume = 64;
  low.pan = 20;
  low.reverb = 1;
  low.envelope = envelope(40, 50, 5, 20);

  InstrumentRegion high;  // volume 0 is the driver's UNITY branch (no attenuation)
  high.lowKey = 72;
  high.highKey = 127;
  high.volume = 0;
  high.pan = -1;  // inherit
  high.reverb = 0;
  high.envelope = envelope(41, 51, 3, 21);

  mapped.regions = {low, high};
  model.instruments.push_back(mapped);

  Instrument plain;  // one sample over the whole keyboard: no defaults exist to bake
  plain.program = 6;
  plain.name = "piano";
  model.instruments.push_back(plain);

  return model;
}

// A control event exactly as the decoder builds one: opcode byte, `raw` operands, `operandBytes`, and the
// convenience fields the decoder fills, with the mnemonic from the decoder's own table.
Event controlEvent(std::uint32_t offset, std::int32_t tick, std::uint8_t opcode,
                   std::initializer_list<std::uint8_t> operands) {
  Event event;
  event.offset = offset;
  event.tick = tick;
  event.opcode = opcode;
  event.operandBytes = static_cast<std::uint8_t>(operands.size());
  std::size_t index = 0;
  for (const std::uint8_t operand : operands) {
    if (index < event.raw.size()) event.raw[index++] = operand;
  }
  if (event.operandBytes == 1) {
    event.operand = event.raw[0];
    event.signedOperand = static_cast<std::int8_t>(event.raw[0]);
  } else if (event.operandBytes == 2) {
    const std::uint16_t value = static_cast<std::uint16_t>(event.raw[0] | (event.raw[1] << 8));
    event.operand = value;
    event.signedOperand = static_cast<std::int16_t>(value);
  }
  event.category = Category::Control;
  const akseq::codec::akao::OpcodeInfo info = opcodeInfo(opcode);
  event.mnemonic = info.known ? info.mnemonic : "?";
  return event;
}

// A note carries its pitch class and length in its own byte; the bake identifies a note by CATEGORY, and
// this test asserts the byte and the decoded fields are untouched, so one valid note byte is enough.
Event noteEvent(std::uint32_t offset, std::int32_t tick, int key, int deltaTime, int duration) {
  Event event;
  event.offset = offset;
  event.opcode = 0x30;
  event.operandBytes = 0;
  event.category = Category::Note;
  event.mnemonic = "Note";
  event.tick = tick;
  event.key = key;
  event.deltaTime = deltaTime;
  event.duration = duration;
  return event;
}

// A whole track and sequence as one shape string, so "the bake wrote nothing" is compared on the events
// themselves (opcode, tick, offset, operand) rather than on a count.
std::string sequenceShape(const Sequence& sequence) {
  std::string text;
  for (const Track& track : sequence.tracks) {
    text += "|";
    for (const Event& event : track.events) {
      text += " " + hexByte(event.opcode) + "@" + std::to_string(event.tick) + "#" +
              std::to_string(event.offset);
      if (event.operandBytes == 1) text += "/" + std::to_string(event.operand);
    }
  }
  return text;
}

// =============================================================================
// 1. The volume law
// =============================================================================

void testVolumeLaw() {
  // raw 0 is the driver's NO-SCALING branch, not silence: `instrumentVolumeGain(0)` is 1.0
  // (instrument_standard.h), so a record that sets nothing leaves the track volume alone.
  CHECK(bakedVolumeOperand(100, 0) == 100, "raw 0 is unity, not silence", num(bakedVolumeOperand(100, 0)),
        "100");
  // Any other byte is raw/128, rounded - 100 * 127/128 is 99.2, and the byte must carry the attenuation
  // or the whole law is a no-op.
  CHECK(bakedVolumeOperand(100, 127) == 99, "127/128 of 100 rounds to 99",
        num(bakedVolumeOperand(100, 127)), "99");
  CHECK(bakedVolumeOperand(127, 127) == 126, "127/128 of the maximum", num(bakedVolumeOperand(127, 127)),
        "126");
  CHECK(bakedVolumeOperand(64, 64) == 32, "64/128 is exactly half", num(bakedVolumeOperand(64, 64)), "32");
  CHECK(bakedVolumeOperand(127, 1) == 1, "a 1/128 byte is still one step above silence",
        num(bakedVolumeOperand(127, 1)), "1");
  // 0 is a volume, not a missing value: silence stays silence.
  CHECK(bakedVolumeOperand(0, 127) == 0, "a silent track stays silent", num(bakedVolumeOperand(0, 127)),
        "0");
  // The BASE is clamped, because the operand is a 7-bit field: a malformed track volume must not wrap
  // into a different one.
  CHECK(bakedVolumeOperand(200, 0) == 127, "an out-of-range base clamps to the operand maximum",
        num(bakedVolumeOperand(200, 0)), "127");
  // -1 is "no 0xA3 has arrived", i.e. the driver's own initial 127 - and the gain still applies to it,
  // because a record that asks for half volume must be half of the initial volume.
  CHECK(bakedVolumeOperand(-1, 0) == 127, "an unknown base reads as the driver's initial 127",
        num(bakedVolumeOperand(-1, 0)), "127");
  CHECK(bakedVolumeOperand(-1, 127) == 126, "an unknown base is not a bypass of the gain",
        num(bakedVolumeOperand(-1, 127)), "126");
  // The record byte is clamped by `instrumentVolumeGain` (127), and a negative byte reads as the unity
  // branch rather than as a negative gain.
  CHECK(bakedVolumeOperand(100, 128) == 99, "a too-large record byte clamps, it does not wrap",
        num(bakedVolumeOperand(100, 128)), "99");
  CHECK(bakedVolumeOperand(100, -5) == 100, "a negative record byte reads as unity",
        num(bakedVolumeOperand(100, -5)), "100");

  // The law and the header's own gain function must agree on every in-range pair; if they ever diverge,
  // the UI readout and the stream say different things about one byte.
  bool agreesWithGain = true;
  for (int base = 0; base <= 127; ++base) {
    for (int raw = 0; raw <= 127; ++raw) {
      const int expected =
          static_cast<int>(std::lround(static_cast<double>(base) * akseq::config::instrumentVolumeGain(raw)));
      if (bakedVolumeOperand(base, raw) != expected) agreesWithGain = false;
    }
  }
  CHECK(agreesWithGain, "the operand is instrumentVolumeGain applied to the track volume", "disagrees",
        "agrees on every 0..127 pair");

  // And the result is ALWAYS a legal operand, whatever comes in.
  bool alwaysInRange = true;
  for (int base = -20; base <= 200; ++base) {
    for (int raw = -20; raw <= 200; ++raw) {
      const int operand = bakedVolumeOperand(base, raw);
      if (operand < 0 || operand > 127) alwaysInRange = false;
    }
  }
  CHECK(alwaysInRange, "every operand is inside the driver's 7-bit field", "out of range", "0..127");
}

// =============================================================================
// 2. The writer: volume, dedupe, restore and absorb
// =============================================================================

void testVolumeWriterDedupsAndRestores() {
  const DriverInstrumentProfile& profile = ff7Profile();
  InstrumentBakeState state;
  std::vector<Event> out;
  InstrumentBakeStats stats;

  // A region volume of 127 is NOT unity (only raw 0 is), so the first note must write the scaled operand.
  appendInstrumentEffectEvents(out, 0, noteAt(0, 100, 127), InstrumentKind::Melodic, state, profile,
                               &stats);
  CHECK(signature(out) == "0xA3/99", "the region byte scales the track volume", signature(out), "0xA3/99");
  CHECK_EVENTS(out, "first volume event");
  CHECK(ticksOf(out) == "0", "the command lands on the note's tick", ticksOf(out), "0");
  CHECK(stats.notesConsidered == 1, "one note considered", num(stats.notesConsidered), "1");
  CHECK(stats.notesBaked == 1, "one note baked", num(stats.notesBaked), "1");
  CHECK(stats.volumeEvents == 1, "one volume event", num(stats.volumeEvents), "1");
  CHECK(state.volume == 99, "the writer remembers the operand it wrote", num(state.volume), "99");

  // The same values on the next note are already in force: no second event. This is the whole point of
  // `InstrumentBakeState` - a constant region must not become one event per note.
  appendInstrumentEffectEvents(out, 48, noteAt(48, 100, 127), InstrumentKind::Melodic, state, profile,
                               &stats);
  CHECK(out.size() == 1, "an unchanged volume writes nothing", num(static_cast<int>(out.size())), "1");
  CHECK(stats.notesConsidered == 2, "the second note is still considered", num(stats.notesConsidered),
        "2");
  CHECK(stats.notesBaked == 1, "a deduped note is not counted as baked", num(stats.notesBaked), "1");
  CHECK(stats.notesNative == 0, "and it is not native either: nothing was already stored for it",
        num(stats.notesNative), "0");

  // A UNITY REGION AFTER AN ATTENUATED ONE MUST RESTORE the sequence's own volume. A writer that scaled
  // by its own previous write would compound (100 -> 99 -> 98) and fail here; the operand is computed
  // from the SEQUENCE's volume, which is still 100.
  appendInstrumentEffectEvents(out, 96, noteAt(96, 100, 0), InstrumentKind::Melodic, state, profile,
                               &stats);
  CHECK(signature(out) == "0xA3/99 0xA3/100", "a unity region restores the sequence's volume",
        signature(out), "0xA3/99 0xA3/100");
  CHECK(stats.volumeEvents == 2, "two volume events", num(stats.volumeEvents), "2");
  CHECK(state.volume == 100, "the writer remembers the restored operand", num(state.volume), "100");

  // ABSORB: when the computed operand already equals the track's own volume, nothing is written, but the
  // value is remembered so a later change dedupes against it.
  InstrumentBakeState freshState;
  std::vector<Event> absorbed;
  InstrumentBakeStats absorbStats;
  appendInstrumentEffectEvents(absorbed, 0, noteAt(0, 100, 0), InstrumentKind::Melodic, freshState,
                               profile, &absorbStats);
  CHECK(absorbed.empty(), "a unity region over a known track volume writes nothing",
        signature(absorbed), "(nothing)");
  CHECK(absorbStats.volumeEvents == 0, "no volume event for an absorbed value",
        num(absorbStats.volumeEvents), "0");
  CHECK(absorbStats.notesBaked == 0, "an absorbed note is not counted as baked",
        num(absorbStats.notesBaked), "0");
  CHECK(freshState.volume == 100, "the absorbed value is in force", num(freshState.volume), "100");

  // An UNKNOWN track volume (-1) is the driver's initial 127, so a region of 0 (unity) writes nothing...
  InstrumentBakeState unknownState;
  std::vector<Event> unknown;
  InstrumentBakeStats unknownStats;
  appendInstrumentEffectEvents(unknown, 0, noteAt(0, -1, 0), InstrumentKind::Melodic, unknownState,
                               profile, &unknownStats);
  CHECK(unknown.empty(), "unity over the driver's initial volume needs no event", signature(unknown),
        "(nothing)");
  // ...while an attenuating region on the same unknown base writes 127 * gain.
  appendInstrumentEffectEvents(unknown, 48, noteAt(48, -1, 64), InstrumentKind::Melodic, unknownState,
                               profile, &unknownStats);
  CHECK(signature(unknown) == "0xA3/64", "the unknown base is 127 before the gain", signature(unknown),
        "0xA3/64");
}

// =============================================================================
// 2b. The `tick` argument owns the event tick, and the stats pointer is optional
// =============================================================================

void testTickArgumentAndOptionalStats() {
  // `appendInstrumentEffectEvents` takes BOTH a tick and `InstrumentBakeNote::tick`. The explicit
  // parameter is the one the commands land on: a converter that is rebuilding a stream can place a note's
  // defaults where it needs them without rewriting the note's own tick. This test pins that choice so the
  // two fields cannot silently swap roles.
  InstrumentBakeNote note = noteAt(0, 100, 127);  // note.tick says 0
  InstrumentBakeState state;
  std::vector<Event> out;
  appendInstrumentEffectEvents(out, 48, note, InstrumentKind::Melodic, state, ff7Profile(), nullptr);
  CHECK(ticksOf(out) == "48", "the tick argument is where the commands land", ticksOf(out), "48");
  CHECK(out.size() == 1, "a command written on the tick argument", num(static_cast<int>(out.size())), "1");

  // `stats` is optional: a converter that only wants the stream passes nullptr and still gets its events.
  std::vector<Event> second;
  InstrumentBakeState secondState;
  appendInstrumentEffectEvents(second, 96, noteAt(96, 100, 0, 32), InstrumentKind::Melodic, secondState,
                               ff7Profile(), nullptr);
  CHECK(signature(second) == "0xAA/32", "a null stats pointer still writes the events", signature(second),
        "0xAA/32");
  CHECK(secondState.pan == 32, "a null stats pointer still updates the state", num(secondState.pan), "32");
}

// =============================================================================
// 3. The writer: pan and reverb, inherit vs override
// =============================================================================

void testPanReverbInheritAndOverride() {
  const DriverInstrumentProfile& profile = ff7Profile();
  InstrumentBakeState state;
  std::vector<Event> out;
  InstrumentBakeStats stats;

  // Pan 64 and reverb 0 are VALUES, not inherit: -1 is the only inherit, and it is never zero
  // (instrument_standard.h, InstrumentEffectValues::pan/reverb).
  appendInstrumentEffectEvents(out, 0, noteAt(0, 100, 0, 64, 0), InstrumentKind::Melodic, state,
                               profile, &stats);
  CHECK(signature(out) == "0xAA/64 0xC3/-", "a pan and a reverb-off are written in that order",
        signature(out), "0xAA/64 0xC3/-");
  CHECK_EVENTS(out, "pan and reverb events");
  CHECK(stats.panEvents == 1, "one pan event", num(stats.panEvents), "1");
  CHECK(stats.reverbEvents == 1, "one reverb event", num(stats.reverbEvents), "1");
  CHECK(stats.effectsInherited == 0, "nothing was inherited", num(stats.effectsInherited), "0");

  // -1 means INHERIT: the track's state is left alone, and the two inheritances are counted.
  appendInstrumentEffectEvents(out, 48, noteAt(48, 100, 0, -1, -1), InstrumentKind::Melodic, state,
                               profile, &stats);
  CHECK(out.size() == 2, "inheriting writes nothing", num(static_cast<int>(out.size())), "2");
  CHECK(stats.effectsInherited == 2, "pan and reverb inheritances are both counted",
        num(stats.effectsInherited), "2");

  // The same values again are already in force: no duplicate events.
  appendInstrumentEffectEvents(out, 96, noteAt(96, 100, 0, 64, 0), InstrumentKind::Melodic, state,
                               profile, &stats);
  CHECK(stats.panEvents == 1, "a repeated pan writes nothing", num(stats.panEvents), "1");
  CHECK(stats.reverbEvents == 1, "a repeated reverb writes nothing", num(stats.reverbEvents), "1");

  // Off -> on is 0xC2 (there is no operand to carry the state), and a second pan override follows the
  // same dedupe rule.
  appendInstrumentEffectEvents(out, 144, noteAt(144, 100, 0, 10, 1), InstrumentKind::Melodic, state,
                               profile, &stats);
  CHECK(signature(out) == "0xAA/64 0xC3/- 0xAA/10 0xC2/-", "reverb-on is its own command",
        signature(out), "0xAA/64 0xC3/- 0xAA/10 0xC2/-");
  CHECK(stats.panEvents == 2, "two pan events", num(stats.panEvents), "2");
  CHECK(stats.reverbEvents == 2, "two reverb events", num(stats.reverbEvents), "2");
}

// =============================================================================
// 4. The writer: the envelope, field by field
// =============================================================================

void testEnvelopeFieldByField() {
  const DriverInstrumentProfile& profile = ff7Profile();
  InstrumentBakeState state;
  std::vector<Event> out;
  InstrumentBakeStats stats;

  // The first envelope writes every field, in the driver's order: attack rate + shape, sustain rate,
  // sustain mode, release rate. Volume is unity over a known track volume, so there is no A3 noise.
  InstrumentBakeNote note = noteAt(0, 100, 0);
  note.values.hasEnvelope = true;
  note.values.envelope = envelope(40, 50, 5, 20);
  appendInstrumentEffectEvents(out, 0, note, InstrumentKind::Melodic, state, profile, &stats);
  CHECK(signature(out) == "0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20",
        "the first envelope writes all four fields", signature(out),
        "0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20");
  CHECK_EVENTS(out, "first envelope");
  CHECK(stats.envelopeEvents == 5, "the attack's two operands are two events", num(stats.envelopeEvents),
        "5");
  CHECK(stats.notesBaked == 1, "a note that wrote an envelope is baked", num(stats.notesBaked), "1");
  CHECK(state.attackMode == 0, "attack mode 0 is linear (the driver's ADSR1 bit 15 clear)",
        num(state.attackMode), "0");
  CHECK(state.hasEnvelope, "the envelope memory is now valid", state.hasEnvelope ? "yes" : "no", "yes");

  // ONLY the release rate changes: the other three commands must NOT be repeated.
  note.values.envelope = envelope(40, 50, 5, 25);
  appendInstrumentEffectEvents(out, 48, note, InstrumentKind::Melodic, state, profile, &stats);
  CHECK(signature(out) == "0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0xB2/25",
        "a release-only change writes only 0xB2", signature(out),
        "0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0xB2/25");
  CHECK(stats.envelopeEvents == 6, "one more envelope event", num(stats.envelopeEvents), "6");

  // ONLY the attack SHAPE changes (bit 7 of the model field, same rate): 0xB7 alone. The rate is compared
  // on bits 0..6, so a shape change must not rewrite 0xAD.
  note.values.envelope = envelope(40 | 0x80, 50, 5, 25);
  appendInstrumentEffectEvents(out, 96, note, InstrumentKind::Melodic, state, profile, &stats);
  CHECK(signature(out) == "0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0xB2/25 0xB7/4",
        "an exponential attack writes 0xB7 4 and nothing else here", signature(out),
        "0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0xB2/25 0xB7/4");
  CHECK(state.attackMode == 4, "attack mode 4 is exponential (ADSR1 bit 15 set)", num(state.attackMode),
        "4");

  // ONLY the attack RATE changes with the shape already exponential: 0xAD alone, carrying bits 0..6.
  note.values.envelope = envelope(41 | 0x80, 50, 5, 25);
  appendInstrumentEffectEvents(out, 144, note, InstrumentKind::Melodic, state, profile, &stats);
  CHECK(signature(out) == "0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0xB2/25 0xB7/4 0xAD/41",
        "a rate-only change writes 0xAD with the low seven bits", signature(out),
        "0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0xB2/25 0xB7/4 0xAD/41");
  CHECK(stats.envelopeEvents == 8, "eight envelope events so far", num(stats.envelopeEvents), "8");

  // And an identical envelope after all of that writes nothing at all.
  appendInstrumentEffectEvents(out, 192, note, InstrumentKind::Melodic, state, profile, &stats);
  CHECK(stats.envelopeEvents == 8, "an unchanged envelope writes nothing", num(stats.envelopeEvents),
        "8");
  CHECK(stats.notesBaked == 4, "four notes baked, the fifth wrote nothing", num(stats.notesBaked), "4");

  // `hasEnvelope` false LEAVES THE ENVELOPE ALONE: a wire's articulation envelope is right for it, and
  // writing the struct's zeroes would silence the attack (instrument_standard.h).
  std::vector<Event> untouched;
  InstrumentBakeState freshState;
  InstrumentBakeStats untouchedStats;
  appendInstrumentEffectEvents(untouched, 0, noteAt(0, 100, 0), InstrumentKind::Melodic, freshState,
                               profile, &untouchedStats);
  CHECK(untouched.empty(), "an instrument with no envelope map writes no envelope",
        signature(untouched), "(nothing)");
  CHECK(untouchedStats.envelopeEvents == 0, "no envelope events", num(untouchedStats.envelopeEvents),
        "0");
}

// =============================================================================
// 5. Native rows, unsupported rows, and the drum column
// =============================================================================

void testNativeUnsupportedAndDrumRows() {
  // (a) FF8/FF9 MELODIC: the region carries volume and the four envelope bytes natively, so those write
  // nothing; PAN and REVERB are NOT melodic fields (docs/79 section 79.5) and are baked even for FF8.
  const DriverInstrumentProfile* ff8 = profileNamed("ff8");
  if (ff8 == nullptr) return;
  InstrumentBakeState nativeState;
  std::vector<Event> nativeOut;
  InstrumentBakeStats nativeStats;
  InstrumentBakeNote ff8Note = noteAt(0, 100, 127, 64, -1);
  ff8Note.values.hasEnvelope = true;
  ff8Note.values.envelope = envelope(40, 50, 5, 20);
  appendInstrumentEffectEvents(nativeOut, 0, ff8Note, InstrumentKind::Melodic, nativeState, *ff8,
                               &nativeStats);
  CHECK(signature(nativeOut) == "0xAA/64",
        "on FF8 the native volume/envelope write nothing and the baked pan still does", signature(nativeOut),
        "0xAA/64");
  CHECK_EVENTS(nativeOut, "FF8 melodic pan");
  CHECK(nativeStats.volumeEvents == 0, "the region volume is native on FF8", num(nativeStats.volumeEvents),
        "0");
  CHECK(nativeStats.envelopeEvents == 0, "the region envelope is native on FF8",
        num(nativeStats.envelopeEvents), "0");
  CHECK(nativeStats.panEvents == 1, "pan is baked on FF8", num(nativeStats.panEvents), "1");
  CHECK(nativeStats.effectsInherited == 1, "the -1 reverb is inherited", num(nativeStats.effectsInherited),
        "1");
  CHECK(nativeStats.notesBaked == 1, "the note wrote the pan", num(nativeStats.notesBaked), "1");

  // (b) A note whose every effect is native writes no bytes and is counted as NATIVE, not as "nothing
  // happened": the driver stores it in instrument data.
  InstrumentBakeNote ff8NativeOnly = noteAt(48, 100, 127, -1, -1);
  ff8NativeOnly.values.hasEnvelope = true;
  ff8NativeOnly.values.envelope = envelope(40, 50, 5, 20);
  appendInstrumentEffectEvents(nativeOut, 48, ff8NativeOnly, InstrumentKind::Melodic, nativeState, *ff8,
                               &nativeStats);
  CHECK(nativeOut.size() == 1, "an all-native note writes nothing", num(static_cast<int>(nativeOut.size())),
        "1");
  CHECK(nativeStats.notesNative == 1, "an all-native note is counted as native",
        num(nativeStats.notesNative), "1");
  CHECK(nativeStats.notesBaked == 1, "it is not counted as baked", num(nativeStats.notesBaked), "1");

  // (c) THE 2A03 LINE: pan and reverb do not exist on the chip, so those rows are Unsupported - counted
  // and skipped, never approximated. The volume row IS baked (every driver has a channel volume), and the
  // four envelope rows are unsupported too.
  const DriverInstrumentProfile* ff1 = profileNamed("ff1");
  if (ff1 == nullptr) return;
  InstrumentBakeState nesState;
  std::vector<Event> nesOut;
  InstrumentBakeStats nesStats;
  InstrumentBakeNote nesNote = noteAt(0, -1, 127, 64, 1);
  nesNote.values.hasEnvelope = true;
  nesNote.values.envelope = envelope(40, 50, 5, 20);
  appendInstrumentEffectEvents(nesOut, 0, nesNote, InstrumentKind::Melodic, nesState, *ff1, &nesStats);
  CHECK(signature(nesOut) == "0xA3/126",
        "an NES note keeps its volume and writes no pan, reverb or envelope", signature(nesOut),
        "0xA3/126");
  CHECK_EVENTS(nesOut, "NES volume");
  CHECK(nesStats.effectsUnsupported == 6,
        "pan, reverb and the four envelope fields are unsupported, and each is counted",
        num(nesStats.effectsUnsupported), "6");
  CHECK(nesStats.panEvents == 0 && nesStats.reverbEvents == 0 && nesStats.envelopeEvents == 0,
        "unsupported effects write no events",
        num(nesStats.panEvents) + "/" + num(nesStats.reverbEvents) + "/" + num(nesStats.envelopeEvents),
        "0/0/0");

  // (d) FF7's DRUM column: the format's kit carries attenuation and pan, but THIS BUILD has no 0xEC kit
  // writer, so the table says SequenceEvent and the values are baked (the docs/79 79.7.2 Option A bake).
  InstrumentBakeState drumState;
  std::vector<Event> drumOut;
  InstrumentBakeStats drumStats;
  InstrumentBakeNote drumNote = noteAt(0, 100, 64, 32, 0);
  drumNote.kind = InstrumentKind::Drum;
  drumNote.values.hasEnvelope = true;
  drumNote.values.envelope = envelope(50, 60, 3, 10);
  appendInstrumentEffectEvents(drumOut, 0, drumNote, InstrumentKind::Drum, drumState, ff7Profile(),
                               &drumStats);
  CHECK(signature(drumOut) == "0xA3/50 0xAA/32 0xC3/- 0xAD/50 0xB7/0 0xB1/60 0xBB/3 0xB2/10",
        "a drum record's defaults bake as the FF7 commands", signature(drumOut),
        "0xA3/50 0xAA/32 0xC3/- 0xAD/50 0xB7/0 0xB1/60 0xBB/3 0xB2/10");
  CHECK_EVENTS(drumOut, "FF7 drum column");
  CHECK(drumStats.notesBaked == 1, "the drum note is baked", num(drumStats.notesBaked), "1");
  CHECK(drumStats.envelopeEvents == 5, "the record's envelope is five events",
        num(drumStats.envelopeEvents), "5");
}

// =============================================================================
// 6. canBakeFor, and the refusals
// =============================================================================

void testCanBakeFor() {
  CHECK(canBakeFor(ff7Profile()), "the build's own stream can be baked",
        canBakeFor(ff7Profile()) ? "yes" : "no", "yes");

  bool everyOtherDriverRefused = true;
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    const DriverInstrumentProfile& profile = akseq::config::instrumentProfileFor(driver);
    if (profile.driverId == akseq::config::kDefaultDriverId) continue;
    if (canBakeFor(profile)) everyOtherDriverRefused = false;
  }
  CHECK(everyOtherDriverRefused, "no other driver's profile claims a stream this build writes",
        "one was accepted", "every non-default driver is refused");

  // The task's named case, spelled out: the FF8 profile declares no writable stream in this build, so a
  // caller can disable the button AND say why.
  const DriverInstrumentProfile* ff8 = profileNamed("ff8");
  if (ff8 != nullptr) {
    CHECK(!canBakeFor(*ff8), "canBakeFor(ff8) is false", canBakeFor(*ff8) ? "true" : "false", "false");
  }

  // An id no registry row has (a settings file naming a removed driver) is refused, not defaulted.
  DriverInstrumentProfile stranger;
  stranger.driverId = "no-such-driver";
  stranger.streamWritable = true;
  CHECK(!canBakeFor(stranger), "a writable profile for no driver is refused",
        canBakeFor(stranger) ? "true" : "false", "false");
}

Sequence sampleSequence() {
  Sequence sequence;
  sequence.tracks.resize(1);
  sequence.tracks[0].offset = 0x20;
  sequence.tracks[0].events.push_back(controlEvent(0x100, 0, 0xA1, {5}));
  sequence.tracks[0].events.push_back(noteEvent(0x102, 0, 60, 48, 46));
  return sequence;
}

void testRefusalsWriteNothing() {
  // (a) A target this build does not write: the FF8 profile is refused with a diagnostic and the sequence
  // is untouched - not "baked with FF7 bytes under a FF8 name".
  const DriverInstrumentProfile* ff8 = profileNamed("ff8");
  if (ff8 == nullptr) return;
  Sequence sequence = sampleSequence();
  const InstrumentModel model = referenceModel();
  const Sequence before = sequence;
  const InstrumentBakeStats stats = bakeInstrumentModel(sequence, model, *ff8);
  CHECK(!stats.diagnostics.empty(), "a refused bake says why", num(static_cast<int>(stats.diagnostics.size())),
        "at least one diagnostic");
  CHECK(stats.notesConsidered == 0 && stats.notesBaked == 0 && stats.notesNative == 0 &&
            stats.volumeEvents == 0 && stats.panEvents == 0 && stats.reverbEvents == 0 &&
            stats.envelopeEvents == 0 && stats.effectsInherited == 0 &&
            stats.effectsUnsupported == 0 && stats.drumTracksSkipped == 0,
        "a refused bake counts nothing",
        num(stats.notesConsidered) + "/" + num(stats.volumeEvents) + "/" + num(stats.panEvents), "0/0/0");
  CHECK(sequenceShape(sequence) == sequenceShape(before), "a refused bake writes no events",
        sequenceShape(sequence), sequenceShape(before));

  // (b) A target this build DOES write, into a model whose events are another engine's opcodes: an NES
  // import's model (Sequence::driver == Nes) must be refused, because 0xA3 there is not the FF7 Volume.
  Sequence nesSequence = sampleSequence();
  nesSequence.driver = SourceDriver::Nes;
  const Sequence nesBefore = nesSequence;
  const InstrumentBakeStats nesStats =
      bakeInstrumentModel(nesSequence, model, ff7Profile());
  CHECK(!nesStats.diagnostics.empty(), "a non-AKAO model is refused with a diagnostic",
        num(static_cast<int>(nesStats.diagnostics.size())), "at least one diagnostic");
  CHECK(nesStats.notesConsidered == 0, "a non-AKAO model bakes no notes",
        num(nesStats.notesConsidered), "0");
  CHECK(sequenceShape(nesSequence) == sequenceShape(nesBefore), "a non-AKAO model is untouched",
        sequenceShape(nesSequence), sequenceShape(nesBefore));

  // (c) An empty model has nothing to resolve, and says so rather than reporting a silent zero.
  Sequence emptyModelSequence = sampleSequence();
  const Sequence emptyModelBefore = emptyModelSequence;
  const InstrumentBakeStats emptyModelStats =
      bakeInstrumentModel(emptyModelSequence, InstrumentModel{}, ff7Profile());
  CHECK(!emptyModelStats.diagnostics.empty(), "an empty model says why nothing happened",
        num(static_cast<int>(emptyModelStats.diagnostics.size())), "at least one diagnostic");
  CHECK(sequenceShape(emptyModelSequence) == sequenceShape(emptyModelBefore),
        "an empty model writes no events", sequenceShape(emptyModelSequence),
        sequenceShape(emptyModelBefore));
}

// =============================================================================
// 7. Baking a decoded-shaped two-track Sequence
// =============================================================================

void testBakeSyntheticTwoTrackSequence() {
  // Track 1: melodic. Program 5 at tick 0, three notes (two regions of the same instrument, the third a
  // repeat that must dedupe), then program 6 - an instrument with no map - and a note that must not be
  // baked. Track 2: an FF7 drum track (0xEC), whose note must be skipped: its kit is instrument data the
  // driver already reads.
  Sequence sequence;
  sequence.tracks.resize(2);

  Track& melodic = sequence.tracks[0];
  melodic.offset = 0x20;
  melodic.events.push_back(controlEvent(0x100, 0, 0xA1, {5}));
  melodic.events.push_back(noteEvent(0x102, 0, 60, 48, 46));
  melodic.events.push_back(noteEvent(0x103, 48, 74, 48, 46));
  melodic.events.push_back(noteEvent(0x104, 96, 75, 48, 46));
  melodic.events.push_back(controlEvent(0x105, 144, 0xA1, {6}));
  melodic.events.push_back(noteEvent(0x107, 144, 80, 48, 46));
  {
    Event end = controlEvent(0x108, 192, 0xA0, {});
    end.category = Category::End;
    melodic.events.push_back(end);
  }

  Track& drums = sequence.tracks[1];
  drums.offset = 0x120;
  drums.events.push_back(controlEvent(0x120, 0, 0xA1, {5}));
  drums.events.push_back(controlEvent(0x122, 0, 0xEC, {0, 0}));  // DrumOn (2-operand pointer)
  drums.events.push_back(noteEvent(0x124, 0, 36, 48, 46));

  const InstrumentModel model = referenceModel();
  const InstrumentBakeStats stats = bakeInstrumentModel(sequence, model, ff7Profile());

  // THE WHOLE EMITTED STREAM, in order. Every assertion about placement is visible here: each run of
  // commands sits directly before the note it belongs to, the A1 stays before them (so the program is
  // selected first), and the drum track is untouched.
  CHECK(signature(melodic.events) ==
            "0xA1/5 0xA3/64 0xAA/20 0xC2/- 0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0x30/- "
            "0xA3/127 0xC3/- 0xAD/41 0xB1/51 0xBB/3 0xB2/21 0x30/- 0x30/- 0xA1/6 0x30/- 0xA0/-",
        "the baked commands land before their notes, after the program change", signature(melodic.events),
        "A1, eight commands, note, six commands, note, note, A1, note, End");
  CHECK(ticksOf(melodic.events) ==
            "0,0,0,0,0,0,0,0,0,0,48,48,48,48,48,48,48,96,144,144,192",
        "every command carries its note's tick", ticksOf(melodic.events),
        "0,0,0,0,0,0,0,0,0,0,48,48,48,48,48,48,48,96,144,144,192");

  // The FIRST note's run, spelled out one by one: 127 * 64/128 = 63.5 -> 64 for the region volume, and
  // the envelope is written field by field with the attack shape as 0xB7.
  CHECK(melodic.events.size() == 21, "twenty-one events after the bake", num(static_cast<int>(melodic.events.size())),
        "21");
  CHECK(melodic.events[1].opcode == 0xA3 && melodic.events[1].operand == 64,
        "the first note's volume operand is the scaled track volume (unknown base -> 127)",
        signature({melodic.events[1]}), "0xA3/64");
  CHECK(melodic.events[2].opcode == 0xAA && melodic.events[2].operand == 20,
        "the region's pan", signature({melodic.events[2]}), "0xAA/20");
  CHECK(melodic.events[3].opcode == 0xC2, "the region's reverb-on", signature({melodic.events[3]}),
        "0xC2/-");
  CHECK(melodic.events[9].opcode == 0x30 && melodic.events[9].category == Category::Note,
        "the note follows its commands", signature({melodic.events[9]}), "0x30/-");

  // The second note: a UNITY region restores the volume to 127, reverb goes off, and only the envelope
  // fields that differ are rewritten (the attack SHAPE does not differ, so no 0xB7).
  CHECK(melodic.events[10].opcode == 0xA3 && melodic.events[10].operand == 127,
        "the unity region restores the driver's volume", signature({melodic.events[10]}), "0xA3/127");
  CHECK(melodic.events[11].opcode == 0xC3, "reverb off", signature({melodic.events[11]}), "0xC3/-");
  CHECK(melodic.events[12].opcode == 0xAD && melodic.events[12].operand == 41,
        "the attack rate that changed", signature({melodic.events[12]}), "0xAD/41");
  CHECK(melodic.events[13].opcode == 0xB1 && melodic.events[13].operand == 51, "sustain rate",
        signature({melodic.events[13]}), "0xB1/51");
  CHECK(melodic.events[14].opcode == 0xBB && melodic.events[14].operand == 3, "sustain mode",
        signature({melodic.events[14]}), "0xBB/3");
  CHECK(melodic.events[15].opcode == 0xB2 && melodic.events[15].operand == 21, "release rate",
        signature({melodic.events[15]}), "0xB2/21");

  // The third note repeats the second region: nothing to write, so it stays a bare note.
  CHECK(melodic.events[16].opcode == 0x30 && melodic.events[16].tick == 48,
        "a repeated region writes nothing", signature({melodic.events[16]}), "0x30/-");
  CHECK(melodic.events[17].opcode == 0x30 && melodic.events[17].tick == 96,
        "the repeating note keeps its tick", signature({melodic.events[17]}), "0x30/-");
  // Program 6 has no map, so its note is left alone as well.
  CHECK(melodic.events[19].opcode == 0x30 && melodic.events[19].key == 80,
        "an instrument with no map is not baked", signature({melodic.events[19]}), "0x30/-");

  // A NOTE KEEPS ITS OWN FIELDS - the bake inserts around it, never rewrites it. The opcode byte, the
  // decoded duration/delta/key, the tick, the byte offset and the mnemonic are all the synthetic note's.
  const Event& kept = melodic.events[9];
  CHECK(kept.opcode == 0x30, "the note byte is untouched", hexByte(kept.opcode), "30");
  CHECK(kept.category == Category::Note, "the note is still a Note", "changed", "Note");
  CHECK(std::string(kept.mnemonic) == "Note", "the note keeps its mnemonic", kept.mnemonic, "Note");
  CHECK(kept.key == 60, "the note keeps its key", num(kept.key), "60");
  CHECK(kept.duration == 46, "the note keeps its sounding duration", num(kept.duration), "46");
  CHECK(kept.deltaTime == 48, "the note keeps its written delta", num(kept.deltaTime), "48");
  CHECK(kept.tick == 0, "the note keeps its tick", num(kept.tick), "0");
  CHECK(kept.offset == 0x102, "the note keeps its byte offset", std::to_string(kept.offset), "258");

  // Every command is encodable, and none claims a byte position: the layout pass owns offsets (the bake
  // is a model edit, not a stream layout).
  const std::vector<Event> baked = bakedEventsOf(melodic);
  CHECK(baked.size() == 14, "fourteen baked events on the melodic track",
        num(static_cast<int>(baked.size())), "14");
  CHECK_EVENTS(baked, "baked track events");
  bool everyOffsetZero = true;
  for (const Event& event : baked) {
    if (event.offset != 0) everyOffsetZero = false;
  }
  CHECK(everyOffsetZero, "a baked event claims no byte offset; a layout pass writes them",
        "an offset was invented", "every offset 0");

  // The drum track is untouched: its 0xEC kit is sequence-resident instrument data the driver reads for
  // itself (akao_instrument_bake.h), so baking attenuation/pan there would duplicate it.
  CHECK(signature(drums.events) == "0xA1/5 0xEC/0 0x30/-", "the drum track is not baked",
        signature(drums.events), "0xA1/5 0xEC/0 0x30/-");

  // THE COUNTS, exactly.
  CHECK(stats.notesConsidered == 3, "three notes with an instrument map were considered",
        num(stats.notesConsidered), "3");
  CHECK(stats.notesBaked == 2, "two notes wrote events", num(stats.notesBaked), "2");
  CHECK(stats.notesNative == 0, "no note was native on FF7's melodic bank", num(stats.notesNative), "0");
  CHECK(stats.volumeEvents == 2, "two volume events", num(stats.volumeEvents), "2");
  CHECK(stats.panEvents == 1, "one pan event", num(stats.panEvents), "1");
  CHECK(stats.reverbEvents == 2, "two reverb events", num(stats.reverbEvents), "2");
  CHECK(stats.envelopeEvents == 9, "five envelope events and then four", num(stats.envelopeEvents), "9");
  CHECK(stats.effectsInherited == 2, "the second and third notes' pan is inherited",
        num(stats.effectsInherited), "2");
  CHECK(stats.effectsUnsupported == 0, "nothing was unsupported", num(stats.effectsUnsupported), "0");
  CHECK(stats.drumTracksSkipped == 1, "the drum track is counted once", num(stats.drumTracksSkipped), "1");
  CHECK(anyDiagnosticContains(stats.diagnostics, "drum mode"),
        "the drum track's scope loss is reported", "no diagnostic", "one naming drum mode");
}

// =============================================================================
// 8. 0xEC is a STATE, not a whole-track property
// =============================================================================

void testDrumModeIsStateNotTrackWide() {
  // A track that is melodic, then drum mode, then melodic again. The melodic notes outside the 0xEC/0xED
  // span must still bake; only the note INSIDE the span is the driver's kit to voice.
  Sequence sequence;
  sequence.tracks.resize(1);
  Track& track = sequence.tracks[0];
  track.offset = 0x20;
  track.events.push_back(controlEvent(0x100, 0, 0xA1, {5}));
  track.events.push_back(noteEvent(0x102, 0, 60, 48, 46));
  track.events.push_back(controlEvent(0x103, 48, 0xEC, {0, 0}));
  track.events.push_back(noteEvent(0x105, 48, 36, 48, 46));
  track.events.push_back(controlEvent(0x106, 96, 0xED, {}));
  track.events.push_back(noteEvent(0x107, 96, 60, 48, 46));

  const InstrumentBakeStats stats = bakeInstrumentModel(sequence, referenceModel(), ff7Profile());

  // Only the FIRST note baked; the drum-mode note wrote nothing; the third note is the same region as the
  // first, so it dedupes to nothing as well.
  CHECK(signature(track.events) ==
            "0xA1/5 0xA3/64 0xAA/20 0xC2/- 0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0x30/- "
            "0xEC/0 0x30/- 0xED/- 0x30/-",
        "only notes outside the 0xEC span are baked", signature(track.events),
        "A1, eight commands, note, DrumOn, note, DrumOff, note");
  CHECK(stats.notesConsidered == 2, "the two melodic notes are considered",
        num(stats.notesConsidered), "2");
  CHECK(stats.notesBaked == 1, "only the first wrote events; the third deduped",
        num(stats.notesBaked), "1");
  CHECK(stats.drumTracksSkipped == 1, "the drum-mode stretch is counted once for the track",
        num(stats.drumTracksSkipped), "1");
}

// =============================================================================
// 8b. Two commands that change the state the bake resolves through
// =============================================================================

void testProgramChangeNoAttackSelectsTheProgram() {
  // 0xF2 is "ProgramChangeNoAttack": the same program selection as 0xA1 with the attack skipped
  // (docs/10 section 10.14). A note after it resolves through the program it selects - and the corpus has
  // 22 of them (docs/11), so treating the program as unchanged would bake the previous instrument's
  // defaults onto those notes.
  Sequence sequence;
  sequence.tracks.resize(1);
  Track& track = sequence.tracks[0];
  track.events.push_back(controlEvent(0x100, 0, 0xA1, {6}));  // program 6 has no map
  track.events.push_back(controlEvent(0x101, 0, 0xF2, {5}));  // program 5 does
  track.events.push_back(noteEvent(0x103, 0, 60, 48, 46));

  const InstrumentBakeStats stats = bakeInstrumentModel(sequence, referenceModel(), ff7Profile());
  CHECK(signature(track.events) ==
            "0xA1/6 0xF2/5 0xA3/64 0xAA/20 0xC2/- 0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0x30/-",
        "a note after 0xF2 is baked with the program 0xF2 selected", signature(track.events),
        "A1 6, F2 5, the eight commands, the note");
  CHECK(stats.notesConsidered == 1, "the note after the F2 is considered", num(stats.notesConsidered), "1");
  CHECK(stats.notesBaked == 1, "and baked", num(stats.notesBaked), "1");
}

void testResetAdsrInvalidatesTheEnvelopeMemory() {
  // 0xB3 ResetAdsr reloads the articulation's own eight envelope fields (player.cpp, CueKind::Adsr), which
  // discards the envelope this bake wrote. The next note must therefore write the region's envelope again
  // rather than deduping against a memory the reset made false. Volume/pan/reverb are NOT part of the
  // reset, so they stay deduped - which is what makes the second run exactly the five envelope commands.
  Sequence sequence;
  sequence.tracks.resize(1);
  Track& track = sequence.tracks[0];
  track.events.push_back(controlEvent(0x100, 0, 0xA1, {5}));
  track.events.push_back(noteEvent(0x102, 0, 60, 96, 94));
  track.events.push_back(controlEvent(0x103, 48, 0xB3, {}));
  track.events.push_back(noteEvent(0x104, 48, 60, 48, 46));

  const InstrumentBakeStats stats = bakeInstrumentModel(sequence, referenceModel(), ff7Profile());
  CHECK(signature(track.events) ==
            "0xA1/5 0xA3/64 0xAA/20 0xC2/- 0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0x30/- "
            "0xB3/- 0xAD/40 0xB7/0 0xB1/50 0xBB/5 0xB2/20 0x30/-",
        "a ResetAdsr makes the next note rewrite the envelope", signature(track.events),
        "eight commands, note, B3, five envelope commands, note");
  CHECK(stats.notesBaked == 2, "both notes wrote events", num(stats.notesBaked), "2");
  CHECK(stats.envelopeEvents == 10, "five envelope events after the reset as well as before",
        num(stats.envelopeEvents), "10");
}

}  // namespace

int main() {
  testVolumeLaw();
  testVolumeWriterDedupsAndRestores();
  testTickArgumentAndOptionalStats();
  testPanReverbInheritAndOverride();
  testEnvelopeFieldByField();
  testNativeUnsupportedAndDrumRows();
  testCanBakeFor();
  testRefusalsWriteNothing();
  testBakeSyntheticTwoTrackSequence();
  testDrumModeIsStateNotTrackWide();
  testProgramChangeNoAttackSelectsTheProgram();
  testResetAdsrInvalidatesTheEnvelopeMemory();

  std::printf("instrument_bake: %d check(s), %d failure(s)\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
