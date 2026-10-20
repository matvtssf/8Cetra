// Akao Sequencer — the volume/expression lane, for drawing what the audio actually uses.
//
// 0xA3 Volume and 0xA8 Expression are two separate controllers that MULTIPLY, as MIDI CC7 and CC11 do.
// 0xA9 ExpressionFade slides the expression to a target over a length in ticks. This produces the
// BREAKPOINTS of that curve for one track, so an editor can draw it.
//
// IT DELIBERATELY DOES NOT COMPUTE THE RAMP. The player emits a fade as a run of instant values, and a
// lane draws the same thing by interpolating between two points. Reproducing the player's step spacing
// here would be a second implementation of the same arithmetic with nothing keeping the two together -
// and this project has already paid for that once, with the slur rule. Two points and a straight line
// between them is the same curve, stated once.
//
// A FADE IN FLIGHT IS CUT BY THE NEXT EVENT, AND THAT IS WHAT THE PLAYER DOES. The user's report:
// "the expression fadeout is not displaying correctly in the volume envelope in the sequence viewer".
// It was two defects in one shape, and both came from writing each fade's endpoints down as if no other
// event existed:
//
//   1. AN INTERRUPTED FADE WAS DRAWN AS IF IT HAD LANDED. FF6's `$C4` is a TRUE IMMEDIATE that cancels a
//      running fade (FF5's converter comment says the same of its `$D2`), and FF6's `$C5` fades OVERLAP:
//      "118 Gau" starts its next one 186 ticks after a 192-tick one. The old code still pushed the
//      interrupted fade's landing point at `start + length`, i.e. AFTER the event that cancelled it, so
//      the polyline went ... -> 50 -> 0 -> 20 ... where the audio goes ... -> 50 -> (down) -> 20 ...
//      Every ramp after an overlapped fade therefore pointed the WRONG WAY, which is precisely what a
//      reader sees as "the fadeout is not displaying correctly".
//
//   2. A FADE'S START VALUE WAS THE PREVIOUS TARGET, not the level in force when it starts. Those agree
//      only when the previous fade had already landed, which is exactly the case the old code assumed.
//
// So the lane now tracks the fade in flight, computes the level in force at any tick from it, and closes
// it at its own landing OR at the tick of the event that interrupts it - whichever comes first. The cut
// point carries no edit handle, because there is no operand behind it: it is arithmetic on the fade that
// was cancelled, not a setting.

#ifndef AKSEQ_EDIT_VOLUME_LANE_H
#define AKSEQ_EDIT_VOLUME_LANE_H

#include <cstdint>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"

namespace akseq::edit {

using akseq::codec::akao::Sequence;

struct VolumePoint {
  std::int32_t tick = 0;
  int volume = 127;      // 0xA3, the track's own level
  int expression = 127;  // 0xA8, multiplied on top of it
  // WHICH EVENT EACH HALF CAME FROM, so an edit can be written back to the operand that produced it.
  // A byte offset rather than an index: the player COPIES events when it unrolls loops, so an index into
  // the copy is not an index into the sequence. 0xFFFFFFFF means "no such event", which is the honest
  // state at tick 0 where the value is the driver's own default and no operand exists to edit.
  std::uint32_t volumeOffset = 0xFFFFFFFFu;
  std::uint32_t expressionOffset = 0xFFFFFFFFu;
  bool fadeStart = false;
  bool fadeEnd = false;
  // THE TARGET A FADE WAS AIMING AT, in the format's 0..127 units, for the points of a fade: its start,
  // its landing, and the CUT point of an interrupted fade. -1 for a point that is not part of a fade.
  //
  // WHY THE CUT NEEDS IT. A cut point's `expression` is the INTERPOLATED level in force at the cut, which
  // is what the lane must draw; the target the cancelled 0xA9 named is a different number and is otherwise
  // unrecoverable from the lane. The level-node view (level_nodes.h) shows it, and reports the direction of
  // the fade the user actually wrote rather than the direction of the fragment that survived.
  int fadeTarget = -1;
  // THE LENGTH THE FADE WAS GIVEN, in ticks (the 0xA9's first operand, with a raw 0 meaning 256, exactly as
  // the player reads it). 0 for a point that is not part of a fade. A CUT point needs this as well as the
  // target: the fragment the lane drew ran only part of the way, and "aimed at 20 over 192 ticks, cut after
  // 96" is the honest sentence - neither number is recoverable from the interpolated cut value itself.
  std::int32_t fadeLengthTicks = 0;
};

// The breakpoints, in tick order, beginning with the driver's starting state at tick 0.
//
// A note on the STARTING VALUE: the driver begins at 127 for both, so a track with no volume events at
// all reports one point at 127 - not an empty lane. An empty lane would read as silence, and a track
// that never sets a volume is not silent.
[[nodiscard]] std::vector<VolumePoint> volumeLane(const Sequence& sequence, std::uint8_t track);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_VOLUME_LANE_H
