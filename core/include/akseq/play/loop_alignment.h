// EXACT LOOP ALIGNMENT -- the arithmetic that replaces the loop-point SEARCH.
//
// WHY THIS EXISTS. The old conversion resampled 32000 -> 44100 and then searched for a loop point that landed
// acceptably on two incommensurate grids, and it could not succeed reliably: FF6's flute loop came out at
// 1540 / 44.1 = 34.92 periods, i.e. 3.5 samples out of phase, splicing the wrong phase once every 35 ms. The
// user hears that as clicking, and every amplitude statistic in the project called it clean (the step at the
// splice is 0.22x the body's own median step), which is why four earlier verdicts were wrong.
//
// THE USER'S PLAN, which this encodes. Extend a loop by appending copies of its body, put the loop start on a
// boundary where the material continues correctly (a copy boundary, or any whole PERIOD for a long body), then
// choose the output rate so the loop start and the sample end both land exactly on the PSX's 28-sample block
// grid. A repeated body is seamless at such a boundary, so the wrap is a copy join and the phase is exact BY
// CONSTRUCTION rather than by search.
//
// TWO CONDITIONS, AND THE SECOND IS THE ONE THAT GETS MISSED:
//   * `loopStart % 28 == 0` -- the PSX repeat address can only be a 16-byte block;
//   * `sampleEnd % 28 == 0` -- `encodeSpuAdpcm` ZERO-PADS the final block and the loop runs to the sample end,
//     so an unaligned end puts up to 27 zeros at the TAIL OF THE LOOP and the wrap jumps out of silence back
//     into the material. The user's phrase for it: the loop must not "fall off the value".
//
// TWO ROUTES TO THE GRID:
//   * ROUTE A -- both conditions already hold at the SOURCE rate (32000): no resampling at all, so there is no
//     pitch error and nothing to detune. This is tried first and is the only route that can produce 32000.
//   * ROUTE B -- choose the rate. With `g = gcd(start, T)` dividing 896000, `R = 896000/g` and the output
//     length is `28*T/g`. (Derivation: out `= 28k`, `R = 32000*28k/T`, and `start*28k/T` must be a multiple of
//     28, so `T | start*k`; the minimal solution is `k = T/g`.)
//     NOTE, because it was got wrong once: with 16-aligned inputs `g` is ALWAYS a multiple of 16, so route B
//     yields only {56000, 28000, 18666, ...} -- 32000 needs `g = 28` and is unreachable this way. Route A is
//     the only source-rate answer. The period grid below widens the reachable set by allowing starts that are
//     not multiples of 16.
//
// THE START MENU, and why it has two sources. A one-period body (FF6's flute: 32 samples) has exactly one
// valid splice per copy, so the copy boundaries ARE the menu. A long body has many: FF5's `strings` has a
// 10240-sample body containing ~140 periods, and every period boundary is an equally valid splice. Feeding
// only copy boundaries to the solver made `strings` need 8 appended copies (9x its source size) where the
// period grid solves it with none.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace akseq::play {

// One solved alignment. `solved == false` means FAIL LOUDLY: no candidate inside the bounds, and the caller
// must report the row's numbers rather than shipping a loop that clicks.
struct ExactLoopPlan {
  bool solved = false;
  bool sourceRate = false;     // route A: no resampling, zero pitch error
  std::size_t copies = 0;      // how many bodies were appended at the end
  std::size_t startSource = 0; // the loop start, in SOURCE samples
  double rate = 0.0;           // the rate the sample is stored at (== sourceRate for route A)
  std::size_t outputSamples = 0;  // the stored length, in samples at `rate`
  std::size_t startOutput = 0;    // the loop start in output samples (a multiple of 28)
  std::size_t periodsInLoop = 0;  // whole periods in the loop, for the report
  double phaseErrorSamples = 0.0; // 0 for an exact candidate; else how far off the rounding was
};

// The two grids. The PSX repeat address is a 16-byte block; the SPU encodes 28 samples per block.
inline constexpr std::size_t kPsxSamplesPerBlock = 28;
inline constexpr double kSnesSourceRate = 32000.0;

// 896000 = 32000 * 28: route B's numerator, so `R = 896000 / g` puts both ends on the grid.
inline constexpr std::size_t kRateNumerator = 896000;

// Solve one looped sample exactly.
//
//   totalSource      decoded length of the whole sample, in source samples
//   loopStartSource  the loop start, in source samples (a BRR block boundary, so 16-aligned)
//   periodSource     the loop body's period in source samples, measured by the caller (autocorrelation);
//                    pass 0 when it is unknown, and only copy boundaries are then considered
//   minRate,maxRate  the band the stored rate may fall in. The band is a QUALITY/MEMORY choice: a lower rate
//                    stores fewer samples (cheaper) and band-limits the material, 56000 is pure upsampling and
//                    costs 1.75x. Excluding 56000 leaves FF6 rows unsolvable, so it belongs in the band.
//   maxCopies        how far the extension may go before the solver gives up and reports failure
//
// The candidate that minimises output bytes wins, so the solver prefers route A and the smallest extension.
[[nodiscard]] ExactLoopPlan planExactLoop(std::size_t totalSource, std::size_t loopStartSource,
                                          double periodSource, double sourceRate, double minRate,
                                          double maxRate, std::size_t maxCopies);

// The start positions that are valid splices for a body of `bodySource` samples whose period is `periodSource`:
// every whole period, and (always) the copy boundaries. Deduplicated and ascending. Exposed so a test can
// assert the menu rather than trusting the solver's use of it.
[[nodiscard]] std::vector<std::size_t> exactLoopStartOffsets(std::size_t bodySource, double periodSource);

}  // namespace akseq::play
