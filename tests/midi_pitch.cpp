// Tests for the MIDI pitch gesture detector (docs/153 §153.3, midi_pitch.h).
//
// The detector decides whether a pitch-bend stream becomes ONE length-carrying 0xA4 slide (the driver's own
// effect) or stays a chain of instant bends. Pinned here: a real slide, a downward slide, a stream too short
// to be a slide (instant), a flat stream (nothing), a gap that breaks a slide, and a wobble followed by a
// slide (the wobble must not swallow the slide). Fixture-free.

#include "akseq/midi/midi_pitch.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

using akseq::midi::detectPitchGestures;
using akseq::midi::MidiBendPoint;
using akseq::midi::MidiPitchGesture;

std::vector<MidiBendPoint> points(std::initializer_list<std::pair<std::int32_t, double>> values) {
  std::vector<MidiBendPoint> out;
  for (const auto& value : values) out.push_back(MidiBendPoint{value.first, value.second});
  return out;
}

std::vector<MidiPitchGesture> gestures(const std::vector<MidiBendPoint>& input, int minTicks = 8,
                                       int minSemitones = 1) {
  return detectPitchGestures(input, minTicks, minSemitones);
}

}  // namespace

int main() {
  std::printf("== a real slide becomes one gesture ==\n");
  {
    const auto result = gestures(points({{0, 0.0}, {12, 25.0}, {24, 50.0}, {36, 75.0}, {48, 100.0}}));
    check(result.size() == 1, "one slide is one gesture");
    if (!result.empty()) {
      check(result[0].startTick == 0 && result[0].endTick == 48, "the gesture spans the slide");
      check(result[0].totalCents == 100.0, "its height is the total cents movement");
      check(result[0].eventCount == 5, "it counts its points");
    }
  }

  std::printf("== a downward slide keeps its sign ==\n");
  {
    const auto result = gestures(points({{0, 0.0}, {12, -40.0}, {24, -80.0}, {36, -120.0}}));
    check(result.size() == 1 && result[0].totalCents == -120.0, "a falling slide is one negative gesture");
  }

  std::printf("== too-short movement stays instant ==\n");
  {
    const auto result = gestures(points({{0, 0.0}, {4, 200.0}}));
    check(result.empty(), "a jump shorter than minSlideTicks is not a slide gesture");
    const auto smallMove = gestures(points({{0, 0.0}, {12, 40.0}, {24, 80.0}}));
    check(smallMove.empty(), "less than one semitone is not a slide gesture");
  }

  std::printf("== a flat stream has no gestures ==\n");
  {
    const auto result = gestures(points({{0, 0.0}, {12, 0.0}, {24, 0.0}}));
    check(result.empty(), "no movement, no gesture");
  }

  std::printf("== a gap breaks a slide ==\n");
  {
    const auto result = gestures(points({{0, 0.0}, {100, 100.0}, {120, 150.0}}));
    check(result.empty(), "a gap over one beat splits the movement into non-gestures");
  }

  std::printf("== a wobble followed by a slide does not lose the slide ==\n");
  {
    const auto result = gestures(points({{0, 0.0}, {10, 50.0}, {20, 10.0}, {30, 30.0}, {40, 60.0},
                                         {50, 100.0}, {60, 150.0}}));
    check(!result.empty(), "the slide after the wobble is found");
    if (!result.empty()) {
      check(result.back().totalCents == 140.0 && result.back().startTick == 20,
            "and it is the real slide, not the wobble");
    }
  }

  std::printf("== the thresholds are the caller's ==\n");
  {
    const auto input = points({{0, 0.0}, {6, 30.0}, {12, 60.0}});
    check(gestures(input, 8, 1).empty(), "a 12-tick, 0.6-semitone run is instant at the default law");
    const auto relaxed = gestures(input, 4, 0);
    check(!relaxed.empty(), "and a slide when the caller lowers the thresholds");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
