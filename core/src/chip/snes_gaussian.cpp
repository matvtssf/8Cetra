// Akao Sequencer — the S-DSP Gaussian interpolation kernel. See snes_gaussian.h.

#include "akseq/chip/snes_gaussian.h"

#include "snes_gaussian_table.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace akseq::chip::snes {

int SdspGaussian::table(int index) noexcept {
  return kSdspGaussianTable[static_cast<std::size_t>(std::clamp(index, 0, 511))];
}

std::int16_t SdspGaussian::interpolatePcm(int y0, int y1, int y2, int y3, int phase) noexcept {
  const int p = std::clamp(phase, 0, kPhaseCount - 1);
  const std::int64_t sum = static_cast<std::int64_t>(table(255 - p)) * y0 +
                           static_cast<std::int64_t>(table(511 - p)) * y1 +
                           static_cast<std::int64_t>(table(256 + p)) * y2 +
                           static_cast<std::int64_t>(table(p)) * y3;
  // The four weights sum to 2048 +- 1 (the table's ends reconstruct DC to within one count), so >>11 is the
  // hardware's scaling. Clamp to the signed 16-bit output range.
  const std::int64_t scaled = sum >> 11;
  return static_cast<std::int16_t>(std::clamp<std::int64_t>(scaled, -32768, 32767));
}

double SdspGaussian::interpolate(double y0, double y1, double y2, double y3, double fraction) noexcept {
  const double clampedFraction = std::clamp(fraction, 0.0, 1.0);
  const int p = std::clamp(static_cast<int>(std::lround(clampedFraction * 256.0)), 0, kPhaseCount - 1);
  const double weighted = static_cast<double>(table(255 - p)) * y0 +
                          static_cast<double>(table(511 - p)) * y1 +
                          static_cast<double>(table(256 + p)) * y2 +
                          static_cast<double>(table(p)) * y3;
  return weighted / 2048.0;
}

}  // namespace akseq::chip::snes
