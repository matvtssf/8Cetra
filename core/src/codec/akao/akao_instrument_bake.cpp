// Akao Sequencer — THE BAKE's writer: FF8/FF9 instrument defaults as AKAO VERSION_1_0 control events.
//
// The header (akao_instrument_bake.h) states the problem and the three ways a caller uses this file; this
// file is the HOW. Two facts are deliberately kept apart, and the split is the design:
//
//   * WHAT the target driver needs baked is `config::DriverInstrumentProfile`'s answer, per effect and
//     per melodic/drum context (instrument_standard.h);
//   * HOW to write an effect as an AKAO VERSION_1_0 command is this file's, in one table-free switch of
//     opcodes.
//
// Every command written here is the driver's own and carries its own operand, taken from the model in the
// model's units:
//
//   OUT (config::InstrumentEffect)  AKAO VERSION_1_0 command                 operand
//   Volume                          `0xA3 Volume`                            track volume scaled by the
//                                                                            record/region byte (raw/128,
//                                                                            0 = unity; docs/79 79.3.1)
//   Pan                             `0xAA Pan`                               the model's 0..127 pan, the
//                                                                            same units the driver's `AA`
//                                                                            handler stores (docs/79 79.3.2)
//   Reverb                          `0xC2 ReverbOn` / `0xC3 ReverbOff`       none
//   AttackRate                      `0xAD AttackRate` + `0xB7 AttackMode`    bits 0..6 of `attack`, then
//                                                                            4 for bit 7 set else 0;
//                                                                            the driver composes ADSR1
//                                                                            bit 15 from `mode & 4`
//                                                                            (akao_bank.cpp
//                                                                            adsrFromFields)
//   SustainRate                     `0xB1 SustainRate`                       the model's 0..127 byte
//   SustainMode                     `0xBB SustainMode`                       the model's byte, 0/3/5/7
//                                                                            passed through unchanged (the
//                                                                            driver reads ADSR2 bits 15/14
//                                                                            from bits 2/1)
//   ReleaseRate                     `0xB2 ReleaseRate`                       the model's 0..31 byte
//
// THE KEY SPLIT IS NOT WRITTEN HERE, and that is the header's decision rather than an omission: a region
// map names SAMPLES, and making a note play a different sample means creating a bank program and an
// `0xA1` program change, which is the FF8/FF9 importers' job (docs/68 section 6). The profile row exists
// only so the instrument tab can say so; this file counts zero for it.
//
// Byte layout: `Event` stores the opcode BYTE and the operand bytes exactly as the encoder writes them -
// `emit()` in akao_encode.cpp writes `e.opcode` then `e.raw[0 .. operandBytes-1]` - so a wrong operand
// count is not cosmetic, it desynchronises the decoder's walk. The factories below therefore set the
// width together with the opcode, and `offset` is left 0: byte positions belong to a layout pass
// (`layoutImageLessSequence`, akako_encode.h), and a bake that invented offsets would collide with the
// events it is inserted among.

#include "akseq/codec/akao/akao_instrument_bake.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// The bake refuses any profile that is not the stream this build writes, and the version it checks is the
// registry's rather than a hard-coded id (see canBakeFor).
#include "akseq/config/driver.h"

namespace akseq::codec::akao {
namespace {

// =============================================================================
// The commands and their operand ranges
// =============================================================================

// One constant per opcode written by this file. Named because the tests and the profile's `carrier`
// strings quote the same bytes, and a bare 0xB1 in a push_back is the kind of number that is edited once
// and never checked again.
constexpr std::uint8_t kOpProgramChange = 0xA1;
constexpr std::uint8_t kOpProgramChangeNoAttack = 0xF2;
constexpr std::uint8_t kOpVolume = 0xA3;
constexpr std::uint8_t kOpPan = 0xAA;
constexpr std::uint8_t kOpResetAdsr = 0xB3;
constexpr std::uint8_t kOpAttackRate = 0xAD;
constexpr std::uint8_t kOpAttackMode = 0xB7;
constexpr std::uint8_t kOpSustainRate = 0xB1;
constexpr std::uint8_t kOpSustainMode = 0xBB;
constexpr std::uint8_t kOpReleaseRate = 0xB2;
constexpr std::uint8_t kOpReverbOn = 0xC2;
constexpr std::uint8_t kOpReverbOff = 0xC3;
constexpr std::uint8_t kOpDrumOn = 0xEC;
constexpr std::uint8_t kOpDrumOff = 0xED;

// THE MNEMONICS THIS FILE PUTS ON ITS EVENTS. Display-only in the model (the encoder writes opcodes, not
// names), but the transcription and the event list read them, so they are named once here rather than
// repeated at each factory call.
constexpr const char* kMnemonicVolume = "Volume";
constexpr const char* kMnemonicPan = "Pan";
constexpr const char* kMnemonicReverbOn = "ReverbOn";
constexpr const char* kMnemonicReverbOff = "ReverbOff";
constexpr const char* kMnemonicAttackRate = "AttackRate";
constexpr const char* kMnemonicAttackMode = "AttackMode";
constexpr const char* kMnemonicSustainRate = "SustainRate";
constexpr const char* kMnemonicSustainMode = "SustainMode";
constexpr const char* kMnemonicReleaseRate = "ReleaseRate";

// The seven-bit operand range. Every command above is a `& 0x7F` field in the driver, and the player masks
// them the same way (`player.cpp`: `volumeOfTrack[t] = e.operand & 0x7F`), so a value outside 0..127 is
// clamped rather than wrapped: a malformed record must never become a LOUDER one (instrument_standard.h,
// `instrumentVolumeGain`).
constexpr int kOperandMin = 0;
constexpr int kOperandMax = 127;

// THE A3 OPERAND IN FORCE BEFORE ANY `0xA3` ARRIVES. The driver's own initial value is 127, and that is
// what an unknown `InstrumentBakeNote::trackVolume` (-1) reads as - not 0, which would silence the track.
constexpr int kDriverInitialVolume = 127;

// THE ENVELOPE FIELD RANGES, from `config::InstrumentEnvelope` (instrument_standard.h):
//   attack      0..127 plus bit 7 as the exponential flag  -> the whole field is 0..255
//   sustainRate 0..127
//   sustainMode 0, 3, 5 or 7 - the driver composes ADSR2's two mode bits from bits 2 and 1
//   releaseRate 0..31 - ADSR2's five bits
// The clamps keep a malformed model value from wrapping a narrower driver field (a release rate of 40 in
// a five-bit field would become 8, a wildly wrong release).
constexpr int kAttackFieldMax = 255;
constexpr int kSustainRateMax = 127;
constexpr int kSustainModeMax = 7;
constexpr int kReleaseRateMax = 31;

// `InstrumentEnvelope::attack`'s bit 7 is the exponential-attack FLAG, not part of the rate
// (instrument_standard.h). The flag travels in `0xB7`'s bit 2, which is the byte `adsrFromFields` composes
// ADSR1 bit 15 from - so 4 means exponential and 0 linear.
constexpr int kAttackExponentialBit = 0x80;
constexpr int kAttackRateMask = 0x7F;
constexpr std::uint8_t kAttackModeExponential = 4;
constexpr std::uint8_t kAttackModeLinear = 0;

// =============================================================================
// The event factories
// =============================================================================

// A control event with NO operand (`0xC2`/`0xC3`), and the fields the decoder fills for such an event -
// so a baked model and a re-decoded one describe the same event, not merely the same bytes.
Event makeControlEvent(std::int32_t tick, std::uint8_t opcode, const char* mnemonic) {
  Event event;
  event.tick = tick;
  event.opcode = opcode;
  event.operandBytes = 0;
  event.category = Category::Control;
  event.mnemonic = mnemonic;
  return event;
}

// A control event with ONE operand. The width is set here, beside the opcode, because the encoder writes
// exactly `1 + operandBytes` bytes and a mismatch desynchronises every reader of the stream.
Event makeControlEvent(std::int32_t tick, std::uint8_t opcode, const char* mnemonic, int operand) {
  Event event = makeControlEvent(tick, opcode, mnemonic);
  event.operandBytes = 1;
  event.raw[0] = static_cast<std::uint8_t>(operand);
  // The convenience fields the decoder also fills for a one-operand opcode (akao_seq.cpp: `e.operand =
  // at[0]; e.signedOperand = static_cast<std::int8_t>(at[0])`).
  event.operand = operand;
  event.signedOperand = static_cast<std::int8_t>(event.raw[0]);
  return event;
}

// `state.envelope.attack`'s low seven bits are the rate and its bit 7 is the exponential flag; the flag is
// remembered separately in `state.attackMode` because it is a separate driver operand. This keeps the two
// representations of the same model field in step.
void setRememberedAttack(InstrumentBakeState& state, int rate, int mode) {
  state.envelope.attack = (mode == static_cast<int>(kAttackModeExponential) ? kAttackExponentialBit : 0) |
                          (rate & kAttackRateMask);
  state.attackMode = mode;
}

}  // namespace

// =============================================================================
// InstrumentBakeStats::note - the diagnostics list, and nothing else
// =============================================================================

void InstrumentBakeStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

// =============================================================================
// bakedVolumeOperand - the volume law
// =============================================================================

int bakedVolumeOperand(int trackVolume, int rawScale) noexcept {
  // THE BASE. `-1` is "the caller does not know the track's A3", which the driver's own initial value
  // answers (akao_instrument_bake.h, InstrumentBakeNote::trackVolume); anything else is clamped into the
  // seven-bit range because the operand cannot carry more and a wrapped value would be a different
  // volume, not a louder one.
  const int base =
      std::clamp(trackVolume < 0 ? kDriverInitialVolume : trackVolume, kOperandMin, kOperandMax);
  // THE LAW is `config::instrumentVolumeGain`, the ONE conversion of the record byte to a linear gain
  // (0 = unity, otherwise raw/128 - docs/79 section 79.3.1), so the bake, the UI readout and the tests
  // cannot disagree about what the byte means.
  const double scaled = static_cast<double>(base) * config::instrumentVolumeGain(rawScale);
  // Rounding, not truncation: the driver multiplies by raw/128, so 100 * 127/128 is 99.2 and belongs in
  // the byte as 99 - writing 100 would silently replace the attenuation with unity.
  const long rounded = std::lround(scaled);
  return static_cast<int>(std::clamp<long>(rounded, kOperandMin, kOperandMax));
}

// =============================================================================
// appendInstrumentEffectEvents - one note's defaults as commands
// =============================================================================

void appendInstrumentEffectEvents(std::vector<Event>& out, std::int32_t tick,
                                  const InstrumentBakeNote& note,
                                  config::InstrumentKind kind, InstrumentBakeState& state,
                                  const config::DriverInstrumentProfile& profile,
                                  InstrumentBakeStats* stats) {
  const config::InstrumentEffectValues& values = note.values;

  // A caller that wants no statistics passes nullptr; the tally lambda keeps that out of every branch.
  const auto bump = [stats](int InstrumentBakeStats::*counter) noexcept {
    if (stats != nullptr) ++(stats->*counter);
  };
  bump(&InstrumentBakeStats::notesConsidered);

  // Set by the branches below: at the end they decide whether this note was baked or native. A note that
  // emitted nothing because nothing changed is neither - `notesConsidered` is the only count it reaches.
  bool wroteEvent = false;
  bool sawNativeMethod = false;

  // --- Volume (0xA3) -------------------------------------------------------------------------------
  {
    const config::EffectMethod& method = profile.method(config::InstrumentEffect::Volume, kind);
    if (method.native()) {
      // The driver's instrument data already carries the value; a second copy in the stream would be a
      // second source of truth (akao_instrument_bake.h, appendInstrumentEffectEvents).
      sawNativeMethod = true;
    } else if (method.storage == config::EffectStorage::Unsupported) {
      bump(&InstrumentBakeStats::effectsUnsupported);
    } else {
      const int operand = bakedVolumeOperand(note.trackVolume, values.volume);
      // WHAT IS ALREADY IN FORCE. This is deliberately NOT the operand just computed: if it were, a
      // region would attenuate itself again on every note of the same instrument (100 -> 99 -> 98 ...).
      // `state.volume` is the A3 value this track really holds - seeded from the sequence's own 0xA3, and
      // then held at whatever this writer last put (or confirmed) in force - while `trackVolume` answers
      // for a caller that has not primed the state (a converter at its first note), with -1 meaning the
      // driver's initial 127.
      const int inForce =
          state.volume >= 0
              ? state.volume
              : (note.trackVolume < 0
                     ? kDriverInitialVolume
                     : std::clamp(note.trackVolume, kOperandMin, kOperandMax));
      if (operand != inForce) {
        out.push_back(makeControlEvent(tick, kOpVolume, kMnemonicVolume, operand));
        bump(&InstrumentBakeStats::volumeEvents);
        wroteEvent = true;
      }
      // Absorbed as well as written: the value is in force either way, and the next note must dedupe
      // against it rather than against the sequence's old volume.
      state.volume = operand;
    }
  }

  // --- Pan (0xAA) ----------------------------------------------------------------------------------
  {
    const config::EffectMethod& method = profile.method(config::InstrumentEffect::Pan, kind);
    if (values.pan < 0) {
      // -1 is a REAL ANSWER: inherit the track's pan. It is never zero and never a reason to write.
      bump(&InstrumentBakeStats::effectsInherited);
    } else if (method.native()) {
      sawNativeMethod = true;
    } else if (method.storage == config::EffectStorage::Unsupported) {
      bump(&InstrumentBakeStats::effectsUnsupported);
    } else {
      const int operand = std::clamp(values.pan, kOperandMin, kOperandMax);
      if (operand != state.pan) {
        out.push_back(makeControlEvent(tick, kOpPan, kMnemonicPan, operand));
        bump(&InstrumentBakeStats::panEvents);
        wroteEvent = true;
        state.pan = operand;
      }
    }
  }

  // --- Reverb (0xC2 / 0xC3) ------------------------------------------------------------------------
  {
    const config::EffectMethod& method = profile.method(config::InstrumentEffect::Reverb, kind);
    if (values.reverb < 0) {
      bump(&InstrumentBakeStats::effectsInherited);
    } else if (method.native()) {
      sawNativeMethod = true;
    } else if (method.storage == config::EffectStorage::Unsupported) {
      bump(&InstrumentBakeStats::effectsUnsupported);
    } else {
      const int on = values.reverb == 0 ? 0 : 1;
      if (on != state.reverb) {
        out.push_back(on == 1 ? makeControlEvent(tick, kOpReverbOn, kMnemonicReverbOn)
                              : makeControlEvent(tick, kOpReverbOff, kMnemonicReverbOff));
        bump(&InstrumentBakeStats::reverbEvents);
        wroteEvent = true;
        state.reverb = on;
      }
    }
  }

  // --- The envelope --------------------------------------------------------------------------------
  //
  // ONLY when the instrument actually carries one. A neutral record (an FF4-FF7 instrument with no map)
  // must NOT have its envelope baked: the articulation's own envelope is the right one, and writing the
  // struct's zeroes over it would silence the note's attack (instrument_standard.h,
  // InstrumentEffectValues::hasEnvelope).
  //
  // `state.hasEnvelope` is the WRITER's memory of an envelope already in force. It is updated only after
  // all four fields have been written, so the first note of a track writes all of them rather than
  // deduping the untouched remainder against the struct's defaults.
  if (values.hasEnvelope) {
    const config::InstrumentEnvelope& envelope = values.envelope;
    bool everyRowWritten = true;

    // --- attack: two driver operands from one model field ---
    {
      const config::EffectMethod& method =
          profile.method(config::InstrumentEffect::AttackRate, kind);
      if (method.native()) {
        sawNativeMethod = true;
        everyRowWritten = false;
      } else if (method.storage == config::EffectStorage::Unsupported) {
        bump(&InstrumentBakeStats::effectsUnsupported);
        everyRowWritten = false;
      } else {
        const int attack = std::clamp(envelope.attack, 0, kAttackFieldMax);
        const int rate = attack & kAttackRateMask;
        const int mode = (attack & kAttackExponentialBit) != 0 ? kAttackModeExponential
                                                               : kAttackModeLinear;
        // The rate and the shape are compared INDEPENDENTLY: a record that changes only one of them
        // must write only the command that carries it.
        if (!state.hasEnvelope || (state.envelope.attack & kAttackRateMask) != rate) {
          out.push_back(makeControlEvent(tick, kOpAttackRate, kMnemonicAttackRate, rate));
          bump(&InstrumentBakeStats::envelopeEvents);
          wroteEvent = true;
        }
        if (state.attackMode != mode) {
          out.push_back(makeControlEvent(tick, kOpAttackMode, kMnemonicAttackMode, mode));
          bump(&InstrumentBakeStats::envelopeEvents);
          wroteEvent = true;
        }
        setRememberedAttack(state, rate, mode);
      }
    }

    // --- sustain rate (0xB1) ---
    {
      const config::EffectMethod& method =
          profile.method(config::InstrumentEffect::SustainRate, kind);
      if (method.native()) {
        sawNativeMethod = true;
        everyRowWritten = false;
      } else if (method.storage == config::EffectStorage::Unsupported) {
        bump(&InstrumentBakeStats::effectsUnsupported);
        everyRowWritten = false;
      } else {
        const int rate = std::clamp(envelope.sustainRate, 0, kSustainRateMax);
        if (!state.hasEnvelope || state.envelope.sustainRate != rate) {
          out.push_back(makeControlEvent(tick, kOpSustainRate, kMnemonicSustainRate, rate));
          bump(&InstrumentBakeStats::envelopeEvents);
          wroteEvent = true;
        }
        state.envelope.sustainRate = rate;
      }
    }

    // --- sustain mode (0xBB) ---
    {
      const config::EffectMethod& method =
          profile.method(config::InstrumentEffect::SustainMode, kind);
      if (method.native()) {
        sawNativeMethod = true;
        everyRowWritten = false;
      } else if (method.storage == config::EffectStorage::Unsupported) {
        bump(&InstrumentBakeStats::effectsUnsupported);
        everyRowWritten = false;
      } else {
        const int mode = std::clamp(envelope.sustainMode, 0, kSustainModeMax);
        // PASSED THROUGH UNCHANGED: the driver composes ADSR2's mode bits from `mode & 4` and `mode & 2`
        // (akao_bank.cpp, adsrFromFields), so the model's 0/3/5/7 already ARE the operand. Remapping
        // them would be this file inventing a translation the format does not have.
        if (!state.hasEnvelope || state.envelope.sustainMode != mode) {
          out.push_back(makeControlEvent(tick, kOpSustainMode, kMnemonicSustainMode, mode));
          bump(&InstrumentBakeStats::envelopeEvents);
          wroteEvent = true;
        }
        state.envelope.sustainMode = mode;
      }
    }

    // --- release rate (0xB2) ---
    {
      const config::EffectMethod& method =
          profile.method(config::InstrumentEffect::ReleaseRate, kind);
      if (method.native()) {
        sawNativeMethod = true;
        everyRowWritten = false;
      } else if (method.storage == config::EffectStorage::Unsupported) {
        bump(&InstrumentBakeStats::effectsUnsupported);
        everyRowWritten = false;
      } else {
        const int rate = std::clamp(envelope.releaseRate, 0, kReleaseRateMax);
        if (!state.hasEnvelope || state.envelope.releaseRate != rate) {
          out.push_back(makeControlEvent(tick, kOpReleaseRate, kMnemonicReleaseRate, rate));
          bump(&InstrumentBakeStats::envelopeEvents);
          wroteEvent = true;
        }
        state.envelope.releaseRate = rate;
      }
    }

    // Only a FULLY writable envelope makes the memory valid; a profile with one native row already owns
    // that field in its instrument data, and this file must not claim to know the rest.
    if (everyRowWritten) state.hasEnvelope = true;
  }

  // --- what this note added up to ---
  if (wroteEvent) {
    bump(&InstrumentBakeStats::notesBaked);
  } else if (sawNativeMethod) {
    // No bytes because the driver keeps the values in its instrument data, not because nothing applied.
    bump(&InstrumentBakeStats::notesNative);
  }
}

// =============================================================================
// canBakeFor - is this profile's stream the one this build writes?
// =============================================================================

bool canBakeFor(const config::DriverInstrumentProfile& profile) noexcept {
  // TWO FACTS, both required. The profile must say that a writer for its stream exists
  // (`streamWritable`), and that stream must be AKAO VERSION_1_0's - because the commands above are
  // VERSION_1_0 opcodes, and a baked FF5 command written as an FF7 byte would sound plausible in this
  // player and be wrong the moment the file left it (akao_instrument_bake.h).
  //
  // The version comes from the DRIVER REGISTRY rather than from the id, so renaming a driver or adding
  // one cannot silently keep the answer: `driverById` is the table the rest of the build reads.
  if (!profile.streamWritable) return false;
  const config::MusicSystemDriver* driver = config::driverById(profile.driverId);
  if (driver == nullptr) return false;
  return config::akaoVersionFamily(driver->akaoVersion) == config::AkaoVersionFamily::Ps1 &&
         driver->akaoVersion == config::AkaoVersion::V1_0;
}

// =============================================================================
// bakeInstrumentModel - a decoded Sequence baked in one call
// =============================================================================

InstrumentBakeStats bakeInstrumentModel(Sequence& sequence, const config::InstrumentModel& model,
                                        const config::DriverInstrumentProfile& profile) {
  InstrumentBakeStats stats;

  // --- the refusals: a diagnostic and not one byte written -----------------------------------------
  if (!canBakeFor(profile)) {
    stats.note("refusing to bake for driver \"" + std::string(profile.driverId) +
               "\": this build writes AKAO VERSION_1_0 (the " + std::string(config::kDefaultDriverId) +
               " driver) and nothing else, so the bake's command bytes would be another format's "
               "opcodes wearing FF7's numbers (akao_instrument_bake.h, canBakeFor)");
    return stats;
  }
  if (sequence.driver != SourceDriver::Akao) {
    // The TARGET is writable, but the MODEL is not AKAO's: `Sequence::driver` says the events carry
    // another engine's opcodes (an NES import's, docs/40), so an 0xA3 inserted here would be interpreted
    // by that engine's player as one of ITS opcodes. A model converted TO AKAO sets the field to Akao
    // (nes_to_akao.cpp), which is the case the bake is for.
    stats.note("refusing to bake: the sequence's events are not AKAO VERSION_1_0 opcodes "
               "(Sequence::driver), so the bake's commands would mean something else in this stream");
    return stats;
  }
  if (model.empty()) {
    stats.note("nothing to bake: the instrument model is empty, so no program selects an instrument "
               "with per-region or per-record defaults");
    return stats;
  }

  // ONE NOTE'S PENDING RUN of events, plus the index of the note they belong to. The index is what makes
  // the placement rule expressible: the events go BEFORE their note (see the insertion below).
  struct PendingRun {
    std::size_t noteIndex = 0;
    std::vector<Event> events;
  };

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    Track& track = sequence.tracks[trackIndex];

    // The per-track "what is already in force" memory. Seeded from the track's own events during the
    // walk below, so a region whose values the sequence already wrote emits nothing.
    InstrumentBakeState state;

    std::vector<PendingRun> pending;
    int program = 0;           // 0xA1's operand; the driver's default before any program change
    int sequenceVolume = -1;   // the track's OWN 0xA3, never a value this bake wrote (see below)
    bool drumMode = false;     // 0xEC DrumOn .. 0xED DrumOff
    bool drumTrackCounted = false;

    // THE ENVELOPE IS KNOWN ONLY FIELD BY FIELD, and `InstrumentBakeState` has one flag. A source 0xAD
    // tells the bake the attack, not the other three fields, so the memory is declared valid only once
    // every field has been observed - otherwise an unobserved field would be "known" as the struct's
    // default and a region value equal to that default would never be written.
    bool sawAttack = false;
    bool sawSustainRate = false;
    bool sawSustainMode = false;
    bool sawReleaseRate = false;
    const auto refreshEnvelopeKnown = [&]() noexcept {
      if (sawAttack && sawSustainRate && sawSustainMode && sawReleaseRate) state.hasEnvelope = true;
    };

    // ONE PASS over the track, in stream order, so every note sees the state as of itself. The events
    // read here are the ones the bake must NOT duplicate - they are what the driver already has.
    for (std::size_t eventIndex = 0; eventIndex < track.events.size(); ++eventIndex) {
      const Event& event = track.events[eventIndex];

      if (event.opcode == kOpProgramChange) {
        program = event.operand;
        continue;
      }
      if (event.opcode == kOpProgramChangeNoAttack) {
        // The same program selection with the attack skipped (docs/10 section 10.14); the instrument a
        // later note resolves to is the same one, so it must move `program` too or the note after it
        // would be baked with the previous instrument's defaults.
        program = event.operand;
        continue;
      }
      if (event.opcode == kOpDrumOn) {
        drumMode = true;
        continue;
      }
      if (event.opcode == kOpDrumOff) {
        drumMode = false;
        continue;
      }
      if (event.opcode == kOpVolume) {
        // `& 0x7F` is the driver's own read (player.cpp, `case 0xA3`), and this is also the A3 value the
        // write side is seeded with, so a region volume is applied to the volume the SEQUENCE composed.
        sequenceVolume = event.operand & kOperandMax;
        state.volume = sequenceVolume;
        continue;
      }
      if (event.opcode == kOpPan) {
        state.pan = event.operand & kOperandMax;
        continue;
      }
      if (event.opcode == kOpReverbOn) {
        state.reverb = 1;
        continue;
      }
      if (event.opcode == kOpReverbOff) {
        state.reverb = 0;
        continue;
      }
      if (event.opcode == kOpResetAdsr) {
        // ResetAdsr reloads the articulation's own eight envelope fields, so nothing this bake wrote is
        // in force any more and the next note must write its defaults again (player.cpp,
        // CueKind::Adsr case 0xB3).
        state.hasEnvelope = false;
        state.attackMode = -1;
        sawAttack = sawSustainRate = sawSustainMode = sawReleaseRate = false;
        continue;
      }
      if (event.opcode == kOpAttackRate) {
        // The field-by-field memory: the command changes ONE field of the envelope in force.
        state.envelope.attack = (state.envelope.attack & kAttackExponentialBit) |
                                (event.operand & kAttackRateMask);
        sawAttack = true;
        refreshEnvelopeKnown();
        continue;
      }
      if (event.opcode == kOpAttackMode) {
        // The driver composes ADSR1's attack-shape bit from `operand & 4`, so the mode IN FORCE is that
        // bit alone; normalising here keeps the dedupe comparison against the model's 0/4 honest.
        const int mode = (event.operand & kAttackModeExponential) != 0 ? kAttackModeExponential
                                                                       : kAttackModeLinear;
        setRememberedAttack(state, state.envelope.attack & kAttackRateMask, mode);
        continue;
      }
      if (event.opcode == kOpSustainRate) {
        state.envelope.sustainRate = event.operand & kSustainRateMax;
        sawSustainRate = true;
        refreshEnvelopeKnown();
        continue;
      }
      if (event.opcode == kOpSustainMode) {
        state.envelope.sustainMode = event.operand & kSustainModeMax;
        sawSustainMode = true;
        refreshEnvelopeKnown();
        continue;
      }
      if (event.opcode == kOpReleaseRate) {
        // The driver's field is ADSR2's five bits: `adsrFromFields` composes `releaseRate & 0x1F`, so the
        // value IN FORCE for a source byte above 31 is those five bits - which is what the model's 0..31
        // release rate is compared against.
        state.envelope.releaseRate = event.operand & kReleaseRateMax;
        sawReleaseRate = true;
        refreshEnvelopeKnown();
        continue;
      }

      // Everything else is music or control this bake does not interpret. Only notes carry defaults.
      if (event.category != Category::Note) continue;
      if (event.key < 0) continue;  // a decoded note always has a key; nothing can be resolved without it

      if (drumMode) {
        // FF7's 0xEC KIT IS SEQUENCE-RESIDENT INSTRUMENT DATA: the driver reads the record for each key
        // itself, so its attenuation and pan are native and baking them would duplicate them. The kit
        // has no reverb bit, and that field is reported as a known scope loss rather than approximated
        // per note (akao_instrument_bake.h; docs/79 section 79.7.3). The count is per TRACK, which is
        // what `drumTracksSkipped` names: a track that enters drum mode is a drum track.
        if (!drumTrackCounted) {
          ++stats.drumTracksSkipped;
          drumTrackCounted = true;
          stats.note("track " + std::to_string(trackIndex + 1) +
                     " is in FF7 drum mode (0xEC): its kit is sequence-resident instrument data, so "
                     "attenuation and pan are native and the 0xEC kit has no reverb bit to bake "
                     "(docs/79 section 79.7.3)");
        }
        continue;
      }

      const config::Instrument* instrument = model.instrumentForProgram(program);
      if (instrument == nullptr) continue;
      // ONLY AN INSTRUMENT WITH A MAP HAS DEFAULTS TO BAKE. An FF4-FF7 instrument is one sample over the
      // whole keyboard and carries nothing here, so considering its notes would only pad the counts.
      const bool carriesDefaults =
          !instrument->regions.empty() ||
          (instrument->kind == config::InstrumentKind::Drum && !instrument->drumRecords.empty());
      if (!carriesDefaults) continue;

      InstrumentBakeNote baked;
      baked.tick = event.tick;
      // The kind that resolved the values, not a caller's guess: `effectValuesForNote` reads a kit's
      // records for a Drum instrument and its region map otherwise, and the profile answers per context
      // (akao_instrument_bake.h, InstrumentBakeNote::kind).
      baked.kind = instrument->kind;
      baked.values = config::effectValuesForNote(*instrument, event.key);
      // THE TRACK'S OWN VOLUME, not the last operand this bake wrote. Scaling by our own write would
      // compound the attenuation once per note of the same instrument (100 -> 99 -> 98 ...); the region
      // byte is a property of the note, applied to the volume the sequence composed.
      baked.trackVolume = sequenceVolume;

      std::vector<Event> events;
      appendInstrumentEffectEvents(events, event.tick, baked, instrument->kind, state, profile,
                                   &stats);
      if (!events.empty()) pending.push_back(PendingRun{eventIndex, std::move(events)});
    }

    // --- insertion -------------------------------------------------------------------------------
    //
    // THE HEADER'S RULE: "before the note they belong to, and after any ProgramChange at the same tick".
    // Inserting AT the note's own index satisfies both: the track is in non-decreasing tick order, so
    // every event at the note's tick that precedes the note - including an 0xA1 that selects the
    // instrument - is already before the insertion point, and the note itself is after it. A ProgramChange
    // written after these events would reload the envelope and discard an 0xAD/0xB1/0xBB/0xB2 just
    // written, which is exactly what the header warns about.
    //
    // The runs go in from the END so the indexes recorded by the walk stay valid: inserting at one index
    // moves only the events after it, and those belong to runs already placed.
    for (auto run = pending.rbegin(); run != pending.rend(); ++run) {
      if (run->noteIndex > track.events.size()) continue;  // defensive: the walk recorded a live index
      track.events.insert(track.events.begin() + static_cast<std::ptrdiff_t>(run->noteIndex),
                          run->events.begin(), run->events.end());
    }
  }

  return stats;
}

}  // namespace akseq::codec::akao
