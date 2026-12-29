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

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/slur_spans.h"

#include <algorithm>
#include <cstdio>
#include <span>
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

// A one-track song with two notes, for the effect-table checks: the rack's "in use" answers are about a
// track that carries notes (a control event before the first note is legal, and the byte offsets are what
// the delete path keys on).
Sequence rackSong() {
  Sequence seq = song();
  seq.tracks[0].offset = 0x10;
  seq.tracks[0].events.push_back(noteEvent(0, 24, 0x10));
  seq.tracks[0].events.push_back(noteEvent(24, 24, 0x12));
  seq.tracks[0].endTick = 48;
  return seq;
}

// Insert a whole `effectOnEvents`-shaped list at the start of the track, in list order, one undo step.
bool addRackEvents(Sequence& seq, std::size_t track,
                   const std::vector<akseq::edit::EffectEvent>& events) {
  std::vector<Shift> shifts;
  for (auto it = events.rbegin(); it != events.rend(); ++it) {
    const auto r = akseq::edit::insertControlEventBytes(
        seq, track, 0, it->opcode, std::span<const std::uint8_t>(it->operands, it->count),
        it->mnemonic, &shifts);
    if (!r.ok()) return false;
  }
  return true;
}

bool rackInUse(const Sequence& seq, std::uint8_t track, akseq::edit::EffectKind kind) {
  // The rack now gates the two filter rows on the source's capability (docs/221); this test asks about every
  // insertable kind, so it passes the tracker capability that advertises them.
  const akseq::edit::FilterCapability capability =
      kind == akseq::edit::EffectKind::Cutoff || kind == akseq::edit::EffectKind::Resonance
          ? akseq::edit::FilterCapability::Tracker
          : akseq::edit::FilterCapability::Unsupported;
  for (const auto& row : akseq::edit::effectRack(seq, track, nullptr, capability)) {
    if (row.kind == kind) return row.inUse;
  }
  return false;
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
    // A MODEL-ONLY AKAO DOCUMENT (the IT import): no source byte stream (`size == 0`), so a control event is
  // erased from the tick-authoritative list without any byte shift. This is the owner's "cannot delete:
  // deleteControlEvent: size underflow".
  {
    akseq::codec::akao::Sequence modelOnly;
    modelOnly.driver = akseq::codec::akao::SourceDriver::Akao;
    modelOnly.size = 0;
    modelOnly.length = 0;
    akseq::codec::akao::Track track;
    akseq::codec::akao::Event filter;
    filter.tick = 12;
    filter.offset = 0x20;
    filter.opcode = akseq::codec::akao::kFilterCutoffOpcode;
    filter.category = akseq::codec::akao::Category::Control;
    filter.operandBytes = 1;
    filter.operand = 40;
    track.events.push_back(filter);
    modelOnly.tracks.push_back(track);
    std::vector<akseq::edit::Shift> modelOnlyShifts;
    const auto removed = akseq::edit::deleteControlEvent(modelOnly, 0, 0x20, &modelOnlyShifts);
    check(removed.ok() && removed.value.deleted,
          "model-only document: deleting a filter tab event succeeds (was size underflow)");
    check(modelOnly.tracks[0].events.empty(), "model-only document: the event is gone");
  }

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

  // --- THE RACK'S ONE VOCABULARY (2026-11-06 note-tools audit) ------------------------------------
  //
  // The add path, the per-effect page's insert gesture and the tab delete each carried a private opcode
  // table; two of the three were not AKAO VERSION_1_0's (0xE0 is not Volume - the decoder does not
  // implement it; 0xC2 is ReverbOn, not SlurOn), so a tab could be created and never apply and a delete
  // could remove another effect. These checks pin the one table and the add -> in-use -> delete round
  // trip that makes a tab appear and disappear for the right reason.
  {
    using akseq::codec::akao::opcodeInfo;
    using akseq::edit::EffectKind;
    int kindsChecked = 0;
    for (int k = 0; k < static_cast<int>(EffectKind::Count); ++k) {
      const EffectKind kind = static_cast<EffectKind>(k);
      if (kind == EffectKind::Velocity) continue;  // the editor's side table, not an event

      const int program = 5;  // the articulation SampleOffset/Crossfade must re-assert
      const auto events = akseq::edit::effectInsertEvents(kind, program);
      if (events.empty()) {
        if (kind == EffectKind::Adsr || kind == EffectKind::Count) {
          check(akseq::edit::effectEventOffsets(rackSong(), 0, kind).empty(),
                "an effect with no insert command has no delete offsets either");
        }
        continue;
      }
      ++kindsChecked;

      // 1. EVERY INSERTED EVENT IS AN OPCODE THE DECODER KNOWS, WITH THE WIDTH THE TABLE STATES.
      //    A width error does not just sound wrong: the decoder reads the byte after the last real
      //    operand as the next opcode and the whole track desyncs. This is the check that catches
      //    0xE0-as-Volume, 0xEA-with-one-operand and 0xC2-as-SlurOn.
      for (const auto& ev : events) {
        const auto info = opcodeInfo(ev.opcode);
        if (ev.opcode == akseq::codec::akao::kSustainPedalOpcode) {
          check(!info.known,
                "the sustain pedal is the model's own event, not an AKAO byte - a caller writing an "
                "AKAO document must refuse it");
        } else if (ev.opcode == akseq::codec::akao::kFilterCutoffOpcode ||
                   ev.opcode == akseq::codec::akao::kFilterResonanceOpcode) {
          // THE TRACKER FILTER (docs/221) is also the model's own event: IT's `Zxx` is the file's form,
          // and 0xE1/0xE2 are how the model carries it. The IT writer reads them; every AKAO writer refuses
          // them, and the shell only allows them on an IT target.
          check(!info.known,
                "the tracker filter is the model's own event, not an AKAO byte - only the IT writer reads it");
          check(ev.count == 1, "the tracker filter carries the tracker's one-byte value");
        } else {
          check(info.known, "an inserted effect event is an AKAO opcode the decoder knows");
          check(info.operands == ev.count, "and its operand width is the table's, so the stream cannot desync");
        }
      }

      // 2. INSERTING IT MAKES THE EFFECT "IN USE", AND THE DELETE OFFSETS ARE EXACTLY ITS EVENTS.
      Sequence seq = rackSong();
      check(addRackEvents(seq, 0, events), "the rack's insert events go into the track");
      check(rackInUse(seq, 0, kind), "the inserted events make the rack report the effect in use");
      std::vector<std::uint32_t> offsets = akseq::edit::effectEventOffsets(seq, 0, kind);
      check(offsets.size() == events.size(),
            "the delete offsets are exactly the events that created the tab (no more, no fewer)");

      // 3. DELETING THEM TAKES THE TAB AWAY - descending, because each delete shifts the later offsets.
      std::sort(offsets.begin(), offsets.end(),
                [](std::uint32_t a, std::uint32_t b) { return a > b; });
      std::vector<Shift> shifts;
      bool deleted = true;
      for (const std::uint32_t offset : offsets) {
        const auto r = akseq::edit::deleteControlEvent(seq, 0, offset, &shifts);
        if (!r.ok()) deleted = false;
      }
      check(deleted, "every event the tab was made of is deletable through the control-event primitive");
      check(!rackInUse(seq, 0, kind),
            "after the delete the rack no longer reports the effect - the tab goes away");
      check(akseq::edit::effectEventOffsets(seq, 0, kind).empty(), "and no delete offset is left behind");
    }
    check(kindsChecked >= 12, "every insertable effect kind was checked (the rack's whole catalogue)");

    // AN ADSR TAB IS CREATED BY AN ENVELOPE COMMAND, WHICH THE DELETE TABLE MUST ALSO KNOW.
    Sequence adsr = rackSong();
    adsr.tracks[0].events.push_back(control(0xAD, 24, 0x14, 1, 64, 0, "AdsrAttackRate"));
    check(rackInUse(adsr, 0, EffectKind::Adsr), "an ADSR command makes the ADSR tab in use");
    check(akseq::edit::effectEventOffsets(adsr, 0, EffectKind::Adsr).size() == 1,
          "and the delete table knows that command - it used to look for 0xDD-0xE0 and miss every one");
  }

  // --- REPLACE & TEMPO 0xE8 & SLUR SPANS (2026-11-16 note-fx-ui additions) -----------------------------
  {
    Sequence seq = song();
    seq.tracks[0].events.push_back(noteEvent(0, 24, 0x10));
    seq.tracks[0].events.push_back(control(0xA3, 0, 0x11, 1, 90, 0, "Volume"));
    seq.tracks[0].events.push_back(noteEvent(24, 24, 0x13));
    seq.tracks[0].endTick = 48;

    std::vector<Shift> shifts;
    const std::vector<std::uint8_t> exprBytes = {88};
    auto toExpr = akseq::edit::replaceControlEventBytes(seq, 0, 0x11, 0xA8, exprBytes, "Expression",
                                                        &shifts);
    check(toExpr.ok(), "replaceControlEventBytes converts Volume 0xA3 -> Expression 0xA8");
    check(shifts.empty(), "same-width replacement produces no byte shifts");
    check(seq.tracks[0].events[1].opcode == 0xA8 && seq.tracks[0].events[1].raw[0] == 88,
          "replaced event carries new opcode and operand");

    const std::vector<std::uint8_t> rampBytes = {24, 64};
    auto toRamp = akseq::edit::replaceControlEventBytes(seq, 0, 0x11, 0xA9, rampBytes, "ExpressionFade",
                                                        &shifts);
    check(toRamp.ok(), "replaceControlEventBytes converts Expression 0xA8 -> ExpressionFade 0xA9");
    check(shifts.size() == 1 && shifts[0].delta == 1, "widening replacement reports +1 shift");
    check(seq.tracks[0].events[2].offset == 0x14, "later event offset shifted by +1");
    check(seq.tracks[0].events[1].raw[0] == 24 && seq.tracks[0].events[1].raw[1] == 64,
          "2-byte ramp stores length and target");
  }
  {
    Sequence seq = withControl();
    std::vector<Shift> shifts;
    const std::uint16_t period = akseq::edit::periodForBpm(140.0, 48);
    const std::vector<std::uint8_t> tempoBytes = {static_cast<std::uint8_t>(period & 0xFFu),
                                                  static_cast<std::uint8_t>(period >> 8)};
    auto ins = akseq::edit::insertControlEventBytes(seq, 0, 1, 0xE8, tempoBytes, "Tempo", &shifts);
    check(ins.ok(), "insertControlEventBytes inserts 0xE8 Tempo");
    check(seq.tracks[0].events[1].category == Category::Tempo, "0xE8 event carries Category::Tempo");
    const std::uint32_t tempoOff = seq.tracks[0].events[1].offset;

    const std::uint16_t period2 = akseq::edit::periodForBpm(160.0, 48);
    auto op0 = akseq::edit::setControlEventOperand(seq, 0, tempoOff, 0, period2 & 0xFFu);
    auto op1 = akseq::edit::setControlEventOperand(seq, 0, tempoOff, 1, (period2 >> 8) & 0xFFu);
    check(op0.ok() && op1.ok(), "setControlEventOperand updates both 0xE8 period bytes");

    auto moved = akseq::edit::moveControlEventToTick(seq, 0, tempoOff, 24);
    check(moved.ok() && moved.value.tickAfter == 24, "moveControlEventToTick moves Tempo 0xE8 to tick 24");

    auto del = akseq::edit::deleteControlEvent(seq, 0, moved.value.offsetAfter, &shifts);
    check(del.ok() && del.value.deleted, "deleteControlEvent deletes Tempo 0xE8");
  }
  {
    Sequence seq = song();
    seq.tracks[0].events.push_back(control(0xCC, 0, 0x10, 0, 0, 0, "SlurOn"));
    seq.tracks[0].events.push_back(noteEvent(0, 24, 0x11));
    seq.tracks[0].events.push_back(noteEvent(24, 24, 0x12));
    seq.tracks[0].events.push_back(control(0xCD, 48, 0x13, 0, 0, 0, "SlurOff"));
    seq.tracks[0].endTick = 48;
    const auto spans = akseq::edit::slurSpans(seq);
    check(spans.size() == 1 && spans[0].fromTick == 0 && spans[0].toTick == 24,
          "slurSpans extracts [0 -> 24] inside 0xCC..0xCD");

    Sequence lufia = seq;
    lufia.driver = akseq::codec::akao::SourceDriver::LufiaSnes;
    check(akseq::edit::slurSpans(lufia).empty(), "LufiaSnes excludes 0xCC..0xCD slur spans");
  }
  {
    // Sample Offset (0xF2) inserted on a track starting with tick-0 0xA1 must land AFTER 0xA1 so
    // the initial program change does not immediately cancel Sample Offset at tick 0.
    using akseq::edit::EffectKind;
    auto hasSampleOffsetState = [](const Sequence& s, bool* inUseOut, bool* onOut) {
      *inUseOut = false;
      *onOut = false;
      for (const auto& row : akseq::edit::effectRack(s, 0)) {
        if (row.kind == EffectKind::SampleOffset) {
          *inUseOut = row.inUse;
          *onOut = row.on;
          return;
        }
      }
    };
    const auto events = akseq::edit::effectInsertEvents(EffectKind::SampleOffset, 5);
    check(events.size() == 1 && events[0].opcode == 0xF2 && events[0].operands[0] == 5,
          "effectInsertEvents(SampleOffset, 5) produces 0xF2 5");

    // Contrast: inserting before tick-0 0xA1 leaves Sample Offset immediately turned OFF.
    Sequence beforeA1 = song();
    beforeA1.tracks[0].events.push_back(control(0xA1, 0, 0x10, 1, 5, 0, "ProgramChange"));
    beforeA1.tracks[0].events.push_back(noteEvent(0, 24, 0x12));
    std::vector<Shift> shifts;
    auto insBad = akseq::edit::insertControlEventBytes(
        beforeA1, 0, 0, events[0].opcode,
        std::span<const std::uint8_t>(events[0].operands, events[0].count), events[0].mnemonic,
        &shifts);
    check(insBad.ok(), "control insert before tick-0 0xA1 succeeded");
    bool badInUse = false;
    bool badOn = false;
    hasSampleOffsetState(beforeA1, &badInUse, &badOn);
    check(badInUse && !badOn,
          "inserting 0xF2 before tick-0 0xA1 leaves SampleOffset cancelled (on == false)");

    // Fixed order: inserting after tick-0 0xA1 keeps Sample Offset ON, and deleting removes only 0xF2.
    Sequence afterA1 = song();
    afterA1.tracks[0].events.push_back(control(0xA1, 0, 0x10, 1, 5, 0, "ProgramChange"));
    afterA1.tracks[0].events.push_back(noteEvent(0, 24, 0x12));
    auto insOk = akseq::edit::insertControlEventBytes(
        afterA1, 0, 1, events[0].opcode,
        std::span<const std::uint8_t>(events[0].operands, events[0].count), events[0].mnemonic,
        &shifts);
    check(insOk.ok(), "control insert after tick-0 0xA1 succeeded");
    bool okInUse = false;
    bool okOn = false;
    hasSampleOffsetState(afterA1, &okInUse, &okOn);
    check(okInUse && okOn,
          "inserting 0xF2 after tick-0 0xA1 keeps SampleOffset active (inUse == true, on == true)");
    const auto offsets = akseq::edit::effectEventOffsets(afterA1, 0, EffectKind::SampleOffset);
    check(offsets.size() == 1, "SampleOffset delete offsets contain only the 0xF2 event");
    if (offsets.size() == 1) {
      auto del = akseq::edit::deleteControlEvent(afterA1, 0, offsets[0], &shifts);
      check(del.ok() && del.value.deleted, "deleting SampleOffset removed 0xF2");
      bool afterDelInUse = false;
      bool afterDelOn = false;
      hasSampleOffsetState(afterA1, &afterDelInUse, &afterDelOn);
      check(!afterDelInUse && !afterDelOn, "SampleOffset is no longer in use after delete");
      check(afterA1.tracks[0].events.size() >= 1 && afterA1.tracks[0].events[0].opcode == 0xA1 &&
                afterA1.tracks[0].events[0].raw[0] == 5,
            "deleting SampleOffset preserved the original tick-0 0xA1 5 event");
    }
  }

  std::printf("checks: %d passed, %d failed\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
