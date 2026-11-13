// Tests for the S-DSP shared noise generator (docs/189 P3c-7), pinned to the documented law.
//
// The exact update from fullsnes is
//   Level = ((Level SHR 1) AND 3FFFh) OR ((Level.Bit0 XOR Level.Bit1) SHL 14)
// starting at -4000h at the selected FLG noise rate. These checks pin the first four levels from that starting value
// (they are computed by hand from the law in the test's comments), the rate periods, and the stopped state.

#include "akseq/chip/snes_dsp_noise.h"

#include <cstdio>
#include <cstdint>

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
  using akseq::chip::snes::SdspNoise;

  std::printf("== S-DSP noise: the documented rate table ==\n");
  check(SdspNoise::periodForRate(0) == 0, "rate 0 stops the generator");
  check(SdspNoise::periodForRate(1) == 2048, "rate 1 is 2048 samples (64 ms)");
  check(SdspNoise::periodForRate(31) == 1, "rate 31 updates every sample");

  std::printf("== S-DSP noise: the LFSR law from -4000h ==\n");
  {
    SdspNoise noise;
    noise.reset();
    noise.configure(31);  // every sample
    check(noise.level() == -16384, "the generator starts at -4000h (-16384)");
    // 0x4000: bit0 = 0, bit1 = 0 -> shift to 0x2000, tap 0 -> 0x2000 = +8192.
    noise.step();
    check(noise.level() == 8192, "first step is exactly 0x2000 (+8192)");
    // 0x2000: bit0 = 0, bit1 = 0 -> 0x1000 = +4096.
    noise.step();
    check(noise.level() == 4096, "second step is exactly 0x1000 (+4096)");
    // 0x1000: bit0 = 0, bit1 = 0 -> 0x0800 = +2048.
    noise.step();
    check(noise.level() == 2048, "third step is exactly 0x0800 (+2048)");
    // 0x0800: bit0 = 0, bit1 = 0 -> 0x0400 = +1024.
    noise.step();
    check(noise.level() == 1024, "fourth step is exactly 0x0400 (+1024)");
  }
  {
    SdspNoise noise;
    noise.reset();
    noise.configure(1);  // one update per 2048 samples
    for (int i = 0; i < 2047; ++i) noise.step();
    check(noise.level() == -16384, "rate 1 holds the level for 2047 samples");
    noise.step();
    check(noise.level() == 8192, "rate 1 updates on its 2048th sample");
  }
  {
    SdspNoise noise;
    noise.reset();
    noise.configure(0);  // stopped
    for (int i = 0; i < 1000; ++i) noise.step();
    check(noise.level() == -16384, "rate 0 holds the level (stopped)");
  }
  {
    // A longer run must stay inside the documented 15-bit range.
    SdspNoise noise;
    noise.reset();
    noise.configure(31);
    bool inRange = true;
    for (int i = 0; i < 100000; ++i) {
      noise.step();
      if (noise.level() < -16384 || noise.level() > 16383) inRange = false;
    }
    check(inRange, "the LFSR output stays inside -4000h..+3FFFh");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
