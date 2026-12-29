#include "akseq/edit/song_edit.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/snes/ninspc_to_akao.h"  // ninSpcTempoPeriodFor: the N-SPC tempo law (findTempo)
#include "akseq/codec/snes/snesmod_spc.h"     // snesModBpmFor: the SNESMOD timer law (findTempo)
#include "akseq/edit/source_control.h"        // the source-byte dialect's own control-event edits
#include "akseq/edit/source_notes.h"          // the source-byte dialect's own note edits
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace akseq::edit {
namespace {

// THE DRIVER DISPATCH (2026-11-20, the input-driver edit audit).
//
// Every primitive below used to guard non-AKAO documents with one refusal: "this document is written in its
// source driver's own bytes, not AKAO's, so the AKAO byte editor cannot edit it". The guard was right about the
// HAZARD (an AKAO byte offset spliced into a source stream corrupts it) and wrong about the ANSWER: it made every
// imported family's notes and effects read-only, and the sentence leaked into the status bar ("cannot move:
// ...") on a real gesture. docs/158 §158.8 is the owner's ruling that decide this: imported music is always
// editable as the output music, nothing is read-only because of its source, and the original image is only the
// native anchor.
//
// So each primitive asks which DOCUMENT it has and routes to the implementation that speaks its language:
//   * `Akao`: the AKAO byte editor below (unchanged);
//   * anything else: `edit/source_notes` (model-field note edits) or `edit/source_control` (model-field
//     control-event edits), which edit the model's own ticks/keys/operands and never splice source bytes.
// There is no per-driver list here: `isSourceByteDocument` is "the driver is not AKAO", so a family added later
// is covered the day it lands instead of the day someone remembers to add it.
[[nodiscard]] bool isAkaoDocument(const Sequence& seq) noexcept { return !isSourceByteDocument(seq); }

using codec::akao::ByteRange;
using codec::akao::Category;
using codec::akao::Event;
using codec::akao::SourceOverlay;
using codec::akao::Track;

Result<NoteChange> failChange(Code code, std::string detail) {
  return Result<NoteChange>{NoteChange{}, Error{code, std::move(detail)}};
}

// Common validation: the track and event must exist, and the event must be an actual note.
Result<Event*> noteAt(Sequence& seq, std::size_t track, std::size_t eventIndex,
                      const char* what) {
  if (track >= seq.tracks.size()) {
    return Result<Event*>{nullptr, Error{Code::TrackOutOfRange,
                                         std::string(what) + ": track " + std::to_string(track) +
                                             " does not exist"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex >= events.size()) {
    return Result<Event*>{nullptr, Error{Code::TrackOutOfRange,
                                         std::string(what) + ": event " +
                                             std::to_string(eventIndex) + " does not exist"}};
  }
  Event& e = events[eventIndex];
  if (e.category != Category::Note || e.key < 0) {
    return Result<Event*>{nullptr,
                          Error{Code::UnknownOpcode,
                                std::string(what) + ": event " + std::to_string(eventIndex) +
                                    " is a " + categoryName(e.category) + ", not a note"}};
  }
  return Result<Event*>{&e, Error{}};
}

}  // namespace

std::span<const std::uint16_t> deltaTimeTable() noexcept { return codec::akao::deltaTimeTable(); }

Result<NoteChange> setNoteKey(Sequence& seq, std::size_t track, std::size_t eventIndex,
                              int newKey) {
  // A SOURCE-BYTE DOCUMENT: the note's pitch is a MODEL field on a source dialect's own byte, so the edit goes
  // through the dialect law (N-SPC's command byte, Suzuki's duration/note-index pair, Lufia's resolved key or
  // `0x80|key`). A source model's key is absolute, so an octave crossing needs no inserted command here.
  if (!isAkaoDocument(seq)) {
    auto found = noteAt(seq, track, eventIndex, "setNoteKey");
    if (!found.ok()) return failChange(found.error.code, found.error.detail);
    const Event& note = *found.value;
    NoteChange change;
    change.track = track;
    change.eventIndex = eventIndex;
    change.offset = note.offset;
    change.before = note.opcode;
    change.keyBefore = note.key;
    SourceNoteResult edited = setSourceNoteKey(seq, track, eventIndex, newKey);
    if (!edited.ok()) return failChange(Code::UnsupportedValue, edited.detail);
    change.eventIndex = edited.eventIndex;
    change.after = seq.tracks[track].events[edited.eventIndex].opcode;
    change.keyAfter = newKey;
    return Result<NoteChange>{change, Error{}};
  }
  auto found = noteAt(seq, track, eventIndex, "setNoteKey");
  if (!found.ok()) return failChange(found.error.code, found.error.detail);
  Event& e = *found.value;

  if (newKey < 0 || newKey > 127) {
    return failChange(Code::UnsupportedValue,
                      "setNoteKey: key " + std::to_string(newKey) + " is outside 0..127");
  }
  // MODEL-ONLY AKAO: the model states an absolute key and a tick, with no byte stream and no 0xA5 octave
  // state. The pitch class in the note opcode is a model convention the layout derives from `key`; write
  // both directly instead of insisting the new key stay inside an octave the image never carried.
  if (isModelOnlyAkao(seq)) {
    const std::uint8_t before = e.opcode;
    const std::uint8_t deltaIndex = static_cast<std::uint8_t>(before % 11);
    const std::uint8_t after = static_cast<std::uint8_t>((newKey % 12) * 11 + deltaIndex);
    if (after > 0x82) {
      return failChange(Code::UnsupportedValue,
                        "setNoteKey: the encoded note byte 0x" + std::to_string(after) +
                            " would not be a note (notes are 0x00..0x82)");
    }
    const int keyBefore = e.key;
    e.opcode = after;
    e.key = newKey;
    NoteChange change;
    change.track = track;
    change.eventIndex = eventIndex;
    change.offset = e.offset;
    change.before = before;
    change.after = after;
    change.keyBefore = keyBefore;
    change.keyAfter = newKey;
    return Result<NoteChange>{change, Error{}};
  }
  const int octaveBase = (e.key / 12) * 12;
  if (newKey < octaveBase || newKey >= octaveBase + 12) {
    return failChange(Code::UnsupportedValue,
                      "setNoteKey: key " + std::to_string(newKey) + " is outside the note's octave (" +
                          std::to_string(octaveBase) + ".." + std::to_string(octaveBase + 11) +
                          "). Crossing an octave would need the 0xA5 OCTAVE event changed, which "
                          "moves every later note in the track, so it is refused rather than done "
                          "silently");
  }

  const std::uint8_t before = e.opcode;
  // op = noteInOctave * 11 + deltaIndex, so the duration rides along untouched.
  const std::uint8_t deltaIndex = static_cast<std::uint8_t>(before % 11);
  const std::uint8_t after =
      static_cast<std::uint8_t>((newKey - octaveBase) * 11 + deltaIndex);
  if (after > 0x82) {
    return failChange(Code::UnsupportedValue,
                      "setNoteKey: the encoded note byte 0x" + std::to_string(after) +
                          " would not be a note (notes are 0x00..0x82)");
  }

  const int keyBefore = e.key;
  e.opcode = after;
  e.key = newKey;

  NoteChange change;
  change.track = track;
  change.eventIndex = eventIndex;
  change.offset = e.offset;
  change.before = before;
  change.after = after;
  change.keyBefore = keyBefore;
  change.keyAfter = newKey;
  return Result<NoteChange>{change, Error{}};
}

std::vector<int> achievableDurations(const Sequence& seq, std::size_t track,
                                     std::size_t eventIndex) {
  std::vector<int> out;
  if (track >= seq.tracks.size() || eventIndex >= seq.tracks[track].events.size()) return out;
  const Event& e = seq.tracks[track].events[eventIndex];
  if (e.category != Category::Note && e.category != Category::Tie && e.category != Category::Rest) {
    return out;
  }
  const auto table = deltaTimeTable();
  const int currentIndex = e.opcode % 11;
  const int adjustment = e.duration - static_cast<int>(table[static_cast<std::size_t>(currentIndex)]);
  out.reserve(table.size());
  for (const auto value : table) {
    const int achieved = static_cast<int>(value) + adjustment;
    if (achieved > 0) out.push_back(achieved);
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

Result<NoteChange> setNoteDuration(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                   int ticks) {
  // A SOURCE-BYTE DOCUMENT: the written duration is a MODEL field (the writer re-encodes from it), so the edit
  // is a model-field resize, clamped to the room before the next timed event rather than to a delta table.
  if (!isAkaoDocument(seq)) {
    auto found = noteAt(seq, track, eventIndex, "setNoteDuration");
    if (!found.ok()) return failChange(found.error.code, found.error.detail);
    const Event& note = *found.value;
    NoteChange change;
    change.track = track;
    change.eventIndex = eventIndex;
    change.offset = note.offset;
    change.before = note.opcode;
    change.keyBefore = note.key;
    change.keyAfter = note.key;
    SourceNoteResult edited = setSourceNoteDuration(seq, track, eventIndex, ticks);
    if (!edited.ok()) return failChange(Code::UnsupportedValue, edited.detail);
    change.eventIndex = edited.eventIndex;
    change.after = seq.tracks[track].events[edited.eventIndex].opcode;
    return Result<NoteChange>{change, Error{}};
  }
  auto found = noteAt(seq, track, eventIndex, "setNoteDuration");
  if (!found.ok()) return failChange(found.error.code, found.error.detail);
  Event& e = *found.value;

  // MODEL-ONLY AKAO: ticks are authoritative, so any positive length is legal. There is no delta table to
  // snap to and no byte to rewrite; the layout derives the note's timing fields from the model.
  if (isModelOnlyAkao(seq)) {
    if (ticks <= 0) {
      return failChange(Code::UnsupportedValue,
                        "setNoteDuration: a note duration must be positive");
    }
    const std::uint8_t before = e.opcode;
    e.duration = ticks;
    e.deltaTime = ticks;
    NoteChange change;
    change.track = track;
    change.eventIndex = eventIndex;
    change.offset = e.offset;
    change.before = before;
    change.after = e.opcode;
    change.keyBefore = e.key;
    change.keyAfter = e.key;
    return Result<NoteChange>{change, Error{}};
  }

  const auto table = deltaTimeTable();
  const int currentIndex = e.opcode % 11;
  // The decoder's duration is derived from the delta value plus a state adjustment (slur, legato,
  // or a FixedDuration overwrite). That adjustment is the same for every delta index, so measuring
  // it from the note as decoded lets the inverse be exact instead of assumed.
  const int adjustment = e.duration - static_cast<int>(table[static_cast<std::size_t>(currentIndex)]);

  int bestIndex = currentIndex;
  int bestError = 1 << 30;
  for (std::size_t i = 0; i < table.size(); ++i) {
    const int achieved = static_cast<int>(table[i]) + adjustment;
    const int error = std::abs(achieved - ticks);
    if (error < bestError) {
      bestError = error;
      bestIndex = static_cast<int>(i);
    }
  }
  const int achievable = static_cast<int>(table[static_cast<std::size_t>(bestIndex)]) + adjustment;
  // The eleven table values are the only lengths the format can express. If the nearest is more
  // than a tick out, say so rather than silently writing something the caller did not ask for.
  if (std::abs(achievable - ticks) > 1) {
    return failChange(Code::UnsupportedValue,
                      "setNoteDuration: " + std::to_string(ticks) +
                          " ticks is not expressible; the nearest the delta table allows here is " +
                          std::to_string(achievable));
  }

  const std::uint8_t before = e.opcode;
  const std::uint8_t noteInOctave = static_cast<std::uint8_t>(before / 11);
  const std::uint8_t after = static_cast<std::uint8_t>(noteInOctave * 11 + bestIndex);

  e.opcode = after;
  e.duration = achievable;
  e.deltaTime = achievable + (e.duration - achievable);  // unchanged in practice; kept explicit

  NoteChange change;
  change.track = track;
  change.eventIndex = eventIndex;
  change.offset = e.offset;
  change.before = before;
  change.after = after;
  change.keyBefore = e.key;
  change.keyAfter = e.key;
  return Result<NoteChange>{change, Error{}};
}

namespace {

// Does this event ADVANCE THE CLOCK? Only note, tie and rest bytes carry a delta; every control event
// is instantaneous and rides along on whatever tick the walk is at. The distinction is load-bearing in
// both directions here: the predecessor a move takes time from must be one of these, and the events
// that travel WITH a note must not be.
bool advancesTime(const Event& e) {
  return e.category == Category::Note || e.category == Category::Tie || e.category == Category::Rest;
}

// Is there a branch or a counted-loop marker in the span this move RE-TIMES?
//
// THE EARLIER RULE WAS A WHOLE-TRACK "reorderable" REFUSAL, AND IT WAS TOO BROAD. It said a byte-offset
// stream could not tolerate a move because the edit "reorders the bytes" - but this implementation never
// moves or reorders a byte: it swaps two DELTA VALUES (the predecessor's and the note's), so every offset,
// every branch target and every loop boundary address stays exactly where it was. Since every FF7 track
// carries 0xC8/0xC9, the broad rule refused every note in every real song, and the UI bypassed it with a
// direct tick write - which is the user's "when I move notes, it breaks other notes later in the sequence".
//
// What IS at risk is a boundary whose TICK the redistribution changes: the events strictly between the
// predecessor and the note shift by the handed-over time. A loop or branch marker in that span would have
// its own timing moved, so the move is refused THERE - the narrow, real reason - and a marker anywhere else
// is proven irrelevant by construction.
bool controlFlowMarkerBetween(const Track& track, std::int32_t afterTick, std::int32_t throughTick) {
  for (const Event& e : track.events) {
    if (e.opcode != 0xF0 && e.opcode != 0xEF && e.opcode != 0xC8 && e.opcode != 0xC9) continue;
    // `throughTick` is inclusive: a marker on the note's own tick that sits BEFORE it in the stream also
    // moves when the running sum is rebuilt, and one after it is carried with the note.
    if (e.tick > afterTick && e.tick <= throughTick) return true;
  }
  return false;
}

// The CONTROL-EVENT move's own guard: a loop/branch marker between the old and new positions would have its
// byte position reordered underneath its target. Markers anywhere else in the track stay byte-addressable and
// do not refuse the move (the whole-track version refused every control move on every FF7 song).
bool controlFlowMarkerBetween(const Track& track, std::int32_t oldTick, std::int32_t newTick,
                              std::uint32_t movedOffset) {
  const std::int32_t lo = std::min(oldTick, newTick);
  const std::int32_t hi = std::max(oldTick, newTick);
  for (const Event& e : track.events) {
    if (e.offset == movedOffset) continue;
    if (e.opcode != 0xF0 && e.opcode != 0xEF && e.opcode != 0xC8 && e.opcode != 0xC9) continue;
    if (e.tick >= lo && e.tick <= hi) return true;
  }
  return false;
}

}  // namespace

Result<NoteMove> moveNoteStart(Sequence& seq, std::size_t track, std::size_t eventIndex,
                               std::int32_t newTick) {
  const auto fail = [](Code code, std::string detail) {
    return Result<NoteMove>{NoteMove{}, Error{code, std::move(detail)}};
  };

  // A SOURCE-BYTE DOCUMENT: the move is a MODEL-field edit (the end stays fixed and the written duration
  // absorbs the difference), bounded by the neighbouring timed events rather than by a delta table.
  if (!isAkaoDocument(seq)) {
    if (track >= seq.tracks.size()) {
      return fail(Code::TrackOutOfRange,
                  "moveNoteStart: track " + std::to_string(track) + " does not exist");
    }
    auto& events = seq.tracks[track].events;
    if (eventIndex >= events.size()) {
      return fail(Code::TrackOutOfRange,
                  "moveNoteStart: event " + std::to_string(eventIndex) + " does not exist");
    }
    if (events[eventIndex].category != Category::Note || events[eventIndex].key < 0) {
      return fail(Code::UnknownOpcode,
                  "moveNoteStart: event " + std::to_string(eventIndex) + " is a " +
                      categoryName(events[eventIndex].category) + ", not a note");
    }
    NoteMove move;
    move.track = track;
    move.eventIndex = eventIndex;
    move.tickBefore = events[eventIndex].tick;
    move.requestedTick = newTick;
    SourceNoteResult moved = moveSourceNote(seq, track, eventIndex, newTick);
    if (!moved.ok()) return fail(Code::UnsupportedValue, moved.detail);
    move.eventIndex = moved.eventIndex;
    move.tickAfter = seq.tracks[track].events[moved.eventIndex].tick;
    move.movedTicks = moved.movedTicks;
    move.carriedEvents = 0;  // a source move carries no control events: every other tick is untouched
    return Result<NoteMove>{move, Error{}};
  }

  if (track >= seq.tracks.size()) {
    return fail(Code::TrackOutOfRange,
                "moveNoteStart: track " + std::to_string(track) + " does not exist");
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex >= events.size()) {
    return fail(Code::TrackOutOfRange,
                "moveNoteStart: event " + std::to_string(eventIndex) + " does not exist");
  }
  if (events[eventIndex].category != Category::Note || events[eventIndex].key < 0) {
    return fail(Code::UnknownOpcode,
                "moveNoteStart: event " + std::to_string(eventIndex) + " is a " +
                    categoryName(events[eventIndex].category) + ", not a note");
  }

  // MODEL-ONLY AKAO: `tick` is the document's own statement, not a running sum of note delta bytes. Set the
  // note's tick, carry the same-tick control group that follows it, re-sort stably and touch nothing else -
  // in particular no later note's tick and no offset (which is a per-track event identity here).
  if (isModelOnlyAkao(seq)) {
    if (newTick < 0) {
      return fail(Code::UnsupportedValue, "moveNoteStart: a note cannot start before tick 0");
    }
    const std::int32_t tickBefore = events[eventIndex].tick;
    const std::uint32_t noteOffset = events[eventIndex].offset;
    std::size_t groupEnd = eventIndex + 1;
    while (groupEnd < events.size() && !advancesTime(events[groupEnd]) &&
           events[groupEnd].tick == tickBefore) {
      ++groupEnd;
    }
    const std::size_t carried = groupEnd - eventIndex - 1;
    for (std::size_t i = eventIndex; i < groupEnd; ++i) events[i].tick = newTick;
    std::stable_sort(events.begin(), events.end(),
                     [](const Event& a, const Event& b) { return a.tick < b.tick; });
    std::size_t newIndex = eventIndex;
    for (std::size_t i = 0; i < events.size(); ++i) {
      if (events[i].category == Category::Note && events[i].offset == noteOffset &&
          events[i].tick == newTick) {
        newIndex = i;
        break;
      }
    }
    NoteMove result;
    result.track = track;
    result.wasEventIndex = eventIndex;
    result.eventIndex = newIndex;
    result.tickBefore = tickBefore;
    result.tickAfter = events[newIndex].tick;
    result.requestedTick = newTick;
    result.movedTicks = result.tickAfter - tickBefore;
    result.carriedEvents = carried;
    return Result<NoteMove>{result, Error{}};
  }

  // The predecessor that advances time. Only that kind has a delta to give.
  std::size_t pred = eventIndex;
  while (pred > 0) {
    --pred;
    if (advancesTime(events[pred])) break;
  }
  if (pred == eventIndex || !advancesTime(events[pred])) {
    return fail(Code::UnsupportedValue,
                "moveNoteStart: note " + std::to_string(eventIndex) +
                    " has no preceding timed event, so there is no earlier time for it to take");
  }

  const std::int32_t tickBefore = events[eventIndex].tick;
  const std::int32_t predTick = events[pred].tick;
  // The note cannot start before its predecessor does, so the whole move is bounded by that gap.
  const std::int32_t reach = tickBefore - predTick;
  if (reach <= 0) {
    return fail(Code::UnsupportedValue,
                "moveNoteStart: note " + std::to_string(eventIndex) +
                    " shares its predecessor's tick, so it has no room to move earlier");
  }

  // THE NARROW CONTROL-FLOW REFUSAL. The redistribution changes the tick of every event strictly between
  // the predecessor and the note, so a loop or branch boundary in that span is the only one this edit can
  // move - see `controlFlowMarkerBetween`. Everything else in the track is byte-addressed, and no byte
  // moves. Reported rather than worked around: silently moving a loop bound is worse than not moving.
  if (controlFlowMarkerBetween(seq.tracks[track], predTick, tickBefore)) {
    return fail(Code::UnsupportedValue,
                "moveNoteStart: track " + std::to_string(track + 1) +
                    " carries a branch or a counted loop between the note and its predecessor; moving "
                    "the note would retime that boundary");
  }

  // The events that travel with the note: everything after it that shares its tick and does not advance
  // time. A volume or pan cue on the note's own tick is part of its attack.
  std::size_t groupEnd = eventIndex + 1;
  while (groupEnd < events.size() && !advancesTime(events[groupEnd]) &&
         events[groupEnd].tick == tickBefore) {
    ++groupEnd;
  }

  // Snap the distance to one THE TWO DELTAS CAN BOTH EXPRESS.
  //
  // WHY SNAPPING THEM SEPARATELY IS WRONG, because that was the first version of this and it moved notes
  // the WRONG WAY. The pair (predecessor delta, note delta) has a FIXED SUM: a note's start tick is the
  // running sum of every delta before it, so the only way to move a note is to hand time between it and
  // the event in front of it. Snapping each delta to its own nearest table value breaks that sum - the
  // note then lands at `predNewDelta + everything before`, which is not `tickBefore + applied`, and a drag
  // of 48 ticks earlier came out 96 ticks later. So the candidate is a single `applied`, and BOTH
  // resulting deltas are tested as table values together; the first candidate in the table's order that
  // satisfies both wins, which makes "nearest expressible distance" fall out of the iteration rather than
  // being a separate rounding step that can disagree with it.
  //
  // BOTH DIRECTIONS, NOT ONLY EARLIER (2026-11-06 evening). Moving a note EARLIER means the note's own
  // delta GROWS while the predecessor's SHRINKS; moving it LATER means the predecessor's delta GROWS and
  // the note's own SHRINKS. The morning round swept only a SHRINKING predecessor (`p < predDelta`), so
  // every candidate distance was negative: a drag to the right was refused, or - when the pair admitted
  // any earlier move at all - moved the note LEFT. That is the user's report: "I'll move a note and then
  // it doesn't actually move to where I moved it to." The sum is conserved either way, so the sweep below
  // ranges over every table-valued `p` that leaves a table-valued note delta.
  const int predDelta = events[pred].deltaTime;
  const int noteDelta = events[eventIndex].deltaTime;

  const auto isTableValue = [](int delta) {
    const auto table = deltaTimeTable();
    for (const std::uint16_t value : table) {
      if (static_cast<int>(value) == delta) return true;
    }
    return false;
  };
  // The delta index that best expresses a delta, for the note-byte legality test below.
  const auto indexForDelta = [](int delta) {
    const auto table = deltaTimeTable();
    int best = 0;
    int bestError = 1 << 30;
    for (std::size_t i = 0; i < table.size(); ++i) {
      const int error = std::abs(static_cast<int>(table[i]) - delta);
      if (error < bestError) {
        bestError = error;
        best = static_cast<int>(i);
      }
    }
    return best;
  };
  // A note byte must stay a note: it is `pitchClass * 11 + deltaIndex`, and the largest legal byte is
  // 0x82, so a note in a high pitch class cannot take the longest delta index. Checked as a byte rather
  // than as a table value, because that is the constraint the format actually has.
  const int pitchClass = events[eventIndex].opcode / 11;

  // SWEEP THE PREDECESSOR'S POSSIBLE NEW DELTA, NOT THE DISTANCE.
  //
  // This is the loop shape that matches the format, after three versions that did not. Write `p` for the
  // delta the predecessor will carry. The note's start is `predTick + p`, so the distance travelled is
  // `x = p - predDelta`, and the conserved sum forces the note's own new delta to
  // `noteDelta + predDelta - p`. BOTH must be table values: the predecessor's byte carries its delta
  // index, and the note byte IS `pitchClass * 11 + deltaIndex`.
  //
  // THE SWEEP COVERS BOTH DIRECTIONS. `p < predDelta` moves the note earlier, `p > predDelta` later, and
  // `p == predDelta` is no move at all. `p` is bounded by the table (1..192) and `noteNew` by its smallest
  // entry (3), which gives the real limit on how far a note can travel: `p <= predDelta + noteDelta - 3`.
  //
  // The earlier versions swept `x` over the table's values with bounds on `x`, which is a different set;
  // and the 2026-11-06 morning version swept only `p < predDelta`, which made a rightward drag impossible
  // and is the user's "it doesn't actually move to where I moved it to".

  // The requested distance, clamped to the outer range the table could possibly honour. The exact
  // distance is chosen by the sweep; this clamp only keeps `want` comparable with the candidates.
  const std::int32_t maxLater = std::min<std::int32_t>(192 - predDelta, noteDelta - 3);
  const std::int32_t maxEarlier = 1 - predDelta;
  const std::int32_t want =
      std::clamp<std::int32_t>(newTick - tickBefore, maxEarlier, std::max<std::int32_t>(maxLater, 0));

  // The score of a candidate, on ONE ordered key: the direction the user pushed first, then the distance
  // from the request, then the smaller move. An explicit sort key rather than a chain of "is this
  // better" tests — the chain is where this went wrong twice, each fix moving the decision into another
  // branch, and the outcome was a drag that moved a note the OPPOSITE way.
  //
  // The direction rule is not cosmetic: a 48-tick drag back from a 96-tick predecessor can be honoured
  // as -48 or +48, and without it the loop took whichever it met first, so dragging a note LEFT moved it
  // RIGHT.
  const std::int32_t direction = want < 0 ? -1 : (want > 0 ? 1 : 0);
  const auto score = [&](std::int32_t candidate) {
    const std::int32_t candidateSign = candidate < 0 ? -1 : (candidate > 0 ? 1 : 0);
    const int directionMatch = (direction == 0 || candidateSign == direction) ? 0 : 1;
    const int error = std::abs(static_cast<int>(candidate) - static_cast<int>(want));
    const int distance = static_cast<int>(std::abs(candidate));
    return std::tuple<int, int, int>{directionMatch, error, distance};
  };

  // PREVIOUS `p` AND NOTE DELTA MUST BOTH BE TABLE VALUES — the rule the 367-check sweep asserts.
  //
  // A relaxation was tried and REVERTED: letting the note's new delta be a non-table value within a
  // one-tick tolerance made `moveNoteStart` accept notes it used to refuse, and 95 of the 367 checks
  // failed because `tickAfter` no longer agreed with the pair's conserved sum. The looser rule is a
  // different contract, not a bug fix, and changing a tested contract to make a UI check go green is the
  // wrong trade. The cost of keeping it is real and is recorded in docs/26: a note whose decoded delta is
  // not in the table (about half of them) cannot be moved in time at all.
  std::int32_t applied = 0;
  std::int32_t chosenPredDelta = 0;
  std::int32_t chosenNoteDelta = 0;
  bool chosen = false;
  std::tuple<int, int, int> bestScore{1 << 30, 1 << 30, 1 << 30};
  const std::int32_t lastP = std::min<std::int32_t>(192, predDelta + noteDelta - 3);
  for (std::int32_t p = 1; p <= lastP; ++p) {
    if (!isTableValue(static_cast<int>(p))) continue;
    const std::int32_t noteNew = noteDelta + predDelta - p;
    if (noteNew < 3 || !isTableValue(static_cast<int>(noteNew))) continue;
    if (pitchClass * 11 + indexForDelta(static_cast<int>(noteNew)) > 0x82) continue;
    const std::int32_t candidate = p - predDelta;
    // A zero distance is not a move: it would make every unpairable note look "movable" and report a
    // successful edit that changed nothing.
    if (candidate == 0) continue;
    const auto candidateScore = score(candidate);
    if (!chosen || candidateScore < bestScore) {
      bestScore = candidateScore;
      applied = candidate;
      chosenPredDelta = p;
      chosenNoteDelta = noteNew;
      chosen = true;
    }
  }
  if (!chosen) {
    return fail(Code::UnsupportedValue,
                "moveNoteStart: this note has no other position the delta table can express");
  }

  // WRITE THE TWO DELTAS THAT WERE CHOSEN. Neither is re-snapped, and that is load-bearing.
  //
  // `p` and the note's new delta were both verified to BE table values by the loop above, so there is
  // nothing left to round - and rounding anyway is exactly what broke this: a `reindex` helper that
  // snapped the requested delta to the nearest table value turned the predecessor's 48 back into 192 on
  // a (192, 48) pair, because the note's own delta adjustment made the comparison disagree. The pair's
  // sum then stopped being conserved, the note's own delta was clobbered to 3 ticks, and the note landed
  // at a tick that neither the request nor the report described. A conserved sum is the whole invariant
  // this edit rests on, so the two numbers are written as chosen.
  //
  // The DELTA INDEX is what the byte carries: `opcode = pitchClass * 11 + deltaIndex`. Each event keeps
  // its own pitch class and takes the index of its new delta. The note's duration adjustment - the
  // decoder's slur/legato correction, measured from the note as decoded - is preserved, so a move cannot
  // re-articulate it.
  const auto setDelta = [](Event& e, int newDelta) -> bool {
    const auto table = deltaTimeTable();
    const int currentIndex = e.opcode % 11;
    const int adjustment =
        e.duration - static_cast<int>(table[static_cast<std::size_t>(currentIndex)]);
    int index = -1;
    for (std::size_t i = 0; i < table.size(); ++i) {
      if (static_cast<int>(table[i]) == newDelta) {
        index = static_cast<int>(i);
        break;
      }
    }
    if (index < 0) return false;  // the caller proved this cannot happen; refusing beats guessing
    // THE BYTE'S OWN FAMILY DECIDES ITS BASE. A note byte is `pitchClass * 11 + deltaIndex` (0x00..0x83), a
    // tie is 0x84..0x8E and a rest is 0x8F..0x99. This used to compute `pitch * 11 + index` for EVERY family,
    // so a TIE predecessor came out as `12*11 + index` (>= 0x84) and was then rejected by the note-only 0x82
    // bound - with the message "the preceding event's new length is not expressible in the delta-time table",
    // which named the table while the real cause was the family. That one line is why a group drag on FF7
    // refused whenever the dragged note followed a tie or a rest, which is most sustained music.
    const std::uint8_t index8 = static_cast<std::uint8_t>(index);
    std::uint8_t after = 0;
    if (e.category == Category::Tie) {
      after = static_cast<std::uint8_t>(0x84 + index8);
      if (after > 0x8E) return false;
    } else if (e.category == Category::Rest) {
      after = static_cast<std::uint8_t>(0x8F + index8);
      if (after > 0x99) return false;
    } else {
      const std::uint8_t pitch = static_cast<std::uint8_t>(e.opcode / 11);
      after = static_cast<std::uint8_t>(pitch * 11 + index8);
      if (after > 0x82) return false;
    }
    e.opcode = after;
    e.deltaTime = newDelta;
    // A NOTE/TIE carries a SOUNDING duration (the decoder's gate/slur correction applied); a REST is silence
    // and its duration field is not a positive length - writing `newDelta + adjustment` on a rest produced a
    // negative duration, which the move's own final guard then refused ("the move would give an event a
    // non-positive duration"). The rest's delta alone is its length, so its duration is left alone.
    if (e.category == Category::Rest) {
      e.duration = std::max<std::int32_t>(0, e.duration);
    } else {
      e.duration = e.deltaTime + adjustment;
    }
    return true;
  };

  if (applied != 0) {
    Event note = events[eventIndex];
    Event predEvent = events[pred];
    const std::int32_t tickAfter = tickBefore + applied;
    const int predTarget = static_cast<int>(chosenPredDelta);
    if (predTarget < 1) {
      return fail(Code::UnsupportedValue,
                  "moveNoteStart: the preceding event has only " + std::to_string(predDelta) +
                      " ticks to give, so the note cannot move " +
                      std::to_string(std::abs(static_cast<int>(applied))));
    }
    if (!setDelta(predEvent, predTarget)) {
      return fail(Code::UnsupportedValue,
                  "moveNoteStart: the preceding event's new length is not expressible in the "
                  "delta-time table");
    }
    if (!setDelta(note, static_cast<int>(chosenNoteDelta))) {
      return fail(Code::UnsupportedValue,
                  "moveNoteStart: the note's new length is not expressible in the delta-time table");
    }
    if ((predEvent.category != Category::Rest && predEvent.duration <= 0) || note.duration <= 0) {
      return fail(Code::UnsupportedValue,
                  "moveNoteStart: the move would give an event a non-positive duration");
    }

    // Reassemble the track in the same ORDER, swapping in the two re-timed events.
    //
    // THE ORDER DOES NOT CHANGE, AND THAT IS THE POINT. What moves a note in time is the delta its
    // predecessor hands over, not its slot in the stream: the events strictly between the predecessor
    // and the note shift the other way by the same amount, which is why the total - and therefore every
    // later tick - is untouched.
    std::vector<Event> rebuilt;
    rebuilt.reserve(events.size());
    // Where the note's own control events end, so their ticks can be stamped from the note.
    std::size_t carriedEnd = 0;
    for (std::size_t i = 0; i < events.size(); ++i) {
      if (i == pred) {
        rebuilt.push_back(predEvent);
        continue;
      }
      if (i == eventIndex) {
        rebuilt.push_back(note);
        for (std::size_t g = eventIndex + 1; g < groupEnd; ++g) rebuilt.push_back(events[g]);
        carriedEnd = rebuilt.size();
        continue;
      }
      if (i > eventIndex && i < groupEnd) continue;  // already emitted with the note
      rebuilt.push_back(events[i]);
    }

    // THE TICKS ARE WALKED FORWARD FROM THE TRACK'S OWN START, and the note's is set EXPLICITLY rather
    // than left to the running sum.
    //
    // That is not belt-and-braces: the running sum alone is WRONG here, and it produced a move in the
    // opposite direction from the one asked for. The sum re-derives the note's tick from the
    // PREDECESSOR's new delta, and the entry it lands on is `predNoLongerEndsHere` only if the events
    // before the note are untouched - but the note's own new delta is what the user's drag is expressed
    // in, so the two must be stated together. `tickAfter` is the one number the edit is ABOUT, so it is
    // assigned, and everything else is derived from the ordered deltas as the format defines them.
    //
    // A CONTROL EVENT DOES NOT ADVANCE THE SUM but still sits at a tick, so it is carried explicitly from
    // the note it belongs to, keeping its offset - which preserves a cue written on the beat and one
    // written a tick late alike.
    std::int32_t running = 0;
    bool reachedNote = false;
    for (std::size_t i = 0; i < rebuilt.size(); ++i) {
      Event& e = rebuilt[i];
      if (i == eventIndex) {
        e.tick = tickAfter;
        reachedNote = true;
      } else if (reachedNote && i < carriedEnd) {
        e.tick = tickAfter + (e.tick - tickBefore);  // its original offset from the note
      } else {
        e.tick = running;
      }
      if (advancesTime(e)) running = e.tick + e.deltaTime;
    }
    events = std::move(rebuilt);
  }

  // The note keeps its INDEX: the rebuild walks the original order and substitutes in place, so the
  // moved position in the byte stream is expressed by the deltas of its neighbours, not by its slot in
  // the vector. Reporting `eventIndex` unchanged is therefore true rather than convenient.
  NoteMove result;
  result.track = track;
  result.wasEventIndex = eventIndex;
  result.eventIndex = eventIndex;
  result.tickBefore = tickBefore;
  result.tickAfter = events[eventIndex].tick;
  result.requestedTick = newTick;
  result.movedTicks = result.tickAfter - tickBefore;
  result.carriedEvents = groupEnd - eventIndex - 1;
  return Result<NoteMove>{result, Error{}};
}

std::size_t transposeTrack(Sequence& seq, std::size_t track, int semitones) {
  // A SOURCE-BYTE DOCUMENT: every family's note byte has its own law, and a note that cannot cross its
  // driver's octave is skipped and counted rather than guessed (the gesture reports the skips).
  if (!isAkaoDocument(seq)) {
    if (track >= seq.tracks.size() || semitones == 0) return 0;
    return transposeSourceNotes(seq, static_cast<int>(track), semitones, nullptr);
  }
  if (track >= seq.tracks.size() || semitones == 0) return 0;
  std::size_t moved = 0;
  auto& events = seq.tracks[track].events;
  std::vector<Shift> shifts;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].category != Category::Note || events[i].key < 0) continue;
    const int targetKey = events[i].key + semitones;
    if (targetKey < 0 || targetKey > 127) continue;
    auto r = setNoteKeyAcrossOctaves(seq, track, i, targetKey, &shifts);
    if (r.ok()) {
      ++moved;
      i = r.value.eventIndex;
    }
  }
  return moved;
}

std::size_t transposeAll(Sequence& seq, int semitones, std::size_t* skipped) {
  // Count the notes once, up front, and derive "skipped" from the moved count: the old version also
  // counted the total a second time afterwards and built a `before` vector nothing filled (CORE-16).
  std::size_t totalNotes = 0;
  for (const auto& tr : seq.tracks) {
    for (const auto& e : tr.events) {
      if (e.category == Category::Note && e.key >= 0) ++totalNotes;
    }
  }
  std::size_t moved = 0;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    moved += transposeTrack(seq, t, semitones);
  }
  if (skipped != nullptr) *skipped = totalNotes - std::min(moved, totalNotes);
  return moved;
}

// Insert or remove bytes in a byte vector at `at`. Used on the song's program and on the flattened
// source, so the two stay aligned.
bool applyByteShift(std::vector<std::uint8_t>& bytes, std::size_t at, int delta) {
  if (delta == 0) return true;
  if (at > bytes.size()) return false;
  if (delta > 0) {
    bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                 static_cast<std::size_t>(delta), std::uint8_t{0});
    return true;
  }
  const std::size_t count = static_cast<std::size_t>(-delta);
  if (at + count > bytes.size()) return false;
  bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(at),
              bytes.begin() + static_cast<std::ptrdiff_t>(at + count));
  return true;
}

Result<ExportReport> exportSong(const std::filesystem::path& sourcePath, const Sequence& edited,
                                std::span<const std::uint8_t> flattened,
                                const std::filesystem::path& outPath,
                                std::span<const Shift> shifts,
                                const ImageRewrite& rewriteImage,
                                const ExportTagOverrides& tagOverrides) {
  auto chain = psf::loadChain(sourcePath);
  if (!chain.ok()) return Result<ExportReport>{ExportReport{}, chain.error};

  // The song is the last member (the chain is deepest-library-first), and its own program is what
  // carries the sequence overlay. Patching the library would edit every song at once.
  psf::Psf song = chain.value.back();

  auto songExe = psf::parseExe(song.exe);
  if (!songExe.ok()) return Result<ExportReport>{ExportReport{}, songExe.error};

  // Where the sequence sits inside the song's own program. THE GUARD IS FOR AN IMAGE-BACKED MODEL ONLY:
  // an image-less model (length 0 — a bridge/velocity prepared copy, an NES/N-SPC/Suzuki import) is laid
  // out below and written plainly, so it has no overlay relationship with the host at all. Refusing it
  // here on `vma == 0` blocked every bridged export before the first byte was written (measured
  // 2026-11-05: ActRaiser 1 "Opening" -> ff7 was refused with "the sequence at 0x0 is not inside the
  // song's own overlay" although the length-0 branch below never touches the host's bytes).
  if (edited.length != 0 &&
      (edited.vma < songExe.value.textVma ||
       edited.vma + edited.length > songExe.value.textVma + songExe.value.textSize)) {
    return Result<ExportReport>{
        ExportReport{},
        Error{Code::TrackOutOfRange,
              "exportSong: the sequence at 0x" + std::to_string(edited.vma) +
                  " is not inside the song's own overlay (0x" + std::to_string(songExe.value.textVma) +
                  " + " + std::to_string(songExe.value.textSize) +
                  "). Editing it here would mean editing the shared library"}};
  }
  // The PS-X EXE header is 0x800 bytes before the text. `psf::kHeaderSize` is NOT this — it is the
  // 16-byte PSF *container* header, and using it here patched 0x800 bytes too early, straight
  // through the EXE header. That is an easy and expensive confusion, and the reload check below
  // caught it: the reloaded file reported a text size of 0x34462218.
  constexpr std::size_t kPsxExeHeaderSize = 0x800;
  const bool haveExeOffset = edited.vma >= songExe.value.textVma;
  const std::size_t sequenceInExe =
      haveExeOffset ? kPsxExeHeaderSize + static_cast<std::size_t>(edited.vma - songExe.value.textVma) : 0;

  // The overlay: the bytes the model does not determine, taken from the source it was decoded from.
  // AN IMAGE-LESS MODEL IS LAID OUT BEFORE MEASURING IT: there is no source image for the overlay path, and
  // `measure` needs the layout's byte offsets. Laying it out here (once) also means the encoder writes the
  // laid-out model plainly instead of mixing it with host bytes, which is what the image-preserving path
  // would otherwise do - and did: a converted 106 exported that way crashed the real FF7 driver at 0.18 s
  // ("BREAK!") because preserved host sequence bytes landed in the middle of its operand stream.
  codec::akao::Sequence laidOut;
  codec::akao::Sequence* layoutTarget = nullptr;
  if (edited.length == 0) {
    laidOut = edited;
    codec::akao::layoutImageLessSequence(laidOut);
    layoutTarget = &laidOut;
  }
  const codec::akao::Sequence& measured = layoutTarget != nullptr ? *layoutTarget : edited;
  auto ranges = codec::akao::measure(measured);
  if (!ranges.ok()) return Result<ExportReport>{ExportReport{}, ranges.error};

  // A length-changing edit moved the sequence, so move the two images it lives in by the same amount
  // at the same relative position. Without this the overlay would read an unmodelled byte from
  // wherever the shift left that address - the code from one byte further on - and the export would
  // be quietly wrong in exactly the bytes nobody modells.
  std::vector<std::uint8_t> shiftedSource;
  int totalDelta = 0;
  if (!shifts.empty()) {
    shiftedSource.assign(flattened.begin(), flattened.end());
    for (const Shift& shift : shifts) {
      if (!applyByteShift(song.exe, sequenceInExe + shift.at, shift.delta) ||
          !applyByteShift(shiftedSource, edited.offset + shift.at, shift.delta)) {
        return Result<ExportReport>{
            ExportReport{}, Error{Code::TrackOutOfRange,
                                  "exportSong: a length-changing edit at sequence byte " +
                                      std::to_string(shift.at) +
                                      " does not fit in the program or source image"}};
      }
      totalDelta += shift.delta;
    }
    if (totalDelta != 0) {
      // The PS-X EXE describes its own text size at 0x1C. Growing the text without saying so would
      // leave a header that disagrees with the bytes beside it.
      const std::int64_t newText = static_cast<std::int64_t>(songExe.value.textSize) + totalDelta;
      if (newText < 0 || newText > 0x7FFFFFFF) {
        return Result<ExportReport>{ExportReport{},
                                    Error{Code::CorruptHeader,
                                          "exportSong: the EXE text size would become negative"}};
      }
      songExe.value.textSize = static_cast<std::uint32_t>(newText);
      song.exe[0x1C] = static_cast<std::uint8_t>(songExe.value.textSize & 0xFF);
      song.exe[0x1D] = static_cast<std::uint8_t>((songExe.value.textSize >> 8) & 0xFF);
      song.exe[0x1E] = static_cast<std::uint8_t>((songExe.value.textSize >> 16) & 0xFF);
      song.exe[0x1F] = static_cast<std::uint8_t>((songExe.value.textSize >> 24) & 0xFF);
    }
    flattened = std::span<const std::uint8_t>(shiftedSource);
  }

  SourceOverlay overlay;
  overlay.source = flattened;
  overlay.sourceOffset = measured.offset;
  overlay.ranges = std::move(ranges.value);

  codec::akao::EncodeReport encodeReport{};
  // ENCODE THE MODEL THAT WAS MEASURED. An image-less model has no source image for the overlay path - the
  // layout above is its byte image - so it is encoded plainly; a model that carries its own bytes keeps the
  // overlay path unchanged. Gating the layout on the driver was tried and REVERTED: the converted NES
  // sequence no longer reports driver `Nes` at this point, so the gate broke the NES export itself ("size
  // field (0) implies a length of 16"). The FF4 interaction is an open question, recorded in
  // scratch/nes/RESUME.md.
  const codec::akao::Sequence* toEncode = layoutTarget != nullptr ? layoutTarget : &edited;
  auto encoded = layoutTarget == nullptr
                     ? codec::akao::encodePreservingSource(edited, overlay, &encodeReport)
                     : codec::akao::encode(*layoutTarget, &encodeReport);
  if (!encoded.ok()) return Result<ExportReport>{ExportReport{}, encoded.error};

  if (encoded.value.size() != toEncode->length) {
    return Result<ExportReport>{
        ExportReport{},
        Error{Code::CorruptHeader, "exportSong: the encoder produced " +
                                       std::to_string(encoded.value.size()) +
                                       " bytes, not the sequence length " +
                                       std::to_string(toEncode->length)}};
  }

  // WHICH PROGRAM IS THE WRITE TARGET, AND THE OVERFLOW THIS USED TO CAUSE (measured 2026-10-18).
  //
  // The copy that used to sit here wrote the encoded sequence into the SOURCE program unconditionally. That
  // is right when the source program is what gets written, but for an IMPORTED song the source is the FF7
  // HOST container (`FF7PSF/101 The Prelude.minipsf`): its overlay is a 0x8000-byte PS-X EXE text, so there
  // are exactly 0x8000 bytes at `sequenceInExe = 0x800` - and a converted FF8/FF9 sequence is routinely
  // 40-66 KB. Measured with MSVC AddressSanitizer on the committed build: `heap-buffer-overflow ... WRITE of
  // size 65353` at this line for FF8 `407 The Legendary Beast`, 55915 for FF8 `214 Premonition`, 44298 for
  // FF8 `409 The Extreme` and 40575 for FF9 `205 Hunter's Chance`. In the Release build that 8-30 KB heap
  // overwrite is what crashed the shell process while exporting those documents (nondeterministically:
  // 0xC0000374 / 0xC0000005 / 0xC0000409); a sequence between 0x8000 and 0x10000 bytes overran the same
  // buffer silently (e.g. 131/402/317, which is why they did not crash - their output files were correct
  // anyway, because the container is rebuilt from the flattened image).
  //
  // THE FILE IS NOT BUILT FROM THIS PROGRAM when a flattened image is available: the container is rebuilt
  // below from `flat.value.image` with the encoded sequence written at `sequenceInImage`, and the
  // self-contained result throws the patched source program away. So the copy is only performed when it
  // actually fits; when it does not and there is an image to rebuild from, it is skipped (the sequence is
  // still written to the image below); when it does not fit AND nothing else can carry the sequence, this is
  // a structured error rather than a heap overwrite.
  // A REWRITE FORCES THE SELF-CONTAINED CONTAINER. The only rewrite this build has is the replaced
  // sample bank, and a bank lives inside the merged program: an overlay that still names its `.psflib`
  // would have the library's own bank put back over it, which is the defect this exists to fix. So the
  // rewrite and the self-contained container are one request, not two.
  // A PORTABLE FILE IS THE DEFAULT FOR BOTH NAMES. The user's report — *"PSF exportation for these FF123 songs
  // don't seem to be working when I export to PSF and play in the psf spu app"* — is the OVERLAY case, and the
  // reference player names it exactly: `library not found: ...\Final Fantasy 7.psflib / psf_start failed`. A
  // mapped NES export is ~800 bytes that correctly names its library, so it plays only when the `.psflib` sits
  // beside it, while a replaced one was already self-contained (354 KB) and played anywhere. Two names, two
  // behaviours, one user expectation: the file should play. So `.minipsf` now asks for the same self-contained
  // container as `.psf` whenever the source has a library to inline, and the rename note below explains what was
  // written. The cost is size — ~500 KB instead of 1 KB — which is the right trade for a file the user carries.
  const bool wantSelfContained = static_cast<bool>(rewriteImage) || outPath.extension() == ".psf" ||
                                 outPath.extension() == ".minipsf";
  if (wantSelfContained && chain.value.size() < 2 && rewriteImage) {
    return Result<ExportReport>{
        ExportReport{},
        Error{Code::Io,
              "exportSong: replacing the sample bank needs a host whose bank lives in a `_lib` "
              "library; this source is already self-contained"}};
  }
  const bool rebuildsFromImage = wantSelfContained && chain.value.size() > 1;
  const bool fitsSourceProgram =
      haveExeOffset && sequenceInExe <= song.exe.size() &&
      encoded.value.size() <= song.exe.size() - sequenceInExe;
  // THE HOST'S OWN SONG ID TRAVELS WITH THE PATCH. The AKAO header's u16 at +4 is the song id the
  // FF7 driver loads its per-song config by (voice/channel setup for the song slot the host's boot
  // state plays), and the encoder writes the MODEL's id — 0 or 1 for an imported image-less model.
  // MEASURED 2026-11-06 with the real PSF player: the same exported bytes with id=1 sat silent
  // (245 register writes, zero key-ons) while the identical file with the host's own id=96 played;
  // reverb type and timestamp were bisected exonerated. So before the copy, read the host
  // sequence's id bytes out of the container (they are being overwritten — this is the last look),
  // and stamp them over the encoded header at both write sites below.
  std::uint8_t hostIdLo = 0;
  std::uint8_t hostIdHi = 0;
  bool haveHostId = false;
  if (haveExeOffset && sequenceInExe + 6 <= song.exe.size() && song.exe[sequenceInExe] == 'A' &&
      song.exe[sequenceInExe + 1] == 'K' && song.exe[sequenceInExe + 2] == 'A' &&
      song.exe[sequenceInExe + 3] == 'O') {
    hostIdLo = song.exe[sequenceInExe + 4];
    hostIdHi = song.exe[sequenceInExe + 5];
    haveHostId = true;
  }
  const auto stampHostId = [&encoded, hostIdLo, hostIdHi, haveHostId]() {
    if (haveHostId && encoded.value.size() >= 6) {
      encoded.value[4] = hostIdLo;
      encoded.value[5] = hostIdHi;
    }
  };
  if (fitsSourceProgram) {
    stampHostId();
    std::copy(encoded.value.begin(), encoded.value.end(),
              song.exe.begin() + static_cast<std::ptrdiff_t>(sequenceInExe));
  } else if (!rebuildsFromImage) {
    return Result<ExportReport>{
        ExportReport{},
        Error{Code::CorruptHeader,
              "exportSong: the encoded sequence is " + std::to_string(encoded.value.size()) +
                  " byte(s) and only " +
                  std::to_string(song.exe.size() > sequenceInExe ? song.exe.size() - sequenceInExe : 0) +
                  " fit the source program's overlay at 0x" + std::to_string(sequenceInExe) +
                  "; there is no flattened image to rebuild the container from"}};
  }

  // The program changed, so it must be recompressed and the CRC recomputed. Tags, reserved bytes
  // and the version are carried through untouched.
  psf::WriteOptions options;
  options.preserveOriginalProgram = false;

  psf::Psf toWrite = song;
  if (wantSelfContained && chain.value.size() > 1) {
    auto flat = psf::flatten(chain.value);
    // WHERE THE SEQUENCE SITS IN THE FLATTENED IMAGE. It is NOT `sequenceInExe - 0x800`: that offset is
    // relative to the SONG's own program, and the flattened image also carries the LIBRARY below it.
    // For the FF7 pair the library's text starts at 0x80010000 and the song's at 0x801D0000, so the
    // sequence belongs 0x1C0000 bytes into the image. Writing it at 0 punched the driver's own code out
    // with note data, and the result was measurable: the exported file's driver never found a sequence
    // (the oracle reported `driver=0`, no LSAX, no key-ons) while every byte of it looked plausible.
    const bool haveOffset = flat.ok() && edited.vma >= flat.value.loadVma;
    const std::size_t sequenceInImage =
        haveOffset ? static_cast<std::size_t>(edited.vma - flat.value.loadVma) : 0;
    const bool fits = haveOffset && flat.value.image.size() >= sequenceInImage + encoded.value.size();
    if (!fits && rewriteImage) {
      return Result<ExportReport>{
          ExportReport{},
          Error{Code::CorruptHeader,
                "exportSong: the flattened image is too small to hold the edited sequence, so the bank "
                "rewrite cannot be applied"}};
    }
    if (fits) {
      stampHostId();
      std::copy(encoded.value.begin(), encoded.value.end(),
                flat.value.image.begin() + static_cast<std::ptrdiff_t>(sequenceInImage));
      if (rewriteImage) {
        std::string rewriteError;
        if (!rewriteImage(flat.value.image, &rewriteError)) {
          return Result<ExportReport>{
              ExportReport{},
              Error{Code::Io, rewriteError.empty() ? "exportSong: the image rewrite failed"
                                                   : rewriteError}};
        }
      }
      auto made = psf::makeSelfContained(song, chain.value.front(), flat.value, flat.value.image);
      if (made.ok()) {
        toWrite = std::move(made.value);
      } else if (rewriteImage) {
        return Result<ExportReport>{ExportReport{}, made.error};
      }
    } else if (!fitsSourceProgram) {
      // Neither carrier can hold the sequence: the flattened image is too small AND the source program's
      // overlay was already skipped above because the sequence does not fit it either. Fail loudly rather
      // than writing a container whose sequence is the host's old one.
      return Result<ExportReport>{
          ExportReport{},
          Error{Code::CorruptHeader,
                "exportSong: neither the flattened image nor the source program can hold the " +
                    std::to_string(encoded.value.size()) + "-byte encoded sequence"}};
    }
  }

  // THE CALLER'S TAGS, APPLIED TO WHATEVER CONTAINER IS ABOUT TO BE WRITTEN.
  //
  // IT HAS TO BE HERE, NOT WHERE `toWrite` IS FIRST SET, and that cost one measured round trip: the
  // self-contained branch below REBUILDS the container from the source (`psf::makeSelfContained(song, ...)`),
  // so an override applied to the earlier `toWrite` was simply thrown away and the export kept the host's
  // tags -- "The Prelude", 4:19, fade 9 -- exactly as if nothing had been passed. Applying it at the
  // serialisation point is the only place every path shares.
  //
  // `set` replaces an existing key and appends a missing one, so this both corrects an inherited tag and adds
  // one the source lacks. Empty leaves the source's own tags alone, which is what an ordinary FF7 edit wants;
  // see the header for why an IMPORT must not.
  for (const auto& [name, value] : tagOverrides) {
    toWrite.tags.set(name, value);
  }
  if (!tagOverrides.empty()) {
    // `serialize` copies `tagSection` verbatim and never looks at `tags`, so the section has to be rebuilt or
    // the file keeps the source's text however many tags were set above. See `psf::rebuildTagSection`.
    psf::rebuildTagSection(toWrite);
  }

  auto bytes = psf::serialize(toWrite, options);
  if (!bytes.ok()) return Result<ExportReport>{ExportReport{}, bytes.error};

  // A SELF-CONTAINED FILE MUST NOT BE CALLED `.minipsf`. A miniPSF is, by the format's own convention, a file
  // that REQUIRES a `_lib` companion. This container has NONE — that is what `wantSelfContained` above is for:
  // the bank lives inside the program so a library cannot put its own bank back over the rewritten one — and so
  // a player that honours the convention goes looking for a library that will never come. That is the user's
  // report in their words: *"PSF exportation for these FF123 songs don't seem to be working when I export to PSF
  // and play in the psf spu app."* Measured on the exported file's tags: a stock FF7 file carries
  // `_lib=Final Fantasy 7.psflib`, this export carries none, and the file was named `.minipsf`.
  //
  // FORCING THE SUFFIX IS THE HONEST FIX. The container is what it is; the name has to say so, rather than the
  // writer quietly producing a library-dependent name for a library-free file. The rename is reported, not
  // silent, because the file does not land where the user typed.
  std::filesystem::path writePath = outPath;
  std::string renameNote;
  if (wantSelfContained && writePath.extension() == ".minipsf") {
    const std::filesystem::path original = writePath;
    writePath.replace_extension(".psf");
    renameNote = "the sample bank was rewritten, so this file is SELF-CONTAINED (no `_lib`): it was written as " +
                 akseq::base::pathText(writePath.filename()) + " rather than " + akseq::base::pathText(original.filename()) +
                 ", because a .minipsf name promises a library this container does not have";
  }

  std::ofstream out(writePath, std::ios::binary);
  if (!out) {
    return Result<ExportReport>{ExportReport{},
                                Error{Code::Io, "cannot write " + akseq::base::pathText(writePath)}};
  }
  out.write(reinterpret_cast<const char*>(bytes.value.data()),
            static_cast<std::streamsize>(bytes.value.size()));
  if (!out.good()) {
    return Result<ExportReport>{ExportReport{},
                                Error{Code::Io, "write failed for " + akseq::base::pathText(writePath)}};
  }

  ExportReport report;
  report.path = writePath;
  report.bytesWritten = bytes.value.size();
  report.sequenceBytes = encoded.value.size();
  report.eventBytesFromModel = encodeReport.eventBytes;
  report.preservedFromSource = encodeReport.preservedBytes;
  report.eventCoveragePercent = encodeReport.eventCoveragePercent();
  report.sequenceOffsetInOverlay = sequenceInExe;
  // THE LAYOUT'S OWN NOTES ARE CARRIED OUT, NOT DROPPED. A layout that could not express a track's timing
  // says so in `Sequence::diagnostics`; losing them here is what let an export with no timing bytes at all
  // look successful, which is how the FF3 decay stayed broken behind a green test suite.
  if (toEncode != nullptr) report.layoutNotes = toEncode->diagnostics;
  if (!renameNote.empty()) report.layoutNotes.push_back(renameNote);
  return Result<ExportReport>{report, Error{}};
}

bool findTimeSignature(const Sequence& seq, int* ticksPerBeat, int* numerator, int* denominator) {
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xFD) continue;
      const int perBeat = static_cast<int>(e.raw[0]);
      const int beats = static_cast<int>(e.raw[1]);
      if (perBeat == 0 || beats == 0) continue;
      const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
      if (ticksPerBeat != nullptr) *ticksPerBeat = perBeat;
      if (numerator != nullptr) *numerator = beats;
      if (denominator != nullptr) *denominator = (ppqn * 4) / perBeat;
      return true;
    }
  }
  return false;
}

std::span<const std::pair<int, int>> knownMeters() noexcept {
  // Measured over the 90 FF7 fixtures with `psfinfo --histogram`: 14 distinct meters, 4/4 dominant.
  // Offering these rather than arbitrary numbers means a chooser cannot propose a meter the format
  // cannot express.
  static constexpr std::pair<int, int> kMeters[] = {
      {4, 4}, {3, 4}, {2, 4}, {1, 4}, {5, 4}, {6, 4},  {7, 4},
      {8, 4}, {6, 8}, {5, 8}, {3, 8}, {7, 8}, {9, 8}, {10, 8},
  };
  return kMeters;
}

Result<MeterChange> setTimeSignature(Sequence& seq, int numerator, int denominator) {
  if (numerator <= 0 || numerator > 255 || denominator <= 0) {
    return Result<MeterChange>{MeterChange{},
                               Error{Code::UnsupportedValue, "setTimeSignature: bad meter"}};
  }
  const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
  const int whole = ppqn * 4;
  if (whole % denominator != 0) {
    return Result<MeterChange>{
        MeterChange{},
        Error{Code::UnsupportedValue,
              "setTimeSignature: " + std::to_string(numerator) + "/" + std::to_string(denominator) +
                  " is not expressible; ticksPerBeat would be " + std::to_string(whole) + "/" +
                  std::to_string(denominator) + ", which is not a whole number"}};
  }
  const int ticksPerBeat = whole / denominator;
  if (ticksPerBeat <= 0 || ticksPerBeat > 255) {
    return Result<MeterChange>{
        MeterChange{}, Error{Code::UnsupportedValue,
                             "setTimeSignature: ticksPerBeat " + std::to_string(ticksPerBeat) +
                                 " does not fit in the operand byte"}};
  }

  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    auto& events = seq.tracks[t].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      Event& e = events[i];
      if (e.opcode != 0xFD) continue;
      const int beforePerBeat = static_cast<int>(e.raw[0]);
      const int beforeBeats = static_cast<int>(e.raw[1]);

      MeterChange change;
      change.track = t;
      change.eventIndex = i;
      change.offset = e.offset;
      change.ticksPerBeatBefore = beforePerBeat;
      change.ticksPerBeatAfter = ticksPerBeat;
      change.numeratorBefore = beforeBeats;
      change.numeratorAfter = numerator;
      change.denominatorBefore = beforePerBeat > 0 ? whole / beforePerBeat : 0;
      change.denominatorAfter = denominator;

      // The two operand bytes ARE the edit. `operand` mirrors them as a little-endian 16-bit value,
      // so it is updated too: leaving it stale would make the model disagree with its own bytes, and
      // the encoder writes `raw`.
      e.raw[0] = static_cast<std::uint8_t>(ticksPerBeat);
      e.raw[1] = static_cast<std::uint8_t>(numerator);
      e.operand = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      return Result<MeterChange>{change, Error{}};
    }
  }
  return Result<MeterChange>{
      MeterChange{},
      Error{Code::UnsupportedValue,
            "setTimeSignature: the sequence declares no 0xFD TimeSignature event, so there is no byte "
            "to change and adding one would change its length"}};
}

// ---------------------------------------------------------------------------
// Note insertion and deletion (the length-changing edits)
// ---------------------------------------------------------------------------
namespace {

// Which delta-table index produces exactly `ticks`, or -1. The table has no duplicates, so this is
// unambiguous; it is the inverse of the byte encoding `op = pitchClass * 11 + index`.
int durationIndexOf(int ticks) {
  const auto table = codec::akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
  }
  return -1;
}

// Is `ticks` expressible as a note byte at all?
bool expressible(int ticks) { return durationIndexOf(ticks) >= 0; }

// The octave in force immediately before `index`, from the last 0xA5/0xA6/0xA7. A note byte stores
// only its pitch class within an octave, so this is what turns an absolute key into a byte.
int octaveAt(const Track& track, std::size_t index) {
  int octave = 0;
  for (std::size_t i = 0; i < index && i < track.events.size(); ++i) {
    const Event& e = track.events[i];
    if (e.opcode == 0xA5) {
      octave = e.operand & 0x0F;
    } else if (e.opcode == 0xA6) {
      octave = (octave + 1) & 0x0F;
    } else if (e.opcode == 0xA7) {
      octave = (octave - 1) & 0x0F;
    }
  }
  return octave;
}

// The sounding length that goes with a given tick advance, inferred from how the event being
// replaced already relates the two. The decoder gives `duration = delta - 2` unless the track is
// slurred or legato, so reading the relation back off the existing event preserves the track's own
// convention rather than imposing one.
int soundingLengthFor(int deltaTime, int previousDeltaTime, int previousDuration) {
  if (previousDuration >= previousDeltaTime) return deltaTime;  // slurred: duration == delta
  return std::max(deltaTime - 2, 0);
}

// Move every offset at or after `at` by `delta`, across ALL tracks - not just the edited one, because
// the tracks share one sequence image and a later track's data sits after this one's.
//
// Branch destinations move too. A branch is an offset into the same image, so leaving it behind would
// silently retarget a jump at whatever byte slid into its place.
bool shiftFrom(Sequence& seq, std::uint32_t at, int delta) {
  // THE SIZE CHECK COMES FIRST, AND THAT ORDER IS THE FIX FOR CORE-03.
  //
  // This used to move every track, event and branch offset and only then test the 16-bit size field.
  // At ~64 KB a control insert whose span crossed 0xFFFF returned false AFTER the model had already
  // been shifted, so the caller reported "edit failed" while the in-memory sequence disagreed with
  // its own bytes. A requested shift that cannot be represented must leave the model untouched.
  const std::int64_t newSize = static_cast<std::int64_t>(seq.size) + delta;
  if (newSize < 0 || newSize > 0xFFFF) return false;

  // PC-RELATIVE OPERANDS AND DRUM-KIT TARGETS MUST MOVE WITH THE STREAM.
  // 0xEE/0xEF/0xF0/0xF1 carry a signed 16-bit displacement from the END of the instruction
  // (`offset + 1 + operandBytes`); 0xEC DrumOn computes its kit target as `offset + 3 + raw[0..1]` and is
  // not a Jump/Loop event, so the `e.target` shift alone does not update the bytes the Player and the hub
  // actually read. Capture each event's resolved target BEFORE any offset moves, then recompute the
  // displacement from the new address and the new target after the shift.
  struct PcRelative {
    Event* event = nullptr;
    std::uint32_t oldTarget = 0;
    bool branch = false;
  };
  std::vector<PcRelative> pcRelatives;
  for (Track& track : seq.tracks) {
    for (Event& e : track.events) {
      if (e.opcode == 0xEC) {
        const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
        const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
        pcRelatives.push_back(PcRelative{&e, target >= 0 ? static_cast<std::uint32_t>(target) : 0u,
                                         false});
      } else if (e.opcode == 0xEE || e.opcode == 0xEF || e.opcode == 0xF0 || e.opcode == 0xF1) {
        pcRelatives.push_back(PcRelative{&e, e.target, true});
      }
    }
  }

  for (auto& track : seq.tracks) {
    if (track.offset >= at) {
      track.offset = static_cast<std::uint32_t>(static_cast<std::int32_t>(track.offset) + delta);
    }
    // CORE-04: the loop pair is stored as BYTE OFFSETS (akao_seq.h:140-144), and the Player resolves
    // the loop start by taking the first event whose offset is >= loopPoint (player.cpp:508-514).
    // Leaving these behind after a length-changing edit made playback wrap at the event BEFORE the
    // real loop start. Zero means "no loop"/"no end", so it is left alone.
    if (track.loopPoint >= at && track.loopPoint > 0) {
      track.loopPoint = static_cast<std::uint32_t>(static_cast<std::int32_t>(track.loopPoint) + delta);
    }
    if (track.loopEnd >= at && track.loopEnd > 0) {
      track.loopEnd = static_cast<std::uint32_t>(static_cast<std::int32_t>(track.loopEnd) + delta);
    }
    for (auto& e : track.events) {
      if (e.offset >= at) {
        e.offset = static_cast<std::uint32_t>(static_cast<std::int32_t>(e.offset) + delta);
      }
      if (e.target >= at && e.target > 0) {
        e.target = static_cast<std::uint32_t>(static_cast<std::int32_t>(e.target) + delta);
      }
    }
  }
  // A kit table lives in the sequence overlay too, so its target follows the same insertion/deletion.
  for (Sequence::DrumKit& kit : seq.drumKits) {
    if (kit.target >= at && kit.target > 0) {
      kit.target = static_cast<std::uint32_t>(static_cast<std::int32_t>(kit.target) + delta);
    }
  }
  const auto refreshOperandFields = [](Event& e) {
    if (e.operandBytes == 0) {
      e.operand = 0;
      e.signedOperand = 0;
    } else if (e.operandBytes == 1) {
      e.operand = e.raw[0];
      e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
    } else if (e.operandBytes == 2) {
      const auto value = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      e.operand = value;
      e.signedOperand = static_cast<std::int16_t>(value);
    } else {
      e.operand = e.raw[0];
      e.signedOperand = static_cast<std::int16_t>(e.raw[1] | (e.raw[2] << 8));
    }
  };
  for (const PcRelative& item : pcRelatives) {
    Event& e = *item.event;
    const std::uint32_t newTarget =
        item.branch ? e.target
                    : (item.oldTarget >= at
                           ? static_cast<std::uint32_t>(static_cast<std::int32_t>(item.oldTarget) + delta)
                           : item.oldTarget);
    if (e.opcode == 0xEC && e.target > 0) e.target = newTarget;
    const int width = 1 + static_cast<int>(e.operandBytes);
    const std::int64_t rel =
        static_cast<std::int64_t>(newTarget) - (static_cast<std::int64_t>(e.offset) + width);
    const std::uint16_t encoded = static_cast<std::uint16_t>(static_cast<std::int16_t>(rel));
    const std::size_t relIndex = e.operandBytes >= 2 ? e.operandBytes - 2 : 0;
    e.raw[relIndex] = static_cast<std::uint8_t>(encoded & 0xFF);
    e.raw[relIndex + 1] = static_cast<std::uint8_t>((encoded >> 8) & 0xFF);
    refreshOperandFields(e);
  }
  seq.size = static_cast<std::uint16_t>(newSize);
  seq.length = static_cast<std::uint32_t>(newSize) + 0x10u;
  return true;
}

bool isTimedEvent(const Event& e) {
  return e.category == Category::Note || e.category == Category::Tie || e.category == Category::Rest;
}

}  // namespace

Result<NoteEdit> insertNote(Sequence& seq, std::size_t track, std::size_t eventIndex, int key,
                            std::vector<Shift>* shifts) {
  // A SOURCE-BYTE DOCUMENT: insert a model note after the selected event, giving it that event's written span
  // and growing the timeline (the rule `insertSourceNote` documents and the same one the shell's own insert
  // gesture uses). A source model has no delta table to subdivide, so "take time from the predecessor" does
  // not apply.
  if (!isAkaoDocument(seq)) {
    if (track >= seq.tracks.size()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::TrackOutOfRange, "insertNote: no such track"}};
    }
    auto& trackEvents = seq.tracks[track].events;
    if (trackEvents.empty()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue, "insertNote: the track is empty"}};
    }
    const std::size_t anchor = std::min(eventIndex, trackEvents.size() - 1);
    const Event& reference = trackEvents[anchor];
    const std::int32_t span = std::max<std::int32_t>(1, reference.deltaTime);
    SourceNoteResult inserted =
        insertSourceNote(seq, track, anchor, key, reference.tick + span, span);
    if (!inserted.ok()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue, inserted.detail}};
    }
    NoteEdit edit;
    edit.track = track;
    edit.eventIndex = inserted.eventIndex;
    edit.offset = inserted.eventIndex < seq.tracks[track].events.size()
                      ? seq.tracks[track].events[inserted.eventIndex].offset
                      : 0;
    edit.delta = 0;
    edit.predecessorTicksBefore = span;
    edit.predecessorTicksAfter = span;
    edit.insertedTicks = span;
    edit.key = key;
    (void)shifts;  // no bytes move in a tick-authoritative model
    return Result<NoteEdit>{edit, Error{}};
  }
  // MODEL-ONLY AKAO: subdivide the predecessor's tick span without a delta table, without 0xA5 octave state
  // and without `shiftFrom` / the 16-bit byte-size header. Offsets are per-track identities, so the new
  // event gets a fresh one and nothing else's changes.
  if (isModelOnlyAkao(seq)) {
    if (track >= seq.tracks.size()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::TrackOutOfRange, "insertNote: no such track"}};
    }
    auto& trackEvents = seq.tracks[track].events;
    if (eventIndex == 0 || eventIndex >= trackEvents.size()) {
      return Result<NoteEdit>{
          NoteEdit{}, Error{Code::UnsupportedValue,
                            "insertNote: need an event before index " + std::to_string(eventIndex) +
                                " to take the time from"}};
    }
    Event& prev = trackEvents[eventIndex - 1];
    if (!isTimedEvent(prev)) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue,
                                                "insertNote: the preceding event is not a note, tie or rest"}};
    }
    const std::int32_t total = prev.deltaTime > 0 ? prev.deltaTime : prev.duration;
    if (total < 2) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue,
                                                "insertNote: the preceding event has no time to split"}};
    }
    if (key < 0 || key > 127) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue,
                                                "insertNote: key is outside 0..127"}};
    }
    const std::int32_t kept = total / 2;
    const std::int32_t chosen = total - kept;
    const auto table = deltaTimeTable();
    int durationIndex = 0;
    int bestError = 1 << 30;
    for (std::size_t i = 0; i < table.size(); ++i) {
      const int error = std::abs(static_cast<int>(table[i]) - chosen);
      if (error < bestError) {
        bestError = error;
        durationIndex = static_cast<int>(i);
      }
    }
    const std::uint32_t previousSpan = static_cast<std::uint32_t>(total);
    prev.deltaTime = kept;
    if (prev.category != Category::Rest) {
      prev.duration = prev.duration > 0 ? std::max<std::int32_t>(1, std::min(prev.duration, kept))
                                        : kept;
    }
    Event inserted;
    inserted.offset = nextSyntheticEventOffset(seq.tracks[track]);
    inserted.opcode = static_cast<std::uint8_t>((key % 12) * 11 + durationIndex);
    inserted.operandBytes = 0;
    inserted.category = Category::Note;
    inserted.mnemonic = "Note";
    inserted.tick = prev.tick + kept;
    inserted.deltaTime = chosen;
    inserted.duration = chosen;
    inserted.key = key;
    for (Event& other : trackEvents) {
      if ((other.category == Category::Loop || other.category == Category::Jump) &&
          other.target >= eventIndex) {
        other.target += 1;
      }
    }
    trackEvents.insert(trackEvents.begin() + static_cast<std::ptrdiff_t>(eventIndex), inserted);
    NoteEdit edit;
    edit.track = track;
    edit.eventIndex = eventIndex;
    edit.offset = inserted.offset;
    edit.delta = 0;
    edit.predecessorTicksBefore = static_cast<int>(previousSpan);
    edit.predecessorTicksAfter = kept;
    edit.insertedTicks = chosen;
    edit.key = key;
    (void)shifts;
    return Result<NoteEdit>{edit, Error{}};
  }
  if (track >= seq.tracks.size()) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::TrackOutOfRange, "insertNote: no such track"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex == 0 || eventIndex >= events.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue,
                          "insertNote: need an event before index " + std::to_string(eventIndex) +
                              " to take the time from (a note is inserted by subdividing its "
                              "predecessor, so that nothing after it moves)"}};
  }

  Event& prev = events[eventIndex - 1];
  if (!isTimedEvent(prev)) {
    return Result<NoteEdit>{NoteEdit{},
                            Error{Code::UnsupportedValue,
                                  "insertNote: the preceding event is not a note, tie or rest, so "
                                  "there is no time to subdivide"}};
  }
  if (prev.deltaTime <= 0) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue,
                                              "insertNote: the preceding event advances 0 ticks"}};
  }

  const int octave = octaveAt(seq.tracks[track], eventIndex);
  const int pitchClass = key - octave * 12;
  if (pitchClass < 0 || pitchClass > 11) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue,
                          "insertNote: key " + std::to_string(key) +
                              " is outside octave " + std::to_string(octave) +
                              " (the note byte stores a pitch class within an octave, and changing "
                              "the octave would retime every later note in the track)"}};
  }

  // Pick the split whose inserted half is closest to half the original time, so a new note lands in
  // the middle of what it took. Deterministic, and it prefers the musically obvious answer.
  const int total = prev.deltaTime;
  int chosen = -1;
  for (int candidate = 1; candidate < total; ++candidate) {
    if (!expressible(candidate) || !expressible(total - candidate)) continue;
    if (chosen < 0 || std::abs(candidate * 2 - total) < std::abs(chosen * 2 - total)) {
      chosen = candidate;
    }
  }
  if (chosen < 0) {
    return Result<NoteEdit>{
        NoteEdit{},
        Error{Code::UnsupportedValue,
              "insertNote: " + std::to_string(total) +
                  " ticks cannot be split into two durations the format can express (the table is "
                  "192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4); rounding would silently retime the "
                  "track"}};
  }

  const int kept = total - chosen;

  if (static_cast<std::uint32_t>(seq.size) >= 0xFFFFu) {
    return Result<NoteEdit>{
        NoteEdit{},
        Error{Code::EventLimit,
              "insertNote: the sequence is already " + std::to_string(seq.size) +
                  " bytes, and its size field is 16 bits, so it cannot grow by one more"}};
  }
  const int prevClass = prev.opcode / 11;
  const int prevIndex = durationIndexOf(kept);
  const int newIndex = durationIndexOf(chosen);
  if (prevIndex < 0 || newIndex < 0) {
    return Result<NoteEdit>{NoteEdit{},
                            Error{Code::UnsupportedValue, "insertNote: internal split mismatch"}};
  }

  NoteEdit edit;
  edit.track = track;
  edit.eventIndex = eventIndex;
  edit.offset = prev.offset + 1;  // a timed event is one byte, so directly after its predecessor
  edit.delta = 1;
  edit.predecessorTicksBefore = total;
  edit.predecessorTicksAfter = kept;
  edit.insertedTicks = chosen;
  edit.key = key;

  const std::uint32_t at = edit.offset;

  Event inserted;
  inserted.offset = at;
  inserted.opcode = static_cast<std::uint8_t>(pitchClass * 11 + newIndex);
  inserted.operandBytes = 0;
  inserted.category = Category::Note;
  inserted.mnemonic = "Note";
  inserted.deltaTime = chosen;
  inserted.duration = soundingLengthFor(chosen, chosen, chosen);
  inserted.key = key;
  inserted.tick = prev.tick + kept;

  // Mutate only after everything that can fail has been decided.
  const int prevDuration = prev.duration;
  prev.opcode = static_cast<std::uint8_t>(prevClass * 11 + prevIndex);
  prev.deltaTime = kept;
  prev.duration = soundingLengthFor(kept, total, prevDuration);

  // Move the existing bytes FIRST, then place the new event in the gap that opens.
  //
  // Doing it the other way round - insert, then shift everything at or after the insertion point -
  // moves the new event as well, so it lands on top of the byte it was supposed to push aside. The
  // encoder reported that as "event overlap at 0x4B: event #13 wrote 0x4E and event #14 writes 0x8F",
  // which is the correct diagnosis of a real modelling error: two events claiming one byte.
  if (!shiftFrom(seq, at, +1)) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::CorruptHeader, "insertNote: size underflow"}};
  }
  events.insert(events.begin() + static_cast<std::ptrdiff_t>(eventIndex), inserted);
  if (shifts != nullptr) shifts->push_back(Shift{at, +1});
  return Result<NoteEdit>{edit, Error{}};
}

Result<NoteEdit> deleteNote(Sequence& seq, std::size_t track, std::size_t eventIndex,
                            std::vector<Shift>* shifts) {
  // A SOURCE-BYTE DOCUMENT: the note and its ties are removed and their time becomes a silent gap, so no other
  // note moves (the same contract `deleteSourceNote` documents).
  if (!isAkaoDocument(seq)) {
    if (track >= seq.tracks.size()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::TrackOutOfRange, "deleteNote: no such track"}};
    }
    auto& trackEvents = seq.tracks[track].events;
    if (eventIndex >= trackEvents.size()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue, "deleteNote: no such event"}};
    }
    const std::uint32_t at = trackEvents[eventIndex].offset;
    const int width = 1 + trackEvents[eventIndex].operandBytes;
    SourceNoteResult removed = deleteSourceNote(seq, track, eventIndex);
    if (!removed.ok()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue, removed.detail}};
    }
    NoteEdit edit;
    edit.track = track;
    edit.eventIndex = removed.eventIndex;
    edit.offset = at;
    edit.delta = -1;
    edit.predecessorTicksBefore = width;
    edit.predecessorTicksAfter = 0;
    (void)shifts;
    return Result<NoteEdit>{edit, Error{}};
  }
  // MODEL-ONLY AKAO: removing a note leaves a silent gap; nothing shifts in time, no byte offset moves and
  // no size/length field changes (the model has no byte image).
  if (isModelOnlyAkao(seq)) {
    if (track >= seq.tracks.size()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::TrackOutOfRange, "deleteNote: no such track"}};
    }
    auto& trackEvents = seq.tracks[track].events;
    if (eventIndex >= trackEvents.size()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue, "deleteNote: no such event"}};
    }
    if (!isTimedEvent(trackEvents[eventIndex])) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue,
                                                "deleteNote: only a note, tie or rest can be removed"}};
    }
    const std::uint32_t at = trackEvents[eventIndex].offset;
    std::size_t last = eventIndex;
    while (last + 1 < trackEvents.size() && trackEvents[last + 1].category == Category::Tie) ++last;
    trackEvents.erase(trackEvents.begin() + static_cast<std::ptrdiff_t>(eventIndex),
                      trackEvents.begin() + static_cast<std::ptrdiff_t>(last) + 1);
    for (Event& other : trackEvents) {
      if (other.category != Category::Loop && other.category != Category::Jump) continue;
      if (other.target > last) {
        other.target -= static_cast<std::uint32_t>(last - eventIndex + 1);
      } else if (other.target >= eventIndex) {
        other.target = static_cast<std::uint32_t>(eventIndex);
      }
    }
    NoteEdit edit;
    edit.track = track;
    edit.eventIndex = eventIndex < trackEvents.size() ? eventIndex : 0;
    edit.offset = at;
    edit.delta = 0;
    (void)shifts;
    return Result<NoteEdit>{edit, Error{}};
  }
  if (track >= seq.tracks.size()) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::TrackOutOfRange, "deleteNote: no such track"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex == 0 || eventIndex >= events.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue,
                          "deleteNote: need an event before index " + std::to_string(eventIndex) +
                              " to absorb the time (removing a note gives its time to its "
                              "predecessor, so that nothing after it moves)"}};
  }

  const Event& victim = events[eventIndex];
  Event& prev = events[eventIndex - 1];
  if (!isTimedEvent(victim)) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue,
                                              "deleteNote: only a note, tie or rest can be removed"}};
  }
  if (!isTimedEvent(prev)) {
    return Result<NoteEdit>{NoteEdit{},
                            Error{Code::UnsupportedValue,
                                  "deleteNote: the preceding event is not a note, tie or rest, so "
                                  "it cannot absorb the time"}};
  }

  const int merged = prev.deltaTime + victim.deltaTime;
  if (!expressible(merged)) {
    return Result<NoteEdit>{
        NoteEdit{},
        Error{Code::UnsupportedValue,
              "deleteNote: merging " + std::to_string(prev.deltaTime) + " and " +
                  std::to_string(victim.deltaTime) + " ticks gives " + std::to_string(merged) +
                  ", which the format cannot express; rounding would silently retime the track"}};
  }

  // A branch that targets the byte being removed would be left pointing at whatever slid into its
  // place. Refuse rather than retarget someone's jump.
  for (const auto& other : seq.tracks) {
    for (const auto& e : other.events) {
      if (e.target == victim.offset && e.target > 0) {
        return Result<NoteEdit>{
            NoteEdit{}, Error{Code::UnsupportedValue,
                              "deleteNote: an event branches to the byte being removed (0x" +
                                  std::to_string(victim.offset) + "), so removing it would retarget "
                                  "that branch"}};
      }
    }
  }

  NoteEdit edit;
  edit.track = track;
  edit.eventIndex = eventIndex;
  edit.offset = victim.offset;
  edit.delta = -1;
  edit.predecessorTicksBefore = prev.deltaTime;
  edit.predecessorTicksAfter = merged;
  edit.insertedTicks = victim.deltaTime;
  edit.key = victim.key;

  const int prevClass = prev.opcode / 11;
  const int mergedIndex = durationIndexOf(merged);
  prev.opcode = static_cast<std::uint8_t>(prevClass * 11 + mergedIndex);
  prev.deltaTime = merged;
  prev.duration = soundingLengthFor(merged, edit.predecessorTicksBefore, prev.duration);

  events.erase(events.begin() + static_cast<std::ptrdiff_t>(eventIndex));
  if (!shiftFrom(seq, edit.offset, -1)) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::CorruptHeader, "deleteNote: size underflow"}};
  }
  if (shifts != nullptr) shifts->push_back(Shift{edit.offset, -1});
  return Result<NoteEdit>{edit, Error{}};
}

std::uint16_t periodForBpm(double bpm, int ppqn) noexcept {
  if (bpm <= 0.0 || ppqn <= 0) return 0;
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  const double period = 65536.0 * static_cast<double>(ppqn) * (kFreqV1 / kClockPer8) * bpm / 60.0;
  if (period < 1.0) return 1;
  if (period > 65535.0) return 65535;
  return static_cast<std::uint16_t>(period + 0.5);
}

double bpmForPeriod(std::uint16_t period, int ppqn) noexcept {
  if (period == 0 || ppqn <= 0) return 0.0;
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  return 60.0 / (static_cast<double>(ppqn) * (65536.0 / static_cast<double>(period)) *
                 (kFreqV1 / kClockPer8));
}

bool findTempo(const Sequence& seq, std::uint16_t* period, double* bpm) {
  const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
  // THE N-SPC FAMILY STATES TEMPO IN ITS OWN UNITS (2026-10-25 audit round). Its tempo vcmd is $E7
  // on the Standard base and $E2 on the Earlier base, with a 0..255 operand whose law is
  // BPM = 625 * operand / 256 at 48 PPQN (docs/132 §2.3). The landed model carries the SOURCE bytes,
  // not AKAO 0xE8 events, so the AKAO scan below found nothing and every N-SPC song's Song Info KPI
  // read 0.00 BPM while the transport played at the song's real tempo. Take the EARLIEST tempo event
  // in time (the driver's tempo cell is global, so the first one in TIME is the one in force, whichever
  // track carries it) and express it through the same (period, BPM) pair the editor and playback use,
  // so callers keep one contract.
  if (seq.driver == codec::akao::SourceDriver::NinSnes) {
    const Event* head = nullptr;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.category != Category::Tempo || e.mnemonic == nullptr || e.operandBytes < 1) continue;
        if (std::string_view(e.mnemonic) != "Tempo") continue;
        if (head == nullptr || e.tick < head->tick) head = &e;
      }
    }
    if (head == nullptr) return false;
    const std::uint16_t modelPeriod = codec::snes::ninSpcTempoPeriodFor(head->raw[0]);
    if (modelPeriod == 0) return false;
    if (period != nullptr) *period = modelPeriod;
    if (bpm != nullptr) *bpm = bpmForPeriod(modelPeriod, ppqn);
    return true;
  }
  if (seq.driver == codec::akao::SourceDriver::SnesMod) {
    const Event* head = nullptr;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.category != Category::Tempo || e.mnemonic == nullptr || e.operandBytes < 1) continue;
        if (std::string_view(e.mnemonic) != "Tempo") continue;
        if (head == nullptr || e.tick < head->tick) head = &e;
      }
    }
    if (head == nullptr) return false;
    const double rate = codec::snes::snesModBpmFor(
        head->raw[0], seq.snesModTickNumerator != 0u ? seq.snesModTickNumerator
                                                     : codec::snes::kSnesModModifiedTickNumerator);
    const std::uint16_t modelPeriod = periodForBpm(rate, ppqn);
    if (modelPeriod == 0) return false;
    if (period != nullptr) *period = modelPeriod;
    if (bpm != nullptr) *bpm = rate;
    return true;
  }
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xE8) continue;
      const auto value = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      if (value == 0) continue;
      if (period != nullptr) *period = value;
      if (bpm != nullptr) *bpm = bpmForPeriod(value, ppqn);
      return true;
    }
  }
  return false;
}

Result<TempoChange> setTempo(Sequence& seq, double bpm) {
  // A SOURCE-BYTE DOCUMENT: the tempo lives in the dialect's own command (N-SPC's vcmd, measured law
  // BPM = 625 * operand / 256), not in an AKAO 0xE8. The edit rewrites that command's operand.
  if (!isAkaoDocument(seq)) {
    if (!(bpm >= 20.0 && bpm <= 400.0)) {
      return Result<TempoChange>{
          TempoChange{}, Error{Code::UnsupportedValue,
                               "setTempo: " + std::to_string(bpm) +
                                   " BPM is outside the 20..400 the format can express"}};
    }
    TempoChange change;
    const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
    for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
      const auto& events = seq.tracks[t].events;
      for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].category != Category::Tempo || events[i].operandBytes < 1) continue;
        if (events[i].mnemonic == nullptr || std::string_view(events[i].mnemonic) != "Tempo") continue;
        change.track = t;
        change.eventIndex = i;
        change.offset = events[i].offset;
        change.periodBefore = codec::snes::ninSpcTempoPeriodFor(events[i].raw[0]);
        change.bpmBefore = bpmForPeriod(change.periodBefore, ppqn);
      }
    }
    SourceControlResult applied = setSourceTempo(seq, bpm);
    if (!applied.ok()) return Result<TempoChange>{TempoChange{}, Error{Code::UnsupportedValue, applied.detail}};
    change.bpmRequested = bpm;
    const std::size_t trackIndex = change.track < seq.tracks.size() ? change.track : 0;
    if (trackIndex < seq.tracks.size() && applied.eventIndex < seq.tracks[trackIndex].events.size()) {
      change.periodAfter = codec::snes::ninSpcTempoPeriodFor(
          seq.tracks[trackIndex].events[applied.eventIndex].raw[0]);
      change.bpmAfter = bpmForPeriod(change.periodAfter, ppqn);
    }
    return Result<TempoChange>{change, Error{}};
  }
  if (!(bpm >= 20.0 && bpm <= 400.0)) {
    return Result<TempoChange>{
        TempoChange{}, Error{Code::UnsupportedValue,
                             "setTempo: " + std::to_string(bpm) +
                                 " BPM is outside the 20..400 the format can express"}};
  }
  const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
  const auto period = periodForBpm(bpm, ppqn);
  if (period == 0) {
    return Result<TempoChange>{
        TempoChange{}, Error{Code::UnsupportedValue, "setTempo: no period for that tempo"}};
  }

  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    auto& events = seq.tracks[t].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      Event& e = events[i];
      if (e.opcode != 0xE8) continue;

      TempoChange change;
      change.track = t;
      change.eventIndex = i;
      change.offset = e.offset;
      change.periodBefore = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      change.periodAfter = period;
      change.bpmBefore = bpmForPeriod(change.periodBefore, ppqn);
      change.bpmAfter = bpmForPeriod(period, ppqn);
      change.bpmRequested = bpm;

      // The two operand bytes ARE the edit, exactly as for the meter, so the sequence length and
      // every offset are untouched. `operand` mirrors them and is updated with them: leaving it
      // stale would make the model disagree with its own bytes.
      e.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
      e.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
      e.operand = period;
      return Result<TempoChange>{change, Error{}};
    }
  }
  return Result<TempoChange>{
      TempoChange{}, Error{Code::UnsupportedValue,
                           "setTempo: the sequence declares no 0xE8 Tempo event, so there is no byte "
                           "to change and adding one would change its length"}};
}

Result<NoteEdit> insertControlEvent(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                    std::uint8_t opcode, std::uint8_t operand0, std::uint8_t operand1,
                                    std::vector<Shift>* shifts) {
  if (track >= seq.tracks.size()) {
    return Result<NoteEdit>{NoteEdit{},
                            Error{Code::TrackOutOfRange, "insertControlEvent: no such track"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex > events.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue, "insertControlEvent: index past the end"}};
  }
  // A control event's operand count comes from its opcode; only 0xA5 (set octave) is needed here and
  // it takes one. Anything else would need the operand table, and guessing a width is what the
  // decoder explicitly refuses to do.
  if (opcode != 0xA5) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue,
                          "insertControlEvent: only 0xA5 SetOctave is supported, because its operand "
                          "count is not a guess"}};
  }
  if (static_cast<std::uint32_t>(seq.size) >= 0xFFFFu) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::EventLimit, "insertControlEvent: the 16-bit size field is full"}};
  }

  // 0xA5 carries ONE operand: the octave. Both parameters are still read here, so the delegation states
  // the width explicitly rather than relying on a default that could drift from the opcode.
  const std::uint8_t operands[2] = {operand0, operand1};
  return insertControlEventBytes(seq, track, eventIndex, opcode,
                                 std::span<const std::uint8_t>(operands, 1), "SetOctave", shifts);
}

Result<NoteEdit> insertControlEventBytes(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                         std::uint8_t opcode, std::span<const std::uint8_t> operands,
                                         const char* mnemonic, std::vector<Shift>* shifts) {
  // A SOURCE-BYTE DOCUMENT: the command is added as a MODEL EVENT at the insertion point's tick, through the
  // dialect's own vocabulary (volume/pan map onto the family's own command; anything it has no command for is
  // refused by name). No byte offset is touched and no AKAO opcode is written into the stream.
  if (!isAkaoDocument(seq)) {
    if (track >= seq.tracks.size()) {
      return Result<NoteEdit>{
          NoteEdit{}, Error{Code::TrackOutOfRange, "insertControlEventBytes: no such track"}};
    }
    auto& trackEvents = seq.tracks[track].events;
    if (eventIndex > trackEvents.size()) {
      return Result<NoteEdit>{
          NoteEdit{}, Error{Code::UnsupportedValue, "insertControlEventBytes: index past the end"}};
    }
    const std::int32_t at = eventIndex < trackEvents.size()
                                ? trackEvents[eventIndex].tick
                                : (trackEvents.empty() ? 0 : trackEvents.back().tick);
    SourceControlResult added =
        insertSourceControlEvent(seq, track, at, opcode, operands, mnemonic);
    if (!added.ok()) {
      return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue, added.detail}};
    }
    NoteEdit edit;
    edit.track = track;
    edit.eventIndex = added.eventIndex;
    edit.offset = added.offset;
    edit.delta = 0;  // the model grew an event; no AKAO byte moved
    edit.insertedTicks = 0;
    (void)shifts;    // the model is tick-authoritative: there are no byte shifts to report
    return Result<NoteEdit>{edit, Error{}};
  }
  // MODEL-ONLY AKAO: add a model control event with a fresh per-track identity. No byte splice, no size
  // change and no cross-track offset shifts - the model is tick-authoritative and has no byte image.
  if (isModelOnlyAkao(seq)) {
    if (track >= seq.tracks.size()) {
      return Result<NoteEdit>{
          NoteEdit{}, Error{Code::TrackOutOfRange, "insertControlEventBytes: no such track"}};
    }
    if (operands.size() > 3) {
      return Result<NoteEdit>{
          NoteEdit{}, Error{Code::UnsupportedValue,
                            "insertControlEventBytes: an AKAO event carries at most three operand bytes"}};
    }
    auto& trackEvents = seq.tracks[track].events;
    if (eventIndex > trackEvents.size()) {
      return Result<NoteEdit>{
          NoteEdit{}, Error{Code::UnsupportedValue, "insertControlEventBytes: index past the end"}};
    }
    Event inserted;
    inserted.offset = nextSyntheticEventOffset(seq.tracks[track]);
    inserted.opcode = opcode;
    inserted.operandBytes = static_cast<std::uint8_t>(operands.size());
    for (std::size_t i = 0; i < operands.size(); ++i) inserted.raw[i] = operands[i];
    inserted.category = (opcode == 0xE8) ? Category::Tempo : Category::Control;
    inserted.mnemonic = mnemonic != nullptr ? mnemonic : "Control";
    if (operands.size() == 2) {
      const std::uint16_t v = static_cast<std::uint16_t>(operands[0] | (operands[1] << 8));
      inserted.operand = v;
      inserted.signedOperand = static_cast<std::int16_t>(v);
    } else {
      inserted.operand = operands.empty() ? 0 : operands[0];
      inserted.signedOperand = operands.empty() ? 0 : static_cast<std::int8_t>(operands[0]);
    }
    inserted.tick = eventIndex < trackEvents.size()
                        ? trackEvents[eventIndex].tick
                        : (trackEvents.empty() ? 0 : trackEvents.back().tick);
    for (Event& other : trackEvents) {
      if ((other.category == Category::Loop || other.category == Category::Jump) &&
          other.target >= eventIndex) {
        other.target += 1;
      }
    }
    trackEvents.insert(trackEvents.begin() + static_cast<std::ptrdiff_t>(eventIndex), inserted);
    NoteEdit edit;
    edit.track = track;
    edit.eventIndex = eventIndex;
    edit.offset = inserted.offset;
    edit.delta = 0;
    (void)shifts;
    return Result<NoteEdit>{edit, Error{}};
  }
  if (track >= seq.tracks.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::TrackOutOfRange, "insertControlEventBytes: no such track"}};
  }
  if (operands.size() > 3) {
    return Result<NoteEdit>{
        NoteEdit{},
        Error{Code::UnsupportedValue,
              "insertControlEventBytes: an AKAO event carries at most three operand bytes"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex > events.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue, "insertControlEventBytes: index past the end"}};
  }
  if (static_cast<std::uint32_t>(seq.size) >= 0xFFFFu) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::EventLimit, "insertControlEventBytes: the 16-bit size field is full"}};
  }

  // Where the new bytes go: immediately before the event it precedes, or at the end of the track.
  //
  // THE END OF THE TRACK IS PAST THE LAST EVENT'S OPERANDS, not one byte past its opcode. `offset + 1`
  // pointed into the last operand byte of a multi-byte event, so appending a control event there shifted
  // that operand to its own second byte and then wrote the new event over it - the encoder rejected the
  // result as "two events claiming one byte".
  const std::uint32_t at =
      eventIndex < events.size()
          ? events[eventIndex].offset
          : (events.empty() ? seq.tracks[track].offset
                            : events.back().offset + 1u + events.back().operandBytes);

  // THE SPAN IS THE EVENT'S REAL WIDTH. A control event is opcode + its operands, and shifting by one
  // byte less than that left the last operand sitting on top of the event it was meant to push aside.
  // The encoder reported that as "two events claiming one byte", which is exactly what it was.
  const std::uint32_t span = 1 + static_cast<std::uint32_t>(operands.size());

  Event inserted;
  inserted.opcode = opcode;
  inserted.operandBytes = static_cast<std::uint8_t>(operands.size());
  for (std::size_t i = 0; i < operands.size(); ++i) inserted.raw[i] = operands[i];
  inserted.category = (opcode == 0xE8) ? Category::Tempo : Category::Control;
  inserted.mnemonic = mnemonic != nullptr ? mnemonic : "Control";
  if (operands.size() == 2) {
    const std::uint16_t v = static_cast<std::uint16_t>(operands[0] | (operands[1] << 8));
    inserted.operand = v;
    inserted.signedOperand = static_cast<std::int16_t>(v);
  } else {
    inserted.operand = operands.empty() ? 0 : operands[0];
    inserted.signedOperand = operands.empty() ? 0 : static_cast<std::int8_t>(operands[0]);
  }
  // A control event carries no timing, so it takes the tick of whatever it precedes.
  inserted.tick = eventIndex < events.size() ? events[eventIndex].tick
                                             : (events.empty() ? 0 : events.back().tick);
  inserted.offset = at;

  if (!shiftFrom(seq, at, static_cast<int>(span))) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::CorruptHeader, "insertControlEventBytes: size underflow"}};
  }
  events.insert(events.begin() + static_cast<std::ptrdiff_t>(eventIndex), inserted);
  if (shifts != nullptr) shifts->push_back(Shift{at, static_cast<std::int32_t>(span)});

  NoteEdit edit;
  edit.track = track;
  edit.eventIndex = eventIndex;
  edit.offset = at;
  edit.delta = static_cast<int>(span);
  return Result<NoteEdit>{edit, Error{}};
}

Result<NoteChange> setNoteKeyAcrossOctaves(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                           int newKey, std::vector<Shift>* shifts) {
  // A SOURCE-BYTE DOCUMENT: a source model's `key` is ABSOLUTE, so crossing an octave needs no inserted 0xA5
  // command — and writing one would put an AKAO opcode into a source stream. The dialect law rewrites the
  // note's own byte; a key its byte cannot name is refused by that law, not by provenance.
  if (!isAkaoDocument(seq)) {
    auto found = noteAt(seq, track, eventIndex, "setNoteKey");
    if (!found.ok()) return failChange(found.error.code, found.error.detail);
    const Event& note = *found.value;
    NoteChange change;
    change.track = track;
    change.eventIndex = eventIndex;
    change.offset = note.offset;
    change.before = note.opcode;
    change.keyBefore = note.key;
    SourceNoteResult edited = setSourceNoteKey(seq, track, eventIndex, newKey);
    if (!edited.ok()) return failChange(Code::UnsupportedValue, edited.detail);
    change.eventIndex = edited.eventIndex;
    change.after = seq.tracks[track].events[edited.eventIndex].opcode;
    change.keyAfter = newKey;
    (void)shifts;  // no bytes move in a tick-authoritative model
    return Result<NoteChange>{change, Error{}};
  }
  // MODEL-ONLY AKAO: the key is absolute and there is no byte stream to keep in octave state. Write the key
  // and its pitch-class opcode directly; no 0xA5 insert, no size/length field, no cross-track offset shifts.
  if (isModelOnlyAkao(seq)) {
    return setNoteKey(seq, track, eventIndex, newKey);
  }
  if (track >= seq.tracks.size()) {
    return Result<NoteChange>{NoteChange{}, Error{Code::TrackOutOfRange, "setNoteKey: no such track"}};
  }
  if (newKey < 0) {
    return Result<NoteChange>{NoteChange{},
                              Error{Code::UnsupportedValue, "setNoteKey: key below 0"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex >= events.size()) {
    return Result<NoteChange>{NoteChange{},
                              Error{Code::UnsupportedValue, "setNoteKey: no such event"}};
  }
  if (events[eventIndex].category != Category::Note) {
    return Result<NoteChange>{NoteChange{},
                              Error{Code::UnsupportedValue, "setNoteKey: not a note"}};
  }

  const int fromKey = events[eventIndex].key;
  const int octave = octaveAt(seq.tracks[track], eventIndex);
  const int pitchClass = newKey - octave * 12;

  if (pitchClass >= 0 && pitchClass <= 11) {
    // Already reachable: this is the existing single-byte edit, and it stays exactly that.
    return setNoteKey(seq, track, eventIndex, newKey);
  }

  // Crossing an octave. The note byte can only name a pitch class, so the octave in force has to
  // change - and it has to change BACK afterwards, or every later note in the track moves with it.
  const int targetOctave = newKey / 12;
  const int targetClass = newKey - targetOctave * 12;
  if (targetOctave < 0 || targetOctave > 15) {
    // 0xA5 stores the octave in four bits.
    return Result<NoteChange>{
        NoteChange{}, Error{Code::UnsupportedValue,
                            "setNoteKey: octave " + std::to_string(targetOctave) +
                                " does not fit the four bits an octave event carries"}};
  }

  // Restore AFTER the note first, so inserting it cannot move the note's own index. Then set the
  // octave BEFORE it, which moves both - and the note is then at eventIndex + 1.
  auto restore = insertControlEvent(seq, track, eventIndex + 1, 0xA5,
                                    static_cast<std::uint8_t>(octave), 0, shifts);
  if (!restore.ok()) return Result<NoteChange>{NoteChange{}, restore.error};
  auto set = insertControlEvent(seq, track, eventIndex, 0xA5, static_cast<std::uint8_t>(targetOctave),
                                0, shifts);
  if (!set.ok()) return Result<NoteChange>{NoteChange{}, set.error};

  const std::size_t moved = eventIndex + 1;
  const int encodedClass = targetClass;
  const std::uint8_t durationIndex = static_cast<std::uint8_t>(events[moved].opcode % 11);

  NoteChange change;
  change.track = track;
  change.eventIndex = moved;
  change.offset = events[moved].offset;
  change.keyBefore = fromKey;
  change.keyAfter = newKey;
  change.before = events[moved].opcode;

  events[moved].opcode = static_cast<std::uint8_t>(encodedClass * 11 + durationIndex);
  events[moved].key = newKey;
  change.after = events[moved].opcode;
  return Result<NoteChange>{change, Error{}};
}

// ---------------------------------------------------------------------------
// The effect rack's control-event edits (2026-10-20)
// ---------------------------------------------------------------------------

namespace {

std::size_t indexOfOffset(const Track& track, std::uint32_t offset) {
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].offset == offset) return i;
  }
  return static_cast<std::size_t>(-1);
}

// The decoder's own convenience fields, so a consumer that reads `operand` after an edit sees what a fresh
// decode of the same bytes would see (akao_seq.cpp 352-366).
void refreshOperandConvenience(Event& e) {
  if (e.operandBytes == 0) {
    e.operand = 0;
    e.signedOperand = 0;
  } else if (e.operandBytes == 1) {
    e.operand = e.raw[0];
    e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
  } else if (e.operandBytes == 2) {
    const std::uint16_t v = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
    e.operand = v;
    e.signedOperand = static_cast<std::int16_t>(v);
  } else {
    e.operand = e.raw[0];
    e.signedOperand = static_cast<std::int16_t>(e.raw[1] | (e.raw[2] << 8));
  }
}

// Every tick a CONTROL event can legally occupy in this track: tick 0, the start of each timed (note/tie/
// rest) event, and the track's last tick. A control event sits at a boundary because the clock only moves on
// a timed byte; there is no mid-note control event in a delta stream without a tie.
std::vector<std::int32_t> controlBoundaries(const Track& track) {
  std::vector<std::int32_t> ticks;
  ticks.push_back(0);
  for (const Event& e : track.events) {
    if (isTimedEvent(e)) ticks.push_back(e.tick);
  }
  ticks.push_back(std::max<std::int32_t>(track.endTick, 0));
  std::sort(ticks.begin(), ticks.end());
  ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
  return ticks;
}

Result<ControlEventEdit> controlEditError(Code code, std::string detail) {
  return Result<ControlEventEdit>{ControlEventEdit{}, Error{code, std::move(detail)}};
}

}  // namespace

Result<ControlEventEdit> moveControlEventToTick(Sequence& seq, std::size_t track, std::uint32_t offset,
                                                std::int32_t newTick) {
  // A SOURCE-BYTE DOCUMENT: the event's MODEL TICK is the edit. There are no byte offsets or reorderable
  // delta bytes to reason about, so the event is moved in the track's own tick order and nothing else moves.
  if (!isAkaoDocument(seq)) {
    std::int32_t before = 0;
    int beforeBytes = 0;
    if (track < seq.tracks.size()) {
      for (const Event& event : seq.tracks[track].events) {
        if (event.offset != offset) continue;
        before = event.tick;
        beforeBytes = 1 + event.operandBytes;
        break;
      }
    }
    SourceControlResult moved = moveSourceControlEvent(seq, track, offset, newTick);
    if (!moved.ok()) return controlEditError(Code::UnsupportedValue, moved.detail);
    ControlEventEdit edit;
    edit.track = track;
    edit.offset = offset;
    edit.tickBefore = before;
    edit.tickAfter = moved.tick;
    edit.requestedTick = newTick;
    edit.bytes = beforeBytes;
    edit.offsetAfter = offset;  // the model offset names the same event before and after
    return Result<ControlEventEdit>{edit, Error{}};
  }
  if (track >= seq.tracks.size()) return controlEditError(Code::TrackOutOfRange, "moveControlEvent: no such track");
  Track& t = seq.tracks[track];
  const std::size_t index = indexOfOffset(t, offset);
  if (index == static_cast<std::size_t>(-1)) {
    return controlEditError(Code::UnsupportedValue, "moveControlEvent: no event at that offset");
  }
  if (t.events[index].category != Category::Control && t.events[index].category != Category::Tempo) {
    return controlEditError(Code::UnsupportedValue,
                            "moveControlEvent: only a control event can be moved this way");
  }
  // MODEL-ONLY AKAO: ticks are authoritative, so a control move is a tick change and a stable reorder.
  // Offsets are per-track event identities and do not move; there is no byte stream and no branch target
  // to protect from a length-preserving reorder.
  if (isModelOnlyAkao(seq)) {
    Event moved = t.events[index];
    const std::int32_t before = moved.tick;
    const std::int32_t wanted = std::max<std::int32_t>(0, newTick);
    if (wanted == before) {
      ControlEventEdit edit;
      edit.track = track;
      edit.offset = offset;
      edit.tickBefore = before;
      edit.tickAfter = before;
      edit.requestedTick = newTick;
      edit.bytes = 1 + moved.operandBytes;
      edit.offsetAfter = offset;
      return Result<ControlEventEdit>{edit, Error{}};
    }
    t.events.erase(t.events.begin() + static_cast<std::ptrdiff_t>(index));
    moved.tick = wanted;
    // A control written on a note's tick precedes that note, so it applies to the note's attack.
    std::size_t insertAt = t.events.size();
    for (std::size_t i = 0; i < t.events.size(); ++i) {
      if (t.events[i].tick > wanted ||
          (t.events[i].tick == wanted && isTimedEvent(t.events[i]))) {
        insertAt = i;
        break;
      }
    }
    t.events.insert(t.events.begin() + static_cast<std::ptrdiff_t>(insertAt), moved);
    ControlEventEdit edit;
    edit.track = track;
    edit.offset = offset;
    edit.tickBefore = before;
    edit.tickAfter = wanted;
    edit.requestedTick = newTick;
    edit.bytes = 1 + moved.operandBytes;
    edit.offsetAfter = offset;
    return Result<ControlEventEdit>{edit, Error{}};
  }
  ControlEventEdit edit;
  edit.track = track;
  edit.offset = offset;
  edit.tickBefore = t.events[index].tick;
  edit.requestedTick = newTick;
  edit.bytes = 1 + t.events[index].operandBytes;
  edit.offsetAfter = t.events[index].offset;

  // SNAP to the nearest boundary. A tie goes to the EARLIER one: when the user aims half-way between two
  // notes, the node moves less, which is the side that does not surprise.
  const std::vector<std::int32_t> boundaries = controlBoundaries(t);
  std::int32_t snapped = boundaries.front();
  std::int64_t bestDistance = -1;
  for (const std::int32_t candidate : boundaries) {
    const std::int64_t distance = std::llabs(static_cast<std::int64_t>(candidate) - newTick);
    if (bestDistance < 0 || distance < bestDistance ||
        (distance == bestDistance && candidate < snapped)) {
      bestDistance = distance;
      snapped = candidate;
    }
  }
  edit.tickAfter = snapped;

  if (snapped == edit.tickBefore) return Result<ControlEventEdit>{edit, Error{}};

  // A BRANCH OR COUNTED LOOP BETWEEN THE OLD AND NEW POSITIONS would be reordered underneath its target.
  // Markers elsewhere in the track are unaffected by this length-preserving reorder (the old whole-track
  // guard refused every volume-node move on every FF7 song, because every FF7 track has a loop pair).
  if (controlFlowMarkerBetween(t, edit.tickBefore, snapped, offset)) {
    return controlEditError(Code::UnsupportedValue,
                            "moveControlEvent: track " + std::to_string(track + 1) +
                                " carries a branch or a counted loop between the old and new positions; "
                                "moving the event would reorder the bytes those offsets point at");
  }

  const Event moved = t.events[index];
  const std::uint32_t width = 1u + moved.operandBytes;
  // The width of every event BEFORE the move, so the offsets can be moved with the reorder below. The
  // vector order IS the byte order, so the events between the old and new positions are exactly the
  // bytes that have to slide over by `width` to close the gap the move opens.
  std::vector<std::uint32_t> widths(t.events.size());
  for (std::size_t i = 0; i < t.events.size(); ++i) {
    widths[i] = 1u + t.events[i].operandBytes;
  }
  t.events.erase(t.events.begin() + static_cast<std::ptrdiff_t>(index));

  // BEFORE the first timed event at the target tick (a control written at a note's tick precedes the note, so
  // it is applied to the voice the note starts), and after any same-tick controls that are already there.
  std::size_t insertAt = t.events.size();
  for (std::size_t i = 0; i < t.events.size(); ++i) {
    if (t.events[i].tick > snapped || (t.events[i].tick == snapped && isTimedEvent(t.events[i]))) {
      insertAt = i;
      break;
    }
  }
  Event placed = moved;
  placed.tick = snapped;

  // THE BYTE OFFSETS HAVE TO FOLLOW THE REORDER.
  //
  // `Track::events` is walked in vector order by the UI and the Player, so a moved event plays at its new
  // tick either way - but the AKAO encoder writes every event at `Event::offset`, so an event whose
  // vector position and byte offset disagree is exported at its OLD position. Worse, the stale offset
  // makes the next `shiftFrom()` split the wrong range. The move is length-preserving, so the track's
  // total width does not change: the events skipped over slide by exactly the moved event's width, and
  // `placed` takes the offset the gap was closed at.
  std::uint32_t shiftSum = 0;
  if (insertAt < index) {
    // Earlier in the stream: the events it passes (positions [insertAt, index) before the erase) move
    // right by the width the move vacated, and `placed` takes the first one's old offset.
    for (std::size_t j = insertAt; j < index; ++j) {
      shiftSum += widths[j];
      t.events[j].offset += width;
    }
    placed.offset =
        static_cast<std::uint32_t>(static_cast<std::int64_t>(moved.offset) - shiftSum);
  } else {
    // Later in the stream: every event it passes (post-erase positions [index, insertAt), i.e. the
    // originals after it) moves left by the moved event's width, and `placed` goes where the last of
    // them used to start.
    for (std::size_t j = index; j < insertAt && j < t.events.size(); ++j) {
      shiftSum += widths[j + 1];
      t.events[j].offset -= width;
    }
    placed.offset = moved.offset + shiftSum;
  }

  t.events.insert(t.events.begin() + static_cast<std::ptrdiff_t>(insertAt), placed);
  edit.offsetAfter = placed.offset;
  return Result<ControlEventEdit>{edit, Error{}};
}

Result<ControlEventEdit> deleteControlEvent(Sequence& seq, std::size_t track, std::uint32_t offset,
                                            std::vector<Shift>* shifts) {
  // A SOURCE-BYTE DOCUMENT: the command's model event is removed and its branch targets are remapped. The time
  // it occupied becomes a silent gap (the writer pads it), exactly as `deleteSourceNote` leaves one.
  if (!isAkaoDocument(seq)) {
    std::int32_t at = 0;
    int width = 0;
    if (track < seq.tracks.size()) {
      for (const Event& event : seq.tracks[track].events) {
        if (event.offset != offset) continue;
        at = event.tick;
        width = 1 + event.operandBytes;
        break;
      }
    }
    SourceControlResult removed = deleteSourceControlEvent(seq, track, offset);
    if (!removed.ok()) return controlEditError(Code::UnsupportedValue, removed.detail);
    ControlEventEdit edit;
    edit.track = track;
    edit.offset = offset;
    edit.tickBefore = at;
    edit.tickAfter = at;
    edit.bytes = width;
    edit.deleted = true;
    (void)shifts;  // the model is tick-authoritative: there are no byte shifts to report
    return Result<ControlEventEdit>{edit, Error{}};
  }
  if (track >= seq.tracks.size()) return controlEditError(Code::TrackOutOfRange, "deleteControlEvent: no such track");
  Track& t = seq.tracks[track];
  const std::size_t index = indexOfOffset(t, offset);
  if (index == static_cast<std::size_t>(-1)) {
    return controlEditError(Code::UnsupportedValue, "deleteControlEvent: no event at that offset");
  }
  const Event& victim = t.events[index];
  if (victim.category != Category::Control && victim.category != Category::Tempo) {
    return controlEditError(Code::UnsupportedValue,
                            "deleteControlEvent: only a control event can be removed this way");
  }
  // A MODEL-ONLY AKAO DOCUMENT (the IT import: canonical AKAO opcodes, no source byte stream, `size == 0`).
  // There are no byte offsets to shift: the event list is tick-authoritative and the shell rebuilds its
  // selection after the edit. The old path fell through to `shiftFrom`, whose 16-bit size arithmetic
  // underflowed at size 0 and produced the owner's "cannot delete: deleteControlEvent: size underflow".
  if (seq.driver == codec::akao::SourceDriver::Akao && seq.size == 0 && seq.length == 0) {
    ControlEventEdit edit;
    edit.track = track;
    edit.offset = offset;
    edit.tickBefore = victim.tick;
    edit.tickAfter = victim.tick;
    edit.requestedTick = victim.tick;
    edit.deleted = true;
    edit.bytes = 1 + victim.operandBytes;
    t.events.erase(t.events.begin() + static_cast<std::ptrdiff_t>(index));
    (void)shifts;  // no byte stream: nothing moves
    return Result<ControlEventEdit>{edit, Error{}};
  }
  const int width = 1 + victim.operandBytes;

  // A BRANCH THAT TARGETS THE REMOVED BYTES would point at whatever slid into their place. Refuse and name
  // it, exactly as deleteNote does, rather than retargeting someone's jump.
  for (const Track& other : seq.tracks) {
    for (const Event& e : other.events) {
      if (e.category != Category::Loop && e.category != Category::Jump) continue;
      if (e.target >= offset && e.target < offset + static_cast<std::uint32_t>(width)) {
        return controlEditError(Code::UnsupportedValue,
                                "deleteControlEvent: an event branches into the bytes being removed (0x" +
                                    std::to_string(offset) + ")");
      }
    }
  }

  if (!shiftFrom(seq, offset, -width)) {
    return controlEditError(Code::CorruptHeader, "deleteControlEvent: size underflow");
  }
  // `t` is a reference INTO seq.tracks, and shiftFrom only edits fields, never the track vector, so it is
  // still valid here. The event vector is erased after the shift so the stored offsets are already moved.
  t.events.erase(t.events.begin() + static_cast<std::ptrdiff_t>(index));
  if (shifts != nullptr) shifts->push_back(Shift{offset, -width});

  ControlEventEdit edit;
  edit.track = track;
  edit.offset = offset;
  edit.tickBefore = victim.tick;
  edit.tickAfter = victim.tick;
  edit.requestedTick = victim.tick;
  edit.deleted = true;
  edit.bytes = width;
  return Result<ControlEventEdit>{edit, Error{}};
}

Result<ControlEventEdit> setControlEventOperand(Sequence& seq, std::size_t track, std::uint32_t offset,
                                                int operandIndex, int value) {
  // A SOURCE-BYTE DOCUMENT: the byte is written into the dialect's own operand layout (a Neverland command
  // carries its length first, so its value sits one byte further in than an AKAO command's). No offset moves.
  if (!isAkaoDocument(seq)) {
    std::int32_t at = 0;
    int width = 0;
    if (track < seq.tracks.size()) {
      for (const Event& event : seq.tracks[track].events) {
        if (event.offset != offset) continue;
        at = event.tick;
        width = 1 + event.operandBytes;
        break;
      }
    }
    SourceControlResult written = setSourceControlOperand(seq, track, offset, operandIndex, value);
    if (!written.ok()) return controlEditError(Code::UnsupportedValue, written.detail);
    ControlEventEdit edit;
    edit.track = track;
    edit.offset = offset;
    edit.tickBefore = at;
    edit.tickAfter = at;
    edit.bytes = width;
    edit.offsetAfter = offset;
    return Result<ControlEventEdit>{edit, Error{}};
  }
  if (track >= seq.tracks.size()) return controlEditError(Code::TrackOutOfRange, "setControlEventOperand: no such track");
  Track& t = seq.tracks[track];
  const std::size_t index = indexOfOffset(t, offset);
  if (index == static_cast<std::size_t>(-1)) {
    return controlEditError(Code::UnsupportedValue, "setControlEventOperand: no event at that offset");
  }
  Event& e = t.events[index];
  if (e.category != Category::Control && e.category != Category::Tempo) {
    return controlEditError(Code::UnsupportedValue,
                            "setControlEventOperand: only a control event has an operand to set");
  }
  if (operandIndex < 0 || operandIndex >= static_cast<int>(e.operandBytes)) {
    return controlEditError(Code::UnsupportedValue,
                            "setControlEventOperand: operand " + std::to_string(operandIndex) +
                                " does not exist on a " + std::to_string(e.operandBytes) + "-byte event");
  }
  if (value < 0 || value > 255) {
    return controlEditError(Code::UnsupportedValue, "setControlEventOperand: value outside one byte");
  }
  e.raw[static_cast<std::size_t>(operandIndex)] = static_cast<std::uint8_t>(value);
  refreshOperandConvenience(e);

  ControlEventEdit edit;
  edit.track = track;
  edit.offset = offset;
  edit.tickBefore = e.tick;
  edit.tickAfter = e.tick;
  edit.requestedTick = e.tick;
  edit.bytes = 1 + e.operandBytes;
  return Result<ControlEventEdit>{edit, Error{}};
}

Result<ControlEventEdit> replaceControlEventBytes(Sequence& seq, std::size_t track, std::uint32_t offset,
                                                  std::uint8_t newOpcode,
                                                  std::span<const std::uint8_t> newOperands,
                                                  const char* mnemonic, std::vector<Shift>* shifts) {
  // A SOURCE-BYTE DOCUMENT: the gesture keeps the dialect's own command and sets the value it carries (the
  // rack's Volume/Expression toggle is the field edit it comes from). An AKAO opcode is never written into a
  // source stream — the model has no AKAO opcodes at all.
  if (!isAkaoDocument(seq)) {
    std::int32_t at = 0;
    int width = 0;
    if (track < seq.tracks.size()) {
      for (const Event& event : seq.tracks[track].events) {
        if (event.offset != offset) continue;
        at = event.tick;
        width = 1 + event.operandBytes;
        break;
      }
    }
    SourceControlResult replaced =
        replaceSourceControlEvent(seq, track, offset, newOpcode, newOperands, mnemonic);
    if (!replaced.ok()) return controlEditError(Code::UnsupportedValue, replaced.detail);
    ControlEventEdit edit;
    edit.track = track;
    edit.offset = offset;
    edit.tickBefore = at;
    edit.tickAfter = at;
    edit.bytes = width;
    edit.offsetAfter = offset;
    (void)shifts;
    return Result<ControlEventEdit>{edit, Error{}};
  }
  if (track >= seq.tracks.size()) {
    return controlEditError(Code::TrackOutOfRange, "replaceControlEventBytes: no such track");
  }
  if (newOperands.size() > 3) {
    return controlEditError(Code::UnsupportedValue,
                            "replaceControlEventBytes: an AKAO event carries at most three operand bytes");
  }
  Track& t = seq.tracks[track];
  const std::size_t index = indexOfOffset(t, offset);
  if (index == static_cast<std::size_t>(-1)) {
    return controlEditError(Code::UnsupportedValue, "replaceControlEventBytes: no event at that offset");
  }
  Event& e = t.events[index];
  if (e.category != Category::Control && e.category != Category::Tempo) {
    return controlEditError(Code::UnsupportedValue,
                            "replaceControlEventBytes: only a control or tempo event can be replaced this way");
  }
  const int oldWidth = 1 + e.operandBytes;
  const int newWidth = 1 + static_cast<int>(newOperands.size());
  const int delta = newWidth - oldWidth;
  if (delta < 0) {
    const std::uint32_t removedStart = offset + static_cast<std::uint32_t>(newWidth);
    const std::uint32_t removedEnd = offset + static_cast<std::uint32_t>(oldWidth);
    for (const Track& other : seq.tracks) {
      for (const Event& ev : other.events) {
        if (ev.category != Category::Loop && ev.category != Category::Jump) continue;
        if (ev.target >= removedStart && ev.target < removedEnd) {
          return controlEditError(Code::UnsupportedValue,
                                  "replaceControlEventBytes: an event branches into the bytes being removed");
        }
      }
    }
  }
  if (delta != 0) {
    const std::uint32_t shiftAt = offset + static_cast<std::uint32_t>(oldWidth);
    if (!shiftFrom(seq, shiftAt, delta)) {
      return controlEditError(Code::CorruptHeader, "replaceControlEventBytes: size out of range");
    }
    if (shifts != nullptr) shifts->push_back(Shift{shiftAt, delta});
  }
  Event& targetEv = t.events[index];
  targetEv.opcode = newOpcode;
  targetEv.operandBytes = static_cast<std::uint8_t>(newOperands.size());
  targetEv.raw.fill(0);
  for (std::size_t i = 0; i < newOperands.size(); ++i) targetEv.raw[i] = newOperands[i];
  targetEv.category = (newOpcode == 0xE8) ? Category::Tempo : Category::Control;
  if (mnemonic != nullptr) targetEv.mnemonic = mnemonic;
  refreshOperandConvenience(targetEv);

  ControlEventEdit edit;
  edit.track = track;
  edit.offset = offset;
  edit.offsetAfter = offset;
  edit.tickBefore = targetEv.tick;
  edit.tickAfter = targetEv.tick;
  edit.requestedTick = targetEv.tick;
  edit.bytes = newWidth;
  return Result<ControlEventEdit>{edit, Error{}};
}

}  // namespace akseq::edit
