#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace akseq::chip::ym2612 {

// YM2612 envelope generator: the documented rate law, shared by the native renderer and the
// cross-system ADSR matrix.  `env` is attenuation: 0 = full output, 1023 = silence; one unit is
// 1/64 of a factor of two (about 0.094 dB), so a 32-unit step is the 3 dB SL increment.
constexpr double kEgTickRateHz = (7670453.0 / 144.0) / 3.0;
constexpr double kHoldSeconds = 60.0;  // finite hub floor for an indefinitely held stage

inline constexpr std::uint8_t kEgInc[19][8] = {
    {0, 1, 0, 1, 0, 1, 0, 1}, {0, 1, 0, 1, 1, 1, 0, 1}, {0, 1, 1, 1, 0, 1, 1, 1}, {0, 1, 1, 1, 1, 1, 1, 1},
    {1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 2, 1, 1, 1, 2}, {1, 2, 1, 2, 1, 2, 1, 2}, {1, 2, 2, 2, 1, 2, 2, 2},
    {2, 2, 2, 2, 2, 2, 2, 2}, {2, 2, 2, 4, 2, 2, 2, 4}, {2, 4, 2, 4, 2, 4, 2, 4}, {2, 4, 4, 4, 2, 4, 4, 4},
    {4, 4, 4, 4, 4, 4, 4, 4}, {4, 4, 4, 8, 4, 4, 4, 8}, {4, 8, 4, 8, 4, 8, 4, 8}, {4, 8, 8, 8, 4, 8, 8, 8},
    {8, 8, 8, 8, 8, 8, 8, 8}, {16, 16, 16, 16, 16, 16, 16, 16}, {0, 0, 0, 0, 0, 0, 0, 0},
};

inline int egRow(int rate) noexcept {
  if (rate < 2) return 18;
  if (rate < 4) return rate - 2;
  if (rate < 48) return rate & 3;
  if (rate < 60) return 4 + (rate - 48);
  return 16;
}

inline int egShift(int rate) noexcept { return rate < 48 ? 11 - (rate >> 2) : 0; }

inline int keycode(std::uint16_t fnum, std::uint8_t block) noexcept {
  const int n4 = (fnum >> 10) & 1;
  const int n3 = (fnum >> 9) & 1;
  const int n2 = (fnum >> 8) & 1;
  const int n1 = (fnum >> 7) & 1;
  const int note = (n4 << 1) | ((n4 & (n3 | n2 | n1)) | ((n4 ^ 1) & n3 & n2 & n1));
  return (static_cast<int>(block) << 2) | note;
}

// The renderer writes `scaled = rate*2 + (keycode >> (3 - RS))`; release passes rate = RR*2+1.
inline int effectiveRate(int rate, int keyCode, int rateScaling) noexcept {
  if (rate == 0) return 0;
  const int compensation = keyCode >> (3 - std::min(3, rateScaling));
  return std::min(63, rate * 2 + compensation);
}

inline double simulateLinear(int rate, int keyCode, int rateScaling, int startEnv, int targetEnv) noexcept {
  if (startEnv >= targetEnv) return 0.0;
  const int scaled = effectiveRate(rate, keyCode, rateScaling);
  if (scaled == 0) return kHoldSeconds;
  const int row = egRow(scaled);
  if (row == 18) return kHoldSeconds;
  const int shift = egShift(scaled);
  const std::uint32_t stride = 1u << shift;
  const std::uint64_t maxUpdates = static_cast<std::uint64_t>(
      std::ceil(kHoldSeconds * kEgTickRateHz / static_cast<double>(stride)));
  int env = startEnv;
  std::uint32_t counter = 0;
  for (std::uint64_t update = 0; update < maxUpdates; ++update) {
    counter += stride;
    const int inc = kEgInc[row][(counter >> shift) & 7u];
    env = std::min(1023, env + inc);
    if (env >= targetEnv) return static_cast<double>(counter) / kEgTickRateHz;
  }
  return kHoldSeconds;
}

inline double attackSeconds(int rate, int keyCode = 0, int rateScaling = 0) noexcept {
  const int scaled = effectiveRate(rate, keyCode, rateScaling);
  if (egRow(scaled) == 18) return kHoldSeconds;
  const int row = egRow(scaled);
  const int shift = egShift(scaled);
  const std::uint32_t stride = 1u << shift;
  const std::uint64_t maxUpdates = static_cast<std::uint64_t>(
      std::ceil(kHoldSeconds * kEgTickRateHz / static_cast<double>(stride)));
  int env = 1023;
  std::uint32_t counter = 0;
  for (std::uint64_t update = 0; update < maxUpdates; ++update) {
    counter += stride;
    if (scaled >= 62) {
      env = 0;
    } else {
      const int inc = kEgInc[row][(counter >> shift) & 7u];
      env += ((~env) * inc) >> 4;
    }
    if (env <= 0) return static_cast<double>(counter) / kEgTickRateHz;
  }
  return kHoldSeconds;
}

inline int sustainEnv(int sustainLevel) noexcept {
  const int sl = std::clamp(sustainLevel, 0, 15);
  return sl == 15 ? 0x3E0 : sl << 5;
}

inline double decaySeconds(int rate, int sustainLevel, int keyCode = 0, int rateScaling = 0) noexcept {
  return simulateLinear(rate, keyCode, rateScaling, 0, sustainEnv(sustainLevel));
}

inline double sustainSeconds(int rate, int sustainLevel, int keyCode = 0, int rateScaling = 0) noexcept {
  if (rate == 0) return kHoldSeconds;
  return simulateLinear(rate, keyCode, rateScaling, sustainEnv(sustainLevel), 1023);
}

inline double releaseSeconds(int releaseRate, int sustainLevel, int keyCode = 0, int rateScaling = 0) noexcept {
  const int rate = std::clamp(releaseRate, 0, 15) * 2 + 1;
  return simulateLinear(rate, keyCode, rateScaling, sustainEnv(sustainLevel), 1023);
}

}  // namespace akseq::chip::ym2612
