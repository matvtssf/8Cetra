// Akao Sequencer — note editing for source-byte documents (docs/158; see the header for the ruling and the
// contracts). Everything here edits MODEL fields (absolute tick, deltaTime, duration, key, note byte shifted by
// the semitone delta), never the original image: the image stays the native anchor.
//
// The file reads in the order the operations are defined:
//   * small helpers over the model's own conventions (timed events, tie groups, sorted insertion, branch targets);
//   * move (duration kept, the note plus its ties travel, neighbours bounded, achieved distance reported);
//   * key (opcode moves by the semitone delta);
//   * duration (ties re-anchored; clamped to the room before the next timed event);
//   * delete (the tie group goes; the time becomes a silent gap the writer pads);
//   * insert (the timeline grows; the note byte is cloned from the track's own nearest note);
//   * split (head + tail clone, no time change);
//   * transpose (per note, skipping out-of-range notes and counting them).
//
// BRANCH TARGETS. A NES source model carries loop edges as event indices (`Category::Loop`/`Jump` with
// `target`); inserting/removing/reordering events remaps those indices through the events' own `offset` identity
// (decoded events have distinct offsets; a synthesized note has offset 0 and is never a branch target).

#include "akseq/edit/source_notes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace akseq::edit {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;

constexpr std::uint8_t kLowestNoteOpcode = 0x80;
constexpr std::uint8_t kHighestNoteOpcode = 0xC5;  // above this sit the dialect's tie/rest/percussion bytes

bool isTimed(const Event& event) noexcept {
  return event.category == Category::Note || event.category == Category::Tie ||
         event.category == Category::Rest;
}

std::int32_t spanOf(const Event& event) noexcept { return std::max<std::int32_t>(0, event.deltaTime); }

std::string trackError(std::size_t track, std::size_t trackCount) {
  return "track " + std::to_string(track + 1) + " is out of range (" + std::to_string(trackCount) +
         " track(s))";
}

// The note and the ties that continue it are ONE editable group: they move and resize together, and a delete
// removes them together. Ties are stored immediately after their note by the decoder.
std::size_t groupEndIndex(const Track& track, std::size_t noteIndex) {
  std::size_t end = noteIndex;
  while (end + 1 < track.events.size() && track.events[end + 1].category == Category::Tie) ++end;
  return end;
}

std::int32_t groupSpan(const Track& track, std::size_t noteIndex) {
  std::int32_t span = std::max<std::int32_t>(1, spanOf(track.events[noteIndex]));
  for (std::size_t i = noteIndex + 1; i <= groupEndIndex(track, noteIndex); ++i) {
    span += spanOf(track.events[i]);
  }
  return span;
}

bool previousTimedEnd(const Track& track, std::size_t noteIndex, std::int32_t* endTick) {
  for (std::size_t i = noteIndex; i > 0; --i) {
    const Event& event = track.events[i - 1];
    if (!isTimed(event)) continue;
    *endTick = event.tick + spanOf(event);
    return true;
  }
  return false;
}

bool nextTimedTick(const Track& track, std::size_t afterIndex, std::int32_t* tick) {
  for (std::size_t i = afterIndex + 1; i < track.events.size(); ++i) {
    if (!isTimed(track.events[i])) continue;
    *tick = track.events[i].tick;
    return true;
  }
  return false;
}

// Insert by absolute tick, keeping the track ordered the way the writer expects (it pads forward and never
// rewinds). Returns the inserted index.
std::size_t insertSorted(Track& track, const Event& event) {
  std::size_t position = track.events.size();
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].tick > event.tick) {
      position = i;
      break;
    }
  }
  track.events.insert(track.events.begin() + static_cast<std::ptrdiff_t>(position), event);
  return position;
}

// ---- branch-target remapping ---------------------------------------------------------------------
//
// Captured BEFORE an edit, restored AFTER it: each loop/jump edge remembers the offset of the event it targets,
// not the index, so a reorder cannot silently point it at another event.
struct BranchCapture {
  std::uint32_t branchOffset = 0;
  std::uint32_t targetOffset = 0;
};

std::map<std::uint32_t, std::size_t> indexByOffset(const Track& track) {
  std::map<std::uint32_t, std::size_t> out;
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const Event& event = track.events[i];
    if (event.offset == 0) continue;  // synthesized events share offset 0 and are never branch targets
    out.emplace(event.offset, i);
  }
  return out;
}

std::vector<BranchCapture> captureBranches(const Track& track) {
  const std::map<std::uint32_t, std::size_t> byOffset = indexByOffset(track);
  std::vector<BranchCapture> out;
  for (const Event& event : track.events) {
    if (event.category != Category::Loop && event.category != Category::Jump) continue;
    // A LoopStart carries no target of its own; only the closing edge (LoopUntil/LoopForever) does.
    if (event.mnemonic != nullptr && std::string(event.mnemonic) == "LoopStart") continue;
    if (event.target >= track.events.size()) continue;
    const std::uint32_t targetOffset = track.events[event.target].offset;
    if (targetOffset == 0) continue;
    BranchCapture capture;
    capture.branchOffset = event.offset;
    capture.targetOffset = targetOffset;
    out.push_back(capture);
  }
  return out;
}

void restoreBranches(Track& track, const std::vector<BranchCapture>& captures) {
  if (captures.empty()) return;
  const std::map<std::uint32_t, std::size_t> index = indexByOffset(track);
  for (const BranchCapture& capture : captures) {
    const auto branch = index.find(capture.branchOffset);
    const auto target = index.find(capture.targetOffset);
    if (branch == index.end() || target == index.end()) continue;
    track.events[branch->second].target = static_cast<std::uint32_t>(target->second);
  }
}

// Adjust branch indices for a straight insertion at `position` (one event added).
void shiftBranchesForInsert(Track& track, std::size_t position) {
  for (Event& event : track.events) {
    if (event.category != Category::Loop && event.category != Category::Jump) continue;
    if (event.target >= position) event.target += 1;
  }
}

// Adjust branch indices for a straight deletion of [first, last].
void shiftBranchesForErase(Track& track, std::size_t first, std::size_t last) {
  for (Event& event : track.events) {
    if (event.category != Category::Loop && event.category != Category::Jump) continue;
    if (event.target > last) {
      event.target -= static_cast<std::uint32_t>(last - first + 1);
    } else if (event.target >= first) {
      event.target = static_cast<std::uint32_t>(first);
    }
  }
}

bool validNoteIndex(const Track& track, std::size_t eventIndex, std::string* detail) {
  if (eventIndex >= track.events.size()) {
    *detail = "no such event on this track";
    return false;
  }
  if (track.events[eventIndex].category != Category::Note || track.events[eventIndex].key < 0) {
    *detail = "the selected event is not a note";
    return false;
  }
  return true;
}

}  // namespace

bool isSourceByteDocument(const Sequence& sequence) noexcept {
  return sequence.driver == SourceDriver::NinSnes || sequence.driver == SourceDriver::SuzukiSnes ||
         sequence.driver == SourceDriver::Nes;
}

SourceNoteResult moveSourceNote(Sequence& sequence, std::size_t trackIndex, std::size_t eventIndex,
                                std::int32_t newStartTick) {
  SourceNoteResult result;
  if (trackIndex >= sequence.tracks.size()) {
    result.detail = trackError(trackIndex, sequence.tracks.size());
    return result;
  }
  Track& track = sequence.tracks[trackIndex];
  if (!validNoteIndex(track, eventIndex, &result.detail)) return result;

  const std::int32_t span = groupSpan(track, eventIndex);
  std::int32_t lowerBound = 0;
  std::int32_t previousEnd = 0;
  if (previousTimedEnd(track, eventIndex, &previousEnd)) {
    lowerBound = std::max<std::int32_t>(0, previousEnd);
  }
  std::int32_t upperBound = std::numeric_limits<std::int32_t>::max() / 2;
  std::int32_t nextTick = 0;
  const std::size_t groupEnd = groupEndIndex(track, eventIndex);
  if (nextTimedTick(track, groupEnd, &nextTick)) {
    upperBound = nextTick - span;
  }
  if (upperBound < lowerBound) {
    result.detail = "there is no room between the neighbouring notes for this move";
    return result;
  }
  const std::int32_t target = std::clamp<std::int32_t>(newStartTick, lowerBound, upperBound);
  const std::int32_t noteTick = track.events[eventIndex].tick;
  const std::int32_t delta = target - noteTick;
  if (delta == 0) {
    result.okValue = true;
    result.eventIndex = eventIndex;
    result.detail = "no movement was possible";
    return result;
  }

  const std::vector<BranchCapture> branches = captureBranches(track);
  std::vector<Event> group(track.events.begin() + static_cast<std::ptrdiff_t>(eventIndex),
                           track.events.begin() + static_cast<std::ptrdiff_t>(groupEnd + 1));
  track.events.erase(track.events.begin() + static_cast<std::ptrdiff_t>(eventIndex),
                     track.events.begin() + static_cast<std::ptrdiff_t>(groupEnd + 1));
  std::size_t newIndex = 0;
  for (std::size_t i = 0; i < group.size(); ++i) {
    Event event = group[i];
    event.tick += delta;
    const std::size_t at = insertSorted(track, event);
    if (i == 0) newIndex = at;
  }
  restoreBranches(track, branches);
  track.endTick = std::max(track.endTick, track.events[newIndex].tick + span);
  result.okValue = true;
  result.eventIndex = newIndex;
  result.movedTicks = delta;
  result.detail = "moved " + std::to_string(delta) + " tick(s)";
  return result;
}

SourceNoteResult setSourceNoteKey(Sequence& sequence, std::size_t trackIndex, std::size_t eventIndex,
                                  int newKey) {
  SourceNoteResult result;
  if (trackIndex >= sequence.tracks.size()) {
    result.detail = trackError(trackIndex, sequence.tracks.size());
    return result;
  }
  Track& track = sequence.tracks[trackIndex];
  if (!validNoteIndex(track, eventIndex, &result.detail)) return result;
  Event& note = track.events[eventIndex];
  if (newKey < 0) {
    result.detail = "a note key cannot be negative";
    return result;
  }
  const int delta = newKey - note.key;
  if (delta == 0) {
    result.okValue = true;
    result.eventIndex = eventIndex;
    return result;
  }
  // THE NES MODEL'S NOTE IS A 2A03 STREAM BYTE, NOT AN AKAO NOTE BYTE: the converted output and the export
  // read `key`, so a NES key edit is a model-field edit. (The source byte stays as provenance; there is no NES
  // writer that would re-emit it.)
  if (sequence.driver == SourceDriver::Nes) {
    note.key = newKey;
    result.okValue = true;
    result.eventIndex = eventIndex;
    result.detail = "key " + std::to_string(newKey);
    return result;
  }
  const int opcode = static_cast<int>(note.opcode) + delta;
  if (opcode < static_cast<int>(kLowestNoteOpcode) || opcode > static_cast<int>(kHighestNoteOpcode)) {
    result.detail = "the target pitch is outside this driver's note range";
    return result;
  }
  note.opcode = static_cast<std::uint8_t>(opcode);
  note.raw[0] = note.opcode;
  note.key = newKey;
  result.okValue = true;
  result.eventIndex = eventIndex;
  result.detail = "key " + std::to_string(newKey);
  return result;
}

SourceNoteResult setSourceNoteDuration(Sequence& sequence, std::size_t trackIndex, std::size_t eventIndex,
                                       std::int32_t durationTicks) {
  SourceNoteResult result;
  if (trackIndex >= sequence.tracks.size()) {
    result.detail = trackError(trackIndex, sequence.tracks.size());
    return result;
  }
  Track& track = sequence.tracks[trackIndex];
  if (!validNoteIndex(track, eventIndex, &result.detail)) return result;
  if (durationTicks <= 0) {
    result.detail = "a note duration must be positive";
    return result;
  }

  const std::size_t groupEnd = groupEndIndex(track, eventIndex);
  std::int32_t tieSpan = 0;
  for (std::size_t i = eventIndex + 1; i <= groupEnd; ++i) tieSpan += spanOf(track.events[i]);
  std::int32_t room = std::numeric_limits<std::int32_t>::max() / 2;
  std::int32_t nextTick = 0;
  if (nextTimedTick(track, groupEnd, &nextTick)) {
    room = nextTick - track.events[eventIndex].tick;
  }
  const std::int32_t maximum = room - tieSpan;
  if (maximum < 1) {
    result.detail = "there is no room before the next note for any duration";
    return result;
  }
  const std::int32_t wanted = std::min<std::int32_t>(durationTicks, maximum);

  const std::vector<BranchCapture> branches = captureBranches(track);
  std::vector<Event> ties(track.events.begin() + static_cast<std::ptrdiff_t>(eventIndex) + 1,
                          track.events.begin() + static_cast<std::ptrdiff_t>(groupEnd) + 1);
  track.events.erase(track.events.begin() + static_cast<std::ptrdiff_t>(eventIndex) + 1,
                     track.events.begin() + static_cast<std::ptrdiff_t>(groupEnd) + 1);
  track.events[eventIndex].duration = wanted;
  track.events[eventIndex].deltaTime = wanted;
  std::int32_t at = track.events[eventIndex].tick + wanted;
  for (Event& tie : ties) {
    tie.tick = at;
    at += spanOf(tie);
    insertSorted(track, tie);
  }
  restoreBranches(track, branches);
  track.endTick = std::max(track.endTick, at);
  result.okValue = true;
  result.eventIndex = eventIndex;
  result.detail = "duration " + std::to_string(wanted);
  return result;
}

SourceNoteResult deleteSourceNote(Sequence& sequence, std::size_t trackIndex, std::size_t eventIndex) {
  SourceNoteResult result;
  if (trackIndex >= sequence.tracks.size()) {
    result.detail = trackError(trackIndex, sequence.tracks.size());
    return result;
  }
  Track& track = sequence.tracks[trackIndex];
  if (!validNoteIndex(track, eventIndex, &result.detail)) return result;
  const std::size_t last = groupEndIndex(track, eventIndex);
  const std::vector<BranchCapture> branches = captureBranches(track);
  track.events.erase(track.events.begin() + static_cast<std::ptrdiff_t>(eventIndex),
                     track.events.begin() + static_cast<std::ptrdiff_t>(last) + 1);
  shiftBranchesForErase(track, eventIndex, last);
  restoreBranches(track, branches);
  result.okValue = true;
  result.eventIndex = eventIndex < track.events.size() ? eventIndex : 0;
  result.detail = "note removed; its time is a silent gap";
  return result;
}

SourceNoteResult insertSourceNote(Sequence& sequence, std::size_t trackIndex, std::size_t afterIndex,
                                  int key, std::int32_t tick, std::int32_t durationTicks) {
  SourceNoteResult result;
  if (trackIndex >= sequence.tracks.size()) {
    result.detail = trackError(trackIndex, sequence.tracks.size());
    return result;
  }
  Track& track = sequence.tracks[trackIndex];
  if (key < 0 || key > 127) {
    result.detail = "a note key must be inside 0..127";
    return result;
  }
  const std::int32_t span = std::max<std::int32_t>(1, durationTicks);
  const std::int32_t at = std::max<std::int32_t>(0, tick);

  // THE TEMPLATE: the track's own nearest note, so the note byte/octave
  // context the stream established is reused instead of synthesised from a guess.
  Event note;
  bool haveTemplate = false;
  if (!track.events.empty()) {
    std::size_t best = track.events.size();
    std::size_t bestDistance = static_cast<std::size_t>(-1);
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (track.events[i].category != Category::Note || track.events[i].key < 0) continue;
      const std::size_t distance = i > afterIndex ? i - afterIndex : afterIndex - i;
      if (distance < bestDistance) {
        bestDistance = distance;
        best = i;
      }
    }
    if (best < track.events.size()) {
      note = track.events[best];
      note.key = key;
      if (sequence.driver == SourceDriver::Nes) {
        // See setSourceNoteKey: the NES output reads `key`; the source byte is provenance and is left as the
        // template's, so no AKAO note-byte arithmetic is applied to a 2A03 byte.
        haveTemplate = true;
      } else {
        const int delta = key - track.events[best].key;
        const int opcode = static_cast<int>(note.opcode) + delta;
        if (opcode < static_cast<int>(kLowestNoteOpcode) ||
            opcode > static_cast<int>(kHighestNoteOpcode)) {
          result.detail = "the target pitch is outside this driver's note range";
          return result;
        }
        note.opcode = static_cast<std::uint8_t>(opcode);
        note.raw[0] = note.opcode;
        haveTemplate = true;
      }
    }
  }
  if (!haveTemplate) {
    note = Event{};
    note.category = Category::Note;
    note.mnemonic = "Note";
    note.key = key;
    note.opcode = static_cast<std::uint8_t>(
        std::clamp(static_cast<int>(kLowestNoteOpcode) + key - 24, static_cast<int>(kLowestNoteOpcode),
                   static_cast<int>(kHighestNoteOpcode)));
    note.raw[0] = note.opcode;
  }
  note.tick = at;
  note.duration = span;
  note.deltaTime = span;
  note.offset = 0;  // synthesized: never a branch target (see the header)

  // THE TIMELINE GROWS: every later event moves by the inserted length, which is the same rule the AKAO insert
  // path uses and keeps the model's absolute ticks consistent with the writer's forward-only stream.
  for (Event& event : track.events) {
    if (event.tick >= at) event.tick += span;
  }
  const std::size_t position = insertSorted(track, note);
  shiftBranchesForInsert(track, position);
  track.endTick += span;
  result.okValue = true;
  result.eventIndex = position;
  result.detail = "note inserted at tick " + std::to_string(at);
  return result;
}

SourceNoteResult splitSourceNote(Sequence& sequence, std::size_t trackIndex, std::size_t eventIndex,
                                 std::int32_t splitTick) {
  SourceNoteResult result;
  if (trackIndex >= sequence.tracks.size()) {
    result.detail = trackError(trackIndex, sequence.tracks.size());
    return result;
  }
  Track& track = sequence.tracks[trackIndex];
  if (!validNoteIndex(track, eventIndex, &result.detail)) return result;
  const Event& note = track.events[eventIndex];
  const std::int32_t start = note.tick;
  const std::int32_t written = std::max<std::int32_t>(1, spanOf(note));
  const std::int32_t end = start + written;
  if (splitTick <= start || splitTick >= end) {
    result.detail = "the split point is not inside the note";
    return result;
  }
  Event tail = note;
  tail.tick = splitTick;
  tail.duration = end - splitTick;
  tail.deltaTime = end - splitTick;
  tail.offset = 0;  // synthesized continuation
  track.events[eventIndex].duration = splitTick - start;
  track.events[eventIndex].deltaTime = splitTick - start;
  const std::size_t position = insertSorted(track, tail);
  shiftBranchesForInsert(track, position);
  result.okValue = true;
  result.eventIndex = position;
  result.detail = "note split at tick " + std::to_string(splitTick);
  return result;
}

std::size_t transposeSourceNotes(Sequence& sequence, int trackIndex, int semitones, std::size_t* skipped) {
  if (semitones == 0) return 0;
  std::size_t moved = 0;
  std::size_t missed = 0;
  const auto transposeTrack = [&](Track& track) {
    for (Event& event : track.events) {
      if (event.category != Category::Note || event.key < 0) continue;
      if (sequence.driver == SourceDriver::Nes) {
        event.key += semitones;  // the 2A03 byte is provenance; the converted output reads `key`
        ++moved;
        continue;
      }
      const int opcode = static_cast<int>(event.opcode) + semitones;
      if (opcode < static_cast<int>(kLowestNoteOpcode) ||
          opcode > static_cast<int>(kHighestNoteOpcode)) {
        ++missed;
        continue;
      }
      event.opcode = static_cast<std::uint8_t>(opcode);
      event.raw[0] = event.opcode;
      event.key += semitones;
      ++moved;
    }
  };
  if (trackIndex >= 0) {
    if (trackIndex < static_cast<int>(sequence.tracks.size())) {
      transposeTrack(sequence.tracks[static_cast<std::size_t>(trackIndex)]);
    }
  } else {
    for (Track& track : sequence.tracks) transposeTrack(track);
  }
  if (skipped != nullptr) *skipped = missed;
  return moved;
}

}  // namespace akseq::edit
