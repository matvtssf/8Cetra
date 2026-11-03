// Akao Sequencer — MIDI import TRACK LAYOUT: logical polyphony splitting and the voice budget
// (docs/153 §153.5).
//
// THE PROBLEM. A MIDI file has channels, not notation tracks: one channel can hold a chord, a bass line
// and an inner voice at once. The canonical model is one-sounding-note-per-track (the hardware sounds one
// note per driver track), so polyphony must be split. The OLD importer split it blindly — per channel, a
// new track whenever a note overlapped, up to the model's 64, then steal the oldest — which produced
// arbitrary voice assignments and could overshoot a target's 24/8-track ceiling with no warning.
//
// WHAT THIS DOES. Interval colouring with a deterministic, logical cost:
//   * minimum tracks: a note reuses any lane free at its onset (interval graphs are perfect; greedy by
//     start tick reaches the max-overlap bound), so no track is created that does not have to exist;
//   * WHICH free lane: same articulation/program first, then nearest previous pitch (voice leading),
//     then lane creation order. That is what makes an inner line stay on one track instead of hopping;
//   * drums: channel 10 notes are percussive, so pitch distance is deliberately not part of the cost;
//   * a target budget: the caller passes the target's format track ceiling and voice count (from
//     config::targetVoiceBudget). Peak simultaneous notes above the voice count cannot be played by the
//     hardware and are reported (or dropped under an explicit Steal policy — never silently);
//   * deterministic: the same notes and options always produce the same assignment and the same lines.
//
// WHAT THIS DOES NOT DO. It does not mutate the sequence or call consolidateTracks: the converter builds
// tracks from `trackOfNote` and applies the report; consolidation of a >budget track list is the existing
// codec::akao::consolidateTracks path, which the converter invokes when the budget demands it. Nothing is
// dropped here unless the caller chose Steal, and every state is reported in `lines`.

#ifndef AKSEQ_MIDI_MIDI_TRACK_LAYOUT_H
#define AKSEQ_MIDI_MIDI_TRACK_LAYOUT_H

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::midi {

// One note to place, in the model's tick domain. `duration` is the SOUNDING span (ties and pedal holds
// already included by the caller); notes on the same lane may not overlap.
struct MidiLayoutNote {
  int channel = 0;
  std::int32_t tick = 0;
  std::int32_t duration = 1;
  int key = 60;
  int velocity = 127;  // used only by the Steal policy's priority (quiet notes go first)
  int program = 0;     // articulation in force at the onset, for the "same instrument" cost
  bool drum = false;
};

struct MidiLayoutOptions {
  enum class Mode : std::uint8_t {
    KeepCurrentAllocation = 0,  // the old importer's greedy per-channel allocation (today's behaviour)
    VoiceLeading,               // the splitter described above
  };
  Mode mode = Mode::VoiceLeading;
  // The target's format track ceiling (0 = the model's 64). `TrackCount` above this is over budget.
  int maxTracks = 0;
  // The target's simultaneous-voice count (0 = no voice constraint).
  int maxVoices = 0;
  enum class Overflow : std::uint8_t {
    Consolidate = 0,  // keep the assignment; the converter merges non-overlapping tracks (consolidateTracks)
    KeepAndWarn,      // keep everything and report; the export limit dialog deals with it later
    Steal,            // drop the lowest-priority notes until the peak fits the voice budget
  };
  Overflow overflow = Overflow::Consolidate;
};

struct MidiLayoutTrack {
  std::vector<int> notes;  // indexes into the input vector, in input order
  std::int32_t firstTick = 0;
  std::int32_t lastTick = 0;
  int minKey = 127;
  int maxKey = 0;
  int program = -1;
  bool drum = false;
};

struct MidiLayoutResult {
  // Parallel to the input notes: which output track each note went to. -1 only for a note dropped by the
  // Steal policy (and then counted in `droppedNotes`).
  std::vector<int> trackOfNote;
  std::vector<MidiLayoutTrack> tracks;
  // Peak simultaneous notes in the file (the minimum voice count the hardware needs).
  int requiredVoices = 0;
  int droppedNotes = 0;
  // True when the assignment exceeds the target's track ceiling.
  bool overTrackBudget = false;
  // Deterministic English diagnostic lines for the modal/report.
  std::vector<std::string> lines;
};

// Place `notes` onto tracks. Pure and deterministic.
[[nodiscard]] MidiLayoutResult planMidiTrackLayout(const std::vector<MidiLayoutNote>& notes,
                                                   const MidiLayoutOptions& options);

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_TRACK_LAYOUT_H
