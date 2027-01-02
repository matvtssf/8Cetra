// Genesis / Mega Drive voice material: the YM2612 four-operator patch, and the
// Sega sound-chip identity of one imported instrument row.
//
// THE PATCH IS STORED IN THE HARDWARE'S OWN FIELD UNITS (not in seconds or
// millibels).  Those are the units the YM2612 register map and the TFI exchange
// format both state, so an imported patch, the Instruments tab and a TFI export
// describe the same numbers without a lossy conversion in between.
//
// OPERATOR ORDER IS S1, S2, S3, S4 (the chip's logical carriers/modulators),
// while the YM2612 register slots and TFI files use the interleaved S1, S3, S2,
// S4 order.  The conversion lives at those two boundaries, never in the stored
// patch.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace akseq::config {

struct FmOperator {
  std::uint8_t mul = 1;       // 0..15 (0 = half-frequency multiplier)
  std::uint8_t detune = 0;    // YM2612 three-bit DT value (4..7 = negative detune)
  std::uint8_t totalLevel = 0;  // 0..127, 0 = loudest, 0.75 dB per step
  std::uint8_t rateScaling = 0;  // 0..3
  std::uint8_t attackRate = 31;  // 0..31
  std::uint8_t decayRate = 0;    // 0..31
  std::uint8_t sustainRate = 0;  // 0..31
  std::uint8_t releaseRate = 0;  // 0..15
  std::uint8_t sustainLevel = 0;  // 0..15
  std::uint8_t ssgEg = 0;        // 0..15
  bool amplitudeModulation = false;  // the AMS-enable bit in register $60+

  [[nodiscard]] bool operator==(const FmOperator&) const noexcept = default;
};

struct FmMorphKeyframe {
  std::uint32_t offsetMs = 0;
  std::array<std::uint8_t, 4> tl{};
  std::array<std::uint8_t, 4> mul{};
  std::uint8_t feedback = 0;
  bool hasMulChange = false;

  [[nodiscard]] bool operator==(const FmMorphKeyframe&) const noexcept = default;
};

struct FmPatch {
  std::array<FmOperator, 4> operators{};  // S1, S2, S3, S4
  std::uint8_t algorithm = 0;             // 0..7
  std::uint8_t feedback = 0;              // 0..7
  // Channel-wide LFO state.  TFI has no fields for these (VGI's byte 2 does);
  // they are carried here so a VGM log's patch lost no value the chip was
  // actually using.  A patch with lfoEnabled=false leaves the chip's global
  // LFO untouched when written by the VGM exporter.
  bool lfoEnabled = false;
  std::uint8_t lfoRate = 0;               // 0..7, register $22 low bits
  std::uint8_t ams = 0;                   // 0..3, register $B4+ bits 5..4
  std::uint8_t pms = 0;                   // 0..7, register $B4+ bits 2..0
  // Signed pitch offset in cents relative to the played MIDI note (used by
  // Sample-to-FM when a source sample's actual waveform pitch differs from its
  // header rootKey/fineTuneCents).  0 for ordinary Genesis patches.
  int pitchOffsetCents = 0;
  // Optional time-based FM morphing keyframes emitted mid-note by both
  // GenesisRenderer and exportGenesisVgm.  Empty for static patches.
  std::vector<FmMorphKeyframe> morphFrames{};
  bool morphLoop = false;
  std::uint32_t morphLoopStartMs = 0;
  std::uint32_t morphLoopEndMs = 0;

  [[nodiscard]] bool operator==(const FmPatch&) const noexcept = default;
};

// Which sound source one genesis instrument row plays.  It is the row's
// identity, not a per-note hint: an FM instrument on track 3 still keys a YM2612
// channel even when the arrangement moves that track to another voice.
enum class GenesisVoiceKind : std::uint8_t {
  Fm = 0,
  PsgTone = 1,
  PsgNoise = 2,
  Pwm = 3,       // Sega 32X PWM sample channels
  Rf5c164 = 4,   // Sega CD eight-channel PCM chip
  Cda = 5,       // Red Book / CD digital audio track
  Stream = 6,    // an audio stream (decoded to PCM at import)
  BakedFm = 7,   // an FM patch rendered to PCM for a non-FM target
  Dac = 8,       // the YM2612 channel-6 8-bit DAC sample stream
};

struct GenesisPatch {
  GenesisVoiceKind kind = GenesisVoiceKind::Fm;
  bool hasFm = false;
  FmPatch fm{};
  // PSG rows may start from a noise-control byte or a volume envelope index.
  // The note events carry the played level; these are the source's instrument
  // defaults and are 0 when the row has none.
  std::uint8_t psgNoiseControl = 0;
  std::uint8_t psgEnvelope = 0;
  // Optional PSG parameters used by Sample-to-FM / Genesis conversion (defaults
  // keep imported VGM/SMPS patches bit-identical).
  int psgPitchOffsetCents = 0;       // signed pitch offset (cents), like FmPatch::pitchOffsetCents
  double psgNoiseHz = 0.0;           // Tone 3 clock frequency (Hz) for NF=3 noise (0 = legacy note-derived)
  double psgGain = 1.0;              // loudness match multiplier (default 1.0)
  bool psgEnvActive = false;         // software ADSR envelope for PSG Tone & Noise
  float psgAttackSec = 0.0f;
  float psgDecaySec = 0.0f;
  float psgSustainLevel = 1.0f;
  float psgSustainDecaySec = 0.0f;
  float psgReleaseSec = 0.05f;
  // Which source channel this row was taken from (0..5 FM+PSG, 0..3 PWM,
  // 0..7 RF5C164) when the importer knows it; -1 otherwise.
  int sourceChannel = -1;
};

}  // namespace akseq::config
