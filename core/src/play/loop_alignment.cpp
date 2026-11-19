// EXACT LOOP ALIGNMENT -- see the header for why this replaces the search.
#include "akseq/play/loop_alignment.h"

#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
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
// A VERY SHORT SOURCE IS THE ONE CASE WHERE THE HIGHEST IN-BAND RATE CAN WIN (measured 2026-11-11, docs/172
// section 2). MEASURED on FF5's resident noise seed (Musica Machina, DIR slot 4: 5 BRR blocks, 80 samples at
// 32 kHz, loop from sample 48) through the REAL encoder (`snes_spc_route_audit geom ff5`): loop-region error
// / signal RMS is 7.2 % at the shipped 56,000 Hz, 3.2 % at 112,000 Hz and 1.4 % at 224,000 Hz, and the seed's
// positive peaks clip at 28,672 at 56,000 against a 32,386 decode peak -- the 4-bit encoder cannot represent
// that waveform at the rate the loop grid forces. 112,000 is NOT in the per-game builders' 24-60 kHz band
// (`kAutoLoopRateMin/Max`), so the preference below cannot fire for FF5 today; the FF5 noise row's shipped
// answer is the reference-recording trade instead (docs/172 section 3). Widen a CALLER's band first if a
// short source should take this route.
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

ExactLoopPlan planExactLoopForBlockSize(std::size_t totalSource, std::size_t loopStartSource, double periodSource,
                                        double sourceRate, double minRate, double maxRate, double preferredRate,
                                        std::size_t maxCopies, std::size_t blockSamples) {
  ExactLoopPlan best;
  if (blockSamples == 0 || totalSource == 0 || loopStartSource >= totalSource || !(sourceRate > 0.0)) return best;
  if (!(minRate > 0.0) || !(maxRate > minRate)) return best;
  const std::size_t body = totalSource - loopStartSource;
  if (body == 0) return best;

  const double periodsInBody =
      periodSource > 1.0 ? std::max(1.0, std::round(static_cast<double>(body) / periodSource)) : 1.0;
  const double period = static_cast<double>(body) / periodsInBody;
  const bool periodMeasured = periodsInBody >= 2.0;

  const double rateBlock = static_cast<double>(blockSamples) * sourceRate;
  const std::size_t dMin = static_cast<std::size_t>(std::max(1.0, std::ceil(rateBlock / maxRate)));
  const std::size_t dMax = static_cast<std::size_t>(std::max(1.0, std::floor(rateBlock / minRate)));
  if (dMin > dMax) return best;

  constexpr double kQualityBandLog2 = 0.1375;  // +-10% around preferredRate
  const double rateTarget = preferredRate > 0.0 ? preferredRate : sourceRate;
  const double expectedSamplesAtTarget = static_cast<double>(totalSource) * (rateTarget / sourceRate);

  for (std::size_t copies = 0; copies <= maxCopies; ++copies) {
    const std::size_t total = totalSource + copies * body;
    const std::size_t periods = static_cast<std::size_t>(
        std::max(1.0, std::round(periodsInBody * static_cast<double>(copies + 1))));
    const std::size_t firstK = (periodMeasured || copies >= 1) ? 1u : 0u;
    for (std::size_t k = firstK; k + 1 <= periods; ++k) {
      const std::size_t start =
          loopStartSource + static_cast<std::size_t>(std::llround(static_cast<double>(k) * period));
      if (start >= total) break;
      if (total - start < blockSamples) continue;

      const auto consider = [&](ExactLoopPlan candidate) {
        candidate.copies = copies;
        candidate.startSource = start;
        candidate.periodsInLoop = periods - k;
        const bool withinMemory = static_cast<double>(candidate.outputSamples) <= 1.25 * expectedSamplesAtTarget;
        const double rateDistance = std::fabs(std::log2(candidate.rate / rateTarget));
        bool better = !best.solved;
        if (!better) {
          const bool bestWithinMemory = static_cast<double>(best.outputSamples) <= 1.25 * expectedSamplesAtTarget;
          const double bestDistance = std::fabs(std::log2(best.rate / rateTarget));
          if (withinMemory != bestWithinMemory) {
            better = withinMemory;
          } else if (withinMemory) {
            better = rateDistance < bestDistance - 1e-12 ||
                     (std::fabs(rateDistance - bestDistance) <= 1e-12 &&
                      (candidate.outputSamples < best.outputSamples ||
                       (candidate.outputSamples == best.outputSamples && candidate.startSource < best.startSource)));
          } else {
            const bool inBand = rateDistance <= kQualityBandLog2;
            const bool bestInBand = bestDistance <= kQualityBandLog2;
            if (inBand != bestInBand) {
              better = inBand;
            } else {
              better = rateDistance < bestDistance - 1e-12 ||
                       (std::fabs(rateDistance - bestDistance) <= 1e-12 &&
                        candidate.outputSamples < best.outputSamples);
            }
          }
        }
        if (better) best = std::move(candidate);
      };

      if (start % blockSamples == 0 && total % blockSamples == 0 &&
          std::fabs(rateTarget - sourceRate) < 0.5) {
        ExactLoopPlan candidate;
        candidate.solved = true;
        candidate.sourceRate = true;
        candidate.rate = sourceRate;
        candidate.outputSamples = total;
        candidate.startOutput = start;
        consider(std::move(candidate));
      }

      const std::size_t common = std::gcd(start, total);
      for (std::size_t trial = 1; trial * trial <= common; ++trial) {
        if (common % trial != 0) continue;
        const std::size_t divisors[2] = {trial, common / trial};
        for (const std::size_t divisor : divisors) {
          if (divisor < dMin || divisor > dMax) continue;
          const double rate = rateBlock / static_cast<double>(divisor);
          if (rate < minRate || rate > maxRate) continue;
          if (divisor == 0) continue;
          const std::size_t outSamples = (total / divisor) * blockSamples;
          const std::size_t outStart = (start / divisor) * blockSamples;
          if (outSamples <= outStart || outSamples - outStart < blockSamples) continue;
          ExactLoopPlan candidate;
          candidate.solved = true;
          candidate.sourceRate = std::fabs(rate - sourceRate) < 0.25;
          candidate.rate = rate;
          candidate.outputSamples = outSamples;
          candidate.startOutput = outStart;
          consider(std::move(candidate));
        }
      }
    }
  }
  return best;
}

HardwareLoopAlignResult alignLoopedPcmForHardwareBlock(std::span<const std::int16_t> pcm,
                                                       std::size_t loopStartSource,
                                                       const HardwareLoopAlignOptions& options) {
  HardwareLoopAlignResult result;
  const std::size_t blockSamples = std::max<std::size_t>(1u, options.blockSamples);
  const double sourceRate = options.sourceRate > 0.0 ? options.sourceRate : 44100.0;
  const double preferredRate = options.preferredRate > 0.0 ? options.preferredRate : sourceRate;
  if (pcm.empty() || loopStartSource >= pcm.size()) {
    result.pcm.assign(pcm.begin(), pcm.end());
    result.encodedRateHz = sourceRate;
    return result;
  }

  const std::size_t body = pcm.size() - loopStartSource;
  const double minRate = std::max(4000.0, preferredRate * std::max(0.25, options.minRateRatio));
  const double maxRate = std::max(minRate + 1.0, preferredRate * std::max(1.0, options.maxRateRatio));

  // Measure the natural wrap step at the source's own loop boundary so a shifted period boundary cannot pass if it
  // worsens the discontinuity.
  double bodyMedianStep = 0.0;
  double baselineSeamRatio = 0.0;
  if (loopStartSource + 32u < pcm.size()) {
    std::vector<int> steps;
    steps.reserve(body);
    for (std::size_t i = loopStartSource; i + 1 < pcm.size(); ++i) {
      steps.push_back(std::abs(static_cast<int>(pcm[i + 1]) - static_cast<int>(pcm[i])));
    }
    if (!steps.empty()) {
      std::sort(steps.begin(), steps.end());
      bodyMedianStep = static_cast<double>(steps[steps.size() / 2]);
      if (bodyMedianStep > 0.0) {
        baselineSeamRatio =
            std::fabs(static_cast<double>(pcm[loopStartSource]) - static_cast<double>(pcm.back())) / bodyMedianStep;
      }
    }
  }

  const double period =
      options.allowMoveLoopStart
          ? static_cast<double>(measureLoopPeriodSource(pcm.subspan(loopStartSource), 2u, 0.5))
          : 0.0;

  // 1. Exact block-grid divisor solve (`R = blockSamples * sourceRate / d`).
  const ExactLoopPlan plan = planExactLoopForBlockSize(pcm.size(), loopStartSource, period, sourceRate,
                                                       minRate, maxRate, preferredRate, options.maxCopies,
                                                       blockSamples);
  if (plan.solved && plan.outputSamples > plan.startOutput &&
      plan.startOutput % blockSamples == 0 && plan.outputSamples % blockSamples == 0) {
    bool seamOk = true;
    if (bodyMedianStep > 0.0 && baselineSeamRatio > 0.0 && plan.startSource != loopStartSource && body > 0) {
      std::size_t mapped = plan.startSource;
      if (mapped >= pcm.size()) mapped = loopStartSource + (mapped - pcm.size()) % body;
      if (mapped < pcm.size()) {
        const double candSeam =
            std::fabs(static_cast<double>(pcm[mapped]) - static_cast<double>(pcm.back())) / bodyMedianStep;
        if (candSeam > 2.0 * baselineSeamRatio + 0.5) seamOk = false;
      }
    }
    if (seamOk) {
      std::vector<std::int16_t> extended(pcm.begin(), pcm.end());
      for (std::size_t c = 0; c < plan.copies; ++c) {
        extended.insert(extended.end(), pcm.begin() + static_cast<std::ptrdiff_t>(loopStartSource), pcm.end());
      }
      std::vector<std::int16_t> aligned;
      if (std::abs(plan.rate - sourceRate) < 0.25 && plan.startOutput == plan.startSource &&
          plan.outputSamples == extended.size()) {
        aligned = std::move(extended);
      } else {
        aligned = resamplePcm(extended, sourceRate, plan.rate, static_cast<std::int64_t>(plan.startSource), true);
      }
      if (aligned.size() >= plan.outputSamples) {
        aligned.resize(plan.outputSamples);
        result.pcm = std::move(aligned);
        result.loopStart = plan.startOutput;
        result.encodedRateHz = plan.rate;
        result.exactGrid = true;
        result.copies = plan.copies;
        result.pitchErrorCents = 0.0;
        return result;
      }
    }
  }

  // 2. Pitch-locked fallback: choose (bodyCopies, loopBlocks) so the resampled loop length equals an exact
  //    multiple of `blockSamples` at a rate closest to `preferredRate`, making `encodedRateHz / actualLoop ==
  //    sourceRate / (bodyCopies * body)` (0.0 cents loop pitch error, zero trailing zero-pad).
  const double idealSingleBody = static_cast<double>(body) * (preferredRate / sourceRate);
  std::size_t chosenCopies = 1;
  std::size_t chosenLoopOut = blockSamples;
  double chosenRate = preferredRate;
  double bestRateDist = 1e18;
  const std::size_t maxBodyCopies = std::max<std::size_t>(1u, std::min<std::size_t>(options.maxCopies + 1u, 16u));
  for (std::size_t c = 1; c <= maxBodyCopies; ++c) {
    const double scaledIdeal = static_cast<double>(c) * idealSingleBody;
    const std::size_t blocks = std::max<std::size_t>(
        1u, static_cast<std::size_t>(std::llround(scaledIdeal / static_cast<double>(blockSamples))));
    const std::size_t candLoopOut = blocks * blockSamples;
    const double candRate =
        sourceRate * (static_cast<double>(candLoopOut) / (static_cast<double>(c) * static_cast<double>(body)));
    if (!(candRate >= 4000.0 && candRate <= 192000.0)) continue;
    const double dist = std::fabs(std::log2(candRate / preferredRate));
    if (dist < bestRateDist) {
      bestRateDist = dist;
      chosenCopies = c;
      chosenLoopOut = candLoopOut;
      chosenRate = candRate;
    }
    if (dist < 0.005) break;  // already within ~8 cents of preferredRate
  }

  const double ratio = chosenRate / sourceRate;
  const double idealStart = static_cast<double>(loopStartSource) * ratio;
  const std::size_t startOut =
      loopStartSource == 0
          ? 0u
          : ((static_cast<std::size_t>(std::ceil(std::max(0.0, idealStart - 1e-6))) + blockSamples - 1u) /
             blockSamples) *
                blockSamples;
  const std::size_t targetTotal = startOut + chosenLoopOut;

  // Build enough trailing copies in the input so resamplePcm's output length and sinc right-wing
  // see periodic continuation strictly beyond targetTotal.
  std::vector<std::int16_t> extended(pcm.begin(), pcm.end());
  const std::size_t neededSrcSamples =
      static_cast<std::size_t>(std::ceil(static_cast<double>(targetTotal + 64u) / std::max(ratio, 0.05)));
  while (extended.size() < neededSrcSamples) {
    extended.insert(extended.end(), pcm.begin() + static_cast<std::ptrdiff_t>(loopStartSource), pcm.end());
  }
  std::vector<std::int16_t> aligned =
      resamplePcm(extended, sourceRate, chosenRate, static_cast<std::int64_t>(loopStartSource), true);
  if (aligned.size() >= targetTotal) {
    aligned.resize(targetTotal);
  } else {
    // Pad from the loop body itself rather than zeros if ceil rounding left 1 sample short.
    while (aligned.size() < targetTotal) {
      const std::size_t srcIdx =
          startOut + ((aligned.size() - startOut) % std::max<std::size_t>(1u, chosenLoopOut));
      aligned.push_back(srcIdx < aligned.size() ? aligned[srcIdx] : 0);
    }
  }

  result.pcm = std::move(aligned);
  result.loopStart = startOut;
  result.encodedRateHz = chosenRate;
  result.exactGrid = false;
  result.copies = chosenCopies > 0 ? chosenCopies - 1u : 0u;
  result.pitchErrorCents = 0.0;
  return result;
}

}  // namespace akseq::play
