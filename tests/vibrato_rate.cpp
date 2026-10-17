// Akao Sequencer — the AKAO vibrato RATE code, pinned.
//
// 0xB4's second operand is a rate code, not a frequency. Reading it as a frequency made `rate 1` a
// 1 Hz LFO, and the user's recording of a real PSF SPU player says rate 1 is ~160 ms - measured with a
// parabolic-interpolated autocorrelation pitch track on the solo flute (scratch/vib_measure.py), which
// is a 1051 ms period on our side before this fix. The anchor and the reason codes 2..10 are NOT
// derived are recorded in player.h beside the function; what this file pins is the numbers.
//
// WHAT THIS TEST DOES AND DOES NOT CATCH, measured rather than assumed. Reverting the call site in
// player.cpp to `static_cast<double>(cue.a)` does NOT fail this file - it tests the conversion
// function, and that function is still correct in player.h. The call-site regression is caught by the
// render measurement instead (scratch/vib_measure.py on a solo flute): reverting it moves the detected
// LFO period from 149 ms back to 1051 ms, against the reference recording's 160 ms. Both facts are
// recorded here because a test that looks like it guards the wiring but does not is worse than none.

#include <cmath>
#include <cstdint>
#include <cstdio>

#include "akseq/play/player.h"
#include "test_harness.h"

using akseq::play::kAkaoVibratoRate1Hz;
using akseq::play::lfoRateHzForCode;
using akseq::play::vibratoRateHzForCode;

int main() {
  std::printf("test_vibrato_rate: the rate operand is a code, not a frequency\n");

  const double hz1 = vibratoRateHzForCode(1);
  const double periodMs1 = 1000.0 / hz1;
  std::printf("    rate 1 -> %.2f Hz -> %.1f ms per cycle\n", hz1, periodMs1);
  std::printf("      reference recordings (real PSF SPU player, both rate 1):\n");
  std::printf("        Tifa's Theme flute  160 ms   (handover: 140-156 ms cluster)\n");
  std::printf("        Barret's Theme horn 144 ms\n");

  // THE ANCHOR. rate 1 must land inside the measured band, and it must not be 1 Hz.
  AKSEQ_CHECK(std::fabs(hz1 - kAkaoVibratoRate1Hz) < 1e-12);
  AKSEQ_CHECK(periodMs1 > 140.0 && periodMs1 < 165.0);
  // The bug this test exists to catch: the old code returned the operand itself.
  AKSEQ_CHECK(hz1 > 2.0);
  AKSEQ_CHECK(std::fabs(periodMs1 - 1000.0) > 500.0);
  // And it is close to the reference rather than merely inside a wide band: the anchor is 151.5 ms
  // against a measured 160 ms, a 5.6% difference, where the old behaviour was 567% out.
  AKSEQ_CHECK(std::fabs(periodMs1 - 160.0) < 15.0);

  // Code 0 does not occur; it is treated as the slowest setting (code 1) rather than silencing.
  AKSEQ_CHECK(std::fabs(vibratoRateHzForCode(0) - kAkaoVibratoRate1Hz) < 1e-12);

  // Driver routine 0x8002ED74 uses the rate operand as a tick countdown divisor at 120($s0).
  // Each step takes `code` driver ticks, so frequency is kAkaoVibratoRate1Hz / code.
  // Higher rate operands make vibrato SLOWER monotonically.
  for (int code = 2; code <= 10; ++code) {
    AKSEQ_CHECK(std::fabs(vibratoRateHzForCode(code) - (kAkaoVibratoRate1Hz / static_cast<double>(code))) < 1e-12);
  }

  std::printf("    code -> Hz:");
  for (int code = 0; code <= 10; ++code) std::printf(" %d:%.2f", code, vibratoRateHzForCode(code));
  std::printf("\n");

  // Strictly monotonic decreasing: code 2 is half speed of code 1, code 3 is 1/3 speed, etc.
  for (int code = 1; code < 10; ++code) {
    AKSEQ_CHECK(vibratoRateHzForCode(code + 1) < vibratoRateHzForCode(code));
  }

  // --- lfoRateHzForCode: shape-aware driver tick calculation ---
  // For Shape 6 (loopLength = 39), lfoRateHzForCode matches vibratoRateHzForCode exactly.
  for (int code = 1; code <= 10; ++code) {
    AKSEQ_CHECK(std::fabs(lfoRateHzForCode(code, 6) - vibratoRateHzForCode(code)) < 1e-12);
  }

  // For 2-step alternating flutter shapes (Shape 5 and Shape 3, loopLength = 2),
  // as used in Hurry, Faster! BSine/Moog lead (B4 rate 3 shape 3, B8 rate 3 shape 5):
  // Table steps at (6.25 * 39) / 3 = 81.25 steps/sec -> frequency = 81.25 / 2 = 40.625 Hz flutter.
  const double flutterHz5 = lfoRateHzForCode(3, 5);
  const double flutterHz3 = lfoRateHzForCode(3, 3);
  std::printf("    flutter rate 3 shape 5 (tremolo) -> %.2f Hz\n", flutterHz5);
  std::printf("    flutter rate 3 shape 3 (vibrato) -> %.2f Hz\n", flutterHz3);
  AKSEQ_CHECK(std::fabs(flutterHz5 - 40.625) < 1e-3);
  AKSEQ_CHECK(std::fabs(flutterHz3 - 40.625) < 1e-3);

  return akseq::chip::test::finish("test_vibrato_rate");
}
