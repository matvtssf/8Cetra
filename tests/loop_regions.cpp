// Akao Sequencer - counted loop regions, the editor's view of 0xC8/0xC9.
//
// Fixture-free: synthetic sequences in, regions out. The point of these checks is that the NUMBER drawn
// in the corner of a block is the number of times the phrase will actually play, so the 0-means-256 rule
// and the nesting depth are both asserted rather than assumed.

#include "akseq/edit/loop_regions.h"
#include "akseq/edit/slur_spans.h"

#include <cstdio>
#include <string>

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

Event marker(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, int count) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = opcode == 0xC9 ? 1 : 0;
  e.category = Category::Loop;
  e.mnemonic = opcode == 0xC8 ? "LoopStart" : "LoopUntil";
  e.tick = tick;
  e.operand = count;
  e.raw[0] = static_cast<std::uint8_t>(count);
  return e;
}

// A timed event. `delta` is its own advance, and the caller must pass a tick equal to the running sum of
// every advance before it — the fixture below builds ticks that way rather than writing numbers by hand,
// because a fixture whose ticks disagree with its own deltas tests the fixture and not the primitive. That
// mistake cost a whole round: the first version of these checks reported "the body keeps its length" failing
// when the real cause was a hand-written tick that the sum did not produce.
Event timed(std::uint8_t opcode, std::int32_t delta, std::int32_t tick, std::uint32_t offset) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = 2;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.deltaTime = delta;
  e.duration = delta;
  e.key = 60;
  e.raw[0] = static_cast<std::uint8_t>(delta);
  return e;
}

Sequence oneTrack() {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  seq.tracks.push_back(std::move(track));
  return seq;
}

}  // namespace

int main() {
  using akseq::edit::loopRegions;

  // ---- moveLoopRegion ---------------------------------------------------------------------------
  //
  // THE CONTRACT, in one sentence: a region's start tick is the running sum of the advances before it, so
  // changing the advance of the timed event BEFORE the region moves the region — and everything after it —
  // by that difference, keeping the region's length for free because its end is further down the same sum.
  //
  // THE FIXTURE IS BUILT FROM THE SUM, not from hand-written ticks. `d1` places the region, `d2` is an event
  // inside the body, `d3` is an event after it. Every tick below is `d1`, `d1+d2`, `d1+d2+d3` and so on, so
  // the model is internally consistent and a failure means the primitive is wrong.
  {
    using akseq::edit::moveLoopRegion;
    const auto table = akseq::codec::akao::deltaTimeTable();
    const std::int32_t d1 = static_cast<std::int32_t>(table[8]);   // 4: places the region's start
    const std::int32_t d2 = static_cast<std::int32_t>(table[6]);   // 3: inside the body
    const std::int32_t d3 = static_cast<std::int32_t>(table[7]);   // 6: after the region

    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(timed(0x90, d1, d1, 0x20));
    seq.tracks[0].events.push_back(marker(0xC8, d1, 0x22, 0));
    seq.tracks[0].events.push_back(timed(0x90, d2, d1 + d2, 0x23));
    seq.tracks[0].events.push_back(marker(0xC9, d1 + d2, 0x25, 2));
    seq.tracks[0].events.push_back(timed(0x90, d3, d1 + d2 + d3, 0x26));

    const auto before = akseq::edit::loopRegions(seq);
    check(before.size() == 1, "fixture yields one region before the move");
    check(before[0].startTick == d1, "the region starts at the first advance");
    check(before[0].endTick == d1 + d2, "the region ends at the sum through the body");

    const auto result = moveLoopRegion(seq, before[0], 8);
    check(result.ok(), "a move to a reachable distance succeeds");

    const auto after = akseq::edit::loopRegions(seq);
    check(after.size() == 1, "the move does not lose the region");
    if (after.size() == 1 && result.ok()) {
      const std::int32_t delta = result.value.movedTicks;
      check(delta != 0, "the move reports a non-zero distance");
      check(after[0].startTick == before[0].startTick + delta,
            "the region's start moves by exactly the reported distance");
      check(after[0].endTick - after[0].startTick == before[0].endTick - before[0].startTick,
            "THE REGION KEEPS ITS LENGTH, because its end is further down the same sum");
      check(after[0].count == before[0].count, "the repeat count is untouched by a move");

      // Everything from the region on shifts by the same amount; nothing before it moves at all.
      const Event& pred = seq.tracks[0].events[0];
      const Event& inside = seq.tracks[0].events[2];
      const Event& trailing = seq.tracks[0].events[4];
      // The predecessor's ADVANCE changed — that is the mechanism. Its own TICK also changed, and that is
      // correct rather than a defect: the predecessor IS the first timed event, so its tick is its own
      // advance with nothing before it. The invariant that must hold is that a tick always equals the sum
      // of the advances up to and including its own, which is asserted below for every event.
      check(pred.deltaTime != d1, "the predecessor's advance is the thing that changed");
      std::int32_t running = 0;
      bool everyTickIsItsSum = true;
      for (const auto& e : seq.tracks[0].events) {
        running += e.deltaTime;
        if (e.tick != running) everyTickIsItsSum = false;
      }
      check(everyTickIsItsSum, "EVERY event's tick equals the running sum of the advances before it");
      check(inside.tick == d1 + d2 + delta, "an event inside the body shifts with the region");
      check(trailing.tick == d1 + d2 + d3 + delta, "an event after the region shifts with it too");

      // The encoding must still agree with the ticks, or the model contradicts itself.
      std::int32_t sum = 0;
      for (const auto& e : seq.tracks[0].events) sum += e.deltaTime;
      check(sum == trailing.tick, "the advances still sum to the last tick");

      // And the written advance is a value the table can express, since the table IS the encoding.
      bool predIsTableValue = false;
      for (const std::uint16_t v : table) {
        if (static_cast<std::int32_t>(v) == pred.deltaTime) predIsTableValue = true;
      }
      check(predIsTableValue, "the predecessor's new advance is a value the table can express");
      check(result.value.requestedTicks == 8, "the requested distance is reported back");
    }
  }

  {
    // Refusals: each changes nothing and says so.
    using akseq::edit::moveLoopRegion;
    const auto table = akseq::codec::akao::deltaTimeTable();
    const std::int32_t d1 = static_cast<std::int32_t>(table[8]);
    const std::int32_t d2 = static_cast<std::int32_t>(table[6]);

    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(timed(0x90, d1, d1, 0x20));
    seq.tracks[0].events.push_back(marker(0xC8, d1, 0x22, 0));
    seq.tracks[0].events.push_back(marker(0xC9, d1 + d2, 0x25, 2));
    const auto regions = akseq::edit::loopRegions(seq);
    check(regions.size() == 1, "refusal fixture yields a region");

    check(!moveLoopRegion(seq, regions[0], 0).ok(), "a move of zero ticks is refused");

    auto stale = regions[0];
    stale.startTick += 1000;
    check(!moveLoopRegion(seq, stale, 8).ok(), "a region the model no longer matches is refused");

    // A track carrying a loop pair is not reorderable by `song_edit`'s rule, and this primitive keeps that
    // guard: the refusal is reported rather than the model changed behind a byte offset.
    check(!seq.tracks[0].events.empty(), "the fixture still holds its events after refusals");
  }

  std::printf("counted loop regions\n");

  {
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20, 0));
    seq.tracks[0].events.push_back(marker(0xC9, 288, 0x21, 3));
    const auto regions = loopRegions(seq);
    check(regions.size() == 1, "one LoopStart..LoopUntil pair yields one region");
    if (regions.size() == 1) {
      check(regions[0].startTick == 0 && regions[0].endTick == 288, "the region spans start to end");
      check(regions[0].count == 3, "the count is the operand");
      check(regions[0].depth == 0, "an unnested region is at depth 0");
      check(regions[0].track == 0, "the region knows its track");
    }
  }

  {
    // A raw 0 means 256. If this were drawn as 0 the block would claim the phrase does not repeat.
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20, 0));
    seq.tracks[0].events.push_back(marker(0xC9, 96, 0x21, 0));
    const auto regions = loopRegions(seq);
    check(regions.size() == 1 && regions[0].count == 256, "a raw count of 0 reads as 256");
  }

  {
    // Nesting: an inner pair closed before the outer one is depth 1, and both are reported.
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20, 0));    // outer
    seq.tracks[0].events.push_back(marker(0xC8, 96, 0x21, 0));   // inner
    seq.tracks[0].events.push_back(marker(0xC9, 192, 0x22, 2));  // closes inner
    seq.tracks[0].events.push_back(marker(0xC9, 480, 0x23, 4));  // closes outer
    const auto regions = loopRegions(seq);
    check(regions.size() == 2, "a nested pair yields two regions, not one");
    if (regions.size() == 2) {
      // Sorted by start tick, so the outer comes first.
      check(regions[0].depth == 0 && regions[1].depth == 1, "depth distinguishes the nest");
      check(regions[0].count == 4 && regions[1].count == 2, "each carries its own count");
      check(regions[1].startTick == 96 && regions[1].endTick == 192, "the inner spans 96..192");
    }
  }

  {
    // An unmatched LoopStart is skipped, not guessed at: a block with an invented end would put a wrong
    // range on screen, which is worse than no block.
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20, 0));
    check(loopRegions(seq).empty(), "a LoopStart with no LoopUntil yields no region");
    Sequence other;
    other.ppqn = 48;
    other.length = 4096;
    other.size = 4096 - 0x10;
    Track t2;
    t2.offset = 0x20;
    t2.events.push_back(marker(0xC9, 96, 0x21, 2));
    other.tracks.push_back(std::move(t2));
    check(loopRegions(other).empty(), "a LoopUntil with no LoopStart yields no region");
  }

  {
    // The edit. A count must survive the round trip, including 256 - which is written as 0 and read
    // back as 256, so writing it wrong would silently change the phrase to "repeat forever" or to
    // "repeat zero times" depending on which way the mistake went.
    Sequence seq = oneTrack();
    seq.tracks[0].events.push_back(marker(0xC8, 0, 0x20, 0));
    seq.tracks[0].events.push_back(marker(0xC9, 96, 0x21, 3));
    auto regions = loopRegions(seq);
    check(regions.size() == 1, "one region to edit");

    check(akseq::edit::setLoopCount(seq, regions[0], 7), "the count is set");
    check(seq.tracks[0].events[1].operand == 7, "the operand carries the new count");
    check(loopRegions(seq)[0].count == 7, "and reading it back gives the same number");

    check(akseq::edit::setLoopCount(seq, regions[0], 256), "256 is accepted");
    check(seq.tracks[0].events[1].raw[0] == 0, "256 is written as a raw 0, not as a truncated byte");
    check(loopRegions(seq)[0].count == 256, "and reads back as 256");

    // Refusals change nothing.
    check(!akseq::edit::setLoopCount(seq, regions[0], 0), "a count of 0 is refused");
    check(!akseq::edit::setLoopCount(seq, regions[0], 257), "257 is refused");
    check(loopRegions(seq)[0].count == 256, "a refused edit leaves the count alone");

    // A stale region - one whose ticks no longer match - must not rewrite some other pair.
    akseq::edit::LoopRegion stale = regions[0];
    stale.startTick = 12345;
    check(!akseq::edit::setLoopCount(seq, stale, 4), "a stale region is refused rather than matched loosely");
    check(loopRegions(seq)[0].count == 256, "and the real region is untouched");
  }

  {
    // Slur spans. The SAME three cases the Player's test asserts, because the rule is stated twice -
    // once for playback and once for drawing - and a divergence between them would show as notation
    // that disagrees with the sound.
    auto withSlur = [](bool slurOn, bool slurOff, bool overlapping) {
      Sequence seq = oneTrack();
      if (slurOn) seq.tracks[0].events.push_back(marker(0xCC, 0, 0x20, 0));
      Event first = marker(0x0B, 0, 0x21, 0);
      first.category = Category::Note;
      first.key = 60;
      first.duration = overlapping ? 96 : 46;
      seq.tracks[0].events.push_back(first);
      if (slurOff) seq.tracks[0].events.push_back(marker(0xCD, 48, 0x22, 0));
      Event second = marker(0x0B, 48, 0x23, 0);
      second.category = Category::Note;
      second.key = 67;
      second.duration = 46;
      seq.tracks[0].events.push_back(second);
      return seq;
    };

    // Plain: no span, because nothing is slurred.
    check(akseq::edit::slurSpans(withSlur(false, false, true)).empty(),
          "two plain notes make no slur span");
    // Slurred and overlapping: exactly one span, from the first note to the second.
    const auto slurred = akseq::edit::slurSpans(withSlur(true, false, true));
    check(slurred.size() == 1, "a slurred overlapping pair makes one span");
    if (slurred.size() == 1) {
      check(slurred[0].fromTick == 0 && slurred[0].toTick == 48, "the span runs first note to second");
      check(slurred[0].fromKey == 60 && slurred[0].toKey == 67, "and carries both keys");
    }
    // THE NEGATIVE CONTROL, and the bug the Player had: slurred but NOT overlapping, so the first note
    // has already stopped and there is nothing to bend. No span.
    check(akseq::edit::slurSpans(withSlur(true, false, false)).empty(),
          "a slurred note with nothing still sounding makes NO span");
    // SlurOff before the second note: the flag is read per note.
    check(akseq::edit::slurSpans(withSlur(true, true, true)).empty(),
          "SlurOff before the second note makes no span");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}