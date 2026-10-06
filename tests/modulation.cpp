// Akao Sequencer — modulation spans, the data behind the track list's modulation badges.
//
// Fixture-free: hand-built event streams whose opcodes are known, so the check is against arithmetic
// rather than against the decoder having agreed with itself.
//
// The interesting property is that the state is STICKY. A 0xB4 sets rate and shape, a 0xB5 sets the
// depth, and they persist across notes until changed, so a span is not simply "the events between two
// opcodes" - a 0xB5 arriving mid-span must change the depth WITHOUT starting a new span, and a 0xB6
// must close it.

#include "akseq/edit/modulation.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::edit::ModulationSpan;
using akseq::edit::modulationSpans;
using akseq::edit::setModulation;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

Event control(std::int32_t tick, std::uint8_t opcode, int a = 0, int b = 0, int c = 0,
              std::size_t operands = 1) {
  Event e;
  e.tick = tick;
  e.opcode = opcode;
  e.operandBytes = static_cast<std::uint8_t>(operands);
  e.category = Category::Control;
  e.raw[0] = static_cast<std::uint8_t>(a);
  e.raw[1] = static_cast<std::uint8_t>(b);
  e.raw[2] = static_cast<std::uint8_t>(c);
  return e;
}

Sequence sequenceOf(std::vector<std::vector<Event>> tracks) {
  Sequence seq;
  seq.ppqn = 48;
  for (auto& events : tracks) {
    Track track;
    track.events = std::move(events);
    seq.tracks.push_back(std::move(track));
  }
  return seq;
}

}  // namespace

int main() {
  std::printf("modulation: where a track's vibrato and tremolo are on\n");

  std::printf("[1] an on and an off make exactly one span\n");
  {
    const Sequence seq = sequenceOf({{control(0, 0xB4, 96, 1, 6, 3), control(480, 0xB6),
                                      control(0, 0xB5, 10)}});
    const auto spans = modulationSpans(seq);
    check(spans.size() == 1, "one span");
    if (spans.size() == 1) {
      const ModulationSpan& s = spans[0];
      check(s.track == 0 && !s.isTremolo, "track 0, vibrato");
      check(s.startTick == 0 && s.endTick == 480, "spans tick 0 to 480");
      check(!s.stillOn, "and is closed");
      check(s.delay == 96 && s.rate == 1 && s.shape == 6, "carries delay, rate and shape");
    }
  }

  std::printf("[2] the depth is separate and does NOT open a span on its own\n");
  {
    // A 0xB5 with no 0xB4 is a depth for nothing. The player's own tests assert that a rate and a shape
    // with no depth modulate nothing; this is the same fact from the other side.
    const Sequence depthAlone = sequenceOf({{control(0, 0xB5, 10)}});
    check(modulationSpans(depthAlone).empty(), "a depth alone is not a span");

    // And inside a span it adjusts the depth without splitting it.
    const Sequence within = sequenceOf({{control(0, 0xB4, 0, 5, 6, 3), control(96, 0xB5, 10),
                                          control(192, 0xB5, 20), control(480, 0xB6)}});
    const auto spans = modulationSpans(within);
    check(spans.size() == 1, "0xB5 events do not split the span");
    if (spans.size() == 1) {
      check(spans[0].startTick == 0 && spans[0].endTick == 480, "the span still runs 0 to 480");
    }
  }

  std::printf("[3] vibrato and tremolo are separate states\n");
  {
    const Sequence seq = sequenceOf({{control(0, 0xB4, 0, 1, 6, 3), control(100, 0xB8, 0, 1, 6, 3),
                                      control(200, 0xBA), control(300, 0xB6)}});
    const auto spans = modulationSpans(seq);
    check(spans.size() == 2, "two spans: the vibrato closed when the tremolo opened");
    if (spans.size() == 2) {
      check(!spans[0].isTremolo && spans[0].startTick == 0 && spans[0].endTick == 100,
            "the vibrato spans 0 to 100");
      check(spans[1].isTremolo && spans[1].startTick == 100 && spans[1].endTick == 200,
            "the tremolo spans 100 to 200");
    }

    // A 0xB6 must not close a tremolo.
    const Sequence crossTalk = sequenceOf({{control(0, 0xB8, 0, 1, 6, 3), control(50, 0xB6),
                                            control(100, 0xBA)}});
    const auto cross = modulationSpans(crossTalk);
    check(cross.size() == 1 && cross[0].isTremolo && cross[0].endTick == 100,
          "a vibrato-off does not close a tremolo");
  }

  std::printf("[4] a span still on at the end of the track is reported as such\n");
  {
    const Sequence seq = sequenceOf({{control(0, 0xA0), control(240, 0xB4, 24, 2, 9, 3)}});
    const auto spans = modulationSpans(seq);
    check(spans.size() == 1, "one open span");
    if (spans.size() == 1) {
      check(spans[0].stillOn, "and it is marked still on");
      check(spans[0].endTick == 240, "ending at the track's last tick");
      check(spans[0].delay == 24 && spans[0].rate == 2 && spans[0].shape == 9,
            "with its own settings");
    }
    // An off with nothing on must not invent a span.
    check(modulationSpans(sequenceOf({{control(0, 0xB6)}})).empty(), "an off alone makes no span");
  }

  std::printf("[5] spans of several tracks come back in tick order\n");
  {
    const Sequence seq = sequenceOf({
        {control(0, 0xB4, 0, 1, 6, 3), control(900, 0xB6)},
        {control(100, 0xB8, 0, 1, 6, 3), control(400, 0xBA)},
    });
    const auto spans = modulationSpans(seq);
    check(spans.size() == 2, "two spans");
    if (spans.size() == 2) {
      check(spans[0].track == 0 && spans[0].startTick == 0, "the earlier one first");
      check(spans[1].track == 1 && spans[1].startTick == 100, "then the later");
    }
  }

  std::printf("[6] the settings are editable, and a refusal changes nothing\n");
  {
    // The point of the setter: the user asked for a modal with EDITABLE settings, and writing back is
    // the half that can be wrong in a way no window would show.
    Sequence seq = sequenceOf({{control(0, 0xB4, 96, 1, 6, 3), control(0, 0xB5, 10),
                                control(480, 0xB6)}});
    const auto before = modulationSpans(seq);
    check(before.size() == 1, "one span to edit");
    if (before.size() == 1) {
      check(before[0].onEvent != ModulationSpan::kNoEvent, "the span knows its 0xB4");
      check(before[0].depthEvent != ModulationSpan::kNoEvent, "and its 0xB5");
      check(setModulation(seq, before[0], 24, 3, 9, 40), "the edit is accepted");

      // Round-trip: re-deriving the spans must show the new values, which is what the UI would draw.
      const auto after = modulationSpans(seq);
      check(after.size() == 1, "still one span after the edit");
      if (after.size() == 1) {
        check(after[0].delay == 24 && after[0].rate == 3 && after[0].shape == 9 && after[0].depth == 40,
              "the new delay, rate, shape and depth are all in force");
        check(after[0].startTick == 0 && after[0].endTick == 480,
              "and the span still covers the same ticks");
      }
      // The operands are inline, so an edit must not change the event's size or its byte offset -
      // which is what lets the encoder reproduce the rest of the stream untouched.
      const auto& ev = seq.tracks[0].events;
      check(ev.size() == 3, "no event was added or removed");
      check(ev[0].operandBytes == 3 && ev[1].operandBytes == 1, "and no operand count changed");
    }

    // A span whose song never sets a depth: asking to change one is refused rather than dropped, and
    // the refusal must leave the sequence EXACTLY as it was.
    Sequence noDepth = sequenceOf({{control(0, 0xB4, 96, 1, 6, 3)}});
    const auto spansNoDepth = modulationSpans(noDepth);
    check(spansNoDepth.size() == 1, "a span with no depth is still a span");
    if (spansNoDepth.size() == 1) {
      const std::uint8_t opBefore = noDepth.tracks[0].events[0].opcode;
      const std::uint8_t dBefore = noDepth.tracks[0].events[0].raw[0];
      check(!setModulation(noDepth, spansNoDepth[0], 10, 2, 6, 50),
            "changing a depth that has no event is refused");
      check(noDepth.tracks[0].events[0].opcode == opBefore &&
                noDepth.tracks[0].events[0].raw[0] == dBefore,
            "and the refusal changed nothing at all");
      // The settings that CAN be changed still can.
      check(setModulation(noDepth, spansNoDepth[0], 10, 2, 6, 0),
            "but delay, rate and shape can be changed without a depth event");
    }

    // An index that is not the span's own event must be refused rather than written over: corrupting
    // the stream in a way that still encodes and still plays is the worst kind of wrong.
    Sequence wrong = sequenceOf({{control(0, 0xB4, 96, 1, 6, 3)}});
    ModulationSpan forged;
    forged.track = 0;
    forged.onEvent = 99;
    check(!setModulation(wrong, forged, 1, 1, 1, 0), "an out-of-range event index is refused");
    ModulationSpan wrongOpcode;
    wrongOpcode.track = 0;
    wrongOpcode.onEvent = 0;
    wrongOpcode.isTremolo = true;  // the event there is a 0xB4, not a 0xB8
    check(!setModulation(wrong, wrongOpcode, 1, 1, 1, 0), "an opcode mismatch is refused");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
