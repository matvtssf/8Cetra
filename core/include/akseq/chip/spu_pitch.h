// Akao Sequencer — PlayStation SPU pitch / sample step.
//
// A voice plays its 28-sample blocks at a programmable rate. Register 1F801C04h+N*10h ("ADPCM
// sample rate", VxPitch) is a 12.4 fixed-point step through the sample data: 0x1000 means "one
// sample per 44.1 kHz output sample", i.e. 44100 Hz, and 0 means "stopped".
//
// Source: [S1] nocash, "PSXSPX — SPU ADPCM Pitch", https://problemkaputt.de/psxspx-spu-adpcm-pitch.htm
//
//   Pitch Counter: Counter = Counter + Step ; Counter.Bit12 and up = sample within the block
//                  Counter.Bit3..11 = 8-bit interpolation index
//
// The register itself is 16 bits, but values above 0x3FFF are clipped to 0x4000 (4 samples per
// output sample) on hardware; the extra range only matters with pitch modulation, which is out of
// scope for M6.
//
// NOT IMPLEMENTED, deliberately, and recorded here rather than silently omitted:
//   * 4-point Gaussian interpolation. The hardware reads Counter.Bit3..11 as an index into a
//     512-entry table and mixes four samples. M6 selects the sample at Counter>>12 and discards
//     the fractional part, so a voice playing at a non-integer rate steps in whole samples and its
//     output differs audibly from hardware. The fixed-point accumulator below is the same one the
//     interpolation index comes from, so adding interpolation later is additive, not a rewrite.
//   * Pitch modulation (PMON), noise mode, FM: no M6 requirement and no test that could pin them.

#pragma once

#include <cstddef>
#include <cstdint>

namespace akseq::chip::spu {

// 0x1000 == 44100 Hz (one sample per output sample).
inline constexpr std::uint16_t kPitchUnity = 0x1000;
// Hardware clips the effective step to 0x4000 (176.4 kHz) when it is used for playback.
inline constexpr std::uint16_t kPitchMax = 0x4000;

// A 12.4 fixed-point sample position within the decoded block.
//
// `counter` is kept wider than 16 bits because the hardware's own counter is (see the comment in
// DuckStation's SampleVoice about carry out of bit 12); the extra bits are unreachable at
// step <= 0x4000 but keep the arithmetic obviously overflow-free.
struct Pitch {
  // 64-BIT ON PURPOSE, and narrowing this back to 32 breaks a real song.
  //
  // The counter only ever grows: the whole part is read as a position and never consumed, because the
  // voice tracks its block position separately. That is fine until it overflows, and then `advance`
  // computes `(counter >> 12) - before` on a wrapped value and UNDERFLOWS to about 2^20. The caller
  // loops once per returned sample, so one output sample decodes a million ADPCM blocks.
  //
  // That is not hypothetical: `102a Opening ~ Bombing Mission` took 11 seconds of CPU to render 20
  // seconds of audio, with the entire cost inside a single second, because a note above unity pitch
  // pushed the counter past 2^32 about 15 seconds in. Every other song was fine. See docs/11 11.3.
  std::uint64_t counter = 0;

  [[nodiscard]] static std::uint16_t clampStep(std::uint16_t step) noexcept {
    return step > kPitchMax ? kPitchMax : step;
  }

  // Reset to the start of the first block, as key on does.
  void reset() noexcept { counter = 0; }

  // Add one output sample's worth of pitch and return how far the voice moved in whole samples
  // (0..3 with a legal step). The fractional part stays in the counter, so repeated calls are
  // exactly equivalent to one call with the accumulated step — a property a test asserts.
  [[nodiscard]] std::uint32_t advance(std::uint16_t step) noexcept {
    const std::uint64_t before = counter >> 12;
    counter += clampStep(step);
    // The delta is small even though the counter is not; the cast is of the difference, not the total.
    return static_cast<std::uint32_t>((counter >> 12) - before);
  }

  // Whole sample positions the counter currently sits past a block boundary.
  [[nodiscard]] std::uint64_t sampleIndex() const noexcept { return counter >> 12; }

  // Consume whole sample positions, leaving the fractional part untouched.
  void consume(std::uint32_t whole) noexcept { counter -= whole << 12; }

  // Fractional position within the current sample, 0..0xFFF in 1/4096 units. The hardware's
  // interpolation index is bits 3..11 of the counter; kept for the future interpolation work.
  [[nodiscard]] std::uint32_t fraction12() const noexcept { return counter & 0x0FFFu; }
  [[nodiscard]] std::uint32_t interpolationIndex() const noexcept {
    return (counter >> 3) & 0xFFu;
  }

  // Nominal frequency the step produces, for reporting only. Integer arithmetic, so no
  // floating-point determinism question arises (dossier §4.7).
  [[nodiscard]] static std::uint32_t hertz(std::uint16_t step) noexcept {
    return (static_cast<std::uint32_t>(clampStep(step)) * 44100u) / kPitchUnity;
  }
};

}  // namespace akseq::chip::spu
