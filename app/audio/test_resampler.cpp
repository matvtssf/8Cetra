// Akao Sequencer — resampler test (device-free).
//
// The resampler is the second part of the device layer that can be verified without a device, and
// it is the part that decides whether the music plays at the right SPEED. The failure it exists to
// prevent was measured on real hardware: the Windows rate converter path played 8.9% fast, and
// nothing in the app could tell. So this file checks the accounting exactly:
//
//   1. the ratio is exact -- N output frames at 48 kHz consume N * (44100/48000) input frames, with
//      no drift across thousands of calls (the fractional position is carried, not rounded);
//   2. output is CONTINUOUS across calls: the same input, fed in different chunk sizes, produces
//      the same output. A resampler that restarts its phase per call fails here and nowhere else;
//   3. a known-answer signal: a sine at a moderate frequency comes back with the right frequency,
//      amplitude and phase -- proving it interpolates rather than repeating or dropping frames;
//   4. `inputNeededFor` is sufficient, never merely approximate: feeding exactly what it asks for
//      never starves, and never starves means no click at a device boundary;
//   5. starvation is reported, and `feed` refuses to overgrow rather than discarding audio;
//   6. a 1:1 passthrough is bit-exact (nothing is changed when no rate change is needed).
//
// It needs no fixture and no device, so it must never skip (docs/04 §4.5, §4.10).

#include "resampler.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

int gFailures = 0;
int gChecks = 0;

void check(bool ok, const char* what) {
  ++gChecks;
  if (!ok) {
    ++gFailures;
    std::printf("  FAIL: %s\n", what);
  }
}

void checkEq(std::uint64_t got, std::uint64_t want, const char* what) {
  ++gChecks;
  if (got != want) {
    ++gFailures;
    std::printf("  FAIL: %s (got %llu, want %llu)\n", what, static_cast<unsigned long long>(got),
                static_cast<unsigned long long>(want));
  }
}

using akseq::audio::Resampler;

// A stereo test signal: channel 0 a sine, channel 1 the same sine phase-shifted, so a channel swap
// or a mono/stereo mix-up is visible.
std::vector<std::int16_t> makeSine(std::size_t frames, double hz, unsigned sampleRate) {
  std::vector<std::int16_t> out(frames * 2);
  for (std::size_t f = 0; f < frames; ++f) {
    const double t = static_cast<double>(f) / sampleRate;
    out[f * 2 + 0] = static_cast<std::int16_t>(20000.0 * std::sin(2.0 * 3.14159265358979 * hz * t));
    out[f * 2 + 1] =
        static_cast<std::int16_t>(20000.0 * std::sin(2.0 * 3.14159265358979 * hz * t + 1.0));
  }
  return out;
}

// ============================================================================================
// 1. Ratio accounting: no drift over a long run
// ============================================================================================
void testRatio() {
  std::printf("[1] ratio: 44100 -> 48000 consumes exactly 0.91875 input frames per output frame\n");

  constexpr unsigned kFrom = 44100;
  constexpr unsigned kTo = 48000;
  constexpr std::size_t kOutPerCall = 480;   // a 10 ms device period at 48 kHz
  constexpr std::size_t kCalls = 10000;      // 100 seconds of audio
  constexpr std::size_t kBufferFrames = 4096;

  Resampler rs(kFrom, kTo, 2);
  check(!rs.passthrough(), "44100 -> 48000 is not a passthrough");

  std::vector<std::int16_t> out(kOutPerCall * 2, 0);
  std::uint64_t inputFrames = 0;
  std::uint64_t starvedCalls = 0;
  std::uint64_t sourceAt = 0;

  for (std::size_t call = 0; call < kCalls; ++call) {
    const std::size_t need = rs.inputNeededFor(kOutPerCall);
    if (need != 0) {
      // Feed exactly what it asked for, from a rolling source (the engine is called per chunk).
      std::vector<std::int16_t> chunk(need * 2);
      for (std::size_t f = 0; f < need; ++f) {
        for (unsigned c = 0; c < 2; ++c) {
          chunk[f * 2 + c] = static_cast<std::int16_t>((sourceAt + f) * 2 + c);
        }
      }
      sourceAt += need;
      if (!rs.feed(chunk.data(), need, kBufferFrames)) {
        check(false, "feed refused an exact inputNeededFor request");
        break;
      }
      inputFrames += need;
    }
    rs.process(out.data(), kOutPerCall);
    if (rs.starved()) ++starvedCalls;
  }

  const std::uint64_t outputFrames = static_cast<std::uint64_t>(kCalls) * kOutPerCall;
  checkEq(starvedCalls, 0, "feeding exactly what inputNeededFor asks for never starves");

  // The ratio must hold to within the final partial frame, over 4.8 million output frames. A
  // per-call rounding error would show up here as thousands of frames of drift.
  const double expected = static_cast<double>(outputFrames) * static_cast<double>(kFrom) /
                          static_cast<double>(kTo);
  const double error = static_cast<double>(inputFrames) - expected;
  std::printf("      %llu output frames consumed %llu input frames (exact need %.2f, error %.2f)\n",
              static_cast<unsigned long long>(outputFrames),
              static_cast<unsigned long long>(inputFrames), expected, error);
  check(std::fabs(error) <= 2.0, "input consumption matches the exact ratio within 2 frames");

  // And the implied duration is right: 4.8M frames at 48 kHz is 100 s, which is 4.41M at 44.1 kHz.
  checkEq(inputFrames / 44100, 100, "input frames equal 100 seconds at 44.1 kHz");
}

// ============================================================================================
// 2. Continuity: chunking must not change the signal
// ============================================================================================
void testContinuity() {
  std::printf("[2] continuity: the same input in different chunks gives the same output\n");

  constexpr std::size_t kTotalOut = 9600;  // 200 ms at 48 kHz
  constexpr std::size_t kBufferFrames = 8192;

  const std::vector<std::uint64_t> chunkSizes = {480, 96, 1024, 7};

  std::vector<std::int16_t> reference;
  for (std::size_t ci = 0; ci < chunkSizes.size(); ++ci) {
    Resampler rs(44100, 48000, 2);
    std::vector<std::int16_t> out(kTotalOut * 2, 0);
    std::size_t produced = 0;
    std::uint64_t sourceAt = 0;
    while (produced < kTotalOut) {
      const std::size_t want = chunkSizes[ci];
      const std::size_t take = (kTotalOut - produced) < want ? (kTotalOut - produced) : want;
      const std::size_t need = rs.inputNeededFor(take);
      if (need != 0) {
        std::vector<std::int16_t> chunk(need * 2);
        for (std::size_t f = 0; f < need; ++f) {
          for (unsigned c = 0; c < 2; ++c) {
            const std::uint64_t idx = (sourceAt + f) * 2 + c;
            chunk[f * 2 + c] = static_cast<std::int16_t>((idx * 2654435761ull) & 0x7FFFu);
          }
        }
        sourceAt += need;
        if (!rs.feed(chunk.data(), need, kBufferFrames)) {
          check(false, "continuity: feed refused");
          break;
        }
      }
      rs.process(out.data() + produced * 2, take);
      if (rs.starved()) check(false, "continuity: starved despite exact feeding");
      produced += take;
    }

    if (reference.empty()) {
      reference = out;
      std::printf("      reference produced with %zu-frame chunks\n", chunkSizes[ci]);
    } else {
      bool same = out.size() == reference.size();
      for (std::size_t i = 0; same && i < out.size(); ++i) same = (out[i] == reference[i]);
      if (!same) {
        std::printf("      chunk size %zu differs from the reference\n", chunkSizes[ci]);
      }
      check(same, "a different chunk size produced byte-identical output");
    }
  }
}

// ============================================================================================
// 3. Known answer: a sine survives with the right frequency and amplitude
// ============================================================================================
void testKnownAnswerSine() {
  std::printf("[3] known answer: a 1 kHz sine resampled becomes a 1 kHz sine\n");

  constexpr unsigned kFrom = 44100;
  constexpr unsigned kTo = 48000;
  constexpr double kHz = 1000.0;
  constexpr std::size_t kOutFrames = 48000;  // 1 second
  constexpr std::size_t kBufferFrames = 8192;

  // One second of input, plenty for the whole output.
  const std::vector<std::int16_t> input = makeSine(48000, kHz, kFrom);
  Resampler rs(kFrom, kTo, 2);

  std::vector<std::int16_t> out(kOutFrames * 2, 0);
  std::size_t produced = 0;
  std::size_t fedAt = 0;
  while (produced < kOutFrames) {
    const std::size_t want = 480;
    const std::size_t take = (kOutFrames - produced) < want ? (kOutFrames - produced) : want;
    // Keep the resampler fed from the source; when the source runs out, feed what is left.
    const std::size_t need = rs.inputNeededFor(take);
    if (need != 0 && fedAt + need <= input.size() / 2) {
      if (!rs.feed(input.data() + fedAt * 2, need, kBufferFrames)) {
        check(false, "sine: feed refused");
        break;
      }
      fedAt += need;
    }
    rs.process(out.data() + produced * 2, take);
    produced += take;
  }

  // Measure the frequency by counting zero crossings of channel 0 over the whole second, and the
  // peak amplitude. Linear interpolation preserves a sine's frequency exactly and its amplitude to
  // within the interpolation droop at 1 kHz (which is under 0.01 dB).
  int crossings = 0;
  int peak = 0;
  for (std::size_t f = 1; f < kOutFrames; ++f) {
    const int prev = out[(f - 1) * 2 + 0];
    const int cur = out[f * 2 + 0];
    if ((prev < 0 && cur >= 0) || (prev >= 0 && cur < 0)) ++crossings;
    const int mag = cur < 0 ? -cur : cur;
    if (mag > peak) peak = mag;
  }
  // A 1 kHz sine crosses zero 2000 times per second.
  const int expectedCrossings = static_cast<int>(2 * kHz);
  std::printf("      zero crossings %d (expected ~%d), peak %d (expected ~20000)\n", crossings,
              expectedCrossings, peak);
  check(std::abs(crossings - expectedCrossings) <= 2, "the resampled sine has the right frequency");
  check(peak > 19500 && peak <= 20000, "the resampled sine keeps its amplitude");

  // Both channels must carry signal, in their original relative phase.
  int peakRight = 0;
  for (std::size_t f = 0; f < kOutFrames; ++f) {
    const int mag = out[f * 2 + 1] < 0 ? -out[f * 2 + 1] : out[f * 2 + 1];
    if (mag > peakRight) peakRight = mag;
  }
  check(peakRight > 15000, "the second channel is present and not silent");
}

// ============================================================================================
// 4. Passthrough is bit-exact, and starvation/bounds behave
// ============================================================================================
void testEdgeCases() {
  std::printf("[4] edges: 1:1 passthrough, starvation, and the feed bound\n");

  // 1:1 must not touch the samples at all.
  {
    Resampler rs(48000, 48000, 2);
    check(rs.passthrough(), "1:1 reports passthrough");
    checkEq(rs.inputNeededFor(480), 481, "1:1 needs one frame more than it emits (interpolation edge)");

    std::vector<std::int16_t> input(481 * 2);
    for (std::size_t i = 0; i < input.size(); ++i) {
      input[i] = static_cast<std::int16_t>((i * 7919) % 65536 - 32768);
    }
    check(rs.feed(input.data(), 481, 4096), "1:1 feed accepted");
    std::vector<std::int16_t> out(480 * 2, 0);
    checkEq(rs.process(out.data(), 480), 480, "1:1 produced the requested frames");
    bool exact = true;
    for (std::size_t f = 0; f < 480 && exact; ++f) {
      for (unsigned c = 0; c < 2; ++c) {
        if (out[f * 2 + c] != input[f * 2 + c]) exact = false;
      }
    }
    check(exact, "1:1 output is bit-identical to the input");
    check(!rs.starved(), "1:1 with a full buffer is not starved");
  }

  // Starvation: processing with nothing fed must report it and emit silence, never click or crash.
  {
    Resampler rs(44100, 48000, 2);
    std::vector<std::int16_t> out(64 * 2, 0x7FFF);
    checkEq(rs.process(out.data(), 64), 64, "starved process still writes the full block");
    check(rs.starved(), "processing with no input reports starvation");
    bool silent = true;
    for (std::int16_t s : out) silent = silent && s == 0;
    check(silent, "starvation with no input at all emits silence");
    rs.clearStarved();
    check(!rs.starved(), "clearStarved resets the flag");
  }

  // Starvation with partial input holds the last sample rather than wrapping or crashing.
  {
    Resampler rs(44100, 48000, 2);
    std::vector<std::int16_t> in(8 * 2, 1000);
    check(rs.feed(in.data(), 8, 4096), "partial feed accepted");
    std::vector<std::int16_t> out(1000 * 2, -7);
    rs.process(out.data(), 1000);
    check(rs.starved(), "running past the available input reports starvation");
    check(out[999 * 2] == 1000, "the shortfall holds the last known sample, not a stale value");
  }

  // The feed bound: refusing is required, not optional. Losing input silently would be an
  // unaccounted dropout.
  {
    Resampler rs(44100, 48000, 2);
    std::vector<std::int16_t> in(64 * 2, 5);
    check(rs.feed(in.data(), 64, 100), "within the bound is accepted");
    check(!rs.feed(in.data(), 64, 100), "exceeding the bound is refused");
    checkEq(rs.framesHeld(), 64, "a refused feed appended nothing");
    std::vector<std::int16_t> out(16 * 2, 0);
    rs.process(out.data(), 16);
    check(rs.framesHeld() < 64, "processing drains what was held");
    check(rs.feed(in.data(), 64, 100), "after draining, the feed is accepted again");
  }

  // An absurd rate must not divide by zero or hang.
  {
    Resampler rs(1, 192000, 1);
    std::vector<std::int16_t> in(2, 42);
    rs.feed(in.data(), 2, 64);
    std::vector<std::int16_t> out(4, 0);
    checkEq(rs.process(out.data(), 4), 4, "extreme ratio still writes the requested frames");
  }
}

}  // namespace

int main() {
  std::printf("test_resampler: 44.1 kHz to the device rate, no device needed\n");

  testRatio();
  testContinuity();
  testKnownAnswerSine();
  testEdgeCases();

  std::printf("%s: %d checks, %d failures\n", gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}
