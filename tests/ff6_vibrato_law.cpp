// THE FF6 VIBRATO LAW, PINNED AGAINST THE CARTRIDGE.
//
// The user's bug #4: "The vibrato is not playing correctly, it's either really slow or not very deep." Both
// halves were real, and both were measured on the cartridge with `scratch/lead/ff6_lfo_phase.py` -- the
// driver's own LFO phase accumulator at ARAM `$F8C0 + voice` for the RATE, and the voice's DSP pitch register
// for the DEPTH:
//
//     `118 Gau`    track 0: FF6 (depth 18, rate 23) -> 4.94 Hz, ~71 cents peak to peak   [OLD RIG]
//     `111 Shadow` track 0: FF6 (depth 18, rate 35) -> 7.51 Hz                           [OLD RIG]
//
// THOSE TWO NUMBERS WERE 0.81x SLOW, and 2026-10-19's direct measurement supersedes them (docs/82 3.1).
// A one-note .spc on the same driver renders increment 340 (rate 23, depth 18) as a 6.14 Hz triangle;
// the same rig's 48-tick phrase lasts 1.310 s against 1.302 s predicted by the driver's 36.8664 Hz
// timer, proving the rig runs at real time. The old pair is exactly 0.81x of that law (4.94/6.12,
// 7.51/9.22), i.e. one scale error in the old rig, not a different law. The resolved law is
//      f = increment * kFf6LfoStepHz / kFf6LfoPhaseWord  =  increment * 2359.45 / 131072
// = 0.018 Hz per increment.
//
// and our side before this round:
//
//     rate 0.33 Hz  -- because `kFf6LfoStepHz` came from an anchor that was 15.4x too low
//     depth 21 cents -- because every FF6 depth in the common band mapped to a flat FF7 depth of 20
//
// THE RATE SCALE, AS OF 2026-10-19: 0.018 Hz per increment. Both the old pair and the new point agree on
// the law's shape (512/341 = 1.50 against 9.22/6.12 = 1.51); the old scale was 0.81x too small.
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
#include "akseq/play/lfo_forms.h"  // LfoForm: the emitted shape's loop length is part of the rate law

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
  near(gau.sourceHz, 6.14, 0.10, "118 Gau (rate 23, depth 18) is the cartridge's 6.14 Hz (2026-10-19)");
  near(shadow.sourceHz, 9.22, 0.10, "111 Shadow (rate 35, depth 18) is the cartridge's 9.22 Hz (same law)");
  near(shadow.sourceHz / gau.sourceHz, 1.51, 0.03,
       "and the two scale like their increments, 512/341, which is what says the increment law was right");

  // THE TARGET IS FF7's GRID, WHICH IS LOOP-AWARE (docs/82 section 1.1, measured; commit 59eabf4). FF7's LFO
  // advances ONE TABLE ENTRY per `rate` effects clocks, so a form's audible rate is
  // loopEntries x code / 243.858 Hz - the loop length is part of the rate law. The FF6 convert path emits
  // SHAPE 0, whose loop is TWO entries (kForm00: {+full, -full}), so the audible rate of a code is
  // (kFf7LfoHzAtRate1 x 39) / (code x 2). The old `6.25/code` grid assumed shape 6's 39-entry loop; it
  // rendered FF6's vibrato ~19x too fast and is exactly the defect this law replaced. The resolved
  // 6.12 Hz cannot be exact on the integer grid - code 20 = 6.094 Hz, code 19 = 6.414 Hz - so the test
  // derives the expected code from the law rather than copying the conversion's output.
  const akseq::play::LfoForm* shape0 = akseq::play::lfoForm(0);
  const int shape0Loop = shape0 != nullptr ? static_cast<int>(shape0->count - 3 - shape0->loopStart) : 2;
  const akseq::play::LfoForm* shape6 = akseq::play::lfoForm(6);
  const int shape6Loop = shape6 != nullptr ? static_cast<int>(shape6->count - 3 - shape6->loopStart) : 39;
  const double ff7StepHz = akseq::codec::snes::kFf7LfoHzAtRate1 * static_cast<double>(shape6Loop);
  const auto ff6LoopAwareCode = [&](double sourceHz) {
    return static_cast<int>(std::lround(ff7StepHz / (sourceHz * static_cast<double>(shape0Loop))));
  };
  check(gau.targetRate == ff6LoopAwareCode(gau.sourceHz) &&
            shadow.targetRate == ff6LoopAwareCode(shadow.sourceHz),
        "both land on the loop-aware FF7 rate code for the shape 0 (2-entry loop) they emit");
  near(gau.targetHz, ff7StepHz / (static_cast<double>(gau.targetRate) * shape0Loop), 0.001,
       "and that code means that many Hz under the shape 0 loop law");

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
  const std::pair<int, double> fixtures[2] = {{5, 6.14}, {3, 9.22}};
  for (const auto& want : fixtures) {
    const auto seq = akseq::codec::snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(want.first));
    check(seq.ok(), "song " + std::to_string(want.first) + " decodes");
    if (!seq.ok()) continue;
    int rateCode = -1;
    int shape = -1;
    int depth = -1;
    for (const auto& track : seq.value.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xB4 && rateCode < 0) {
          rateCode = e.raw[1];
          shape = e.raw[2];
        }
        if (e.opcode == 0xB5 && depth < 0) depth = e.raw[0];
      }
      if (rateCode >= 0 && depth >= 0) break;
    }
    std::printf("    song %d: 0xB4 rate code %d (shape %d), 0xB5 depth %d\n", want.first, rateCode, shape,
                depth);
    // THE CONVERT PATH EMITS SHAPE 0, so the code must be the shape 0 (2-entry-loop) code for the
    // cartridge's measured frequency - derived from the law, not read back from the conversion.
    const int expectedCode = ff6LoopAwareCode(want.second);
    check(rateCode == expectedCode && shape == 0,
          "the emitted rate code is the loop-aware shape 0 code " + std::to_string(expectedCode) +
              " for the cartridge's " + std::to_string(want.second) + " Hz");
    // The nearest-grid residual: 9.22 Hz sits between code 14 (8.705) and code 13 (9.375), so 13 is the
    // nearest and 1.7 % high; 12 would be 10.156 (10.2 % high). The residual is FF7's integer grid, not the
    // source law, and it is bounded here rather than hidden.
    near(ff7StepHz / (static_cast<double>(rateCode) * shape0Loop), want.second, 0.20,
         "and the code's audible rate is the cartridge's frequency on the shape 0 loop law (nearest grid "
         "point)");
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
