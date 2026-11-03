// Akao Sequencer — repeated-bar folding (docs/153 §153.6).
//
// The algorithm, per track and per meter segment: build one signature per bar (the track's events in that
// bar, relative tick + opcode + operands + duration/key), then greedily find the longest/consecutive run of
// equal blocks. The first block stays where it is; every later copy is removed and the block is wrapped in
// 0xC8..0xC9 with the total number of plays. `0xC9`'s operand is the PASS COUNT with the format's
// 0-means-256 rule, matching what `play::buildExpandedTimeline` and the effect-lane views expect.

#include "akseq/midi/midi_repeats.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace akseq::midi {
namespace {

using codec::akao::Category;
using codec::akao::Event;

constexpr std::int32_t kPpqn = 48;
constexpr int kMaxBlockBars = 16;

struct Segment {
  std::int32_t startTick = 0;
  std::int32_t barTicks = kPpqn * 4;
  std::int32_t endTick = std::numeric_limits<std::int32_t>::max();
};

struct BarEvent {
  std::int32_t relTick = 0;
  std::uint8_t opcode = 0;
  std::array<std::uint8_t, 3> raw{};
  std::uint8_t operandBytes = 0;
  std::int32_t duration = 0;
  std::uint8_t key = 0;

  bool operator==(const BarEvent& other) const noexcept {
    return relTick == other.relTick && opcode == other.opcode && raw == other.raw &&
           operandBytes == other.operandBytes && duration == other.duration && key == other.key;
  }
};

using Bar = std::vector<BarEvent>;

std::vector<Segment> buildSegments(const std::vector<MidiMeterPoint>& meters,
                                   std::int32_t lastTick) {
  std::vector<Segment> segments;
  if (meters.empty()) {
    segments.push_back(Segment{0, kPpqn * 4, lastTick + kPpqn * 4});
    return segments;
  }
  std::vector<MidiMeterPoint> sorted = meters;
  std::stable_sort(sorted.begin(), sorted.end(),
                   [](const MidiMeterPoint& a, const MidiMeterPoint& b) { return a.tick < b.tick; });
  for (std::size_t i = 0; i < sorted.size(); ++i) {
    Segment segment;
    segment.startTick = std::max<std::int32_t>(sorted[i].tick, 0);
    const std::int32_t numerator = std::max(1, sorted[i].numerator);
    const std::int32_t denominator = std::max(1, sorted[i].denominator);
    segment.barTicks = std::max<std::int32_t>(
        1, static_cast<std::int32_t>(kPpqn * 4) * numerator / denominator);
    segment.endTick = i + 1 < sorted.size() ? std::max(sorted[i + 1].tick, segment.startTick)
                                            : lastTick + segment.barTicks;
    segments.push_back(segment);
  }
  return segments;
}

struct Fold {
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  int count = 2;
  int bars = 1;
};

bool barEqual(const Bar& a, const Bar& b) { return a == b; }

}  // namespace

MidiRepeatReport foldRepeatedBars(codec::akao::Sequence& sequence,
                                  const std::vector<MidiMeterPoint>& meters,
                                  const MidiRepeatOptions& options) {
  MidiRepeatReport report;
  if (options.minPasses < 2 || options.minBars < 1) return report;
  std::int32_t songEnd = 0;
  for (const auto& track : sequence.tracks) songEnd = std::max(songEnd, track.endTick);
  const std::vector<Segment> segments = buildSegments(meters, songEnd);

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    codec::akao::Track& track = sequence.tracks[trackIndex];
    if (track.events.empty()) continue;

    std::vector<Fold> folds;
    for (const Segment& segment : segments) {
      const std::int32_t segmentEnd = std::min(segment.endTick, songEnd + segment.barTicks);
      if (segmentEnd <= segment.startTick) continue;
      const int barCount = static_cast<int>((segmentEnd - segment.startTick) / segment.barTicks);
      if (barCount < options.minBars + 1) continue;

      // One signature per bar: the events whose tick falls inside it, with the tick relative to the bar.
      // Loop/end markers already in the track are ignored (a re-import should be foldable again).
      std::vector<Bar> bars(static_cast<std::size_t>(barCount));
      for (const Event& event : track.events) {
        if (event.category == Category::Loop || event.category == Category::End) continue;
        if (event.tick < segment.startTick || event.tick >= segment.startTick +
                                                                   static_cast<std::int32_t>(barCount) *
                                                                       segment.barTicks) {
          continue;
        }
        const std::int32_t relative = event.tick - segment.startTick;
        const int barIndex = static_cast<int>(relative / segment.barTicks);
        BarEvent description;
        description.relTick = relative - static_cast<std::int32_t>(barIndex) * segment.barTicks;
        description.opcode = event.opcode;
        description.raw = {event.raw[0], event.raw[1], event.raw[2]};
        description.operandBytes = event.operandBytes;
        description.duration = event.duration;
        description.key = static_cast<std::uint8_t>(event.key);
        bars[static_cast<std::size_t>(barIndex)].push_back(description);
      }

      int bar = 0;
      while (bar < barCount) {
        int bestBars = 0;
        int bestPasses = 0;
        int bestScore = 0;
        for (int blockBars = std::max(1, options.minBars);
             blockBars <= kMaxBlockBars && bar + 2 * blockBars <= barCount; ++blockBars) {
          // An empty first block has nothing to save.
          bool empty = true;
          for (int b = 0; b < blockBars && empty; ++b) {
            if (!bars[static_cast<std::size_t>(bar + b)].empty()) empty = false;
          }
          if (empty) continue;
          int passes = 1;
          while (bar + (passes + 1) * blockBars <= barCount) {
            bool equal = true;
            for (int b = 0; b < blockBars && equal; ++b) {
              if (!barEqual(bars[static_cast<std::size_t>(bar + b)],
                            bars[static_cast<std::size_t>(bar + passes * blockBars + b)])) {
                equal = false;
              }
            }
            if (!equal) break;
            ++passes;
          }
          if (passes < options.minPasses) continue;
          const int score = blockBars * passes;
          if (score > bestScore) {
            bestScore = score;
            bestBars = blockBars;
            bestPasses = passes;
          }
        }
        if (bestBars == 0) {
          ++bar;
          continue;
        }
        Fold fold;
        fold.startTick = segment.startTick + static_cast<std::int32_t>(bar) * segment.barTicks;
        fold.endTick = fold.startTick + static_cast<std::int32_t>(bestBars) * segment.barTicks;
        fold.count = bestPasses;
        fold.bars = bestBars;
        folds.push_back(fold);
        report.folds += 1;
        report.barsFolded += bestBars;
        report.passesFolded += bestPasses;
        // The loop covers the kept block AND every folded copy: continue after all of them, or the copies
        // would be detected again as a second fold.
        bar += bestBars * bestPasses;
      }
    }
    if (folds.empty()) continue;

    // Mark the copies (all but the first) for removal, then rebuild the event stream with the loop pair.
    std::vector<std::pair<std::int32_t, std::int32_t>> removedSpans;
    for (const Fold& fold : folds) {
      removedSpans.emplace_back(fold.startTick + fold.endTick - fold.startTick, fold.endTick);
      // The copy spans start one block after the kept block: [endTick, endTick + (count-1)*blockLen).
      const std::int32_t blockLength = fold.endTick - fold.startTick;
      removedSpans.back().first = fold.endTick;
      removedSpans.back().second = fold.endTick + blockLength * (fold.count - 1);
    }
    auto isRemoved = [&removedSpans](std::int32_t tick) {
      for (const auto& span : removedSpans) {
        if (tick >= span.first && tick < span.second) return true;
      }
      return false;
    };
    struct Output {
      std::int32_t tick = 0;
      int rank = 2;  // 0 = LoopStart, 1 = LoopUntil, 2 = ordinary event
      Event event;
    };
    std::vector<Output> output;
    output.reserve(track.events.size() + folds.size() * 2);
    for (const Event& event : track.events) {
      if (isRemoved(event.tick)) {
        ++report.eventsRemoved;
        continue;
      }
      Output item;
      item.tick = event.tick;
      item.event = event;
      output.push_back(item);
    }
    for (const Fold& fold : folds) {
      Event start;
      start.tick = fold.startTick;
      start.opcode = 0xC8;
      start.category = Category::Loop;
      start.mnemonic = "LoopStart";
      Output startItem;
      startItem.tick = fold.startTick;
      startItem.rank = 0;
      startItem.event = start;
      output.push_back(startItem);
      Event end;
      end.tick = fold.endTick;
      end.opcode = 0xC9;
      end.category = Category::Loop;
      end.mnemonic = "LoopUntil";
      end.operandBytes = 1;
      end.raw[0] = static_cast<std::uint8_t>(fold.count & 0xFF);  // 0 means 256 in the format
      end.operand = fold.count;
      Output endItem;
      endItem.tick = fold.endTick;
      endItem.rank = 1;
      endItem.event = end;
      output.push_back(endItem);
    }
    std::stable_sort(output.begin(), output.end(), [](const Output& a, const Output& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return a.rank < b.rank;
    });
    track.events.clear();
    track.events.reserve(output.size());
    for (const Output& item : output) track.events.push_back(item.event);
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      track.events[i].offset = static_cast<std::uint32_t>(i);
    }
    std::string line = "repeats: track " + std::to_string(trackIndex) + " folded " +
                       std::to_string(folds.size()) + " block(s)";
    for (const Fold& fold : folds) {
      line += " " + std::to_string(fold.bars) + " bar(s) x" + std::to_string(fold.count) +
              " at tick " + std::to_string(fold.startTick);
    }
    report.lines.push_back(line);
  }
  return report;
}

}  // namespace akseq::midi
