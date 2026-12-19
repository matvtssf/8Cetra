// Akao Sequencer — length-changing and reordering edits: failed inserts must not mutate, loop byte
// offsets must move (audit CORE-03 and CORE-04), a moved control event must move its BYTES, and the
// per-note velocity table must follow every byte shift.
//
// Fixture-free invariants, each of which FAILS on the code before its fix:
//
//   * CORE-03: `shiftFrom` used to move every offset and then fail on the 16-bit size field. A refused
//     insert therefore left the model shifted with no event inserted. Here a 0xFFFE-byte sequence plus a
//     four-byte insert is refused, and every byte offset, the loop pair and the size are asserted unchanged.
//   * CORE-04: `Track::loopPoint` / `Track::loopEnd` are byte offsets. A successful insert before them must
//     move them by the same delta as the events, or the Player resolves the loop one event early.
//   * THE MOVED CONTROL EVENT'S OFFSET (2026-11-03 audit). `moveControlEventToTick` reordered the event
//     list but left every byte offset alone, so the encoder wrote the event at its OLD pre-move position.
//     This test moves a 0xA1 event past a note, asserts the model's offsets stay strictly monotonic, and
//     asserts `akao::encode` writes the opcode and operand at the NEW byte — then inserts and deletes a
//     note and encodes cleanly again.
//   * APPENDING AT THE END OF A TRACK (2026-11-03 audit). `insertControlEventBytes` computed the append
//     offset as `last.offset + 1`, which points INSIDE a multi-byte last event's operands; the new event
//     was written on top of one and the encoder reported "two events claiming one byte".
//   * THE VELOCITY TABLE (2026-11-03 audit). `NoteVelocities` is keyed by the note's byte offset, and
//     `shiftFrom` moves every offset after an edit; the table was never moved with them, so every later
//     velocity silently reattached to the wrong note. This checks insertNote, deleteNote,
//     setNoteKeyAcrossOctaves and deleteControlEvent each keep every entry on its own note.

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/song_edit.h"

#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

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

// A structurally valid two-event track: a control event at `trackOffset`, then a note two bytes later.
// `loopPoint`/`loopEnd` point at byte offsets inside it, as a decoded 0xC8/0xC9 pair would.
Sequence makeSequence(std::uint16_t size, std::uint32_t trackOffset, std::uint32_t loopPoint,
                      std::uint32_t loopEnd) {
  Sequence seq;
  seq.ppqn = 48;
  seq.offset = 0;
  seq.vma = 0x80100000;
  seq.size = size;
  seq.length = static_cast<std::uint32_t>(size) + 0x10u;
  seq.trackBits = 1;
  Track track;
  track.offset = trackOffset;
  track.loopPoint = loopPoint;
  track.loopEnd = loopEnd;

  Event first;
  first.offset = trackOffset;
  first.tick = 0;
  first.opcode = 0xA5;  // SetOctave, one operand
  first.operandBytes = 1;
  first.category = Category::Control;
  first.mnemonic = "SetOctave";
  first.raw[0] = 4;
  track.events.push_back(first);

  Event note;
  note.offset = trackOffset + 2;
  note.tick = 24;
  note.opcode = 0x00;  // C, delta index 0
  note.operandBytes = 0;
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.deltaTime = 24;
  note.duration = 22;
  note.key = 60;
  track.events.push_back(note);

  track.endTick = 24;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// ---------------------------------------------------------------------------------------------------
// Sequences the encoder can serialise from the MODEL ALONE. `akao::encode` derives the pointer table from
// the offsets and refuses any byte no event claims, so "the export writes what the model says" can only be
// checked against a fully laid-out image; two hand-placed events would fail for a reason unrelated to the
// bug under test.
// ---------------------------------------------------------------------------------------------------

// The byte for a one-byte note: pitchClass * 11 + the delta-table index for `ticks`.
std::uint8_t noteByte(int pitchClass, int ticks) {
  const auto table = akseq::edit::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (table[i] == ticks) return static_cast<std::uint8_t>(pitchClass * 11 + static_cast<int>(i));
  }
  return 0;
}

Event controlEvent(std::uint32_t offset, std::int32_t tick, std::uint8_t opcode,
                   std::initializer_list<std::uint8_t> operands) {
  Event e;
  e.offset = offset;
  e.tick = tick;
  e.opcode = opcode;
  e.operandBytes = static_cast<std::uint8_t>(operands.size());
  std::size_t i = 0;
  for (const std::uint8_t operand : operands) {
    if (i < e.raw.size()) e.raw[i] = operand;
    ++i;
  }
  e.operand = operands.size() == 0 ? 0 : *operands.begin();
  e.category = Category::Control;
  e.mnemonic = "Control";
  return e;
}

Event noteEvent(std::uint32_t offset, std::int32_t tick, int pitchClass, int ticks, int key) {
  Event e;
  e.offset = offset;
  e.tick = tick;
  e.opcode = noteByte(pitchClass, ticks);
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.deltaTime = ticks;
  e.duration = ticks - 2;
  e.key = key;
  return e;
}

// THE MOVE CASE. Layout from track offset 0x16 (the first legal event byte for one track: the pointer
// table ends at 0x16):
//   0x16 A5 05   SetOctave 5      (2 bytes)
//   0x18 A3 64   Volume 100       (2 bytes)
//   0x1A <C5>    C5, 24 ticks     (1 byte)
//   0x1B A1 07   ProgramChange 7  (2 bytes)  <- the event that moves to tick 48
//   0x1D <D5>    D5, 24 ticks     (1 byte)
//   0x1E <E5>    E5, 24 ticks     (1 byte)
Sequence makeMoveSequence() {
  Sequence seq;
  seq.ppqn = 48;
  seq.offset = 0;
  seq.vma = 0x80100000;
  seq.size = 0x0F;
  seq.length = 0x1F;
  seq.trackBits = 1;
  Track track;
  track.offset = 0x16;
  track.events.push_back(controlEvent(0x16, 0, 0xA5, {5}));
  track.events.push_back(controlEvent(0x18, 0, 0xA3, {100}));
  track.events.push_back(noteEvent(0x1A, 0, 0, 24, 60));
  track.events.push_back(controlEvent(0x1B, 24, 0xA1, {7}));
  track.events.push_back(noteEvent(0x1D, 24, 2, 24, 62));
  track.events.push_back(noteEvent(0x1E, 48, 4, 24, 64));
  track.endTick = 72;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// THE APPEND CASE. The last event is THREE bytes wide, which is where the old `last.offset + 1` append
// computed an offset pointing inside its operands.
//   0x16 A5 05      SetOctave 5        (2 bytes)
//   0x18 <C5>       C5, 24 ticks       (1 byte)
//   0x19 A1 01 02   ProgramChange      (3 bytes)
Sequence makeAppendSequence() {
  Sequence seq;
  seq.ppqn = 48;
  seq.offset = 0;
  seq.vma = 0x80100000;
  seq.size = 0x0C;  // length 0x1C: the events end at 0x1C
  seq.length = 0x1C;
  seq.trackBits = 1;
  Track track;
  track.offset = 0x16;
  track.events.push_back(controlEvent(0x16, 0, 0xA5, {5}));
  track.events.push_back(noteEvent(0x18, 0, 0, 24, 60));
  track.events.push_back(controlEvent(0x19, 24, 0xA1, {1, 2}));
  track.endTick = 24;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// THE VELOCITY CASE. Three notes on consecutive bytes, each with a different user-set velocity.
//   0x10 A5 05   SetOctave 5  (2 bytes)
//   0x12 <C5>    C5, 24 ticks
//   0x13 <D5>    D5, 24 ticks
//   0x14 <E5>    E5, 24 ticks
Sequence makeVelocitySequence() {
  Sequence seq;
  seq.ppqn = 48;
  seq.offset = 0;
  seq.vma = 0x80100000;
  seq.size = 0x10;
  seq.length = 0x20;
  seq.trackBits = 1;
  Track track;
  track.offset = 0x10;
  track.events.push_back(controlEvent(0x10, 0, 0xA5, {5}));
  track.events.push_back(noteEvent(0x12, 0, 0, 24, 60));
  track.events.push_back(noteEvent(0x13, 24, 2, 24, 62));
  track.events.push_back(noteEvent(0x14, 48, 4, 24, 64));
  track.endTick = 72;
  seq.tracks.push_back(std::move(track));
  return seq;
}

}  // namespace

int main() {
  using akseq::edit::insertControlEventBytes;
  using akseq::edit::moveControlEventToTick;

  std::printf("edit_shift: length-changing and reordering edit invariants\n");

  // ---- CORE-04: a successful insert moves the loop pair with the bytes --------------------------------
  {
    std::printf("[1] an insert before the loop pair shifts loopPoint and loopEnd\n");
    Sequence seq = makeSequence(0x200, 0x10, /*loopPoint=*/0x12, /*loopEnd=*/0x14);
    const std::uint8_t operand = 4;
    const auto result = insertControlEventBytes(seq, 0, 1, 0xA5,
                                                std::span<const std::uint8_t>(&operand, 1),
                                                "SetOctave", nullptr);
    check(result.ok(), "the insert succeeds");
    check(seq.size == 0x202, "the sequence grows by the two-byte span");
    check(seq.length == 0x212, "the length field follows the size");
    check(seq.tracks[0].offset == 0x10, "the track offset before the insertion point is unchanged");
    check(seq.tracks[0].events[0].offset == 0x10, "the event before the insertion point is unchanged");
    check(seq.tracks[0].events[1].offset == 0x12, "the inserted event sits at the insertion point");
    check(seq.tracks[0].events[2].offset == 0x14, "the split event moved by the span");
    check(seq.tracks[0].loopPoint == 0x14, "the loop start byte offset moved by the span (CORE-04)");
    check(seq.tracks[0].loopEnd == 0x16, "the loop end byte offset moved by the span (CORE-04)");
  }

  // ---- CORE-03: a refused insert leaves the model untouched -------------------------------------------
  {
    std::printf("[2] a size-field overflow refuses BEFORE mutating the model\n");
    Sequence seq = makeSequence(0xFFFE, 0x10, /*loopPoint=*/0x12, /*loopEnd=*/0x14);
    const std::uint8_t operands[3] = {1, 2, 3};
    const auto result = insertControlEventBytes(seq, 0, 1, 0xA5,
                                                std::span<const std::uint8_t>(operands, 3),
                                                "SetOctave", nullptr);
    check(!result.ok(), "the insert is refused when 0xFFFE + a four-byte span exceeds 0xFFFF");
    // THE NEGATIVE CONTROL: on the old code every one of these had already been shifted by +4 before the
    // size check failed. A test that only checked `!result.ok()` would have passed on the broken code.
    check(seq.size == 0xFFFE, "the size field is unchanged");
    check(seq.length == 0xFFFE + 0x10u, "the length field is unchanged");
    check(seq.tracks[0].offset == 0x10, "the track offset is unchanged");
    check(seq.tracks[0].events[0].offset == 0x10, "the first event offset is unchanged");
    check(seq.tracks[0].events[1].offset == 0x12, "the second event offset is unchanged");
    check(seq.tracks[0].events.size() == 2, "no event was inserted");
    check(seq.tracks[0].loopPoint == 0x12, "the loop start byte offset is unchanged");
    check(seq.tracks[0].loopEnd == 0x14, "the loop end byte offset is unchanged");
  }

  // ---- APPENDING AT THE END OF A TRACK, PAST A MULTI-BYTE LAST EVENT (2026-11-03 audit) ---------------
  {
    std::printf("[3] appending a control event starts past the last event's operands\n");
    Sequence seq = makeAppendSequence();
    check(akseq::codec::akao::encode(seq).ok(), "the append case starts from an encodable model");

    const std::uint8_t operand = 5;
    const auto result = insertControlEventBytes(
        seq, 0, seq.tracks[0].events.size(), 0xA5, std::span<const std::uint8_t>(&operand, 1),
        "SetOctave", nullptr);
    check(result.ok(), "the append succeeds");
    check(result.ok() && result.value.offset == 0x1C,
          "the appended event starts after the three-byte last event (0x19 + 1 + 2), not at 0x1A");
    check(seq.tracks[0].events.back().offset == 0x1C,
          "the appended event is the track's last byte range");
    check(seq.tracks[0].events[2].offset == 0x19, "the multi-byte last event did not move");
    check(seq.tracks[0].events[2].operandBytes == 2, "the multi-byte last event's width is unchanged");
    check(seq.size == 0x0E, "the sequence grows by the appended two-byte span");
    check(seq.length == 0x1E, "the length field follows the size");
    const auto encoded = akseq::codec::akao::encode(seq);
    check(encoded.ok(), "the model encodes after the append (no byte is claimed twice)");
    if (encoded.ok()) {
      check(encoded.value.size() == 0x1E, "the encoded image has the model's length");
      check(encoded.value[0x1C] == 0xA5, "the appended opcode is written at its own byte");
      check(encoded.value[0x1D] == 5, "the appended operand is written after it");
      check(encoded.value[0x1B] == 0x02, "the previous event's last operand survives the append");
    }
  }

  // ---- MOVING A CONTROL EVENT MUST MOVE ITS BYTES (2026-11-03 audit) ---------------------------------
  {
    std::printf("[4] moveControlEventToTick keeps offsets monotonic and the encoder follows\n");
    Sequence seq = makeMoveSequence();
    check(akseq::codec::akao::encode(seq).ok(), "the move case starts from an encodable model");

    const auto moved = moveControlEventToTick(seq, 0, 0x1B, 48);
    check(moved.ok(), "the control event moves to tick 48");
    check(moved.ok() && moved.value.tickBefore == 24, "the edit reports where the event came from");
    check(moved.ok() && moved.value.tickAfter == 48, "the event snapped to the note boundary at tick 48");

    auto& events = seq.tracks[0].events;
    check(events.size() == 6, "the move neither adds nor removes an event");
    check(events[3].category == Category::Note && events[3].opcode == noteByte(2, 24),
          "D5 slid into the two bytes the move vacated");
    check(events[3].offset == 0x1B, "D5's byte offset moved with it");
    check(events[4].opcode == 0xA1 && events[4].operand == 7,
          "the moved event is in its new vector position");
    check(events[4].offset == 0x1C, "the moved event's byte offset is its NEW position, not its old one");
    check(events[4].tick == 48, "the moved event carries its new tick");
    check(events[5].offset == 0x1E, "the event after the target keeps its byte offset");

    // The offsets the encoder will use are strictly increasing by each event's own width.
    const auto derivable = akseq::codec::akao::checkDerivable(seq);
    check(derivable.ok() && derivable.value,
          "the track's event offsets are strictly monotonic by width after the move");

    const auto encoded = akseq::codec::akao::encode(seq);
    check(encoded.ok(), "the moved model encodes");
    if (encoded.ok()) {
      // THE BUG: on the old code these two bytes were 0xA1 0x07 - the event written at its PRE-MOVE offset.
      check(encoded.value[0x1C] == 0xA1, "the encoder writes the moved opcode at the NEW byte");
      check(encoded.value[0x1D] == 0x07, "the encoder writes the moved operand at the NEW byte + 1");
      check(encoded.value[0x1B] == noteByte(2, 24),
            "the OLD byte now carries the note that slid into it");
    }

    // A length-changing edit on top of the move must find consistent offsets and encode cleanly.
    std::vector<akseq::edit::Shift> shifts;
    const auto inserted = akseq::edit::insertNote(seq, 0, 3, 67, &shifts);
    check(inserted.ok(), "insertNote succeeds after the move");
    check(shifts.size() == 1 && shifts[0].at == 0x1B && shifts[0].delta == 1,
          "the insert reports the byte it opened");
    check(akseq::codec::akao::encode(seq).ok(),
          "the model encodes after the insert that followed the move");

    const auto deleted = akseq::edit::deleteNote(seq, 0, 3, &shifts);
    check(deleted.ok(), "deleteNote succeeds after the move");
    check(akseq::codec::akao::encode(seq).ok(),
          "the model encodes after the delete that followed the move");
    check(seq.tracks[0].events[4].offset == 0x1C, "the moved event is back at its post-move offset");
  }

  // ---- A BRANCH OR COUNTED LOOP BETWEEN OLD AND NEW POSITIONS REFUSES THE MOVE -----------------------
  {
    std::printf("[5] a branch or counted loop between old and new positions refuses the reorder\n");
    Sequence seq = makeMoveSequence();
    seq.tracks[0].events[4].opcode = 0xC8;  // marker at tick 24, between old (24) and new (48)
    const auto moved = moveControlEventToTick(seq, 0, 0x1B, 48);
    check(!moved.ok(), "the move is refused when a branch/loop marker lies between the two positions");
    check(seq.tracks[0].events[3].offset == 0x1B, "the refused move did not reorder anything");

    // A marker elsewhere on the track is not crossed by this length-preserving reorder and must not refuse.
    Sequence allowed = makeMoveSequence();
    allowed.tracks[0].events[0].opcode = 0xC8;  // marker at tick 0, outside the 24..48 span
    const auto accepted = moveControlEventToTick(allowed, 0, 0x1B, 48);
    check(accepted.ok(), "a marker elsewhere on the track does not refuse the move");
  }

  // ---- THE VELOCITY TABLE FOLLOWS EVERY BYTE SHIFT (2026-11-03 audit) --------------------------------
  {
    std::printf("[6] NoteVelocities stay attached across length-changing edits\n");
    Sequence seq = makeVelocitySequence();
    akseq::edit::NoteVelocities velocities;
    velocities.set(0, 0x12, 100);  // C5
    velocities.set(0, 0x13, 80);   // D5
    velocities.set(0, 0x14, 60);   // E5
    std::vector<akseq::edit::Shift> shifts;

    // insertNote before D5: every byte from D5's offset on moves one byte later.
    const auto inserted = akseq::edit::insertNote(seq, 0, 2, 67, &shifts);
    check(inserted.ok(), "insertNote succeeds");
    velocities.applyShifts(shifts);
    check(velocities.get(0, 0x12) == 100, "the note before the insertion keeps its velocity");
    check(velocities.get(0, 0x14) == 80, "the note after the insertion followed its byte offset");
    check(velocities.get(0, 0x15) == 60, "every later note followed its byte offset");
    check(velocities.size() == 3, "the insert invented or lost no velocity entry");

    // deleteNote: the inserted note's byte goes away again and the others slide back. A FRESH shift list:
    // each edit reports only its own shift, and applying an old one again would move the table twice.
    shifts.clear();
    const auto removed = akseq::edit::deleteNote(seq, 0, 2, &shifts);
    check(removed.ok(), "deleteNote succeeds");
    velocities.applyShifts(shifts);
    check(velocities.get(0, 0x13) == 80, "the note after the deletion followed its byte offset");
    check(velocities.get(0, 0x14) == 60, "every later note followed the deletion");
    check(velocities.size() == 3, "the delete invented or lost no velocity entry");

    // setNoteKeyAcrossOctaves inserts TWO control events (set, then restore) around the note.
    shifts.clear();
    const auto rekeyed = akseq::edit::setNoteKeyAcrossOctaves(seq, 0, 2, 73, &shifts);
    check(rekeyed.ok(), "setNoteKeyAcrossOctaves succeeds");
    velocities.applyShifts(shifts);
    check(velocities.get(0, 0x12) == 100, "the note before the octave insert keeps its velocity");
    check(velocities.get(0, 0x15) == 80, "the re-keyed note kept its velocity at its new offset");
    check(velocities.get(0, 0x18) == 60, "the later note followed both octave inserts");
    check(seq.tracks[0].events[3].offset == 0x15, "the re-keyed note is where the table says it is");

    // deleteControlEvent removes a two-byte control event and slides everything after it down.
    shifts.clear();
    const auto dropped = akseq::edit::deleteControlEvent(seq, 0, 0x13, &shifts);
    check(dropped.ok(), "deleteControlEvent succeeds");
    velocities.applyShifts(shifts);
    check(velocities.get(0, 0x13) == 80, "the note followed the deleted control event's bytes");
    check(velocities.get(0, 0x16) == 60, "the later note followed the deleted control event");
    check(velocities.size() == 3, "deleting a control event did not touch the velocity table");

    // The DELETED NOTE'S OWN ENTRY must go with its bytes, or the next note to land at that offset
    // inherits a velocity the user never set for it.
    shifts.clear();
    const auto deletedNote = akseq::edit::deleteNote(seq, 0, 2, &shifts);
    check(deletedNote.ok(), "deleteNote of a note that has a velocity succeeds");
    velocities.applyShifts(shifts);
    check(velocities.get(0, 0x13) == akseq::edit::NoteVelocities::kDefault,
          "the deleted note's velocity entry is dropped with its bytes");
    check(velocities.get(0, 0x15) == 60, "the later note followed the deletion");
    check(velocities.size() == 2, "the deleted note's entry is gone");
  }

  std::printf("edit_shift: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
