// Tests for the MIDI modulation detector (docs/153 §153.3/§153.4, midi_modulation.h).
//
// The detector decides what the modal reports and what the converter emits, so the four shapes the user
// described are pinned here: modulation that is already on (constant), modulation that starts later
// (delay), modulation that moves as depth automation (ramps), and true oscillation (rate + depth).
// Also pinned: a stream of zeros detects nothing, and controller noise does not become an LFO.
// Fixture-free.

#include "akseq/midi/midi_modulation.h"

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

void checkNear(double got, double want, double tolerance, const std::string& what) {
  ++g_checks;
  if (!(got >= want - tolerance && got <= want + tolerance)) {
    ++g_failures;
    std::printf("  FAIL: %s (got %.4f, want %.4f)\n", what.c_str(), got, want);
  }
}

using akseq::midi::MidiCcPoint;
using akseq::midi::MidiNoteSpan;
using akseq::midi::MidiVibratoDetection;

constexpr double kSecondsPerTick = 60.0 / (120.0 * 48.0);  // 120 BPM at the model's 48 PPQN

}  // namespace

int main() {
  using namespace akseq::midi;

  std::printf("== no modulation ==\n");
  {
    const std::vector<MidiCcPoint> cc1 = {{0, 0}, {48, 0}, {96, 0}};
    const std::vector<MidiNoteSpan> spans = {{0, 240}};
    const MidiVibratoDetection detection = detectMidiVibrato(cc1, spans, kSecondsPerTick, 50.0);
    check(!detection.detected, "an all-zero CC 1 stream is not modulation");
    check(detection.delayTicks == 0 && detection.rateHz == 0.0, "and reports no delay or rate");
  }

  std::printf("== constant: modulation is already on at the first note ==\n");
  {
    const std::vector<MidiCcPoint> cc1 = {{0, 40}, {48, 80}, {96, 40}};
    const std::vector<MidiNoteSpan> spans = {{0, 240}};
    const MidiVibratoDetection detection = detectMidiVibrato(cc1, spans, kSecondsPerTick, 50.0);
    check(detection.detected, "modulation before the first note is detected");
    check(detection.constant, "and is marked constant (delay 0)");
    checkNear(detection.depthCents, (80.0 - 40.0) / 127.0 * 50.0, 0.01,
              "depth is the stream's excursion through the RPN 5 range");
  }

  std::printf("== delayed onset: the user's 'vibrato turns on later' case ==\n");
  {
    const std::vector<MidiCcPoint> cc1 = {{0, 0}, {48, 0}, {96, 100}, {120, 110}, {144, 100}};
    const std::vector<MidiNoteSpan> spans = {{0, 240}};
    const MidiVibratoDetection detection = detectMidiVibrato(cc1, spans, kSecondsPerTick, 200.0);
    check(detection.detected, "a later modulation onset is detected");
    check(!detection.constant, "and is not constant");
    check(detection.delayTicks == 96, "the detected delay is 96 ticks, got " +
                                          std::to_string(detection.delayTicks));
    check(detection.delaySpread == 0, "one note gives a consistent delay");
    checkNear(detection.depthCents, 110.0 / 127.0 * 200.0, 0.01,
              "depth uses the stream's peak through the file's RPN 5 range");
    check(detection.rateHz == 0.0, "depth automation is not claimed to be an LFO");
  }

  std::printf("== oscillation: a real LFO gets a rate ==\n");
  {
    // 12 alternating points every 24 ticks: a ~1.8 Hz vibrato at 120 BPM / 48 PPQN.
    std::vector<MidiCcPoint> cc1;
    for (int i = 0; i < 12; ++i) {
      cc1.push_back(MidiCcPoint{static_cast<std::int32_t>(i * 24), (i % 2 == 0) ? 0 : 64});
    }
    const std::vector<MidiNoteSpan> spans = {{0, 300}};
    const MidiVibratoDetection detection = detectMidiVibrato(cc1, spans, kSecondsPerTick, 100.0);
    check(detection.detected, "an oscillating CC 1 stream is detected");
    check(detection.rateHz > 1.0 && detection.rateHz < 4.0,
          "the rate is in a musical range, got " + std::to_string(detection.rateHz));
    checkNear(detection.depthCents, 64.0 / 127.0 * 100.0, 0.01, "the oscillation depth is its swing");
    check(detection.rampCount == 0, "an alternating LFO is not mislabelled as a depth ramp");
  }

  std::printf("== noise is not an LFO ==\n");
  {
    const std::vector<MidiCcPoint> cc1 = {{0, 40}, {12, 43}, {24, 40}, {36, 44}, {48, 41}};
    const std::vector<MidiNoteSpan> spans = {{0, 240}};
    const MidiVibratoDetection detection = detectMidiVibrato(cc1, spans, kSecondsPerTick, 50.0);
    check(detection.rateHz == 0.0, "a small wiggle does not become a rate");
  }

  std::printf("== ramps: depth automation ==\n");
  {
    const std::vector<MidiCcPoint> cc1 = {{0, 0}, {24, 20}, {48, 40}, {72, 60}};
    const std::vector<MidiNoteSpan> spans = {{0, 240}};
    const MidiVibratoDetection detection = detectMidiVibrato(cc1, spans, kSecondsPerTick, 50.0);
    check(detection.detected, "a monotone depth ramp is detected");
    check(detection.rampCount >= 1, "and counted as a ramp");
    check(detection.rateHz == 0.0, "a ramp is not a rate");
  }

  std::printf("== audit: a held CC 1 before the note is a depth, not zero ==\n");
  {
    // One CC 1 = 100 set before the music and never touched again: the old in-span max-min arithmetic gave
    // 0.0 here (audit finding). It must be constant with a non-zero depth.
    const std::vector<MidiCcPoint> cc1 = {{0, 100}};
    const std::vector<MidiNoteSpan> spans = {{0, 240}};
    const MidiVibratoDetection detection = detectMidiVibrato(cc1, spans, kSecondsPerTick, 50.0);
    check(detection.detected, "a held modulation value is detected");
    check(detection.constant, "and is constant (on at the first note)");
    checkNear(detection.depthCents, 100.0 / 127.0 * 50.0, 0.01,
              "the held value is the depth, not a zero excursion");
  }

  std::printf("== audit: the LAST pre-note value decides 'constant' ==\n");
  {
    // Turn modulation on, then off before the music: the old "any point >= 4" test called this constant.
    const std::vector<MidiCcPoint> cc1 = {{0, 100}, {10, 0}};
    const std::vector<MidiNoteSpan> spans = {{20, 240}};
    const MidiVibratoDetection detection = detectMidiVibrato(cc1, spans, kSecondsPerTick, 50.0);
    check(!detection.constant, "a modulation value reset before the first note is not constant");
    check(detection.depthCents == 0.0, "and there is no depth to map");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
