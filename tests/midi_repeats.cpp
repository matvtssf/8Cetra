// Tests for the repeated-bar folding module (docs/153 §153.6, midi_repeats.h).
//
// The user's third example: detect repeated BARS and offer to import them with the driver's own counted
// loop instead of writing the music out N times. Pinned: a two-bar repeat folds to one 0xC8..0xC9 pair with
// the pass count; a differing block is never folded; minPasses/minBars are honoured; pre-existing loop
// events do not block or confuse a re-fold; a fold removes the duplicated events and keeps the first copy.
// Fixture-free.

#include "akseq/midi/midi_repeats.h"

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
using akseq::codec::akao::Track;

Event noteEvent(std::int32_t tick, std::int32_t duration, int key, std::uint8_t raw0 = 0x0B) {
  Event event;
  event.tick = tick;
  event.opcode = 0x0B;
  event.category = Category::Note;
  event.mnemonic = "Note";
  event.duration = duration;
  event.deltaTime = duration;
  event.key = static_cast<std::uint8_t>(key);
  event.raw[0] = raw0;
  event.operand = key;
  return event;
}

Sequence sequenceWithTrack(std::vector<Event> events, std::int32_t endTick) {
  Sequence sequence;
  sequence.ppqn = 48;
  Track track;
  track.events = std::move(events);
  track.endTick = endTick;
  track.reachedEnd = true;
  sequence.tracks.push_back(std::move(track));
  return sequence;
}

int countOpcode(const Sequence& sequence, std::uint8_t opcode) {
  int n = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) ++n;
    }
  }
  return n;
}

int countNotes(const Sequence& sequence) {
  int n = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == Category::Note) ++n;
    }
  }
  return n;
}

// A one-bar phrase (two notes) at `barStart`, and the same phrase `copies` times.
std::vector<Event> repeatedPhrase(std::int32_t barTicks, int copies, int firstKey = 60) {
  std::vector<Event> events;
  for (int copy = 0; copy < copies; ++copy) {
    const std::int32_t base = static_cast<std::int32_t>(copy) * barTicks;
    events.push_back(noteEvent(base + 0, 48, firstKey + copy * 0));
    events.push_back(noteEvent(base + 96, 48, firstKey + 7 + copy * 0));
  }
  return events;
}

const akseq::midi::MidiMeterPoint kFourFour{0, 4, 4};

}  // namespace

int main() {
  using namespace akseq::midi;

  std::printf("== a repeated bar folds into one counted loop ==\n");
  {
    Sequence sequence = sequenceWithTrack(repeatedPhrase(192, 2), 384);
    MidiRepeatOptions options;
    const MidiRepeatReport report = foldRepeatedBars(sequence, {kFourFour}, options);
    check(report.folds == 1, "one fold is reported");
    check(countOpcode(sequence, 0xC8) == 1, "one LoopStart is written");
    check(countOpcode(sequence, 0xC9) == 1, "one LoopUntil is written");
    check(countNotes(sequence) == 2, "the duplicated phrase is removed, only the first copy stays");
    check(report.eventsRemoved == 2, "two duplicated events are counted as removed");
    const Event* loopUntil = nullptr;
    for (const auto& event : sequence.tracks[0].events) {
      if (event.opcode == 0xC9) loopUntil = &event;
    }
    check(loopUntil != nullptr && loopUntil->operand == 2, "the pass count is 2");
    check(!report.lines.empty(), "the fold is reported per track");
  }

  std::printf("== a differing block is never folded ==\n");
  {
    std::vector<Event> events = repeatedPhrase(192, 2);
    events.back().key = 72;  // the second copy differs
    Sequence sequence = sequenceWithTrack(std::move(events), 384);
    const MidiRepeatReport report = foldRepeatedBars(sequence, {kFourFour}, MidiRepeatOptions{});
    check(report.folds == 0, "a mismatch prevents the fold");
    check(countOpcode(sequence, 0xC8) == 0, "and no loop is written");
    check(countNotes(sequence) == 4, "no note is removed");
  }

  std::printf("== minPasses is honoured ==\n");
  {
    Sequence sequence = sequenceWithTrack(repeatedPhrase(192, 2), 384);
    MidiRepeatOptions options;
    options.minPasses = 3;
    const MidiRepeatReport report = foldRepeatedBars(sequence, {kFourFour}, options);
    check(report.folds == 0, "two copies do not satisfy minPasses 3");
  }

  std::printf("== three copies give a count of three ==\n");
  {
    Sequence sequence = sequenceWithTrack(repeatedPhrase(192, 3), 576);
    const MidiRepeatReport report = foldRepeatedBars(sequence, {kFourFour}, MidiRepeatOptions{});
    check(report.folds == 1, "one fold for three identical bars");
    const Event* loopUntil = nullptr;
    for (const auto& event : sequence.tracks[0].events) {
      if (event.opcode == 0xC9) loopUntil = &event;
    }
    check(loopUntil != nullptr && loopUntil->operand == 3, "the pass count is 3");
    check(countNotes(sequence) == 2, "only the first copy's notes remain");
  }

  std::printf("== minBars=2 folds a two-bar block ==\n");
  {
    std::vector<Event> events;
    for (int copy = 0; copy < 2; ++copy) {
      const std::int32_t base = static_cast<std::int32_t>(copy) * 384;
      events.push_back(noteEvent(base + 0, 48, 60));
      events.push_back(noteEvent(base + 192, 48, 64));
      events.push_back(noteEvent(base + 288, 48, 67));
    }
    Sequence sequence = sequenceWithTrack(std::move(events), 768);
    MidiRepeatOptions options;
    options.minBars = 2;
    const MidiRepeatReport report = foldRepeatedBars(sequence, {kFourFour}, options);
    check(report.folds == 1, "a two-bar block is folded when minBars is 2");
    check(report.barsFolded == 2, "the fold covers two bars");
  }

  std::printf("== pre-existing loop events are ignored and refoldable ==\n");
  {
    std::vector<Event> events = repeatedPhrase(192, 2);
    Event start;
    start.tick = 0;
    start.opcode = 0xC8;
    start.category = Category::Loop;
    Event until;
    until.tick = 192;
    until.opcode = 0xC9;
    until.category = Category::Loop;
    until.operand = 2;
    until.operandBytes = 1;
    events.push_back(start);
    events.push_back(until);
    Sequence sequence = sequenceWithTrack(std::move(events), 384);
    // The module ignores loop markers in signatures; with the same phrase twice it still folds once.
    const MidiRepeatReport report = foldRepeatedBars(sequence, {kFourFour}, MidiRepeatOptions{});
    check(report.folds >= 1, "the phrase is folded even with a stale loop pair present");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
