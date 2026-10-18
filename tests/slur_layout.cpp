// Akao Sequencer — the NOTATION'S slur figure: which notes are drawn as slurred, and where the curve runs.
//
// THE USER'S REQUEST (2026-10-15): "In the sequencer, slurring should display as notation overlapping the
// previous note very quickly and all the notes should change colour."
//
// That is a claim about the LAYOUT, and the layout is pure geometry over a `Sequence`, so it is provable
// here without a screen. What a front end then does with the flags is drawing; what these checks pin is:
//
//   * which notes belong to a slur figure at all (`inSlur`), because "all the notes change colour" is
//     exactly that set — BOTH ends of a `0xCC` span, not only the note bent into;
//   * the curve's own geometry on the note bent INTO (`slurredInto` + `slurFromTick`/`slurFromKey`);
//   * the FF5 case, which has no slur opcode at all: FF5's slur form is the TIE, so a note a tie extends
//     is the same figure and must be marked the same way, with the continuation's own range carried.
//
// WOULD THIS PASS WITHOUT THE LAYOUT WORK? No. The fields did not exist, and the negative controls below
// are the measurement rather than the harness: a plain pair of notes must produce NO flags at all, so a
// build that simply set `inSlur` on everything fails here rather than looking plausible on screen.

#include "akseq/view/piano_roll.h"

#include <cstdio>
#include <string>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::view::NoteRect;
using akseq::view::PianoRollLayout;
using akseq::view::PianoRollOptions;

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

Sequence oneTrack() {
  Sequence seq;
  seq.ppqn = 48;
  seq.tracks.resize(1);
  seq.tracks[0].events.clear();
  return seq;
}

Event control(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.category = Category::Control;
  e.mnemonic = opcode == 0xCC ? "SlurOn" : "SlurOff";
  e.tick = tick;
  return e;
}

// A note, whose `deltaTime` is the written span. `duration` follows the FF7 model's own law
// (`akao_seq.cpp`): the driver's two-tick cut applies UNLESS a slur or legato is in force — and that is not
// a detail of the fixture, it is the property a slur depends on. A slurred note that was cut by two ticks
// would end before the next one begins, and then neither the Player nor `slurSpans` would find the slur at
// all. The first version of this fixture made exactly that mistake and the layout reported no slur.
Event note(int key, std::int32_t tick, std::int32_t delta, std::uint32_t offset, bool slurred = false) {
  Event e;
  e.offset = offset;
  e.opcode = 0x0B;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.deltaTime = delta;
  e.duration = slurred ? delta : delta - 2;
  e.key = key;
  return e;
}

Event tie(std::int32_t tick, std::int32_t delta, std::uint32_t offset) {
  Event e;
  e.offset = offset;
  e.opcode = 0x86;
  e.category = Category::Tie;
  e.mnemonic = "Tie";
  e.tick = tick;
  e.deltaTime = delta;
  e.duration = delta - 2;
  e.key = -1;
  return e;
}

Event rest(std::int32_t tick, std::int32_t delta, std::uint32_t offset) {
  Event e;
  e.offset = offset;
  e.opcode = 0x97;
  e.category = Category::Rest;
  e.mnemonic = "Rest";
  e.tick = tick;
  e.deltaTime = delta;
  e.duration = delta - 2;
  e.key = -1;
  return e;
}

const NoteRect* findNote(const PianoRollLayout& layout, std::uint32_t tick, int key) {
  for (const NoteRect& n : layout.notes) {
    if (n.tick == tick && n.key == key) return &n;
  }
  return nullptr;
}

PianoRollLayout layoutOf(const Sequence& seq) {
  PianoRollOptions options;
  options.showGrid = false;
  options.showTrackLabels = false;
  return akseq::view::buildPianoRollLayout(seq, options);
}

}  // namespace

int main() {
  std::printf("slur layout: the notation's slur figure\n");

  // --- a plain pair: NOTHING is slurred ----------------------------------------------------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(60, 0, 48, 0x20));
    seq.tracks[0].events.push_back(note(67, 48, 48, 0x21));
    const PianoRollLayout layout = layoutOf(seq);
    check(layout.notes.size() == 2, "two notes are laid out");
    bool anyFlag = false;
    for (const NoteRect& n : layout.notes) anyFlag = anyFlag || n.inSlur || n.heldInto;
    check(!anyFlag, "THE NEGATIVE CONTROL: two plain notes carry NO slur flag");
  }

  // --- FF7/FF6 shape: 0xCC .. notes .. 0xCD ------------------------------------------------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(control(0xCC, 0, 0x20));
    seq.tracks[0].events.push_back(note(60, 0, 48, 0x21, /*slurred=*/true));
    seq.tracks[0].events.push_back(note(64, 48, 48, 0x22, /*slurred=*/true));
    seq.tracks[0].events.push_back(control(0xCD, 96, 0x23));
    seq.tracks[0].events.push_back(note(67, 96, 48, 0x24));
    const PianoRollLayout layout = layoutOf(seq);
    check(layout.notes.size() == 3, "three notes are laid out");

    const NoteRect* first = findNote(layout, 0, 60);
    const NoteRect* second = findNote(layout, 48, 64);
    const NoteRect* third = findNote(layout, 96, 67);
    check(first != nullptr && second != nullptr && third != nullptr, "all three are found");

    // ALL the notes in the figure change colour: the note bent FROM as well as the note bent INTO.
    check(first != nullptr && first->inSlur, "the note bent FROM is in the slur figure");
    check(second != nullptr && second->inSlur, "the note bent INTO is in the slur figure");
    check(third != nullptr && !third->inSlur, "the note after SlurOff is NOT in the figure");

    // The curve's geometry: only the note bent INTO carries it, and it points at the note before.
    check(first != nullptr && !first->slurredInto, "the note bent FROM carries no curve");
    check(second != nullptr && second->slurredInto, "the note bent INTO carries the curve");
    check(second != nullptr && second->slurFromTick == 0 && second->slurFromKey == 60,
          "and the curve starts at the note it bends from");
    check(third != nullptr && !third->slurredInto, "the note after SlurOff carries no curve");
  }

  // --- the FF5 shape: a note a TIE extends, which is FF5's slur form -----------------------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(48, 0, 48, 0x20));
    seq.tracks[0].events.push_back(tie(48, 48, 0x21));
    // A control event between the note and its second tie: FF5's own hold is written exactly like this
    // ("The Silent Beyond", track 4: note, $D6 pitch slide, tie, $D6, tie, ...), so a tie that arrives
    // after a command still belongs to the last note and must not be lost.
    seq.tracks[0].events.push_back(control(0xA4, 96, 0x22));
    seq.tracks[0].events.push_back(tie(96, 48, 0x23));
    seq.tracks[0].events.push_back(rest(144, 24, 0x24));
    const PianoRollLayout layout = layoutOf(seq);
    check(layout.notes.size() == 1, "the hold lays out as one note");

    const NoteRect* held = findNote(layout, 0, 48);
    check(held != nullptr, "the held note is found");
    check(held != nullptr && held->heldInto, "a note a tie extends is marked as held");
    check(held != nullptr && held->inSlur, "and it is in the slur figure (FF5's tie IS its slur)");
    check(held != nullptr && held->heldFromTick == 48 && held->heldToTick == 144,
          "the continuation's own range is first tie .. last tie's end, across the command between them");
    check(held != nullptr && held->w > 0, "and the note is still drawn through its whole written span");
  }

  // --- a tie with nothing before it is not a hold ------------------------------------------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(rest(0, 24, 0x20));
    seq.tracks[0].events.push_back(tie(24, 24, 0x21));
    seq.tracks[0].events.push_back(note(60, 48, 48, 0x22));
    const PianoRollLayout layout = layoutOf(seq);
    check(layout.notes.size() == 1, "only the real note is laid out");
    const NoteRect* only = findNote(layout, 48, 60);
    check(only != nullptr && !only->heldInto, "a tie after a rest holds nothing");
    check(only != nullptr && !only->inSlur, "and it is not in a slur figure");
  }

  // --- first note trimmed shorter than second note start deletes slur ---
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(control(0xCC, 0, 0x20));
    seq.tracks[0].events.push_back(note(60, 0, 48, 0x21, /*slurred=*/true));
    seq.tracks[0].events.push_back(note(64, 48, 48, 0x22, /*slurred=*/true));
    seq.tracks[0].events.push_back(control(0xCD, 96, 0x23));

    // Initially slurred:
    PianoRollLayout layoutBefore = layoutOf(seq);
    const NoteRect* firstBefore = findNote(layoutBefore, 0, 60);
    const NoteRect* secondBefore = findNote(layoutBefore, 48, 64);
    check(firstBefore != nullptr && firstBefore->inSlur, "initially first note in slur");
    check(secondBefore != nullptr && secondBefore->slurredInto, "initially second note slurredInto");

    // When first note is trimmed shorter than when second note starts (e.g. ends at tick 24 < 48):
    seq.tracks[0].events[1].duration = 24;
    for (auto it = seq.tracks[0].events.begin(); it != seq.tracks[0].events.end(); ++it) {
      if (it->opcode == 0xCC) {
        seq.tracks[0].events.erase(it);
        break;
      }
    }

    PianoRollLayout layoutAfter = layoutOf(seq);
    const NoteRect* firstAfter = findNote(layoutAfter, 0, 60);
    const NoteRect* secondAfter = findNote(layoutAfter, 48, 64);
    check(firstAfter != nullptr && !firstAfter->inSlur, "after trim shorter than second note start, slur is deleted");
    check(secondAfter != nullptr && !secondAfter->slurredInto, "after trim, second note is no longer slurred into");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
