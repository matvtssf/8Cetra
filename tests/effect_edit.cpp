// Akao Sequencer - the effect rack's node edits (2026-10-20).
//
// Fixture-free: synthetic sequences in, edited sequences out. The effect rack's drag/delete/field gestures are
// three core primitives, and what they must NOT do is the point of these checks:
//
//   * MOVE snaps to a note-boundary tick (a control event cannot occupy a mid-note tick in a delta stream),
//     reorders the event to that boundary, and leaves every other event's tick untouched;
//   * DELETE is a length-changing edit: every later offset, branch destination and loop point shifts by the
//     event's width, and a branch that targets the removed bytes refuses the delete;
//   * setControlEventOperand writes one operand byte and keeps the decoder's convenience fields in step, and
//     refuses an operand that the event does not have.
//
// The rack's own UI gestures are checked separately in `--selftest-ui` (the wiring), because a core primitive
// that works when driven directly is not the same claim as a drag that is connected to it.

#include "akseq/edit/song_edit.h"

#include <cstdio>
#include <string>
#include <vector>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::edit::Shift;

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

Event noteEvent(std::int32_t tick, std::int32_t delta, std::uint32_t offset) {
  Event e;
  e.offset = offset;
  e.opcode = 0x60;  // a note byte: pitch class 8, duration index 8
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.deltaTime = delta;
  e.duration = delta;
  e.key = 60;
  return e;
}

Event control(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, int operands, int first,
              int second, const char* mnemonic = "Control") {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = static_cast<std::uint8_t>(operands);
  e.category = Category::Control;
  e.mnemonic = mnemonic;
  e.tick = tick;
  e.raw[0] = static_cast<std::uint8_t>(first);
  e.raw[1] = static_cast<std::uint8_t>(second);
  if (operands == 1) {
    e.operand = first;
    e.signedOperand = static_cast<std::int8_t>(first);
  } else if (operands == 2) {
    const std::uint16_t v = static_cast<std::uint16_t>(first | (second << 8));
    e.operand = v;
    e.signedOperand = static_cast<std::int16_t>(v);
  } else {
    e.operand = first;
    e.signedOperand = static_cast<std::int16_t>(second);
  }
  return e;
}

Event branch(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, std::uint32_t target) {
  Event e = control(opcode, tick, offset, 0, 0, 0, "Loop");
  e.category = Category::Loop;
  e.target = target;
  return e;
}

Sequence song() {
  Sequence seq;
  seq.ppqn = 48;
  seq.size = 0x200;
  seq.length = 0x210;
  seq.tracks.resize(1);
  return seq;
}

// One track: notes at 0/24/48 (each 24 ticks) and a two-byte control at tick 0, offset 0x12.
// The offsets are MONOTONIC in stream order, because that is the invariant a length-changing edit and the
// export rely on: a later event's byte always sits after an earlier one.
Sequence withControl() {
  Sequence seq = song();
  Track& t = seq.tracks[0];
  t.offset = 0x10;
  t.events.push_back(noteEvent(0, 24, 0x10));
  t.events.push_back(control(0xAB, 0, 0x11, 2, 48, 100, "PanFade"));
  t.events.push_back(noteEvent(24, 24, 0x14));
  t.events.push_back(control(0xAA, 24, 0x15, 1, 64, 0, "Pan"));
  t.events.push_back(noteEvent(48, 24, 0x16));
  t.endTick = 72;
  return seq;
}

}  // namespace

int main() {
  std::printf("effect edits: moving, deleting and retuning the rack's control events\n");

  // --- MOVE: reorder to a note boundary, keep every other tick exactly where it was ------------------
  {
    Sequence seq = withControl();
    auto r = akseq::edit::moveControlEventToTick(seq, 0, 0x11, 24);
    check(r.ok(), "moving a control event to a note boundary succeeds");
    if (r.ok()) {
      check(r.value.tickBefore == 0 && r.value.tickAfter == 24 && r.value.requestedTick == 24,
            "the report names where it was, where it landed and what was asked");
      check(!r.value.deleted && r.value.bytes == 3, "and it is a 3-byte edit that deleted nothing");
    }
    const auto& t = seq.tracks[0];
    check(t.events[0].tick == 0 && t.events[0].category == Category::Note,
          "the note at tick 0 is still first: the control was taken out from after it");
    bool foundMoved = false;
    bool beforeSameTickNote = false;
    for (std::size_t i = 0; i < t.events.size(); ++i) {
      if (t.events[i].offset != 0x11) continue;
      foundMoved = true;
      check(t.events[i].tick == 24, "the moved event carries the snapped tick");
      if (i + 1 < t.events.size()) {
        const Event& next = t.events[i + 1];
        beforeSameTickNote = next.category == Category::Note && next.tick == 24;
      }
    }
    check(foundMoved, "the event is still in the track exactly once");
    check(beforeSameTickNote, "it is placed BEFORE the note on the snapped tick, so the note starts with it");
    std::vector<int> otherTicks;
    for (const Event& e : t.events) {
      if (e.offset != 0x11) otherTicks.push_back(e.tick);
    }
    check(otherTicks == std::vector<int>{0, 24, 24, 48},
          "every other event keeps its tick - a move is not a retime of the track");
    check(t.endTick == 72, "and the track's end is untouched");
  }
  {
    // SNAP: 40 is nearer 48 than 24; a tie at 12 goes to the earlier boundary (0), not the later one.
    Sequence seq = withControl();
    auto r = akseq::edit::moveControlEventToTick(seq, 0, 0x11, 40);
    check(r.ok() && r.value.tickAfter == 48, "a move snaps to the NEAREST boundary (40 -> 48)");
    Sequence tie = withControl();
    auto t = akseq::edit::moveControlEventToTick(tie, 0, 0x11, 12);
    check(t.ok() && t.value.tickAfter == 0, "a tie between two boundaries goes to the earlier one (12 -> 0)");
    Sequence end = withControl();
    auto e = akseq::edit::moveControlEventToTick(end, 0, 0x11, 72);
    check(e.ok() && e.value.tickAfter == 72, "the track's last tick is a legal boundary");
  }
  {
    // Refusals, each for a named reason.
    Sequence seq = withControl();
    auto note = akseq::edit::moveControlEventToTick(seq, 0, 0x10, 24);
    check(!note.ok(), "a NOTE cannot be moved through the control-event gesture (moveNoteStart is its gesture)");
    auto missing = akseq::edit::moveControlEventToTick(seq, 0, 0x3FF, 24);
    check(!missing.ok(), "an offset with no event is refused rather than guessed");
    auto badTrack = akseq::edit::moveControlEventToTick(seq, 9, 0x11, 24);
    check(!badTrack.ok(), "a track that does not exist is refused");
  }

  // --- DELETE: a length-changing edit shifts EVERY later offset, branch and loop point ----------------
  {
    Sequence seq = withControl();
    std::vector<Shift> shifts;
    auto r = akseq::edit::deleteControlEvent(seq, 0, 0x11, &shifts);
    check(r.ok() && r.value.deleted && r.value.bytes == 3, "the 3-byte control is deleted and its width reported");
    check(shifts.size() == 1 && shifts[0].at == 0x11 && shifts[0].delta == -3,
          "the shift is reported for undo and for the export (the preserved bytes must follow the model)");
    check(seq.size == 0x200 - 3, "the sequence's own size field follows the deletion");
    const auto& t = seq.tracks[0];
    check(t.events.size() == 4, "the event is gone from the track");
    check(t.events[0].offset == 0x10, "an event BEFORE the deletion keeps its offset");
    check(t.events[1].offset == 0x11 && t.events[2].offset == 0x12 && t.events[3].offset == 0x13,
          "every event AFTER it moves down by the removed width");
    check(t.events[1].tick == 24 && t.events[2].tick == 24 && t.events[3].tick == 48,
          "and its TICK is unchanged: no time was removed");
    auto again = akseq::edit::deleteControlEvent(seq, 0, 0x11, nullptr);
    check(!again.ok(), "deleting the same offset again is refused (it is not there)");
    Sequence bad = withControl();
    auto noteDel = akseq::edit::deleteControlEvent(bad, 0, 0x10, nullptr);
    check(!noteDel.ok(), "a note cannot be deleted through the control-event gesture");
  }
  {
    // A BRANCH INTO THE REMOVED BYTES refuses, like deleteNote. A branch PAST them shifts with the model.
    Sequence into = withControl();
    into.tracks[0].events.push_back(branch(0xC9, 48, 0x40, 0x12));  // target inside the 0x11..0x13 event
    auto refused = akseq::edit::deleteControlEvent(into, 0, 0x11, nullptr);
    check(!refused.ok(), "a branch that targets the removed bytes refuses the delete instead of retargeting a jump");

    Sequence past = withControl();
    past.tracks[0].events.push_back(branch(0xC9, 48, 0x40, 0x20));
    std::vector<Shift> shifts;
    auto ok = akseq::edit::deleteControlEvent(past, 0, 0x11, &shifts);
    check(ok.ok(), "a branch past the removed bytes still deletes");
    bool targetShifted = false;
    for (const Event& e : past.tracks[0].events) {
      if (e.category == Category::Loop) targetShifted = e.target == 0x20 - 3;
    }
    check(targetShifted, "and the branch destination moves with the bytes it points at (0x20 -> 0x1D)");
  }
  {
    // TWO OFFSETS (a combined Volume point owns a 0xA3 and a 0xA8): descending order is what keeps the
    // second offset valid, because deleting the lower one would move the higher one's byte.
    Sequence seq = song();
    seq.tracks[0].events.push_back(noteEvent(0, 24, 0x10));
    seq.tracks[0].events.push_back(control(0xA3, 0, 0x11, 1, 90, 0, "Volume"));
    seq.tracks[0].events.push_back(control(0xA8, 0, 0x12, 1, 80, 0, "Expression"));
    seq.tracks[0].events.push_back(noteEvent(24, 24, 0x13));
    seq.tracks[0].endTick = 48;
    std::vector<Shift> shifts;
    auto high = akseq::edit::deleteControlEvent(seq, 0, 0x12, &shifts);
    auto low = akseq::edit::deleteControlEvent(seq, 0, 0x11, &shifts);
    check(high.ok() && low.ok(), "both events of a combined point delete when the HIGHER offset goes first");
    check(seq.tracks[0].events.size() == 2, "and only the two notes remain");
  }

  // --- SET OPERAND: one byte, with the decoder's convenience fields kept in step ---------------------
  {
    Sequence seq = withControl();
    auto set = akseq::edit::setControlEventOperand(seq, 0, 0x11, 1, 64);
    check(set.ok(), "setting a fade's target operand succeeds");
    bool found = false;
    for (const Event& e : seq.tracks[0].events) {
      if (e.offset != 0x11) continue;
      found = true;
      check(e.raw[0] == 48 && e.raw[1] == 64, "the operand byte is written and the other is untouched");
      check(e.operand == static_cast<std::int32_t>(48 | (64 << 8)),
            "the decoded convenience `operand` matches what a fresh decode of the new bytes would give");
    }
    check(found, "the event is still there after an operand edit");
    check(seq.size == 0x200, "an operand edit changes no size");
    auto past = akseq::edit::setControlEventOperand(seq, 0, 0x11, 2, 1);
    check(!past.ok(), "an operand index past the event's width is refused");
    auto big = akseq::edit::setControlEventOperand(seq, 0, 0x11, 0, 256);
    check(!big.ok(), "a value that does not fit one byte is refused");
    // A three-operand arm (0xB4): the convenience fields follow the decoder's 3-operand layout.
    Sequence arm = song();
    arm.tracks[0].events.push_back(noteEvent(0, 24, 0x10));
    arm.tracks[0].events.push_back(control(0xB4, 0, 0x11, 3, 2, 5));
    arm.tracks[0].events.back().raw[2] = 6;
    arm.tracks[0].endTick = 24;
    auto setForm = akseq::edit::setControlEventOperand(arm, 0, 0x11, 2, 9);
    check(setForm.ok(), "a three-byte arm's form operand is settable");
    for (const Event& e : arm.tracks[0].events) {
      if (e.offset == 0x11) check(e.raw[2] == 9 && e.operand == 2, "the form byte changes and operand stays raw[0]");
    }
  }

  std::printf("checks: %d passed, %d failed\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
