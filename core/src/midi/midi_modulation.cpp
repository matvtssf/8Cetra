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
  // The LAST value at or before the first note is the one in force. "ANY point >= 4" was wrong for a file
  // that turns modulation on and then off again before the music (audit finding).
  {
    int activeValue = 0;
    for (const MidiCcPoint& point : cc1) {
      if (point.tick > firstNoteTick) break;
      activeValue = point.value;
    }
    result.constant = activeValue >= kMeaningfulValue;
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
  // A value set BEFORE a note is HELD through that note even if the controller stays untouched inside the
  // span: a file that sets CC 1 = 100 once and then plays must get a non-zero depth (audit finding; the old
  // arithmetic took max-min over in-span points only, which is 0 for that shape).
  if (!spans.empty()) {
    for (const MidiNoteSpan& span : spans) {
      int heldValue = 0;
      for (const MidiCcPoint& point : cc1) {
        if (point.tick > span.startTick) break;
        heldValue = point.value;
      }
      maxValue = std::max(maxValue, heldValue);
    }
  }
  // ---- oscillation -> rate, and the reversals it found also decide the depth shape ---------
  int reversals = 0;
  {
    int direction = 0;
    int lastExtreme = -1;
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

  // ---- depth: excursion for an oscillation, held peak for a one-shot value -------------------
  if (maxValue > 0 && modulationDepthCents > 0.0) {
    // An oscillation (a claimed rate OR any reversal at all) has a peak-to-peak excursion. A one-shot
    // held/automated value has no excursion to subtract: the peak value IS the depth. This is the
    // "set CC 1 = 100 once and play" case, which previously reported 0 (audit finding).
    const bool oscillation = result.rateHz > 0.0 || reversals >= 1;
    const double units = oscillation ? static_cast<double>(maxValue - minValue)
                                     : static_cast<double>(maxValue);
    result.depthCents = units / 127.0 * modulationDepthCents;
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
