// Akao Sequencer — MIDI pitch gesture detection (docs/153 §153.3).
//
// Greedy run segmentation: a run starts at the first point, extends while the gap is <= 48 ticks and the
// direction (with a small deadband) does not reverse, and qualifies when it is tall and long enough. A run
// that does not qualify releases only its first point, so a later qualifying run can still start inside it —
// a wobble followed by a real slide is not lost because the wobble was seen first.

#include "akseq/midi/midi_pitch.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace akseq::midi {
namespace {

constexpr std::int32_t kMaxGapTicks = 48;  // one beat at the model's 48 PPQN
constexpr double kDirectionDeadbandCents = 1.0;

int directionOf(double cents) {
  if (cents > kDirectionDeadbandCents) return 1;
  if (cents < -kDirectionDeadbandCents) return -1;
  return 0;
}

}  // namespace

std::vector<MidiPitchGesture> detectPitchGestures(const std::vector<MidiBendPoint>& points,
                                                  int minTicks, int minSemitones) {
  std::vector<MidiPitchGesture> gestures;
  if (points.size() < 2) return gestures;
  const std::int32_t minSpanTicks = std::max<std::int32_t>(minTicks, 1);
  const double minCents = std::max(0, minSemitones) * 100.0;

  std::size_t start = 0;
  while (start + 1 < points.size()) {
    std::size_t end = start + 1;
    int direction = 0;
    while (end < points.size() && points[end].tick - points[end - 1].tick <= kMaxGapTicks) {
      const int stepDirection = directionOf(points[end].cents - points[end - 1].cents);
      if (stepDirection == 0) {
        ++end;  // a flat point belongs to the gesture
        continue;
      }
      if (direction == 0) {
        direction = stepDirection;
      } else if (stepDirection != direction) {
        break;  // the slide reversed here: the run ends at the last point before the reversal
      }
      ++end;
    }
    const double height = points[end - 1].cents - points[start].cents;
    const std::int32_t spanTicks = points[end - 1].tick - points[start].tick;
    if (end - start >= 2 && spanTicks >= minSpanTicks && std::fabs(height) >= minCents) {
      MidiPitchGesture gesture;
      gesture.firstPoint = start;
      gesture.lastPoint = end - 1;
      gesture.startTick = points[start].tick;
      gesture.endTick = points[end - 1].tick;
      gesture.totalCents = height;
      gesture.eventCount = static_cast<int>(end - start);
      gestures.push_back(gesture);
      start = end;
    } else {
      ++start;  // release only the first point; a gesture may start at the next one
    }
  }
  return gestures;
}

}  // namespace akseq::midi
