// Akao Sequencer — MIDI import track layout (docs/153 §153.5).
//
// The algorithm is a greedy interval colouring per (channel, source-track) partition with a ranked free-lane
// choice, plus a peak concurrency sweep for the hardware voice budget. The eager "reuse any free lane" rule
// keeps each partition's track count at the interval graph's chromatic number (the peak overlap), which is
// the minimum any one-note-per-track format can do; the ranking is what makes the choice musical instead of
// arbitrary. Two candidate FILTERS run before the ranking: instrument immutability (a used lane of a
// different program is not a candidate at all, so a program change forces a new lane rather than flipping an
// existing track's instrument) and the source-track partition (notes from a known SMF source track only share
// lanes with that same source track, so one channel's ProgramChanges cannot be stamped across imported tracks
// it does not own). Both are explained in the header's comment.

#include "akseq/midi/midi_track_layout.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

namespace akseq::midi {
namespace {

constexpr int kModelTrackCeiling = 64;

struct Lane {
  int track = 0;
  int channel = 0;
  int sourceTrack = -1;  // the SMF source track of this lane's notes (-1 = unpartitioned)
  int program = -1;
  int lastKey = 60;
  int notes = 0;
  std::int32_t freeAt = 0;
  std::int32_t onset = 0;  // when the lane's CURRENT note started (the steal rule needs it)
  int currentNote = -1;
  bool drum = false;
  bool used = false;
};

// Peak simultaneous notes over [tick, tick + duration). An end at exactly a start does not overlap it.
int peakSimultaneous(const std::vector<MidiLayoutNote>& notes) {
  struct Edge {
    std::int32_t tick;
    int delta;
    int note;
  };
  std::vector<Edge> edges;
  edges.reserve(notes.size() * 2);
  for (std::size_t i = 0; i < notes.size(); ++i) {
    const std::int32_t end = notes[i].tick + std::max<std::int32_t>(notes[i].duration, 1);
    edges.push_back(Edge{notes[i].tick, +1, static_cast<int>(i)});
    edges.push_back(Edge{end, -1, static_cast<int>(i)});
  }
  std::stable_sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.delta < b.delta;  // ends first: a note that stops where another starts is not simultaneous
  });
  int active = 0;
  int peak = 0;
  for (const Edge& edge : edges) {
    active += edge.delta;
    peak = std::max(peak, active);
  }
  return peak;
}

bool laneFree(const Lane& lane, const MidiLayoutNote& note) {
  return !lane.used || lane.freeAt <= note.tick;
}

// LAW 1 — instrument immutability, as a CANDIDATE FILTER (not a cost): a used lane that already carries a
// known program may not take a note of a different known program. There is no penalty path that still places
// the note: the lane is simply not a candidate, so the note takes a free same-program lane or forces a new
// lane instead of flipping the used lane's instrument. `program < 0` on either side is unknown/wildcard, so a
// caller that does not know the program keeps the old behaviour. (A wildcard lane's program is resolved by
// the first known program it receives; see place().)
bool laneProgramCompatible(const Lane& lane, const MidiLayoutNote& note) {
  if (!lane.used) return true;                             // no instrument yet: any note may start it
  if (lane.program < 0 || note.program < 0) return true;   // unknown = wildcard, never a mismatch
  return lane.program == note.program;
}

// LAW 2 — lane identity. A partitioned note (sourceTrack >= 0) may only join a lane of its own SMF source
// track; an unpartitioned note (sourceTrack < 0) keeps the old channel-only law and stays among the
// unpartitioned lanes. The channel test is the caller's (the consolidation pass deliberately packs across
// channels). Mixing the two kinds is not meaningful and is refused so neither kind can contaminate the other.
bool laneMatchesSource(const Lane& lane, const MidiLayoutNote& note) {
  if (note.sourceTrack >= 0) return lane.sourceTrack == note.sourceTrack;
  return lane.sourceTrack < 0;
}

// The ranked choice among the free, source-matched, program-compatible lanes. Lower is better.
long laneCost(const Lane& lane, const MidiLayoutNote& note) {
  long cost = 0;
  // 1. Voice leading: stay near the previous pitch. Drums have no pitch line, so this term is skipped.
  if (!note.drum) cost += std::abs(note.key - lane.lastKey);
  // 2. A used lane beats a lane that has never sounded (keeps the track count and the visual grouping).
  if (lane.notes == 0) cost += 1000;
  return cost;
}

}  // namespace

MidiLayoutResult planMidiTrackLayout(const std::vector<MidiLayoutNote>& notes,
                                     const MidiLayoutOptions& options) {
  MidiLayoutResult result;
  result.trackOfNote.assign(notes.size(), -1);
  if (notes.empty()) {
    result.lines.push_back("track layout: no notes to place");
    return result;
  }

  result.requiredVoices = peakSimultaneous(notes);

  // Work in input order but place in tick order: interval colouring by start time has the optimality
  // bound, and a stable (tick, channel, source track, input index) order keeps the result deterministic and
  // groups one source track's material by creation order.
  std::vector<int> order(notes.size());
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&notes](int a, int b) {
    if (notes[static_cast<std::size_t>(a)].tick != notes[static_cast<std::size_t>(b)].tick) {
      return notes[static_cast<std::size_t>(a)].tick < notes[static_cast<std::size_t>(b)].tick;
    }
    if (notes[static_cast<std::size_t>(a)].channel != notes[static_cast<std::size_t>(b)].channel) {
      return notes[static_cast<std::size_t>(a)].channel < notes[static_cast<std::size_t>(b)].channel;
    }
    if (notes[static_cast<std::size_t>(a)].sourceTrack != notes[static_cast<std::size_t>(b)].sourceTrack) {
      return notes[static_cast<std::size_t>(a)].sourceTrack <
             notes[static_cast<std::size_t>(b)].sourceTrack;
    }
    return a < b;
  });

  std::vector<Lane> lanes;
  // Count of lanes the VoiceLeading allocation had to create because every free lane in the note's
  // partition was a used lane of a different program (law 1). Reported when non-zero.
  int programForcedLanes = 0;
  auto newLane = [&](int channel, bool drum, int sourceTrack) -> int {
    Lane lane;
    lane.track = static_cast<int>(lanes.size());
    lane.channel = channel;
    lane.sourceTrack = sourceTrack;
    lane.program = -1;
    lane.drum = drum;
    lane.used = false;
    lanes.push_back(lane);
    return static_cast<int>(lanes.size()) - 1;
  };
  auto place = [&](int laneIndex, const MidiLayoutNote& note, int noteIndex) {
    Lane& lane = lanes[static_cast<std::size_t>(laneIndex)];
    if (!lane.used) {
      lane.used = true;
      lane.program = note.program;
      lane.drum = note.drum;
    } else if (lane.program < 0 && note.program >= 0) {
      // A lane whose first note had an unknown program resolves to the first known one it receives; from
      // then on law 1 applies to it like any other used lane.
      lane.program = note.program;
    }
    lane.lastKey = note.key;
    lane.notes += 1;
    lane.onset = note.tick;
    lane.currentNote = noteIndex;
    lane.freeAt = note.tick + std::max<std::int32_t>(note.duration, 1);
    result.trackOfNote[static_cast<std::size_t>(noteIndex)] = lane.track;
  };
  // The MODEL's ceiling is what bounds the assignment itself (64 tracks). The target's smaller format
  // ceiling is a separate budget: it is handled by the consolidation pass below (which can pack
  // non-overlapping material) or reported, never by refusing to create a lane the model can hold.
  const int effectiveCeiling = kModelTrackCeiling;

  // ---- allocation ---------------------------------------------------------------------------
  if (options.mode == MidiLayoutOptions::Mode::KeepCurrentAllocation) {
    // Today's law, verbatim: reuse the lowest-index free lane on the same channel; create a new one if none
    // is free; when the ceiling is hit, steal the lane whose current note started earliest (that note is the
    // one the old importer truncated and lost). Deliberately NO instrument immutability and NO source-track
    // partition here: those are VoiceLeading laws, and this branch exists so "Match current behaviour" is a
    // real guarantee, not an approximation.
    for (const int noteIndex : order) {
      const MidiLayoutNote& note = notes[static_cast<std::size_t>(noteIndex)];
      int chosen = -1;
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        if (lanes[i].channel == note.channel && laneFree(lanes[i], note)) {
          chosen = static_cast<int>(i);
          break;
        }
      }
      if (chosen < 0) {
        if (static_cast<int>(lanes.size()) < effectiveCeiling) {
          chosen = newLane(note.channel, note.drum, note.sourceTrack);
        } else {
          // Steal the channel's lane whose current note began earliest.
          std::int32_t oldestOnset = std::numeric_limits<std::int32_t>::max();
          for (std::size_t i = 0; i < lanes.size(); ++i) {
            if (lanes[i].channel != note.channel || lanes[i].freeAt <= note.tick) continue;
            if (lanes[i].onset < oldestOnset) {
              oldestOnset = lanes[i].onset;
              chosen = static_cast<int>(i);
            }
          }
          if (chosen >= 0) {
            const int stolen = lanes[static_cast<std::size_t>(chosen)].currentNote;
            if (stolen >= 0) result.trackOfNote[static_cast<std::size_t>(stolen)] = -1;
            ++result.droppedNotes;  // the stolen note is lost; the new one takes its lane
          }
        }
      }
      if (chosen >= 0) place(chosen, note, noteIndex);
      else ++result.droppedNotes;
    }
  } else {
    for (const int noteIndex : order) {
      const MidiLayoutNote& note = notes[static_cast<std::size_t>(noteIndex)];
      int chosen = -1;
      long bestCost = std::numeric_limits<long>::max();
      // True when a free, source-matched lane existed but was refused by law 1 (a used lane of a different
      // program): then a new lane is created BECAUSE of the program change, and the report counts it.
      bool blockedByProgram = false;
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        const Lane& lane = lanes[i];
        if (lane.channel != note.channel) continue;
        if (!laneMatchesSource(lane, note)) continue;
        if (!laneFree(lane, note)) continue;
        if (!laneProgramCompatible(lane, note)) {
          blockedByProgram = true;
          continue;
        }
        const long cost = laneCost(lane, note);
        if (cost < bestCost || (cost == bestCost && chosen < 0)) {
          bestCost = cost;
          chosen = static_cast<int>(i);
        }
      }
      if (chosen < 0) {
        if (static_cast<int>(lanes.size()) < effectiveCeiling) {
          chosen = newLane(note.channel, note.drum, note.sourceTrack);
          if (blockedByProgram) ++programForcedLanes;
        } else {
          // The track ceiling is the model's, not a policy: no lane can take a simultaneous note. The
          // converter reports this and the modal already warned; the note is counted as dropped rather
          // than silently overlapped on a lane that is still sounding.
          ++result.droppedNotes;
          continue;
        }
      }
      place(chosen, note, noteIndex);
    }
  }

  // ---- track budget: consolidate when the assignment needs more tracks than the target holds -------
  //
  // THIS IS THE USER'S "merge downs to tracks not currently in use at the time" CASE, at import time.
  // The lanes above are per (channel, source track), so eight monophonic channels produce eight tracks even
  // though only one note sounds at a time. The target may offer 24 (FF7) or 8 (SNES) tracks: notes can be
  // packed onto a shared track wherever that track's previous note has finished sounding. The
  // first-fit/nearest-key rule keeps the packing deterministic; a note that fits NOWHERE means more notes
  // sound at once than the target has tracks, which no packing can fix — it is counted and the report says
  // so.
  //
  // TWO LAWS DO NOT BOTH APPLY HERE:
  //   * the source-track identity is deliberately IGNORED: packing non-overlapping material from different
  //     channels AND different source tracks onto one target track is the whole point of consolidation, so
  //     a slot may take any source track (and any channel) that is free at the time;
  //   * instrument immutability still applies: a USED slot must not take a note of a different program, so
  //     a target track never gains a program change by being packed. If no free same-program slot exists,
  //     the note is counted as dropped exactly as an impossible-ceiling drop always has been.
  if (options.mode == MidiLayoutOptions::Mode::VoiceLeading &&
      options.overflow == MidiLayoutOptions::Overflow::Consolidate && options.maxTracks > 0 &&
      static_cast<int>(lanes.size()) > options.maxTracks) {
    const int before = static_cast<int>(lanes.size());
    lanes.clear();
    for (int slot = 0; slot < options.maxTracks; ++slot) (void)newLane(-1, false, -1);
    std::fill(result.trackOfNote.begin(), result.trackOfNote.end(), -1);
    result.tracks.clear();
    for (const int noteIndex : order) {
      const MidiLayoutNote& note = notes[static_cast<std::size_t>(noteIndex)];
      int chosen = -1;
      long bestCost = std::numeric_limits<long>::max();
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        if (!laneFree(lanes[i], note)) continue;
        if (!laneProgramCompatible(lanes[i], note)) continue;  // law 1 applies in the pack too
        const long cost = laneCost(lanes[i], note);
        if (cost < bestCost || (cost == bestCost && chosen < 0)) {
          bestCost = cost;
          chosen = static_cast<int>(i);
        }
      }
      if (chosen < 0) {
        ++result.droppedNotes;
        continue;
      }
      place(chosen, note, noteIndex);
    }
    std::ostringstream line;
    line << "track layout: consolidated " << before << " tracks onto the target's " << options.maxTracks
         << " (packed wherever a track was free)";
    result.lines.push_back(line.str());
  }

  // ---- voice budget: over the hardware's simultaneous voice count ---------------------------
  if (options.maxVoices > 0 && result.requiredVoices > options.maxVoices) {
    if (options.overflow == MidiLayoutOptions::Overflow::Steal) {
      // Walk the peak-concurrency events; whenever the active set exceeds the voice count, drop the
      // quietest active note (ties: latest start, then highest input index) and count it.
      struct Edge {
        std::int32_t tick;
        int delta;
        int note;
      };
      std::vector<Edge> edges;
      for (std::size_t i = 0; i < notes.size(); ++i) {
        const std::int32_t end = notes[i].tick + std::max<std::int32_t>(notes[i].duration, 1);
        edges.push_back(Edge{notes[i].tick, +1, static_cast<int>(i)});
        edges.push_back(Edge{end, -1, static_cast<int>(i)});
      }
      std::stable_sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return a.delta < b.delta;
      });
      std::vector<int> active;
      for (const Edge& edge : edges) {
        if (edge.delta == -1) {
          active.erase(std::remove(active.begin(), active.end(), edge.note), active.end());
          continue;
        }
        active.push_back(edge.note);
        while (static_cast<int>(active.size()) > options.maxVoices) {
          std::size_t victim = 0;
          for (std::size_t i = 1; i < active.size(); ++i) {
            const MidiLayoutNote& candidate = notes[static_cast<std::size_t>(active[i])];
            const MidiLayoutNote& best = notes[static_cast<std::size_t>(active[victim])];
            if (candidate.velocity < best.velocity) {
              victim = i;
            } else if (candidate.velocity == best.velocity) {
              const int candidateTrack = result.trackOfNote[static_cast<std::size_t>(active[i])];
              const int bestTrack = result.trackOfNote[static_cast<std::size_t>(active[victim])];
              if (candidateTrack > bestTrack) victim = i;
            }
          }
          const int dropped = active[victim];
          result.trackOfNote[static_cast<std::size_t>(dropped)] = -1;
          ++result.droppedNotes;
          active.erase(active.begin() + static_cast<std::ptrdiff_t>(victim));
        }
      }
    }
  }

  // ---- materialise the tracks ---------------------------------------------------------------
  for (std::size_t i = 0; i < notes.size(); ++i) {
    const int track = result.trackOfNote[i];
    if (track < 0) continue;
    if (track >= static_cast<int>(result.tracks.size())) {
      result.tracks.resize(static_cast<std::size_t>(track) + 1, MidiLayoutTrack{});
    }
    MidiLayoutTrack& out = result.tracks[static_cast<std::size_t>(track)];
    const MidiLayoutNote& note = notes[i];
    out.notes.push_back(static_cast<int>(i));
    out.firstTick = out.notes.size() == 1 ? note.tick : std::min(out.firstTick, note.tick);
    out.lastTick = std::max(out.lastTick, note.tick + std::max<std::int32_t>(note.duration, 1));
    out.minKey = std::min(out.minKey, note.key);
    out.maxKey = std::max(out.maxKey, note.key);
    out.program = out.program < 0 ? note.program : out.program;
    out.drum = out.drum || note.drum;
  }
  result.overTrackBudget =
      options.maxTracks > 0 && static_cast<int>(result.tracks.size()) > options.maxTracks;

  // ---- deterministic report lines -----------------------------------------------------------
  {
    std::ostringstream line;
    line << "track layout: " << notes.size() << " note(s) -> " << result.tracks.size()
         << " track(s); peak simultaneous " << result.requiredVoices;
    if (options.maxTracks > 0) line << ", target track ceiling " << options.maxTracks;
    if (options.maxVoices > 0) line << ", target voices " << options.maxVoices;
    result.lines.push_back(line.str());
  }
  if (programForcedLanes > 0) {
    // Law 1's own line, so the modal can say why the track count grew and no lane's program is a flip.
    std::ostringstream line;
    line << "track layout: " << programForcedLanes
         << " program-change lane(s) forced by instrument immutability";
    result.lines.push_back(line.str());
  }
  if (result.overTrackBudget) {
    std::ostringstream line;
    line << "track layout: " << result.tracks.size() << " tracks exceed the target's "
         << options.maxTracks << " (consolidate or choose another target)";
    result.lines.push_back(line.str());
  }
  if (options.maxVoices > 0 && result.requiredVoices > options.maxVoices) {
    std::ostringstream line;
    line << "track layout: " << result.requiredVoices << " notes sound at once but the target holds "
         << options.maxVoices << " voices";
    if (result.droppedNotes > 0) line << "; " << result.droppedNotes << " note(s) dropped by the steal policy";
    else line << "; the target cannot play this without dropping notes (choose the steal policy or re-voice it)";
    result.lines.push_back(line.str());
  } else if (result.droppedNotes > 0) {
    std::ostringstream line;
    line << "track layout: " << result.droppedNotes << " note(s) dropped to fit the track ceiling";
    result.lines.push_back(line.str());
  }
  return result;
}

}  // namespace akseq::midi
