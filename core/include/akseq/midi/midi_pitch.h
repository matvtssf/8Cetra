// Akao Sequencer — MIDI PITCH GESTURE detection for the import (docs/153 §153.3).
//
// WHY THIS EXISTS. The user's second example: "if a song uses a pitch slide that a parser could detect,
// would it choose the pitch slide effect of the driver instead of setting a pitch per tick to save memory
// (but give the user the option to select either)". A MIDI pitch-bend stream is a sequence of 14-bit values;
// a SLIDE is a run of them moving one way over a musically meaningful span, and an INSTANT bend is a small
// or broken-up movement. This module turns the stream into gestures so the importer can write ONE length-
// carrying `0xA4` per slide (or keep the per-event step form, the old behaviour) — and so the analysis can
// report how many slides the file actually contains.
//
// The thresholds are the import's own (`MidiPitchChoice::minSlideTicks` / `minSlideSemitones`): a gesture is
// a run with <= 48-tick gaps, one direction, at least two events, at least `minTicks` long and at least
// `minSemitones` semitones tall. Everything else stays an instant bend. Pure and deterministic.

#ifndef AKSEQ_MIDI_MIDI_PITCH_H
#define AKSEQ_MIDI_MIDI_PITCH_H

#include <cstdint>
#include <vector>

namespace akseq::midi {

struct MidiBendPoint {
  std::int32_t tick = 0;
  double cents = 0.0;  // signed offset from centre, using the channel's RPN 0 range
};

struct MidiPitchGesture {
  std::size_t firstPoint = 0;
  std::size_t lastPoint = 0;
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  double totalCents = 0.0;  // signed: the slide's height
  int eventCount = 0;
};

// Consecutive gestures never share a point. `minTicks`/`minSemitones` come from the import choices.
[[nodiscard]] std::vector<MidiPitchGesture> detectPitchGestures(const std::vector<MidiBendPoint>& points,
                                                               int minTicks, int minSemitones);

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_PITCH_H
