#include "akseq/edit/volume_lane.h"

#include <algorithm>
#include <cstddef>

namespace akseq::edit {

using akseq::codec::akao::Event;

std::vector<VolumePoint> volumeLane(const Sequence& sequence, std::uint8_t track) {
  std::vector<VolumePoint> points;
  if (track >= sequence.tracks.size()) return points;

  // The driver's starting state, so a track that never touches a volume still has a line to draw.
  VolumePoint current;
  current.tick = 0;
  points.push_back(current);

  for (const Event& e : sequence.tracks[track].events) {
    switch (e.opcode) {
      case 0xA3:  // Volume
        current.volume = static_cast<int>(e.operand) & 0x7F;
        current.volumeOffset = e.offset;  // so a drag on this point can write the operand back
        current.tick = e.tick;
        current.fadeStart = false;
        current.fadeEnd = false;
        points.push_back(current);
        break;
      case 0xA8:  // Expression
        current.expression = static_cast<int>(e.operand) & 0x7F;
        current.expressionOffset = e.offset;
        current.tick = e.tick;
        current.fadeStart = false;
        current.fadeEnd = false;
        points.push_back(current);
        break;
      case 0xA9: {  // ExpressionFade: length then target, exactly as the player reads them
        const std::int32_t length = e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
        const int target = static_cast<int>(e.raw[1]) & 0x7F;
        // Where it starts - the level in force when the fade arrives - and where it lands. The lane
        // draws the straight line between them, which is the ramp the player emits as steps.
        VolumePoint from = current;
        from.tick = e.tick;
        // The fade's own event owns both ends of the ramp, so both carry its offset - and editing the
        // START point of a fade is editing its LENGTH, while editing the END is editing its target.
        from.expressionOffset = e.offset;
        from.fadeStart = true;
        from.fadeEnd = false;
        points.push_back(from);
        current.expression = target;
        current.expressionOffset = e.offset;
        current.tick = e.tick + length;
        current.fadeStart = false;
        current.fadeEnd = true;
        points.push_back(current);
        break;
      }
      default:
        break;
    }
  }

  // Sorted by tick and stable within a tick, so a volume and an expression arriving on the same tick are
  // applied in the order the events carry them.
  std::stable_sort(points.begin(), points.end(),
                   [](const VolumePoint& a, const VolumePoint& b) { return a.tick < b.tick; });
  return points;
}

}  // namespace akseq::edit
