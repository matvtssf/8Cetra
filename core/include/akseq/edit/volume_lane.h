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
};

// The breakpoints, in tick order, beginning with the driver's starting state at tick 0.
//
// A note on the STARTING VALUE: the driver begins at 127 for both, so a track with no volume events at
// all reports one point at 127 - not an empty lane. An empty lane would read as silence, and a track
// that never sets a volume is not silent.
[[nodiscard]] std::vector<VolumePoint> volumeLane(const Sequence& sequence, std::uint8_t track);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_VOLUME_LANE_H
