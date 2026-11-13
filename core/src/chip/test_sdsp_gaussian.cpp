// Tests for the S-DSP Gaussian interpolation kernel (docs/189 P3c-5), pinned to the documented table.
//
// The table is DATA from SnesLab's "S-DSP/Gaussian Filter" page (see snes_gaussian_table.h); these checks verify the
// values the page itself prints, the table's monotonicity, the DC-unity property (weights sum to 2048 +- 1), the
// phase-to-sample assignment (p=0 peaks on the current sample, p=255 on the next), the symmetry, and that the
// engine-facing double form agrees with the integer form on the same inputs.

#include "akseq/chip/snes_gaussian.h"

#include <cstdio>
#include <cstdlib>
#include <cmath>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what);
  }
}

}  // namespace

int main() {
  using akseq::chip::snes::SdspGaussian;

  std::printf("== S-DSP gaussian: the documented table (SnesLab) ==\n");
  check(SdspGaussian::table(0) == 0, "table[0] = 0 (the page's value)");
  check(SdspGaussian::table(128) == 58, "table[128] = 58");
  check(SdspGaussian::table(255) == 370, "table[255] = 370");
  check(SdspGaussian::table(256) == 374, "table[256] = 374");
  check(SdspGaussian::table(384) == 969, "table[384] = 969");
  check(SdspGaussian::table(511) == 1305, "table[511] = 1305 (the table's maximum)");
  bool monotonic = true;
  for (int i = 1; i < 512; ++i) {
    if (SdspGaussian::table(i) < SdspGaussian::table(i - 1)) monotonic = false;
  }
  check(monotonic, "the table is non-decreasing (a Gaussian integral's left half)");

  std::printf("== S-DSP gaussian: DC unity and phase assignment ==\n");
  bool dcUnity = true;
  const int phases[] = {0, 1, 17, 64, 128, 200, 254, 255};
  for (const int phase : phases) {
    const int out = SdspGaussian::interpolatePcm(1000, 1000, 1000, 1000, phase);
    if (out < 999 || out > 1001) dcUnity = false;
  }
  check(dcUnity, "a constant input is preserved to within one count at every phase (DC unity)");

  // p = 0: the weight on the current sample is table[511] = 1305 / 2048 ~= 0.637; p = 255: on the next sample.
  const int current = SdspGaussian::interpolatePcm(0, 1000, 0, 0, 0);
  const int next = SdspGaussian::interpolatePcm(0, 0, 1000, 0, 255);
  check(std::abs(current - next) <= 1 && current > 600 && current < 680,
        "p=0 peaks on the current sample and p=255 on the next, at ~0.637 of it");
  // SYMMETRY: reversing the samples and complementing the phase gives the same result (within rounding).
  const int forward = SdspGaussian::interpolatePcm(100, 400, 700, 1000, 90);
  const int reversed = SdspGaussian::interpolatePcm(1000, 700, 400, 100, 165);
  check(std::abs(forward - reversed) <= 1, "the kernel is symmetric under p <-> 255-p with reversed samples");

  std::printf("== S-DSP gaussian: the engine-facing form ==\n");
  const double asDouble = SdspGaussian::interpolate(100.0, 400.0, 700.0, 1000.0, 90.0 / 256.0);
  const double asInt = static_cast<double>(forward);
  check(std::abs(asDouble - asInt) <= 1.0, "the double form agrees with the integer form on the same inputs");
  check(std::abs(SdspGaussian::interpolate(1000, 1000, 1000, 1000, 0.5) - 1000.0) < 1.0,
        "the double form preserves DC at half phase");
  // A gaussian filter SMOOTHS: an impulse on the CURRENT sample is weighted by table[511]/2048 (~0.637), not passed
  // through at full scale.
  const double impulse = SdspGaussian::interpolate(0.0, 1000.0, 0.0, 0.0, 0.0);
  check(impulse > 600.0 && impulse < 700.0, "an impulse at the current sample is smoothed, not passed through");
  const double nextImpulse = SdspGaussian::interpolate(0.0, 0.0, 1000.0, 0.0, 0.0);
  check(nextImpulse > 150.0 && nextImpulse < 220.0,
        "the next sample's weight at phase 0 is the table's inner lane (~0.18), not the current sample's");

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
