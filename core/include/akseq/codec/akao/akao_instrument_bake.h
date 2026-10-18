// Akao Sequencer — THE BAKE: instrument defaults written into a sequence stream.
//
// =============================================================================
// What this is, and why it exists
// =============================================================================
//
// FF8/FF9 instruments carry per-region volume and envelope fields and per-drum-record attenuation, pan and
// reverb-on (docs/79). FF7's instrument data carries almost none of that, and FF4/FF5/FF6's carries none:
// their instruments are one sample each and their pan/echo/volume are per-track SEQUENCE state. So when
// the output driver is not an FF8/FF9 one, the only way to keep the values is to write them into the
// stream as the driver's own control events at the notes they apply to.
//
// This file is that function, and it is deliberately built on `config::DriverInstrumentProfile` rather
// than on a switch: the profile says which effects need baking for the target driver, and this file knows
// how to write the AKAO VERSION_1_0 commands those effects map to. The two facts stay in two places -
// the table says WHAT, the writer says HOW - so a future FF8 output driver changes one flag in the table
// and nothing here.
//
// THE ONLY WRITABLE STREAM TODAY IS AKAO VERSION_1_0 (the FF7 driver, `Sequence`'s native opcodes). Every
// other driver's profile row declares its own commands, but no encoder for those streams exists in this
// build, and `AkaoInstrumentBaker` therefore REFUSES a profile that is not VERSION_1_0's rather than
// writing FF7 bytes under a SNES name. That refusal is the honest behaviour: a baked FF5 command written
// as an FF7 byte would not sound wrong in this player, and would be wrong the moment the file left it.
//
// =============================================================================
// The three ways a caller uses it
// =============================================================================
//
// 1. A CONVERTER that owns its own event vectors (the FF8/FF9 importers do) calls
//    `appendInstrumentEffectEvents` per note. `InstrumentBakeState` is the per-track "last written" memory
//    that keeps a constant value from becoming one event per note; a converter resets it wherever it
//    resets the channel state at a track handoff.
//
// 2. A DECODED `Sequence` is baked in one call: `bakeInstrumentModel` walks each track, tracks the
//    program and the track's own volume/pan/reverb/envelope state, resolves every note through the model,
//    and inserts the events. This is the instrument tab's "Bake into sequence" action and the headless
//    check; it needs no converter.
//
// 3. A caller that wants to see what would be written can run (2) on a COPY of the sequence and read the
//    stats: the function never invents a "dry run" flag, because a copy is the same evidence without a
//    second code path.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/config/instrument_standard.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::akao {

// =============================================================================
// The per-track "what have I already written" memory, and the event factory
// =============================================================================

// ONE TRACK'S LAST WRITTEN EFFECT VALUES, as the baker's own model of the stream. -1 means "nothing
// written/observed yet", which is different from a real value and is what makes the FIRST note of a track
// emit its defaults even when they happen to equal a default-looking number.
//
// THE ENVELOPE IS REMEMBERED FIELD BY FIELD because the four AKAO commands are independent (0xAD/0xB1/
// 0xBB/0xB2): a region that changes only its release rate must write only 0xB2.
struct InstrumentBakeState {
  int volume = -1;   // the A3 operand last in force, 0..127
  int pan = -1;      // the AA operand last in force, 0..127
  int reverb = -1;   // 0/1, last in force
  bool hasEnvelope = false;
  config::InstrumentEnvelope envelope{};
  int attackMode = -1;  // 0xB7 operand in force: 4 = exponential attack, 0 = linear; -1 unknown

  void reset() noexcept { *this = InstrumentBakeState{}; }
};

// One note's worth of already-resolved values, in the model's units.
struct InstrumentBakeNote {
  std::int32_t tick = 0;
  // Which of the instrument's two representations the values came from: a drum kit's records answer in a
  // different context than a melodic region map (the driver profiles differ per context).
  config::InstrumentKind kind = config::InstrumentKind::Melodic;
  // The effect values, resolved by the caller (a region or a drum record). `pan`/`reverb` of -1 inherit;
  // `hasEnvelope` false leaves the envelope alone.
  config::InstrumentEffectValues values{};
  // The track's CURRENT volume (A3 operand in force at this tick, 0..127) - the base the volume/attenuation
  // byte scales. -1 means "unknown", which the bake reads as 127 (the driver's own initial value), because
  // that is the state a track is in before any A3 arrives.
  int trackVolume = -1;
};

struct InstrumentBakeStats {
  int notesConsidered = 0;
  int notesBaked = 0;       // notes that wrote at least one event
  int notesNative = 0;      // notes whose effects the target driver stores in instrument data: no bytes
  int volumeEvents = 0;
  int panEvents = 0;
  int reverbEvents = 0;
  int envelopeEvents = 0;
  int effectsInherited = 0;  // pan/reverb -1: the bake left the track's state alone
  int effectsUnsupported = 0;  // the target driver has no way to express the effect
  int drumTracksSkipped = 0;  // 0xEC tracks: FF7's kit is native instrument data, nothing to bake
  std::vector<std::string> diagnostics;

  void note(std::string text);
};

// THE EVENT FACTORY, shared by the converters and by the decoded-sequence path so the two cannot emit
// different commands. Appends the events for one note's defaults to `out` (in the order they must be
// encoded), updates `state`, and counts what it wrote.
//
// `kind` selects the melodic or the drum column of the profile: the same driver answers differently in the
// two contexts (FF7's drum kit carries attenuation and pan, its melodic bank carries neither).
//
// `profile` is the TARGET driver's profile. A method whose `storage` is `NativeInstrumentData` or
// `SequenceInstrument` writes no event - the driver's instrument data already carries the value, and
// duplicating it into the stream would be a second source of truth. Only `SequenceEvent` rows are written;
// `Unsupported` rows are counted and skipped.
void appendInstrumentEffectEvents(std::vector<Event>& out, std::int32_t tick,
                                  const InstrumentBakeNote& note,
                                  config::InstrumentKind kind, InstrumentBakeState& state,
                                  const config::DriverInstrumentProfile& profile,
                                  InstrumentBakeStats* stats = nullptr);

// THE VOLUME OPERAND the bake writes for one note: the track's current A3 value scaled by the FF8
// attenuation/region-volume byte, in the driver's own `raw/128, 0 = unity` law (docs/79 section 79.3.1).
// Rounded and clamped to the driver's 0..127 operand, so a quiet record can never wrap into a loud one.
[[nodiscard]] int bakedVolumeOperand(int trackVolume, int rawScale) noexcept;

// =============================================================================
// Baking a decoded Sequence
// =============================================================================

// Bake every note of `sequence` whose track's program selects an instrument with an FF8/FF9 map in
// `model`. The events are inserted into each track's event list in tick order, before the note they
// belong to, and after any ProgramChange at the same tick (a program change reloads the track's envelope,
// so an envelope event written before it would be discarded by the driver).
//
// WHAT IT DELIBERATELY DOES NOT DO:
//   * it never touches key-split assignment. A region map names SAMPLES, and making a note play a
//     different sample means creating a bank program and an 0xA1 change - that is the converter's job
//     (the FF8/FF9 importers already do it, docs/68 section 6) and is counted as zero here;
//   * it skips a track in FF7 DRUM MODE (0xEC): that kit is sequence-resident instrument data the driver
//     reads for itself, so its attenuation/pan are native and baking them would be duplication. Reverb is
//     the one field the FF7 kit cannot carry, and it is reported as a known scope loss rather than
//     approximated per note (docs/79 section 79.7.3);
//   * it writes nothing when `profile.streamWritable` is false: a converter for another driver has its
//     own stream, and this function's bytes are AKAO VERSION_1_0's.
[[nodiscard]] InstrumentBakeStats bakeInstrumentModel(
    Sequence& sequence, const config::InstrumentModel& model,
    const config::DriverInstrumentProfile& profile);

// True when this build can bake for `profile` - i.e. the profile declares a writable stream and that
// stream is AKAO VERSION_1_0's. Exposed so a caller can say WHY the button is disabled instead of
// discovering it from a zero-length stats row.
[[nodiscard]] bool canBakeFor(const config::DriverInstrumentProfile& profile) noexcept;

}  // namespace akseq::codec::akao
