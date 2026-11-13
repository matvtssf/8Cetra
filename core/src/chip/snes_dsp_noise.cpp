// Akao Sequencer — the S-DSP shared noise generator. See snes_noise.h.

#include "akseq/chip/snes_dsp_noise.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace akseq::chip::snes {
namespace {

// THE DOCUMENTED RATE TABLE (fullsnes "Noise Rates"): 32 kHz samples until the next LFSR step.
constexpr std::array<int, 32> kNoisePeriods = {
    0,    2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64,   48,   40,   32,   24,   20,  16,  12,  10,  8,   6,   5,   4,   3,   2,  1};

}  // namespace

int SdspNoise::periodForRate(int rateIndex) noexcept {
  return kNoisePeriods[static_cast<std::size_t>(std::clamp(rateIndex, 0, 31))];
}

void SdspNoise::reset() noexcept {
  level_ = 0x4000;
  phase_ = 0;
}

void SdspNoise::configure(int rateIndex) noexcept {
  const int clamped = std::clamp(rateIndex, 0, 31);
  if (clamped == rate_) return;
  rate_ = clamped;
  phase_ = 0;
}

void SdspNoise::step() noexcept {
  const int period = periodForRate(rate_);
  if (period == 0) return;  // 0 = stopped: the level holds
  ++phase_;
  if (phase_ < period) return;
  phase_ = 0;
  // Level = ((Level SHR 1) AND 3FFFh) OR ((Level.Bit0 XOR Level.Bit1) SHL 14)
  const std::uint32_t bit0 = level_ & 0x1u;
  const std::uint32_t bit1 = (level_ >> 1) & 0x1u;
  level_ = ((level_ >> 1) & 0x3FFFu) | ((bit0 ^ bit1) << 14);
}

std::int16_t SdspNoise::level() const noexcept {
  // 15-bit two's complement: bit 14 is the sign. -4000h..+3FFFh.
  return static_cast<std::int16_t>((level_ & 0x4000u) != 0u ? static_cast<int>(level_) - 0x8000
                                                            : static_cast<int>(level_));
}

}  // namespace akseq::chip::snes

