// Tests for the MIDI import calibration laws (docs/153 §153.4, midi_calibration.h).
//
// WHY. The modal's promise is "the driver's own vibrato, calibrated from your file" — so the arithmetic
// that turns a CC1 value into a target depth operand, a pitch-bend gesture into cents, and a gesture into
// an 0xA4 step + 0xD8 residual has to be pinned. These are the numbers that would silently play the wrong
// depth or the wrong pitch if a law or a capability field were edited carelessly.
//
// Fixture-free: pure functions over the capability table.

#include "akseq/config/target_effects.h"
#include "akseq/midi/midi_calibration.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkNear(double got, double want, double tolerance, const std::string& what) {
  ++g_checks;
  if (!std::isfinite(got) || std::fabs(got - want) > tolerance) {
    ++g_failures;
    std::printf("  FAIL: %s (got %.4f, want %.4f)\n", what.c_str(), got, want);
  }
}

const akseq::config::TargetEffectCapabilities& caps(const char* id) {
  static const akseq::config::TargetEffectCapabilities empty{};
  const akseq::config::TargetEffectCapabilities* found =
      akseq::config::targetEffectCapabilities(id);
  ++g_checks;
  if (found == nullptr) {
    ++g_failures;
    std::printf("  FAIL: no capability row for '%s'\n", id);
    return empty;
  }
  return *found;
}

}  // namespace

int main() {
  using namespace akseq::midi;

  std::printf("== source units: bend and CC1 ==\n");
  checkNear(bendValueToCents(8192, 2.0), 0.0, 1e-9, "centre bend is zero cents");
  checkNear(bendValueToCents(12288, 2.0), 100.0, 1e-9, "half up on a 2 st range is +100 cents");
  checkNear(bendValueToCents(4096, 2.0), -100.0, 1e-9, "half down is -100 cents");
  checkNear(bendValueToCents(16383, 12.0), 1199.85, 0.2, "full up on a 12 st range is ~1200 cents");
  checkNear(bendValueToCents(0, 12.0), -1200.0, 0.2, "full down on a 12 st range is ~-1200 cents");
  checkNear(bendValueToCents(99999, 2.0), bendValueToCents(16383, 2.0), 1e-9,
            "out-of-range bend values clamp");
  checkNear(modulationCcToCents(0, 50.0), 0.0, 1e-9, "CC1 0 is no modulation");
  checkNear(modulationCcToCents(127, 50.0), 50.0, 1e-9, "CC1 127 is the declared depth (GM default 50 c)");
  checkNear(modulationCcToCents(64, 200.0), 100.787, 0.01,
            "CC1 64 with a 200 c RPN 5 range is ~100.8 c");

  std::printf("== target depth: the PlayStation law ==\n");
  {
    const auto& law = caps("ff7").vibrato;
    checkNear(law.centsPerDepthUnit, 1.0175, 1e-9, "ff7 depth law is the measured 1.0175 c/unit");
    check(targetVibratoDepthOperand(100.0, law) == 98, "100 c on ff7 -> depth 98");
    check(targetVibratoDepthOperand(60.0, law) == 59, "60 c on ff7 -> depth 59");
    check(targetVibratoDepthOperand(0.0, law) == 0, "no modulation -> depth 0");
    bool clamped = false;
    const int large = targetVibratoDepthOperand(300.0, law, &clamped);
    check(!clamped, "300 c fits the large range, not clamped");
    check(large == (0x80 | 55), "300 c on ff7 -> bit7 set + 55 large-range units");
    clamped = false;
    const int tooBig = targetVibratoDepthOperand(1000.0, law, &clamped);
    check(tooBig == (0x80 | 127) && clamped, "1000 c clamps to the largest large-range depth");
  }

  std::printf("== target depth: the other laws and the honest refusals ==\n");
  {
    const auto& ff6 = caps("ff6").vibrato;
    checkNear(ff6.centsPerDepthUnit, 0.783, 1e-9, "ff6 depth law is the measured 0.783 c/step");
    check(ff6.depthMax == 63, "ff6 depth is six bits");
    check(targetVibratoDepthOperand(20.0, ff6) == 26, "20 c on ff6 -> depth 26");
    bool clamped = false;
    check(targetVibratoDepthOperand(60.0, ff6, &clamped) == 63 && clamped,
          "60 c on ff6 clamps to its 63-step maximum");
    check(targetVibratoDepthOperand(50.0, caps("ff4").vibrato) == 0,
          "ff4 has no cents-per-unit law: no operand is invented");
    check(targetVibratoDepthOperand(12.5, caps("it").vibrato) == 2,
          "12.5 c on IT -> depth 2 (6.25 c per unit)");
  }

  std::printf("== target rate: AKAO law, and not-derivable elsewhere ==\n");
  {
    const auto& ff7 = caps("ff7").vibrato;
    check(targetVibratoRateCode(6.25, ff7, 6) == 1, "6.25 Hz on the sine form is rate code 1");
    check(targetVibratoRateCode(3.125, ff7, 6) == 2, "3.125 Hz is rate code 2");
    check(targetVibratoRateCode(0.0, ff7, 6) == -1, "zero Hz is not derivable");
    check(targetVibratoRateCode(100.0, ff7, 6) == 1, "faster than the grid clamps to the fastest code");
    check(targetVibratoRateCode(6.25, caps("ff6").vibrato, 6) == -1,
          "ff6's rate law is not the AKAO law: the calibration refuses rather than guessing");
    check(targetVibratoRateCode(6.25, caps("ff4").vibrato, 6) == -1,
          "ff4's rate law is not the AKAO law: refused");
    check(targetVibratoRateCode(6.25, caps("it").vibrato, 6) == -1,
          "IT's rate is tempo-relative: refused");
  }

  std::printf("== delay clamping ==\n");
  check(targetVibratoDelayTicks(24, 255) == 24, "a detected 24-tick delay is written as 24");
  check(targetVibratoDelayTicks(-5, 255) == 0, "a negative delay clamps to zero");
  check(targetVibratoDelayTicks(400, 255) == 255, "a delay past the operand maximum clamps");
  check(targetVibratoDelayTicks(24, 0) == 0, "a target with no delay operand gets zero");

  std::printf("== pitch slide: whole semitones + residual ==\n");
  {
    TargetPitchSlide slide = targetPitchSlide(250.0, -128, 127);
    check(slide.semitones == 3, "250 cents rounds to a 3-semitone 0xA4 step");
    checkNear(slide.residualCents, -50.0, 1e-9, "and leaves a -50 cent 0xD8 residual");
    slide = targetPitchSlide(1200.0, -128, 127);
    check(slide.semitones == 12 && slide.residualCents == 0.0, "1200 cents is a clean 12-semitone slide");
    slide = targetPitchSlide(-250.0, -128, 127);
    check(slide.semitones == -3, "the sign of the gesture is kept");
    checkNear(slide.residualCents, 50.0, 1e-9, "and the residual flips with it");
    slide = targetPitchSlide(12750.0, -128, 127);
    check(slide.semitones == 127, "a gesture past the step range clamps to 127 semitones");
    checkNear(slide.residualCents, 50.0, 1e-9, "the clamped part stays in the residual");
    slide = targetPitchSlide(400.0, -5, 5);
    check(slide.semitones == 4 && slide.residualCents == 0.0, "the target's own step limit is honoured");
  }

  std::printf("== tuning residual: the 0xD8 grid ==\n");
  {
    const auto& ff7 = caps("ff7");
    checkNear(ff7.tuningCentsPerUnit, 9.375, 1e-9, "the residual grid is 9.375 cents per unit");
    const int operand = targetTuningResidualOperand(100.0, ff7);
    check(operand == 11, "100 cents rounds to operand 11 on the 9.375 c grid");
    checkNear(targetTuningResidualCents(operand, ff7), 103.125, 1e-9,
              "the written operand actually produces 103.125 cents (reported honestly)");
    check(targetTuningResidualOperand(-100.0, ff7) == -11, "negative fine tuning is symmetric");
    check(targetTuningResidualOperand(2000.0, ff7) == 127, "past the grid clamps to +127");
    check(targetTuningResidualOperand(-2000.0, ff7) == -128, "and to -128 on the other side");
    akseq::config::TargetEffectCapabilities noTuning = ff7;
    noTuning.tuningCentsPerUnit = 0.0;
    check(targetTuningResidualOperand(100.0, noTuning) == 0,
          "a target with no standing-pitch grid gets no residual");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
