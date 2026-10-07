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

  // Code 0 does not occur (the census found rates 1, 2 and 3 only: 1074, 2 and 1 events in 1077); it is
  // treated as the slowest setting rather than as "no vibrato", because a zero rate must not silence
  // the modulator.
  AKSEQ_CHECK(std::fabs(vibratoRateHzForCode(0) - kAkaoVibratoRate1Hz) < 1e-12);

  // Codes 2..10 are NOT derived from anything. On 0xB4 they are 3 events out of 1077; on 0xB8 they are
  // 9 events in 8 songs (rates 1 x6, 2, 3, 10). Neither is touched by this fix, so both keep the
  // previous reading. Pinned as a record of that fact,
  // not as an endorsement: if the driver's rate table is ever read out of the MIPS image, this is the
  // loop to replace.
  for (int code = 2; code <= 10; ++code) {
    AKSEQ_CHECK(std::fabs(vibratoRateHzForCode(code) - static_cast<double>(code)) < 1e-12);
  }
  std::printf("    codes 2..10 keep the operand-as-Hz reading (unverified; tremolo only)\n");

  std::printf("    code -> Hz:");
  for (int code = 0; code <= 10; ++code) std::printf(" %d:%.1f", code, vibratoRateHzForCode(code));
  std::printf("\n");

  // THE DISCONTINUITY THE FALLBACK CREATES, recorded rather than hidden. Anchoring code 1 at 6.6 Hz
  // while codes 2..10 keep the operand-as-Hz reading makes the mapping NON-MONOTONIC: code 2 comes out
  // SLOWER than code 1, which no rate table would ever do. This is the measured cost of fixing the one
  // code that occurs and refusing to invent the rest. If the driver's table is ever read out of the
  // MIPS image, this assertion is the one that must be replaced by a monotonic table.
  AKSEQ_CHECK(vibratoRateHzForCode(2) < vibratoRateHzForCode(1));
  AKSEQ_CHECK(vibratoRateHzForCode(3) > vibratoRateHzForCode(2));  // above the seam it does rise

  return akseq::chip::test::finish("test_vibrato_rate");
}
