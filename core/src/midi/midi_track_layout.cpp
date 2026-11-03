// Akao Sequencer — MIDI import track layout (docs/153 §153.5).
//
// The algorithm is a greedy interval colouring per channel with a ranked free-lane choice, plus a peak
// concurrency sweep for the hardware voice budget. The eager "reuse any free lane" rule keeps the track
// count at the interval graph's chromatic number (the peak overlap), which is the minimum any one-note
// per-track format can do; the ranking is what makes the choice musical instead of arbitrary.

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

// The ranked choice among free lanes. Lower is better.
long laneCost(const Lane& lane, const MidiLayoutNote& note) {
  long cost = 0;
  // 1. The lane's own instrument must match if it has one: an articulation change would make the lane
  //    carry two instruments, which the model can do only by a program change inside the stream. An UNUSED
  //    lane has no instrument yet, so it must not pay the mismatch (it already pays the unused-lane term
  //    below). Without `used`, an unused lane cost 101000 and a used lane with a different instrument cost
  //    100000, so every non-overlapping instrument packed onto Lane 0 (audit finding).
  if (lane.used && lane.program != note.program) cost += 100000;
  // 2. Voice leading: stay near the previous pitch. Drums have no pitch line, so this term is skipped.
  if (!note.drum) cost += std::abs(note.key - lane.lastKey);
  // 3. A used lane beats a lane that has never sounded (keeps the track count and the visual grouping).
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
  // bound, and a stable (tick, channel, input index) order keeps the result deterministic.
  std::vector<int> order(notes.size());
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&notes](int a, int b) {
    if (notes[static_cast<std::size_t>(a)].tick != notes[static_cast<std::size_t>(b)].tick) {
      return notes[static_cast<std::size_t>(a)].tick < notes[static_cast<std::size_t>(b)].tick;
    }
    if (notes[static_cast<std::size_t>(a)].channel != notes[static_cast<std::size_t>(b)].channel) {
      return notes[static_cast<std::size_t>(a)].channel < notes[static_cast<std::size_t>(b)].channel;
    }
    return a < b;
  });

  std::vector<Lane> lanes;
  auto newLane = [&](int channel, bool drum) -> int {
    Lane lane;
    lane.track = static_cast<int>(lanes.size());
    lane.channel = channel;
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
    // Today's law: reuse the lowest-index free lane on the same channel; create a new one if none is
    // free; when the ceiling is hit, steal the lane whose current note started earliest (that note is the
    // one the old importer truncated and lost). Kept as its own branch so "Match current behaviour" is a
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
          chosen = newLane(note.channel, note.drum);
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
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        const Lane& lane = lanes[i];
        if (lane.channel != note.channel || !laneFree(lane, note)) continue;
        const long cost = laneCost(lane, note);
        if (cost < bestCost || (cost == bestCost && chosen < 0)) {
          bestCost = cost;
          chosen = static_cast<int>(i);
        }
      }
      if (chosen < 0) {
        if (static_cast<int>(lanes.size()) < effectiveCeiling) {
          chosen = newLane(note.channel, note.drum);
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
  // The lanes above are per channel, so eight monophonic channels produce eight tracks even though only
  // one note sounds at a time. The target may offer 24 (FF7) or 8 (SNES) tracks: notes can be packed onto
  // a shared track wherever that track's previous note has finished sounding. The first-fit/nearest-key
  // rule keeps the packing deterministic; a note that fits NOWHERE means more notes sound at once than
  // the target has tracks, which no packing can fix — it is counted and the report says so.
  if (options.mode == MidiLayoutOptions::Mode::VoiceLeading &&
      options.overflow == MidiLayoutOptions::Overflow::Consolidate && options.maxTracks > 0 &&
      static_cast<int>(lanes.size()) > options.maxTracks) {
    const int before = static_cast<int>(lanes.size());
    lanes.clear();
    for (int slot = 0; slot < options.maxTracks; ++slot) (void)newLane(-1, false);
    std::fill(result.trackOfNote.begin(), result.trackOfNote.end(), -1);
    result.tracks.clear();
    for (const int noteIndex : order) {
      const MidiLayoutNote& note = notes[static_cast<std::size_t>(noteIndex)];
      int chosen = -1;
      long bestCost = std::numeric_limits<long>::max();
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        if (!laneFree(lanes[i], note)) continue;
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
