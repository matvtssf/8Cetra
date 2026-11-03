// Tests for the MIDI import track layout (docs/153 §153.5, midi_track_layout.h).
//
// WHAT IS PINNED.
//   * one-sounding-note-per-track: no two notes on one track overlap;
//   * minimum tracks: a chord of N notes needs N tracks, sequential notes reuse one;
//   * the LOGICAL choice: a note reuses the free track whose previous pitch is nearest (voice leading),
//     and a same-instrument track beats a different-instrument one;
//   * drums are placed like percussion, not voice-led;
//   * the target budget: peak simultaneous notes are measured, a target track ceiling consolidates
//     non-overlapping material ("merge into tracks free at the time"), an impossible ceiling drops with a
//     count, and the steal policy drops the quietest note at a peak instead of silently overlapping;
//   * determinism: the same input twice is the same assignment and the same lines.
// Fixture-free.

#include "akseq/midi/midi_track_layout.h"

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

using akseq::midi::MidiLayoutNote;
using akseq::midi::MidiLayoutOptions;
using akseq::midi::MidiLayoutResult;

MidiLayoutNote note(int channel, std::int32_t tick, std::int32_t duration, int key,
                    int program = 0, int velocity = 100, bool drum = false) {
  MidiLayoutNote n;
  n.channel = channel;
  n.tick = tick;
  n.duration = duration;
  n.key = key;
  n.program = program;
  n.velocity = velocity;
  n.drum = drum;
  return n;
}

// The invariant every call must satisfy: two notes on one track never overlap.
bool noOverlapOnAnyTrack(const std::vector<MidiLayoutNote>& notes, const MidiLayoutResult& result) {
  for (const auto& track : result.tracks) {
    for (std::size_t i = 0; i < track.notes.size(); ++i) {
      for (std::size_t j = i + 1; j < track.notes.size(); ++j) {
        const MidiLayoutNote& a = notes[static_cast<std::size_t>(track.notes[i])];
        const MidiLayoutNote& b = notes[static_cast<std::size_t>(track.notes[j])];
        const std::int32_t aEnd = a.tick + a.duration;
        const std::int32_t bEnd = b.tick + b.duration;
        if (a.tick < bEnd && b.tick < aEnd) return false;
      }
    }
  }
  return true;
}

bool lineContains(const MidiLayoutResult& result, const std::string& needle) {
  for (const std::string& line : result.lines) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

}  // namespace

int main() {
  using namespace akseq::midi;

  std::printf("== sequential notes reuse one track ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 10, 60), note(0, 20, 10, 64), note(0, 40, 10, 67)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 1, "three sequential notes fit one track");
    check(result.requiredVoices == 1, "peak simultaneous is one");
    check(noOverlapOnAnyTrack(notes, result), "the one-note-per-track invariant holds");
  }

  std::printf("== a chord needs one track per sounding note ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 100, 60), note(0, 0, 100, 64), note(0, 0, 100, 67)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 3, "a three-note chord uses three tracks");
    check(result.requiredVoices == 3, "peak simultaneous is three");
    check(noOverlapOnAnyTrack(notes, result), "no track holds two overlapping notes");
  }

  std::printf("== voice leading: nearest previous pitch wins ==\n");
  {
    // Two voices (60 and 72) end together; the next note (61) must join the 60 voice, not the 72 one.
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 100, 60), note(0, 0, 100, 72), note(0, 100, 50, 61)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 2, "two voices, two tracks");
    check(result.trackOfNote[2] == 0, "the 61 joins the lane whose last pitch was 60");
    check(noOverlapOnAnyTrack(notes, result), "invariant holds");
  }

  std::printf("== instrument mismatch is ranked below a matching lane ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {note(0, 0, 10, 60, 0), note(0, 0, 10, 63, 1),
                                               note(0, 10, 10, 62, 0)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.trackOfNote[2] == 0, "the piano note joins the piano lane despite a nearer pitch elsewhere");
  }

  std::printf("== drums are not voice-led ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {note(9, 0, 5, 35, 3, 110, true),
                                               note(9, 0, 5, 49, 3, 110, true),
                                               note(9, 5, 5, 35, 3, 100, true),
                                               note(9, 5, 5, 49, 3, 100, true)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 2, "simultaneous drum hits need two tracks; later hits reuse them");
    check(noOverlapOnAnyTrack(notes, result), "drum invariant holds");
  }

  std::printf("== peak voices are measured across channels ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {note(0, 0, 10, 60), note(1, 5, 10, 64)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.requiredVoices == 2, "two overlapping notes on different channels sound at once");
    const std::vector<MidiLayoutNote> sequential = {note(0, 0, 10, 60), note(1, 10, 10, 64)};
    check(planMidiTrackLayout(sequential, options).requiredVoices == 1,
          "back-to-back notes on different channels do not overlap");
  }

  std::printf("== track ceiling: temporal consolidation packs free tracks ==\n");
  {
    // Four monophonic channels interleaved so only one note sounds at any instant. Voice-leading layout
    // would make four tracks; an FF7/SNES-sized budget must pack them onto two.
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 10, 60),  note(1, 10, 10, 64), note(2, 20, 10, 67), note(3, 30, 10, 72),
        note(0, 40, 10, 62), note(1, 50, 10, 65), note(2, 60, 10, 69), note(3, 70, 10, 74)};
    MidiLayoutOptions options;
    options.maxTracks = 2;
    options.overflow = MidiLayoutOptions::Overflow::Consolidate;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() <= 2, "the four lanes are packed onto at most two tracks");
    if (result.droppedNotes != 0 || !lineContains(result, "consolidated")) {
      std::printf("      [debug] tracks=%zu dropped=%d lines=%zu\n", result.tracks.size(),
                  result.droppedNotes, result.lines.size());
      for (const std::string& line : result.lines) std::printf("      [debug] %s\n", line.c_str());
    }
    check(result.droppedNotes == 0, "packing loses no notes when only one sounds at a time");
    check(noOverlapOnAnyTrack(notes, result), "consolidation never overlaps two notes");
    check(lineContains(result, "consolidated"), "the consolidation is reported");
  }

  std::printf("== audit: a different instrument never packs onto a used lane ==\n");
  {
    // Two instruments, non-overlapping. The old laneCost charged an UNUSED lane the instrument-mismatch
    // penalty, so every note of the second instrument preferred the used (but wrong-instrument) lane and
    // everything landed on Track 0 (audit finding). They must take separate tracks here.
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 48, 60, 0),   note(0, 96, 48, 62, 0),  note(0, 192, 48, 64, 0),
        note(1, 48, 48, 72, 40), note(1, 144, 48, 74, 40), note(1, 240, 48, 76, 40)};
    MidiLayoutOptions options;
    options.maxTracks = 2;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 2, "the two instruments occupy two tracks, got " +
                                         std::to_string(result.tracks.size()));
    bool programsConsistent = true;
    for (const auto& track : result.tracks) {
      int program = -1;
      for (const int index : track.notes) {
        const int noteProgram = notes[static_cast<std::size_t>(index)].program;
        if (program < 0) program = noteProgram;
        if (noteProgram != program) programsConsistent = false;
      }
    }
    check(programsConsistent, "no track mixes two instruments");
  }

  std::printf("== track ceiling: an impossible budget drops and counts ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 100, 60), note(0, 0, 100, 64), note(0, 0, 100, 67)};
    MidiLayoutOptions options;
    options.maxTracks = 2;
    options.overflow = MidiLayoutOptions::Overflow::Consolidate;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() <= 2, "the assignment respects the ceiling");
    check(result.droppedNotes == 1, "the third simultaneous note cannot be packed and is counted");
    check(lineContains(result, "dropped"), "the drop is reported");
  }

  std::printf("== voice budget: keep-and-warn keeps everything and says so ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 100, 60, 0, 100), note(0, 0, 100, 64, 0, 90), note(0, 0, 100, 67, 0, 80)};
    MidiLayoutOptions options;
    options.maxVoices = 2;
    options.overflow = MidiLayoutOptions::Overflow::KeepAndWarn;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.droppedNotes == 0, "keep-and-warn loses nothing");
    check(result.requiredVoices == 3, "the peak is still reported");
    check(lineContains(result, "cannot play"), "the report states the target cannot play it");
  }

  std::printf("== voice budget: steal drops the quietest note only ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 100, 60, 0, 100), note(0, 0, 100, 64, 0, 60), note(0, 0, 100, 67, 0, 90)};
    MidiLayoutOptions options;
    options.maxVoices = 2;
    options.overflow = MidiLayoutOptions::Overflow::Steal;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.droppedNotes == 1, "exactly one note is dropped");
    check(result.trackOfNote[1] == -1, "the quietest note (velocity 60) is the one dropped");
    check(!lineContains(result, "cannot play"), "steal states the drop instead of refusing");
  }

  std::printf("== the old allocation mode keeps its own law ==\n");
  {
    // The old importer knew nothing about a target ceiling: it allocated up to the model's 64 and then
    // stole. The target budget is the separate consolidation/report pass, so this mode keeps every note.
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 100, 60), note(0, 0, 100, 64), note(0, 0, 100, 67)};
    MidiLayoutOptions options;
    options.mode = MidiLayoutOptions::Mode::KeepCurrentAllocation;
    options.maxTracks = 2;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 3, "the old mode gives each simultaneous note its own track");
    check(result.droppedNotes == 0, "and loses nothing below the model's ceiling");
  }

  std::printf("== determinism ==\n");
  {
    const std::vector<MidiLayoutNote> notes = {note(0, 0, 50, 60), note(0, 0, 50, 67),
                                               note(0, 50, 50, 62), note(1, 25, 50, 64),
                                               note(1, 75, 25, 65)};
    MidiLayoutOptions options;
    const MidiLayoutResult first = planMidiTrackLayout(notes, options);
    const MidiLayoutResult second = planMidiTrackLayout(notes, options);
    check(first.trackOfNote == second.trackOfNote, "the same input gives the same assignment");
    check(first.lines == second.lines, "and the same report lines");
    check(first.tracks.size() == second.tracks.size(), "and the same track count");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
