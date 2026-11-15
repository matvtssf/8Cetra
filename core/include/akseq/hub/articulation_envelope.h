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

// `articulation.adsrFields` -> the hub lane, in seconds and levels.
inline HubAdsrLane envelopeLaneFromArticulation(const play::AkaoArticulation& articulation) noexcept {
  const std::array<std::uint8_t, 8>& field = articulation.adsrFields;
  HubAdsrLane lane;
  const bool attackExponential = envelopeFieldExponential(field[5]);
  const std::uint8_t decayShift = static_cast<std::uint8_t>(field[1] & 0x0Fu);
  const std::uint8_t sustainNibble = static_cast<std::uint8_t>(field[2] & 0x0Fu);
  lane.attackSeconds = spuAttackSeconds(static_cast<std::uint8_t>(field[0] & 0x7Fu), attackExponential);
  lane.decaySeconds = spuDecaySeconds(decayShift, sustainNibble);
  // The lane's level is the PSX cell the same nibble names (`sustainLevelOf` = (n+1)*0x800 of 0x7FFF): for
  // the descriptor's odd indices (2*SL+1 it is, from `akaoSnesEnvelopeFor`) that is exactly (SL+1)/8.
  lane.sustainLevel = static_cast<double>(sustainNibble + 1) / 16.0;
  lane.releaseSeconds = spuReleaseSeconds(static_cast<std::uint8_t>(field[4] & 0x1Fu));
  lane.exponentialAttack = attackExponential;
  // A "never ticks" field simulates to infinity. A lane cannot carry infinity, and the honest finite reading
  // is the segment's own intent: an instant attack (rate 0x7F asks for a fade-in too long to hear as a note)
  // and a decay that does not finish inside any note.
  if (!std::isfinite(lane.attackSeconds)) lane.attackSeconds = 0.0001;
  if (!std::isfinite(lane.decaySeconds)) lane.decaySeconds = 60.0;
  if (!std::isfinite(lane.releaseSeconds)) lane.releaseSeconds = 60.0;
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
