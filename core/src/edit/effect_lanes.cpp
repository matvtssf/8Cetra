#include "akseq/edit/effect_lanes.h"

#include <algorithm>
#include <cstddef>

#include "akseq/edit/volume_lane.h"

namespace akseq::edit {

using akseq::codec::akao::Event;

namespace {

// A fade's two operands: LENGTH first (0 meaning 256), then the target, exactly as the player reads
// them. Getting this order wrong is what made the first fade measurement rise instead of fall.
std::int32_t fadeLength(const Event& e) {
  return e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
}

// Pushes the point a fade starts from and the one it lands on, so a lane can draw the ramp as one line.
void fadePoints(std::vector<EffectPoint>& points, const Event& e, std::int32_t fromTick, int fromValue,
                int target) {
  points.push_back(EffectPoint{fromTick, fromValue});
  points.push_back(EffectPoint{e.tick + fadeLength(e), target});
}

void addPoint(std::vector<EffectPoint>& points, std::int32_t tick, int value) {
  points.push_back(EffectPoint{tick, value});
}

}  // namespace

const char* effectKindName(EffectKind kind) {
  switch (kind) {
    case EffectKind::Volume:
      return "Volume";
    case EffectKind::Pan:
      return "Pan";
    case EffectKind::VibratoDepth:
      return "Vibrato";
    case EffectKind::TremoloDepth:
      return "Tremolo";
    case EffectKind::ReverbDepth:
      return "Reverb";
    case EffectKind::Count:
      break;
  }
  return "Effect";
}

std::vector<EffectLane> effectLanes(const Sequence& sequence, std::uint8_t track) {
  std::vector<EffectLane> lanes;
  if (track >= sequence.tracks.size()) return lanes;

  EffectLane pan;
  pan.kind = EffectKind::Pan;
  EffectLane vibrato;
  vibrato.kind = EffectKind::VibratoDepth;
  EffectLane tremolo;
  tremolo.kind = EffectKind::TremoloDepth;
  EffectLane reverb;
  reverb.kind = EffectKind::ReverbDepth;

  bool havePan = false;
  bool haveVibrato = false;
  bool haveTremolo = false;
  bool haveReverb = false;

  // The values in force, so a fade knows where it starts.
  int panValue = 64;        // centred, the driver's own default
  int vibratoValue = 0;     // no vibrato until a depth arrives
  int tremoloValue = 0;
  int reverbValue = 0;

  for (const Event& e : sequence.tracks[track].events) {
    switch (e.opcode) {
      case 0xAA:  // Pan
        panValue = static_cast<int>(e.operand) & 0x7F;
        addPoint(pan.points, e.tick, panValue);
        havePan = true;
        break;
      case 0xAB:  // PanFade
        fadePoints(pan.points, e, e.tick, panValue, static_cast<int>(e.raw[1]) & 0x7F);
        panValue = static_cast<int>(e.raw[1]) & 0x7F;
        havePan = true;
        break;
      case 0xB5:  // VibratoDepth
        vibratoValue = static_cast<int>(e.operand) & 0x7F;
        addPoint(vibrato.points, e.tick, vibratoValue);
        haveVibrato = true;
        break;
      case 0xDD:  // VibratoDepthFade
        fadePoints(vibrato.points, e, e.tick, vibratoValue, static_cast<int>(e.raw[1]) & 0x7F);
        vibratoValue = static_cast<int>(e.raw[1]) & 0x7F;
        haveVibrato = true;
        break;
      case 0xB9:  // TremoloDepth
        tremoloValue = static_cast<int>(e.operand) & 0x7F;
        addPoint(tremolo.points, e.tick, tremoloValue);
        haveTremolo = true;
        break;
      case 0xDE:  // TremoloDepthFade
        fadePoints(tremolo.points, e, e.tick, tremoloValue, static_cast<int>(e.raw[1]) & 0x7F);
        tremoloValue = static_cast<int>(e.raw[1]) & 0x7F;
        haveTremolo = true;
        break;
      case 0xC2:  // ReverbOn - the depth itself is unchanged; the effect simply becomes audible, which
        break;    // is why switching it on does not move the lane
      case 0xC3:  // ReverbOff - the depth goes quiet, so the lane drops to zero and stays there
        reverbValue = 0;
        addPoint(reverb.points, e.tick, 0);
        haveReverb = true;
        break;
      case 0xEA:  // ReverbDepth, 16-bit little-endian
        reverbValue = static_cast<int>(e.raw[0]) | (static_cast<int>(e.raw[1]) << 8);
        addPoint(reverb.points, e.tick, reverbValue);
        haveReverb = true;
        break;
      case 0xEB: {  // ReverbDepthFade: length, then a 16-bit target
        const int target = static_cast<int>(e.raw[1]) | (static_cast<int>(e.raw[2]) << 8);
        fadePoints(reverb.points, e, e.tick, reverbValue, target);
        reverbValue = target;
        haveReverb = true;
        break;
      }
      default:
        break;
    }
  }

  // Volume is the combined level and already has its own model, so it is not computed twice.
  const auto volumePoints = volumeLane(sequence, track);
  if (volumePoints.size() > 1) {  // more than the starting state means the track actually touches it
    EffectLane volume;
    volume.kind = EffectKind::Volume;
    for (const auto& point : volumePoints) {
      // volume x expression, in 0..127, which is what the player multiplies.
      const int combined = (point.volume * point.expression) / 127;
      volume.points.push_back(EffectPoint{point.tick, combined});
    }
    lanes.push_back(std::move(volume));
  }

  if (havePan) lanes.push_back(std::move(pan));
  if (haveVibrato) lanes.push_back(std::move(vibrato));
  if (haveTremolo) lanes.push_back(std::move(tremolo));
  if (haveReverb) lanes.push_back(std::move(reverb));

  for (auto& lane : lanes) {
    std::stable_sort(lane.points.begin(), lane.points.end(),
                     [](const EffectPoint& a, const EffectPoint& b) { return a.tick < b.tick; });
  }
  return lanes;
}

}  // namespace akseq::edit
