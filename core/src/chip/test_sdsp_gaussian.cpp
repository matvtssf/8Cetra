// Tests for the S-DSP Gaussian interpolation kernel (docs/189 P3c-5), pinned to the documented hardware law.
//
// The table is DATA from documented hardware material (see snes_gaussian_table.h); these checks verify the values
// the documentation prints, the table's monotonicity, and the EXACT arithmetic law from fullsnes: the four products
// (oldest, older, old, newest) are each shifted right by 10 and the sum is shifted once more by 1. The law is
// pinned on known inputs, because "sounds smoother" is not a test: e.g. (100, 200, 300, 400) at phase 0 must give
// exactly 199, and at phase 255 exactly 299.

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

  std::printf("== S-DSP gaussian: the documented table ==\n");
  check(SdspGaussian::table(0) == 0, "table[0] = 0 (the documentation's value)");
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

  std::printf("== S-DSP gaussian: the exact documented arithmetic ==\n");
  // (oldest, older, old, newest) = (100, 200, 300, 400) at i=0:
  //   (table[255]*100)>>10 = 36, (table[511]*200)>>10 = 254, (table[256]*300)>>10 = 109, (table[0]*400)>>10 = 0
  //   sum 399, SAR 1 -> 199.
  check(SdspGaussian::interpolatePcm(100, 200, 300, 400, 0) == 199,
        "phase 0 on (100,200,300,400) is exactly 199 (per-term SAR 10, then SAR 1)");
  // Same samples at i=255: 0 + 73 + 382 + 144 = 599, SAR 1 = 299.
  check(SdspGaussian::interpolatePcm(100, 200, 300, 400, 255) == 299,
        "phase 255 on (100,200,300,400) is exactly 299");
  // THE PHASE MOVES THE CENTRE FROM 'older' TO 'old': that is the chip's one-sample group delay.
  check(SdspGaussian::interpolatePcm(0, 1000, 0, 0, 0) == 637,
        "phase 0 centres on 'older' (table[511] = 1305, 637 after the shifts)");
  check(SdspGaussian::interpolatePcm(0, 0, 1000, 0, 255) == 637,
        "phase 255 centres on 'old' (table[511] on that lane)");
  // DC: the four lanes sum to 2048 within one count, so a constant input survives the truncating arithmetic.
  bool dcUnity = true;
  const int phases[] = {0, 1, 17, 64, 128, 200, 254, 255};
  for (const int phase : phases) {
    const int out = SdspGaussian::interpolatePcm(1000, 1000, 1000, 1000, phase);
    if (out < 998 || out > 1002) dcUnity = false;
  }
  check(dcUnity, "a constant input is preserved to within two counts at every phase (DC unity)");

  std::printf("== S-DSP gaussian: the double form agrees with the law ==\n");
  check(SdspGaussian::interpolate(100.0, 200.0, 300.0, 400.0, 0.0) == 199.0,
        "the double form at fraction 0 is the same 199");
  check(SdspGaussian::interpolate(1000.0, 1000.0, 1000.0, 1000.0, 0.5) >= 998.0 &&
            SdspGaussian::interpolate(1000.0, 1000.0, 1000.0, 1000.0, 0.5) <= 1002.0,
        "the double form preserves DC at half a sample");
  check(SdspGaussian::interpolate(0.0, 1000.0, 0.0, 0.0, 0.0) == 637.0,
        "an impulse on 'older' is smoothed, not passed through at full scale");

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
