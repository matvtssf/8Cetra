// Akao Sequencer — the expanded timeline, and moving a note in time.
//
// TWO THINGS ARE PROVEN HERE, AND THEY ARE THE TWO THE SEQUENCER TAB RESTS ON.
//
// 1. `buildExpandedTimeline` produces the time the AUDIO actually plays on: a counted 0xC8..0xC9 loop's
//    body occupies `count` times its own length, nesting composes, the code after a LoopUntil continues
//    from where the LAST pass stopped, and a raw count of 0 means 256. Each of those was a real defect
//    in the Player once (docs/11 §11.40, §12.11), and the editor now DRAWS THIS TIMELINE, so a
//    regression here would put the playhead somewhere the notes are not.
//
// 2. `moveNoteStart` moves a note's start WITHOUT retiming the rest of the track. The invariant is
//    asserted as a whole-model comparison, not as a single number: every other event keeps the tick it
//    had. That is the difference between "move a note" and "rewrite the song", and it is the one thing a
//    delta-time format makes easy to get wrong.
//
// THE REACHABLE SET IS MEASURED, NOT ASSUMED. In this format a note's start is the running sum of the
// deltas before it, so moving note N by `x` means the predecessor's delta becomes `predDelta - x` and
// the note's becomes `noteDelta + x` — and BOTH must be table values. That makes many moves impossible
// on a given pair, and the checks below use pairs where the move IS reachable, chosen from the table
// rather than guessed at:
//
//   pred=96 note=48  ->  +48           (forward: the predecessor gives half its time)
//   pred=48 note=96  ->  -48           (earlier: the predecessor gives half its time)
//   pred=96 note=96  ->  no move at all (their sum is a single table value, so it cannot be split)
//
// That last line is the surprising one and it is why this file states the set: a drag on such a note
// must report "there is nowhere this can go" rather than appear to work and land somewhere else.
//
// Fixture-free: synthetic sequences in, ticks out, so this runs on any machine.

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/edit/song_edit.h"
#include "akseq/play/timeline_expand.h"

#include <algorithm>
#include <cstdio>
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

Sequence oneTrack(int ppqn = 48) {
  Sequence seq;
  seq.ppqn = ppqn;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// A note that advances the clock by `delta`, encoded the way the format does: the opcode is
// `pitchClass * 11 + deltaIndex`. The caller names the delta in ticks and this picks the index whose
// table value matches, so a fixture cannot claim a timing the bytes could not carry.
//
// THE SOUNDING LENGTH IS `delta - 2`, which is the decoder's own rule for an ordinary (unslurred,
// unlegato) note (`akao_seq.cpp`: `duration = max(delta - 2, 0)`). A fixture that set `duration` equal
// to the delta would describe a note the format does not have, and the first version of this file did
// exactly that — which is why the tick totals below are 46 and not 48.
Event note(std::uint32_t offset, std::int32_t tick, int key, int delta) {
  const auto table = akseq::edit::deltaTimeTable();
  int index = 0;
  int bestError = 1 << 30;
  for (std::size_t i = 0; i < table.size(); ++i) {
    const int error = std::abs(static_cast<int>(table[i]) - delta);
    if (error < bestError) {
      bestError = error;
      index = static_cast<int>(i);
    }
  }
  Event e;
  e.offset = offset;
  e.opcode = static_cast<std::uint8_t>(((key % 12) * 11) + index);
  e.category = Category::Note;
  e.key = key;
  e.tick = tick;
  e.deltaTime = static_cast<int>(table[static_cast<std::size_t>(index)]);
  e.duration = std::max(1, e.deltaTime - 2);
  e.mnemonic = "Note";
  return e;
}

Event marker(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, int operand = 0) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = opcode == 0xC9 ? 1 : 0;
  e.category = Category::Loop;
  e.tick = tick;
  e.operand = operand;
  e.raw[0] = static_cast<std::uint8_t>(operand);
  e.mnemonic = opcode == 0xC8 ? "LoopStart" : "LoopUntil";
  return e;
}

// A pan change: instantaneous, carries no delta, and shares its tick with whatever note it acts on.
Event control(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, int operand) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = 1;
  e.category = Category::Control;
  e.tick = tick;
  e.operand = operand;
  e.raw[0] = static_cast<std::uint8_t>(operand);
  e.mnemonic = "Control";
  return e;
}

std::vector<std::int32_t> ticksOf(const std::vector<Event>& events) {
  std::vector<std::int32_t> out;
  out.reserve(events.size());
  for (const Event& e : events) out.push_back(e.tick);
  return out;
}

bool nonDecreasing(const std::vector<Event>& events) {
  for (std::size_t i = 1; i < events.size(); ++i) {
    if (events[i].tick < events[i - 1].tick) return false;
  }
  return true;
}

std::size_t noteCount(const std::vector<Event>& events) {
  std::size_t n = 0;
  for (const Event& e : events) {
    if (e.category == Category::Note) ++n;
  }
  return n;
}

// The whole-track tick list, so "everything else stayed put" is one comparison rather than a hand-count
// of which events were supposed to move.
std::vector<std::int32_t> snapshot(const Sequence& seq) { return ticksOf(seq.tracks[0].events); }

}  // namespace

int main() {
  using akseq::play::buildExpandedTimeline;

  std::printf("expanded timeline\n");

  // ---- a counted loop repeats its body, and the code after it moves ------------------------------
  //
  // Notes of delta 48 sound for 46 ticks. Two inside a LoopUntil(3) are a 96-tick body that plays three
  // times, so the tail note sits at 288 rather than 96, and the music is 334 ticks long.
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20));
    seq.tracks[0].events.push_back(note(0x21, 0, 60, 48));
    seq.tracks[0].events.push_back(note(0x22, 48, 64, 48));
    seq.tracks[0].events.push_back(marker(0xC9, 96, 0x23, 3));
    seq.tracks[0].events.push_back(note(0x24, 96, 67, 48));

    const auto timeline = buildExpandedTimeline(seq);
    check(timeline.trackCount() == 1, "one track expands to one track");
    const auto& out = timeline.tracks[0].events;
    check(noteCount(out) == 7, "two body notes x3 plus the tail note = 7 notes");
    check(nonDecreasing(out), "the expanded events never go backwards in time");
    check(timeline.lastTick == 334, "the music runs 288 + 46 ticks");
    check(!out.empty() && out.back().tick == 288, "the code after the LoopUntil continues at 288");
    check(out.size() == 7, "the LoopStart/LoopUntil bracket is consumed, not emitted as music");
  }

  // ---- a raw count of 0 means 256 ----------------------------------------------------------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20));
    seq.tracks[0].events.push_back(note(0x21, 0, 60, 48));
    seq.tracks[0].events.push_back(marker(0xC9, 48, 0x22, 0));

    const auto timeline = buildExpandedTimeline(seq);
    check(noteCount(timeline.tracks[0].events) == 256, "a raw count of 0 expands to 256 passes");
  }

  // ---- nesting composes instead of overlapping ---------------------------------------------------
  //
  // An outer loop of 2 over a body containing an inner loop of 3 over one 48-tick note: the inner loop
  // spans 144 ticks, so the outer's two passes put the tail at 288. The failure this guards against is
  // the one `realSpan` records: using the DECODED span for the pass step makes the outer passes overlap
  // the inner repeats and the tail lands at 96.
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20));       // outer
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x21));       // inner
    seq.tracks[0].events.push_back(note(0x22, 0, 60, 48));
    seq.tracks[0].events.push_back(marker(0xC9, 48, 0x23, 3));   // inner x3
    seq.tracks[0].events.push_back(marker(0xC9, 48, 0x24, 2));   // outer x2
    seq.tracks[0].events.push_back(note(0x25, 48, 67, 48));

    const auto timeline = buildExpandedTimeline(seq);
    const auto& out = timeline.tracks[0].events;
    check(noteCount(out) == 7, "3 inner passes x2 outer passes, plus the tail = 7 notes");
    check(nonDecreasing(out), "a nested loop does not fold the timeline");
    check(!out.empty() && out.back().tick == 288, "the tail lands after BOTH loops, at 288");
  }

  // ---- an unmatched LoopStart yields nothing -----------------------------------------------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20));
    seq.tracks[0].events.push_back(note(0x21, 0, 60, 48));

    const auto timeline = buildExpandedTimeline(seq);
    check(noteCount(timeline.tracks[0].events) == 1, "an unmatched LoopStart does not repeat anything");
    check(nonDecreasing(timeline.tracks[0].events), "an unmatched LoopStart still leaves time ordered");
  }

  // ---- an empty sequence -------------------------------------------------------------------------
  {
    const Sequence seq = oneTrack();
    const auto timeline = buildExpandedTimeline(seq);
    check(timeline.lastTick == 0, "an empty sequence has a length of zero");
    check(timeline.trackCount() == 1, "an empty sequence still has its one track");
  }

  // ---- the model timeline and the music timeline really do differ --------------------------------
  //
  // This is the finding the whole editor change rests on, asserted rather than described: the decoded
  // events end at 142 and the music ends at 334. A view scaled against the first number put its playhead
  // somewhere the notes were not, as soon as the song passed its first repeat.
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20));
    seq.tracks[0].events.push_back(note(0x21, 0, 60, 48));
    seq.tracks[0].events.push_back(note(0x22, 48, 64, 48));
    seq.tracks[0].events.push_back(marker(0xC9, 96, 0x23, 3));
    seq.tracks[0].events.push_back(note(0x24, 96, 67, 48));

    std::int32_t modelLast = 0;
    for (const Event& e : seq.tracks[0].events) {
      modelLast = std::max(modelLast, e.tick + std::max(e.duration, 0));
    }
    const auto timeline = buildExpandedTimeline(seq);
    check(modelLast == 142, "the decoded model ends at 142 ticks");
    check(timeline.lastTick == 334, "the music ends at 334 ticks");
    check(timeline.lastTick != modelLast, "the two timelines are not the same length");
  }

  // ---- an interior 0xC8..0xCA followed by a continuation coda preserves the coda ----------------
  //
  // Chrono Trigger 102's `$FA` exit places the bridge & ending AFTER the track's `0xC8..0xCA` loop.
  // An interior `0xCA` must run ONE pass so padding does not repeat the loop over the continuation.
  {
    Sequence seq;
    seq.tracks.resize(2);
    // Track 0: short terminal 0xC8..0xCA of period 48 that needs padding up to 240.
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x10));
    seq.tracks[0].events.push_back(note(0x11, 0, 60, 48));
    seq.tracks[0].events.push_back(marker(0xCA, 48, 0x12));
    // Track 1: interior 0xC8..0xCA (48..96) followed by coda notes at ticks 96 and 144 (ending 190).
    seq.tracks[1].events.push_back(note(0x20, 0, 55, 48));
    seq.tracks[1].events.push_back(marker(0xC8, 48, 0x21));
    seq.tracks[1].events.push_back(note(0x22, 48, 60, 48));
    seq.tracks[1].events.push_back(marker(0xCA, 96, 0x23));
    seq.tracks[1].events.push_back(note(0x24, 96, 67, 48));
    seq.tracks[1].events.push_back(note(0x25, 144, 72, 48));

    const auto timeline = buildExpandedTimeline(seq);
    check(timeline.musicLastTick == 190,
          "interior 0xCA coda sets musicLastTick at the continuation end (190)");
    int coda67 = 0, coda72 = 0;
    for (const Event& e : timeline.tracks[1].events) {
      if (e.category == Category::Note && e.tick == 96 && e.key == 67) ++coda67;
      if (e.category == Category::Note && e.tick == 144 && e.key == 72) ++coda72;
    }
    check(coda67 == 1 && coda72 == 1,
          "interior 0xCA keeps all continuation coda notes at their exact ticks");
    check(noteCount(timeline.tracks[0].events) >= 4,
          "terminal 0xCA track still fills across the continuation length");
  }

  // ---- WHAT A DRAG CAN ACTUALLY REACH, MEASURED FROM THE FORMAT RATHER THAN ASSUMED ---------------
  //
  // This is the note-move contract, and the reason it is written as a sweep over every delta pair.
  //
  // A note's start tick is the running sum of the deltas before it, so moving note N means handing time
  // between it and the event in front of it. Write `p` for the predecessor's new delta: the pair's sum is
  // conserved, so the predecessor goes `predDelta -> p` and the note goes `noteDelta -> noteDelta +
  // predDelta - p`, and BOTH must be values in the eleven-entry delta table — the note byte IS
  // `pitchClass * 11 + deltaIndex` and the predecessor's byte carries its own index the same way.
  //
  // TWO CONSEQUENCES THAT ARE EASY TO GET WRONG, and both were:
  //
  //   * the note's new start is `predTick + p` — it starts where its predecessor now ENDS — so the
  //     distance travelled is `p - predDelta`. An EARLIER move therefore needs a SHORTER predecessor delta
  //     and a LATER move a LONGER one.
  //   * the reachable set is a fact about the TABLE, not about the drag. Some pairs cannot move at all
  //     (both deltas equal a single table value, so the sum cannot be split), and some admit exactly one
  //     distance whatever the user does.
  //
  // THE SWEEP COVERS BOTH DIRECTIONS. The 2026-11-06 morning round swept only `p < predDelta`, which made
  // every candidate distance negative; a rightward drag was then refused or snapped to the left, which the
  // owner reported as "it doesn't actually move to where I moved it to". The set below is computed from
  // the same definition the code uses, so a fixture cannot be wrong about it.
  {
    const auto table = akseq::edit::deltaTimeTable();
    std::vector<int> values;
    for (const std::uint16_t v : table) {
      if (v > 0) values.push_back(static_cast<int>(v));
    }
    std::sort(values.begin(), values.end());

    int pairs = 0;
    int emptyPairs = 0;
    int movesVerified = 0;
    for (const int predDelta : values) {
      for (const int noteDelta : values) {
        // Every delta the predecessor can take, and the distance the note then travels.
        //
        // THE PREDECESSOR'S NEW DELTA `p` IS THE FREE VARIABLE, and it ranges over every table value up
        // to the point where the note's own new delta would fall below the table's smallest entry (3).
        // The note's new delta is then forced by the conserved sum, and the distance the note travels is
        // `p - predDelta` — it starts where its predecessor now ends. Deriving the set any other way is
        // what made an earlier version of this test assert moves the format cannot express and read the
        // refusals as bugs; deriving it with `p < predDelta` only (the morning round) made the LATER half
        // of the user's drags impossible.
        std::vector<int> reachable;
        for (const int p : values) {
          if (p > predDelta + noteDelta - 3) continue;  // the note's new delta must be at least 3
          const int noteNew = noteDelta + predDelta - p;
          if (noteNew < 3) continue;
          if (std::find(values.begin(), values.end(), noteNew) == values.end()) continue;
          const int x = p - predDelta;
          if (x != 0) reachable.push_back(x);
        }
        std::sort(reachable.begin(), reachable.end());
        reachable.erase(std::unique(reachable.begin(), reachable.end()), reachable.end());
        ++pairs;
        if (reachable.empty()) ++emptyPairs;

        // Two notes: the predecessor, then the one under the drag, at their own accumulated ticks.
        Sequence seq = oneTrack();
        seq.tracks[0].events.push_back(note(0x20, 0, 60, predDelta));
        seq.tracks[0].events.push_back(note(0x21, predDelta, 62, noteDelta));
        const std::int32_t tickBefore = predDelta;

        // ASK FOR EACH REACHABLE DISTANCE AND REQUIRE IT EXACTLY. This is the property that matters:
        // when the format can express the move, the move happens and lands where it was asked to.
        for (const int x : reachable) {
          Sequence probe = seq;
          auto moved = akseq::edit::moveNoteStart(probe, 0, 1, tickBefore + x);
          ++movesVerified;
          if (!moved.ok()) {
            check(false, "a reachable move (pred=" + std::to_string(predDelta) + " note=" +
                             std::to_string(noteDelta) + " x=" + std::to_string(x) +
                             ") was refused: " + moved.error.detail);
            continue;
          }
          if (moved.value.movedTicks != x) {
            check(false, "a reachable move landed at " + std::to_string(moved.value.movedTicks) +
                             " instead of " + std::to_string(x) + " (pred=" +
                             std::to_string(predDelta) + " note=" + std::to_string(noteDelta) + ")");
          }
          if (moved.value.tickAfter != tickBefore + x) {
            check(false, "the model's tick does not match the reported tickAfter for x=" +
                             std::to_string(x) + " (pred=" + std::to_string(predDelta) + " note=" +
                             std::to_string(noteDelta) + ")");
          }
          if (probe.tracks[0].events[1].tick != tickBefore + x) {
            check(false, "the note's own tick field disagrees with tickAfter for x=" +
                             std::to_string(x));
          }
        }

        // AND A SMALL DRAG IS EITHER SNAPPED INTO THE SET OR REFUSED — never silently landed somewhere
        // that is not in it, and never pointing the other way. The direction rule is what a user feels.
        for (const int want : {-5, 5}) {
          Sequence probe = seq;
          auto moved = akseq::edit::moveNoteStart(probe, 0, 1, tickBefore + want);
          if (!moved.ok()) {
            check(ticksOf(probe.tracks[0].events) == ticksOf(seq.tracks[0].events),
                  "a refused move left the track untouched");
            continue;
          }
          const bool inSet =
              std::find(reachable.begin(), reachable.end(), moved.value.movedTicks) != reachable.end();
          check(inSet || moved.value.movedTicks == 0,
                "a snap landed on a distance the pair cannot express (asked " + std::to_string(want) +
                    ", got " + std::to_string(moved.value.movedTicks) + ", pred=" +
                    std::to_string(predDelta) + " note=" + std::to_string(noteDelta) + ")");
          if (moved.value.movedTicks != 0) {
            // THE DIRECTION RULE IS CONDITIONAL, and stating it otherwise would be a lie about the
            // format. A snap keeps the direction the user pushed WHENEVER that direction is reachable at
            // all; where it is not — some pairs can only move earlier, some only later — the note moves
            // the one way it can rather than being frozen, and the status line reports the distance so
            // the user can see what happened. What must NEVER happen is a move in the opposite direction
            // while a candidate in the pushed direction existed.
            const bool anyInDirection =
                std::any_of(reachable.begin(), reachable.end(),
                            [&](int x) { return (x < 0) == (want < 0); });
            if (anyInDirection) {
              check((moved.value.movedTicks < 0) == (want < 0),
                    "the snap kept the direction the user pushed (asked " + std::to_string(want) +
                        ", got " + std::to_string(moved.value.movedTicks) + ", pred=" +
                        std::to_string(predDelta) + " note=" + std::to_string(noteDelta) + ")");
            }
          }
        }
      }
    }
    std::printf("  sweep: %d delta pairs, %d with no reachable move, %d moves verified\n", pairs,
                emptyPairs, movesVerified);
    check(pairs == 121, "the sweep covers every pair of the eleven delta values");
    check(movesVerified > 170, "the sweep verifies a substantial number of real moves");
    // THE NUMBER THAT MATTERS FOR THE UI, and the reason the drag has to explain itself: with both
    // directions supported, only 5 of the 121 delta pairs admit NO other position at all, and the pairs
    // admit 174 distinct moves in total. A note whose deltas cannot be split is not movable, and a note
    // whose pair admits one distance moves by that distance whatever the pointer did; the status line is
    // what turns "the format cannot express that" into something the user can read.
    check(emptyPairs == 5, "only 5 of the 121 delta pairs admit no move at all, in either direction");
    check(movesVerified == 174, "and the pairs admit 174 distinct moves in total");
  }

  // ---- a note can move LATER as well as earlier ---------------------------------------------------
  //
  // The owner's report, 2026-11-06 evening, after the notation's drag was routed through this primitive:
  // "it's so odd, I'll move a note (purple square) and then it doesn't actually move to where I moved it
  // to, the note in the red square moves to that note instead". The morning sweep only admitted a
  // SHRINKING predecessor, so every candidate distance was negative: dragging right was refused, or when
  // the pair admitted any earlier move at all, moved the note LEFT. This block pins both directions on one
  // pair, and the tail note, which proves the timeline after the move did not shift.
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 48));    // predecessor span 48
    seq.tracks[0].events.push_back(note(0x21, 48, 62, 96));   // the note under the drag, span 96
    seq.tracks[0].events.push_back(note(0x22, 144, 64, 48));  // a tail note at the same tick as before
    seq.tracks[0].endTick = 192;

    // +48 later: predecessor 48 -> 96, note 96 -> 48, both table values; the tail stays at 144.
    auto later = akseq::edit::moveNoteStart(seq, 0, 1, 96);
    check(later.ok(), "moving a note LATER is accepted");
    if (later.ok()) {
      check(later.value.movedTicks == 48, "and it moves exactly +48 ticks");
      check(later.value.tickAfter == 96, "landing at the requested tick");
      check(seq.tracks[0].events[0].deltaTime == 96 && seq.tracks[0].events[1].deltaTime == 48,
            "the pair went from (48,96) to (96,48) - both table values, sum conserved");
      check(seq.tracks[0].events[2].tick == 144,
            "the tail note keeps its tick: a move is not a retime of the rest of the track");
      check(akseq::codec::akao::checkDerivable(seq).ok(),
            "the moved sequence is still a model the encoder can serialise");
    }

    // The same pair, the other way: -48 earlier.
    Sequence back = oneTrack();
    back.tracks[0].events.push_back(note(0x20, 0, 60, 96));
    back.tracks[0].events.push_back(note(0x21, 96, 62, 48));
    auto earlier = akseq::edit::moveNoteStart(back, 0, 1, 48);
    check(earlier.ok() && earlier.value.movedTicks == -48,
          "the earlier direction still works on the mirrored pair");
  }

  // ---- a named pair, worked once by hand so the sweep has a witness ------------------------------
  //
  // pred 192, note 48. Sharing the sum 240, the other splits are 96+144 and 48+192 and 24+216..., all
  // table values, so this pair is rich. Verify the one that means "move the note EARLIER": the
  // predecessor must take a LONGER delta, so p = 288 is impossible (not in the table) but p = 384 is out
  // too; the reachable earlier move here is p = 288 - absent. The pair that works is the reverse: the
  // predecessor SHORTENS to 96 and the note lengthens to 144, which moves the note 96 ticks EARLIER.
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 192));
    seq.tracks[0].events.push_back(note(0x21, 192, 62, 48));

    // The pair (192, 48) admits EXACTLY ONE move, and it is -144: the only split of 240 that keeps the
    // predecessor positive with both deltas in the table is (48, 192). So a drag of any size either
    // lands on -144 or is refused - a fact worth pinning, because it is the shape a user will complain
    // about ("I moved it a little and it jumped a long way") and the status line is the answer.
    auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 48);
    check(moved.ok(), "the one reachable move on a (192, 48) pair is accepted");
    if (moved.ok()) {
      check(moved.value.movedTicks == -144, "and it is -144, the only split the table allows");
      check(moved.value.tickAfter == 48, "the note lands at 48");
    }
    check(seq.tracks[0].events[0].deltaTime == 48 && seq.tracks[0].events[1].deltaTime == 192,
          "the pair went from (192, 48) to (48, 192) - both table values, sum conserved at 240");
  }

  // ---- the note's own control event travels with it ----------------------------------------------
  //
  // A pan cue on the same tick as a note is part of that note's attack. Leaving it behind would move a
  // note out from under its own expression, which is silent and wrong.
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 192));
    seq.tracks[0].events.push_back(note(0x21, 192, 62, 48));
    seq.tracks[0].events.push_back(control(0xAA, 192, 0x22, 32));

    auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 48);
    check(moved.ok(), "a note with a control event on its own tick can still move");
    if (moved.ok()) {
      check(moved.value.carriedEvents == 1, "the control event is reported as carried");
      check(moved.value.movedTicks == -144, "the note moved the one distance the pair allows");
      check(seq.tracks[0].events[1].tick == 48, "the note is at 48");
      check(seq.tracks[0].events[2].tick == 48, "the control event followed it to 48");
    }
  }

  // ---- a request the delta table cannot express exactly SNAPS, in the direction pushed -------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 192));
    seq.tracks[0].events.push_back(note(0x21, 192, 62, 48));

    auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 100);  // asks to land at 100
    check(moved.ok(), "an inexact request snaps rather than being refused");
    if (moved.ok()) {
      check(moved.value.movedTicks < 0, "the snap moved the note earlier, the direction asked for");
      check(moved.value.tickAfter == 48, "it landed on the only reachable tick, 48");
      check(moved.value.tickAfter == moved.value.tickBefore + moved.value.movedTicks,
            "tickAfter agrees with tickBefore + movedTicks");
      check(moved.value.requestedTick == 100 && moved.value.tickAfter != moved.value.requestedTick,
            "the report distinguishes what was asked for from what was achieved");
    }
  }

  // ---- a pair with no reachable move is REFUSED, and changes nothing ------------------------------
  //
  // pred 96 and note 96 sum to 192, which is a single table value, so no other split of 192 exists that
  // keeps both positive. A drag here must say "there is nowhere this can go" rather than appear to work.
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 96));
    seq.tracks[0].events.push_back(note(0x21, 96, 62, 96));

    const std::vector<std::int32_t> before = snapshot(seq);
    auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 48);
    check(!moved.ok(), "a note with no expressible other position is refused");
    check(snapshot(seq) == before, "a refused move changes nothing at all");
  }

  // ---- A TIE OR REST PREDECESSOR IS A TIMED EVENT TOO, and the delta writer must encode its own family ----
  //
  // The owner's box-selection drag refused on FF7 with "the preceding event's new length is not expressible in
  // the delta-time table". The table was not the problem: `setDelta` computed every opcode as `pitch * 11 + index`,
  // which is a NOTE byte's shape. A tie is 0x84..0x8E and a rest is 0x8F..0x99, so a tie predecessor came out
  // above the note-only 0x82 bound and the write was refused. Sustained music has ties in front of notes, so the
  // group drag refused whenever it selected one. Both families are pinned here.
  {
    const auto table = akseq::edit::deltaTimeTable();
    const auto indexOf = [&table](int delta) {
      for (std::size_t i = 0; i < table.size(); ++i) {
        if (static_cast<int>(table[i]) == delta) return static_cast<int>(i);
      }
      return 0;
    };
    const auto tie = [&indexOf](std::uint32_t offset, std::int32_t tick, int delta) {
      Event e;
      e.offset = offset;
      e.opcode = static_cast<std::uint8_t>(0x84 + indexOf(delta));
      e.category = Category::Tie;
      e.tick = tick;
      e.deltaTime = delta;
      e.duration = delta;
      e.mnemonic = "Tie";
      return e;
    };
    const auto rest = [&indexOf](std::uint32_t offset, std::int32_t tick, int delta) {
      Event e;
      e.offset = offset;
      e.opcode = static_cast<std::uint8_t>(0x8F + indexOf(delta));
      e.category = Category::Rest;
      e.tick = tick;
      e.deltaTime = delta;
      e.mnemonic = "Rest";
      return e;
    };
    {
      Sequence seq = oneTrack();
      seq.tracks[0].events.push_back(tie(0x20, 0, 48));
      seq.tracks[0].events.push_back(note(0x21, 48, 62, 96));
      auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 96);
      check(moved.ok(), "a note whose predecessor is a TIE can move later: " +
                            (moved.ok() ? std::string() : moved.error.detail));
      if (moved.ok()) {
        check(moved.value.movedTicks == 48, "and the tie predecessor hands over exactly 48 ticks");
        check(seq.tracks[0].events[1].tick == 96, "the note lands at 96");
        check(seq.tracks[0].events[0].category == Category::Tie &&
                  seq.tracks[0].events[0].opcode >= 0x84 && seq.tracks[0].events[0].opcode <= 0x8E,
              "the predecessor is still a TIE byte after the delta write");
      }
    }
    {
      Sequence seq = oneTrack();
      seq.tracks[0].events.push_back(rest(0x20, 0, 48));
      seq.tracks[0].events.push_back(note(0x21, 48, 62, 96));
      auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 96);
      check(moved.ok(), "a note whose predecessor is a REST can move later: " +
                            (moved.ok() ? std::string() : moved.error.detail));
      if (moved.ok()) {
        check(seq.tracks[0].events[1].tick == 96, "and it lands at 96 after the rest");
        check(seq.tracks[0].events[0].category == Category::Rest &&
                  seq.tracks[0].events[0].opcode >= 0x8F && seq.tracks[0].events[0].opcode <= 0x99,
              "the predecessor is still a REST byte after the delta write");
      }
    }
  }
  // ---- the first note has nothing to take time from ----------------------------------------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 96));
    seq.tracks[0].events.push_back(note(0x21, 96, 62, 48));

    auto moved = akseq::edit::moveNoteStart(seq, 0, 0, 48);
    check(!moved.ok(), "the first note has no earlier time to take and the move is refused");
    check(ticksOf(seq.tracks[0].events)[0] == 0, "a refused move changes nothing");
  }

  // ---- a branch or loop marker IN THE RE-TIMED SPAN refuses; one elsewhere does not ---------------
  //
  // A move never moves a byte: it swaps the two delta VALUES, so branch/loop TARGETS (byte offsets) stay
  // valid. What the redistribution changes is the tick of the events between the predecessor and the note,
  // so a marker in that span would be retimed - that is the only refusal the edit needs. The earlier
  // whole-track rule refused every FF7 track (every one carries 0xC8/0xC9), which is why the UI bypassed
  // this primitive with a direct tick write; that bypass is the user's "moving notes breaks later notes".
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 96));
    seq.tracks[0].events.push_back(marker(0xF0, 48, 0x21));
    seq.tracks[0].events.push_back(note(0x22, 96, 62, 48));

    auto moved = akseq::edit::moveNoteStart(seq, 0, 2, 48);
    check(!moved.ok(), "a branch INSIDE the re-timed span refuses the move");
  }
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 96));
    seq.tracks[0].events.push_back(marker(0xC9, 48, 0x21, 2));
    seq.tracks[0].events.push_back(note(0x22, 96, 62, 48));

    auto moved = akseq::edit::moveNoteStart(seq, 0, 2, 48);
    check(!moved.ok(), "a counted-loop marker INSIDE the re-timed span refuses the move");
  }
  {
    // The same move on a track whose counted loop encloses the note: both markers are outside the span
    // that is retimed, so the edit is safe and must be allowed. This is the shape every FF7 track has.
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20));
    seq.tracks[0].events.push_back(note(0x21, 0, 60, 96));
    seq.tracks[0].events.push_back(note(0x22, 96, 62, 48));
    seq.tracks[0].events.push_back(marker(0xC9, 144, 0x23, 2));

    auto moved = akseq::edit::moveNoteStart(seq, 0, 2, 48);
    check(moved.ok(), "a counted loop OUTSIDE the re-timed span does not refuse the move");
    if (moved.ok()) {
      check(seq.tracks[0].events[1].tick == 0 && seq.tracks[0].events[2].tick == 48,
            "the note moved to 48 while its predecessor still starts the track");
      check(seq.tracks[0].events[0].tick == 0 && seq.tracks[0].events[3].tick == 144,
            "the loop markers keep their ticks: the moved note's span still ends at 144");
      check(seq.tracks[0].events[0].offset == 0x20 && seq.tracks[0].events[1].offset == 0x21 &&
                seq.tracks[0].events[2].offset == 0x22 && seq.tracks[0].events[3].offset == 0x23,
            "every byte offset is unchanged - a move edits delta values, it does not move bytes");
    }
  }

  // ---- a non-note event --------------------------------------------------------------------------
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 96));
    seq.tracks[0].events.push_back(control(0xAA, 96, 0x21, 32));

    auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 48);
    check(!moved.ok(), "a control event is not a note and cannot be moved as one");
  }

  // ---- a move must leave the model ENCODABLE -----------------------------------------------------
  //
  // The move rewrites deltas and the encoder writes those deltas out. An encoder refuses a model whose
  // events disagree about the byte layout, and `checkDerivable` is that invariant stated on its own:
  // every track pointer implied by the offsets, and every event strictly after the one before it by
  // exactly `1 + operandBytes`. A move that reordered or duplicated events would fail it, so this is the
  // check that keeps "the editor shows one thing and the export writes another" from being possible.
  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(note(0x20, 0, 60, 96));
    seq.tracks[0].events.push_back(note(0x21, 96, 62, 48));
    seq.tracks[0].events.push_back(note(0x22, 144, 64, 48));

    check(akseq::codec::akao::checkDerivable(seq).ok(),
          "the fixture is a derivable model before the move");

    // pred 96, note 48: the one reachable move is -48, which makes the pair (48, 96).
    auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 48);
    check(moved.ok(), "the fixture for the encodability check moved");
    check(snapshot(seq)[1] == 48, "the moved model has the note at 48");

    const auto derivable = akseq::codec::akao::checkDerivable(seq);
    check(derivable.ok(), "the moved sequence is still a model the encoder can serialise");

    // AND THE BYTE REALLY CARRIES THE NEW DELTA, because the byte IS the timing in this format:
    // opcode = pitchClass * 11 + deltaIndex. The note is key 62, so its pitch class is 2; its delta is
    // now 96, which is delta index 1, so the byte must be 2 * 11 + 1 = 0x17. That is the number that
    // reaches the file, and it is the reason a move cannot be done by editing a tick field.
    check(seq.tracks[0].events[1].deltaTime == 96,
          "the moved note's delta is 96, the value the pair's sum forces");
    check(seq.tracks[0].events[1].opcode == 0x17,
          "and its byte encodes exactly that delta: 2 * 11 + 1");
  }

  std::printf("expanded timeline + note move: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
