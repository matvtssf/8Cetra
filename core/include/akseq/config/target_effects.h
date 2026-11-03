// Akao Sequencer — the MIDI-import TARGET CAPABILITY TABLE (docs/151 §151.2, docs/120 H0 seed).
//
// WHY THIS EXISTS. The MIDI importer can now offer the user a choice per effect family — use the target
// driver's own feature, bake the movement into levels/notes, or drop it. That offer must be based on what
// the TARGET can actually carry, not on a guess: the target's own opcodes, operand ranges and physical laws
// differ per driver (a PlayStation `0xB5` depth is not an S-DSP `$C9` depth, and an FF4 `$D8` is unipolar in
// pitch-register units while the model's vibrato is bipolar in cents). This file is the machine-readable
// half of docs/77's matrix: per target id, per effect family, the support level plus the operand laws the
// importer needs to derive a value.
//
// WHAT IT IS NOT. It does not decide playback or export — the driver writers and the Player do that. It
// answers "may the import modal offer the native form, and if so with what limits?". The fallback for an
// unknown target is the caller's: the modal must treat a null table as "bake everything, say so".
//
// EVIDENCE. Every row carries `citation` (the doc section the support levels came from) and, where a target
// is not a usable MIDI import destination yet, `midiImportNote` says why. The data is deliberately
// conservative where docs disagree: a family is only `Native` when the model's opcode is the target's own
// opcode (the PlayStation family) or the target's writer has a measured translation to its own command
// (docs/77 §4, docs/83 §5).
//
// CMake note: this table is data, not a registry. It is allowed to be a plain constexpr array because every
// row is reviewed by a test (tests/target_effects.cpp) that pins the cells the importer depends on.

#ifndef AKSEQ_CONFIG_TARGET_EFFECTS_H
#define AKSEQ_CONFIG_TARGET_EFFECTS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace akseq::config {

// The effect families the MIDI importer can ask about. One enumerator per QUESTION the modal can present,
// not one per opcode: "vibrato" covers arm/depth/off, "vibrato depth slide" is separate because only the
// PlayStation family has a depth-slide command, and "counted loop" is separate from "song loop" because
// several writers can only loop the whole song.
enum class MidiEffectFamily : std::uint8_t {
  Levels = 0,          // 0xA3 track volume + 0xA9 fade
  Expression,          // 0xA8 + 0xA9
  Pan,                 // 0xAA + 0xAB
  Balance,             // MIDI CC 8 maps onto Pan where a pan exists
  Velocity,            // per-note velocity: side table (IT) / note byte (FFX), else baked
  Aftertouch,          // channel pressure; no AKAO representation
  PitchBend,           // 0xA4 + 0xD8 (instant gesture)
  PitchSlide,          // 0xA4 with a length (one sliding gesture)
  Vibrato,             // 0xB4 arm + 0xB5 depth + 0xB6 off
  VibratoDepthSlide,   // 0xDD/0xDE/0xDF
  Tremolo,             // 0xB8/0xB9/0xBA
  PanLfo,              // 0xBC/0xBD/0xBE
  Adsr,                // 0xAD..0xB3 + mode selectors
  GainEnvelope,        // FF4's GAIN level program: a TARGET feature the model cannot express
  SustainPedal,        // model 0xFB; AKAO encoders bake note lengths instead
  Legato,              // 0xCC/0xCD slur/legato family
  Portamento,          // note-to-note glide; the model has no note-to-note command
  ReverbSend,          // 0xC2/0xC3 + 0xEA/0xEB depth
  Tuning,              // 0xD8 residual / 0xC0 transpose from RPN 1/2
  ProgramChange,       // 0xA1
  BankSelect,          // CC 0/32 resolved through the instrument model
  DrumKit,             // channel 10 -> drum-kind instrument per key
  KeySplit,            // multisample regions (FF8/FF9/FFX/IT); FF7 bakes a program change
  CountedLoop,         // 0xC8 + 0xC9 count, per track, nested
  SongLoop,            // 0xC8 + 0xCA infinite pair (whole song)
  Meter,               // 0xFD time signature + 0xFE measure
  Markers,             // Sequence::markers (editor data; not written to any target)
  Tempo,               // 0xE8 / driver equivalents
  TempoSlide,          // 0xE9 / driver tempo fades
  Count
};

inline constexpr std::size_t kMidiEffectFamilyCount = static_cast<std::size_t>(MidiEffectFamily::Count);

// HOW THE TARGET RELATES TO THE MODEL'S FORM OF A FAMILY.
//   Native     — the model's opcode IS the target's own command (the PlayStation family), or a model-level
//                feature the target carries without conversion (markers are editor data).
//   Translated — the target's writer converts the model command to the target's own command, measured in
//                docs/77 §4 / docs/83 §5 (e.g. 0xB4 -> $D7 on AKAO SNES V3).
//   Baked      — the target has no command for it; the writer/import must bake it into levels, notes or
//                program changes (FF4 ADSR -> GAIN, velocity -> expression, drum kit -> programs).
//   Dropped    — no representation and no honest bake: the modal must refuse the choice and the report must
//                name the loss.
enum class EffectSupport : std::uint8_t {
  Native = 0,
  Translated,
  Baked,
  Dropped,
};

// Physical <-> operand law for an LFO family. The numbers are the measured laws the Player and the writers
// use; the importer needs them to turn source units (cents peak-to-peak, Hz) into a target operand instead
// of copying a byte from another driver's vocabulary.
struct LfoLaw {
  // Cents of pitch excursion (peak-to-peak) produced by one depth unit below the range bit.
  // The PlayStation law measured on the Player is ~1.0175 c p-p per unit (docs/43 §4): depth d -> d*1.0175.
  double centsPerDepthUnit = 1.0175;
  int depthMax = 127;
  // The PlayStation depth byte's bit 7 selects a second range (docs/77 §1 "bit7 = ±700 vs ±50c").
  bool bit7SelectsLargeRange = true;
  double largeRangeCentsPerDepthUnit = 5.5;  // 127 * 5.5 ~= 700 c
  // AKAO rate law: hz = rateHzAtCode1 / (code * formLoopLength), i.e. code 1 on the sine form = 6.25 Hz
  // (play/kAkaoLfoRate1Hz). Writers with a different law override this through their own family row.
  double rateHzAtCode1 = 6.25;
  int formCount = 16;
  // TRUE when this row's rate follows the AKAO law above. The SNES generations and Impulse Tracker have
  // DIFFERENT measured rate laws (FF6: f = 102.63/op2 Hz; FF4: 214/r Hz; IT: x*BPM/160), so a caller must
  // not convert a Hz value through the AKAO formula for those rows: the calibration answers "not
  // derivable" and the modal offers the baked form, per docs/151 §151.4.
  bool akaoRateLaw = true;
};

struct TargetEffectCapabilities {
  std::string_view driverId;
  std::array<EffectSupport, kMidiEffectFamilyCount> support{};

  LfoLaw vibrato{};
  LfoLaw tremolo{};  // depth is a level swing, but the operand shape is the same
  int vibratoDelayMaxTicks = 255;
  int pitchSlideLengthMaxTicks = 255;
  int pitchSlideStepMin = -128;  // 0xA4's signed step; the model's own limit
  int pitchSlideStepMax = 127;
  // 0xD8's residual grid: raw / 128 semitones ~= 9.375 cents per unit (docs/143 §5).
  double tuningCentsPerUnit = 9.375;
  double tuningCentsMax = 1200.0;
  int loopNesting = 4;
  int loopCountMax = 256;
  int adsrFieldMax = 127;

  const char* citation = "";
  // Non-empty when this target is not a usable MIDI import destination yet, and why. The modal shows it
  // instead of offering native choices that would be refused at export.
  const char* midiImportNote = "";
};

// The hardware budget the track-layout analysis needs. Derived from config::driverById so there is one
// source of truth for voices/format ceilings/allocation; zero/true when the id is unknown.
struct TargetVoiceBudget {
  int voices = 0;      // simultaneous voices the hardware can sound
  int maxTracks = 0;   // the target format's track ceiling; 0 = no architectural limit
  bool oneToOne = true;  // true: track N sounds voice N (fixed); false: dynamic allocator packs tracks
};

// The table for a registered output driver id, or null when the id is not a target this build knows.
[[nodiscard]] const TargetEffectCapabilities* targetEffectCapabilities(std::string_view outputDriverId) noexcept;

// Support for one family. `capabilities` must be non-null (callers get it from the function above and treat
// null as "no native choices"). Array-indexed rather than switched so the compiler cannot miss a family.
[[nodiscard]] EffectSupport supportFor(const TargetEffectCapabilities& capabilities,
                                       MidiEffectFamily family) noexcept;

// True when the family may be offered as the driver-native choice.
[[nodiscard]] bool supportsNative(const TargetEffectCapabilities& capabilities,
                                  MidiEffectFamily family) noexcept;

[[nodiscard]] TargetVoiceBudget targetVoiceBudget(std::string_view outputDriverId) noexcept;

// Untranslated names, for report lines and test messages. Never null.
[[nodiscard]] const char* midiEffectFamilyName(MidiEffectFamily family) noexcept;
[[nodiscard]] const char* effectSupportName(EffectSupport support) noexcept;

}  // namespace akseq::config

#endif  // AKSEQ_CONFIG_TARGET_EFFECTS_H
