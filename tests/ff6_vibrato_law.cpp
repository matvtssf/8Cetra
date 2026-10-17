// THE FF6 VIBRATO LAW, PINNED AGAINST THE CARTRIDGE.
//
// The user's bug #4: "The vibrato is not playing correctly, it's either really slow or not very deep." Both
// halves were real, and both were measured on the cartridge with `scratch/lead/ff6_lfo_phase.py` -- the
// driver's own LFO phase accumulator at ARAM `$F8C0 + voice` for the RATE, and the voice's DSP pitch register
// for the DEPTH:
//
//     `118 Gau`    track 0: FF6 (depth 18, rate 23) -> 4.94 Hz, ~71 cents peak to peak
//     `111 Shadow` track 0: FF6 (depth 18, rate 35) -> 7.51 Hz
//
// and our side before this round:
//
//     rate 0.33 Hz  -- because `kFf6LfoStepHz` came from an anchor that was 15.4x too low
//     depth 21 cents -- because every FF6 depth in the common band mapped to a flat FF7 depth of 20
//
// THE RATE SCALE. `f = increment * kFf6LfoStepHz / kFf6LfoPhaseWord`, and the increment law was already right:
// 512/341 = 1.50 against the frequencies' 7.51/4.94 = 1.52. So only k moved, to 1910 = the mean of the two
// implied values (1922.6 at 512, 1898.6 at 341, 1.3 % apart).
//
// THE DEPTH SCALE. `player.cpp` gives the narrow branch `65.1 * (raw & 0x7F) / 128` cents PEAK, i.e. 1.017
// cents peak to peak per unit, and a render agrees (FF7 depth 20 -> 21 cents measured). FF6 depth 18 wants
// ~71 and ~57 cents, so the FF7 depth wants to be ~70 and ~56 -- ~63 in the middle -- and FF6's depth is the
// DIVISOR, so the mapping is `18 * 63 / depth`.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

void near(double got, double want, double tolerance, const std::string& what) {
  const bool ok = std::fabs(got - want) <= tolerance;
  std::printf("  %s %s (got %.3f, want %.3f +/- %.3f)\n", ok ? "pass" : "FAIL", what.c_str(), got, want,
              tolerance);
  if (!ok) ++g_failures;
}

}  // namespace

int main() {
  std::printf("ff6_vibrato_law: the two calibrated halves of the FF6 LFO\n");

  // ---- the rate, against the cartridge's two fixtures --------------------------------------------
  const auto gau = akseq::codec::snes::ff6ConvertLfoRateWithDepth(23, 18);
  const auto shadow = akseq::codec::snes::ff6ConvertLfoRateWithDepth(35, 18);
  near(gau.sourceHz, 4.94, 0.10, "118 Gau (rate 23, depth 18) is the cartridge's 4.94 Hz");
  near(shadow.sourceHz, 7.51, 0.10, "111 Shadow (rate 35, depth 18) is the cartridge's 7.51 Hz");
  near(shadow.sourceHz / gau.sourceHz, 1.52, 0.03,
       "and the two scale like their increments, 512/341, which is what says the increment law was right");

  // THE TARGET IS FF7's GRID, which cannot express 4.94 Hz: `6.25 / code` gives code 1 = 6.25 Hz or code 2 =
  // 3.125 Hz. Code 1 is the closer and is what both fixtures get; the residual error is the grid's, not ours.
  check(gau.targetRate == 1 && shadow.targetRate == 1,
        "both land on FF7 rate code 1 (6.25 Hz), the nearest the target's law can do");
  near(gau.targetHz, 6.25, 0.001, "and that code means 6.25 Hz");

  // ---- the depth, asserted on what we EMIT rather than on the internal function -------------------
  //
  // `ff6DepthToFf7` is internal to the converter, and the observable is better anyway: decode the two songs
  // the cartridge was measured on and read the `0xB4`/`0xB5` pair the converter emits for the vibrato track.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* env = std::getenv("AKSEQ_FF6_ROM");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
  // AUDIT 04 T-14: use the fixture directory CMake defines, not the process CWD (see the other FF6 tests).
#ifdef AKSEQ_FF6_DIR
  const std::string path = env != nullptr ? env : AKSEQ_FF6_DIR "/Final Fantasy VI (Japan).sfc";
#else
  const std::string path = env != nullptr ? env : "FF6SNES/Final Fantasy VI (Japan).sfc";
#endif
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::printf("SKIP: no ROM at %s\n", path.c_str());
    return 3;
  }
  const std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), {});
  const std::pair<int, double> fixtures[2] = {{5, 4.94}, {3, 7.51}};
  for (const auto& want : fixtures) {
    const auto seq = akseq::codec::snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(want.first));
    check(seq.ok(), "song " + std::to_string(want.first) + " decodes");
    if (!seq.ok()) continue;
    int rateCode = -1;
    int depth = -1;
    for (const auto& track : seq.value.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xB4 && rateCode < 0) rateCode = e.raw[1];
        if (e.opcode == 0xB5 && depth < 0) depth = e.raw[0];
      }
      if (rateCode >= 0 && depth >= 0) break;
    }
    std::printf("    song %d: 0xB4 rate code %d, 0xB5 depth %d\n", want.first, rateCode, depth);
    check(rateCode == 1,
          "the emitted rate code is 1 (6.25 Hz), the nearest FF7 has to the cartridge's " +
              std::to_string(want.second) + " Hz");
    // THE DEPTH TARGET COMES FROM THE USER'S OWN A/B FILE (`cello_comparison_vibrato.wav`, take 1 ours, take 2
    // ChipSynth SFC). On the windows whose vibrato sidebands are symmetric -- a clean vibrato, no note change
    // inside -- the SFC measures 25-29 cents peak to peak, and our player turns a FF7 depth into 1.017 cents
    // per unit. So the emitted depth must sit near 27, and the window below is the measurement +/- a margin.
    //
    // MY FIRST CALIBRATION SAID 63 AND WAS 2.3x TOO DEEP. It came from the Mesen pitch trace, whose "held note"
    // window allowed +/-100 cents of drift -- which a portamento fits as well as a vibrato.
    check(depth >= 22 && depth <= 34,
          "the emitted depth is in the 22..34 window the SFC's 25-29 cents asks for (" +
              std::to_string(depth) + "); the flat 20 it started at gave 21 cents and the 63 I first "
              "calibrated gave 64");
  }

  if (g_failures == 0) std::printf("ff6_vibrato_law: PASS\n");
  else std::printf("ff6_vibrato_law: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
