// Akao Sequencer — MIDI modulation detection (docs/153 §153.3/§153.4).
//
// Pure arithmetic over a CC 1 stream and the channel's note spans. The thresholds are the ones the import
// reports: a value below 4 is treated as zero (MIDI controllers are noisy near zero), a delay offset under
// 6 ticks is not distinguishable from "at the note start", and an oscillation needs >= 4 reversals of at
// least 8 CC steps before a rate is claimed.

#include "akseq/midi/midi_modulation.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace akseq::midi {
namespace {

constexpr int kMeaningfulValue = 4;    // a CC 1 value at or above this is "modulation on"
constexpr int kReversalAmplitude = 8;  // a smaller wiggle is controller noise, not an LFO
constexpr int kMinReversals = 4;       // two full cycles
constexpr std::int32_t kMinDelayTicks = 6;
constexpr std::int32_t kRampGapTicks = 48;
constexpr int kRampMinEvents = 3;
constexpr int kRampMinChange = 8;

double median(std::vector<int>& values) {
  if (values.empty()) return 0.0;
  const std::size_t middle = values.size() / 2;
  std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(middle), values.end());
  double result = static_cast<double>(values[middle]);
  if (values.size() % 2 == 0) {
    const auto lower = *std::max_element(values.begin(),
                                         values.begin() + static_cast<std::ptrdiff_t>(middle));
    result = (result + static_cast<double>(lower)) / 2.0;
  }
  return result;
}

bool inAnySpan(const std::vector<MidiNoteSpan>& spans, std::int32_t tick) {
  for (const MidiNoteSpan& span : spans) {
    if (tick >= span.startTick && tick < span.endTick) return true;
  }
  return false;
}

}  // namespace

MidiVibratoDetection detectMidiVibrato(const std::vector<MidiCcPoint>& cc1,
                                       const std::vector<MidiNoteSpan>& spans,
                                       double ticksToSeconds,
                                       double modulationDepthCents) {
  MidiVibratoDetection result;
  result.eventCount = static_cast<int>(cc1.size());
  if (cc1.empty()) return result;

  const double secondsPerTick =
      ticksToSeconds > 0.0 ? ticksToSeconds : 60.0 / (120.0 * 48.0);

  std::int32_t firstNoteTick = cc1.front().tick;
  std::int32_t lastNoteTick = cc1.back().tick;
  if (!spans.empty()) {
    firstNoteTick = spans.front().startTick;
    lastNoteTick = spans.back().endTick;
    for (const MidiNoteSpan& span : spans) {
      firstNoteTick = std::min(firstNoteTick, span.startTick);
      lastNoteTick = std::max(lastNoteTick, span.endTick);
    }
  }

  // ---- constant: modulation is already on when the channel's music starts --------------------
  for (const MidiCcPoint& point : cc1) {
    if (point.tick > firstNoteTick) break;
    if (point.value >= kMeaningfulValue) {
      result.constant = true;
      break;
    }
  }

  // ---- delayed onset: median ticks from note-on to the first meaningful CC 1 ------------------
  std::vector<int> offsets;
  if (!spans.empty() && !result.constant) {
    for (const MidiNoteSpan& span : spans) {
      if (span.endTick - span.startTick < 24) continue;  // too short for a delay to mean anything
      for (const MidiCcPoint& point : cc1) {
        if (point.tick < span.startTick) continue;
        if (point.tick >= span.endTick) break;
        if (point.value < kMeaningfulValue) continue;
        const std::int32_t offset = point.tick - span.startTick;
        if (offset >= kMinDelayTicks && offset <= 255) offsets.push_back(static_cast<int>(offset));
        break;
      }
    }
    if (!offsets.empty()) {
      std::vector<int> sorted = offsets;
      result.delayTicks = static_cast<int>(std::lround(median(sorted)));
      result.delaySpread = *std::max_element(sorted.begin(), sorted.end()) -
                           *std::min_element(sorted.begin(), sorted.end());
      result.onsetSamples = static_cast<int>(offsets.size());
    }
  }

  // ---- the stream inside the music's span ----------------------------------------------------
  std::int32_t firstTick = lastNoteTick;
  std::int32_t lastTick = firstNoteTick;
  int maxValue = 0;
  int minValue = 127;
  for (const MidiCcPoint& point : cc1) {
    if (!spans.empty() && !inAnySpan(spans, point.tick)) continue;
    firstTick = std::min(firstTick, point.tick);
    lastTick = std::max(lastTick, point.tick);
    maxValue = std::max(maxValue, point.value);
    minValue = std::min(minValue, point.value);
  }
  if (maxValue > 0) {
    // A pure depth automation stream's excursion is max-min; for a single rise from zero that is the
    // depth too. Convert to peak-to-peak cents through the file's RPN 5 range.
    const double fraction = static_cast<double>(maxValue - minValue) / 127.0;
    result.depthCents = fraction * std::max(modulationDepthCents, 0.0);
  }

  // ---- oscillation -> rate ---------------------------------------------------------------
  {
    int direction = 0;
    int lastExtreme = -1;
    int reversals = 0;
    for (const MidiCcPoint& point : cc1) {
      if (!spans.empty() && !inAnySpan(spans, point.tick)) continue;
      if (lastExtreme < 0) {
        lastExtreme = point.value;
        continue;
      }
      const int change = point.value - lastExtreme;
      if (std::abs(change) < kReversalAmplitude) continue;
      const int newDirection = change > 0 ? 1 : -1;
      if (direction == 0) {
        direction = newDirection;
      } else if (newDirection != direction) {
        ++reversals;
        direction = newDirection;
      }
      lastExtreme = point.value;
    }
    if (reversals >= kMinReversals && lastTick > firstTick) {
      const double halfPeriodTicks =
          static_cast<double>(lastTick - firstTick) / static_cast<double>(reversals);
      const double rate = 0.5 / (halfPeriodTicks * secondsPerTick);
      if (rate >= 0.5 && rate <= 20.0) result.rateHz = rate;
    }
  }

  // ---- ramps: monotone runs = depth automation ----------------------------------------------
  {
    std::size_t begin = 0;
    while (begin + 2 < cc1.size()) {
      std::size_t end = begin + 1;
      int direction = 0;
      bool monotone = true;
      while (end < cc1.size() && cc1[end].tick - cc1[end - 1].tick <= kRampGapTicks) {
        const int step = cc1[end].value - cc1[end - 1].value;
        if (step != 0) {
          const int stepDirection = step > 0 ? 1 : -1;
          if (direction == 0) {
            direction = stepDirection;
          } else if (stepDirection != direction) {
            monotone = false;
            break;
          }
        }
        ++end;
      }
      if (monotone && end - begin >= static_cast<std::size_t>(kRampMinEvents) &&
          std::abs(cc1[end - 1].value - cc1[begin].value) >= kRampMinChange) {
        ++result.rampCount;
      }
      begin = end > begin + 1 ? end - 1 : begin + 1;
    }
  }

  result.detected = result.constant || result.onsetSamples > 0 || result.rateHz > 0.0 ||
                    result.rampCount > 0;
  return result;
}

}  // namespace akseq::midi
