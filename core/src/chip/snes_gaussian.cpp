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

std::int16_t SdspGaussian::interpolatePcm(int oldest, int older, int old, int newest, int phase) noexcept {
  const int i = std::clamp(phase, 0, kPhaseCount - 1);
  // THE HARDWARE'S ARITHMETIC, term by term: each product is shifted right by 10 (SAR), the sum is shifted once
  // more by 1 to convert the 16-bit result to the chip's 15-bit sample.
  const std::int64_t sum = (static_cast<std::int64_t>(table(0xFF - i)) * oldest >> 10) +
                           (static_cast<std::int64_t>(table(0x1FF - i)) * older >> 10) +
                           (static_cast<std::int64_t>(table(0x100 + i)) * old >> 10) +
                           (static_cast<std::int64_t>(table(i)) * newest >> 10);
  const std::int64_t out = sum >> 1;
  return static_cast<std::int16_t>(std::clamp<std::int64_t>(out, -16384, 16383));
}

double SdspGaussian::interpolate(double oldest, double older, double old, double newest,
                                 double fraction) noexcept {
  // The same kernel on the same integer window: round each sample to the chip's 15-bit domain, run the exact law,
  // and convert back. Using one implementation guarantees the engine and the unit test cannot disagree.
  const int i = std::clamp(static_cast<int>(std::floor(std::clamp(fraction, 0.0, 1.0) * 256.0)), 0,
                           kPhaseCount - 1);
  const auto quantise = [](double sample) {
    return static_cast<int>(std::clamp(std::lround(sample), -16384L, 16383L));
  };
  return static_cast<double>(interpolatePcm(quantise(oldest), quantise(older), quantise(old),
                                            quantise(newest), i));
}

}  // namespace akseq::chip::snes
