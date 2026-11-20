// Tests for note editing on SOURCE-BYTE documents (docs/158; the user's 2026-11-07 ruling that imported music is
// always editable as the output music).
//
// What is pinned: a move keeps the duration and moves the note plus its ties while every other event keeps its
// absolute tick; a move is bounded by musical reality (neighbouring notes) and reports the achieved distance; a
// key edit shifts the note byte by the semitone delta; a duration edit re-anchors the ties and clamps to the room;
// delete frees a silent gap; split and insert keep the model ordered (insert grows the timeline); branch targets
// survive an insertion; transpose skips out-of-range notes; and every operation leaves the track tick-ordered.
//
// Fixture-free: the source model is built in the test.

#include "akseq/edit/source_notes.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/song_edit.h"  // the public gesture primitives the dispatch must route by driver

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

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

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;

Event makeNote(std::int32_t tick, std::int32_t span, int key, std::uint32_t offset) {
  Event note;
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.opcode = static_cast<std::uint8_t>(0x80 + key - 24);
  note.key = key;
  note.tick = tick;
  note.duration = span;
  note.deltaTime = span;
  note.offset = offset;
  note.raw[0] = note.opcode;
  return note;
}

Sequence makeSequence() {
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::NinSnes;
  Track track;
  track.endTick = 120;
  track.events.push_back(makeNote(0, 24, 60, 0x100));
  track.events.push_back(makeNote(48, 24, 64, 0x110));
  track.events.push_back(makeNote(96, 24, 60, 0x120));
  sequence.tracks = {track};
  return sequence;
}

std::size_t findNoteAt(const Sequence& sequence, std::size_t trackIndex, std::int32_t tick) {
  for (std::size_t i = 0; i < sequence.tracks[trackIndex].events.size(); ++i) {
    const Event& event = sequence.tracks[trackIndex].events[i];
    if (event.category == Category::Note && event.tick == tick) return i;
  }
  return static_cast<std::size_t>(-1);
}

bool tickOrdered(const Sequence& sequence, std::size_t trackIndex) {
  std::int32_t last = 0;
  for (const Event& event : sequence.tracks[trackIndex].events) {
    if (event.tick < last) return false;
    last = event.tick;
  }
  return true;
}

std::size_t countEvents(const Sequence& sequence, std::size_t trackIndex, Category category) {
  std::size_t count = 0;
  for (const Event& event : sequence.tracks[trackIndex].events) {
    if (event.category == category) ++count;
  }
  return count;
}

}  // namespace

int main() {
  using namespace akseq::edit;

  std::printf("== source notes: the driver predicate ==\n");
  {
    Sequence source = makeSequence();
    check(isSourceByteDocument(source), "predicate: an N-SPC model is a source-byte document");
    Sequence akao = makeSequence();
    akao.driver = SourceDriver::Akao;
    check(!isSourceByteDocument(akao), "predicate: an AKAO model is not");
  }

  std::printf("== source notes: move holds the end, bounds, achieved distance ==\n");
  {
    Sequence sequence = makeSequence();
    const std::size_t index = findNoteAt(sequence, 0, 48);
    const SourceNoteResult moved = moveSourceNote(sequence, 0, index, 60);
    check(moved.ok() && moved.movedTicks == 12, "move: the note start moved +12 ticks: " + moved.detail);
    const std::size_t now = findNoteAt(sequence, 0, 60);
    check(now != static_cast<std::size_t>(-1), "move: the note is at tick 60");
    check(sequence.tracks[0].events[now].duration == 12 &&
              sequence.tracks[0].events[now].tick + sequence.tracks[0].events[now].duration == 72,
          "move: the written duration absorbs the shift, so the note's END is unchanged (60+12 = 48+24)");
    check(findNoteAt(sequence, 0, 0) != static_cast<std::size_t>(-1) &&
              findNoteAt(sequence, 0, 96) != static_cast<std::size_t>(-1),
          "move: the other notes keep their absolute ticks");
    check(tickOrdered(sequence, 0), "move: the track stays tick-ordered");
  }
  {
    Sequence sequence = makeSequence();
    const std::size_t index = findNoteAt(sequence, 0, 48);
    const SourceNoteResult moved = moveSourceNote(sequence, 0, index, 12);
    check(moved.ok() && moved.movedTicks == -36, "move: a start inside the previous note shortens it");
    const std::size_t now = findNoteAt(sequence, 0, 12);
    check(now != static_cast<std::size_t>(-1) &&
              sequence.tracks[0].events[now].duration == 60 &&
              sequence.tracks[0].events[now].tick + sequence.tracks[0].events[now].duration == 72,
          "move: the moved note keeps its end (12+60 = 72)");
    check(sequence.tracks[0].events[0].duration == 12,
          "move: the previous note is shortened to end where the moved note starts");
  }
  {
    Sequence sequence = makeSequence();
    const std::size_t index = findNoteAt(sequence, 0, 48);
    const SourceNoteResult moved = moveSourceNote(sequence, 0, index, 90);
    check(moved.ok() && moved.movedTicks == 23, "move: a start past the note's end is clamped to end-1");
    check(findNoteAt(sequence, 0, 71) != static_cast<std::size_t>(-1),
          "move: the clamped note sits at tick 71 and is one tick long");
  }
  {
    // CONTIGUOUS NOTES - the real song case that used to refuse: the middle note of 0/24/48 moves later.
    Sequence sequence = makeSequence();
    sequence.tracks[0].events = {makeNote(0, 24, 60, 1), makeNote(24, 24, 62, 2), makeNote(48, 24, 64, 3)};
    const std::size_t index = findNoteAt(sequence, 0, 24);
    const SourceNoteResult moved = moveSourceNote(sequence, 0, index, 30);
    check(moved.ok() && moved.movedTicks == 6,
          "move: a contiguous middle note can now move later (the previous 'keep duration' rule refused it)");
    const std::size_t now = findNoteAt(sequence, 0, 30);
    check(now != static_cast<std::size_t>(-1) && sequence.tracks[0].events[now].duration == 18 &&
              sequence.tracks[0].events[now].tick + sequence.tracks[0].events[now].duration == 48,
          "move: its end stays at 48, so the following note at 48 does not move");
    check(findNoteAt(sequence, 0, 48) != static_cast<std::size_t>(-1),
          "move: the following note keeps its tick");
  }
  std::printf("== source notes: key, duration, ties ==\n");
  {
    Sequence sequence = makeSequence();
    const std::size_t index = findNoteAt(sequence, 0, 48);
    const SourceNoteResult key = setSourceNoteKey(sequence, 0, index, 72);
    check(key.ok() && sequence.tracks[0].events[index].key == 72 &&
              sequence.tracks[0].events[index].opcode == static_cast<std::uint8_t>(0x80 + 72 - 24),
          "key: the key and the note byte move by the same semitone delta");
  }
  {
    Sequence sequence = makeSequence();
    sequence.tracks[0].events[1] = makeNote(48, 24, 90, 2);  // opcode 0xC2
    const std::size_t index = findNoteAt(sequence, 0, 48);
    const SourceNoteResult key = setSourceNoteKey(sequence, 0, index, 102);
    check(!key.ok() && key.detail.find("range") != std::string::npos,
          "key: a target outside the driver's note range is refused");
  }
  {
    Sequence sequence = makeSequence();
    const std::size_t index = findNoteAt(sequence, 0, 48);
    const SourceNoteResult duration = setSourceNoteDuration(sequence, 0, index, 12);
    check(duration.ok() && sequence.tracks[0].events[index].duration == 12,
          "duration: a shorter duration is applied");
    const SourceNoteResult clamped = setSourceNoteDuration(sequence, 0, index, 100);
    check(clamped.ok() && sequence.tracks[0].events[index].duration == 48,
          "duration: growth is clamped to the room before the next note");
  }
  {
    Sequence sequence = makeSequence();
    // give the first note a tie that continues it
    Event tie;
    tie.category = Category::Tie;
    tie.mnemonic = "Tie";
    tie.opcode = 0xC6;
    tie.tick = 24;
    tie.duration = 12;
    tie.deltaTime = 12;
    tie.offset = 0x101;
    sequence.tracks[0].events.insert(sequence.tracks[0].events.begin() + 1, tie);
    const SourceNoteResult duration = setSourceNoteDuration(sequence, 0, 0, 6);
    check(duration.ok(), "ties: a duration edit on a tied note succeeds: " + duration.detail);
    check(sequence.tracks[0].events[1].category == Category::Tie &&
              sequence.tracks[0].events[1].tick == 6,
          "ties: the tie is re-anchored to the new note end");
  }

  std::printf("== source notes: delete, split, insert, transpose ==\n");
  {
    Sequence sequence = makeSequence();
    const std::size_t index = findNoteAt(sequence, 0, 48);
    const SourceNoteResult deleted = deleteSourceNote(sequence, 0, index);
    check(deleted.ok() && countEvents(sequence, 0, Category::Note) == 2,
          "delete: the note is removed");
    check(findNoteAt(sequence, 0, 96) != static_cast<std::size_t>(-1),
          "delete: the later note keeps its absolute tick (the gap is silent)");
  }
  {
    Sequence sequence = makeSequence();
    const SourceNoteResult split = splitSourceNote(sequence, 0, 0, 12);
    check(split.ok() && countEvents(sequence, 0, Category::Note) == 4,
          "split: the note becomes two notes");
    check(findNoteAt(sequence, 0, 0) != static_cast<std::size_t>(-1) &&
              findNoteAt(sequence, 0, 12) != static_cast<std::size_t>(-1),
          "split: the head and tail sit at their ticks");
    check(findNoteAt(sequence, 0, 48) != static_cast<std::size_t>(-1),
          "split: no other event moved");
  }
  {
    Sequence sequence = makeSequence();
    const SourceNoteResult inserted = insertSourceNote(sequence, 0, 0, 67, 24, 12);
    check(inserted.ok() && countEvents(sequence, 0, Category::Note) == 4,
          "insert: the new note is in the track");
    check(findNoteAt(sequence, 0, 24) != static_cast<std::size_t>(-1),
          "insert: the new note sits at the requested tick");
    check(findNoteAt(sequence, 0, 60) != static_cast<std::size_t>(-1) &&
              findNoteAt(sequence, 0, 108) != static_cast<std::size_t>(-1),
          "insert: the timeline grows, so later notes shift by the inserted duration");
    check(tickOrdered(sequence, 0), "insert: the track stays tick-ordered");
  }
  {
    // Branch indices survive an insertion (a NES loop edge points at its LoopStart by event index).
    Sequence sequence;
    sequence.ppqn = 48;
    sequence.driver = SourceDriver::Nes;
    Track track;
    track.endTick = 96;
    track.events.push_back(makeNote(0, 24, 60, 10));
    Event start;
    start.category = Category::Loop;
    start.mnemonic = "LoopStart";
    start.tick = 24;
    start.offset = 11;
    track.events.push_back(start);
    track.events.push_back(makeNote(48, 24, 62, 12));
    Event end;
    end.category = Category::Loop;
    end.mnemonic = "LoopUntil";
    end.tick = 72;
    end.operand = 2;
    end.target = 1;  // the LoopStart's event index
    end.offset = 13;
    track.events.push_back(end);
    sequence.tracks = {track};
    const SourceNoteResult inserted = insertSourceNote(sequence, 0, 0, 64, 0, 12);
    check(inserted.ok(), "branches: the insertion succeeds across loop edges: " + inserted.detail);
    std::size_t loopStartIndex = static_cast<std::size_t>(-1);
    std::uint32_t loopTarget = 0;
    for (std::size_t i = 0; i < sequence.tracks[0].events.size(); ++i) {
      const Event& event = sequence.tracks[0].events[i];
      if (event.mnemonic != nullptr && std::string(event.mnemonic) == "LoopStart") loopStartIndex = i;
      if (event.mnemonic != nullptr && std::string(event.mnemonic) == "LoopUntil") loopTarget = event.target;
    }
    check(loopStartIndex != static_cast<std::size_t>(-1) && loopTarget == loopStartIndex,
          "branches: the loop edge still points at its LoopStart after the insertion");
  }
  {
    Sequence sequence = makeSequence();
    std::size_t skipped = 0;
    const std::size_t moved = transposeSourceNotes(sequence, 0, 2, &skipped);
    check(moved == 3 && skipped == 0, "transpose: every note moves");
    check(sequence.tracks[0].events[0].key == 62, "transpose: the key follows the semitones");
  }
  {
    Sequence sequence = makeSequence();
    sequence.tracks[0].events[2] = makeNote(96, 24, 90, 3);  // opcode 0xC2
    std::size_t skipped = 0;
    const std::size_t moved = transposeSourceNotes(sequence, -1, 12, &skipped);
    check(moved == 2 && skipped == 1, "transpose: a note that would leave the range is skipped and counted");
  }
  // THE SUZUKI DIALECT (docs/134, docs/189 189.10.3): the note byte is durationIndex*14 + noteIndex, and the old AKAO
  // law skipped everything below $80. These synthetic cases pin the dialect law without a fixture.
  {
    Sequence sequence;
    sequence.ppqn = 48;
    sequence.driver = SourceDriver::SuzukiSnes;
    Track track;
    track.voiceKind = akseq::codec::akao::VoiceKind::Melodic;
    track.endTick = 48;
    Event note;
    note.category = Category::Note;
    note.mnemonic = "Note";
    note.opcode = static_cast<std::uint8_t>(2 * 14 + 7);  // durationIndex 2, noteIndex 7
    note.raw[0] = note.opcode;
    note.key = 6 * 12 + 7;  // octave 6, index 7 = 79
    note.tick = 0;
    note.duration = 24;
    note.deltaTime = 24;
    track.events.push_back(note);
    sequence.tracks = {track};
    std::size_t skipped = 0;
    const std::size_t moved = transposeSourceNotes(sequence, 0, 2, &skipped);
    const Event& edited = sequence.tracks[0].events[0];
    check(moved == 1 && skipped == 0,
          "transpose suzuki: a melodic note below $80 moves (the AKAO law skipped it)");
    check(edited.opcode == static_cast<std::uint8_t>(2 * 14 + 9) && edited.raw[0] == edited.opcode &&
              edited.key == 6 * 12 + 9,
          "transpose suzuki: the note INDEX moves inside its duration group and the key follows");
  }
  {
    Sequence sequence;
    sequence.ppqn = 48;
    sequence.driver = SourceDriver::SuzukiSnes;
    Track track;
    track.voiceKind = akseq::codec::akao::VoiceKind::Melodic;
    Event note;
    note.category = Category::Note;
    note.mnemonic = "Note";
    note.opcode = static_cast<std::uint8_t>(2 * 14 + 9);  // noteIndex 9
    note.raw[0] = note.opcode;
    note.key = 6 * 12 + 9;
    note.duration = 24;
    note.deltaTime = 24;
    track.events.push_back(note);
    sequence.tracks = {track};
    std::size_t skipped = 0;
    const std::size_t moved = transposeSourceNotes(sequence, 0, 6, &skipped);  // 9 + 6 > 11
    check(moved == 0 && skipped == 1,
          "transpose suzuki: a note crossing its octave boundary is skipped and counted, never guessed");
    check(sequence.tracks[0].events[0].opcode == static_cast<std::uint8_t>(2 * 14 + 9) &&
              sequence.tracks[0].events[0].key == 6 * 12 + 9,
          "transpose suzuki: the skipped note is left exactly as it was");
  }
  {
    Sequence sequence;
    sequence.ppqn = 48;
    sequence.driver = SourceDriver::SuzukiSnes;
    Track track;
    track.voiceKind = akseq::codec::akao::VoiceKind::Percussion;
    Event note;
    note.category = Category::Note;
    note.mnemonic = "Percussion";
    note.opcode = static_cast<std::uint8_t>(2 * 14 + 3);
    note.raw[0] = note.opcode;
    note.key = 60 + 3;  // the percussion key space is a fixed kit row
    note.duration = 24;
    note.deltaTime = 24;
    track.events.push_back(note);
    sequence.tracks = {track};
    std::size_t skipped = 0;
    const std::size_t moved = transposeSourceNotes(sequence, 0, 2, &skipped);
    check(moved == 0 && skipped == 1,
          "transpose suzuki: percussion notes are a fixed kit row and are skipped, counted");
  }

  // ---- THE DRIVER DISPATCH: EVERY INPUT FAMILY, EVERY GESTURE (2026-11-20 input-driver audit) ----
  //
  // The owner's report was "cannot move: insertControlEventBytes: this document is written in its source
  // driver's own bytes, not AKAO's, so the AKAO byte editor cannot edit it" — a note drag on an imported song.
  // The sentence came from the AKAO byte editor being reached by a source-byte document; the 2026-11-12 guard
  // that produced it made every imported song's effects read-only, and it was reached because
  // `isSourceByteDocument` listed three families by name and Lufia had been forgotten.
  //
  // This block walks EVERY SourceDriver through the PUBLIC primitives the gestures reach and pins three things:
  // the predicate covers every non-AKAO family; a source document's gesture edits its own model and reports
  // success; and no family can produce the retired sentence (which no longer exists in the source).
  {
    struct Family {
      SourceDriver driver;
      std::uint8_t noteOpcode;  // a note byte the family really decodes to
      int noteKey;              // what that byte means
      std::uint8_t controlOpcode;
      std::uint8_t controlBytes;  // operands on the control command (Lufia's carry a length first)
      std::uint8_t controlRaw0;
      int semitones;  // the pitch distance this family's note byte can carry in one edit
      bool canAddEffect;
    };
    const Family families[] = {
        {SourceDriver::NinSnes, 0xB0, 60, 0xED, 1, 64, 12, true},     // $80 + (60 - 24); $ED volume
        {SourceDriver::SuzukiSnes, 0x59, 79, 0xE2, 1, 64, 2, true},  // durIndex 6, noteIndex 5; $E2 volume
        {SourceDriver::LufiaSnes, 0x3C, 60, 0xF1, 2, 12, 12, false}, // a long note: the byte IS the key; $F1 vol
        {SourceDriver::Nes, 0x30, 60, 0xA3, 1, 64, 12, false},       // 2A03 stream byte; key is the model pitch
    };
    check(!isSourceByteDocument(Sequence{}),
          "dispatch: a default (AKAO) document is not a source-byte document");
    for (const Family& family : families) {
      Sequence seq;
      seq.ppqn = 48;
      seq.driver = family.driver;
      Track track;
      track.voiceKind = akseq::codec::akao::VoiceKind::Melodic;
      track.endTick = 48;
      Event control;
      control.offset = 0x20;
      control.opcode = family.controlOpcode;
      control.operandBytes = family.controlBytes;
      control.raw = {family.controlRaw0, 0, 0};
      control.operand = family.controlRaw0;
      control.category = Category::Control;
      control.mnemonic = "Volume";
      control.tick = 0;
      Event note;
      note.offset = 0x30;
      note.category = Category::Note;
      note.mnemonic = "Note";
      note.opcode = family.noteOpcode;
      note.raw[0] = family.noteOpcode;
      note.key = family.noteKey;
      note.tick = 24;
      note.duration = 24;
      note.deltaTime = 24;
      track.events.push_back(control);
      track.events.push_back(note);
      seq.tracks = {track};

      check(isSourceByteDocument(seq),
            "dispatch: driver " + std::to_string(static_cast<int>(family.driver)) +
                " is a source-byte document");

      std::vector<akseq::edit::Shift> shifts;
      // THE VALUE EDIT writes the dialect's own value byte (Lufia's commands carry a length first, so the value
      // is its LAST byte; N-SPC/Suzuki/NES write their only operand).
      const auto operand = setControlEventOperand(seq, 0, 0x20, 0, 42);
      const std::size_t valueByte = family.driver == SourceDriver::LufiaSnes ? 1 : 0;
      check(operand.ok() && seq.tracks[0].events[0].raw[valueByte] == 42,
            "dispatch: a value edit lands in the dialect's own operand byte (driver " +
                std::to_string(static_cast<int>(family.driver)) + ")");
      // THE MOVE changes the model's tick and nothing else.
      const auto moved = moveControlEventToTick(seq, 0, 0x20, 24);
      check(moved.ok() && seq.tracks[0].events[0].tick == 24,
            "dispatch: an effect-node drag moves the command's model tick (driver " +
                std::to_string(static_cast<int>(family.driver)) + ")");
      // THE DELETE removes the command from the model.
      const auto dropped = deleteControlEvent(seq, 0, 0x20, &shifts);
      check(dropped.ok() && seq.tracks[0].events.size() == 1,
            "dispatch: deleting an effect node removes its command (driver " +
                std::to_string(static_cast<int>(family.driver)) + ")");
      // THE PITCH GESTURE the owner's report came from: a model-field key edit that needs no AKAO octave event.
      const int targetKey = family.noteKey + family.semitones;
      const auto keyed = setNoteKeyAcrossOctaves(seq, 0, 0, targetKey, &shifts);
      check(keyed.ok() && seq.tracks[0].events[0].key == targetKey,
            "dispatch: a pitch drag edits the model key (driver " +
                std::to_string(static_cast<int>(family.driver)) + ")");
      // THE INSERT: the dialect's own command where the family has a wired table, a NAMED refusal otherwise —
      // never the retired sentence.
      Sequence insertable = seq;
      const std::uint8_t operands[1] = {9};
      const auto added = insertControlEventBytes(insertable, 0, 0, 0xA3, operands, "Volume", &shifts);
      check(added.ok() == family.canAddEffect,
            "dispatch: a command insert answers for its own dialect (driver " +
                std::to_string(static_cast<int>(family.driver)) + ")");
      if (!added.ok()) {
        check(!added.error.detail.empty() &&
                  added.error.detail.find("source driver's own bytes") == std::string::npos,
              "dispatch: the refusal for a family without the command names the command, not the source");
      }
    }
    // THE AKAO DOCUMENT KEEPS THE BYTE EDITOR: the dispatch must not send its gestures down the model path.
    Sequence akao;
    akao.ppqn = 48;
    akao.driver = SourceDriver::Akao;
    Track akaoTrack;
    Event akaoControl;
    akaoControl.category = Category::Control;
    akaoControl.opcode = 0xA3;
    akaoControl.operandBytes = 1;
    akaoControl.raw = {64, 0, 0};
    akaoControl.offset = 0x20;
    akaoTrack.events.push_back(akaoControl);
    akao.tracks = {akaoTrack};
    std::vector<akseq::edit::Shift> akaoShifts;
    const auto akaoOperand = setControlEventOperand(akao, 0, 0x20, 0, 42);
    check(akaoOperand.ok() && akao.tracks[0].events[0].raw[0] == 42,
          "dispatch: an AKAO document still takes the AKAO byte editor");
  }

  std::printf("source notes: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
