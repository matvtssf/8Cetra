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

// ---- the per-driver NOTE BYTE law (2026-11-20 input-driver audit) ---------------------------------
//
// A key edit has to rewrite the byte the DRIVER reads, and each family reads a different one. The old code
// applied AKAO's law (`opcode += delta`, valid only for $80..$C5) to every family, which was already wrong for
// Suzuki (its note byte is `durationIndex*14 + noteIndex`, often below $80) and made a Lufia document
// uneditable the moment it reached this module: a Lufia LONG note's opcode IS the key (0..127), and its
// `raw[0]` is the DURATION byte, so the AKAO law both refused every long note as out of range and would have
// written a pitch into a duration byte. The law is stated once, per driver, here.
//
// Returns false (with a sentence) when the target key is outside what the driver's own byte can name; that is
// a capability limit of the dialect, never a statement about the source being read-only.
bool rewriteSourceNoteByte(SourceDriver driver, Event& note, int newKey, std::string* detail) {
  const int oldKey = note.key;
  const int delta = newKey - oldKey;
  if (delta == 0) return true;
  switch (driver) {
    case SourceDriver::Nes:
      // The 2A03 model's converted output and export read `key`; the source byte is provenance.
      note.key = newKey;
      return true;
    case SourceDriver::LufiaSnes: {
      // Long note: the byte IS the (transposed) key, 0..127. Short note: bit 7 marks the short form and the
      // low seven bits are the key. `raw[0]` is the DURATION in both forms and must not be touched.
      if (newKey < 0 || newKey > 0x7F) {
        *detail = "the target pitch is outside the 0..127 a Neverland note byte can name";
        return false;
      }
      note.opcode = note.opcode < 0x80 ? static_cast<std::uint8_t>(newKey)
                                       : static_cast<std::uint8_t>(0x80 | newKey);
      note.key = newKey;
      return true;
    }
    case SourceDriver::SuzukiSnes: {
      // A note byte is `durationIndex*14 + noteIndex`; the absolute pitch is
      // `octave*12 + noteIndex + transpose`, so a semitone delta is a shift of the NOTE INDEX inside its own
      // duration group. Crossing the octave boundary would need an octave command that changes the meaning of
      // every following note, so it is refused rather than guessed.
      const int durationIndex = static_cast<int>(note.opcode) / 14;
      const int noteIndex = static_cast<int>(note.opcode) % 14;
      if (durationIndex == 13 || noteIndex >= 12) {
        *detail = "this event is a rest or a tie in the Suzuki note group, not a pitched note";
        return false;
      }
      const int shifted = noteIndex + delta;
      if (shifted < 0 || shifted > 11) {
        *detail = "crossing the octave boundary would need an octave command that retimes every later note";
        return false;
      }
      note.opcode = static_cast<std::uint8_t>(durationIndex * 14 + shifted);
      note.raw[0] = note.opcode;
      note.key = newKey;
      return true;
    }
    default: {
      // N-SPC (and any future AKAO-shaped source): the note command byte is $80 + (key - 24 - transpose).
      const int opcode = static_cast<int>(note.opcode) + delta;
      if (opcode < static_cast<int>(kLowestNoteOpcode) ||
          opcode > static_cast<int>(kHighestNoteOpcode)) {
        *detail = "the target pitch is outside this driver's note range";
        return false;
      }
      note.opcode = static_cast<std::uint8_t>(opcode);
      note.raw[0] = note.opcode;
      note.key = newKey;
      return true;
    }
  }
}

bool validNoteIndex(const Track& track, std::size_t eventIndex, std::string* detail) {  if (eventIndex >= track.events.size()) {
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
  // EVERY NON-AKAO DRIVER, BY DEFINITION (2026-11-20 audit). This predicate used to list NinSnes, SuzukiSnes
  // and Nes by name, and LufiaSnes — added later — was simply forgotten. `Sequence::driver` is the model's own
  // statement about what its `opcode` bytes ARE: `Akao` means an AKAO opcode, and anything else means the source
  // driver's own byte (akao_seq.h's `SourceDriver` contract). A family list here is therefore a bug waiting for
  // the next driver: the moment a new source family landed, every `if (isSourceByteDocument())` branch routed
  // it into the AKAO byte editor and the user saw "this document is written in its source driver's own bytes".
  // The question this answers is "are these bytes AKAO's?", so it is asked of the enum's meaning, not of a list.
  return sequence.driver != SourceDriver::Akao;
}

bool isModelOnlyAkao(const Sequence& sequence) noexcept {
  return sequence.driver == SourceDriver::Akao && sequence.size == 0 && sequence.length == 0;
}

std::uint32_t nextSyntheticEventOffset(const Track& track) noexcept {
  std::uint32_t highest = 0;
  for (const Event& event : track.events) {
    highest = std::max(highest, event.offset);
  }
  return highest == 0xFFFFFFFFu ? highest : highest + 1u;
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

  // THE NOTE'S END IS THE FIXED POINT (the same rule the AKAO move has used since the 2026-11-06 report):
  // moving the START must not retime anything after the note, so the written duration absorbs the difference.
  // A later start shortens the note; an earlier start lengthens it and, when it would run into the previous
  // timed event, shortens that event so it still ends where the note now starts. This is what makes a drag
  // possible on a monophonic source track whose notes are contiguous - the earlier "keep the duration" rule
  // could not move such a note at all, which is exactly why a real song's box-selection drag did nothing.
  const Event& note = track.events[eventIndex];
  const std::int32_t oldStart = note.tick;
  const std::int32_t written = std::max<std::int32_t>(1, spanOf(note));
  const std::int32_t end = oldStart + written;

  std::int32_t lowerBound = 0;
  std::int32_t predecessorEnd = 0;
  std::size_t predecessorIndex = track.events.size();
  for (std::size_t i = eventIndex; i > 0; --i) {
    const Event& candidate = track.events[i - 1];
    if (!isTimed(candidate)) continue;
    predecessorIndex = i - 1;
    predecessorEnd = candidate.tick + std::max<std::int32_t>(0, spanOf(candidate));
    lowerBound = candidate.tick + 1;  // the predecessor must still occupy at least one tick
    break;
  }
  const std::int32_t upperBound = end - 1;  // the note must still occupy at least one tick
  if (upperBound < lowerBound) {
    result.detail = "there is no room to move this note";
    return result;
  }
  const std::int32_t target = std::clamp<std::int32_t>(newStartTick, lowerBound, upperBound);
  const std::int32_t delta = target - oldStart;
  if (delta == 0) {
    result.okValue = true;
    result.eventIndex = eventIndex;
    result.detail = "no movement was possible";
    return result;
  }

  // Earlier starts may run into the previous timed event: shorten it so it ends exactly where the note starts.
  if (target < predecessorEnd) {
    Event& predecessor = track.events[predecessorIndex];
    const std::int32_t newSpan = target - predecessor.tick;
    const std::int32_t spanChange = newSpan - std::max<std::int32_t>(0, spanOf(predecessor));
    predecessor.deltaTime = newSpan;
    if (predecessor.category == Category::Note || predecessor.category == Category::Tie) {
      predecessor.duration = std::max<std::int32_t>(1, predecessor.duration + spanChange);
    }
  }

  const std::vector<BranchCapture> branches = captureBranches(track);
  Event moved = track.events[eventIndex];
  // `duration` is the SOUNDING length in this model (the decoder stores the measured gate there) and
  // `deltaTime` the WRITTEN span. Both hold their END: a later start shortens both, an earlier start
  // lengthens both, so a note cannot start before it has finished sounding.
  const std::int32_t endSounded = oldStart + std::max<std::int32_t>(0, note.duration);
  moved.tick = target;
  moved.deltaTime = end - target;
  moved.duration = note.duration > 0 ? std::max<std::int32_t>(1, endSounded - target) : end - target;
  track.events.erase(track.events.begin() + static_cast<std::ptrdiff_t>(eventIndex));
  const std::size_t newIndex = insertSorted(track, moved);
  restoreBranches(track, branches);
  track.endTick = std::max(track.endTick, end);
  result.okValue = true;
  result.eventIndex = newIndex;
  result.movedTicks = delta;
  result.detail = "moved " + std::to_string(delta) + " tick(s) with the end held";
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
  // THE DRIVER'S OWN NOTE BYTE (see `rewriteSourceNoteByte`): AKAO's `opcode += delta` law is only valid for
  // N-SPC's $80..$C5 note commands. Suzuki's byte is a duration/note-index pair and a Lufia note's byte is the
  // resolved key (with bit 7 marking the short form), so each family rewrites its own.
  std::string refusal;
  if (!rewriteSourceNoteByte(sequence.driver, note, newKey, &refusal)) {
    result.detail = refusal;
    return result;
  }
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

namespace {

SourceNoteResult insertSourceNoteImpl(Sequence& sequence, std::size_t trackIndex, std::size_t afterIndex,
                                      int key, std::int32_t tick, std::int32_t durationTicks, bool growTimeline) {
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
  std::int32_t span = std::max<std::int32_t>(1, durationTicks);
  const std::int32_t at = std::max<std::int32_t>(0, tick);
  if (!growTimeline) {
    // NON-GROWING INSERT: the note must fit in the existing gap. Clamp to the next timed event's start;
    // refuse when it would overlap the previous timed event or when there is no room at all.
    std::int32_t allowed = span;
    for (const Event& event : track.events) {
      if (!isTimed(event)) continue;
      if (event.tick < at) {
        if (event.tick + spanOf(event) > at) {
          result.detail = "a note cannot be drawn over the previous note (no free gap)";
          return result;
        }
      } else if (event.tick >= at && event.tick < at + allowed) {
        allowed = event.tick - at;
      }
    }
    if (allowed < 1) {
      result.detail = "there is no room before the next note for the new note";
      return result;
    }
    span = allowed;
  }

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
      // The template's own key is the ORIGIN: the dialect law measures the delta from it and rewrites its own
      // byte (Lufia's raw[0] is the duration and must survive; Suzuki's byte is a duration/note-index pair).
      std::string refusal;
      if (!rewriteSourceNoteByte(sequence.driver, note, key, &refusal)) {
        result.detail = refusal;
        return result;
      }
      haveTemplate = true;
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
  // Synthesized: never a branch target, and a unique identity so an offset lookup cannot land on the
  // first decoded event at offset 0.
  note.offset = nextSyntheticEventOffset(track);

  // EXPLICIT INSERT GROWS THE TIMELINE; the pencil/duplicate variant leaves every later tick where it was.
  if (growTimeline) {
    for (Event& event : track.events) {
      if (event.tick >= at) event.tick += span;
    }
  }
  const std::size_t position = insertSorted(track, note);
  shiftBranchesForInsert(track, position);
  if (growTimeline) {
    track.endTick += span;
  } else {
    track.endTick = std::max(track.endTick, at + span);
  }
  result.okValue = true;
  result.eventIndex = position;
  result.detail = std::string(growTimeline ? "note inserted at tick " : "note placed at tick ") +
                  std::to_string(at);
  return result;
}

}  // namespace

SourceNoteResult insertSourceNote(Sequence& sequence, std::size_t trackIndex, std::size_t afterIndex,
                                  int key, std::int32_t tick, std::int32_t durationTicks) {
  return insertSourceNoteImpl(sequence, trackIndex, afterIndex, key, tick, durationTicks, true);
}

SourceNoteResult insertSourceNoteInPlace(Sequence& sequence, std::size_t trackIndex, std::size_t afterIndex,
                                         int key, std::int32_t tick, std::int32_t durationTicks) {
  return insertSourceNoteImpl(sequence, trackIndex, afterIndex, key, tick, durationTicks, false);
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
  tail.offset = nextSyntheticEventOffset(track);  // synthesized continuation, unique identity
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
      // A percussion track's "notes" are kit rows, not pitches: shifting them would pick other drums.
      if (track.voiceKind == akseq::codec::akao::VoiceKind::Percussion) {
        ++missed;
        continue;
      }
      // ONE LAW, PER DRIVER (2026-11-20 audit). Every family's note byte is rewritten by its own rule:
      // N-SPC's command byte, Suzuki's duration/note-index pair, Lufia's resolved key or `0x80|key`, and the NES
      // model's `key` field alone. The old code carried the NES and Suzuki branches plus an AKAO fallback, so a
      // Lufia note (byte 0..127, or 0x80|key) was either SKIPPED as "outside the driver's note range" or, for a
      // short note, shifted blindly; and a note that cannot cross its driver's octave is counted, not guessed.
      std::string refusal;
      if (!rewriteSourceNoteByte(sequence.driver, event, event.key + semitones, &refusal)) {
        ++missed;
        continue;
      }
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
