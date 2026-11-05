// Tests for the MIDI import track layout (docs/153 §153.5, midi_track_layout.h).
//
// WHAT IS PINNED.
//   * one-sounding-note-per-track: no two notes on one track overlap;
//   * minimum tracks: a chord of N notes needs N tracks, sequential notes reuse one;
//   * the LOGICAL choice: a note reuses the free track whose previous pitch is nearest (voice leading),
//     and a same-instrument track beats a different-instrument one;
//   * INSTRUMENT IMMUTABILITY: a USED track of a different program is never a candidate, so a program
//     change forces a new track (or a free same-program one) instead of flipping a used track's
//     instrument — and a consolidation slot obeys the same law;
//   * LANE IDENTITY (channel, source track): partitioned source tracks never share a lane, so
//     alternating single-patch source tracks on one channel cannot inherit each other's ProgramChanges;
//     without a source track the old channel-only law is kept (regression pin), and KeepCurrentAllocation
//     still keeps its own documented law;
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
                    int program = 0, int velocity = 100, bool drum = false, int sourceTrack = -1) {
  MidiLayoutNote n;
  n.channel = channel;
  n.tick = tick;
  n.duration = duration;
  n.key = key;
  n.program = program;
  n.velocity = velocity;
  n.drum = drum;
  n.sourceTrack = sourceTrack;
  return n;
}

// A note from a known SMF source track — the partitioned-MIDI case the importer supplies (law 2).
MidiLayoutNote tracked(int sourceTrack, int channel, std::int32_t tick, std::int32_t duration, int key,
                       int program = 0) {
  return note(channel, tick, duration, key, program, 100, false, sourceTrack);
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

// Law 1's invariant: every track's notes share ONE program — no track carries a program flip.
bool noTrackMixesPrograms(const std::vector<MidiLayoutNote>& notes, const MidiLayoutResult& result) {
  for (const auto& track : result.tracks) {
    int program = -1;
    for (const int index : track.notes) {
      const int noteProgram = notes[static_cast<std::size_t>(index)].program;
      if (program < 0) program = noteProgram;
      if (noteProgram != program) return false;
    }
  }
  return true;
}

// Law 2's invariant: every track's notes come from ONE source track.
bool noTrackMixesSources(const std::vector<MidiLayoutNote>& notes, const MidiLayoutResult& result) {
  for (const auto& track : result.tracks) {
    int source = -2;  // sentinel: sourceTrack is >= -1
    for (const int index : track.notes) {
      const int noteSource = notes[static_cast<std::size_t>(index)].sourceTrack;
      if (source == -2) source = noteSource;
      if (noteSource != source) return false;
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

  std::printf("== instrument immutability: a program change forces a new lane ==\n");
  {
    // Program 0 stops as program 1 begins. At tick 10 both program-0 lanes are FREE, so the old cost path
    // placed the program-1 note on one of them (the +100000 mismatch was the only candidate and nothing
    // outbid it) and one track carried the flip. The mismatched lane is not a candidate at all any more:
    // the change opens a new lane, and that lane is reused by the change's later notes.
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 10, 60, 0),   note(0, 0, 10, 67, 0),   // program 0, two overlapping voices
        note(0, 10, 10, 72, 1),  note(0, 20, 10, 74, 1)};  // program 1 from tick 10 on
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 3,
          "the program change opens a third lane, got " + std::to_string(result.tracks.size()));
    check(result.trackOfNote[2] == 2, "the first program-1 note does not reuse a free program-0 lane");
    check(result.trackOfNote[3] == 2, "the program-1 notes share their own lane");
    check(noTrackMixesPrograms(notes, result), "no track carries two instruments");
    check(lineContains(result, "1 program-change lane(s) forced by instrument immutability"),
          "the forced lane is reported");
    check(noOverlapOnAnyTrack(notes, result), "invariant holds");
  }

  std::printf("== unknown programs are wildcards, resolved once known ==\n");
  {
    // program < 0 means "unknown": it never mismatches, and a lane whose first note was unknown adopts the
    // first known program it receives — after which law 1 applies to it like any other used lane.
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 10, 60, -1), note(0, 10, 10, 62, 5), note(0, 20, 10, 64, 6)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 2,
          "the unknown-program lane adopts program 5, so program 6 opens a lane, got " +
              std::to_string(result.tracks.size()));
    check(result.trackOfNote[0] == result.trackOfNote[1], "an unknown program never mismatches");
    check(result.trackOfNote[2] != result.trackOfNote[1], "once resolved, the lane is immutable");
  }

  std::printf("== lane identity: alternating source tracks never share a lane ==\n");
  {
    // The user's file: one MIDI channel, several single-patch SMF source tracks that alternate. With
    // channel-only lanes the two tracks share lanes, and the importer stamps one channel's ProgramChanges
    // across imported tracks that belong to another source track (two ProgramChange events per lane,
    // flipping mid-song). The source-track identity keeps each track's notes on its own lane.
    const std::vector<MidiLayoutNote> notes = {
        tracked(0, 0, 0, 10, 60, 73),  tracked(1, 0, 10, 10, 67, 56),
        tracked(0, 0, 20, 10, 62, 73), tracked(1, 0, 30, 10, 69, 56),
        tracked(0, 0, 40, 10, 64, 73), tracked(1, 0, 50, 10, 71, 56)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 2,
          "the two source tracks keep two lanes, got " + std::to_string(result.tracks.size()));
    check(result.trackOfNote[0] == result.trackOfNote[2] &&
              result.trackOfNote[2] == result.trackOfNote[4],
          "source track 0 keeps one lane through the alternation");
    check(result.trackOfNote[1] == result.trackOfNote[3] &&
              result.trackOfNote[3] == result.trackOfNote[5],
          "source track 1 keeps its own lane through the alternation");
    check(result.trackOfNote[0] != result.trackOfNote[1], "the two source tracks do not share a lane");
    check(noTrackMixesPrograms(notes, result), "each track carries one instrument");
    check(noTrackMixesSources(notes, result), "each track carries one source track");
    check(noOverlapOnAnyTrack(notes, result), "invariant holds");

    // Same input and the SAME program: only the source-track identity can keep the lanes apart here,
    // because the instrument-immutability law cannot (the programs match). This pins law 2 on its own.
    const std::vector<MidiLayoutNote> sameProgram = {
        tracked(3, 0, 0, 10, 60, 73),  tracked(4, 0, 10, 10, 67, 73),
        tracked(3, 0, 20, 10, 62, 73), tracked(4, 0, 30, 10, 69, 73),
        tracked(3, 0, 40, 10, 64, 73), tracked(4, 0, 50, 10, 71, 73)};
    const MidiLayoutResult pinned = planMidiTrackLayout(sameProgram, options);
    check(pinned.tracks.size() == 2, "same program, different source tracks: still two lanes, got " +
                                         std::to_string(pinned.tracks.size()));
    check(noTrackMixesSources(sameProgram, pinned),
          "the source-track law alone keeps the lanes apart");
  }

  std::printf("== without sourceTrack the old channel-only law is kept (regression pin) ==\n");
  {
    // The SAME alternation with no source track supplied must behave exactly as before the lane-identity
    // law: one channel, one lane for notes that do not overlap.
    const std::vector<MidiLayoutNote> notes = {
        note(0, 0, 10, 60, 73),  note(0, 10, 10, 67, 73), note(0, 20, 10, 62, 73),
        note(0, 30, 10, 69, 73), note(0, 40, 10, 64, 73), note(0, 50, 10, 71, 73)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 1,
          "unpartitioned notes keep the channel-only law: one lane, got " +
              std::to_string(result.tracks.size()));
    check(noOverlapOnAnyTrack(notes, result), "invariant holds");

    // Law 1 still separates programs without a source track: a program change cannot flip the lane.
    const std::vector<MidiLayoutNote> twoPrograms = {
        note(0, 0, 10, 60, 0), note(0, 10, 10, 67, 40), note(0, 20, 10, 62, 0)};
    const MidiLayoutResult mixed = planMidiTrackLayout(twoPrograms, options);
    check(mixed.tracks.size() == 2,
          "a program change opens a second lane without source tracks, got " +
              std::to_string(mixed.tracks.size()));
    check(mixed.trackOfNote[0] == mixed.trackOfNote[2],
          "program 0's later note returns to its own lane");
    check(noTrackMixesPrograms(twoPrograms, mixed), "no channel-only lane carries two instruments");
  }

  std::printf("== minimum tracks: alternating polyphony inside one source track reuses lanes ==\n");
  {
    // A source track with two voices that alternate: the minimum is two lanes, not one per note, and the
    // source-track identity must not inflate that count.
    const std::vector<MidiLayoutNote> notes = {
        tracked(7, 2, 0, 10, 60, 33),  tracked(7, 2, 0, 10, 64, 33),
        tracked(7, 2, 10, 10, 60, 33), tracked(7, 2, 10, 10, 64, 33),
        tracked(7, 2, 20, 10, 62, 33), tracked(7, 2, 20, 10, 65, 33)};
    MidiLayoutOptions options;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 2,
          "two alternating voices need exactly two lanes, got " + std::to_string(result.tracks.size()));
    check(result.trackOfNote[0] == result.trackOfNote[2] &&
              result.trackOfNote[2] == result.trackOfNote[4],
          "the lower voice keeps its lane");
    check(result.trackOfNote[1] == result.trackOfNote[3] &&
              result.trackOfNote[3] == result.trackOfNote[5],
          "the upper voice keeps its lane");
    check(noOverlapOnAnyTrack(notes, result), "invariant holds");
    check(noTrackMixesSources(notes, result), "one source track on every lane");
  }

  std::printf("== consolidation packs across source tracks; instrument immutability still holds ==\n");
  {
    // Two alternating SOURCE tracks (which law 2 keeps on two lanes) with the same program, packed onto one
    // target track: the source-track identity is deliberately IGNORED in consolidation — packing
    // non-overlapping material from different tracks onto one target track is its whole purpose — and
    // nothing is lost when only one note sounds at a time.
    const std::vector<MidiLayoutNote> notes = {
        tracked(0, 0, 0, 10, 60, 73), tracked(1, 0, 10, 10, 67, 73),
        tracked(0, 0, 20, 10, 62, 73), tracked(1, 0, 30, 10, 69, 73)};
    MidiLayoutOptions options;
    options.maxTracks = 1;
    options.overflow = MidiLayoutOptions::Overflow::Consolidate;
    const MidiLayoutResult result = planMidiTrackLayout(notes, options);
    check(result.tracks.size() == 1,
          "the two source lanes are consolidated onto one target track, got " +
              std::to_string(result.tracks.size()));
    check(result.droppedNotes == 0, "packing across source tracks loses no note");
    check(lineContains(result, "consolidated"), "the consolidation is reported");
    check(noOverlapOnAnyTrack(notes, result), "the packed track does not overlap notes");

    // Instrument immutability applies in the pack too: a used target track must not take a different
    // program. With only one target track there is nowhere else for the second program, so its note is
    // counted exactly as an impossible-ceiling drop (the old law would have packed it and flipped the
    // track).
    const std::vector<MidiLayoutNote> mixedPrograms = {note(0, 0, 10, 60, 0), note(1, 10, 10, 72, 40)};
    const MidiLayoutResult packed = planMidiTrackLayout(mixedPrograms, options);
    check(packed.tracks.size() == 1, "the first program keeps the only target track");
    check(packed.droppedNotes == 1,
          "the second program is not packed onto a used track and is counted");
    check(noTrackMixesPrograms(mixedPrograms, packed), "no packed track carries two instruments");
    check(lineContains(packed, "dropped"), "the drop is reported");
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
    // The two new laws belong to VoiceLeading only: "Match current behaviour" must still reuse one
    // channel lane across a program change, exactly as the old importer did.
    const std::vector<MidiLayoutNote> mixedPrograms = {note(0, 0, 10, 60, 0), note(0, 10, 10, 72, 40)};
    const MidiLayoutResult oldLaw = planMidiTrackLayout(mixedPrograms, options);
    check(oldLaw.tracks.size() == 1, "the old mode still reuses one channel lane across a program change");
    check(oldLaw.trackOfNote[0] == oldLaw.trackOfNote[1], "and places both notes on that lane");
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
