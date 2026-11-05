// Akao Sequencer — the MIDI auto-slur planner (midi_slur.h).
//
// The algorithm is short on purpose: sort each source track by tick, refuse a track that is not one
// sounding voice, then take the maximal runs of notes whose spans touch or overlap. All the judgement
// lives in the header (the law and the file:line evidence for it); this file only executes it.

#include "akseq/midi/midi_slur.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace akseq::midi {
namespace {

// A note in tick order, carrying the index it has in the caller's vector.
struct OrderedNote {
  std::int32_t tick = 0;
  std::int32_t end = 0;  // tick + max(duration, 1)
  int key = 60;
  int index = 0;
};

std::int32_t noteEnd(const SlurNote& note) {
  // The player's own clamp (player.cpp:1352): a note with no duration still holds its key for one tick.
  return note.tick + std::max<std::int32_t>(note.duration, 1);
}

// WHY THIS TRACK IS NOT ONE SOUNDING VOICE, as an English sentence; empty when it is one voice.
//
// Two notes on one tick are a chord - one driver track has one voice, so a slur cannot retune two notes
// that start together (the user's piano). A note that is still sounding when a LATER note starts is a held
// voice under a moving line, unless the later note is simply the next note in tick order - in that case
// the overlap is the sequencer's legato writing and the player slur condition already expects it
// (player.cpp:1353). Only the ends of notes BEFORE the immediate predecessor matter for the second test:
// a note that ends exactly on the onset does not sound with it (the player's `prevNoteEnd >= e.tick` also
// treats "ends on the tick" as still connected, which is the transition, not a simultaneous voice).
std::string polyphonyReason(const std::vector<OrderedNote>& track) {
  if (track.size() < 2) return {};
  // The latest end among notes 0 .. i-2 while walking note i; `heldIndex` names the note that owns it.
  std::int32_t heldEnd = std::numeric_limits<std::int32_t>::lowest();
  int heldIndex = -1;
  for (std::size_t i = 1; i < track.size(); ++i) {
    if (track[i].tick == track[i - 1].tick) {
      std::ostringstream line;
      line << "two notes start on tick " << track[i].tick << " (keys " << track[i - 1].key << " and "
           << track[i].key << "): a chord is two voices and one slur retunes one";
      return line.str();
    }
    if (heldIndex >= 0 && heldEnd > track[i].tick) {
      const OrderedNote& held = track[static_cast<std::size_t>(heldIndex)];
      std::ostringstream line;
      line << "the note at tick " << held.tick << " (key " << held.key << ", end " << held.end
           << ") still sounds when the note at tick " << track[i].tick
           << " starts: a held voice under a moving line is not a slur";
      return line.str();
    }
    const std::int32_t end = track[i - 1].end;
    if (heldIndex < 0 || end > heldEnd) {
      heldEnd = end;
      heldIndex = static_cast<int>(i - 1);
    }
  }
  return {};
}

void appendLine(const std::string& line, SlurPlan& plan) { plan.lines.push_back(line); }

}  // namespace

SlurPlan planSlurs(const std::vector<SlurNote>& notes, const SlurOptions& options) {
  SlurPlan plan;
  if (notes.empty()) {
    appendLine("slur: no notes", plan);
    return plan;
  }

  const int minRunNotes = std::max(options.minRunNotes, 2);
  const int maxGapTicks = std::max(options.maxGapTicks, 0);

  // Group by source track and walk the groups in source-track order, so the plan and its lines are
  // deterministic whatever order the caller supplied the notes in. A std::map is the order.
  std::map<int, std::vector<int>> indexesByTrack;
  for (std::size_t i = 0; i < notes.size(); ++i) {
    indexesByTrack[notes[i].sourceTrack].push_back(static_cast<int>(i));
  }

  for (const auto& entry : indexesByTrack) {
    const int sourceTrack = entry.first;
    const std::vector<int>& indexes = entry.second;
    std::vector<OrderedNote> track;
    track.reserve(indexes.size());
    for (const int index : indexes) {
      const SlurNote& note = notes[static_cast<std::size_t>(index)];
      OrderedNote ordered;
      ordered.tick = note.tick;
      ordered.end = noteEnd(note);
      ordered.key = note.key;
      ordered.index = index;
      track.push_back(ordered);
    }
    // Tick order; key and input index only break ties, so a chord is refused with a stable explanation.
    std::stable_sort(track.begin(), track.end(), [](const OrderedNote& a, const OrderedNote& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      if (a.key != b.key) return a.key < b.key;
      return a.index < b.index;
    });

    ++plan.tracksConsidered;

    const std::string refused = polyphonyReason(track);
    if (!refused.empty()) {
      ++plan.tracksRefusedPolyphonic;
      std::ostringstream line;
      line << "slur: source track " << sourceTrack << " (" << track.size() << " note(s)): refused - "
           << refused;
      appendLine(line.str(), plan);
      continue;
    }

    // The track is one voice: take the maximal runs of notes whose spans touch or overlap (with the
    // caller's gap tolerance). A gap ends the run and is counted so the report can say why.
    std::vector<SlurRun> trackRuns;
    int notesInRuns = 0;
    int gapBreaks = 0;
    const auto closeRun = [&](std::size_t begin, std::size_t end) {
      if (end - begin < static_cast<std::size_t>(minRunNotes)) return;
      SlurRun run;
      run.sourceTrack = sourceTrack;
      run.onTick = track[begin].tick;
      run.offTick = track[end - 1].end;
      run.notes = static_cast<int>(end - begin);
      run.noteIndexes.reserve(end - begin);
      for (std::size_t i = begin; i < end; ++i) run.noteIndexes.push_back(track[i].index);
      notesInRuns += run.notes;
      trackRuns.push_back(std::move(run));
    };
    std::size_t runStart = 0;
    for (std::size_t i = 1; i < track.size(); ++i) {
      const std::int32_t gap = track[i].tick - track[i - 1].end;
      if (gap > maxGapTicks) {
        ++gapBreaks;
        closeRun(runStart, i);
        runStart = i;
      }
    }
    closeRun(runStart, track.size());
    plan.transitionsRefusedGap += gapBreaks;

    {
      std::ostringstream line;
      line << "slur: source track " << sourceTrack << " (" << track.size() << " note(s)): ";
      if (trackRuns.empty()) {
        line << "eligible, no run";
      } else {
        line << trackRuns.size() << " run(s), " << notesInRuns << " note(s), " << gapBreaks
             << " gap break(s)";
      }
      appendLine(line.str(), plan);
    }
    if (!trackRuns.empty()) {
      ++plan.tracksSlurred;
      plan.notesSlurred += notesInRuns;
      for (SlurRun& run : trackRuns) plan.runs.push_back(std::move(run));
    }
  }

  {
    std::ostringstream summary;
    summary << "slur: " << plan.tracksConsidered << " source track(s), " << notes.size() << " note(s): "
            << plan.tracksSlurred << " slurred, " << plan.tracksRefusedPolyphonic
            << " refused (polyphonic), "
            << (plan.tracksConsidered - plan.tracksSlurred - plan.tracksRefusedPolyphonic)
            << " with no run; " << plan.runs.size() << " run(s), " << plan.notesSlurred
            << " note(s) slurred, " << plan.transitionsRefusedGap << " gap break(s)";
    plan.lines.insert(plan.lines.begin(), summary.str());
  }
  return plan;
}

}  // namespace akseq::midi
