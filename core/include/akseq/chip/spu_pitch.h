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
// WHAT IS HERE NOW, AND WHAT IS STILL NOT
//   * 4-point Gaussian interpolation IS implemented — see spu_gauss.h and Voice::interpolated().
//     The index this file produces (bits 3..11 of the counter, of which the interpolation uses
//     bits 4..11) is the one the table needs.
//   * Pitch modulation (PMON) IS implemented — see modulatedStep() below and Voice::advanceTick.
//   * Noise mode IS implemented — see spu_noise.h. It does not belong in this file: the noise clock
//     is a chip-wide SPUCNT field, not a per-voice pitch.
//   * FM (the cross-channel amplitude modulation of the SPU's "FM" mode) is still not implemented;
//     nothing in the AKAO format reaches it.

#pragma once

#include <cstddef>
#include <cstdint>

#include "akseq/chip/spu_rate.h"

namespace akseq::chip::spu {

// 0x1000 == 44100 Hz (one sample per output sample at the chip's own clock).
inline constexpr std::uint16_t kPitchUnity = 0x1000;
// Hardware clips the effective step to 0x4000 (176.4 kHz) when it is used for playback.
inline constexpr std::uint16_t kPitchMax = 0x4000;

// Pitch modulation (1F801D90h PMON): a voice's step is multiplied by the previous voice's
// post-envelope amplitude, which the hardware treats as an unsigned factor with 8000h as unity.
//
// The published sequence (nocash, "Pitch Counter"; DuckStation SampleVoice):
//   Factor = VxOUTX(x-1)          ; -8000h..+7FFFh, the previous voice's enveloped sample
//   Factor = Factor + 8000h       ; 0000h..FFFFh, i.e. 0.00 .. 1.99
//   Step   = SignExpand16to32(Step)          ; a documented glitch for VxPitch above 7FFFh
//   Step   = (Step * Factor) SAR 15
//   Step   = Step AND 0000FFFFh              ; the same glitch truncating the product back to 16
//   if Step > 3FFFh then Step = 4000h
// The two glitch steps matter only for a register above 7FFFh, which hardware does not produce, but
// they are implemented as written rather than simplified away.
[[nodiscard]] inline std::uint16_t modulatedStep(std::uint16_t step, std::int32_t previousVoiceValue) noexcept {
  const std::int32_t clamped = previousVoiceValue < -0x8000 ? -0x8000
                              : previousVoiceValue > 0x7FFF ? 0x7FFF
                                                            : previousVoiceValue;
  const std::uint32_t factor = static_cast<std::uint32_t>(clamped + 0x8000);
  const std::int32_t signExpanded = static_cast<std::int16_t>(step);
  const std::uint32_t product =
      static_cast<std::uint32_t>((signExpanded * static_cast<std::int32_t>(factor)) >> 15) & 0xFFFFu;
  return static_cast<std::uint16_t>(product);
}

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

  // Remainder carried by advanceTick() when the chip is oversampled. Kept in the counter rather than
  // in the caller so that a Pitch's position is fully described by the object.
  std::uint32_t oversamplePhase = 0;

  [[nodiscard]] static std::uint16_t clampStep(std::uint16_t step) noexcept {
    return step > kPitchMax ? kPitchMax : step;
  }

  // Reset to the start of the first block, as key on does.
  void reset() noexcept {
    counter = 0;
    oversamplePhase = 0;
  }

  // Add one output sample's worth of pitch and return how far the voice moved in whole samples
  // (0..3 with a legal step). The fractional part stays in the counter, so repeated calls are
  // exactly equivalent to one call with the accumulated step — a property a test asserts.
  [[nodiscard]] std::uint32_t advance(std::uint16_t step) noexcept {
    const std::uint64_t before = counter >> 12;
    counter += clampStep(step);
    // The delta is small even though the counter is not; the cast is of the difference, not the total.
    return static_cast<std::uint32_t>((counter >> 12) - before);
  }

  // One tick of an internal clock running `oversample` times faster than the output clock.
  //
  // The register is a step in source samples per OUTPUT sample (see spu_rate.h: callers normalise it
  // to the output rate), so one internal tick moves the voice by step/oversample. That division is
  // exact and carries a remainder, which is what makes `oversample` internal ticks land on exactly
  // the same position as one output tick: without the remainder the voice would lose up to half a
  // sample per output frame and the whole song would drift flat.
  [[nodiscard]] std::uint32_t advanceTick(std::uint16_t step, unsigned oversample) noexcept {
    if (oversample <= 1) return advance(step);
    const std::uint32_t scaled = clampStep(step);
    oversamplePhase += scaled;
    const std::uint32_t whole = oversamplePhase / oversample;
    oversamplePhase %= oversample;
    const std::uint64_t before = counter >> 12;
    counter += whole;
    return static_cast<std::uint32_t>((counter >> 12) - before);
  }


  // Whole sample positions the counter currently sits past a block boundary.
  [[nodiscard]] std::uint64_t sampleIndex() const noexcept { return counter >> 12; }

  // Consume whole sample positions, leaving the fractional part untouched.
  void consume(std::uint32_t whole) noexcept { counter -= whole << 12; }

  // Fractional position within the current sample, 0..0xFFF in 1/4096 units. The hardware's
  // interpolation index is bits 3..11 of the counter; kept for the future interpolation work.
  [[nodiscard]] std::uint32_t fraction12() const noexcept { return counter & 0x0FFFu; }
  // Counter.Bit4..11 — the 8-bit index into the Gaussian table (spu_gauss.h). Bit 3 is below the
  // table's resolution and is deliberately not part of the index.
  [[nodiscard]] std::uint32_t interpolationIndex() const noexcept {
    return (counter >> 4) & 0xFFu;
  }

  // Nominal frequency the step produces AT THE CHIP'S OWN 44100 Hz CLOCK, for reporting only.
  // Integer arithmetic, so no floating-point determinism question arises (dossier §4.7). Note this
  // is not the frequency a caller hears: the register is a ratio and callers normalise it to the
  // output rate (spu_rate.h explains why), so use hertzAt() when an absolute number is wanted.
  [[nodiscard]] static std::uint32_t hertz(std::uint16_t step) noexcept {
    return hertzAt(step, kSpuNativeRate);
  }
  [[nodiscard]] static std::uint32_t hertzAt(std::uint16_t step, unsigned outputRate) noexcept {
    return static_cast<std::uint32_t>(
        (static_cast<std::uint64_t>(clampStep(step)) * outputRate) / kPitchUnity);
  }
};

}  // namespace akseq::chip::spu
