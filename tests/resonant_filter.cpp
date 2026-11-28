// resonant_filter - the resonant low-pass law every filtered voice uses (2026-11-28).
//
// THE REPORT THIS PINS. The user, 2026-11-28: "The filters aren't even working." Measured before this round:
// `core/src/play/` had no biquad, no state-variable filter and no resonance at all, so Conker's CC33/CC34 and
// Impulse Tracker's Zxx could be carried and never sound. `play::ResonantFilter` is the law; this test measures
// it as a FILTER - by its frequency response - rather than by asserting its own coefficients back to itself:
//
//   [1] bypass is bit-identical (every family that drives no filter must render exactly as before);
//   [2] the passband passes: a sine a decade below the corner keeps its amplitude (and does not gain);
//   [3] the stopband stops: a sine 3 octaves above the corner loses >= 24 dB (a 2-pole is -12 dB/oct);
//   [4] the corner moves with the cutoff: the same sine is passed at one cutoff and removed at another;
//   [5] RESONANCE PEAKS AT THE CORNER: a sine at the corner gets louder as the normalized resonance rises, and
//       the Q mapping is monotone (this is the knob that was missing entirely);
//   [6] Conker's own law: CC34 is a KEY-TRACKED offset (CC34 = 64 puts the corner ON the note), so the cutoff
//       resolved from a note's pitch must land the corner at that note's frequency;
//   [7] stability: a fast cutoff sweep with maximum resonance stays finite (a filter that blows up is worse
//       than none).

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

// A sine through the filter, measured after the transient has died: the returned number is the amplitude of the
// output at the input's own frequency, so a filter that merely adds harmonics cannot fake a passband.
double runSine(akseq::play::ResonantFilter& filter, double frequency, double amplitude = 0.25,
               int settleSamples = 24000, int measureSamples = 48000) {
  double peak = 0.0;
  double sumSquares = 0.0;
  int counted = 0;
  for (int i = 0; i < settleSamples + measureSamples; ++i) {
    const double t = static_cast<double>(i) / kSampleRate;
    const float input = static_cast<float>(amplitude * std::sin(kTwoPi * frequency * t));
    const float out = filter.process(input);
    if (i >= settleSamples) {
      // The RMS of a sine is amplitude/sqrt(2): report the amplitude, which is what a filter datasheet states.
      sumSquares += static_cast<double>(out) * static_cast<double>(out);
      ++counted;
      if (std::fabs(static_cast<double>(out)) > peak) peak = std::fabs(static_cast<double>(out));
    }
  }
  if (counted == 0) return 0.0;
  return std::sqrt(sumSquares / static_cast<double>(counted)) * 1.4142135623730951;
}

double db(double ratio) { return 20.0 * std::log10(std::max(1e-12, ratio)); }

}  // namespace

int main() {
  std::printf("resonant_filter: the resonant low-pass law (in process)\n");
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
      const float out = filter.process(input);
      if (out != input) identical = false;
    }
    check(identical, "1: bypass returns the input bit-for-bit");
  }

  // ---- [2] THE PASSBAND PASSES -------------------------------------------------------------------
  std::printf("\n--- [2] the passband passes ---\n");
  {
    ResonantFilter filter;
    filter.configure(kSampleRate);
    filter.setParameters(1000.0, 0.0);
    filter.setEnabled(true);
    const double passed = runSine(filter, 60.0);
    std::printf("  60 Hz through a 1 kHz corner: %.4f (input 0.25)\n", passed);
    check(passed > 0.22 && passed < 0.28, "2: a decade below the corner keeps its amplitude",
          std::to_string(passed));
  }

  // ---- [3] THE STOPBAND STOPS --------------------------------------------------------------------
  std::printf("\n--- [3] the stopband stops ---\n");
  {
    ResonantFilter filter;
    filter.configure(kSampleRate);
    filter.setParameters(300.0, 0.0);
    filter.setEnabled(true);
    const double passed = runSine(filter, 300.0 * 8.0);  // 3 octaves above the corner
    const double attenuation = db(passed / 0.25);
    std::printf("  2400 Hz through a 300 Hz corner: %.5f (%.1f dB, a 2-pole is -12 dB/oct = -36 dB)\n",
                passed, attenuation);
    check(attenuation < -30.0, "3: three octaves above the corner lose more than 30 dB",
          std::to_string(attenuation));
  }

  // ---- [4] THE CORNER MOVES WITH THE CUTOFF ------------------------------------------------------
  std::printf("\n--- [4] the corner follows the cutoff ---\n");
  {
    ResonantFilter open;
    open.configure(kSampleRate);
    open.setParameters(8000.0, 0.0);
    open.setEnabled(true);
    ResonantFilter shut;
    shut.configure(kSampleRate);
    shut.setParameters(200.0, 0.0);
    shut.setEnabled(true);
    const double openLevel = runSine(open, 1200.0);
    const double shutLevel = runSine(shut, 1200.0);
    std::printf("  1200 Hz at an 8 kHz corner: %.4f; at a 200 Hz corner: %.4f\n", openLevel, shutLevel);
    check(openLevel > 0.22, "4: the same tone passes with the corner above it", std::to_string(openLevel));
    check(db(shutLevel / openLevel) < -25.0, "4: and is removed with the corner below it",
          std::to_string(db(shutLevel / openLevel)));
  }

  // ---- [5] RESONANCE PEAKS AT THE CORNER ---------------------------------------------------------
  std::printf("\n--- [5] resonance peaks at the corner ---\n");
  {
    double previous = 0.0;
    bool monotone = true;
    for (const double resonance : {0.0, 0.25, 0.5, 0.75, 1.0}) {
      ResonantFilter filter;
      filter.configure(kSampleRate);
      filter.setParameters(1000.0, resonance);
      filter.setEnabled(true);
      const double level = runSine(filter, 1000.0);
      std::printf("  resonance %.2f (Q %.2f): %.4f (%.1f dB vs the input)\n", resonance, filter.q(), level,
                  db(level / 0.25));
      if (level < previous - 0.005) monotone = false;
      previous = level;
    }
    check(monotone, "5: more resonance means more energy at the corner, monotonically");
    ResonantFilter maxed;
    maxed.configure(kSampleRate);
    maxed.setParameters(1000.0, 1.0);
    maxed.setEnabled(true);
    const double peak = runSine(maxed, 1000.0);
    check(db(peak / 0.25) > 3.0, "5: full resonance is a real peak (more than +3 dB at the corner)",
          std::to_string(db(peak / 0.25)));
    // AND THE SOURCE-STATES-ITS-OWN-Q BRIDGE (Conker's amount/10).
    // The mapping is geometric, so the MIDPOINT is sqrt(kMinQ*kMaxQ) = sqrt(6) = 2.449 - not Q = 6.
    check(ResonantFilter::resonanceForQ(0.5) < 0.001 &&
              ResonantFilter::resonanceForQ(12.0) > 0.999 &&
              std::fabs(ResonantFilter::resonanceForQ(std::sqrt(6.0)) - 0.5) < 0.01 &&
              ResonantFilter::resonanceForQ(2.0) > ResonantFilter::resonanceForQ(1.0),
          "5: a source's own Q converts into the normalized knob (Conker's Q = CC33/10)");
  }

  // ---- [6] CONKER'S KEY-TRACKED LAW --------------------------------------------------------------
  std::printf("\n--- [6] Conker's cutoff is key-tracked (CC34 = 64 is the note itself) ---\n");
  {
    // The engine's own law, `n_csplayer.c`: filterPitch = 440 * 2^((cents/100 + CC34 - 64)/12). For A4 (MIDI
    // 69, 440 Hz) and CC34 = 64 the corner must land on 440 Hz.
    const auto cutoffFor = [](double noteHz, int cc34) {
      return noteHz * std::pow(2.0, static_cast<double>(cc34 - 64) / 12.0);
    };
    std::printf("  A4 with CC34 64 -> %.1f Hz; CC34 76 -> %.1f Hz; CC34 52 -> %.1f Hz\n",
                cutoffFor(440.0, 64), cutoffFor(440.0, 76), cutoffFor(440.0, 52));
    check(std::fabs(cutoffFor(440.0, 64) - 440.0) < 0.5, "6: CC34 64 puts the corner on the note");
    check(std::fabs(cutoffFor(440.0, 76) - 880.0) < 0.5, "6: +12 is one octave up");
    // MEASURED, not just computed: the tone at the note passes through its own corner, and an octave above the
    // corner is attenuated once CC34 is lowered.
    ResonantFilter onNote;
    onNote.configure(kSampleRate);
    onNote.setParameters(cutoffFor(440.0, 64), akseq::play::ResonantFilter::resonanceForQ(10.0 / 10.0));
    onNote.setEnabled(true);
    const double atNote = runSine(onNote, 440.0);
    ResonantFilter below;
    below.configure(kSampleRate);
    below.setParameters(cutoffFor(440.0, 52), 0.0);
    below.setEnabled(true);
    const double aboveCorner = runSine(below, 880.0);
    std::printf("  440 Hz through its own corner: %.4f; 880 Hz through a corner one octave lower: %.4f\n",
                atNote, aboveCorner);
    // A 2-pole corner is -3 dB BY DEFINITION, so "passes" here means within 3 dB of unity, not "unchanged":
    // 0.1768/0.25 is -3.0 dB, which is the right number and the wrong threshold.
    check(db(atNote / 0.25) > -3.5 && db(atNote / 0.25) < 0.5,
          "6: a note's own pitch sits at the -3 dB corner with CC34 64", std::to_string(db(atNote / 0.25)));
    check(db(aboveCorner / 0.25) < -10.0, "6: lowering CC34 by an octave removes the octave above",
          std::to_string(db(aboveCorner / 0.25)));
  }

  // ---- [7] STABILITY UNDER A FAST SWEEP ----------------------------------------------------------
  std::printf("\n--- [7] a fast sweep at maximum resonance stays finite ---\n");
  {
    ResonantFilter filter;
    filter.configure(kSampleRate);
    filter.setEnabled(true);
    filter.setParameters(20000.0, 1.0);
    bool finite = true;
    double peak = 0.0;
    for (int i = 0; i < 96000; ++i) {
      if (i % 32 == 0) {
        // A cutoff swept over the whole range every 2000 samples: the worst case a source can ask for.
        const double phase = static_cast<double>(i % 2000) / 2000.0;
        filter.setParameters(40.0 + phase * 19000.0, (i % 3 == 0) ? 1.0 : 0.9);
      }
      const float out = filter.process(static_cast<float>(0.5 * std::sin(0.05 * i)));
      if (!std::isfinite(static_cast<double>(out))) finite = false;
      if (std::fabs(static_cast<double>(out)) > peak) peak = std::fabs(static_cast<double>(out));
    }
    std::printf("  swept 40 Hz..19 kHz at Q up to 12 for 2 s: peak %.4f\n", peak);
    check(finite, "7: every sample stays finite");
    check(peak < 8.0, "7: no runaway (a peak under 8.0 for a 0.5 input)", std::to_string(peak));
  }

  std::printf("\nresonant_filter: %s (%d check(s), %d failure(s))\n",
              g_failures == 0 ? "PASS" : "FAIL", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
