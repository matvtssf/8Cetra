// Akao Sequencer — a bank row's S-DSP envelope as a hub ADSR lane.
//
// WHY THIS EXISTS. A hub envelope lane states SECONDS and LEVELS; a bank articulation states the S-DSP's
// (ADSR1, ADSR2) register pair through the project's eight-field descriptor (`AkaoArticulation::adsrFields`,
// the encoding `adsrFromFields` reads). A projection that emits only the *commands* a stream writes - a decay
// rate here, a sustain level there - produced lanes whose unstated fields were the struct's zero defaults, and
// `sustainLevel = 0` means "decay to silence": every AKAO-SNES note (FF5/SD2/FF4) rendered 20-30 dB under the
// hardware because the row's own envelope never reached the engine (docs/198 §6b, measured: FF5 101 -55.9 dB
// engine vs -24.9 dB oracle).
//
// So the lane is seeded from the row the program resolves to, and a later command overrides one field of it.
//
// THE INVERSE IS THE SAME LAW THE REALIZE DIRECTION USES (`hub/adsr_time_law.h`): the field values are read
// exactly as `akaoSnesEnvelopeFor` wrote them, and the seconds come from `spuAttack/Decay/ReleaseSeconds`,
// which simulate the measured S-DSP ramp rather than a guessed byte table.
#pragma once

#include "akseq/hub/adsr_time_law.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/psx_envelope_law.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace akseq::hub {

// The eight-field descriptor's bit 2 is the segment's exponential flag (`adsrFromFields`,
// `hub/envelope_projection.cpp buildFields`).
inline bool envelopeFieldExponential(std::uint8_t modeField) noexcept {
  return (modeField & 0x04u) != 0u;
}

// A lane with no envelope at all: the neutral shape a row that carries nothing must still sound with (a
// full-level hold) rather than the struct default (a decay to silence).
inline HubAdsrLane neutralEnvelopeLane() noexcept {
  HubAdsrLane lane;
  lane.attackSeconds = 0.0001;  // instant, the S-DSP's attack rate 0x0F
  lane.decaySeconds = 0.0;
  lane.sustainLevel = 1.0;  // hold at full level
  lane.releaseSeconds = 0.008;  // the S-DSP's fixed key-off ramp, 256 samples at 32 kHz
  lane.exponentialAttack = false;
  return lane;
}

// THE INVERSE IS THE DESCRIPTOR'S OWN MEASUREMENT, not the S-DSP's field laws. `adsrFields` is the project's
// EIGHT-FIELD AKAO/PSX descriptor (`adsrFromFields`, `hub/envelope_projection.cpp buildFields`): its attack and
// decay bytes are PSX rate fields (the SNES builders rewrite the S-DSP pair through the measured conversion
// tables `kFf5AttackRateToFf7Exp`/`kFf5DecayRateToFf7`), and its release byte is a family constant rather than
// the S-DSP release nibble. Feeding those bytes to `spuAttackSeconds`/`spuReleaseSeconds` (S-DSP laws) therefore
// invents times. `measurePsxEnvelope` is the one measurement that matches the descriptor, and it is the function
// the hub's PSX REALIZE direction already uses, so both directions read the same law.
inline HubAdsrLane envelopeLaneFromArticulation(const play::AkaoArticulation& articulation) noexcept {
  const play::PsxEnvelopeTimes measured = play::measurePsxEnvelope(articulation.adsrFields);
  HubAdsrLane lane;
  lane.attackSeconds = measured.attackSeconds;
  lane.decaySeconds = measured.decaySeconds;
  lane.sustainLevel = measured.sustainLevel;
  lane.sustainDecaySeconds = measured.sustainDecaySeconds;
  lane.releaseSeconds = measured.releaseSeconds;
  lane.exponentialAttack = envelopeFieldExponential(articulation.adsrFields[5]);
  // A "never ticks" field measures as infinite. A lane cannot carry infinity, and the honest finite reading is
  // the segment's own intent: an instant attack, and a decay/release that does not finish inside any note.
  if (!std::isfinite(lane.attackSeconds) || lane.attackSeconds <= 0.0) lane.attackSeconds = 0.0001;
  if (!std::isfinite(lane.decaySeconds)) lane.decaySeconds = 60.0;
  if (measured.releaseHolds || !std::isfinite(lane.releaseSeconds)) lane.releaseSeconds = 60.0;
  return lane;
}

// Envelope lanes are breakpoints: a point states the WHOLE envelope in force from its tick on, so a command
// that changes one field at a tick must land as a copy of the previous point with that one field replaced.
inline HubAdsrLane envelopeLaneInForce(const std::vector<HubAdsrLane>& lanes, std::int32_t tick) {
  HubAdsrLane lane = neutralEnvelopeLane();
  for (const HubAdsrLane& point : lanes) {
    if (point.tick > tick) break;
    lane = point;
  }
  return lane;
}

}  // namespace akseq::hub
