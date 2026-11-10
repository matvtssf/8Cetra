// EXACT LOOP ALIGNMENT -- see the header for why this replaces the search.
#include "akseq/play/loop_alignment.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <span>

namespace akseq::play {
namespace {

// Route B's rate for a candidate, or 0 when there is none: a divisor `d` of BOTH endpoints is a legal
// alignment at `R = 896000 / d`, and every divisor of `gcd(start, total)` is such a `d`.
//
// EVERY DIVISOR, NOT ONLY THE GCD, AND THAT IS A MEASURED FIX. The old rule tried only `d = gcd`, which for
// FF6's library lands in the usable band and so looked right -- but a CT row whose gcd is large puts
// `896000/gcd` far BELOW the band and the row fell back to a 44100 Hz resample, paying a loop-pitch
// correction that detuned it. MEASURED on the CT trumpet (library row 36, DIR slot 32): start 3008, total
// 3072 gives gcd 64 -> 14000 Hz, out of the 24000..60000 band, so the resample fallback's loop snap cost
// **+418 cents on every note of every song that uses it** -- the user's *"the trumpet is badly tuned and
// affects all songs with the trumpet"*. The divisor d = 32 gives 28000 Hz, which is exact:
// 3008*28000/32000 = 2632 = 94*28 and 3072*28000/32000 = 2688 = 96*28. The FF5 and FF4 solvers in
// `akao_bank.cpp` have always searched divisors for exactly this reason; the shared solver did not.
//
// Among the in-band divisors the rate CLOSEST TO THE SOURCE RATE wins (log distance): it is the least
// resampling and, measured on these geometries, also the smaller sample.
//
// EXCEPT FOR A VERY SHORT SOURCE, WHERE OVERSAMPLING IS THE ONLY WAY TO KEEP THE WAVEFORM (2026-11-11).
// MEASURED on FF5's resident noise seed (Musica Machina, DIR slot 4: 5 BRR blocks, 80 samples at 32 kHz,
// loop from sample 48): at 56,000 Hz -- the "closest to source" choice -- the 4-bit encoder has to represent
// swings of +/-30,000 inside a 28-sample block and picks a 4,096-unit step, so the stored row is a blocky
// copy (correlation 0.877 with the cartridge's own decoded bytes) and the voice is heard as a garbled tone
// against spcplay's channel 3 (2-8 kHz 10 dB down, flatness 0.588 vs 0.752). The same seed stored at
// 112,000 Hz -- divisor 8, legal for this geometry and only 2x the bytes on an 80-sample row -- gives the
// encoder four blocks per source period and reproduces the detail. So a source shorter than
// kShortSourceSamples prefers the HIGHEST legal in-band rate instead of the closest.
[[nodiscard]] bool routePlan(std::size_t start, std::size_t total, double sourceRate, double minRate,
                             double maxRate, double* outRate, std::size_t* outDivisor) noexcept {
  const std::size_t g = std::gcd(start, total);
  if (g == 0) return false;
  bool found = false;
  double bestRate = 0.0;
  std::size_t bestDivisor = 0;
  double bestDistance = 0.0;
  const auto consider = [&](std::size_t divisor) {
    if (divisor == 0 || kRateNumerator % divisor != 0) return;
    const double rate = static_cast<double>(kRateNumerator / divisor);
    if (rate < minRate || rate > maxRate) return;
    const double distance =
        sourceRate > 0.0 ? std::fabs(std::log2(rate / sourceRate)) : std::fabs(std::log2(rate));
    // A SHORT SOURCE WANTS THE FINEST BLOCK RESOLUTION, i.e. the LARGEST legal rate (see the note above).
    constexpr std::size_t kShortSourceSamples = 512;
    const bool preferFinest = total < kShortSourceSamples;
    const bool better = preferFinest ? (!found || rate > bestRate) : (!found || distance < bestDistance);
    if (better) {
      found = true;
      bestRate = rate;
      bestDivisor = divisor;
      bestDistance = distance;
    }
  };
  for (std::size_t divisor = 1; divisor * divisor <= g; ++divisor) {
    if (g % divisor != 0) continue;
    consider(divisor);
    consider(g / divisor);
  }
  if (!found) return false;
  if (outRate != nullptr) *outRate = bestRate;
  if (outDivisor != nullptr) *outDivisor = bestDivisor;
  return true;
}

}  // namespace

std::vector<std::size_t> exactLoopStartOffsets(std::size_t bodySource, double periodSource) {
  std::vector<std::size_t> offsets{0};
  if (bodySource > 0) offsets.push_back(bodySource);
  // THE PERIOD GRID: every whole period inside the body is a valid splice, because the body is a whole number
  // of periods -- which is what makes the cartridge's own loop seamless. The period is SNAPPED so that is
  // exactly true (`period = body / round(body/period)`), because an autocorrelation peak is an integer lag and
  // the material's real period need not be one.
  if (periodSource > 1.0) {
    const double periods = std::round(static_cast<double>(bodySource) / periodSource);
    if (periods >= 2.0) {
      const double period = static_cast<double>(bodySource) / periods;
      for (std::size_t k = 1; k < static_cast<std::size_t>(periods); ++k) {
        offsets.push_back(static_cast<std::size_t>(std::llround(static_cast<double>(k) * period)));
      }
    }
  }
  std::sort(offsets.begin(), offsets.end());
  offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());
  return offsets;
}

// THE LOOP BODY'S PERIOD, MEASURED. See the header for why the solver wants it and why 0 is a real answer.
//
// THE CORRELATION ALONE IS NOT ENOUGH, AND THAT IS MEASURED RATHER THAN FEARED. The first version returned the
// smallest local maximum of the normalized autocorrelation above 0.5, and on this library it produced a bank
// whose wrap step was >= 4x the material's own median step on 539 of the 3388 (song, articulation) occurrences
// against 154 for the copy menu alone -- worst 236.8x, on the kick, whose body is a DECAYING TRANSIENT. A
// decaying signal correlates well with itself at every short lag while being periodic at none, so the
// estimator "found a period" that does not exist and the solver spliced there.
//
// SO A CANDIDATE LAG MUST ALSO PASS THE SPLICE TEST, which is the acceptance criterion applied to the source:
// the mean step across the lag (`mean |x[i] - x[i-lag]|`) must be no worse than the material's own typical
// step (`median |x[i] - x[i-1]|`), scaled by `kMaxSpliceStepRatio`. For a truly periodic body that mean IS the
// wrap step of a one-period loop, so this is exactly "the wrap must not fall off the value"; for the kick it is
// the transient's decay, which is huge, and the row falls back to the copy boundaries.
namespace {
constexpr double kMaxSpliceStepRatio = 2.0;  // the project's own "no worse than the slope the material has"
constexpr std::size_t kMaxPeriodLag = 4096;  // beyond this a body's period is not what the menu is for
// THE SNAP HAS TO BE HARMLESS, AND THIS IS THE CONSTRAINT THAT WAS MISSING. The solver uses
// `period = body / round(body/period)` so the loop can be a whole number of periods; on a body holding only a
// few periods that snap moves the splice by a large fraction of a period, and a splice at the wrong phase is
// the click this work exists to remove. MEASURED with the snap unqualified: the bank's wrap step was >= 4x the
// material's own step on 539 of the 3388 (song, articulation) occurrences against 154 for the copy menu alone,
// worst 236.8x on the kick -- whose 192-sample body holds about five periods, so the snap moved the splice by
// percent-level fractions. A period is therefore reported only when the body is a whole number of them to
// within `kPeriodSnapTolerance`, and only when it holds at least `kMinPeriodsInBody` of them.
constexpr double kPeriodSnapTolerance = 0.002;  // 0.2% of a period: inaudible as a phase step
// AND THE BODY HAS TO HOLD MANY PERIODS, which is the second half of the same argument. A body of eight
// periods can satisfy the tolerance above exactly (192 = 8 x 24) and still be a decaying transient whose
// "period" is a correlation artefact; a body of sixty has to be genuinely periodic for the correlation and the
// snap to agree at all. MEASURED: with this at 8 the bank's clicking rows went from 4 of 44 to 7 of 44 by
// `snes_library_scope`'s own metric; the rows that actually need the period menu -- the ones the copy menu
// inflates to 4-12x their source -- hold 45 to 126 periods, so the bound costs the memory win nothing.
constexpr std::size_t kMinPeriodsInBody = 32;
}  // namespace

std::size_t measureLoopPeriodSource(std::span<const std::int16_t> body, std::size_t minLag,
                                    double minCorrelation) {
  const std::size_t n = body.size();
  if (n < 4 * kPsxSamplesPerBlock) return 0;
  if (minLag < 2) minLag = 2;
  const std::size_t maxLag = std::min(n / 2, kMaxPeriodLag);
  if (maxLag <= minLag) return 0;

  // THE YARDSTICK, FIRST. A body with no variation at all (a near-DC tail, which FF6's own boot rows have)
  // has no period to validate and says so rather than being divided by zero.
  std::vector<double> steps;
  steps.reserve(n);
  for (std::size_t i = 1; i < n; ++i) {
    steps.push_back(std::fabs(static_cast<double>(body[i]) - static_cast<double>(body[i - 1])));
  }
  std::sort(steps.begin(), steps.end());
  const double typicalStep = steps[steps.size() / 2];
  if (typicalStep <= 0.5) return 0;

  // NORMALIZED autocorrelation for the periodicity, and the mean cross-lag step for the splice. Both are
  // accumulated in one pass per lag because they are the same pair of samples.
  std::vector<double> correlation(maxLag + 1, 0.0);
  std::vector<double> crossStep(maxLag + 1, 0.0);
  double best = 0.0;
  for (std::size_t lag = minLag; lag <= maxLag; ++lag) {
    double numerator = 0.0;
    double left = 0.0;
    double right = 0.0;
    double across = 0.0;
    for (std::size_t i = 0; i + lag < n; ++i) {
      const double a = static_cast<double>(body[i]);
      const double b = static_cast<double>(body[i + lag]);
      numerator += a * b;
      left += a * a;
      right += b * b;
      across += std::fabs(a - b);
    }
    if (left <= 0.0 || right <= 0.0) continue;
    const double r = numerator / std::sqrt(left * right);
    correlation[lag] = r;
    crossStep[lag] = across / static_cast<double>(n - lag);
    if (r > best) best = r;
  }
  if (best < minCorrelation) return 0;

  // THE SMALLEST CREDIBLE LOCAL MAXIMUM THAT ALSO SPLICES CLEANLY, not the global one: a body that is periodic
  // at 32 is also periodic at 64 and 96, and those often correlate slightly BETTER, so taking the global
  // maximum reports the second harmonic as the period and makes the solver's `round(body/period)` snap to the
  // wrong count.
  const double floor_ = std::max(minCorrelation, 0.9 * best);
  for (std::size_t lag = minLag + 1; lag < maxLag; ++lag) {
    if (correlation[lag] < floor_) continue;
    if (correlation[lag] < correlation[lag - 1] || correlation[lag] < correlation[lag + 1]) continue;
    if (crossStep[lag] > kMaxSpliceStepRatio * typicalStep) continue;  // THE SPLICE TEST
    return lag;
  }
  return 0;
}

RateTuningShift rateTuningShift(double rateHz) {
  RateTuningShift shift;
  if (!(rateHz > 0.0)) return shift;
  const double semitones = 12.0 * std::log2(rateHz / kPitchRegisterRate);
  shift.semitones = static_cast<int>(std::lround(semitones));
  shift.cents = static_cast<int>(
      std::lround((semitones - static_cast<double>(shift.semitones)) * 100.0));
  return shift;
}

ExactLoopPlan planExactLoop(std::size_t totalSource, std::size_t loopStartSource, double periodSource,
                            double sourceRate, double minRate, double maxRate, std::size_t maxCopies,
                            bool keepLoopStart) {
  ExactLoopPlan best;
  if (totalSource == 0 || loopStartSource >= totalSource || sourceRate <= 0.0) return best;
  const std::size_t body = totalSource - loopStartSource;
  if (body < kPsxSamplesPerBlock) return best;

  // THE MENU IS PERIODS, NOT COPIES, AND IT GROWS WITH THE EXTENSION.
  //
  // The first version of this asked `exactLoopStartOffsets(body, period)` for a fixed menu and then tried
  // each entry at every copy count. That is wrong, and the test caught it: for the flute the menu came back as
  // {0, 32} -- the boundaries of ONE body -- so the candidates were start 1936 and 1968, and neither is a
  // multiple of 28, so route A was never reachable. The correct start for the flute is 2128, which is SIX
  // bodies past the loop start: it only exists once the extension has been appended, and the loop then runs
  // over the last seven copies. So the enumeration has to be over the periods available in the EXTENDED
  // material, which is (copies + 1) bodies' worth, and the copy boundary case is simply the period grid when
  // the body is one period (or when no period was measured).
  const double periodsInBody =
      periodSource > 1.0 ? std::max(1.0, std::round(static_cast<double>(body) / periodSource)) : 1.0;
  const double period = static_cast<double>(body) / periodsInBody;

  for (std::size_t copies = 0; copies <= maxCopies; ++copies) {
    const std::size_t total = totalSource + copies * body;
    const double periodsAvailable = periodsInBody * static_cast<double>(copies + 1);
    // A budget on the enumeration, so a pathological body cannot make this quadratic-in-the-wrong-way. 20000
    // periods over 40 copies is far more than any real sample offers.
    const std::size_t candidates =
        std::min<std::size_t>(static_cast<std::size_t>(periodsAvailable), 20000u);
    for (std::size_t k = 0; k < candidates; ++k) {
      // A RECORDED LOOP KEEPS ITS RECORDED START. The solver's menu exists because a PSX loop must land on
      // the 28-sample grid; moving the start to a later whole period is legal for a CHOSEN loop, but when the
      // game's own directory said where to loop, a later start is a different loop (see the header).
      if (keepLoopStart && k != 0) continue;
      const std::size_t offset = static_cast<std::size_t>(std::llround(static_cast<double>(k) * period));
      const std::size_t start = loopStartSource + offset;
      if (start >= total) break;  // ascending: no later candidate can fit either
      const std::size_t loopLength = total - start;
      if (loopLength < kPsxSamplesPerBlock) continue;

      ExactLoopPlan candidate;
      candidate.copies = copies;
      candidate.startSource = start;
      // The loop length is a whole number of periods by construction: `total - loopStart` is `(copies+1)`
      // bodies, and `offset` is `k` whole periods, so the difference is the remaining whole periods.
      candidate.phaseErrorSamples = std::fabs(static_cast<double>(k) * period - static_cast<double>(offset));
      candidate.periodsInLoop = static_cast<std::size_t>(
          std::llround(static_cast<double>(loopLength) / period));

      // ROUTE A FIRST, and it is the only route that can keep the source rate: no resampling, no pitch error.
      if (total % kPsxSamplesPerBlock == 0 && start % kPsxSamplesPerBlock == 0) {
        candidate.solved = true;
        candidate.sourceRate = true;
        candidate.rate = sourceRate;
        candidate.outputSamples = total;
        candidate.startOutput = start;
      } else {
        double rate = 0.0;
        std::size_t divisor = 0;
        if (!routePlan(start, total, sourceRate, minRate, maxRate, &rate, &divisor)) continue;
        candidate.solved = true;
        candidate.sourceRate = false;
        candidate.rate = rate;
        // out = 28*T/d and start maps to start*28/d -- both whole multiples of 28 by construction.
        candidate.outputSamples =
            static_cast<std::size_t>(28.0 * static_cast<double>(total) / static_cast<double>(divisor));
        candidate.startOutput =
            static_cast<std::size_t>(28.0 * static_cast<double>(start) / static_cast<double>(divisor));
      }
      // SMALLEST OUTPUT WINS, so the solver prefers route A and the shortest extension; a tie goes to the
      // candidate closest to the original loop start, which keeps the loop musically where the cartridge put it.
      const bool better = !best.solved || candidate.outputSamples < best.outputSamples ||
                          (candidate.outputSamples == best.outputSamples &&
                           candidate.startSource < best.startSource);
      if (better) best = candidate;
    }
    // ROUTE A IS THE PRIZE: if the source rate already solves for this extension, no larger extension can beat
    // it on bytes (it only adds material), so stop here rather than growing the sample for nothing.
    if (best.solved && best.sourceRate && best.copies == copies) break;
  }
  return best;
}

}  // namespace akseq::play
