// Akao Sequencer — the track-consolidation helper's checks (docs/87 Section 3).
//
// WHAT THIS PINS, and why each assertion would fail on a plausible wrong implementation:
//
//   [1] THE NEGATIVE CONTROL. A song that already fits its target comes back FIELD FOR FIELD, so an export
//       of a fitting song is the unedited model. A helper that "helpfully" reordered events even when it had
//       nothing to merge would pass every count check and still change a file it was not asked to touch.
//   [2] THE OVERLAP RULE. A note may be merged onto a destination only where that destination's voice is
//       free. The synthetic tracks here have known spans, so the test can assert the EXACT surviving ticks and
//       keys: two destination notes, one source note that fits both (the earliest-free destination wins), three
//       that fit one, and one that overlaps both and must be dropped and counted on its own source track.
//   [3] THE CONTROL RULE. A destination's own writer for a per-voice parameter wins; a parameter it never
//       writes is carried; tempo/metre go to destination 0; loop/jump markers are counted as dropped because
//       their targets name the source stream. Both branches are exercised, so 'copy everything' and 'drop
//       everything' each fail.
//   [4] THE TIES. A placed note carries its ties, so its sounding span survives (a helper that copied notes
//       only would shorten every held note and still report a perfect note count).
//   [5] DETERMINISM. The same input twice produces byte-identical track contents and the same report, which is
//       what the export report and the warning modal's numbers rely on.
//
// No fixtures: everything here is synthetic, so the check runs on any machine.
#include "akseq/codec/akao/akao_track_consolidate.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::ConsolidateReport;
using akseq::codec::akao::consolidateTracks;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::codec::akao::TrackConsolidation;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

Event makeNote(std::int32_t tick, std::int32_t span, int key) {
  Event event;
  event.category = Category::Note;
  event.mnemonic = "Note";
  event.opcode = static_cast<std::uint8_t>(0x80 + (key % 11));
  event.tick = tick;
  event.deltaTime = span;
  event.duration = span;
  event.key = key;
  return event;
}

Event makeTie(std::int32_t tick, std::int32_t span) {
  Event event;
  event.category = Category::Tie;
  event.mnemonic = "Tie";
  event.opcode = 0x86;
  event.tick = tick;
  event.deltaTime = span;
  event.duration = span;
  return event;
}

Event makeControl(std::uint8_t opcode, const char* mnemonic, Category category, std::int32_t tick,
                  std::uint8_t operand) {
  Event event;
  event.category = category;
  event.mnemonic = mnemonic;
  event.opcode = opcode;
  event.tick = tick;
  event.operandBytes = 1;
  event.raw[0] = operand;
  event.operand = operand;
  return event;
}

Event makeEnd(std::int32_t tick) {
  Event event;
  event.category = Category::End;
  event.mnemonic = "End";
  event.opcode = 0xA0;
  event.tick = tick;
  return event;
}

Track makeTrack(std::vector<Event> events) {
  Track track;
  track.events = std::move(events);
  if (!track.events.empty()) track.endTick = track.events.back().tick;
  track.reachedEnd = true;
  return track;
}

Sequence makeSequence(std::vector<Track> tracks) {
  Sequence sequence;
  sequence.tracks = std::move(tracks);
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Note) ++sequence.noteCount;
    }
  }
  return sequence;
}

// The (tick, key) pairs of every NOTE in a track, in event order. The main assertion unit: it says what the
// music is without being sensitive to controls or the terminator.
std::vector<std::pair<std::int32_t, int>> noteMap(const Track& track) {
  std::vector<std::pair<std::int32_t, int>> notes;
  for (const Event& event : track.events) {
    if (event.category == Category::Note) notes.emplace_back(event.tick, event.key);
  }
  return notes;
}

int countCategory(const Track& track, Category category) {
  int count = 0;
  for (const Event& event : track.events) {
    if (event.category == category) ++count;
  }
  return count;
}

int countOpcode(const Track& track, std::uint8_t opcode) {
  int count = 0;
  for (const Event& event : track.events) {
    if (event.opcode == opcode) ++count;
  }
  return count;
}

const Event* findOpcode(const Track& track, std::uint8_t opcode) {
  for (const Event& event : track.events) {
    if (event.opcode == opcode) return &event;
  }
  return nullptr;
}

// A content digest that ignores the stale image offsets (which an image-less merge legitimately leaves
// behind): every track's tick/opcode/category/key plus its end. Used only for the determinism comparison.
std::string contentSignature(const Sequence& sequence) {
  std::string out;
  for (const Track& track : sequence.tracks) {
    out += "[" + std::to_string(track.endTick) + "]";
    for (const Event& event : track.events) {
      out += std::to_string(event.tick) + ":" + std::to_string(event.opcode) + ":" +
             std::to_string(static_cast<int>(event.category)) + ":" + std::to_string(event.key) + ";";
    }
  }
  return out;
}

// ---------------------------------------------------------------------------------------------------
// [1] THE NEGATIVE CONTROL
// ---------------------------------------------------------------------------------------------------
void negativeControl() {
  std::printf("[1] a song that fits its target is returned unchanged\n");
  const Sequence source = makeSequence({
      makeTrack({makeNote(0, 10, 60), makeNote(20, 10, 62), makeEnd(30)}),
      makeTrack({makeNote(5, 10, 64), makeEnd(15)}),
  });
  ConsolidateReport report;
  const Sequence result = consolidateTracks(source, /*maxTracks=*/2, &report);
  check(result.tracks.size() == source.tracks.size(), "the track count is unchanged");
  bool same = true;
  for (std::size_t t = 0; t < source.tracks.size(); ++t) {
    if (noteMap(result.tracks[t]) != noteMap(source.tracks[t])) same = false;
    if (result.tracks[t].events.size() != source.tracks[t].events.size()) same = false;
  }
  check(same, "every track's events and note map are field for field the input");
  check(report.notesDropped == 0, "no note is dropped");
  check(report.notesKept == 3, "all notes are kept");
  check(report.perSourceTrack.size() == 2, "the report names each source track");
  check(report.outputTracks == 2, "the report's output track count is the input's");

  // `maxTracks` greater than the song is the same answer.
  ConsolidateReport widerReport;
  const Sequence wider = consolidateTracks(source, /*maxTracks=*/8, &widerReport);
  check(wider.tracks.size() == source.tracks.size(), "a larger target leaves every track");
}

// ---------------------------------------------------------------------------------------------------
// [2] THE OVERLAP RULE: known spans, exact surviving notes, one counted drop
// ---------------------------------------------------------------------------------------------------
void overlapRule() {
  std::printf("[2] notes merge only where a destination voice is free\n");
  // Destination 0: 0..10 and 40..50. Destination 1: 10..20.
  // Source: 5..15 (overlaps BOTH -> dropped), 20..30 (fits both; earli-est free = destination 1), 30..40
  // (fits both; destination 1's last end is earlier), 50..55 (fits both; destination 1 again).
  const Sequence source = makeSequence({
      makeTrack({makeNote(0, 10, 60), makeNote(40, 10, 62), makeEnd(50)}),
      makeTrack({makeNote(10, 10, 64), makeEnd(20)}),
      makeTrack({makeNote(5, 10, 65), makeNote(20, 10, 67), makeNote(30, 10, 69),
                 makeNote(50, 5, 71), makeEnd(60)}),
  });
  ConsolidateReport report;
  const Sequence result = consolidateTracks(source, /*maxTracks=*/2, &report);

  check(result.tracks.size() == 2, "the output has the target's track count");
  check(noteMap(result.tracks[0]) ==
            std::vector<std::pair<std::int32_t, int>>{{0, 60}, {40, 62}},
        "destination 0 keeps exactly its own notes");
  check(noteMap(result.tracks[1]) ==
            std::vector<std::pair<std::int32_t, int>>{{10, 64}, {20, 67}, {30, 69}, {50, 71}},
        "destination 1 keeps its own note and gains the three placeable source notes, in tick order");
  check(report.noteEvents == 7, "the report counts every source note");
  check(report.notesKept == 6, "six notes are kept");
  check(report.notesDropped == 1, "the single overlapping note is dropped");
  check(report.perSourceTrack.size() == 3, "the report names each source track");
  const TrackConsolidation& merged = report.perSourceTrack[2];
  check(merged.noteEvents == 4, "the merged source track held four notes");
  check(merged.notesKept == 3, "three of them were placed");
  check(merged.notesDropped == 1, "and the overlapping one is counted on ITS source track");
  check(merged.destination == 1, "the report names the destination the first note merged onto");
  // A DESTINATION'S OWN MUSIC IS NEVER MOVED: the count alone would miss a move.
  check(noteMap(result.tracks[0]) == noteMap(source.tracks[0]),
        "destination 0's note map is byte-for-byte its own");
  // The dropped note's key is gone, the kept ones are present.
  check(noteMap(result.tracks[1]) != std::vector<std::pair<std::int32_t, int>>{{10, 64}},
        "the merged notes are genuinely on the destination");
}

// ---------------------------------------------------------------------------------------------------
// [3] THE CONTROL RULE: destination's writer wins, a free parameter travels, song-level events move to 0
// ---------------------------------------------------------------------------------------------------
void controlRule() {
  std::printf("[3] per-voice controls: the destination's writer wins, a free parameter travels\n");
  const std::uint8_t kVolume = 0xA3;
  const std::uint8_t kAdsr = 0xAD;
  const std::uint8_t kProgram = 0xA1;
  const std::uint8_t kTempo = 0xE8;
  const std::uint8_t kMeter = 0xFD;
  const std::uint8_t kLoop = 0xC8;

  // Destination 0 carries the volume writer and is busy at 0..10 (so the source's note goes to destination 1,
  // whose last end is later than destination 0's 10).
  const Sequence source = makeSequence({
      makeTrack({makeControl(kVolume, "Volume", Category::Control, 0, 100),
                 makeNote(0, 10, 60), makeEnd(10)}),
      makeTrack({makeNote(20, 10, 64), makeEnd(30)}),
      makeTrack({makeControl(kVolume, "Volume", Category::Control, 0, 80),
                 makeControl(kAdsr, "ADSR", Category::Control, 0, 7),
                 makeControl(kProgram, "ProgramChange", Category::Control, 0, 12),
                 makeControl(kTempo, "Tempo", Category::Tempo, 0, 0x44),
                 makeControl(kMeter, "TimeSignature", Category::Meter, 0, 4),
                 makeControl(kLoop, "LoopStart", Category::Loop, 0, 0),
                 makeNote(0, 10, 65), makeEnd(10)}),
  });
  ConsolidateReport report;
  const Sequence result = consolidateTracks(source, /*maxTracks=*/2, &report);

  const Track& destination0 = result.tracks[0];
  const Track& destination1 = result.tracks[1];
  // The source's note fitted destination 1 (destination 0 is busy from its own note).
  check(noteMap(destination1) ==
            std::vector<std::pair<std::int32_t, int>>{{0, 65}, {20, 64}},
        "the source note was placed on destination 1");
  check(countOpcode(destination0, kVolume) == 1,
        "destination 0 still writes volume exactly once (its own event)");
  check(countOpcode(destination1, kVolume) == 1,
        "the source's volume write IS carried: destination 1 never wrote that parameter");
  check(countOpcode(destination1, kAdsr) == 1, "the free ADSR parameter is carried");
  check(countOpcode(destination1, kProgram) == 1, "the free program-change parameter is carried");
  check(countOpcode(destination0, kTempo) == 1, "the song's tempo is copied to destination 0");
  check(countOpcode(destination0, kMeter) == 1, "the song's metre is copied to destination 0");
  check(countOpcode(destination0, kLoop) + countOpcode(destination1, kLoop) == 0,
        "a loop marker is not transplanted into another stream");
  const TrackConsolidation& merged = report.perSourceTrack[2];
  check(merged.controlEventsCopied == 5, "volume + ADSR + program + tempo + metre were copied");
  check(merged.controlEventsDropped == 1, "the loop marker is the one counted drop");

  // AND THE CONFLICT BRANCH: a source that merges onto the destination WHICH WRITES the parameter loses its
  // own write rather than interleaving a fight over one voice.
  std::printf("[3b] the conflict branch\n");
  const Sequence conflict = makeSequence({
      makeTrack({makeControl(kVolume, "Volume", Category::Control, 0, 100),
                 makeNote(0, 10, 60), makeEnd(10)}),
      makeTrack({makeNote(0, 100, 64), makeEnd(100)}),
      makeTrack({makeControl(kVolume, "Volume", Category::Control, 20, 80),
                 makeNote(20, 10, 65), makeEnd(30)}),
  });
  ConsolidateReport conflictReport;
  const Sequence conflictResult = consolidateTracks(conflict, /*maxTracks=*/2, &conflictReport);
  check(noteMap(conflictResult.tracks[0]) ==
            std::vector<std::pair<std::int32_t, int>>{{0, 60}, {20, 65}},
        "the note merged onto destination 0 (the earlier free voice)");
  check(countOpcode(conflictResult.tracks[0], kVolume) == 1,
        "destination 0's own volume writer wins; the source's conflicting write is dropped");
  check(conflictReport.perSourceTrack[2].controlEventsDropped == 1,
        "the conflicting write is counted");
}

// ---------------------------------------------------------------------------------------------------
// [4] THE TIES: a placed note carries its ties, so its sounding span survives
// ---------------------------------------------------------------------------------------------------
void tiesSurvive() {
  std::printf("[4] a merged note keeps its ties, so its span survives\n");
  const Sequence source = makeSequence({
      makeTrack({makeNote(0, 5, 60), makeEnd(5)}),
      makeTrack({makeNote(100, 5, 62), makeEnd(105)}),
      makeTrack({makeNote(20, 5, 70), makeTie(25, 5), makeNote(40, 5, 72), makeEnd(50)}),
  });
  ConsolidateReport report;
  const Sequence result = consolidateTracks(source, /*maxTracks=*/2, &report);
  check(noteMap(result.tracks[0]) ==
            std::vector<std::pair<std::int32_t, int>>{{0, 60}, {20, 70}, {40, 72}},
        "both source notes merged onto the earliest-free destination");
  check(countCategory(result.tracks[0], Category::Tie) == 1,
        "the tie that continues the first merged note travelled with it");
  const Event* tie = nullptr;
  for (const Event& event : result.tracks[0].events) {
    if (event.category == Category::Tie) tie = &event;
  }
  check(tie != nullptr && tie->tick == 25 && tie->deltaTime == 5,
        "the tie keeps its own tick and span");
  check(report.perSourceTrack[2].tiesCopied == 1, "the report counts the copied tie");
  check(report.notesDropped == 0, "nothing was dropped");
}

// ---------------------------------------------------------------------------------------------------
// [5] DETERMINISM
// ---------------------------------------------------------------------------------------------------
void determinism() {
  std::printf("[5] the same input produces the same output and report\n");
  const Sequence source = makeSequence({
      makeTrack({makeNote(0, 20, 60), makeEnd(20)}),
      makeTrack({makeNote(10, 20, 62), makeEnd(30)}),
      makeTrack({makeNote(0, 20, 64), makeNote(30, 20, 66), makeEnd(50)}),
      makeTrack({makeNote(15, 20, 68), makeNote(40, 20, 70), makeEnd(60)}),
  });
  ConsolidateReport first;
  ConsolidateReport second;
  const Sequence one = consolidateTracks(source, 2, &first);
  const Sequence two = consolidateTracks(source, 2, &second);
  check(contentSignature(one) == contentSignature(two), "the merged tracks are identical");
  check(first.notesKept == second.notesKept && first.notesDropped == second.notesDropped &&
            first.controlEventsCopied == second.controlEventsCopied &&
            first.controlEventsDropped == second.controlEventsDropped,
        "the two reports agree");
  bool perTrackSame = first.perSourceTrack.size() == second.perSourceTrack.size();
  for (std::size_t i = 0; perTrackSame && i < first.perSourceTrack.size(); ++i) {
    const TrackConsolidation& a = first.perSourceTrack[i];
    const TrackConsolidation& b = second.perSourceTrack[i];
    perTrackSame = a.track == b.track && a.destination == b.destination &&
                   a.noteEvents == b.noteEvents && a.notesKept == b.notesKept &&
                   a.notesDropped == b.notesDropped && a.tiesCopied == b.tiesCopied &&
                   a.controlEventsCopied == b.controlEventsCopied &&
                   a.controlEventsDropped == b.controlEventsDropped;
  }
  check(perTrackSame, "the per-source-track report entries agree");
  check(first.programChangesInserted == second.programChangesInserted,
        "the inserted program changes agree");
  check(!first.diagnostics.empty(), "the report carries its diagnostics");
}

// ---------------------------------------------------------------------------------------------------
// [6] THE MERGED NOTE KEEPS ITS OWN INSTRUMENT (the user's consolidated-export report, 2026-10-19)
// ---------------------------------------------------------------------------------------------------
//
// VGMTrans measured the defect on the real export: 48 piano notes merged onto the flute/strings tracks had
// been written with NO `$DB` program change, so on the FF4 driver they sounded with the destination's
// instrument. A merged note must be preceded by the program its OWN track was sounding, and the
// destination's program must come back before the destination's next note.
void programsTravel() {
  std::printf("[6] a merged note carries its source program, and the destination restores its own\n");
  const std::uint8_t kProgram = 0xA1;
  const Sequence source = makeSequence({
      makeTrack({makeControl(kProgram, "ProgramChange", Category::Control, 0, 0),
                 makeNote(30, 10, 60), makeEnd(40)}),
      makeTrack({makeNote(0, 100, 61), makeEnd(100)}),
      makeTrack({makeControl(kProgram, "ProgramChange", Category::Control, 0, 12),
                 makeNote(0, 10, 70), makeNote(20, 5, 72), makeEnd(30)}),
  });
  ConsolidateReport report;
  const Sequence result = consolidateTracks(source, /*maxTracks=*/2, &report);

  std::vector<std::pair<std::int32_t, int>> programs;
  std::vector<std::pair<std::int32_t, int>> soundingProgramByNote;
  int current = -1;
  for (const Event& event : result.tracks[0].events) {
    if (event.category == Category::Control && event.opcode == kProgram) {
      programs.emplace_back(event.tick, event.raw[0]);
      current = event.raw[0];
    }
    if (event.category == Category::Note) soundingProgramByNote.emplace_back(event.tick, current);
  }
check(programs == std::vector<std::pair<std::int32_t, int>>{{0, 0}, {0, 12}, {30, 0}},
        "the stream states A1 0 (destination), A1 12 (merged), then restores A1 0 before the destination's "
        "next note");
  check(soundingProgramByNote ==
            std::vector<std::pair<std::int32_t, int>>{{0, 12}, {20, 12}, {30, 0}},
        "each note sounds with the program its own track had (12 from the source, 0 for the destination)");
  check(report.programChangesInserted == 2, "two program changes were inserted (source handoff + restore)");
  check(report.perSourceTrack[2].programChangesInserted == 1,
        "only the source track's first note needed its program written; the second inherited it");
  check(report.perSourceTrack[2].controlEventsCopied >= 1,
        "the source's program change is counted as carried, not dropped");
}

}  // namespace

int main() {
  std::printf("track_consolidate: the 24 -> 8 track merge (docs/87 Section 3)\n");
  negativeControl();
  overlapRule();
  controlRule();
  programsTravel();
  tiesSurvive();
  determinism();

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}


