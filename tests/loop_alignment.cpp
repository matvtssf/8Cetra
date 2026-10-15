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

#include <cstdio>
#include <cstdlib>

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
    struct Row {
      const char* name;
      std::size_t total;
      std::size_t loopStart;
      double period;
    };
    const Row rows[] = {
        {"flute", 1968, 1936, 32.0},   {"trumpet", 1920, 1824, 96.0}, {"oboe", 2704, 2656, 48.0},
        {"cello", 5504, 944, 0.0},     {"organh", 4784, 48, 0.0},     {"celes", 5504, 944, 0.0},
        {"shaku", 5872, 2032, 0.0},    {"kick", 2192, 2000, 192.0},   {"harp", 1696, 1648, 48.0},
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

  std::printf("\n=== an impossible loop FAILS LOUDLY rather than shipping a click ===\n");
  {
    // A body shorter than one PSX block cannot be aligned at all: there is no start that leaves a whole block
    // of loop. The solver must say so rather than return something plausible.
    const ExactLoopPlan p = planExactLoop(40, 30, 10.0, 32000.0, kMin, kMax, 40);
    check(!p.solved, "a sub-block body is refused, not guessed");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
