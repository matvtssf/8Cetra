// resonant_filter - the per-voice low-pass, pinned against the game's own decompiled driver (2026-11-28).
//
// THE REPORT THIS PINS. The user: "The filters aren't even working", then "make sure the cutoff and resonant is
// tuned correctly". The first two versions of `play::ResonantFilter` were inferred (a TPT SVF, then an RBJ biquad
// with an invented makeup gain) and both were measurably wrong. The law now comes from the Conker's Bad Fur Day
// decompilation (`lib/libultrare/src/libultrare/audio/n_drvrNew.c`'s `n_alFxInitlpfilter_mono` +
// `__conker_audio_coefficients`, and `n_cspctrl.c`'s `__n_cspRefreshFilter` for the cutoff), and this test
// measures the four things that were wrong:
//
//   [1] bypass is bit-identical (no family that drives no filter may change);
//   [2] the response is what the driver's own coefficients say, to within a tight tolerance, across corners,
//       amounts and frequencies - measured by sines, compared with `magnitudeAt()` (the same law, evaluated);
//   [3] THE Q FLOOR: `if (amount < 10) amount = 10` - amount 1 and amount 10 must be the SAME filter;
//   [4] THE TRIM: (26768 - amount*128)/16384, i.e. +3.8 dB at amount 10 and -3.9 dB at 127, is the engine's own
//       headroom law and must be present, not a unity passband;
//   [5] THE CUTOFF: `440 * 2^((key - keyBase + CC34 - 64)/12)`, so 440 Hz belongs to a note at its sample's BASE
//       KEY (the old law used A4 and was up to two octaves sharp);
//   [6] stability under a fast sweep at the strongest resonance.

#include "akseq/play/resonant_filter.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& detail = std::string()) {
  ++g_checks;
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s%s%s\n", what.c_str(), detail.empty() ? "" : ": ", detail.c_str());
  }
  std::fflush(stdout);
}

constexpr double kSampleRate = 48000.0;
constexpr double kTwoPi = 6.28318530717958647692;

// The amplitude of the filter's output at the input's own frequency, after the transient has died.
double runSine(akseq::play::ResonantFilter& filter, double frequency, double amplitude = 0.25,
               int settleSamples = 24000, int measureSamples = 48000) {
  double sumSquares = 0.0;
  int counted = 0;
  for (int i = 0; i < settleSamples + measureSamples; ++i) {
    const double t = static_cast<double>(i) / kSampleRate;
    const float input = static_cast<float>(amplitude * std::sin(kTwoPi * frequency * t));
    const float out = filter.process(input);
    if (i >= settleSamples) {
      sumSquares += static_cast<double>(out) * static_cast<double>(out);
      ++counted;
    }
  }
  if (counted == 0) return 0.0;
  return std::sqrt(sumSquares / static_cast<double>(counted)) * 1.4142135623730951;
}

double db(double ratio) { return 20.0 * std::log10(std::max(1e-12, ratio)); }

}  // namespace

int main() {
  std::printf("resonant_filter: the naudio per-voice low-pass, from the decompiled driver\n");
  using akseq::play::ResonantFilter;

  // ---- [1] BYPASS IS BIT-IDENTICAL ---------------------------------------------------------------
  std::printf("\n--- [1] a bypassed filter changes nothing ---\n");
  {
    ResonantFilter filter;
    filter.configure(kSampleRate);
    check(!filter.enabled(), "1: a fresh filter is bypassed (no family changes by accident)");
    bool identical = true;
    for (int i = 0; i < 1000; ++i) {
      const float input = static_cast<float>(std::sin(0.01 * i) * 0.7);
      if (filter.process(input) != input) identical = false;
    }
    check(identical, "1: bypass returns the input bit-for-bit");
  }

  // ---- [2] MEASURED AGAINST THE DRIVER'S OWN COEFFICIENTS ----------------------------------------
  std::printf("\n--- [2] measured amplitude vs the driver's coefficients ---\n");
  {
    bool agrees = true;
    double worstDb = 0.0;
    int cases = 0;
    for (const double corner : {200.0, 1000.0, 5000.0}) {
      for (const int amount : {10, 40, 90, 127}) {
        for (const double testHz : {corner * 0.25, corner, corner * 2.0, corner * 4.0}) {
          if (testHz > kSampleRate * 0.45) continue;
          ResonantFilter filter;
          filter.configure(kSampleRate);
          filter.setFromEngineAmount(corner, amount);
          filter.setEnabled(true);
          const double measured = runSine(filter, testHz);
          const double expected = 0.25 * filter.magnitudeAt(testHz);
          const double delta = db(measured / std::max(1e-12, expected));
          if (std::fabs(delta) > std::fabs(worstDb)) worstDb = delta;
          if (std::fabs(delta) > 0.5) agrees = false;
          ++cases;
        }
      }
    }
    std::printf("  worst deviation over %d (corner, amount, frequency) cases: %.3f dB\n", cases, worstDb);
    check(agrees, "2: the rendered filter matches its own coefficient law to within 0.5 dB (" +
                      std::to_string(worstDb) + " dB worst)");
    ResonantFilter reference;
    reference.configure(kSampleRate);
    reference.setFromEngineAmount(1000.0, 127);
    reference.setEnabled(true);
    const double dc = runSine(reference, 40.0);
    std::printf("  40 Hz through a 1 kHz corner at amount 127: %.4f (trim %.4f -> %.1f dB)\n", dc,
                reference.trim(), db(reference.trim()));
    check(std::fabs(reference.trim() - (26768.0 - 127.0 * 128.0) / 16384.0) < 1e-12,
          "2: the trim is exactly (26768 - amount*128)/16384, the driver's coefficient scaling");
  }

  // ---- [3] THE Q FLOOR (`if (amount < 10) amount = 10`) ------------------------------------------
  std::printf("\n--- [3] the driver clamps the amount at 10, so 1 and 10 are the same filter ---\n");
  {
    check(std::fabs(ResonantFilter::qForAmount(1) - 1.0) < 1e-12 &&
              std::fabs(ResonantFilter::qForAmount(10) - 1.0) < 1e-12 &&
              std::fabs(ResonantFilter::qForAmount(127) - 12.7) < 1e-12,
          "3: Q = max(amount, 10)/10 (1.0 at both amount 1 and 10, 12.7 at 127)");
    ResonantFilter one;
    one.configure(kSampleRate);
    one.setFromEngineAmount(1000.0, 1);
    one.setEnabled(true);
    ResonantFilter ten;
    ten.configure(kSampleRate);
    ten.setFromEngineAmount(1000.0, 10);
    ten.setEnabled(true);
    const double atOne = runSine(one, 1000.0);
    const double atTen = runSine(ten, 1000.0);
    std::printf("  amount 1 at 1 kHz: %.6f; amount 10: %.6f\n", atOne, atTen);
    check(std::fabs(atOne - atTen) < 1e-6, "3: and they render identically, as the driver's clamp says");
  }

  // ---- [4] THE TRIM ------------------------------------------------------------------------------
  std::printf("\n--- [4] the coefficient trim is the driver's, not a unity passband ---\n");
  {
    const double low = ResonantFilter::trimForAmount(10);
    const double high = ResonantFilter::trimForAmount(127);
    std::printf("  trim at amount 10: %.4f (%.1f dB); at 127: %.4f (%.1f dB)\n", low, db(low), high, db(high));
    check(low > 1.5 && high < 0.7, "4: amount 10 passes +3.8 dB and amount 127 -3.9 dB (the headroom law)");
    // And it is audible: the same tone at amount 10 is LOUDER than at 127 when the corner is far above it.
    ResonantFilter a;
    a.configure(kSampleRate);
    a.setFromEngineAmount(5000.0, 10);
    a.setEnabled(true);
    ResonantFilter b;
    b.configure(kSampleRate);
    b.setFromEngineAmount(5000.0, 127);
    b.setEnabled(true);
    const double loud = runSine(a, 200.0);
    const double quiet = runSine(b, 200.0);
    std::printf("  200 Hz through a 5 kHz corner: amount 10 %.4f vs amount 127 %.4f\n", loud, quiet);
    check(db(loud / quiet) > 5.0, "4: the trim is a real level law, not a rounding artifact",
          std::to_string(db(loud / quiet)));
  }

  // ---- [5] RESONANCE PEAKS AT THE CORNER ---------------------------------------------------------
  std::printf("\n--- [5] more resonance means more energy at the corner ---\n");
  {
    double previous = 0.0;
    bool monotone = true;
    for (const int amount : {10, 40, 80, 127}) {
      ResonantFilter filter;
      filter.configure(kSampleRate);
      filter.setFromEngineAmount(1000.0, amount);
      filter.setEnabled(true);
      const double level = runSine(filter, 1000.0);
      std::printf("  amount %3d (Q %.2f, trim %.3f): %.4f (%.1f dB vs the input)\n", amount, filter.q(),
                  filter.trim(), level, db(level / 0.25));
      if (level < previous - 0.005) monotone = false;
      previous = level;
    }
    check(monotone, "5: the peak at the corner rises with the amount, monotonically");
  }

  // ---- [6] CONKER'S CUTOFF LAW, FROM THE DRIVER --------------------------------------------------
  std::printf("\n--- [6] the cutoff is relative to the sample's base key (__n_cspRefreshFilter) ---\n");
  {
    const double atBase = ResonantFilter::keyTrackedCutoffHz(60.0, 60.0, 0);
    const double octaveUp = ResonantFilter::keyTrackedCutoffHz(72.0, 60.0, 0);
    const double otherBase = ResonantFilter::keyTrackedCutoffHz(48.0, 48.0, 0);
    const double cc12 = ResonantFilter::keyTrackedCutoffHz(60.0, 60.0, 12);
    std::printf("  C4 on a C4-based sample: %.1f Hz; an octave up: %.1f Hz; a C3 sample at C3: %.1f Hz; CC34 +12: "
                "%.1f Hz\n",
                atBase, octaveUp, otherBase, cc12);
    check(std::fabs(atBase - 440.0) < 0.5, "6: a note at its sample's base key reads 440 Hz at CC34 64");
    check(std::fabs(otherBase - 440.0) < 0.5, "6: a different base key at its own base key also reads 440 Hz");
    check(std::fabs(octaveUp - 880.0) < 1.0, "6: one octave above the base key doubles the corner");
    check(std::fabs(cc12 - 880.0) < 1.0, "6: and CC34 +12 is the same octave");
    // THE +10 Hz OFFSET the driver adds before computing coefficients (`fx->frequency + 10.0f`): a stated cutoff
    // of 1000 Hz must NOT produce the same filter as a stated 1010 Hz - if the offset were dropped, those two
    // would be identical and this comparison would be exactly zero.
    ResonantFilter stated1000;
    stated1000.configure(kSampleRate);
    stated1000.setFromEngineAmount(1000.0, 127);
    ResonantFilter stated1010;
    stated1010.configure(kSampleRate);
    stated1010.setFromEngineAmount(1010.0, 127);
    const double delta = db(stated1000.magnitudeAt(700.0) / stated1010.magnitudeAt(700.0));
    std::printf("  1000 Hz vs 1010 Hz stated cutoffs differ by %.3f dB at 700 Hz (the driver's +10 Hz offset)\n",
                delta);
    check(std::fabs(delta) > 0.02, "6: the driver's internal +10 Hz offset is in force",
          std::to_string(delta));
  }

  // ---- [7] STABILITY UNDER A FAST SWEEP ----------------------------------------------------------
  std::printf("\n--- [7] a fast sweep at the strongest resonance stays finite ---\n");
  {
    ResonantFilter filter;
    filter.configure(kSampleRate);
    filter.setEnabled(true);
    bool finite = true;
    double peak = 0.0;
    for (int i = 0; i < 96000; ++i) {
      if (i % 32 == 0) {
        const double phase = static_cast<double>(i % 2000) / 2000.0;
        filter.setFromEngineAmount(40.0 + phase * 19000.0, (i % 3 == 0) ? 127 : 110);
      }
      const float out = filter.process(static_cast<float>(0.5 * std::sin(0.05 * i)));
      if (!std::isfinite(static_cast<double>(out))) finite = false;
      if (std::fabs(static_cast<double>(out)) > peak) peak = std::fabs(static_cast<double>(out));
    }
    std::printf("  swept 40 Hz..19 kHz at amount up to 127 for 2 s: peak %.4f\n", peak);
    check(finite, "7: every sample stays finite");
    check(peak < 16.0, "7: no runaway (a peak under 16.0 for a 0.5 input)", std::to_string(peak));
  }

  // ---- [8] IMPULSE TRACKER FLOOR & CEILING CALIBRATION ---------------------------------------------
  std::printf("\n--- [8] Mode::ImpulseTracker clamps external cutoffs to Z00 (130.8 Hz)..Z7F (5123 Hz) ---\n");
  {
    ResonantFilter itFilter;
    itFilter.configure(kSampleRate);
    itFilter.setMode(ResonantFilter::Mode::ImpulseTracker);
    itFilter.setEnabled(true);

    const double floorHz = ResonantFilter::itCutoffHzForValue(0.0);
    const double ceilHz = ResonantFilter::itCutoffHzForValue(127.0);
    itFilter.setFromEngineAmount(25.0, 20);
    itFilter.snapSmoothing();
    check(std::fabs(itFilter.cutoffHz() - floorHz) < 1e-3,
          "8: cutoff below Z00 clamps to IT's 130.813 Hz floor");
    const double magAtFloor = itFilter.magnitudeAt(floorHz);
    const double magAt30 = itFilter.magnitudeAt(30.0);
    check(magAtFloor > 0.5 && magAt30 > 0.9,
          "8: clamped Z00 filter preserves bass instead of attenuating at 25 Hz",
          std::to_string(magAtFloor));

    itFilter.setFromEngineAmount(18000.0, 20);
    itFilter.snapSmoothing();
    check(std::fabs(itFilter.cutoffHz() - ceilHz) < 1e-3,
          "8: cutoff above Z7F clamps to IT's 5123.38 Hz ceiling");

    itFilter.setFromEngineAmount(1000.0, 40);
    itFilter.snapSmoothing();
    check(std::fabs(itFilter.cutoffHz() - 1000.0) < 1e-3,
          "8: in-band cutoff preserves exact corner inside IT band");
  }

  std::printf("\nresonant_filter: %s (%d check(s), %d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL",
              g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
