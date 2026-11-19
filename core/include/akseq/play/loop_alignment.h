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
#include <span>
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
inline constexpr std::size_t kSnesBrrSamplesPerBlock = 16;
inline constexpr std::size_t kN64VadpcmSamplesPerBlock = 16;
inline constexpr std::size_t kGcAdpcm4SamplesPerBlock = 14;
inline constexpr double kSnesSourceRate = 32000.0;

// THE RATE THE SPU'S PITCH REGISTER ASSUMES. `chip::spu::kSpuNativeRate` is the authority and this is the
// same number; it is restated here so the solver and its tuning law stay free of a chip dependency.
inline constexpr double kPitchRegisterRate = 44100.0;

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
//   keepLoopStart    when true, ONLY candidates that preserve `loopStartSource` are considered (k == 0).
//                    This exists for a RECORDED loop -- a snapshot's directory says where the game loops, so
//                    a solution that starts the loop a few periods later is not the game's loop, even when
//                    it is bit-exact and smaller. The auto bank passes true for recorded loops after the CT
//                    Mesen measurement showed the CT SFX slots' 27-byte (3-block) loops being moved from
//                    1.5 ms to 10.5 ms by the solver's preference for shorter output; the audible result is
//                    the SFX repeating several times before it loops.
//
// The candidate that minimises output bytes wins, so the solver prefers route A and the smallest extension.
[[nodiscard]] ExactLoopPlan planExactLoop(std::size_t totalSource, std::size_t loopStartSource,
                                          double periodSource, double sourceRate, double minRate,
                                          double maxRate, std::size_t maxCopies,
                                          bool keepLoopStart = false);

// The start positions that are valid splices for a body of `bodySource` samples whose period is `periodSource`:
// every whole period, and (always) the copy boundaries. Deduplicated and ascending. Exposed so a test can
// assert the menu rather than trusting the solver's use of it.
[[nodiscard]] std::vector<std::size_t> exactLoopStartOffsets(std::size_t bodySource, double periodSource);

// THE LOOP BODY'S PERIOD, MEASURED RATHER THAN ASSUMED -- normalized autocorrelation over integer lags.
//
// WHY THE SOLVER WANTS IT. The start menu for a loop is every valid SPLICE, and a long body has one per
// period: FF5's `strings` is 10240 samples over ~140 periods, so its copy menu alone needs a 9x extension
// where the period grid solves it with none (header above). The period must be a lag the body is really
// periodic at, so it is measured and then SNAPPED by the solver (`periods = round(body/period)`), which is
// exactly why the cartridge's own loop is seamless.
//
// RETURNS 0 WHEN NOTHING IS PERIODIC ENOUGH, so a caller cannot be handed a plausible-looking number from
// noise. A candidate must pass TWO tests, and the second one is measured rather than theoretical: a local
// maximum of the normalized autocorrelation at least `minCorrelation` (and 0.9 of the best lag's), AND a
// SPLICE TEST -- the mean step across the lag must be no worse than twice the body's own median sample step.
// The correlation alone is not enough: FF6's kick is a decaying transient, which correlates well with itself
// at every short lag while being periodic at none, and the first version of this function accepted such a lag
// and produced a bank whose wrap step was >= 4x the material's own step on 539 of 3388 (song, articulation)
// occurrences (docs/49 section 17). The splice test is the same yardstick the rendered acceptance check uses.
[[nodiscard]] std::size_t measureLoopPeriodSource(std::span<const std::int16_t> body,
                                                  std::size_t minLag = kPsxSamplesPerBlock,
                                                  double minCorrelation = 0.5);

// A RATE THE SPU'S PITCH REGISTER DOES NOT KNOW ABOUT, AND THE TUNING THAT CANCELS IT.
//
// The register's 0x1000 means "the sample plays at its recorded rate" only for a sample stored at the chip's
// own 44100 Hz, so a row stored at `rateHz` has to be retuned by `12*log2(rateHz/44100)` semitones or it
// plays at the wrong pitch. This is the law the FF6 wiring was got wrong on once (docs/49 section 16.2): it
// derived pitch from the LENGTH RATIO instead of the rate and was up to 45 cents out on rows whose length
// changed for any other reason.
//
// The whole semitones go in `unityKey` and the remainder in `fineTuneCents`, which is the pair the
// articulation record already carries -- so the export path needs no new field to sound right on hardware.
struct RateTuningShift {
  int semitones = 0;  // whole semitones: `unityKey` moves by MINUS this
  int cents = 0;      // the leftover, in cents, ADDED to `fineTuneCents`
};

[[nodiscard]] RateTuningShift rateTuningShift(double rateHz);

// Generalized exact-grid solver for any hardware block granularity (28 for PSX ADPCM, 16 for SNES BRR / N64
// VADPCM, 14 for GC/Wii ADPCM4) and any source sample rate: chooses `R = blockSamples * sourceRate / d` with
// `d | gcd(start, total)` inside `[minRate, maxRate]`, keeping <=1.25x memory tier and closest to `preferredRate`.
[[nodiscard]] ExactLoopPlan planExactLoopForBlockSize(std::size_t totalSource, std::size_t loopStartSource,
                                                      double periodSource, double sourceRate,
                                                      double minRate, double maxRate, double preferredRate,
                                                      std::size_t maxCopies, std::size_t blockSamples);

struct HardwareLoopAlignOptions {
  double sourceRate = 44100.0;
  double preferredRate = 44100.0;
  std::size_t blockSamples = kPsxSamplesPerBlock;
  std::size_t maxCopies = 8;
  double minRateRatio = 0.70;
  double maxRateRatio = 1.40;
  bool allowMoveLoopStart = true;  // true: shift onto periodic grid when beneficial; false: keep recorded start
};

struct HardwareLoopAlignResult {
  std::vector<std::int16_t> pcm;
  std::size_t loopStart = 0;
  double encodedRateHz = 0.0;
  bool exactGrid = false;
  std::size_t copies = 0;
  double pitchErrorCents = 0.0;  // 0 when the loop length at encodedRateHz preserves source loop frequency
};

// Align a looped waveform for a hardware ADPCM/BRR block encoder so BOTH `loopStart % blockSamples == 0` AND
// `pcm.size() % blockSamples == 0` (zero trailing zero-padding inside the loop), with exact 0-cent loop frequency.
[[nodiscard]] HardwareLoopAlignResult alignLoopedPcmForHardwareBlock(
    std::span<const std::int16_t> pcm, std::size_t loopStartSource,
    const HardwareLoopAlignOptions& options);

}  // namespace akseq::play
