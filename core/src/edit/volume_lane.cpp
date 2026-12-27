#include "akseq/edit/volume_lane.h"

#include "akseq/edit/effect_lanes.h"

#include <algorithm>
#include <cmath>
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

  // SOURCE-BYTE DIALECTS HAVE THEIR OWN VOLUME COMMANDS, whose bytes collide with AKAO's note/tie family.
  // Read the lane from the SAME dialect walk the Volume tab draws (`effectLanes`, effect_lanes.cpp) so a
  // LevelNode and the line cannot disagree. Lufia `$F1`, N-SPC `$ED/$E7`, Suzuki `$E2` and Capcom `$07`
  // all land here; a document with no such command still reports only its default level.
  if (sequence.driver == akseq::codec::akao::SourceDriver::NinSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::SuzukiSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::CapcomSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::KonamiSnes) {
    for (const EffectLane& lane : effectLanes(sequence, track)) {
      if (lane.kind != EffectKind::Volume) continue;
      for (std::size_t i = 0; i < lane.points.size(); ++i) {
        const EffectPoint& point = lane.points[i];
        VolumePoint converted;
        converted.tick = point.tick;
        converted.volume = std::clamp(point.value, 0, 127);
        converted.expression = 127;
        converted.volumeOffset =
            point.offset != 0xFFFFFFFFu ? point.offset : 0xFFFFFFFFu;
        converted.expressionOffset = (point.fadeStart || point.fadeEnd)
                                        ? converted.volumeOffset
                                        : 0xFFFFFFFFu;
        converted.fadeStart = point.fadeStart;
        converted.fadeEnd = point.fadeEnd;
        converted.fadeTarget = point.fadeEnd
                                   ? point.value
                                   : (point.fadeStart && i + 1 < lane.points.size()
                                          ? std::clamp(lane.points[i + 1].value, 0, 127)
                                          : -1);
        points.push_back(converted);
      }
      break;
    }
    if (points.size() > 1) {
      std::stable_sort(points.begin(), points.end(),
                       [](const VolumePoint& a, const VolumePoint& b) { return a.tick < b.tick; });
    }
    return points;
  }

  // THE FADE IN FLIGHT. See the header for why this exists: a fade that is interrupted by the next
  // volume/expression event never lands, and drawing its landing point anyway put the polyline's
  // points out of tick order and made every following ramp point the wrong way.
  bool fading = false;
  std::int32_t fadeStartTick = 0;
  std::int32_t fadeEndTick = 0;
  int fadeFromValue = 0;
  int fadeToValue = 0;
  std::uint32_t fadeOffset = 0xFFFFFFFFu;

  const auto valueInForceAt = [&](std::int32_t tick) {
    if (!fading) return current.expression;
    if (tick <= fadeStartTick) return fadeFromValue;
    if (tick >= fadeEndTick) return fadeToValue;
    const double fraction = static_cast<double>(tick - fadeStartTick) /
                            static_cast<double>(fadeEndTick - fadeStartTick);
    return fadeFromValue +
           static_cast<int>(std::lround((fadeToValue - fadeFromValue) * fraction));
  };

  // Emit the point where the fade stops mattering: its own landing if it got there, otherwise where it
  // was cut. Only a landing keeps the fade's own operand, because dragging it is what edits the target;
  // a cut point is arithmetic on a fade the sequence cancelled, so it carries no handle.
  const auto closeFade = [&](std::int32_t atTick) {
    VolumePoint point = current;
    point.tick = atTick;
    point.expression = valueInForceAt(atTick);
    point.fadeStart = false;
    point.fadeEnd = atTick >= fadeEndTick;
    point.expressionOffset = point.fadeEnd ? fadeOffset : 0xFFFFFFFFu;
    // The target the 0xA9 named, whether the fade landed or was cut. A cut point's `expression` is the
    // INTERPOLATED level (what the lane must draw); this is what it was aiming at (level_nodes.h shows it).
    point.fadeTarget = fadeToValue;
    point.fadeLengthTicks = fadeEndTick - fadeStartTick;
    points.push_back(point);
    current.expression = point.expression;
    current.expressionOffset = point.expressionOffset;
    current.fadeTarget = -1;
    fading = false;
  };

  for (const Event& e : sequence.tracks[track].events) {
    if (e.category != akseq::codec::akao::Category::Control) continue;
    if (e.opcode != 0xA3 && e.opcode != 0xA8 && e.opcode != 0xA9) continue;

    // Close the fade in flight BEFORE this event is applied: at its own landing when this event is at or
    // after it, and cut at this event's tick when it arrives first.
    if (fading && e.tick >= fadeStartTick) {
      closeFade(e.tick < fadeEndTick ? e.tick : fadeEndTick);
    }

    switch (e.opcode) {
      case 0xA3:  // Volume
        current.volume = static_cast<int>(e.operand) & 0x7F;
        current.volumeOffset = e.offset;  // so a drag on this point can write the operand back
        current.tick = e.tick;
        current.fadeStart = false;
        current.fadeEnd = false;
        current.fadeTarget = -1;  // a set is not part of any fade
        points.push_back(current);
        break;
      case 0xA8:  // Expression
        current.expression = static_cast<int>(e.operand) & 0x7F;
        current.expressionOffset = e.offset;
        current.tick = e.tick;
        current.fadeStart = false;
        current.fadeEnd = false;
        current.fadeTarget = -1;  // a set is not part of any fade
        points.push_back(current);
        break;
      case 0xA9: {  // ExpressionFade: length then target, exactly as the player reads them
        const std::int32_t length = e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
        const int target = static_cast<int>(e.raw[1]) & 0x7F;
        // Where it starts - the level IN FORCE when the fade arrives, which is the interrupted fade's
        // own value when one was just cut - and where it aims. The lane draws the straight line between
        // them, which is the ramp the player emits as steps.
        VolumePoint from = current;
        from.tick = e.tick;
        // The fade's own event owns both ends of the ramp, so both carry its offset - and editing the
        // START point of a fade is editing its LENGTH, while editing the END is editing its target.
        from.expressionOffset = e.offset;
        from.fadeStart = true;
        from.fadeEnd = false;
        from.fadeTarget = target;
        from.fadeLengthTicks = length;
        points.push_back(from);

        fadeStartTick = e.tick;
        fadeEndTick = e.tick + length;
        fadeFromValue = from.expression;
        fadeToValue = target;
        fadeOffset = e.offset;
        fading = true;

        current.expression = target;
        current.expressionOffset = e.offset;
        current.tick = fadeEndTick;
        current.fadeTarget = -1;  // only the fade's own points carry the target; the state after it is a level
        break;
      }
      default:
        break;
    }
  }

  // A fade nothing interrupted lands at its own end tick.
  if (fading) closeFade(fadeEndTick);

  // Sorted by tick and stable within a tick, so a volume and an expression arriving on the same tick are
  // applied in the order the events carry them. The walk already emits in tick order; this is the
  // guarantee rather than the mechanism, because a caller may hand over events that are not sorted.
  std::stable_sort(points.begin(), points.end(),
                   [](const VolumePoint& a, const VolumePoint& b) { return a.tick < b.tick; });
  return points;
}

}  // namespace akseq::edit
