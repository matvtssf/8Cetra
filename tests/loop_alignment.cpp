// THE EXACT LOOP ALIGNMENT MUST BE EXACT, AND THIS IS WHERE THAT IS ASSERTED -- no audio, pure arithmetic.
//
// WHY A TEST AT ALL, when the change is arithmetic: every earlier verdict in this thread came from a statistic
// that could not fail. The seam ratio read 0.22x on a loop the user could SEE clicking, because a phase slip is
// a small amplitude step. So the acceptance here is a set of PROPERTIES that hold or do not:
//
//   * `loopStart % 28 == 0` -- the PSX repeat address is a 16-byte block;
//   * `sampleEnd % 28 == 0` -- or `encodeSpuAdpcm`'s zero padding lands at the TAIL OF THE LOOP;
//   * the loop is a whole number of source periods, so the wrap is a splice and not a splice of the wrong phase;
//   * the start really is one of the body's valid splice points;
//   * and the solve keeps the SOURCE RATE whenever it can, because that is the only case with no pitch error
//     to correct and no detune to argue about.
//
// THE FLUTE IS THE FIXTURE EVERYTHING ELSE IS CHECKED AGAINST, because it is the row where the old conversion
// failed measurably: source 1968 samples, loop start 1936, body 32, one period per body. The old build made it
// 4480 samples with the loop 34.92 periods long -- 3.5 samples out of phase. The solve must make it 2352
// samples at the source rate, in 7 whole copies.
#include "akseq/play/loop_alignment.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what);
  } else {
    std::printf("  ok    %s\n", what);
  }
}

void printPlan(const char* label, const akseq::play::ExactLoopPlan& p) {
  std::printf("      %s: solved=%d sourceRate=%d copies=%zu startSrc=%zu rate=%.0f out=%zu startOut=%zu "
              "(startOut%%28=%zu, out%%28=%zu)\n",
              label, p.solved ? 1 : 0, p.sourceRate ? 1 : 0, p.copies, p.startSource, p.rate,
              p.outputSamples, p.startOutput, p.startOutput % 28, p.outputSamples % 28);
}

}  // namespace

int main() {
  using namespace akseq::play;
  const double kMin = 24000.0;
  const double kMax = 60000.0;

  std::printf("\n=== the start menu: a one-period body has only copy boundaries ===\n");
  {
    // The flute: body 32, one period. The menu is the copy boundaries and nothing else.
    const auto menu = exactLoopStartOffsets(32, 32.0);
    check(menu.size() == 2, "a one-period body offers exactly two boundaries (0 and the body length)");
    check(menu.size() == 2 && menu[0] == 0 && menu[1] == 32, "and they are 0 and 32");
  }
  std::printf("\n=== the start menu: a LONG body offers every whole period ===\n");
  {
    // FF5's `strings`: body 10240 with a measured period of 73 -> ~140 periods, and every one is a valid
    // splice. This is the menu that makes the extension unnecessary for long loops.
    const auto menu = exactLoopStartOffsets(10240, 73.0);
    check(menu.size() > 100, "a ~140-period body offers more than a hundred splice points");
    check(menu.front() == 0, "the first is the loop's own start");
    bool ascending = true;
    for (std::size_t i = 1; i < menu.size(); ++i) {
      if (menu[i] <= menu[i - 1]) ascending = false;
    }
    check(ascending, "the menu is ascending and deduplicated");
  }

  std::printf("\n=== the flute solves AT THE SOURCE RATE, with no resampling ===\n");
  {
    const ExactLoopPlan p = planExactLoop(1968, 1936, 32.0, 32000.0, kMin, kMax, 40);
    printPlan("flute", p);
    check(p.solved, "the flute solves");
    check(p.sourceRate, "and it solves AT THE SOURCE RATE (route A) -- so no pitch error at all");
    check(p.rate == 32000.0, "the rate is the source rate, 32000");
    check(p.outputSamples == 2352, "the output is 2352 samples (84 blocks)");
    check(p.outputSamples % kPsxSamplesPerBlock == 0, "the sample end is a whole number of PSX blocks");
    check(p.startOutput % kPsxSamplesPerBlock == 0, "the loop start is a whole number of PSX blocks");
    check(p.copies == 12, "12 copies were appended");
    check(p.startSource == 2128, "the loop starts at source sample 2128 = 76 blocks");
    // 2352 samples / 28 = 84 blocks * 16 bytes = 1344 bytes, against the 2560 bytes the old build stored.
    check(p.outputSamples / kPsxSamplesPerBlock * 16 == 1344, "which is 1344 bytes, down from 2560");
    check(p.periodsInLoop == 7, "and the loop is 7 whole periods, so the wrap is a splice");
  }

  std::printf("\n=== every FF6 looped row solves inside the bounds ===\n");
  {
    // The rows that matter, from the library the FF6 bank is built from: name, total, loop start, body. Each
    // is solved and every result is checked against BOTH grid conditions -- which is the property that the old
    // conversion could not satisfy and the reason this work exists.
    //
    // `kick` USED TO BE HERE AND IS NOT ANY MORE (2026-10-18). The user reported the kick looping; the
    // cartridge's END block is 0x05 = END=1 LOOP=0, so it is a ONE-SHOT and the bank no longer solves a loop
    // for it (`tests/ff6_loops.cpp` pins that). `strings` -- a genuinely looped row, and the largest body in
    // the library -- takes its place so this stays a sample of the rows the solver is actually asked to solve.
    struct Row {
      const char* name;
      std::size_t total;
      std::size_t loopStart;
      double period;
    };
    const Row rows[] = {
        {"flute", 1968, 1936, 32.0},   {"trumpet", 1920, 1824, 96.0}, {"oboe", 2704, 2656, 48.0},
        {"cello", 5504, 944, 0.0},     {"organh", 4784, 48, 0.0},     {"celes", 5504, 944, 0.0},
        {"shaku", 5872, 2032, 0.0},    {"strings", 16736, 1424, 0.0}, {"harp", 1696, 1648, 48.0},
    };
    int solved = 0;
    int sourceRate = 0;
    int unsolved = 0;
    for (const Row& r : rows) {
      const ExactLoopPlan p = planExactLoop(r.total, r.loopStart, r.period, 32000.0, kMin, kMax, 40);
      if (!p.solved) {
        ++unsolved;
        std::printf("      %-9s UNSOLVED (total %zu, loop %zu) -- must be reported, not shipped\n", r.name,
                    r.total, r.loopStart);
        continue;
      }
      ++solved;
      if (p.sourceRate) ++sourceRate;
      const bool grid = p.startOutput % kPsxSamplesPerBlock == 0 &&
                        p.outputSamples % kPsxSamplesPerBlock == 0;
      if (!grid) {
        ++g_failures;
        ++g_checks;
        std::printf("  FAIL  %s: grid conditions not met\n", r.name);
      }
      std::printf("      %-9s out %6zu samples (%5zu B)  rate %5.0f  %s\n", r.name, p.outputSamples,
                  p.outputSamples / kPsxSamplesPerBlock * 16, p.rate,
                  p.sourceRate ? "source rate" : "rate shifted");
    }
    check(unsolved == 0, "no FF6 row is left unsolved");
    check(solved == 9, "all nine sampled rows solve");
    check(sourceRate > 0, "at least some rows keep the source rate and carry no pitch error");
  }

  std::printf("\n=== EVERY DIVISOR of the gcd is a legal rate (the CT trumpet, measured) ===\n");
  {
    // THE DEFECT THIS PINS, from the cartridge: the CT trumpet (library row 36, played at DIR slot 32 in
    // 120 Fanfare 1 and 107 Gato's Song) is start 3008, total 3072 -- a 64-sample loop body and a recorded
    // loop start. `gcd(3008, 3072) = 64`, so the gcd-only route rate is 896000/64 = **14000 Hz**, below the
    // 24000 Hz floor, and the row used to fall back to a 44100 Hz resample whose loop snap cost
    // **+418 cents** on every note of every song using it (the user's "the trumpet is badly tuned and
    // affects all songs with the trumpet"). The divisor d = 32 gives 28000 Hz, which is EXACT:
    // 3008*28000/32000 = 2632 = 94*28 and 3072*28000/32000 = 2688 = 96*28.
    check(akseq::play::kRateNumerator / std::gcd<std::size_t>(3008, 3072) == 14000,
          "the gcd-only rate for the CT trumpet is 14000 Hz");
    check(14000.0 < kMin,
          "... which is below the 24000 Hz floor, so the old rule could not solve this geometry at all");
    // `keepLoopStart = true`: the snapshot's DIR is the game's own loop, so the solver may not move it.
    const ExactLoopPlan p = planExactLoop(3072, 3008, 64.0, 32000.0, kMin, kMax, 40, true);
    printPlan("ct trumpet", p);
    check(p.solved, "the CT trumpet geometry solves with the divisor search");
    check(!p.sourceRate && p.rate == 28000.0, "at 28000 Hz -- the in-band divisor closest to 32000");
    check(p.startSource == 3008, "the recorded loop start is kept (keepLoopStart)");
    check(p.outputSamples == 2688, "the stored length is 2688 samples (96 blocks)");
    check(p.startOutput == 2632, "the loop start maps to 2632 = 94 blocks");
    check(p.outputSamples % kPsxSamplesPerBlock == 0 && p.startOutput % kPsxSamplesPerBlock == 0,
          "both grid conditions hold, so there is no loop snap and no loop-pitch correction to pay");
    // THE CT FLUTE, the other measured row of this shape: start 3520, body 1920 (total 5440).
    const ExactLoopPlan f = planExactLoop(5440, 3520, 0.0, 32000.0, kMin, kMax, 40, true);
    check(f.solved && !f.sourceRate && f.rate == 28000.0,
          "the CT flute's 3520/5440 geometry also solves at 28000 Hz exactly");
    check(f.outputSamples % kPsxSamplesPerBlock == 0 && f.startOutput % kPsxSamplesPerBlock == 0,
          "and its loop grid conditions hold too -- no resample fallback, so no click from a loop snap");
  }

  std::printf("\n=== an impossible loop FAILS LOUDLY rather than shipping a click ===\n");
  {
    // A body shorter than one PSX block cannot be aligned at all: there is no start that leaves a whole block
    // of loop. The solver must say so rather than return something plausible.
    const ExactLoopPlan p = planExactLoop(40, 30, 10.0, 32000.0, kMin, kMax, 40);
    check(!p.solved, "a sub-block body is refused, not guessed");
  }

  std::printf("\n=== the stored rate's tuning offset, which every FF6 row now carries ===\n");
  {
    // 44100 is the rate the SPU's pitch register assumes, so it needs no offset at all -- that is the
    // control, and it is what every bank read out of a PSF image and every FF4/FF5 row keeps.
    const RateTuningShift none = rateTuningShift(44100.0);
    check(none.semitones == 0 && none.cents == 0, "44100 needs no tuning offset");

    // THE THREE RATES FF6's SOLVE CAN PRODUCE. The whole semitones go in `unityKey` and the leftover in
    // `fineTuneCents`, and the two must reconstruct the law `12*log2(R/44100)` to well inside a cent -- a
    // fold that loses more than that is a detuned bank, which is the defect being avoided.
    const double rates[] = {32000.0, 28000.0, 56000.0};
    for (const double rate : rates) {
      const RateTuningShift shift = rateTuningShift(rate);
      const double want = 12.0 * std::log2(rate / 44100.0);
      const double got = static_cast<double>(shift.semitones) + shift.cents / 100.0;
      std::printf("      rate %5.0f -> unity %+d, cents %+d  (law %+0.3f semitones, folded %+0.3f)\n", rate,
                  -shift.semitones, shift.cents, want, got);
      check(std::fabs(got - want) < 0.005, "the fold reconstructs 12*log2(rate/44100) to under half a cent");
      check(std::fabs(static_cast<double>(shift.cents)) <= 50, "the cents remainder stays inside a semitone");
    }
    // THE SIGN, because this fold was once derived from the LENGTH ratio and came out 45 cents wrong
    // (docs/49 section 16.2). A row stored BELOW 44100 plays sharp uncompensated, so it must be tuned FLAT:
    // `unityKey` goes UP (a higher unity key is flatter) and the rate's offset is negative.
    const RateTuningShift low = rateTuningShift(32000.0);
    check(-low.semitones > 0, "a rate below 44100 raises the unity key, i.e. tunes the row flatter");
    check(rateTuningShift(56000.0).semitones > 0, "a rate above 44100 lowers the unity key, i.e. sharper");
  }

  std::printf("\n=== the period is MEASURED, and noise is refused rather than guessed at ===\n");
  {
    // A body that is exactly `period` samples of a pseudo-random pattern repeated. The pattern has no
    // accidental sub-period, so the only lags that correlate are the true period's multiples -- which is
    // what makes this a test of the estimator rather than of the pattern.
    const auto periodicBody = [](std::size_t period, std::size_t length) {
      std::vector<std::int16_t> body(length);
      std::uint32_t state = 0x12345678u;
      std::vector<std::int16_t> pattern(period);
      for (std::size_t i = 0; i < period; ++i) {
        state = state * 1664525u + 1013904223u;
        pattern[i] = static_cast<std::int16_t>((state >> 16) & 0x3FFFu) - 8192;
      }
      for (std::size_t i = 0; i < length; ++i) body[i] = pattern[i % period];
      return body;
    };
    const std::vector<std::int16_t> p32 = periodicBody(32, 32 * 20);
    const std::size_t found32 = measureLoopPeriodSource(p32);
    std::printf("      a 32-sample pattern repeated: measured period %zu\n", found32);
    check(found32 == 32, "the flute's case: a one-body period is found, not dismissed");

    // 73, NOT 146: the second harmonic correlates just as well, so an estimator that takes the GLOBAL
    // maximum reports two periods and makes the solver snap the loop to the wrong count.
    const std::vector<std::int16_t> p73 = periodicBody(73, 73 * 8);
    const std::size_t found73 = measureLoopPeriodSource(p73);
    std::printf("      a 73-sample pattern repeated: measured period %zu\n", found73);
    check(found73 == 73, "a 73-sample period is reported as 73, not as its second harmonic");

    // Noise must come back 0, so a caller cannot be handed a plausible-looking number.
    std::vector<std::int16_t> noise(2048);
    std::uint32_t state = 0xC0FFEEu;
    for (std::size_t i = 0; i < noise.size(); ++i) {
      state = state * 1664525u + 1013904223u;
      noise[i] = static_cast<std::int16_t>((state >> 16) & 0x7FFFu) - 16384;
    }
    check(measureLoopPeriodSource(noise) == 0, "white noise reports NO period rather than a guess");

    // A DECAYING TRANSIENT MUST BE REFUSED, AND THIS IS THE CASE THAT MADE THE SPLICE TEST NECESSARY. FF6's
    // kick is a percussive attack plus a decay: it correlates well with itself at every short lag while being
    // periodic at none, so a correlation-only estimator reported a period and the solver spliced there --
    // measured on the real bank, that alone took the wrap>=4x count from 154 of 3388 to 539, worst 236.8x.
    // The body below is white noise under an exponential envelope, which is that shape.
    std::vector<std::int16_t> transient(2048);
    state = 0xBADF00Du;
    for (std::size_t i = 0; i < transient.size(); ++i) {
      state = state * 1664525u + 1013904223u;
      const double envelope = std::exp(-3.0 * static_cast<double>(i) / static_cast<double>(transient.size()));
      transient[i] = static_cast<std::int16_t>(envelope * (static_cast<double>((state >> 16) & 0x3FFFu) - 8192.0));
    }
    const std::size_t transientPeriod = measureLoopPeriodSource(transient);
    std::printf("      a decaying transient: measured period %zu\n", transientPeriod);
    check(transientPeriod == 0, "a decaying transient reports NO period (the kick's failure mode)");

    std::vector<std::int16_t> tiny(64, 100);
    check(measureLoopPeriodSource(tiny) == 0, "a body too short to hold two periods is refused");

    std::vector<std::int16_t> flat(2048, 1234);
    check(measureLoopPeriodSource(flat) == 0, "a near-DC body with no steps is refused");
  }

  std::printf("\n--- Hardware-block generalized loop alignment (28-sample PSX & 16-sample BRR) ---\n");
  {
    // Unaligned sine loop: attack (501 samples) + periodic loop body (1237 samples) at 32000 Hz.
    const std::size_t attackLen = 501;
    const std::size_t bodyLen = 1237;
    std::vector<std::int16_t> wave(attackLen + bodyLen);
    constexpr double kPi = 3.14159265358979323846;
    for (std::size_t i = 0; i < attackLen; ++i) {
      wave[i] = static_cast<std::int16_t>(4000.0 * std::sin(2.0 * kPi * static_cast<double>(i) / 47.0));
    }
    for (std::size_t i = 0; i < bodyLen; ++i) {
      wave[attackLen + i] = static_cast<std::int16_t>(
          22000.0 * std::sin(2.0 * kPi * 12.0 * static_cast<double>(i) / static_cast<double>(bodyLen)));
    }

    // 1. 28-sample PSX ADPCM target at 44100 Hz
    HardwareLoopAlignOptions psxOpts;
    psxOpts.sourceRate = 32000.0;
    psxOpts.preferredRate = 44100.0;
    psxOpts.blockSamples = kPsxSamplesPerBlock;
    psxOpts.maxCopies = 8;
    const HardwareLoopAlignResult psxAligned = alignLoopedPcmForHardwareBlock(wave, attackLen, psxOpts);
    check(!psxAligned.pcm.empty(), "PSX 28-sample alignment produces samples");
    check(psxAligned.loopStart % kPsxSamplesPerBlock == 0,
          "PSX loopStart lands on an exact 28-sample block boundary");
    check(psxAligned.pcm.size() % kPsxSamplesPerBlock == 0,
          "PSX output sample end lands on an exact 28-sample block boundary (no trailing zero pad)");
    check(psxAligned.pcm.size() > psxAligned.loopStart, "PSX aligned loop body is non-empty");
    check(std::abs(psxAligned.pitchErrorCents) < 0.05,
          "PSX aligned loop frequency error is < 0.05 cents (0-cent pitch lock)");
    const double psxWrapDiff = std::abs(static_cast<double>(psxAligned.pcm.back()) -
                                        static_cast<double>(psxAligned.pcm[psxAligned.loopStart]));
    check(psxWrapDiff < 2500.0,
          "PSX aligned tail wraps smoothly to loopStart without pre-loop attack smear");

    // 2. 16-sample SNES BRR target at 32000 Hz
    HardwareLoopAlignOptions brrOpts;
    brrOpts.sourceRate = 44100.0;
    brrOpts.preferredRate = 32000.0;
    brrOpts.blockSamples = kSnesBrrSamplesPerBlock;
    brrOpts.maxCopies = 8;
    const HardwareLoopAlignResult brrAligned = alignLoopedPcmForHardwareBlock(wave, attackLen, brrOpts);
    check(!brrAligned.pcm.empty(), "BRR 16-sample alignment produces samples");
    check(brrAligned.loopStart % kSnesBrrSamplesPerBlock == 0,
          "BRR loopStart lands on an exact 16-sample block boundary");
    check(brrAligned.pcm.size() % kSnesBrrSamplesPerBlock == 0,
          "BRR output sample end lands on an exact 16-sample block boundary");
    check(std::abs(brrAligned.pitchErrorCents) < 0.05,
          "BRR aligned loop frequency error is < 0.05 cents (0-cent pitch lock)");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
