// Akao Sequencer — track consolidation for an output target with fewer channels than the song has tracks.
// See `akao_track_consolidate.h` for the contract (docs/87 Section 3 is the round's design).
//
// THE SHAPE OF THE ALGORITHM, in one paragraph: the first `maxTracks` tracks are destinations and keep every
// note they have; each later source track is offered to them note by note, in tick order, and a note is
// placed only on a destination whose sounding spans do not intersect it. The note carries its ties, so its
// duration survives; what fits nowhere is dropped and counted per source track. Non-note events follow the
// per-class rule in the header. Everything is ordered, so the same input produces the same output and the
// same report.
#include "akseq/codec/akao/akao_track_consolidate.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::akao {
namespace {

// THE SPAN A NOTE OCCUPIES ON A VOICE. `writtenTicksOfNote` is the FILE's span including the ties that
// follow it (stepping over the controls between them, which the decoder's own tie fold does), so it is
// exactly "how long this voice is busy with this note". A hand-built event may carry no span at all, so the
// result is floored at 1 tick rather than allowing a zero-width claim.
std::int32_t soundingSpan(const Track& track, std::size_t noteIndex) {
  const std::int32_t span = writtenTicksOfNote(track.events, noteIndex);
  return span > 0 ? span : 1;
}

// IS THIS EVENT PART OF THE NOTE RHYTHM (it owns the stream's clock)? Same distinction the encoder uses.
bool ownsTime(const Event& event) noexcept {
  return event.category == Category::Note || event.category == Category::Tie ||
         event.category == Category::Rest;
}

// A SET OF DISJOINT SOUNDING SPANS, so "is this voice free over [start, end)?" is a binary search rather
// than a scan over every note in a long song. Overlapping or touching additions are merged; the invariant
// the query relies on is that no two stored spans intersect.
class VoiceUse {
 public:
  void occupy(std::int32_t start, std::int32_t end) {
    if (end <= start) end = start + 1;
    auto current = spans_.lower_bound(start);
    if (current != spans_.begin()) {
      auto previous = std::prev(current);
      if (previous->second >= start) {
        start = previous->first;
        end = std::max(end, previous->second);
        current = spans_.erase(previous);
      }
    }
    while (current != spans_.end() && current->first <= end) {
      end = std::max(end, current->second);
      current = spans_.erase(current);
    }
    spans_.emplace(start, end);
  }

  [[nodiscard]] bool freeOver(std::int32_t start, std::int32_t end) const {
    if (end <= start) end = start + 1;
    // The first span starting after `start`, and the last one starting at or before it: exactly those two
    // can reach into [start, end) when the set is disjoint.
    const auto after = spans_.upper_bound(start);
    if (after != spans_.end() && after->first < end) return false;
    if (after != spans_.begin()) {
      const auto atOrBefore = std::prev(after);
      if (atOrBefore->second > start) return false;
    }
    return true;
  }

  // THE EARLIEST FREE TIME: when the voice's last sounding note ends. A destination with nothing on it
  // answers 0, so an unused destination is always the first choice for a note.
  [[nodiscard]] std::int32_t lastEnd() const {
    return spans_.empty() ? 0 : spans_.rbegin()->second;
  }

 private:
  std::map<std::int32_t, std::int32_t> spans_;
};

// The identity of a control write, for de-duplicating the song-level events that several source tracks can
// each state. Deliberately operand-exact: two `E8` events at one tick with different periods are different
// tempo changes, not duplicates.
struct EventKey {
  std::uint8_t opcode = 0;
  std::uint8_t operandBytes = 0;
  std::int32_t tick = 0;
  std::array<std::uint8_t, 3> raw{};

  [[nodiscard]] bool operator<(const EventKey& other) const noexcept {
    if (tick != other.tick) return tick < other.tick;
    if (opcode != other.opcode) return opcode < other.opcode;
    if (operandBytes != other.operandBytes) return operandBytes < other.operandBytes;
    return raw < other.raw;
  }
};

EventKey keyOf(const Event& event) {
  EventKey key;
  key.opcode = event.opcode;
  key.operandBytes = event.operandBytes;
  key.tick = event.tick;
  key.raw = event.raw;
  return key;
}

// One of a destination's own events, with the index it had in the source vector. The index is what the
// image-less model's loop bookkeeping is written in, so it has to survive the merge.
struct OwnEvent {
  Event event;
  std::size_t oldIndex = 0;
};

// ONE DESTINATION TRACK while the merge runs: what it has already been asked to sound, the events its own
// stream keeps, and which per-voice parameters it already writes (the header's conflict rule).
struct PlacedEvent {
  Event event;
  // THE INSTRUMENT THE NOTE MUST SOUND WITH when it was written on its own (source) track; -1 = leave the
  // destination's current program alone. Read at rebuild time and turned into a 0xA1 immediately before the
  // note when it differs from the voice's current program (see the diagnosis on `ConsolidateReport`).
  int program = -1;
  // Index into `report.perSourceTrack` for a merged event, so the inserted program change is counted against
  // the track that needed it; -1 for the destination's own events.
  int sourceEntry = -1;
};

struct Destination {
  std::size_t track = 0;
  VoiceUse use;
  std::vector<OwnEvent> own;        // its own events, terminator excluded, with their old indexes
  std::vector<PlacedEvent> incoming;  // notes/ties/controls placed here from source tracks
  // The ticks at which an OWN note/tie/rest starts. A merged note may not start inside one of these:
  // a note from another track at the same tick as an own tie splits the own note+tie chain, and the
  // writer (which walks events in time order) then drifts. Measured on the consolidated 999 export:
  // the closing $F0 landed at tick 6336 instead of 5760 and VGMTrans read 647 notes vs 599.
  // The ticks at which an OWN note/tie/rest starts. A merged note may not start inside one of these:
  // a note from another track at the same tick as an own tie splits the own note+tie chain, and the
  // writer (which walks events in time order) then drifts. Measured on the consolidated 999 export:
  // the closing $F0 landed at tick 6336 instead of 5760 and VGMTrans read 647 notes vs 599.
  std::set<std::int32_t> timeOwnedTicks;
  std::set<std::uint8_t> controlOpcodes;  // parameters a source may NOT also write (the destination does)
  bool hadEnd = false;
  Event end{};                      // the destination's own terminator, or a synthesised 0xA0
};

// A note together with the ties that continue it, in the order the source stream wrote them. `span` is the
// voice occupancy the header's overlap rule uses.
struct NoteGroup {
  std::int32_t start = 0;
  std::int32_t span = 1;
  std::vector<Event> events;  // the note first, then its ties
};

// EXTRACT ONE NOTE AND THE TIES THAT CONTINUE IT. The scan mirrors `writtenTicksOfNote`'s fold: a tie extends
// the note, a rest or a new note ends it, and anything else (a control, a loop marker, a tempo change) is
// stepped over — those are copied or dropped by their own rules and do not break the sounding span.
NoteGroup groupFor(const Track& track, std::size_t noteIndex) {
  NoteGroup group;
  const Event& note = track.events[noteIndex];
  group.start = std::max<std::int32_t>(note.tick, 0);
  group.span = soundingSpan(track, noteIndex);
  group.events.push_back(note);
  for (std::size_t i = noteIndex + 1; i < track.events.size(); ++i) {
    const Event& event = track.events[i];
    if (event.category == Category::Tie) {
      group.events.push_back(event);
      continue;
    }
    if (ownsTime(event)) break;  // a rest or the next note ends this voice's run
    // Anything else is stepped over, exactly as the decoder's own tie fold does.
  }
  return group;
}

// The classes the header's non-note rule is written in terms of.
bool isPerVoiceControl(const Event& event) noexcept { return event.category == Category::Control; }
bool isSongLevel(const Event& event) noexcept {
  return event.category == Category::Tempo || event.category == Category::Meter;
}
bool isControlFlow(const Event& event) noexcept {
  return event.category == Category::Loop || event.category == Category::Jump;
}

// THE INSTRUMENT A TRACK IS SOUNDING, as a timeline of its 0xA1 ProgramChange commands. Every decoder and
// the bake treat one track as one voice, so a program change is a property of that voice; a note merged onto
// another track must carry the program it had on its own, or it inherits the destination's instrument.
struct ProgramTimeline {
  std::vector<std::pair<std::int32_t, int>> changes;

  [[nodiscard]] int at(std::int32_t tick) const {
    if (changes.empty()) return -1;
    auto it = std::upper_bound(changes.begin(), changes.end(), tick,
                               [](std::int32_t value, const std::pair<std::int32_t, int>& change) {
                                 return value < change.first;
                               });
    if (it == changes.begin()) return -1;  // before the track's first program change: nothing to carry
    return std::prev(it)->second;
  }
};

ProgramTimeline programsIn(const Track& track) {
  ProgramTimeline timeline;
  for (const Event& event : track.events) {
    if (event.category == Category::Control && event.opcode == 0xA1) {
      timeline.changes.emplace_back(event.tick, static_cast<int>(event.raw[0]));
    }
  }
  return timeline;
}

Event makeProgramChange(std::int32_t tick, int program) {
  Event change;
  change.opcode = 0xA1;
  change.category = Category::Control;
  change.mnemonic = "ProgramChange";
  change.tick = tick;
  change.operandBytes = 1;
  change.raw[0] = static_cast<std::uint8_t>(program);
  change.operand = program;
  change.signedOperand = program;
  return change;
}

}  // namespace

Sequence consolidateTracks(const Sequence& source, int maxTracks, ConsolidateReport* out) {
  ConsolidateReport report;
  report.sourceTracks = static_cast<int>(source.tracks.size());
  report.maxTracks = maxTracks;

  // THE NEGATIVE CONTROL IS A CONTRACT, NOT AN OPTIMISATION: a song that already fits its target must come
  // back field for field, because the caller's export is entitled to write the unedited model. Likewise a
  // nonsensical `maxTracks` changes nothing.
  if (maxTracks <= 0 || source.tracks.size() <= static_cast<std::size_t>(maxTracks)) {
    report.outputTracks = report.sourceTracks;
    report.perSourceTrack.resize(source.tracks.size());
    for (std::size_t t = 0; t < source.tracks.size(); ++t) {
      TrackConsolidation& track = report.perSourceTrack[t];
      track.track = static_cast<int>(t);
      track.destination = static_cast<int>(t);
      for (const Event& event : source.tracks[t].events) {
        if (event.category == Category::Note) ++track.noteEvents;
      }
      track.notesKept = track.noteEvents;
      report.noteEvents += track.noteEvents;
      report.notesKept += track.noteEvents;
    }
    if (out != nullptr) *out = std::move(report);
    return source;
  }

  Sequence result = source;
  const std::size_t destinationCount = static_cast<std::size_t>(maxTracks);
  std::vector<Destination> destinations(destinationCount);
  std::vector<ProgramTimeline> ownPrograms(destinationCount);
  report.perSourceTrack.reserve(source.tracks.size());
  std::set<EventKey> songLevelKeys;  // de-duplicated across the whole output; copied into destination 0

  // ---- 1. THE DESTINATIONS' OWN MUSIC, which is never moved or dropped ----
  for (std::size_t d = 0; d < destinationCount; ++d) {
    Destination& destination = destinations[d];
    destination.track = d;
    const Track& track = result.tracks[d];
    ownPrograms[d] = programsIn(track);
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& event = track.events[i];
      if (event.category == Category::End) {
        // THE TERMINATOR IS REBUILT AT THE END of the merge; remember its fields so an imported model's own
        // (possibly non-0xA0-byte) End is preserved as far as the model is concerned.
        if (!destination.hadEnd) {
          destination.hadEnd = true;
          destination.end = event;
        }
        continue;
      }
      destination.own.push_back(OwnEvent{event, i});
      if (ownsTime(event)) destination.timeOwnedTicks.insert(event.tick);
      if (isPerVoiceControl(event)) destination.controlOpcodes.insert(event.opcode);
      if (isSongLevel(event)) songLevelKeys.insert(keyOf(event));
      if (event.category == Category::Note) {
        const std::int32_t start = std::max<std::int32_t>(event.tick, 0);
        destination.use.occupy(start, start + soundingSpan(track, i));
      }
    }
    TrackConsolidation entry;
    entry.track = static_cast<int>(d);
    entry.destination = static_cast<int>(d);
    for (const OwnEvent& own : destination.own) {
      if (own.event.category == Category::Note) ++entry.noteEvents;
    }
    entry.notesKept = entry.noteEvents;
    report.noteEvents += entry.noteEvents;
    report.notesKept += entry.noteEvents;
    report.perSourceTrack.push_back(entry);
  }

  // ---- 2. THE SOURCE TRACKS' NOTES, OFFERED TO THE DESTINATIONS ----
  for (std::size_t s = destinationCount; s < source.tracks.size(); ++s) {
    const Track& track = source.tracks[s];
    TrackConsolidation entry;
    entry.track = static_cast<int>(s);
    int chosenDestination = -1;
    const ProgramTimeline sourcePrograms = programsIn(track);
    const int sourceEntry = static_cast<int>(report.perSourceTrack.size());

    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& event = track.events[i];
      if (event.category == Category::Tie) continue;  // copied with its note, or orphaned (no sound)
      if (event.category != Category::Note) continue;
      ++entry.noteEvents;
      NoteGroup group = groupFor(track, i);
      const std::int32_t start = group.start;
      const std::int32_t end = start + group.span;

      // WHICH DESTINATION? Only voices free over the whole span, and among them the one that has been free
      // longest (smallest last-end; ties to the lowest index). Deterministic by construction.
      int best = -1;
      std::int32_t bestLastEnd = 0;
      for (std::size_t d = 0; d < destinationCount; ++d) {
        if (!destinations[d].use.freeOver(start, end)) continue;
        {
          const auto collision = destinations[d].timeOwnedTicks.lower_bound(start);
          if (collision != destinations[d].timeOwnedTicks.end() && *collision < end) continue;
        }
        const std::int32_t lastEnd = destinations[d].use.lastEnd();
        if (best < 0 || lastEnd < bestLastEnd) {
          best = static_cast<int>(d);
          bestLastEnd = lastEnd;
        }
      }
      if (best < 0) {
        ++entry.notesDropped;
        continue;
      }
      Destination& destination = destinations[static_cast<std::size_t>(best)];
      destination.use.occupy(start, end);
      // THE NOTE CARRIES THE PROGRAM ITS OWN TRACK WAS SOUNDING. It cannot inherit the destination's: one
      // voice, one instrument. The first event of the group is the note; its ties need no program.
      destination.incoming.push_back(
          PlacedEvent{group.events.front(), sourcePrograms.at(start), sourceEntry});
      for (std::size_t k = 1; k < group.events.size(); ++k) {
        destination.incoming.push_back(PlacedEvent{group.events[k], -1, sourceEntry});
        ++entry.tiesCopied;
      }
      ++entry.notesKept;
      if (chosenDestination < 0) chosenDestination = best;
    }
    entry.destination = chosenDestination;
    report.notesKept += entry.notesKept;
    report.notesDropped += entry.notesDropped;
    report.tiesCopied += entry.tiesCopied;
    report.perSourceTrack.push_back(entry);
  }

  // ---- 3. THE NON-NOTE EVENTS, COPIED BY THE HEADER'S RULE ----
  //
  // This runs after the note pass because "which destination did this source merge onto" is only known then.
  std::vector<std::map<std::uint8_t, std::vector<Event>>> controlsByOpcode(source.tracks.size());
  std::vector<std::vector<Event>> songLevelByTrack(source.tracks.size());
  for (std::size_t s = destinationCount; s < source.tracks.size(); ++s) {
    for (const Event& event : source.tracks[s].events) {
      if (isSongLevel(event)) {
        songLevelByTrack[s].push_back(event);
      } else if (isPerVoiceControl(event) || event.category == Category::Unknown) {
        // PROGRAM CHANGES ARE NOT COPIED AS STREAM EVENTS. A source track's 0xA1 commands describe ITS part;
        // copied wholesale they would also change the destination's own later notes. The merge instead emits
        // one 0xA1 immediately before each merged note, from that note's own program timeline (step 4), and
        // restores the destination's program before its next note. Counted there, against the source track.
        if (event.opcode == 0xA1) continue;
        controlsByOpcode[s][event.opcode].push_back(event);
      }
    }
  }
  for (std::size_t s = destinationCount; s < source.tracks.size(); ++s) {
    TrackConsolidation& entry = report.perSourceTrack[s];
    // A LOOP/JUMP MARKER CANNOT TRAVEL: its destination names a place in the SOURCE stream, and the
    // destination's own loop structure stays authoritative. Counted per class with the other non-note losses.
    for (const Event& event : source.tracks[s].events) {
      if (!isControlFlow(event)) continue;
      ++entry.controlEventsDropped;
      ++report.controlEventsDropped;
    }
    // SONG-LEVEL EVENTS GO TO DESTINATION 0, de-duplicated against everything the output already states. A
    // track that only held the song's tempo therefore still contributes it after being merged away.
    for (const Event& event : songLevelByTrack[s]) {
      if (!songLevelKeys.insert(keyOf(event)).second) continue;  // already stated somewhere in the output
      destinations[0].incoming.push_back(PlacedEvent{event, -1, -1});
      ++entry.controlEventsCopied;
      ++report.controlEventsCopied;
    }
    if (entry.destination < 0) {
      // The track placed no note, so it has no voice whose parameters could matter. Its song-level events
      // were still copied above; its per-voice writes are counted rather than written into a voice that is
      // not playing this track.
      for (const auto& [opcode, events] : controlsByOpcode[s]) {
        (void)opcode;
        entry.controlEventsDropped += static_cast<int>(events.size());
        report.controlEventsDropped += static_cast<int>(events.size());
      }
      continue;
    }
    Destination& destination = destinations[static_cast<std::size_t>(entry.destination)];
    for (const auto& [opcode, events] : controlsByOpcode[s]) {
      // THE DESTINATION'S OWN WRITER FOR A PARAMETER WINS. It is one voice: two streams writing volume would
      // otherwise fight, and the destination's own notes are the ones that were kept in place. A parameter
      // the destination never writes is carried from the source, so a merged part keeps the settings it had
      // where they do not conflict.
      if (destination.controlOpcodes.count(opcode) != 0) {
        entry.controlEventsDropped += static_cast<int>(events.size());
        report.controlEventsDropped += static_cast<int>(events.size());
        continue;
      }
      destination.controlOpcodes.insert(opcode);
      std::set<std::int32_t> ticks;  // two writes to one parameter on one tick are one instruction
      for (const Event& event : events) {
        if (!ticks.insert(event.tick).second) continue;
        destination.incoming.push_back(PlacedEvent{event, -1, -1});
        ++entry.controlEventsCopied;
        ++report.controlEventsCopied;
      }
    }
  }

  // ---- 4. REBUILD EVERY DESTINATION: own events, the merged events, one terminator ----
  for (std::size_t d = 0; d < destinationCount; ++d) {
    Destination& destination = destinations[d];
    Track& track = result.tracks[d];

    // The old event index of every own event, so the image-less model's index-valued loop bookkeeping can
    // follow the insertions exactly as `normaliseInitialStateBlock`'s own remap does. Filled during the walk
    // BELOW, because the program-change insertions move every later index.
    std::vector<std::uint32_t> oldToNew(track.events.size(), 0);
    struct Orderable {
      Event event;
      int program = -1;    // the instrument the note must sound with, or -1 for a non-note
      int sourceEntry = -1;  // `report.perSourceTrack` entry for a merged event, else -1
      int ownIndex = -1;     // an index into `destination.own`, or -1 for a merged event
    };
    std::vector<Orderable> combined;
    combined.reserve(destination.own.size() + destination.incoming.size());
    for (std::size_t i = 0; i < destination.own.size(); ++i) {
      const Event& event = destination.own[i].event;
      const int program =
          event.category == Category::Note ? ownPrograms[d].at(event.tick) : -1;
      combined.push_back(Orderable{event, program, -1, static_cast<int>(i)});
    }
    for (const PlacedEvent& placed : destination.incoming) {
      // A MERGED EVENT'S BYTE OFFSET NAMES ITS OWN SOURCE TRACK, NOT THIS ONE. It is cleared so that a
      // consumer which identifies the track's loop start by `event.offset >= Track::loopPoint` (the FF4
      // writer's image-based fallback) can never mistake a merged event for the destination's own loop
      // point. Measured without this: the consolidated 999 export wrote `$E0 0` before a merged event at
      // tick 0 on tracks 1-2, so those tracks looped from the start instead of tick 770 and VGMTrans read
      // the loop tail twice (647 notes against the sequencer's 599).
      Event mergedEvent = placed.event;
      mergedEvent.offset = 0;
      combined.push_back(Orderable{mergedEvent, placed.program, placed.sourceEntry, -1});
    }

    // STABLE by tick: the destination's own events keep their order, and the merged events keep the order
    // they were placed in. A stable sort is what makes equal-tick clusters deterministic.
    std::stable_sort(combined.begin(), combined.end(),
                     [](const Orderable& left, const Orderable& right) {
                       return left.event.tick < right.event.tick;
                     });

    std::vector<Event> merged;
    merged.reserve(combined.size() + 4);
    // THE VOICE'S CURRENT PROGRAM, tracked through the emitted stream so a note can be preceded by the 0xA1
    // it needs: a merged note carries its own track's instrument, and the destination's own notes restore
    // the destination's instrument after a merged run.
    int currentProgram = -1;
    for (const Orderable& orderable : combined) {
      const Event& event = orderable.event;
      if (event.category == Category::Control && event.opcode == 0xA1) {
        currentProgram = event.raw[0];
      } else if (event.category == Category::Note && orderable.program >= 0 &&
                 orderable.program != currentProgram) {
        merged.push_back(makeProgramChange(event.tick, orderable.program));
        currentProgram = orderable.program;
        ++report.programChangesInserted;
        if (orderable.sourceEntry >= 0 &&
            static_cast<std::size_t>(orderable.sourceEntry) < report.perSourceTrack.size()) {
          ++report.perSourceTrack[static_cast<std::size_t>(orderable.sourceEntry)].controlEventsCopied;
          ++report.perSourceTrack[static_cast<std::size_t>(orderable.sourceEntry)].programChangesInserted;
          ++report.controlEventsCopied;
        }
      }
      if (orderable.ownIndex >= 0) {
        oldToNew[destination.own[static_cast<std::size_t>(orderable.ownIndex)].oldIndex] =
            static_cast<std::uint32_t>(merged.size());
      }
      merged.push_back(event);
    }

    // NORMALISE RESTS AROUND MERGED NOTES. A rest copied from the destination can span a note merged
    // into it (a rest is silence, so the note legitimately lives inside it), but the FF4 writer walks
    // events in time order and advances its clock by rest lengths: it would then process the merged
    // note with the clock already past its tick and the closing $F0 lands late (measured 6336 vs 5760
    // on the consolidated 999 export, VGMTrans replaying the loop tail). Clamp each rest to the next
    // event's tick; a rest with no room left is dropped (it is silence, so nothing is heard).
    {
      std::vector<Event> normalised;
      normalised.reserve(merged.size());
      for (std::size_t i = 0; i < merged.size(); ++i) {
        Event event = merged[i];
        if (event.category == Category::Rest) {
          const std::int32_t nextTick =
              i + 1 < merged.size() ? merged[i + 1].tick : event.tick + event.deltaTime;
          const std::int32_t allowed = nextTick - event.tick;
          if (allowed <= 0) {
            ++report.controlEventsDropped;
            continue;
          }
          if (event.deltaTime > allowed) {
            event.deltaTime = allowed;
            event.duration = allowed;
          }
        }
        normalised.push_back(event);
      }
      merged = std::move(normalised);
    }

    // The old End's index maps to the appended terminator (the one event no own event stands for), so a
    // bookmark that pointed at it still does.
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (track.events[i].category != Category::End) continue;
      oldToNew[i] = static_cast<std::uint32_t>(merged.size());
      break;
    }

    // AN INDEX-VALUED LOOP BOOKMARK IS REMAPPED; A BYTE OFFSET FROM A DECODED IMAGE IS LEFT ALONE. The
    // distinction is the same one `layoutImageLessSequence` documents: in an image-less model `target` and
    // `loopPoint`/`loopEnd` are event indexes, and only those can be less than the old event count.
    for (Event& event : merged) {
      if (event.category != Category::Loop && event.category != Category::Jump) continue;
      if (static_cast<std::size_t>(event.target) >= oldToNew.size()) continue;
      event.target = oldToNew[static_cast<std::size_t>(event.target)];
    }
    if (track.loopPoint != 0 && static_cast<std::size_t>(track.loopPoint) < oldToNew.size()) {
      track.loopPoint = oldToNew[track.loopPoint];
    }
    if (track.loopEnd != 0 && static_cast<std::size_t>(track.loopEnd) < oldToNew.size()) {
      track.loopEnd = oldToNew[track.loopEnd];
    }

    // THE TRACK'S END, then the terminator AT it. Placing the terminator at the last event's own tick (as
    // `layoutImageLessSequence` does) would leave it behind the clock when the last event is a note, so the
    // end is the end of the last SOUNDING span.
    const std::int32_t ownEndTick = track.endTick;
    std::int32_t endTick = track.endTick;
    for (const Event& event : merged) {
      if (ownsTime(event)) {
        endTick = std::max(endTick, event.tick + std::max(std::max(event.deltaTime, event.duration), 1));
      } else {
        endTick = std::max(endTick, event.tick);
      }
    }
    // A MERGED NOTE'S SOUNDING SPAN MUST NOT MOVE THE SONG'S END FOR A LOOPING TRACK. A merged note near the
    // loop end can carry a tie/duration that reaches past the destination's own end tick; the end then sat
    // hundreds of ticks late, and the writer closed the playback loop at that late tick. Measured on the
    // consolidated 999 export: the closing `$F0` landed at tick 6336 instead of 5760 for the two tracks that
    // received merged notes, VGMTrans's stop time became 6336, and its MIDI replayed the loop tail (647 notes
    // against the sequencer's 599). The end is the destination's own end tick for a looping track.
    if ((track.loops || track.loopPoint != 0) && ownEndTick > 0 && endTick > ownEndTick) {
      endTick = ownEndTick;
    }
    Event end = destination.end;
    end.category = Category::End;
    end.mnemonic = "End";
    end.opcode = 0xA0;
    end.operandBytes = 0;
    end.tick = std::max<std::int32_t>(endTick, 0);
    merged.push_back(end);

    track.endTick = endTick;
    track.reachedEnd = true;
    track.events = std::move(merged);
  }

  // ---- 5. THE RESULT'S OWN FACTS ----
  result.tracks.resize(destinationCount);
  result.noteCount = 0;
  for (const Track& track : result.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Note) ++result.noteCount;
    }
  }
  // An image-less model's mask is its track count; `layoutImageLessSequence` recomputes this before writing,
  // but a caller that reads the mask first should not see tracks the merge removed.
  result.trackBits = destinationCount >= 64 ? 0xFFFFFFFFFFFFFFFFull
                                            : ((1ull << destinationCount) - 1ull);
  report.outputTracks = maxTracks;
  report.noteEvents = 0;
  for (const TrackConsolidation& entry : report.perSourceTrack) report.noteEvents += entry.noteEvents;

  // ---- 6. THE DIAGNOSTICS: the loss named per source track, not just totalled ----
  report.diagnostics.push_back(
      "consolidate: " + std::to_string(report.sourceTracks) + " track(s) -> " +
      std::to_string(report.outputTracks) + " destination(s); " + std::to_string(report.notesKept) +
      " note(s) kept, " + std::to_string(report.notesDropped) + " dropped; " +
      std::to_string(report.tiesCopied) + " tie(s) carried; " +
      std::to_string(report.controlEventsCopied) + " control event(s) copied, " +
      std::to_string(report.controlEventsDropped) +
      " dropped where the destination already writes that parameter or the marker cannot be transplanted; " +
      std::to_string(report.programChangesInserted) +
      " program change(s) inserted so merged notes keep their own instrument");
  for (std::size_t t = static_cast<std::size_t>(maxTracks); t < report.perSourceTrack.size(); ++t) {
    const TrackConsolidation& entry = report.perSourceTrack[t];
    if (entry.notesDropped == 0) continue;
    report.diagnostics.push_back(
        "consolidate: track " + std::to_string(entry.track + 1) + " kept " +
        std::to_string(entry.notesKept) + " of " + std::to_string(entry.noteEvents) +
        " note(s); " + std::to_string(entry.notesDropped) + " could not be placed on any destination" +
        (entry.destination >= 0 ? " (first placed note merged onto track " +
                                      std::to_string(entry.destination + 1) + ")"
                                : " (the track's notes all had to be dropped)"));
  }
  if (report.notesDropped != 0) {
    report.diagnostics.push_back(
        "consolidate: " + std::to_string(report.notesDropped) +
        " note(s) could not be preserved: every destination was already sounding a note across their span. "
        "The output is still valid and every kept note is where the source put it; this is the honest list "
        "of what a " + std::to_string(report.outputTracks) + "-voice target cannot hold from a " +
        std::to_string(report.sourceTracks) + "-track song");
  }

  if (out != nullptr) *out = std::move(report);
  return result;
}

}  // namespace akseq::codec::akao

