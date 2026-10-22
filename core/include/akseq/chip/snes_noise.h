// Akao Sequencer — the S-DSP's noise clock law, shared by the converters, the Player and the writers.
//
// THE S-DSP's noise generator is clocked by FLG.NCK (5 bits) and steps its LFSR once every
// `kSnesNoiseSamplesPerStep[nck]` input samples, so its rate is 32000 / divider Hz. That is the format's
// own law (docs/49 section 4) and it is NOT the PSX SPU's 16-rate grid: 500 Hz (nck 16) and 1000 Hz
// (nck 19) -- the two clocks `999 Voice of Lavos` sets -- have no PSX clock closer than about five
// semitones. A converted model therefore has to carry the S-DSP clock itself, not a quantised PSX one, or
// the pitch-modulation timbre (a noise modulator is what this song pairs with its carriers) is wrong.
//
// THE MODEL'S ENCODING. `0xAC NoiseClock`'s operand is the FF7 model's PSX clock for a PlayStation source.
// A converted SNES source sets bit 7 and carries the S-DSP NCK in the low five bits, so the two sources
// cannot be confused: the Player maps a flagged operand to the exact rate through this table, the writers
// mask the flag off and write the driver's own `$CF` operand, and an un-flagged operand keeps the PSX
// register semantics every FF7 song already uses.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace akseq::chip {

// Input samples per LFSR step, indexed by the S-DSP's 5-bit FLG.NCK (docs/49 section 4).
inline constexpr std::array<std::uint16_t, 32> kSnesNoiseSamplesPerStep = {
    0,    2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256,
    192,  160,  128,  96,   80,   64,  48,  40,  32,  24,  20,
    16,   12,   10,   8,    6,    5,   4,   3,   2,   1};

// The APU's own rate for an NCK value, in Hz (the S-DSP input clock is 32000 Hz).
[[nodiscard]] inline double snesNoiseRateHz(std::uint32_t nck) noexcept {
  const std::uint32_t divider = kSnesNoiseSamplesPerStep[nck & 0x1Fu];
  return divider == 0 ? 0.0 : 32000.0 / static_cast<double>(divider);
}

// The PSX SPU's noise rate for an SPUCNT clock (bits 8..13): 44100 * 2^((clock>>2) - 15) Hz.
[[nodiscard]] inline double psxNoiseRateHz(std::uint32_t clock) noexcept {
  return 44100.0 / static_cast<double>(1u << (15u - ((clock & 0x3Fu) >> 2)));
}

// The nearest PSX clock for an S-DSP NCK: for a caller that has to express an S-DSP clock on the
// PlayStation chip (the playback fallback; the model itself carries the exact NCK).
[[nodiscard]] inline std::uint32_t psxNoiseClockForSnesNck(std::uint32_t nck) noexcept {
  const double wanted = snesNoiseRateHz(nck);
  if (wanted <= 0.0) return 0;
  double bestDiff = 1.0e9;
  std::uint32_t best = 0;
  for (std::uint32_t clock = 0; clock < 64; ++clock) {
    const double hz = psxNoiseRateHz(clock);
    const double diff = std::abs(1200.0 * std::log2(hz / wanted));
    if (diff < bestDiff) {
      bestDiff = diff;
      best = clock;
    }
  }
  return best;
}

// The inverse: the S-DSP NCK whose rate is nearest a PSX clock. Used when a PlayStation-sourced model is
// written to a SNES driver, whose sequence language only has the S-DSP operand.
[[nodiscard]] inline std::uint8_t snesNckForPsxNoiseClock(std::uint32_t clock) noexcept {
  const double wanted = psxNoiseRateHz(clock);
  double bestDiff = 1.0e9;
  std::uint8_t best = 0;
  for (std::uint8_t nck = 0; nck < 32; ++nck) {
    const double hz = snesNoiseRateHz(nck);
    const double diff = std::abs(1200.0 * std::log2(hz / wanted));
    if (diff < bestDiff) {
      bestDiff = diff;
      best = nck;
    }
  }
  return best;
}

// =============================================================================================
// THE MODEL OPERAND FOR A CONVERTED SNES SOURCE: `0x80 | NCK` — one definition, four drivers
// =============================================================================================
//
// WHY THIS IS A FUNCTION AND NOT AN EXPRESSION IN EACH CONVERTER. FF4 (V1) and FF5 (V3) wrote the
// S-DSP NCK as a bare 6-bit operand, which the Player reads as a *PSX* noise clock — so an FF4 effect
// asking for 500 Hz played about 43 Hz (11.6x slow; the user's "noise clock seems to not match what it
// should be"). CT and FF6 (V4) already wrote `0x80 | NCK`, which is the encoding `snes_noise.h` defines:
// bit 7 marks a converted SNES source and the Player then runs the generator at the APU's exact rate.
// Putting the conversion here means the four converters, the writers and the tests share one rule and
// the defect cannot come back through a fifth copy. The write side is the inverse below.
[[nodiscard]] inline std::uint8_t modelNoiseClockOperandForSnesNck(std::uint8_t nck) noexcept {
  return static_cast<std::uint8_t>(0x80u | (nck & 0x1Fu));
}

// THE WRITE SIDE: a model `0xAC` operand -> the S-DSP NCK a SNES writer must emit.
//   * bit 7 set -> a converted SNES source: the operand already IS the NCK, so the writer writes it back
//     byte-exactly (`$DF`/`$DD`/`$CF` all take the 5-bit FLG clock).
//   * bit 7 clear -> a PlayStation-sourced model: the operand is the PSX SPU clock, and the nearest NCK
//     is what the S-DSP can actually ask for. The old FF4/FF5 writers did neither (they converted a
//     flagged NCK to a PSX clock and wrote THAT as the driver operand), so their exports were wrong too.
[[nodiscard]] inline std::uint8_t snesNckOperandForModel(std::uint8_t modelOperand) noexcept {
  if ((modelOperand & 0x80u) != 0) return static_cast<std::uint8_t>(modelOperand & 0x1Fu);
  return snesNckForPsxNoiseClock(modelOperand);
}

}  // namespace akseq::chip
