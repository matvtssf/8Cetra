// EXACT LOOP ALIGNMENT -- see the header for why this replaces the search.
#include "akseq/play/loop_alignment.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace akseq::play {
namespace {

// Route B's rate for a candidate, or 0 when there is none: `g` must divide 896000 so the rate is a whole
// number of Hz, and the result must be expressible as a pitch register (checked by the caller's band).
[[nodiscard]] double routeRate(std::size_t start, std::size_t total) noexcept {
  const std::size_t g = std::gcd(start, total);
  if (g == 0 || kRateNumerator % g != 0) return 0.0;
  return static_cast<double>(kRateNumerator / g);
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

ExactLoopPlan planExactLoop(std::size_t totalSource, std::size_t loopStartSource, double periodSource,
                            double sourceRate, double minRate, double maxRate, std::size_t maxCopies) {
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
        const double rate = routeRate(start, total);
        if (rate <= 0.0 || rate < minRate || rate > maxRate) continue;
        const double divisor = static_cast<double>(kRateNumerator) / rate;  // == g
        candidate.solved = true;
        candidate.sourceRate = false;
        candidate.rate = rate;
        // out = 28*T/g and start maps to start*28/g -- both whole multiples of 28 by construction.
        candidate.outputSamples = static_cast<std::size_t>(28.0 * static_cast<double>(total) / divisor);
        candidate.startOutput = static_cast<std::size_t>(28.0 * static_cast<double>(start) / divisor);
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
