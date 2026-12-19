// Akao Sequencer — note editing for documents whose model carries a SOURCE DRIVER's own bytes
// (every `SourceDriver` other than `Akao`: N-SPC / Suzuki / NES / Lufia; docs/158, the user's 2026-11-07
// ruling).
//
// THE RULING THIS IMPLEMENTS. "Imported music is ALWAYS editable as the output music. Editing the music is
// NOT changing the source, and nothing in this editor should ever be considered read-only from source." The
// decoded model is the editable document; the original image stays the native anchor/provenance. The AKAO
// edit primitives cannot be used on these models because they rewrite AKAO note bytes and AKAO delta indexes
// (an N-SPC note byte is a different language), so these functions edit the MODEL'S OWN fields - absolute
// tick, `deltaTime`, `duration`, `key`, and the note opcode shifted by the same semitone delta - which is what
// the same-driver writer re-encodes from (its flattened stream timing comes from the model's ticks and explicit
// duration bytes, not from the source's stateful note-param bytes, ninspc_spc_encode.cpp §"THE FLATTENED
// STREAM'S TIMING COMES FROM THE MODEL'S TICKS").
//
// THE TIME CONTRACT. A move keeps the note's duration and does not move anything else: the note and its
// immediately following ties shift together, the gap before it shrinks or grows so that every other event keeps
// its absolute tick, and the writer pads the resulting silence/absorbed time. A move is bounded only by
// musical/monophonic reality, never by provenance: it may not start before the previous timed event ends or
// end after the next timed event begins, and the achieved distance is reported.
//
// WHAT THESE FUNCTIONS ARE NOT: they are not a source-byte encoder. Inserting a note grows the timeline
// (later timed events shift by the inserted length, the documented behaviour of the AKAO insert path) rather
// than silently overlapping a monophonic stream; a key edit shifts the note byte by the semitone delta, which
// preserves whatever transpose state the stream has already established.

#ifndef AKSEQ_EDIT_SOURCE_NOTES_H
#define AKSEQ_EDIT_SOURCE_NOTES_H

#include <cstddef>
#include <cstdint>
#include <string>

#include "akseq/codec/akao/akao_seq.h"

namespace akseq::edit {

// True for the families whose model events carry their own driver's bytes (not AKAO opcodes).
[[nodiscard]] bool isSourceByteDocument(const codec::akao::Sequence& sequence) noexcept;

// True for an AKAO-tagged document that is TICK-AUTHORITATIVE and has no byte image: IT, MIDI, N64, NDS, GC,
// FF8/FF9, Sony SEQ, FFX and the other model-only importers all set `length == 0 && size == 0`. Their
// `Event::key` is absolute, `Event::tick` is authoritative, `deltaTime == duration`, there are no 0xA5
// octave events, and `Event::offset` is a per-track event identity (not a byte address). Editing one must
// never splice bytes, insert 0xA5, or invoke `shiftFrom`.
[[nodiscard]] bool isModelOnlyAkao(const codec::akao::Sequence& sequence) noexcept;

// A fresh per-track event identity that collides with nothing already in the track. Used by every
// tick-authoritative path (model-only AKAO and source-byte documents) for a synthesized event, so an
// offset lookup cannot hit the first offset-0 event instead.
[[nodiscard]] std::uint32_t nextSyntheticEventOffset(const codec::akao::Track& track) noexcept;

struct SourceNoteResult {
  bool okValue = false;        // read through ok(), matching every other edit Result's convention
  std::string detail;          // one sentence on refusal, or the achieved distance on success
  std::size_t eventIndex = 0;  // where the edited note now is
  std::int32_t movedTicks = 0; // achieved start-tick change (move only)

  [[nodiscard]] bool ok() const noexcept { return okValue; }
};

// Move a note's START to `newStartTick`, holding its END fixed: the written duration absorbs the difference and a
// previous timed event it runs into is shortened. Bounded only by keeping each event at least one tick; the
// achieved distance is `movedTicks` (it can be less than requested, and 0 when no movement fits).
[[nodiscard]] SourceNoteResult moveSourceNote(codec::akao::Sequence& sequence, std::size_t track,
                                              std::size_t eventIndex, std::int32_t newStartTick);

// Set a note's key. The note opcode moves by the same semitone delta, so the stream's own transpose state is
// preserved; a target outside the driver's note range is refused rather than written as another command.
[[nodiscard]] SourceNoteResult setSourceNoteKey(codec::akao::Sequence& sequence, std::size_t track,
                                                std::size_t eventIndex, int newKey);

// Set a note's written duration. With ties, they are re-anchored to the new end; the group may not run into the
// next timed event (the duration is clamped to the room available).
[[nodiscard]] SourceNoteResult setSourceNoteDuration(codec::akao::Sequence& sequence, std::size_t track,
                                                     std::size_t eventIndex, std::int32_t durationTicks);

// Remove the note and the ties that belong to it. The freed time becomes a silent gap (the writer pads it), so
// no other note moves.
[[nodiscard]] SourceNoteResult deleteSourceNote(codec::akao::Sequence& sequence, std::size_t track,
                                                std::size_t eventIndex);

// Insert a new note at `tick` with `durationTicks`. The timeline GROWS: timed events at or after the insert
// point shift by the inserted duration (the same "insert grows the timeline" rule the AKAO insert path uses);
// the new event is cloned from the nearest existing note of the track so the driver's note byte and octave
// context are consistent.
[[nodiscard]] SourceNoteResult insertSourceNote(codec::akao::Sequence& sequence, std::size_t track,
                                                std::size_t afterIndex, int key, std::int32_t tick,
                                                std::int32_t durationTicks);

// Insert a new note WITHOUT moving the timeline. The pencil/duplicate gestures draw into an existing gap:
// later notes must stay where they are, so this variant clamps the written duration to the room before
// the next timed event and refuses when there is no room (instead of shifting every later tick).
[[nodiscard]] SourceNoteResult insertSourceNoteInPlace(codec::akao::Sequence& sequence, std::size_t track,
                                                       std::size_t afterIndex, int key,
                                                       std::int32_t tick, std::int32_t durationTicks);

// Split one note at `splitTick` (strictly inside its written span): the first keeps the head, the second is a
// clone for the tail. No time changes and no other event moves.
[[nodiscard]] SourceNoteResult splitSourceNote(codec::akao::Sequence& sequence, std::size_t track,
                                               std::size_t eventIndex, std::int32_t splitTick);

// Transpose every note of `trackIndex` (-1 = whole song). Returns how many notes moved; notes that would leave
// the driver's note range are skipped and counted.
[[nodiscard]] std::size_t transposeSourceNotes(codec::akao::Sequence& sequence, int trackIndex, int semitones,
                                               std::size_t* skipped = nullptr);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_SOURCE_NOTES_H
