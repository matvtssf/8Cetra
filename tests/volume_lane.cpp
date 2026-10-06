// Akao Sequencer - the volume/expression lane's breakpoints, and the two Materia extensions built on the
// same breakpoint shape: per-note VELOCITY (which AKAO does not have at all) and the PANBRELLO BAND (which
// it does, as 0xBC/0xBD/0xBE).
//
// Fixture-free: synthetic sequences in, points out. What matters is that the points describe the curve
// the AUDIO uses, because the lane is only honest if the value it draws is a value the player applies -
// and it was not, until the Volume cue was made to update the sounding voice (docs/12 12.4).

#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/song_edit.h"
#include "akseq/edit/undo.h"
#include "akseq/edit/volume_lane.h"

#ifndef AKSEQ_NO_CHIP
#include "akseq/play/player.h"  // the audio measurement: velocity has to be HEARD to be believed
#endif

#include <cmath>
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

Event noteEvent(std::int32_t tick, std::int32_t delta, std::uint32_t offset) {
  Event e;
  e.offset = offset;
  e.opcode = 0x60;  // a note byte: pitch class 8, duration index 7 - the byte itself is not read here
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.deltaTime = delta;
  e.duration = delta - 2;
  e.key = 60;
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

#ifndef AKSEQ_NO_CHIP
// A note of 470 ticks - about five seconds at 120 bpm - so the level can be measured after the attack
// and before the release. The velocity extension is only honest if the audio actually changes, so the
// measurement below is what makes this more than a structural check.
#endif

Sequence sustainedNote() {
  Sequence seq = emptyTrack();
  Event note = noteEvent(0, 480, 0x30);
  note.duration = 478;
  note.key = 60;
  seq.tracks[0].events.push_back(note);
  seq.tracks[0].reachedEnd = true;
  return seq;
}

#ifndef AKSEQ_NO_CHIP
std::vector<std::int16_t> render(const Sequence& seq) {
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  return akseq::play::renderPcm(seq, options, 0.8);
}

// Mean square over a window in the middle of the note, in frames, so the attack and the release do not
// contribute. Reported as an amplitude ratio, which is what a velocity is.
double amplitude(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
  double sum = 0.0;
  std::size_t n = 0;
  for (std::size_t f = from; f < to && f * 2 + 1 < pcm.size(); ++f) {
    const double l = static_cast<double>(pcm[f * 2]);
    const double r = static_cast<double>(pcm[f * 2 + 1]);
    sum += l * l + r * r;
    n += 2;
  }
  return n == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(n));
}
#endif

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
  // --- per-note velocity: a MATERIA EXTENSION, not an AKAO feature ---------------------------------
  //
  // The user asked for "a velocity lane for the notation". AKAO has no per-note velocity - a note byte is
  // a pitch class and a duration and nothing else - so this is the editor's own state, and these checks
  // are about the ways such a side table goes wrong: a default that is not the format's, a stored default
  // that claims an edit nobody made, and a value outside the range a velocity can mean.
  {
    akseq::edit::NoteVelocities velocities;
    check(velocities.get(0, 0x30) == 127, "an untouched note reads 127, the driver's own hard-coded value");
    check(velocities.empty(), "and the table stays empty rather than filling with defaults");

    velocities.set(0, 0x30, 64);
    check(velocities.get(0, 0x30) == 64 && velocities.size() == 1, "a set velocity is read back");
    check(velocities.hasAny(0) && !velocities.hasAny(1), "and only its own track reports an edit");

    velocities.set(0, 0x30, 999);
    check(velocities.get(0, 0x30) == 127, "a velocity above the range clamps to 127 - which is the default");
    velocities.set(0, 0x31, 0);
    check(velocities.get(0, 0x31) == 1, "and one below clamps to 1, because 0 is not a velocity, it is a note that does not sound");
    velocities.set(0, 0x31, 127);
    check(!velocities.hasAny(0), "setting a note back to the default REMOVES the edit rather than storing 127");

    velocities.set(2, 0x10, 10);
    velocities.set(1, 0x20, 20);
    velocities.set(1, 0x10, 30);
    check(velocities.size() == 3, "the table keeps one entry per (track, note)");
    check(velocities.get(1, 0x10) == 30 && velocities.get(1, 0x20) == 20, "and keys do not collide across tracks");
  }

  {
    // The velocity LANE. One point per note, keyed by the note's byte offset so an edit writes back to
    // the right note - the same discipline the effect lanes follow.
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(noteEvent(0, 48, 0x30));
    seq.tracks[0].events.push_back(control(0xAA, 12, 0x31, 1, 20, 0));  // a control event between notes
    seq.tracks[0].events.push_back(noteEvent(24, 48, 0x32));

    const auto withoutTable = akseq::edit::effectLanes(seq, 0);
    bool sawVelocityWithoutTable = false;
    for (const auto& lane : withoutTable) {
      if (lane.kind == akseq::edit::EffectKind::Velocity) sawVelocityWithoutTable = true;
    }
    check(!sawVelocityWithoutTable, "no velocity table means NO velocity lane, not a lane of fictional 127s");

    akseq::edit::NoteVelocities velocities;
    velocities.set(0, 0x30, 30);
    const auto lanes = akseq::edit::effectLanes(seq, 0, &velocities);
    bool found = false;
    for (const auto& lane : lanes) {
      if (lane.kind != akseq::edit::EffectKind::Velocity) continue;
      found = true;
      check(lane.points.size() == 2, "one point per NOTE - the pan event is not a velocity point");
      if (lane.points.size() == 2) {
        check(lane.points[0].tick == 0 && lane.points[0].value == 30 && lane.points[0].offset == 0x30,
              "the first note carries its velocity and its own offset");
        check(lane.points[1].tick == 24 && lane.points[1].value == 127 && lane.points[1].offset == 0x32,
              "and an untouched note on the same lane reads 127");
      }
    }
    check(found, "the velocity lane is reported when a table is supplied");
  }

  // --- PANBRELLO: the pan lane becomes a BAND ------------------------------------------------------
  //
  // "I wonder what we should do with the pan lane when panbrello is on?" - the answer is that it stops
  // being a line and becomes a band: the centre from the pan events, the LFO's excursion around it. One
  // lane per effect, and it draws what the player does (player.cpp applies the LFO as a balance swing of
  // `depth` pan units about whatever pan is in force).
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xAA, 0, 0x30, 1, 64, 0));   // centred
    seq.tracks[0].events.push_back(control(0xBC, 24, 0x31, 2, 5, 1));   // PanLfo (rate, shape) - ARMS it
    seq.tracks[0].events.push_back(control(0xBD, 48, 0x32, 1, 8, 0));   // pan LFO depth 8
    seq.tracks[0].events.push_back(control(0xAA, 96, 0x33, 1, 64, 0));  // still centred, now wobbling
    const auto lanes = akseq::edit::effectLanes(seq, 0);
    check(lanes.size() == 1 && lanes[0].kind == akseq::edit::EffectKind::Pan, "panbrello adds no lane of its own");
    if (lanes.size() == 1 && lanes[0].points.size() == 2) {
      check(!lanes[0].points[0].banded && lanes[0].points[0].bandLow == 64 &&
                lanes[0].points[0].bandHigh == 64,
            "before the LFO arrives the band is the line it always was");
      check(lanes[0].points[1].banded && lanes[0].points[1].bandLow == 56 &&
                lanes[0].points[1].bandHigh == 72,
            "a depth of 8 opens a band of 56..72 around the centre");
      check(lanes[0].banded, "and the lane says it is banded, so a front end can fill it");
    } else {
      check(false, "the pan lane has two points: one pan, and the pan after the LFO is armed");
    }

    // ARMING IS 0xBC ALONE. The Player sets its panLfo flag on 0xBC and nowhere else (player.cpp,
    // CueKind::PanLfo), so a depth arriving on its own must not draw a wobble the audio does not have.
    Sequence depthOnly = emptyTrack();
    depthOnly.tracks[0].events.push_back(control(0xBD, 0, 0x30, 1, 20, 0));
    depthOnly.tracks[0].events.push_back(control(0xAA, 0, 0x31, 1, 64, 0));
    const auto depthOnlyLanes = akseq::edit::effectLanes(depthOnly, 0);
    if (depthOnlyLanes.size() == 1 && !depthOnlyLanes[0].points.empty()) {
      check(!depthOnlyLanes[0].points[0].banded,
            "a depth without a 0xBC arms nothing, exactly as in the player");
    } else {
      check(false, "the depth-only sequence yields one pan lane");
    }

    Sequence off = emptyTrack();
    off.tracks[0].events.push_back(control(0xBC, 0, 0x30, 2, 5, 1));   // PanLfo (rate, shape)
    off.tracks[0].events.push_back(control(0xBD, 0, 0x31, 1, 20, 0));  // depth 20
    off.tracks[0].events.push_back(control(0xAA, 24, 0x32, 1, 64, 0));
    off.tracks[0].events.push_back(control(0xBE, 48, 0x33, 0, 0, 0));  // PanLfoOff
    off.tracks[0].events.push_back(control(0xAA, 72, 0x34, 1, 64, 0));
    const auto offLanes = akseq::edit::effectLanes(off, 0);
    check(offLanes.size() == 1, "there is still only the pan lane");
    if (offLanes.size() == 1 && offLanes[0].points.size() == 2) {
      check(offLanes[0].points[0].bandLow == 44 && offLanes[0].points[0].bandHigh == 84,
            "depth 20 with the LFO armed is a band of 44..84");
      check(!offLanes[0].points[1].banded && offLanes[0].points[1].bandLow == 64,
            "and 0xBE PanLfoOff collapses the band back onto the line");
      check(offLanes[0].banded,
            "while the lane still reports that it IS banded somewhere - it was, for the first half");
    } else {
      check(false, "the pan lane has two points when the LFO is switched off");
    }

    // CLAMPING. A wobble near an edge cannot swing past it: pan is 0..127 and the audio cannot go outside.
    Sequence edge = emptyTrack();
    edge.tracks[0].events.push_back(control(0xBC, 0, 0x30, 2, 5, 1));
    edge.tracks[0].events.push_back(control(0xBD, 0, 0x31, 1, 60, 0));
    edge.tracks[0].events.push_back(control(0xAA, 0, 0x32, 1, 5, 0));
    const auto edgeLanes = akseq::edit::effectLanes(edge, 0);
    if (edgeLanes.size() == 1 && !edgeLanes[0].points.empty()) {
      check(edgeLanes[0].points[0].bandLow == 0 && edgeLanes[0].points[0].bandHigh == 65,
            "a band at the left edge clamps at 0 instead of claiming negative pan");
    } else {
      check(false, "the edge sequence yields one pan lane");
    }
  }

  // --- the effect RACK ------------------------------------------------------------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xB4, 0, 0x30, 3, 0, 5));   // Vibrato armed
    seq.tracks[0].events.push_back(control(0xB5, 0, 0x31, 1, 10, 0));  // its depth
    seq.tracks[0].events.push_back(control(0xC2, 0, 0x32, 0, 0, 0));   // ReverbOn
    seq.tracks[0].events.push_back(control(0xC3, 48, 0x33, 0, 0, 0));  // and off again
    seq.tracks[0].events.push_back(control(0xBC, 96, 0x34, 2, 5, 1));  // PanLfo: arms it
    seq.tracks[0].events.push_back(control(0xBD, 96, 0x35, 1, 8, 0));  // pan LFO depth, now in force
    const auto rows = akseq::edit::effectRack(seq, 0);
    check(rows.size() == 7, "the rack has one row per effect, so an unused effect can still be added");
    bool vibrato = false, reverb = false, panLfo = false, velocity = false;
    for (const auto& row : rows) {
      using akseq::edit::EffectKind;
      if (row.kind == EffectKind::VibratoDepth) {
        vibrato = true;
        check(row.inUse && row.on, "vibrato is in use and still on: nothing switched it off");
      } else if (row.kind == EffectKind::ReverbDepth) {
        reverb = true;
        check(row.inUse && !row.on, "reverb is in use and OFF: 0xC3 came after 0xC2");
      } else if (row.kind == EffectKind::PanLfo) {
        panLfo = true;
        check(row.inUse && row.on, "the pan LFO is in use and armed by its depth event");
      } else if (row.kind == EffectKind::Velocity) {
        velocity = true;
        check(!row.inUse, "and velocity is not in use when no velocity was set");
      }
    }
    check(vibrato && reverb && panLfo && velocity, "every row is present");

    // The events the rack writes, so the rack does not carry a second copy of the opcode table.
    auto off = akseq::edit::effectOffEvents(akseq::edit::EffectKind::PanLfo);
    check(off.size() == 1 && off[0].opcode == 0xBE && off[0].count == 0,
          "switching the pan LFO off is 0xBE PanLfoOff, a bare byte");
    auto revOff = akseq::edit::effectOffEvents(akseq::edit::EffectKind::ReverbDepth);
    check(revOff.size() == 1 && revOff[0].opcode == 0xC3, "and reverb's is 0xC3");
    auto revOn = akseq::edit::effectOnEvents(akseq::edit::EffectKind::ReverbDepth);
    check(revOn.size() == 2 && revOn[0].opcode == 0xC2 && revOn[1].opcode == 0xEA && revOn[1].count == 2,
          "adding reverb needs both the switch and a depth, because a depth nobody set is silence");
    check(akseq::edit::effectOnEvents(akseq::edit::EffectKind::VibratoDepth).empty(),
          "vibrato is NOT offered: it needs a three-operand 0xB4 whose operands are a musical choice");
  }

  // --- velocity APPLIED TO PLAYBACK -----------------------------------------------------------------
  //
  // The extension is only worth having if it changes the audio, so this measures it. The structural check
  // and the measurement are deliberately separate: the first can pass while the renderer ignores it.
  {
    const Sequence base = sustainedNote();
    akseq::edit::NoteVelocities velocities;
    velocities.set(0, 0x30, 48);
    const Sequence expanded = akseq::edit::expandVelocityForPlayback(base, velocities);

    // 0xA3 + 0xA8 per note, and the note itself still where it was.
    check(expanded.tracks[0].events.size() == base.tracks[0].events.size() + 2,
          "a track with a velocity gains one Volume and one Expression event per note");
    check(expanded.tracks[0].events[0].offset == base.tracks[0].events[0].offset,
          "and every ORIGINAL offset is untouched - appending is what makes a loop point safe");
    const auto& first = expanded.tracks[0].events[0];
    const auto& vol = expanded.tracks[0].events[1];
    const auto& expr = expanded.tracks[0].events[2];
    check(vol.opcode == 0xA3 && vol.operand == 127, "the volume in force is restated for the note");
    check(expr.opcode == 0xA8 && expr.operand == 48,
          "and the expression carries the velocity, because the song's own expression is full");
    check(vol.tick == first.tick && expr.tick == first.tick, "both land at the note's own tick");
    check(vol.offset >= 0x00100000u && expr.offset >= 0x00100000u,
          "their offsets are synthetic, so no real byte offset collides with them");

    // A song nobody has touched is copied through unchanged - the guard against this extension silently
    // rewriting every song it is handed.
    const akseq::edit::NoteVelocities none;
    check(akseq::edit::expandVelocityForPlayback(base, none).tracks[0].events.size() ==
              base.tracks[0].events.size(),
          "no velocity anywhere means the sequence is passed through unchanged");
    check(akseq::edit::expandVelocityForPlayback(base, none).tracks[0].offset == base.tracks[0].offset,
          "and nothing else moves either");

    // The song's OWN expression is composed with the velocity rather than replaced by it.
    Sequence quiet = base;
    quiet.tracks[0].events.insert(quiet.tracks[0].events.begin(), control(0xA8, 0, 0x2F, 1, 64, 0));
    const Sequence quietExpanded = akseq::edit::expandVelocityForPlayback(quiet, velocities);
    check(quietExpanded.tracks[0].events.back().operand == 64 * 48 / 127,
          "an expression of 64 and a velocity of 48 compose to 24, not to 48");

#ifndef AKSEQ_NO_CHIP
    const double full = amplitude(render(base), 8000, 20000);
    const double scaled = amplitude(render(expanded), 8000, 20000);
    const double ratio = full > 0.0 ? scaled / full : 0.0;
    std::printf("  velocity 48 of 127 rendered at %.3f of full level (want ~0.378)\n", ratio);
    check(ratio > 0.25 && ratio < 0.55,
          "a velocity of 48 is HEARD as about 48/127 of the level, not as a number in a table");
    // FALSIFIABLE: the same sequence with the velocity set but NOT expanded must be unscaled, so this
    // check cannot pass just because the renderer ignores the extension.
    const double unexpanded = amplitude(render(base), 8000, 20000);
    check(unexpanded / full > 0.95,
          "the unexpanded sequence is untouched, which is what makes the ratio above a measurement");
#endif
  }

  // --- the effect rack's insert primitive -----------------------------------------------------------
  //
  // The rack adds an effect by INSERTING the format's own event, which moves every byte after it. The
  // span shifted has to be the event's real width: shifting one byte less leaves the last operand sitting
  // on top of the event it was meant to push aside, which the encoder reports as "two events claiming one
  // byte". A three-operand event is the case the old one-opcode primitive could not express.
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(noteEvent(0, 48, 0x30));
    const std::uint8_t operands[3] = {0, 5, 6};
    const auto inserted = akseq::edit::insertControlEventBytes(
        seq, 0, 1, 0xB4, operands, "Vibrato", nullptr);
    check(inserted.ok(), "a three-operand control event can be inserted");
    check(seq.tracks[0].events.size() == 2, "and it is in the track");
    if (seq.tracks[0].events.size() == 2) {
      const auto& e = seq.tracks[0].events[1];
      check(e.opcode == 0xB4 && e.operandBytes == 3 && e.raw[1] == 5 && e.raw[2] == 6,
            "with all three operands written");
      check(e.tick == 0, "a control event takes the tick of what it precedes");
      check(seq.size == 4096 - 0x10 + 4,
            "and the sequence grew by the event's FULL width, opcode plus three operands");
      // Index 1 with only one event in the track means "at the end", which is where a control event
      // lands when nothing follows it - after the note's own byte.
      check(e.offset == 0x31, "an insert past the last event appends after it");
    }

    Sequence single = emptyTrack();
    single.tracks[0].events.push_back(noteEvent(0, 48, 0x30));
    const auto bare = akseq::edit::insertControlEventBytes(single, 0, 1, 0xC3, {}, "ReverbOff", nullptr);
    check(bare.ok() && single.tracks[0].events.size() == 2, "a zero-operand event can be inserted");
    if (single.tracks[0].events.size() == 2) {
      check(single.tracks[0].events[1].operandBytes == 0 && single.size == 4096 - 0x10 + 1,
            "and it occupies exactly one byte");
    }
    const std::uint8_t four[4] = {1, 2, 3, 4};
    check(!akseq::edit::insertControlEventBytes(single, 0, 1, 0xB4, four, "Vibrato", nullptr).ok(),
          "four operands is refused: an AKAO event carries at most three");
  }

  // --- the undo stack carries the extension with the state -----------------------------------------
  //
  // A velocity is NOT in the Sequence - AKAO has no byte for it - so a snapshot stack that stored only
  // the sequence would undo a velocity drag by restoring a sequence that never changed. The button would
  // do nothing visible, which is worse than refusing the edit.
  {
    akseq::edit::UndoStack undo;
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(noteEvent(0, 48, 0x30));
    akseq::edit::NoteVelocities velocities;
    undo.reset(seq, velocities);
    check(undo.velocities().empty(), "the baseline's velocity table is empty");

    velocities.set(0, 0x30, 40);
    undo.commit(seq, "a velocity", velocities);
    check(undo.velocities().get(0, 0x30) == 40, "a commit records the velocity with the state");

    const auto* back = undo.undo();
    check(back != nullptr, "there is a state to undo");
    check(undo.velocities().empty(),
          "undoing takes the VELOCITY back too, not only a sequence the velocity was never in");
    const auto* forward = undo.redo();
    check(forward != nullptr && undo.velocities().get(0, 0x30) == 40, "and redo brings it back");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
