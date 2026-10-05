// Akao Sequencer — single-producer / single-consumer lock-free sample ring.
//
// This is the only piece of the device layer that can be verified without an audio device, so it
// is deliberately a separate, dependency-free, header-only class that `test_ring_buffer.cpp`
// drives directly (see that file for the boundary, wrap and concurrency tests).
//
// THREADING CONTRACT (docs/03 §3.5, and the rules stated in akseq/audio/audio_output.h):
//
//   * Exactly ONE producer thread calls `push` / `pushFrames`.
//   * Exactly ONE consumer thread calls `pop` / `popFrames`.
//   * No other thread touches the ring. The counters (`underruns`, `overruns`, ...) are plain
//     integers meant to be read by a third thread for display only; they may lag and they are not
//     used for control flow.
//
// In the WASAPI backend the producer is the *device* thread (it calls `RenderFn` and pushes what
// it produced) and the consumer is the WASAPI event thread (it pops into the endpoint buffer).
// The names follow the direction of the music: the producer makes samples, the device consumes
// them.
//
// NO MUTEX, NO ALLOCATION after construction, NO BLOCKING: every operation on the audio path is a
// handful of atomic loads/stores and a contiguous `memcpy`. That is what keeps `RenderFn` inside
// the rules it was given.
//
// MEMORY ORDERING. The write index is published with a release store and read with an acquire
// load (same for the read index). Release/acquire is what makes the payload `memcpy`s visible
// across threads: a relaxed store of the index would let the compiler sink the sample writes past
// the index update, which is exactly the intermittent, hard-to-reproduce wander this project's
// threading rules exist to prevent. The cost is one fence per call, not per sample.
//
// OVERFLOW. Positions are 64-bit counts of *frames*, never wrapped. At 44.1 kHz that is ~6.6
// million years to overflow, so unsigned wraparound is not a hazard and the code can subtract
// positions directly instead of maintaining a separate "used" counter.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace akseq::audio {

// One reason a frame of music never reaches the device is a "loss". They are counted separately
// because they mean opposite things and are fixed in opposite ways:
//
//   * underrun — the producer was too slow for the device, so silence was played. Raise the ring
//     size or make the producer faster.
//   * overrun  — the producer was too fast for the device, so music was discarded. Lower the ring
//     size, or the producer is not tracking the device clock.
// The positions are deliberately padded onto their own cache lines: a producer and a consumer on
// different cores updating adjacent atomics ping-pong the cache line and can lose more than the
// memcpy costs. The padding is the point, so /W4's C4324 ("structure was padded due to alignment
// specifier") is silenced for this class rather than left as noise in an otherwise clean build.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
class SampleRing {
 public:
  // `capacityFrames` is rounded up to a power of two so the index wrap is a mask rather than a
  // division. `channels` must be non-zero. Total storage is `capacityFrames * channels` int16s.
  SampleRing(std::size_t capacityFrames, unsigned channels)
      : channels_(channels == 0 ? 1u : channels),
        capacityFrames_(roundUpPow2(capacityFrames == 0 ? 1u : capacityFrames)),
        storage_(capacityFrames_ * channels_, 0) {}

  SampleRing(const SampleRing&) = delete;
  SampleRing& operator=(const SampleRing&) = delete;

  [[nodiscard]] std::size_t capacityFrames() const { return capacityFrames_; }
  [[nodiscard]] unsigned channels() const { return channels_; }

  // --- producer side -------------------------------------------------------------------------

  // Calls `render(user, out, frames)` to fill directly into the ring, then publishes it. `render`
  // may be called twice per push (once for each side of the wrap) and -- per the RenderFn contract
  // -- must always write exactly `frames * channels` samples, which is what lets this avoid any
  // gap stitching. Returns the number of frames accepted.
  //
  // Unbounded on purpose: this is the producer-side API, where `render` may block (a file reader, a
  // decoder waiting on a worker). That is fine on a producer thread and forbidden on the device
  // thread, which is why the backend uses `pushFrames` with a fixed-size block instead.
  template <typename Render>
  std::size_t push(std::size_t frames, Render&& render, void* user) {
    if (frames == 0) return 0;
    const std::size_t take = frames < freeFrames() ? frames : freeFrames();
    if (take == 0) {
      overruns_.fetch_add(1, std::memory_order_relaxed);
      overrunFrames_.fetch_add(static_cast<std::uint64_t>(frames), std::memory_order_relaxed);
      return 0;
    }

    const std::size_t w = writePos_.load(std::memory_order_relaxed);
    const std::size_t start = w & mask();
    const std::size_t first = take < capacityFrames_ - start ? take : capacityFrames_ - start;
    const std::size_t second = take - first;

    render(user, storage_.data() + start * channels_, first);
    if (second != 0) render(user, storage_.data(), second);

    // Release: publishes the sample writes above to the consumer.
    writePos_.store(w + take, std::memory_order_release);

    if (take != frames) {
      overruns_.fetch_add(1, std::memory_order_relaxed);
      overrunFrames_.fetch_add(static_cast<std::uint64_t>(frames - take), std::memory_order_relaxed);
    }
    return take;
  }

  // Copies audio already in memory, whole or not at all. This is the API a producer should use when
  // its own frame indexing must stay in step with what the ring holds (a sequencer, a file reader,
  // a test harness): a refused block is retried unchanged, so the stream stays gap-free and the
  // k-th frame out is the k-th frame in. Returns `frames` when accepted, 0 when refused.
  //
  // The distinction matters and is not cosmetic. With the best-effort form below, the refused tail
  // of a partly-fitting block is gone; a producer that advanced its index by the *requested* size
  // would then believe the ring holds frames it does not, and every later block would sit at a
  // different offset than the producer's ledger claims. That is a producer bug, not a ring bug --
  // which is why both forms exist and are named for what they do.
  std::size_t tryPushFrames(const std::int16_t* samples, std::size_t frames) {
    if (frames == 0) return 0;
    if (frames > freeFrames()) {
      overruns_.fetch_add(1, std::memory_order_relaxed);
      overrunFrames_.fetch_add(static_cast<std::uint64_t>(frames), std::memory_order_relaxed);
      return 0;
    }
    return writeBlock(samples, frames);
  }

  // Copies audio already in memory, best effort: appends what fits and counts the rest as dropped.
  // This is the device-side behaviour -- dropping the tail of one period is preferable to dropping
  // a whole period -- and its accounting is asserted exactly by the test. A producer whose frame
  // numbering must stay exact wants `tryPushFrames`. `samples` must hold `frames * channels`.
  std::size_t pushFrames(const std::int16_t* samples, std::size_t frames) {
    if (frames == 0) return 0;
    const std::size_t take = frames < freeFrames() ? frames : freeFrames();
    if (take == 0) {
      overruns_.fetch_add(1, std::memory_order_relaxed);
      overrunFrames_.fetch_add(static_cast<std::uint64_t>(frames), std::memory_order_relaxed);
      return 0;
    }
    const std::size_t accepted = writeBlock(samples, take);
    if (accepted != frames) {
      overruns_.fetch_add(1, std::memory_order_relaxed);
      overrunFrames_.fetch_add(static_cast<std::uint64_t>(frames - accepted),
                               std::memory_order_relaxed);
    }
    return accepted;
  }

  // --- consumer side -------------------------------------------------------------------------

  // Copies up to `frames` complete frames out. Returns how many were available; the caller pads
  // with silence for the rest. A short read is counted as exactly ONE underrun event plus the
  // exact number of missing frames.
  std::size_t popFrames(std::int16_t* out, std::size_t frames) {
    const std::size_t available = availableFrames();
    std::size_t take = frames < available ? frames : available;
    if (take != 0) {
      const std::size_t r = readPos_.load(std::memory_order_relaxed);
      const std::size_t start = r & mask();
      const std::size_t first = take < capacityFrames_ - start ? take : capacityFrames_ - start;
      const std::size_t second = take - first;

      const std::size_t samplesFirst = first * channels_;
      for (std::size_t i = 0; i < samplesFirst; ++i) out[i] = storage_[start * channels_ + i];
      if (second != 0) {
        for (std::size_t i = 0; i < second * channels_; ++i) out[samplesFirst + i] = storage_[i];
      }

      // Release: publishes the reads above, so the producer cannot overwrite this region before
      // the copy has actually happened.
      readPos_.store(r + take, std::memory_order_release);
    }

    if (take != frames) {
      const std::size_t missing = frames - take;
      underruns_.fetch_add(1, std::memory_order_relaxed);
      underrunFrames_.fetch_add(static_cast<std::uint64_t>(missing), std::memory_order_relaxed);
    }
    return take;
  }

  // --- shared state (not on the audio control path) ------------------------------------------

  [[nodiscard]] std::size_t availableFrames() const {
    return static_cast<std::size_t>(writePos_.load(std::memory_order_acquire) -
                                    readPos_.load(std::memory_order_acquire));
  }
  [[nodiscard]] std::size_t freeFrames() const { return capacityFrames_ - availableFrames(); }
  [[nodiscard]] bool empty() const { return availableFrames() == 0; }
  [[nodiscard]] bool full() const { return availableFrames() == capacityFrames_; }

  // Counting accessors. Safe to read from UI/status threads; the values are a snapshot.
  [[nodiscard]] std::uint64_t underruns() const { return underruns_.load(std::memory_order_relaxed); }
  [[nodiscard]] std::uint64_t underrunFrames() const {
    return underrunFrames_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t overruns() const { return overruns_.load(std::memory_order_relaxed); }
  [[nodiscard]] std::uint64_t overrunFrames() const {
    return overrunFrames_.load(std::memory_order_relaxed);
  }

  // Producer-side: how many frames the producer has been forced to discard.
  [[nodiscard]] std::uint64_t framesDropped() const {
    return overrunFrames_.load(std::memory_order_relaxed);
  }
  // Consumer-side: how many frames the device had to replace with silence.
  [[nodiscard]] std::uint64_t framesPadded() const {
    return underrunFrames_.load(std::memory_order_relaxed);
  }

  // Test-only reset of the accounting (positions are left alone).
  void resetCounters() {
    underruns_.store(0, std::memory_order_relaxed);
    underrunFrames_.store(0, std::memory_order_relaxed);
    overruns_.store(0, std::memory_order_relaxed);
    overrunFrames_.store(0, std::memory_order_relaxed);
  }

  static std::size_t roundUpPow2(std::size_t v) {
    std::size_t p = 1;
    while (p < v) p <<= 1;
    return p;
  }

 private:
  [[nodiscard]] std::size_t mask() const { return capacityFrames_ - 1; }

  // The single copy path shared by both push forms. `frames` must already fit; this does not check.
  std::size_t writeBlock(const std::int16_t* samples, std::size_t frames) {
    const std::size_t w = writePos_.load(std::memory_order_relaxed);
    const std::size_t start = w & mask();
    const std::size_t first = frames < capacityFrames_ - start ? frames : capacityFrames_ - start;
    const std::size_t second = frames - first;

    const std::size_t samplesFirst = first * channels_;
    for (std::size_t i = 0; i < samplesFirst; ++i) storage_[start * channels_ + i] = samples[i];
    if (second != 0) {
      for (std::size_t i = 0; i < second * channels_; ++i) storage_[i] = samples[samplesFirst + i];
    }

    // Release: publishes the sample writes above to the consumer.
    writePos_.store(w + frames, std::memory_order_release);
    return frames;
  }

  const unsigned channels_;
  const std::size_t capacityFrames_;  // a power of two, >= 1
  std::vector<std::int16_t> storage_;

  // Producer-owned / consumer-owned. 64-bit because they are never wrapped (see the header note).
  alignas(64) std::atomic<std::uint64_t> writePos_{0};
  alignas(64) std::atomic<std::uint64_t> readPos_{0};

  std::atomic<std::uint64_t> underruns_{0};
  std::atomic<std::uint64_t> underrunFrames_{0};
  std::atomic<std::uint64_t> overruns_{0};
  std::atomic<std::uint64_t> overrunFrames_{0};
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

}  // namespace akseq::audio
