// Akao Sequencer — PlayStation SPU voice and 24-voice mixer.
//
// A Voice is the whole per-voice pipeline in the hardware's order: fetch a 16-byte block from sound
// RAM, decode it with the previous two samples as filter history, read the current decoded sample,
// multiply by the envelope, multiply by the per-voice left/right volume, and move the pitch
// counter. The Spu owns 24 voices, a main volume pair, and the mixdown.
//
// Order of operations (established — it is what makes saturation behaviour testable):
//   1. level  = envelope level (0..7FFFh)
//   2. sample = decoded sample <<12 >>shift ... (int16)
//   3. voice  = applyVolume(sample, level)                  -> clamped to int16
//   4. left   = applyVolume(voice, voiceVolumeLeft)         -> clamped to int16
//   5. sum    = sum of left/right over the 24 voices        -> clamped to int16
//   6. out    = applyVolume(sum, mainVolume)                -> clamped to int16
// Steps 3, 4, 5 and 6 all clamp rather than wrap; a test asserts the extremes rather than trusting
// that reading. Sources: [S1] SPU Overview / Volume and ADSR Generator, and the mix structure of
// hardware-tested emulators (applicability note in docs: M6 needs no cross-emulator bit equality,
// only a defensible, documented model).
//
// applyVolume is the hardware's 15-bit volume multiply, written as (sample * volume) >> 15. Two
// things about it could NOT be established from a primary source and are therefore recorded as
// uncertainties rather than asserted as fact — see `toVolume15` in spu_voice.cpp:
//   * [S1] describes the fixed-volume field as "Voice volume/2", implying a range of -8000h..+7FFEh
//     for the field while showing 15 bits, which contradict each other.
//   * The interpretation used here (sign-extend the 15 bits, keep the full int16 magnitude in the
//     internal level) is the one hardware-tested emulators agree on, and it makes +3FFFh unity
//     gain, but it is *our* reading of a self-inconsistent source.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "akseq/chip/spu_adpcm.h"
#include "akseq/chip/spu_adsr.h"
#include "akseq/chip/spu_pitch.h"

namespace akseq::chip::spu {

inline constexpr std::size_t kVoiceCount = 24;
inline constexpr std::size_t kRamBytes = 512u * 1024u;

// SPU RAM is not on the CPU bus; a caller loads sample data through this interface. The default
// implementation is a plain vector, which keeps every test fixture-free and deterministic.
struct Ram {
  std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(kRamBytes, 0);

  [[nodiscard]] std::size_t size() const noexcept { return bytes.size(); }
  void fill0(std::uint8_t value = 0) noexcept { std::fill(bytes.begin(), bytes.end(), value); }

  void writeBlock(std::uint32_t blockIndex, const std::uint8_t* data, std::size_t count) noexcept;
  // Write one complete 16-byte ADPCM block at `blockIndex` (16-byte units from the start of RAM).
  void writeFileBlock(std::uint32_t blockIndex, const std::uint8_t* sixteenBytes) noexcept {
    writeBlock(blockIndex, sixteenBytes, kBlockBytes);
  }
  [[nodiscard]] std::uint8_t read(std::uint32_t address) const noexcept;
};

// A 16-bit volume value as the mixer uses it: -8000h..+7FFFh, phase-inverted when negative.
[[nodiscard]] std::int32_t applyVolume(std::int32_t sample, std::int32_t volume) noexcept;
// Loudest sample the SPU can hold, used by tests and by callers that want a full-scale voice.
inline constexpr std::int32_t kMaxSample = 0x7FFF;

// Per-voice volume register (1F801C00h/1F801C02h). M6 implements fixed mode only; a sweep-mode
// register keeps its *initial* level and is otherwise treated as fixed, which is a documented
// simplification rather than an invented behaviour: sweep is a second envelope and is out of scope.
struct VoiceVolume {
  std::int32_t level = 0;  // -0x8000..+0x7FFF

  [[nodiscard]] static VoiceVolume fromRegister(std::uint16_t word) noexcept;
};

struct Voice {
  // --- configuration (mirrors the eight per-voice registers) ---
  std::uint16_t pitch = kPitchUnity;         // 1F801C04h
  std::uint16_t startBlock = 0;              // 1F801C06h, in 16-byte blocks
  EnvelopeRegister adsrRegister{};           // 1F801C08h/0Ah
  VoiceVolume volumeLeft{};
  VoiceVolume volumeRight{};

  // --- running state ---
  Envelope envelope{};
  Pitch pitchCounter{};
  History history{};
  LoopState loop{};
  Block block{};
  std::uint32_t currentBlock = 0;  // in 16-byte blocks
  std::size_t sampleIndex = 0;     // 0..27 within `block`
  bool hasSamples = false;         // `block` holds decoded data for currentBlock
  bool on = false;                 // keyed on and not yet off

  void configure(const EnvelopeRegister& reg_) noexcept { adsrRegister = reg_; envelope.configure(reg_); }
  void setVolume(std::uint16_t left, std::uint16_t right) noexcept {
    volumeLeft = VoiceVolume::fromRegister(left);
    volumeRight = VoiceVolume::fromRegister(right);
  }

  // Key on: reset decode state, restart the envelope at level 0, seek to the start address.
  void keyOn(const Ram& ram) noexcept;
  // Key off: begin release. The voice keeps decoding until the envelope reaches zero.
  void keyOff() noexcept { envelope.keyOff(); }

  // Advance to the next block, honouring the loop flags of the block that just finished.
  void nextBlock() noexcept;

  // Decode the block at currentBlock into `block`, advancing the filter history.
  void decodeCurrentBlock(const Ram& ram) noexcept;

  // Current decoded sample, int16. Interpolation is deliberately absent (see spu_pitch.h).
  [[nodiscard]] std::int32_t sample() const noexcept {
    return static_cast<std::int32_t>(block.samples[sampleIndex]);
  }

  // Advance the pitch counter by one output sample, decoding further blocks as it crosses them.
  // Leaves the voice positioned on the sample that the *next* output sample will read.
  void advancePitch(const Ram& ram) noexcept;

  // Envelope * decoded sample, clamped to int16. Returns 0 when the voice is off or the envelope
  // level is 0, matching the hardware's "no contribution" case exactly.
  [[nodiscard]] std::int32_t rendered() const noexcept {
    if (!on || envelope.level == 0) return 0;
    return applyVolume(sample(), envelope.level);
  }

  // A voice contributes nothing unless it is on and its envelope is non-zero — the mixer's silent
  // case, spelled out so a test can assert it and the mixer can short-circuit it.
  [[nodiscard]] bool audible() const noexcept { return on && envelope.level != 0; }
};

// Stereo output frame for the whole chip.
struct Frame {
  std::int16_t left = 0;
  std::int16_t right = 0;
};

struct ChipState {
  std::array<Voice, kVoiceCount> voices{};
  Ram ram{};
  std::int32_t mainVolumeLeft = 0;
  std::int32_t mainVolumeRight = 0;

  void setMainVolume(std::uint16_t left, std::uint16_t right) noexcept {
    mainVolumeLeft = VoiceVolume::fromRegister(left).level;
    mainVolumeRight = VoiceVolume::fromRegister(right).level;
  }
};

// The hardware-clamped chain described at the top of this file.
[[nodiscard]] std::int32_t mixVoiceLeft(const Voice& voice) noexcept;
[[nodiscard]] std::int32_t mixVoiceRight(const Voice& voice) noexcept;

// Mix all 24 voices into one stereo frame with the documented saturating chain.
[[nodiscard]] Frame mixFrame(const ChipState& state) noexcept;

// Render silence-free stereo frames: each output sample ticks every voice's envelope and pitch
// counter once, then mixes. `out` holds `frames` interleaved L/R int16 pairs.
void render(ChipState& state, std::int16_t* out, std::size_t frames) noexcept;

// Pure-DSP channel mixer: sum already-rendered voice samples with per-voice and main volume, with
// saturation. Kept separate from Voice so the mixing rules are testable without any decoding.
struct ChannelMixer {
  struct Input {
    std::int32_t left = 0;
    std::int32_t right = 0;
    std::int32_t volumeLeft = 0;
    std::int32_t volumeRight = 0;
  };

  std::vector<Input> inputs;
  std::int32_t mainVolumeLeft = 0;
  std::int32_t mainVolumeRight = 0;

  [[nodiscard]] Frame mix() const noexcept;
};

// Saturating conversion helpers — the whole point of the mixing tests. These clamp; they never
// wrap, and a test asserts exactly that at both extremes.
[[nodiscard]] inline std::int16_t saturate16(std::int32_t value) noexcept {
  if (value > 0x7FFF) return 0x7FFF;
  if (value < -0x8000) return static_cast<std::int16_t>(-0x8000);
  return static_cast<std::int16_t>(value);
}

}  // namespace akseq::chip::spu
