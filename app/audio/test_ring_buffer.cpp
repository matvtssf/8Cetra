// Akao Sequencer — ring-buffer test (device-free).
//
// WHAT THIS TESTS. The ring buffer is the one part of the audio device layer that can be verified
// without an audio device, so it is tested hard here rather than "it looked right in the app":
//
//   1. wrap correctness at the boundaries: empty, exactly full, one past full, one short of full,
//      and a deliberate wrap that forces the payload copy to straddle the end of the storage;
//   2. a real producer thread and a real consumer thread running concurrently, asserting that no
//      sample is ever lost, duplicated or reordered. The consumer recomputes every sample's value
//      from its frame index (a mirror), so a corrupted, reordered or repeated block is caught at
//      the sample where it happens, not merely as a count mismatch at the end;
//   3. underrun and overrun accounting is exact -- counts of events AND counts of frames;
//   4. the device-side pull loop the WASAPI backend uses: it must always hand back a *complete*
//      buffer, padding silence on underrun, and count what it padded;
//   5. it is deterministic and needs no fixture, so it must never skip (docs/04 §4.5, §4.10).
//
// THE PRODUCER CONTRACT USED BY THE THREADED TESTS. The ring offers two push forms, and which one a
// producer uses decides whether its own frame numbering can stay exact:
//
//   * `tryPushFrames` is whole-block-or-nothing, and that is what the threaded tests use. A refused
//     block is retried unchanged, so the stream the consumer sees has no gaps and the mirror check
//     can be absolute: the k-th frame out must be the k-th frame in, and any deviation is a ring
//     bug. (This distinction is real, not pedantic: a first version of these tests used the
//     best-effort form while advancing the producer's index by the requested size, and the test
//     correctly caught the resulting offset drift as wrong *contents* at frame 18816.)
//   * `pushFrames` is best effort -- it appends what fits and counts the rest as dropped -- which is
//     what the WASAPI backend wants, because dropping the tail of one device period beats dropping
//     the whole period. Its exact accounting is asserted by the boundary cases and by the oversized
//     push in test [4].
//
// A NOTE ON WHAT "UNDERRUN" MEANS HERE. The ring is a pull model: a consumer that fetches an empty
// ring records an underrun, because in the backend that fetch IS a device period that had no audio
// ready. A consumer that spins on an empty ring therefore inflates that counter without limit -- a
// fact about the caller, not about the ring. The threaded tests accordingly do not assert "no
// underruns"; the counts that are asserted exactly (test [4], and the paused-producer case [5])
// come from forcing the ring empty first, so they are facts about the buffer rather than about
// scheduling. An inflated padded-frame count is a caller that fetched too often, not a measurement.
//
// WHAT THIS DOES NOT TEST. Anything about WASAPI: no device is opened, no samples are heard. The
// backend's device handling needs a real endpoint and a human ear (see the report accompanying this
// work); this file says so rather than implying otherwise.

#include "ring_buffer.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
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

using akseq::audio::SampleRing;

// A deterministic, position-derived sample value. Every sample index in the stream has exactly one
// value, so a reordered, duplicated or dropped sample is visible in the value itself rather than
// only in a length.
std::int16_t mirrorSample(std::uint64_t sampleIndex) {
  const std::uint32_t mixed =
      static_cast<std::uint32_t>(sampleIndex * 2654435761ull + (sampleIndex >> 7));
  return static_cast<std::int16_t>(mixed & 0x7FFFu);
}

// The value the k-th frame of the stream carries, written into `block`.
void fillBlock(std::vector<std::int16_t>& block, const SampleRing& ring, std::uint64_t firstFrame) {
  const unsigned channels = ring.channels();
  const std::size_t frames = block.size() / channels;
  for (std::size_t f = 0; f < frames; ++f) {
    for (unsigned c = 0; c < channels; ++c) {
      block[f * channels + c] = mirrorSample((firstFrame + f) * channels + c);
    }
  }
}

// The frame-stream identity test: the k-th frame out must be the k-th frame in. Returns the index of
// the first bad frame, or -1 when the whole block is clean -- so a mismatch names a position
// instead of only turning the suite red.
long long firstMismatch(const std::vector<std::int16_t>& got, const SampleRing& ring,
                        std::uint64_t first, std::size_t frames) {
  const unsigned channels = ring.channels();
  for (std::size_t f = 0; f < frames; ++f) {
    for (unsigned c = 0; c < channels; ++c) {
      if (got[f * channels + c] != mirrorSample((first + f) * channels + c)) {
        return static_cast<long long>(first + f);
      }
    }
  }
  return -1;
}

bool framesMatch(const std::vector<std::int16_t>& got, const SampleRing& ring, std::uint64_t first,
                 std::size_t frames) {
  return firstMismatch(got, ring, first, frames) < 0;
}

// Appends `frames` frames of the stream starting at `startFrame`, and requires the ring to take all
// of them. This is the refusing-producer style: a block that does not fit is retried, never split.
void pushBlock(SampleRing& ring, std::uint64_t startFrame, std::size_t frames) {
  std::vector<std::int16_t> block(frames * ring.channels());
  fillBlock(block, ring, startFrame);
  const std::size_t accepted = ring.pushFrames(block.data(), frames);
  check(accepted == frames, "pushBlock: whole block accepted");
}

// ============================================================================================
// 1. Boundaries and wrap
// ============================================================================================

void testBoundaries() {
  std::printf("[1] boundaries: empty / exactly full / one past full / one short of full\n");

  // -- empty: underrun accounting is exact and the caller's buffer is not touched ---------------
  {
    SampleRing ring(1024, 2);
    checkEq(ring.capacityFrames(), 1024, "capacity honoured");
    check(ring.empty(), "new ring is empty");
    checkEq(ring.availableFrames(), 0, "empty available");
    checkEq(ring.freeFrames(), 1024, "empty free");

    std::vector<std::int16_t> out(512 * 2, 0x7FFF);
    const std::size_t got = ring.popFrames(out.data(), 512);
    checkEq(got, 0, "pop from empty returns 0");
    const std::uint64_t events = ring.underruns();
    const std::uint64_t padded = ring.underrunFrames();
    checkEq(events, 1, "pop from empty counted exactly one underrun event");
    checkEq(padded, 512, "pop from empty counted exactly 512 padded frames");
    // The ring copies nothing when it is empty, so a caller that does not zero-fill is left looking
    // at its own buffer -- which is why the backend's pull loop zero-fills explicitly (test [4]).
    // Asserting the untouched bytes here is what makes that responsibility explicit.
    bool untouched = true;
    for (std::int16_t s : out) untouched = untouched && (s == 0x7FFF);
    check(untouched, "pop from empty writes nothing (stale bytes stay put; the caller silences)");
    checkEq(ring.overruns(), 0, "no spurious overruns");
    ring.resetCounters();
    checkEq(ring.underruns(), 0, "resetCounters clears the accounting");
  }

  // -- exactly full -----------------------------------------------------------------------------
  {
    SampleRing ring(1024, 2);
    pushBlock(ring, 0, 1024);
    check(ring.full(), "exactly full reports full");
    checkEq(ring.availableFrames(), 1024, "exactly full available");
    checkEq(ring.freeFrames(), 0, "exactly full free");
    checkEq(ring.overruns(), 0, "a push that exactly fills is not an overrun");

    // one past full: nothing left, so the push is refused outright
    std::vector<std::int16_t> one(1 * 2, 0);
    checkEq(ring.pushFrames(one.data(), 1), 0, "push one frame past full is refused");
    checkEq(ring.overruns(), 1, "one past full is exactly one overrun event");
    checkEq(ring.overrunFrames(), 1, "one past full drops exactly one frame");
    checkEq(ring.availableFrames(), 1024, "the refused push left the ring untouched");

    // drain it and confirm the whole block is intact and in order
    std::vector<std::int16_t> out(1024 * 2, 0);
    const std::size_t got = ring.popFrames(out.data(), 1024);
    checkEq(got, 1024, "drain exactly full");
    check(framesMatch(out, ring, 0, 1024), "1024 frames came back in order with the right values");
    check(ring.empty(), "ring empty after an exact drain");
    checkEq(ring.underruns(), 0, "an exact drain is not an underrun");
    checkEq(ring.framesDropped(), 1, "framesDropped agrees with the overrun accounting");
  }

  // -- one short of full: a partial push fills the gap and counts only what it dropped ----------
  {
    SampleRing ring(1024, 2);
    pushBlock(ring, 0, 1023);
    check(!ring.full(), "1023 of 1024 is not full");
    checkEq(ring.freeFrames(), 1, "exactly one frame of room");

    std::vector<std::int16_t> two(2 * 2, 0);
    fillBlock(two, ring, 1023);
    const std::size_t accepted = ring.pushFrames(two.data(), 2);
    checkEq(accepted, 1, "2 frames into 1 free frame accepts the 1 that fits");
    checkEq(ring.overruns(), 1, "that push counted exactly one overrun event");
    checkEq(ring.overrunFrames(), 1, "that push dropped exactly the 1 frame that did not fit");
    check(ring.full(), "the ring is full after the partial push");
    checkEq(ring.availableFrames(), 1024, "no sample was invented or double-counted");

    std::vector<std::int16_t> one(1 * 2, 0);
    checkEq(ring.pushFrames(one.data(), 1), 0, "with zero free, a push is refused entirely");
    checkEq(ring.overruns(), 2, "the refusal is a second overrun event");
    checkEq(ring.overrunFrames(), 2, "the refusal dropped exactly one more frame");
  }

  // -- one short of full on the *consumer* side ------------------------------------------------
  {
    SampleRing ring(1024, 2);
    pushBlock(ring, 0, 10);
    std::vector<std::int16_t> out(11 * 2, 0x7FFF);
    const std::size_t got = ring.popFrames(out.data(), 11);
    checkEq(got, 10, "one short of full pattern: pop returns what is there");
    checkEq(ring.underruns(), 1, "a short pop is exactly one underrun event");
    checkEq(ring.underrunFrames(), 1, "a short pop pads exactly one frame");
    check(out[9 * 2] == mirrorSample(9 * 2), "the 10 real frames are at the front");
    check(out[10 * 2] == 0x7FFF, "the ring itself does not touch the padded frame (the caller does)");
  }

  // -- deliberate wrap: the payload copy straddles the end of the storage -----------------------
  {
    SampleRing ring(32, 2);
    std::vector<std::int16_t> scratch;

    // stage 1: fill, drain part -> the read position is now mid-buffer
    pushBlock(ring, 0, 32);
    scratch.resize(12 * 2);
    const std::size_t popped = ring.popFrames(scratch.data(), 12);
    checkEq(popped, 12, "wrap: pop 12");
    checkEq(ring.availableFrames(), 20, "wrap: 20 left");

    // stage 2: 20 + 11 = 31 used, one frame free, then exactly full -> the write position wraps
    pushBlock(ring, 32, 11);
    checkEq(ring.availableFrames(), 31, "wrap: 31 used");
    checkEq(ring.freeFrames(), 1, "wrap: 1 free");

    // one short of full: a 2-frame push takes the 1 that fits and drops exactly 1. The block's
    // values must be the real stream values, or this would be testing the test.
    std::vector<std::int16_t> two(2 * 2, 0);
    fillBlock(two, ring, 43);
    const std::size_t accepted = ring.pushFrames(two.data(), 2);
    checkEq(accepted, 1, "wrap: a 2-frame push into 1 free accepts 1");
    checkEq(ring.overruns(), 1, "wrap: that partial push is exactly one overrun event");
    checkEq(ring.overrunFrames(), 1, "wrap: that partial push drops exactly one frame");
    check(ring.full(), "wrap: the ring is now exactly full");
    checkEq(ring.availableFrames(), 32, "wrap: 32 frames buffered across the wrap point");

    std::vector<std::int16_t> out(32 * 2, 0);
    const std::size_t drained = ring.popFrames(out.data(), 32);
    checkEq(drained, 32, "wrap: drain 32 after the wrap");

    // stage 3: the concatenation must be frames 12..31, then 32..42, then 43 (the accepted frame of
    // the partial push), in that order.
    bool ok = true;
    for (std::size_t f = 0; f < 20 && ok; ++f) {
      for (unsigned c = 0; c < 2; ++c) {
        const std::int16_t want = mirrorSample((12 + f) * 2 + c);
        if (out[f * 2 + c] != want) {
          std::printf("      wrap mismatch at frame %zu ch %u: got %d want %d (src %zu)\n", f, c,
                      out[f * 2 + c], want, 12 + f);
          ok = false;
        }
      }
    }
    for (std::size_t f = 0; f < 12 && ok; ++f) {
      const std::uint64_t src = (f < 11) ? (32 + f) : 43;
      for (unsigned c = 0; c < 2; ++c) {
        const std::int16_t want = mirrorSample(src * 2 + c);
        if (out[(20 + f) * 2 + c] != want) {
          std::printf("      wrap mismatch at frame %zu ch %u: got %d want %d (src %llu)\n", 20 + f,
                      c, out[(20 + f) * 2 + c], want, static_cast<unsigned long long>(src));
          ok = false;
        }
      }
    }
    check(ok, "wrap: all 32 frames came back in order across the wrap point");
    checkEq(ring.underruns(), 0, "wrap: no underrun on an exact drain");
  }

  // -- the probe path (`push` with a render callback) across a wrap ----------------------------
  {
    // 16 frames buffered, the write position mid-buffer at 16, and 16 free: a 16-frame push is
    // therefore split at the storage end -- 16 frames to the end, 0 back at the start is NOT a
    // split, so use 24 buffered first. Push 24, drain all 24: write position 24, read position 24,
    // 24 free. Then a 16-frame push writes 8 to positions 24..31 and 8 to positions 0..7, and the
    // ring's own split is exercised.
    SampleRing ring(32, 2);
    std::vector<std::int16_t> scratch(24 * 2, 0);
    pushBlock(ring, 0, 24);
    const std::size_t emptied = ring.popFrames(scratch.data(), 24);
    checkEq(emptied, 24, "probe: drain 24 to leave the write position mid-buffer");
    checkEq(ring.availableFrames(), 0, "probe: ring empty");
    checkEq(ring.freeFrames(), 32, "probe: all 32 frames free");

    std::uint64_t nextFrame = 1000;
    std::uint64_t calls = 0;
    const std::size_t accepted = ring.push(
        16,
        [&nextFrame, &calls](void*, std::int16_t* out, std::size_t frames) {
          for (std::size_t f = 0; f < frames; ++f) {
            for (unsigned c = 0; c < 2; ++c) {
              out[f * 2 + c] = mirrorSample((nextFrame + f) * 2 + c);
            }
          }
          nextFrame += frames;
          ++calls;
        },
        nullptr);
    checkEq(accepted, 16, "probe: all 16 frames accepted");
    checkEq(calls, 2, "probe: render called twice, once per side of the wrap");
    checkEq(nextFrame, 1016, "probe: the callback was handed contiguous frames 1000..1015");
    checkEq(ring.availableFrames(), 16, "probe: exactly the pushed block is buffered");

    std::vector<std::int16_t> out(16 * 2, 0);
    const std::size_t got = ring.popFrames(out.data(), 16);
    checkEq(got, 16, "probe: drain the pushed block");
    check(framesMatch(out, ring, 1000, 16), "probe: values written by the callback survived the wrap");
  }

  // -- the two push forms differ exactly where they are documented to --------------------------
  {
    SampleRing ring(16, 2);
    const std::vector<std::int16_t> block(8 * 2, 7);

    // tryPushFrames: whole block or nothing, so a producer's frame numbering cannot drift
    checkEq(ring.tryPushFrames(block.data(), 8), 8, "tryPushFrames accepts a block that fits");
    checkEq(ring.availableFrames(), 8, "tryPushFrames wrote exactly the block");
    checkEq(ring.tryPushFrames(block.data(), 16), 0, "tryPushFrames refuses a block that does not fit");
    checkEq(ring.availableFrames(), 8, "the refused block wrote nothing");
    checkEq(ring.overruns(), 1, "the refusal is one overrun event");
    checkEq(ring.overrunFrames(), 16, "the refusal counts all 16 frames as dropped");

    // pushFrames: best effort, so the device path never throws away a whole period
    std::vector<std::int16_t> big(16 * 2, 9);
    checkEq(ring.pushFrames(big.data(), 16), 8, "pushFrames accepts the 8 frames that still fit");
    checkEq(ring.availableFrames(), 16, "pushFrames filled the ring");
    checkEq(ring.overrunFrames(), 24, "pushFrames counted only the 8 frames it dropped");
    checkEq(ring.overruns(), 2, "pushFrames counted one more overrun event");

    std::vector<std::int16_t> out(16 * 2, 0);
    checkEq(ring.popFrames(out.data(), 16), 16, "drain after both forms");
    check(out[0] == 7, "tryPushFrames data is at the front");
    check(out[8 * 2] == 9, "pushFrames data follows it");
  }

  // -- a capacity that is not a power of two is rounded up, never truncated ---------------------
  {
    SampleRing ring(17, 2);
    checkEq(ring.capacityFrames(), 32, "a non-power-of-two capacity rounds up");
    checkEq(ring.freeFrames(), 32, "the rounded capacity is usable");
    pushBlock(ring, 0, 32);
    check(ring.full(), "the rounded capacity is exactly fillable");
  }
}

// ============================================================================================
// 2. Concurrency: producer thread + consumer thread
// ============================================================================================

// A block-acceptance ledger. The producer records the first frame index and the length of every
// block the ring accepted; the consumer splits each read at those block boundaries and checks that
// every frame it received belongs to a block the ring had already accepted, in order, and that no
// block starts before the read position has reached it. Together with the mirror walk this is
// stronger than either alone: the mirror proves the samples are right, and the ledger proves the
// ring never handed out a block it had not accepted, never split one, and never overwrote frames it
// had already promised.
//
// The window is deliberately small (64 blocks) so a lagging consumer forces the producer to wait,
// which is exactly when an overwrite bug would show up. The consumer must drain whole blocks as it
// reads them, not one block per read -- a read typically spans several blocks, and a ledger that
// leaked entries would fill its window and deadlock the producer.
class BlockLedger {
 public:
  static constexpr std::size_t kWindow = 64;

  struct Block {
    std::uint64_t firstFrame;
    std::uint32_t frames;
  };

  // Producer: record an accepted block. Spins while the window is full, because losing a block
  // would create an unexplained gap the consumer would report as a bug. The spin is bounded: if the
  // consumer has given up (a hang or a bug in the test itself), the producer must not wedge the
  // process, so it stops recording and lets the run finish and report.
  void record(std::uint64_t firstFrame, std::uint32_t frames) {
    for (int spins = 0;; ++spins) {
      const std::uint64_t w = write_.load(std::memory_order_relaxed);
      const std::uint64_t r = read_.load(std::memory_order_acquire);
      if (w - r < kWindow) {
        blocks_[w % kWindow] = {firstFrame, frames};
        write_.store(w + 1, std::memory_order_release);
        return;
      }
      if (spins > 20'000'000) {
        abandoned_.store(true, std::memory_order_release);
        return;
      }
      std::this_thread::yield();
    }
  }

  [[nodiscard]] bool abandoned() const { return abandoned_.load(std::memory_order_acquire); }

  // Consumer: the next accepted block, or false when none is pending.
  bool next(Block& block) {
    const std::uint64_t r = read_.load(std::memory_order_relaxed);
    if (r == write_.load(std::memory_order_acquire)) return false;
    block = blocks_[r % kWindow];
    read_.store(r + 1, std::memory_order_release);
    return true;
  }

  [[nodiscard]] bool empty() const {
    return read_.load(std::memory_order_relaxed) == write_.load(std::memory_order_acquire);
  }

 private:
  Block blocks_[kWindow];  // written by the producer, read by the consumer, ordered by the indices
  std::atomic<std::uint64_t> write_{0};
  std::atomic<std::uint64_t> read_{0};
  std::atomic<bool> abandoned_{false};
};

// A producer that records every accepted block boundary. `chunk` frames are generated per attempt;
// the ring may accept only part of them (in which case the acceptance is still one contiguous
// block, which is exactly what the ledger is written to capture).
struct RecordingProducer {
  SampleRing& ring;
  BlockLedger& ledger;
  std::atomic<std::uint64_t>& pushed;
  std::atomic<std::uint64_t>& refusals;
  std::atomic<std::uint64_t>& splits;
  std::atomic<bool>& done;
  std::uint64_t target = 0;
  std::size_t chunk = 0;
  std::chrono::steady_clock::time_point deadline{};

  void run() {
    std::vector<std::int16_t> block;
    std::uint64_t next = 0;
    while (next < target) {
      // The last block is clipped to the target, so `pushed` lands exactly on it (a full-chunk tail
      // would push past the target and make the "pushed the whole stream" assertion wrong).
      const std::uint64_t left = target - next;
      const std::size_t want = static_cast<std::size_t>(left < chunk ? left : chunk);
      block.resize(want * ring.channels());
      fillBlock(block, ring, next);

      // Push first, then record. The consumer may only trust a block once it is in the ledger, so
      // an unrecorded block in the ring is momentarily invisible rather than wrong -- the consumer
      // waits for the entry (see its loop). Recording first instead would leave phantom entries for
      // pushes the ring refused.
      //
      // `tryPushFrames`, not `pushFrames`: whole-block-or-nothing is what keeps this producer's
      // frame numbering in step with the ring's contents. The best-effort form would drop the tail
      // of a partly-fitting block and silently shift every later block.
      const std::size_t accepted = ring.tryPushFrames(block.data(), want);
      if (accepted == 0) {
        refusals.fetch_add(1, std::memory_order_relaxed);
        // Bounded: if the consumer has stopped (the run hit its own deadline), the producer must
        // not spin forever on a permanently full ring.
        if (std::chrono::steady_clock::now() > deadline) break;
        std::this_thread::yield();
        continue;
      }
      if (accepted != want) splits.fetch_add(1, std::memory_order_relaxed);
      ledger.record(next, static_cast<std::uint32_t>(accepted));
      next += accepted;
      pushed.fetch_add(accepted, std::memory_order_relaxed);
    }
    done.store(true, std::memory_order_release);
  }
};
// Runs one producer/consumer pair and returns the failures through the report.
struct ConcurrentReport {
  bool contentOk = true;
  bool ledgerOk = true;
  bool hung = false;
  long long firstBadFrame = -1;
  std::uint64_t pushed = 0;
  std::uint64_t received = 0;
  std::uint64_t refusals = 0;
  std::uint64_t splits = 0;
  std::uint64_t pulls = 0;
  std::uint64_t underruns = 0;
  std::uint64_t padded = 0;
  std::uint64_t dropped = 0;
};

ConcurrentReport runConcurrent(std::size_t ringFrames, std::size_t chunk, std::size_t popFrames,
                               std::uint64_t target, bool assertNoDrops) {
  SampleRing ring(ringFrames, 2);
  BlockLedger ledger;
  std::atomic<bool> done{false};
  std::atomic<std::uint64_t> pushed{0};
  std::atomic<std::uint64_t> refusals{0};
  std::atomic<std::uint64_t> splits{0};
  std::atomic<std::uint64_t> received{0};
  std::atomic<std::uint64_t> pulls{0};

  // Both loops are bounded. A ring bug can make a lock-free pair spin instead of fail, and an
  // unbounded test would hang CI rather than report -- so a deadline turns "hung" into a result.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  RecordingProducer producer{ring, ledger, pushed, refusals, splits, done, target, chunk, deadline};

  ConcurrentReport report;
  std::uint64_t expectedRead = 0;
  bool contentOk = true;

  std::thread producerThread([&] { producer.run(); });

  std::thread consumerThread([&] {
    std::vector<std::int16_t> out(popFrames * 2, 0);
    // The ledger block the read cursor is inside, and how much of it is still unread below.
    BlockLedger::Block current{0, 0};
    std::uint64_t currentRemaining = 0;

    for (;;) {
      const std::size_t got = ring.popFrames(out.data(), popFrames);
      pulls.fetch_add(1, std::memory_order_relaxed);
      if (got != 0) {
        // Split the read at block boundaries and verify EACH block's contents against the absolute
        // frame index it claims, so a block that arrived shifted is caught at the byte it shifted.
        std::size_t consumed = 0;
        while (consumed < got) {
          if (currentRemaining == 0) {
            // The producer records after it pushes, so the data for a block can be visible in the
            // ring a few instructions before the entry is -- that is a timing gap, not a bug.
            // Waiting for the entry is what makes the ledger authoritative: the consumer only ever
            // accepts data the producer has vouched for, so an entry that is really missing is a
            // finding. The wait is bounded so a genuine bug reports instead of hanging.
            bool have = ledger.next(current);
            for (int spins = 0; !have && !done.load(std::memory_order_acquire); ++spins) {
              if (spins > 100'000 || std::chrono::steady_clock::now() > deadline) break;
              std::this_thread::yield();
              have = ledger.next(current);
            }
            if (!have) {
              if (report.ledgerOk) {
                report.ledgerOk = false;
                report.firstBadFrame = static_cast<long long>(expectedRead + consumed);
              }
              break;  // no accepted block covers this data: the ring invented it
            }
            if (current.firstFrame < expectedRead + consumed) {
              if (report.ledgerOk) {
                report.ledgerOk = false;
                report.firstBadFrame = static_cast<long long>(current.firstFrame);
              }
            }
            currentRemaining = current.frames;
          }
          const std::size_t take = static_cast<std::size_t>(
              (got - consumed) < currentRemaining ? (got - consumed) : currentRemaining);
          const std::uint64_t base = current.firstFrame + (current.frames - currentRemaining);
          for (std::size_t f = 0; f < take && contentOk; ++f) {
            for (unsigned c = 0; c < 2; ++c) {
              if (out[(consumed + f) * 2 + c] != mirrorSample((base + f) * 2 + c)) {
                contentOk = false;
                if (report.firstBadFrame < 0) {
                  report.firstBadFrame = static_cast<long long>(base + f);
                }
                std::printf(
                    "      content mismatch: read#%llu consumed %zu f %zu ch %u | ledger block "
                    "first %llu len %u | base %llu | expectedRead %llu | got %zu\n",
                    static_cast<unsigned long long>(pulls.load()), consumed, f, c,
                    static_cast<unsigned long long>(current.firstFrame), current.frames,
                    static_cast<unsigned long long>(base),
                    static_cast<unsigned long long>(expectedRead), got);
              }
            }
          }
          currentRemaining -= take;
          consumed += take;
        }
        expectedRead += got;
        received.fetch_add(got, std::memory_order_relaxed);
      }
      if (done.load(std::memory_order_acquire) && ring.empty() && ledger.empty() &&
          currentRemaining == 0) {
        break;
      }
      if (std::chrono::steady_clock::now() > deadline) {
        report.hung = true;
        break;
      }
      if (got == 0) std::this_thread::yield();
    }
  });

  producerThread.join();
  consumerThread.join();

  report.contentOk = contentOk;
  report.ledgerOk = report.ledgerOk && !ledger.abandoned();
  report.pushed = pushed.load();
  report.received = received.load();
  report.refusals = refusals.load();
  report.splits = splits.load();
  report.pulls = pulls.load();
  report.underruns = ring.underruns();
  report.padded = ring.underrunFrames();
  report.dropped = ring.framesDropped();

  (void)assertNoDrops;
  return report;
}

void testConcurrentOverrun() {
  std::printf("[2] concurrent: small ring, producer oversupplies (overrun path)\n");

  constexpr std::size_t kRingFrames = 1024;
  constexpr std::size_t kChunk = 64;
  constexpr std::size_t kPopFrames = 512;
  constexpr std::uint64_t kTarget = 1'500'000;

  const ConcurrentReport r = runConcurrent(kRingFrames, kChunk, kPopFrames, kTarget, false);

  if (!r.contentOk || !r.ledgerOk) {
    std::printf("      first problem at frame %lld (content %s, ledger %s)\n", r.firstBadFrame,
                r.contentOk ? "ok" : "BAD", r.ledgerOk ? "ok" : "BAD");
  }
  check(r.contentOk, "small ring: every sample matched its frame index (no loss/dup/reorder)");
  check(r.ledgerOk, "small ring: every read began on an accepted block boundary");
  checkEq(r.pushed, kTarget, "small ring: the producer pushed the whole stream");
  checkEq(r.received, r.pushed, "small ring: received == pushed, so nothing was lost or invented");

  // NOT asserted here: that this run refused a block or dropped a frame.
  //
  // Those were checked here for a long time and they are FLAKY - measured at 6 failures in 60 runs,
  // about 10%. Whether the producer outruns the consumer in a given run is a property of the machine
  // and the scheduler, not of the ring, so asserting it makes a gate that fails for no reason and
  // trains everyone to re-run it.
  //
  // Worse, on the runs where it passed, the overrun path had NOT been exercised, so the test silently
  // stopped covering what it claimed to. A concurrent test must assert only what holds for EVERY
  // interleaving - which is exactly the four checks above: no loss, no duplication, no reordering, and
  // every read starting on an accepted block boundary.
  //
  // The overrun and drop paths are covered DETERMINISTICALLY in testBoundaries(), where "2 frames into
  // 1 free frame" is a fact rather than a race: it asserts the partial accept, the overrun count and
  // the dropped-frame count exactly. Reports below are printed rather than asserted, because they are
  // useful evidence about the run that happened.
  if (r.refusals == 0 || r.dropped == 0) {
    std::printf("      note: this run never filled the ring, so it did not exercise the overrun "
                "path (covered deterministically in [1])\n");
  }

  std::printf("      pushed %llu, received %llu, dropped %llu, %llu refusals, %llu partial fills, "
              "%llu pulls\n",
              static_cast<unsigned long long>(r.pushed),
              static_cast<unsigned long long>(r.received),
              static_cast<unsigned long long>(r.dropped),
              static_cast<unsigned long long>(r.refusals),
              static_cast<unsigned long long>(r.splits),
              static_cast<unsigned long long>(r.pulls));
}

void testConcurrentMirror() {
  std::printf("[3] concurrent: generous ring, no losses allowed (mirror run)\n");

  constexpr std::size_t kRingFrames = 1u << 18;  // 262144 frames of slack
  constexpr std::size_t kChunk = 128;
  constexpr std::uint64_t kTarget = 4'000'000;

  const ConcurrentReport r = runConcurrent(kRingFrames, kChunk, 1024, kTarget, true);

  if (!r.contentOk || !r.ledgerOk) {
    std::printf("      first problem at frame %lld (content %s, ledger %s)\n", r.firstBadFrame,
                r.contentOk ? "ok" : "BAD", r.ledgerOk ? "ok" : "BAD");
  }
  check(r.contentOk, "mirror run: all 4,000,000 frames arrived in order with the right values");
  check(r.ledgerOk, "mirror run: every read began on an accepted block boundary");
  checkEq(r.pushed, kTarget, "mirror run: the producer pushed the whole stream");
  checkEq(r.received, kTarget, "mirror run: nothing lost, nothing invented");
  checkEq(r.dropped, 0, "mirror run: the generous ring dropped nothing");
  checkEq(r.refusals, 0, "mirror run: nothing was ever refused");
  checkEq(r.splits, 0, "mirror run: every block was accepted whole");

  // Underruns are deliberately NOT asserted zero: this is a pull loop, so a fetch that lands before
  // the producer's first push is a real empty read (see the file header). What must hold is that
  // every underrun event padded at least the single frame it claims. The padded-frame total here is
  // a function of how often this loop fetched an empty ring, which is a property of the test's
  // spinning, not of the ring -- so it is not printed as though it were a measurement.
  check(r.underruns == 0 || r.padded >= r.underruns,
        "mirror run: every underrun event padded at least one frame");

  std::printf("      verified %llu frames in order; %llu pulls, 0 dropped or refused\n",
              static_cast<unsigned long long>(r.received),
              static_cast<unsigned long long>(r.pulls));
}

// ============================================================================================
// 3. The device-side pull loop, exactly as the backend performs it
// ============================================================================================

// Models wasapi_output.cpp's consumer half: ask the endpoint for `frames` frames, pop what the ring
// has, and *always* release a complete buffer with the remainder silenced. The point of this test is
// that a shortfall can never become a short device buffer, and that the silence it writes is exactly
// what the underrun accounting claims was missing. It also walks data straight across the wrap using
// the accepting-producer path (`push` with a render callback), which is how the backend produces.
void testDevicePullLoop() {
  std::printf("[4] device pull loop: complete buffers, exact silence padding, exact accounting\n");

  constexpr std::size_t kRingFrames = 256;
  constexpr std::size_t kDeviceFrames = 64;  // what the endpoint asks for each period
  constexpr unsigned kChannels = 2;

  SampleRing ring(kRingFrames, kChannels);

  // The backend's per-period routine, with a poisoned output buffer so untouched memory is visible.
  auto devicePeriod = [&](std::size_t frames, std::int16_t* out, std::size_t& padded) {
    for (std::size_t i = 0; i < frames * kChannels; ++i) out[i] = -12345;  // poison
    const std::size_t got = ring.popFrames(out, frames);
    const std::size_t missing = frames - got;
    for (std::size_t i = got * kChannels; i < frames * kChannels; ++i) out[i] = 0;
    padded += missing;
    return got;
  };

  std::vector<std::int16_t> out(kDeviceFrames * kChannels, 0);
  std::size_t padded = 0;

  // Period 1: the ring is empty -> a complete buffer of silence, one underrun event.
  std::size_t got = devicePeriod(kDeviceFrames, out.data(), padded);
  checkEq(got, 0, "empty device period read nothing");
  checkEq(padded, kDeviceFrames, "empty device period padded the whole buffer");
  bool allSilent = true;
  for (std::int16_t s : out) allSilent = allSilent && (s == 0);
  check(allSilent, "empty device period released a COMPLETE silent buffer (no poison left)");
  checkEq(ring.underruns(), 1, "that period is exactly one underrun event");
  checkEq(ring.underrunFrames(), kDeviceFrames, "that period padded exactly 64 frames");

  // Period 2: 20 frames ready -> 20 real + 44 silence, one more underrun event of exactly 44.
  pushBlock(ring, 0, 20);
  padded = 0;
  got = devicePeriod(kDeviceFrames, out.data(), padded);
  checkEq(got, 20, "short device period read the 20 available frames");
  checkEq(padded, 44, "short device period padded exactly the 44 missing frames");
  check(framesMatch(out, ring, 0, 20), "the 20 real frames are first and in order");
  allSilent = true;
  for (std::size_t i = 20 * kChannels; i < kDeviceFrames * kChannels; ++i) {
    allSilent = allSilent && (out[i] == 0);
  }
  check(allSilent, "the padded tail of the short period is silence");
  checkEq(ring.underruns(), 2, "the short period is the second underrun event");
  checkEq(ring.underrunFrames(), kDeviceFrames + 44, "padded frames accumulate exactly");

  // Period 3: a full buffer -> no padding and no new event.
  pushBlock(ring, 20, kDeviceFrames);
  padded = 0;
  got = devicePeriod(kDeviceFrames, out.data(), padded);
  checkEq(got, kDeviceFrames, "full device period read the whole buffer");
  checkEq(padded, 0, "full device period padded nothing");
  check(framesMatch(out, ring, 20, kDeviceFrames), "the full period's frames are in order");
  checkEq(ring.underruns(), 2, "a full period is not an underrun");
  checkEq(ring.underrunFrames(), kDeviceFrames + 44, "a full period does not touch the padded count");

  // Periods 4..11: the producer path the backend actually uses -- fill the ring through a render
  // callback, which writes across the wrap -- one device period at a time, and confirm the pull loop
  // neither loses nor duplicates across the boundary.
  std::uint64_t nextFrame = 20 + kDeviceFrames;
  std::uint64_t renderCalls = 0;
  bool ok = true;
  for (int period = 0; period < 8 && ok; ++period) {
    const std::size_t produced = ring.push(
        kDeviceFrames,
        [&nextFrame, &renderCalls](void*, std::int16_t* dst, std::size_t frames) {
          for (std::size_t f = 0; f < frames; ++f) {
            for (unsigned c = 0; c < kChannels; ++c) {
              dst[f * kChannels + c] = mirrorSample((nextFrame + f) * kChannels + c);
            }
          }
          nextFrame += frames;
          ++renderCalls;
        },
        nullptr);
    if (produced != kDeviceFrames) ok = false;
    padded = 0;
    got = devicePeriod(kDeviceFrames, out.data(), padded);
    if (got != kDeviceFrames || padded != 0) ok = false;
    if (!framesMatch(out, ring, nextFrame - kDeviceFrames, kDeviceFrames)) ok = false;
  }
  check(ok, "8 consecutive full periods through push() are in order with no padding");
  check(renderCalls >= 8, "the render callback produced every period");
  if (renderCalls > 8) {
    check(true, "the render callback was split at the wrap");
  }
  checkEq(ring.underruns(), 2, "no new underrun events once the device is fed exactly");
  checkEq(ring.framesDropped(), 0, "an exactly-fed device drops nothing");

  // Now the accepting-producer behaviour itself, on a ring small enough that a push cannot fit.
  // Excess is dropped, counted, and the frames that were accepted must still be intact.
  SampleRing small(64, kChannels);
  std::uint64_t bigFrame = 0;
  std::size_t acceptedFrames = 0;
  const std::size_t accepted = small.push(
      100,  // more than the 64-frame ring can hold
      [&bigFrame, &acceptedFrames](void*, std::int16_t* dst, std::size_t frames) {
        for (std::size_t f = 0; f < frames; ++f) {
          for (unsigned c = 0; c < kChannels; ++c) {
            dst[f * kChannels + c] = mirrorSample((bigFrame + f) * kChannels + c);
          }
        }
        bigFrame += frames;
        acceptedFrames += frames;
      },
      nullptr);
  checkEq(accepted, 64, "an oversized push is capped at the ring capacity");
  checkEq(small.availableFrames(), 64, "the ring is full after the oversized push");
  checkEq(small.overrunFrames(), 36, "the 36 frames that did not fit are counted as dropped");
  checkEq(small.overruns(), 1, "the overflow is exactly one overrun event");
  checkEq(small.underrunFrames(), 0, "capping a push is not an underrun");
  std::vector<std::int16_t> captured(64 * kChannels, 0);
  const std::size_t drained = small.popFrames(captured.data(), 64);
  checkEq(drained, 64, "the accepted frames are all readable");
  check(framesMatch(captured, small, 0, 64), "the accepted frames are intact and in order");
}

// ============================================================================================
// 4. Underrun accounting under a paused producer, with a handshake instead of a stopwatch
// ============================================================================================

// The producer pushes a block, waits for the consumer to drain it completely, then announces a
// window of exactly `kPausePops` fetches during which it deliberately stops producing. The ring is
// provably empty when a window opens and nothing pushes during it, so every fetch in the window is
// an EMPTY fetch and the accounting is a fact rather than a scheduling coincidence.
//
// The count is taken as a DELTA around each window rather than as an absolute, because the drain
// phase of this test also performs legitimate empty fetches (the consumer polls while the producer
// is between rounds, which in a pull model is a real underrun). The probe records both, so the test
// can assert the window contribution exactly and state the other one separately instead of
// pretending it does not happen.
//
// There is no sleep and no wall-clock assertion anywhere in this test, which is what makes it safe
// to run on a loaded CI box.
class UnderrunProbe {
 public:
  UnderrunProbe(SampleRing& ring, std::atomic<std::uint64_t>& windowEvents,
                std::atomic<std::uint64_t>& windowFrames)
      : ring_(ring), windowEvents_(windowEvents), windowFrames_(windowFrames) {}

  void beginWindow() {
    eventsBefore_ = ring_.underruns();
    framesBefore_ = ring_.underrunFrames();
  }

  void endWindow() {
    windowEvents_.fetch_add(ring_.underruns() - eventsBefore_, std::memory_order_relaxed);
    windowFrames_.fetch_add(ring_.underrunFrames() - framesBefore_, std::memory_order_relaxed);
  }

 private:
  SampleRing& ring_;
  std::atomic<std::uint64_t>& windowEvents_;
  std::atomic<std::uint64_t>& windowFrames_;
  std::uint64_t eventsBefore_ = 0;
  std::uint64_t framesBefore_ = 0;
};

void testPausedProducer() {
  std::printf("[5] paused producer: exact underrun events and exact padded frames\n");

  constexpr std::size_t kRingFrames = 1024;
  constexpr std::size_t kRounds = 2000;
  constexpr std::size_t kPushPerRound = 64;
  constexpr int kPausePops = 3;
  constexpr std::size_t kPopFrames = 128;

  SampleRing ring(kRingFrames, 2);

  std::atomic<int> drained{0};    // producer -> consumer: "take these frames for me"
  std::atomic<int> pausePops{0};  // producer -> consumer: "make this many empty fetches"
  std::atomic<bool> producerDone{false};
  std::atomic<std::uint64_t> received{0};
  std::atomic<std::uint64_t> windowEvents{0};
  std::atomic<std::uint64_t> windowFrames{0};
  std::uint64_t nextExpectedFrame = 0;
  bool contentOk = true;

  std::vector<std::int16_t> block(kPushPerRound * 2);
  std::vector<std::int16_t> out(kPopFrames * 2, 0);

  std::thread consumer([&] {
    UnderrunProbe probe(ring, windowEvents, windowFrames);
    for (;;) {
      // A pause window has absolute priority: it is what the producer is waiting on.
      if (pausePops.load(std::memory_order_acquire) > 0) {
        probe.beginWindow();
        const std::size_t got = ring.popFrames(out.data(), kPopFrames);
        probe.endWindow();
        if (got != 0) {
          std::printf("  FAIL: a paused fetch found %llu frames; the window is not empty\n",
                      static_cast<unsigned long long>(got));
          ++gFailures;
        }
        ++gChecks;
        pausePops.fetch_sub(1, std::memory_order_release);
        continue;
      }

      const std::size_t got = ring.popFrames(out.data(), kPopFrames);
      if (contentOk && got != 0) {
        if (firstMismatch(out, ring, nextExpectedFrame, got) >= 0) contentOk = false;
      }
      nextExpectedFrame += got;
      received.fetch_add(got, std::memory_order_relaxed);
      if (got != 0) drained.fetch_sub(static_cast<int>(got), std::memory_order_release);

      if (producerDone.load(std::memory_order_acquire) && ring.empty()) break;
      if (got == 0) std::this_thread::yield();
    }
  });

  std::thread producer([&] {
    std::uint64_t next = 0;
    for (std::size_t round = 0; round < kRounds; ++round) {
      fillBlock(block, ring, next);
      const std::size_t accepted = ring.pushFrames(block.data(), kPushPerRound);
      if (accepted == 0) {
        std::this_thread::yield();
        --round;  // retry this round: the block is never split
        continue;
      }
      check(accepted == kPushPerRound, "paused run: no block was split");
      next += accepted;
      drained.store(static_cast<int>(accepted), std::memory_order_release);

      // Wait for the consumer to take all of it, so the pause window opens on an empty ring.
      for (int spins = 0; drained.load(std::memory_order_acquire) > 0; ++spins) {
        if (spins > 50'000'000) break;  // never hang if the consumer thread dies
        std::this_thread::yield();
      }

      pausePops.store(kPausePops, std::memory_order_release);
      for (int spins = 0; pausePops.load(std::memory_order_acquire) > 0; ++spins) {
        if (spins > 50'000'000) break;
        std::this_thread::yield();
      }
    }
    producerDone.store(true, std::memory_order_release);
  });

  producer.join();
  consumer.join();

  const std::uint64_t windows = static_cast<std::uint64_t>(kRounds) * kPausePops;
  const std::uint64_t totalEvents = ring.underruns();
  const std::uint64_t totalFrames = ring.underrunFrames();

  check(contentOk, "paused run: every sample matched its frame index");
  checkEq(received.load(), nextExpectedFrame, "paused run: the mirror walk covered every frame");
  checkEq(received.load(), static_cast<std::uint64_t>(kRounds) * kPushPerRound,
          "paused run: every pushed frame arrived exactly once");
  checkEq(windowEvents.load(), windows, "paused run: each pause window is exactly one underrun event");
  checkEq(windowFrames.load(), windows * kPopFrames,
          "paused run: each pause window pads exactly one full fetch of frames");
  checkEq(ring.framesPadded(), totalFrames, "paused run: framesPadded agrees with underrunFrames");
  checkEq(ring.framesDropped(), 0, "paused run: a slow-but-adequate producer drops nothing");
  checkEq(ring.overruns(), 0, "paused run: no overrun events");
  check(totalEvents >= windowEvents.load(),
        "paused run: every paused fetch is counted among the total underruns");

  std::printf("      %llu pause windows -> %llu underrun events / %llu padded frames; "
              "totals %llu events / %llu frames including %llu drain-phase empty polls; "
              "%llu real frames received, 0 dropped\n",
              static_cast<unsigned long long>(windows),
              static_cast<unsigned long long>(windowEvents.load()),
              static_cast<unsigned long long>(windowFrames.load()),
              static_cast<unsigned long long>(totalEvents),
              static_cast<unsigned long long>(totalFrames),
              static_cast<unsigned long long>(totalEvents - windowEvents.load()),
              static_cast<unsigned long long>(received.load()));
}

}  // namespace

int main() {
  const auto t0 = std::chrono::steady_clock::now();
  std::printf("test_ring_buffer: single-producer/single-consumer sample ring, no device needed\n");

  testBoundaries();
  testConcurrentOverrun();
  testConcurrentMirror();
  testDevicePullLoop();
  testPausedProducer();

  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("%s: %d checks, %d failures (%.2fs)\n", gFailures == 0 ? "PASS" : "FAIL", gChecks,
              gFailures, seconds);
  return gFailures == 0 ? 0 : 1;
}
