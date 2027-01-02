#pragma once

// PSG volume-envelope composition for the Genesis-family renderer and VGM writer.
//
// A converted sample already carries an amplitude contour fitted from its PCM (attack,
// decay, sustain level, sustain decay, release).  A track may ALSO state an instrument
// ADSR lane in the hub.  The old PSG path replaced the sample contour with the lane
// whenever the lane had any shape, so a sustaining instrument envelope made a decaying
// timpani sample ring forever.  These helpers combine the two: the sample's amplitude
// contour stays in force, and the instrument ADSR attenuates it further.  When either
// side is neutral the other side is preserved exactly.

#include "akseq/hub/hub_score.h"

#include <algorithm>

namespace akseq::play {

struct PsgEnvelopeShape {
  bool active = false;
  float attackSec = 0.0f;
  float decaySec = 0.0f;
  float sustainLevel = 1.0f;
  float sustainDecaySec = 0.0f;
  float releaseSec = 0.05f;
};

[[nodiscard]] inline bool instrumentEnvelopeHasShape(const hub::HubAdsrLane& lane) noexcept {
  return lane.decaySeconds > 0.001 || lane.sustainLevel < 0.99 ||
         lane.sustainDecaySeconds > 0.001 || lane.attackSeconds > 0.005 ||
         lane.releaseSeconds > 0.02;
}

[[nodiscard]] inline PsgEnvelopeShape psgEnvelopeFromInstrument(
    const hub::HubAdsrLane& lane) noexcept {
  PsgEnvelopeShape shape;
  shape.active = true;
  shape.attackSec = static_cast<float>(std::clamp(lane.attackSeconds, 0.0, 0.5));
  shape.decaySec = static_cast<float>(std::clamp(lane.decaySeconds, 0.005, 1.5));
  shape.sustainLevel = static_cast<float>(std::clamp(lane.sustainLevel, 0.02, 1.0));
  shape.sustainDecaySec =
      static_cast<float>(std::clamp(lane.sustainDecaySeconds, 0.0, 4.0));
  shape.releaseSec = static_cast<float>(std::clamp(lane.releaseSeconds, 0.008, 2.0));
  return shape;
}

// Two first-order decays multiply to a faster first-order decay: the race constants add,
// so the combined time is the harmonic combination.  The same rule applies to the
// sustain-decay segment.
[[nodiscard]] inline float combinePsgTimeConstant(float a, float b) noexcept {
  a = std::max(a, 1.0e-4f);
  b = std::max(b, 1.0e-4f);
  return (a * b) / (a + b);
}

[[nodiscard]] inline PsgEnvelopeShape combinePsgEnvelope(
    const PsgEnvelopeShape& sample, const hub::HubAdsrLane& lane) noexcept {
  const PsgEnvelopeShape instrument = psgEnvelopeFromInstrument(lane);
  if (!sample.active) return instrument;
  PsgEnvelopeShape out = sample;
  out.active = true;
  // A note cannot finish either attack before the slower of the two ramps.
  out.attackSec = std::max(sample.attackSec, instrument.attackSec);
  const bool sampleDecays = sample.sustainLevel < 0.99f;
  const bool instrumentDecays = instrument.sustainLevel < 0.99f;
  if (sampleDecays && instrumentDecays) {
    out.decaySec = combinePsgTimeConstant(sample.decaySec, instrument.decaySec);
  } else if (instrumentDecays) {
    out.decaySec = instrument.decaySec;
  } else if (sampleDecays) {
    out.decaySec = sample.decaySec;
  }
  out.sustainLevel =
      std::clamp(sample.sustainLevel * instrument.sustainLevel, 0.02f, 1.0f);
  const bool sampleTail = sample.sustainDecaySec > 0.001f;
  const bool instrumentTail = instrument.sustainDecaySec > 0.001f;
  if (sampleTail && instrumentTail) {
    out.sustainDecaySec =
        combinePsgTimeConstant(sample.sustainDecaySec, instrument.sustainDecaySec);
  } else if (instrumentTail) {
    out.sustainDecaySec = instrument.sustainDecaySec;
  } else if (sampleTail) {
    out.sustainDecaySec = sample.sustainDecaySec;
  } else {
    out.sustainDecaySec = 0.0f;
  }
  // The sample release tail must not be cut shorter by a fast instrument release.
  out.releaseSec = std::max(sample.releaseSec, instrument.releaseSec);
  return out;
}

}  // namespace akseq::play
