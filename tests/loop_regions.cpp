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