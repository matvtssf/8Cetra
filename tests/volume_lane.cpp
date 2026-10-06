// Akao Sequencer - the volume/expression lane's breakpoints.
//
// Fixture-free: synthetic sequences in, points out. What matters is that the points describe the curve
// the AUDIO uses, because the lane is only honest if the value it draws is a value the player applies -
// and it was not, until the Volume cue was made to update the sounding voice (docs/12 12.4).

#include "akseq/edit/effect_lanes.h"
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

  // --- the generalised lanes ----------------------------------------------------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xAA, 0, 0x20, 1, 100, 0));       // pan right
    seq.tracks[0].events.push_back(control(0xAB, 48, 0x21, 2, 48, 20));      // pan fade to 20 over 48
    seq.tracks[0].events.push_back(control(0xB5, 0, 0x22, 1, 10, 0));        // vibrato depth
    seq.tracks[0].events.push_back(control(0xEA, 0, 0x23, 2, 0x34, 0x12));   // reverb depth 0x1234
    const auto lanes = akseq::edit::effectLanes(seq, 0);
    check(lanes.size() == 3, "pan, vibrato and reverb get a lane each - and NO empty volume lane");
    bool foundPan = false;
    bool foundVib = false;
    bool foundRev = false;
    for (const auto& lane : lanes) {
      if (lane.kind == akseq::edit::EffectKind::Pan) {
        foundPan = true;
        // pan at 100, then the fade's two points: the level in force, then the target.
        check(lane.points.size() == 3, "a pan and a pan fade make three points");
        if (lane.points.size() == 3) {
          check(lane.points[0].value == 100, "pan starts at 100");
          check(lane.points[1].value == 100 && lane.points[2].value == 20,
                "and the fade runs from the value in force to its target");
          check(lane.points[2].tick == 96, "landing 48 ticks after it starts");
        }
      } else if (lane.kind == akseq::edit::EffectKind::VibratoDepth) {
        foundVib = true;
        check(lane.points.size() == 1 && lane.points[0].value == 10, "the vibrato depth is one point");
      } else if (lane.kind == akseq::edit::EffectKind::ReverbDepth) {
        foundRev = true;
        // 16-BIT: two operands, little-endian. A one-byte read would give 0x34 and lose the high half.
        check(lane.points.size() == 1 && lane.points[0].value == 0x1234,
              "the reverb depth is read as 16 bits, not one byte");
      }
    }
    check(foundPan && foundVib && foundRev, "all three kinds are reported");
  }

  {
    // ReverbOff drops the lane to zero - an effect switched off is a lane that falls, not one that
    // disappears, because the user needs to see where it stopped.
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xEA, 0, 0x20, 2, 0x00, 0x20));  // depth 0x2000
    seq.tracks[0].events.push_back(control(0xC3, 48, 0x21, 0, 0, 0));       // ReverbOff
    const auto lanes = akseq::edit::effectLanes(seq, 0);
    check(lanes.size() == 1, "only reverb is reported");
    if (lanes.size() == 1) {
      check(lanes[0].points.size() == 2, "the depth and the switch-off are two points");
      if (lanes[0].points.size() == 2) {
        check(lanes[0].points[1].tick == 48 && lanes[0].points[1].value == 0,
              "ReverbOff drops it to zero at its own tick");
      }
    }
  }
  // --- the points know WHICH EVENT they came from, so an edit can be written back -------------------
  //
  // Without this the editor would have to GUESS which 0xA3 produced a breakpoint, and a guess that is
  // right until two events share a tick is the kind of thing that produces a lane disagreeing with the
  // audio. The starting point at tick 0 deliberately has NO event - it is the driver's default, not a
  // setting - and says so with 0xFFFFFFFF rather than pointing at something arbitrary.
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA3, 0, 0x20, 1, 90, 0));
    seq.tracks[0].events.push_back(control(0xA8, 24, 0x21, 1, 80, 0));
    seq.tracks[0].events.push_back(control(0xA9, 48, 0x22, 2, 24, 60));
    const auto lane = akseq::edit::volumeLane(seq, 0);
    check(lane.size() == 5, "volume, expression and both fade ends make five points");
    if (lane.size() == 5) {
      check(lane[0].tick == 0 && lane[0].volumeOffset == 0xFFFFFFFFu,
            "the tick-0 default carries no event, because it is not a setting");
      check(lane[1].volumeOffset == 0x20, "the volume point names the 0xA3 that produced it");
      check(lane[2].expressionOffset == 0x21, "the expression point names the 0xA8");
      check(lane[3].expressionOffset == 0x22 && lane[3].tick == 48,
            "the fade's START names the fade event");
      check(lane[4].expressionOffset == 0x22 && lane[4].tick == 72,
            "and so does its end, which lands length ticks later");
    }
  }
  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
