// Akao Sequencer — the MIDI-import target capability table (docs/153 §153.2 / docs/120 H0).
//
// The rows below are DATA, reviewed against docs/77's matrix. The importer reads them; the tests pin the
// cells the import decisions depend on. Nothing here is a guess about playback: a family is Native only when
// the model's opcode is the target's own command, and Translated only where a writer's translation is
// measured (docs/77 §4 / docs/83 §5).

#include "akseq/config/target_effects.h"

#include "akseq/config/driver.h"

#include <string_view>

namespace akseq::config {
namespace {

constexpr void setSupport(TargetEffectCapabilities& capabilities, MidiEffectFamily family,
                          EffectSupport support) noexcept {
  capabilities.support[static_cast<std::size_t>(family)] = support;
}

constexpr void setAll(TargetEffectCapabilities& capabilities, EffectSupport support) noexcept {
  for (EffectSupport& value : capabilities.support) value = support;
}

constexpr TargetEffectCapabilities baseRow(std::string_view driverId, const char* citation) noexcept {
  TargetEffectCapabilities capabilities{};
  capabilities.driverId = driverId;
  capabilities.citation = citation;
  setAll(capabilities, EffectSupport::Dropped);
  return capabilities;
}

// The PlayStation AKAO family (ff7/ff8/ff9): the model's home vocabulary, so almost everything is Native.
constexpr TargetEffectCapabilities makePs1Row(std::string_view driverId, const char* citation) noexcept {
  TargetEffectCapabilities capabilities = baseRow(driverId, citation);
  setSupport(capabilities, MidiEffectFamily::Levels, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Expression, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Pan, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Balance, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Velocity, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::PitchBend, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::PitchSlide, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Vibrato, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::VibratoDepthSlide, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tremolo, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::PanLfo, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Adsr, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::SustainPedal, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::Legato, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::ReverbSend, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tuning, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::ProgramChange, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::BankSelect, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::DrumKit, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::KeySplit, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::CountedLoop, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::SongLoop, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Meter, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Markers, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tempo, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::TempoSlide, EffectSupport::Native);
  return capabilities;
}

// The AKAO SNES family (ff4 V1 / ff5 V3 / ff6 V4 / ct / rd / sd2 / sd3 / smrpg). The three generations
// differ enough that the support level is decided per generation rather than per target id.
enum class SnesFlavor : std::uint8_t { V1, V3, V4 };

constexpr TargetEffectCapabilities makeSnesRow(std::string_view driverId, SnesFlavor flavor,
                                               const char* citation) noexcept {
  TargetEffectCapabilities capabilities = baseRow(driverId, citation);
  setSupport(capabilities, MidiEffectFamily::Levels, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Expression, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Pan, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Velocity, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::PitchBend, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::PitchSlide, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Vibrato, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Tremolo, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::PanLfo, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::SustainPedal, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::Legato, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::ReverbSend, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::ProgramChange, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::BankSelect, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::DrumKit, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::KeySplit, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::SongLoop, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Markers, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tempo, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::TempoSlide, EffectSupport::Translated);
  switch (flavor) {
    case SnesFlavor::V1:
      // FF4: no ADSR command at all (GAIN envelopes), no pan LFO delay, no standing tuning, and the loop
      // writer currently writes an infinite loop with the count discarded (docs/87 §5, docs/77 §1).
      setSupport(capabilities, MidiEffectFamily::Tremolo, EffectSupport::Translated);
      setSupport(capabilities, MidiEffectFamily::Adsr, EffectSupport::Baked);
      setSupport(capabilities, MidiEffectFamily::GainEnvelope, EffectSupport::Native);
      setSupport(capabilities, MidiEffectFamily::Tuning, EffectSupport::Dropped);
      setSupport(capabilities, MidiEffectFamily::CountedLoop, EffectSupport::Baked);
      setSupport(capabilities, MidiEffectFamily::PitchSlide, EffectSupport::Translated);
      setSupport(capabilities, MidiEffectFamily::PanLfo, EffectSupport::Translated);
      // FF4's vibrato is an absolute, unipolar pitch-register offset, not a cents range: no single
      // cents-per-unit value exists, and 0 marks "do not derive a depth from cents" (docs/32 §2.1).
      capabilities.vibrato.centsPerDepthUnit = 0.0;
      break;
    case SnesFlavor::V3:
      // FF5: no slur command (the held-note class suppresses KOFF), ADSR commands exist, V3 has no echo
      // FIR-count law to preserve; the counted bracket is re-folded by the writer from expanded passes
      // (docs/44 §5, docs/83 §5).
      setSupport(capabilities, MidiEffectFamily::Adsr, EffectSupport::Native);
      setSupport(capabilities, MidiEffectFamily::CountedLoop, EffectSupport::Baked);
      setSupport(capabilities, MidiEffectFamily::Tuning, EffectSupport::Dropped);
      setSupport(capabilities, MidiEffectFamily::PanLfo, EffectSupport::Translated);
      capabilities.pitchSlideLengthMaxTicks = 255;
      break;
    case SnesFlavor::V4:
      // FF6: real slur arm ($E4; the off and the legato commands are stubs, docs/49 §8), native counted
      // loops ($E2/$E3), a native tremolo, NO pan LFO command, and no pan-LFO delay anywhere.
      setSupport(capabilities, MidiEffectFamily::Adsr, EffectSupport::Native);
      setSupport(capabilities, MidiEffectFamily::Tremolo, EffectSupport::Native);
      setSupport(capabilities, MidiEffectFamily::PanLfo, EffectSupport::Dropped);
      setSupport(capabilities, MidiEffectFamily::Legato, EffectSupport::Translated);
      setSupport(capabilities, MidiEffectFamily::Tuning, EffectSupport::Translated);
      setSupport(capabilities, MidiEffectFamily::CountedLoop, EffectSupport::Native);
      break;
  }
  // THE RATE LAW IS NOT THE AKAO LAW ON ANY SNES GENERATION, and the depth law differs per generation
  // too (docs/32 §2.1, docs/50 §2.1a). A row that cannot answer "how many cents is depth N" must say so
  // with 0 rather than inherit the PlayStation value, or the modal would derive a wrong operand.
  capabilities.vibrato.akaoRateLaw = false;
  capabilities.tremolo.akaoRateLaw = false;
  if (flavor == SnesFlavor::V3) {
    capabilities.vibrato.centsPerDepthUnit = 0.0;  // V3 depth is a pitch multiplier (docs/44 §5)
  }
  if (flavor == SnesFlavor::V4) {
    // FF6: f = 102.63/op2 Hz and amplitude = 0.783*(op3&63) cents p-p (docs/50 §2.1a/§2.2).
    capabilities.vibrato.centsPerDepthUnit = 0.783;
    capabilities.vibrato.depthMax = 63;
    capabilities.vibrato.bit7SelectsLargeRange = false;  // six-bit depth, no range bit
    capabilities.tremolo.bit7SelectsLargeRange = false;
  }
  return capabilities;
}

// FFX / Square PS2 (docs/123, docs/144): a PlayStation-class chip with a different writer. The writer
// encodes instant 0xA4 only, has no LFO/ADSR/fade encoders, writes the sustain pedal as 0x3C, and per-track
// reverb send as 0x60/0x61.
constexpr TargetEffectCapabilities makeFfxRow() noexcept {
  TargetEffectCapabilities capabilities = baseRow("ffx", "docs/144 §144.7-8; docs/123; docs/153 §153.3");
  setSupport(capabilities, MidiEffectFamily::Levels, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Expression, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Pan, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Velocity, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::PitchBend, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::PitchSlide, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::SustainPedal, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::ReverbSend, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Tuning, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::ProgramChange, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::BankSelect, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::DrumKit, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::KeySplit, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::SongLoop, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Meter, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Markers, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tempo, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::TempoSlide, EffectSupport::Translated);
  capabilities.vibratoDelayMaxTicks = 255;  // 0x47 delay is a tick count on this driver (docs/144)
  return capabilities;
}

// Impulse Tracker (docs/140/141). The .it writer is the translation layer; it expands counted loops and
// drops 0xA4 slides, so those are Baked here rather than promised. LFO depth is its own 4y/y law.
constexpr TargetEffectCapabilities makeItRow() noexcept {
  TargetEffectCapabilities capabilities = baseRow("it", "docs/140 §4-5; docs/141 §3/§5; docs/153 §153.3");
  setSupport(capabilities, MidiEffectFamily::Levels, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Expression, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Pan, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Velocity, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::PitchBend, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Vibrato, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Tremolo, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::PanLfo, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Adsr, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::SustainPedal, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::Legato, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Portamento, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::ProgramChange, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::BankSelect, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::DrumKit, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::KeySplit, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::CountedLoop, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::SongLoop, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Markers, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tempo, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::TempoSlide, EffectSupport::Baked);
  // IT's vibrato/tremolo depth is 1/64 semitone per unit (Hxy: 4y), measured in docs/140 §4.
  capabilities.vibrato.centsPerDepthUnit = 6.25;  // one IT unit = 1/64 st = 1.5625 c; Hxy depth is 4 units
  capabilities.vibrato.bit7SelectsLargeRange = false;
  capabilities.vibrato.formCount = 4;  // sine / ramp / square / random
  // IT's rate is x*BPM/160 (a tempo-relative law), not the AKAO clock: a Hz value cannot be converted
  // through the AKAO formula, so the calibration answers "not derivable".
  capabilities.vibrato.akaoRateLaw = false;
  capabilities.tremolo.akaoRateLaw = false;
  return capabilities;
}

// The N-SPC family (ActRaiser 1/2, Super Mario World). Their writers accept same-game sources only
// (docs/132 §... "the AKAO writers refuse them by name"); a MIDI-derived AKAO model is not a same-game
// source, so nothing is promised until a bridge lands.
// THE GAMECUBE DSP TARGET IS PLAYBACK-ONLY IN THIS BUILD (`builtin_outputs.cpp`'s `GcOutput`, 2026-11-14,
// docs/194; docs/217). The driver exists so a `gc` session routes to the GC engine instead of falling back to the
// PS1 path, but its export is a named refusal - so its row promises nothing a MIDI import could target, and says
// why. `tests/target_effects.cpp` requires every registered output driver to have a row; the GC driver landed
// without one on 2026-11-14 and this test had been red since.
constexpr TargetEffectCapabilities makeGcRow() noexcept {
  TargetEffectCapabilities capabilities =
      baseRow("gc", "docs/194 §194.13; docs/217; builtin_outputs.cpp GcOutput (playback engine)");
  capabilities.midiImportNote =
      "the GameCube DSP target is a PLAYBACK engine in this build; writing a GCJ1 set is a separate increment";
  return capabilities;
}

// XENOGEARS SMD/WDS is likewise a PLAYBACK-only output target in this build (`builtin_outputs.cpp`
// XgOutput, 2026-12-18): the imported song keeps its own WDS bank and now plays through the xgpsx
// catalogue row (OneToOne allocation), while a native XG PSF writer is still pending. Its row promises
// nothing a MIDI import could target and says why.
constexpr TargetEffectCapabilities makeXgRow() noexcept {
  TargetEffectCapabilities capabilities =
      baseRow("xgpsx", "docs/243; builtin_outputs.cpp XgOutput (playback driver)");
  capabilities.midiImportNote =
      "the Xenogears SMD/WDS target is a PLAYBACK driver in this build; writing an XG PSF is a separate increment";
  return capabilities;
}

// CAPCOM SNES V3 one output target (docs/237/238): the registered writer is still a pending stub, so
// its row promises nothing a MIDI import could target. It exists so every registered output driver has
// a capability row (`tests/target_effects.cpp` asserts that coverage).
constexpr TargetEffectCapabilities makeCapcomV3Row() noexcept {
  TargetEffectCapabilities capabilities =
      baseRow("capcomv3", "docs/237; docs/238; builtin_outputs.cpp PendingSnesOutputDriver");
  capabilities.midiImportNote =
      "the Capcom SNES V3 target writer is still pending; the row documents the refusal";
  return capabilities;
}

constexpr TargetEffectCapabilities makeKonamiSnesRow() noexcept {
  TargetEffectCapabilities capabilities =
      baseRow("konamisnes", "docs/252; builtin_outputs.cpp PendingSnesOutputDriver");
  capabilities.midiImportNote =
      "the Konami SNES target writer is still pending; playback-only target";
  return capabilities;
}

constexpr TargetEffectCapabilities makeNSpcRow(std::string_view driverId, const char* citation) noexcept {
  TargetEffectCapabilities capabilities = baseRow(driverId, citation);
  setSupport(capabilities, MidiEffectFamily::Markers, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tempo, EffectSupport::Baked);
  capabilities.midiImportNote =
      "N-SPC targets accept same-game sources only (docs/132); the MIDI import cannot target this driver yet";
  return capabilities;
}

// The NINTENDO 64 MML sequence writer + anchor passthrough (docs/165-170, docs/167 §167.10,
// docs/168 §168.11.4). The writer emits the source language's own commands: channel volume/pan/bend/
// vibrato/legato/reverb-send/tempo are real commands; ADSR, drum kits and key splits live in the BANK, not
// the sequence, so they are Baked from the transcode side; the static pitch-slide approximation, tempo
// steps, and the constructs the writer counts as dropped (tremolo, fades, branches, chords on one layer)
// are stated rather than promised. Byte identity is never claimed; only the source-bytes anchor passes
// bytes through unchanged.
constexpr TargetEffectCapabilities makeN64Row() noexcept {
  TargetEffectCapabilities capabilities =
      baseRow("n64", "docs/167 §167.10; docs/168 §168.11.4; docs/165 §6; docs/166 §5");
  setSupport(capabilities, MidiEffectFamily::Levels, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Expression, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Pan, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Velocity, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::PitchBend, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::PitchSlide, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Vibrato, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::VibratoDepthSlide, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::Tremolo, EffectSupport::Dropped);
  setSupport(capabilities, MidiEffectFamily::PanLfo, EffectSupport::Dropped);
  setSupport(capabilities, MidiEffectFamily::Adsr, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::SustainPedal, EffectSupport::Dropped);
  setSupport(capabilities, MidiEffectFamily::Legato, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Portamento, EffectSupport::Translated);
  setSupport(capabilities, MidiEffectFamily::ReverbSend, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tuning, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::ProgramChange, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::BankSelect, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::DrumKit, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::KeySplit, EffectSupport::Baked);
  setSupport(capabilities, MidiEffectFamily::CountedLoop, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::SongLoop, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Meter, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Markers, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::Tempo, EffectSupport::Native);
  setSupport(capabilities, MidiEffectFamily::TempoSlide, EffectSupport::Baked);
  capabilities.midiImportNote =
      "N64 MML writes the song program only; its bank/set is the user's original container (docs/167 §167.10)";
  return capabilities;
}

constexpr std::array<TargetEffectCapabilities, 25> makeTargetEffects() noexcept {
  std::array<TargetEffectCapabilities, 25> table{};
  std::size_t index = 0;

  table[index] = makePs1Row("ff7", "docs/77 §1-2; docs/143 §3-8; docs/153 §153.3");
  table[index].midiImportNote = "";
  ++index;

  TargetEffectCapabilities ff8 = makePs1Row("ff8", "docs/77 §1-2; docs/83 §5; docs/153 §153.3");
  setSupport(ff8, MidiEffectFamily::KeySplit, EffectSupport::Native);
  setSupport(ff8, MidiEffectFamily::Tuning, EffectSupport::Translated);
  setSupport(ff8, MidiEffectFamily::Legato, EffectSupport::Translated);  // CC real, CD no-op
  setSupport(ff8, MidiEffectFamily::DrumKit, EffectSupport::Translated);
  table[index++] = ff8;

  TargetEffectCapabilities ff9 = makePs1Row("ff9", "docs/77 §1-2; docs/83 §5; docs/153 §153.3");
  setSupport(ff9, MidiEffectFamily::KeySplit, EffectSupport::Native);
  setSupport(ff9, MidiEffectFamily::Tuning, EffectSupport::Translated);
  setSupport(ff9, MidiEffectFamily::Legato, EffectSupport::Native);  // CC and CD both real (measured)
  setSupport(ff9, MidiEffectFamily::DrumKit, EffectSupport::Translated);
  ff9.vibrato.formCount = 8;  // V3.2's per-document LFO table holds 8 usable forms (docs/71)
  table[index++] = ff9;

  table[index++] = makeSnesRow("ff4", SnesFlavor::V1, "docs/77 §1; docs/87 §5; docs/32 §2.1");
  table[index++] = makeSnesRow("ff5", SnesFlavor::V3, "docs/77 §1; docs/83 §5; docs/44 §5");
  table[index++] = makeSnesRow("ff6", SnesFlavor::V4, "docs/77 §1; docs/49 §8; docs/50 §2");
  table[index++] = makeSnesRow("ct", SnesFlavor::V4, "docs/77 §1; docs/94; docs/153 §153.3");
  table[index++] = makeSnesRow("rd", SnesFlavor::V3, "docs/77 §1; docs/137");
  table[index++] = makeSnesRow("sd2", SnesFlavor::V3, "docs/77 §1; docs/133");
  table[index++] = makeSnesRow("sd3", SnesFlavor::V3, "docs/77 §1; docs/133");
  table[index++] = makeSnesRow("smrpg", SnesFlavor::V3, "docs/77 §1; docs/133");
  table[index++] = makeSnesRow("lufia1", SnesFlavor::V3, "docs/179");
  table[index++] = makeSnesRow("lufia2", SnesFlavor::V3, "docs/179");
  table[index++] = makeNSpcRow("actraiser", "docs/132");
  table[index++] = makeGcRow();
  table[index++] = makeNSpcRow("actraiser2", "docs/132");
  table[index++] = makeNSpcRow("smw", "docs/132");
  table[index++] = makeNSpcRow("alttp", "docs/132");
  table[index++] = makeNSpcRow("konaminspc", "docs/252");
  table[index++] = makeFfxRow();
  table[index++] = makeItRow();
  table[index++] = makeN64Row();
  table[index++] = makeXgRow();
  table[index++] = makeCapcomV3Row();
  table[index++] = makeKonamiSnesRow();
  return table;
}

constexpr std::array<TargetEffectCapabilities, 25> kTargetEffects = makeTargetEffects();

}  // namespace

const TargetEffectCapabilities* targetEffectCapabilities(std::string_view outputDriverId) noexcept {
  for (const TargetEffectCapabilities& row : kTargetEffects) {
    if (row.driverId == outputDriverId) return &row;
  }
  return nullptr;
}

EffectSupport supportFor(const TargetEffectCapabilities& capabilities, MidiEffectFamily family) noexcept {
  return capabilities.support[static_cast<std::size_t>(family)];
}

bool supportsNative(const TargetEffectCapabilities& capabilities, MidiEffectFamily family) noexcept {
  const EffectSupport support = supportFor(capabilities, family);
  return support == EffectSupport::Native || support == EffectSupport::Translated;
}

TargetVoiceBudget targetVoiceBudget(std::string_view outputDriverId) noexcept {
  TargetVoiceBudget budget;
  const MusicSystemDriver* driver = driverById(outputDriverId);
  if (driver == nullptr) return budget;
  budget.voices = driver->budget.channels;
  budget.maxTracks = driver->budget.maxTracks;
  // One-to-one includes the release-alternation variant: a track still owns its own voice slot, the driver
  // only moves a ringing release out of the way. Only LowestPriority packs independent tracks onto voices.
  budget.oneToOne = driver->allocation != ChannelAllocation::LowestPriority;
  return budget;
}

const char* midiEffectFamilyName(MidiEffectFamily family) noexcept {
  switch (family) {
    case MidiEffectFamily::Levels: return "levels";
    case MidiEffectFamily::Expression: return "expression";
    case MidiEffectFamily::Pan: return "pan";
    case MidiEffectFamily::Balance: return "balance";
    case MidiEffectFamily::Velocity: return "velocity";
    case MidiEffectFamily::Aftertouch: return "aftertouch";
    case MidiEffectFamily::PitchBend: return "pitch-bend";
    case MidiEffectFamily::PitchSlide: return "pitch-slide";
    case MidiEffectFamily::Vibrato: return "vibrato";
    case MidiEffectFamily::VibratoDepthSlide: return "vibrato-depth-slide";
    case MidiEffectFamily::Tremolo: return "tremolo";
    case MidiEffectFamily::PanLfo: return "pan-lfo";
    case MidiEffectFamily::Adsr: return "adsr";
    case MidiEffectFamily::GainEnvelope: return "gain-envelope";
    case MidiEffectFamily::SustainPedal: return "sustain-pedal";
    case MidiEffectFamily::Legato: return "legato";
    case MidiEffectFamily::Portamento: return "portamento";
    case MidiEffectFamily::ReverbSend: return "reverb-send";
    case MidiEffectFamily::Tuning: return "tuning";
    case MidiEffectFamily::ProgramChange: return "program-change";
    case MidiEffectFamily::BankSelect: return "bank-select";
    case MidiEffectFamily::DrumKit: return "drum-kit";
    case MidiEffectFamily::KeySplit: return "key-split";
    case MidiEffectFamily::CountedLoop: return "counted-loop";
    case MidiEffectFamily::SongLoop: return "song-loop";
    case MidiEffectFamily::Meter: return "meter";
    case MidiEffectFamily::Markers: return "markers";
    case MidiEffectFamily::Tempo: return "tempo";
    case MidiEffectFamily::TempoSlide: return "tempo-slide";
    case MidiEffectFamily::Count: break;
  }
  return "unknown";
}

const char* effectSupportName(EffectSupport support) noexcept {
  switch (support) {
    case EffectSupport::Native: return "native";
    case EffectSupport::Translated: return "translated";
    case EffectSupport::Baked: return "baked";
    case EffectSupport::Dropped: return "dropped";
  }
  return "unknown";
}

}  // namespace akseq::config
