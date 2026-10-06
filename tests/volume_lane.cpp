// Akao Sequencer - the volume/expression lane's breakpoints.
//
// Fixture-free: synthetic sequences in, points out. What matters is that the points describe the curve
// the AUDIO uses, because the lane is only honest if the value it draws is a value the player applies -
// and it was not, until the Volume cue was made to update the sounding voice (docs/12 12.4).

#include "akseq/edit/volume_lane.h"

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

Event control(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, int operands,
              int first, int second) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = static_cast<std::uint8_t>(operands);
  e.category = Category::Control;
  e.tick = tick;
  e.operand = operands == 1 ? first : 0;
  e.raw[0] = static_cast<std::uint8_t>(first);
  e.raw[1] = static_cast<std::uint8_t>(second);
  return e;
}

Sequence emptyTrack() {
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
  using akseq::edit::volumeLane;

  std::printf("volume / expression lane\n");

  {
    // A track that never touches a volume is NOT silent, so the lane is one point at full - an empty
    // lane would draw as silence and read as a bug in the song.
    const auto points = volumeLane(emptyTrack(), 0);
    check(points.size() == 1, "a track with no volume events yields one point, not none");
    if (points.size() == 1) {
      check(points[0].tick == 0 && points[0].volume == 127 && points[0].expression == 127,
            "and that point is the driver's starting state: full volume, full expression");
    }
  }

  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA3, 0, 0x20, 1, 100, 0));
    seq.tracks[0].events.push_back(control(0xA8, 48, 0x21, 1, 50, 0));
    const auto points = volumeLane(seq, 0);
    check(points.size() == 3, "a volume and an expression make three points with the starting one");
    if (points.size() == 3) {
      check(points[1].tick == 0 && points[1].volume == 100 && points[1].expression == 127,
            "the volume change carries the expression in force");
      check(points[2].tick == 48 && points[2].volume == 100 && points[2].expression == 50,
            "and the expression change carries the volume in force");
    }
  }

  {
    // THE FADE: two points, and the lane draws the line between them. The ramp is NOT recomputed here -
    // one statement of the curve, drawn by interpolation.
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA3, 0, 0x20, 1, 100, 0));
    seq.tracks[0].events.push_back(control(0xA8, 0, 0x21, 1, 50, 0));
    seq.tracks[0].events.push_back(control(0xA9, 96, 0x22, 2, 96, 0));  // length 96, target 0
    const auto points = volumeLane(seq, 0);
    check(points.size() == 5, "a fade adds a point where it starts and one where it lands");
    if (points.size() == 5) {
      check(points[3].tick == 96 && points[3].expression == 50, "the fade starts from the level in force");
      check(points[4].tick == 192 && points[4].expression == 0, "and lands at the target 96 ticks later");
    }
  }

  {
    // A raw length of 0 means 256, the same rule the player applies.
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA9, 0, 0x20, 2, 0, 0));
    const auto points = volumeLane(seq, 0);
    check(points.size() == 3, "a fade still yields its start and end points");
    if (points.size() == 3) {
      check(points[2].tick == 256, "a raw length of 0 means 256 ticks, as it does in the player");
    }
  }

  {
    // Bit 7 is masked off both controllers, exactly as the player masks it.
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA3, 0, 0x20, 1, 0x80 | 64, 0));
    const auto points = volumeLane(seq, 0);
    check(points.size() == 2 && points[1].volume == 64, "the top bit is masked off the volume");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
