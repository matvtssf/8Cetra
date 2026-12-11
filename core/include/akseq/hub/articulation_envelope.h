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

#include "akseq/chip/snes_gain.h"
#include "akseq/chip/snes_sdsp_envelope.h"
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

// THE RAW S-DSP REGISTER PAIR, SIMULATED (docs/46 §2.2-§2.7; the class is the chip's own generator).
//
// WHY THIS EXISTS SEPARATELY FROM `envelopeLaneFromArticulation`. That function is the PSX side's inverse: it
// measures the project's EIGHT-FIELD descriptor, whose attack/decay bytes are PSX rate fields rewritten from
// the S-DSP pair by the FF5 conversion tables, and whose release is a family constant. For a driver whose bank
// carries the S-DSP's own ADSR1/ADSR2 bytes (MMX2, Lufia) that chain is lossy: `measurePsxEnvelope` collapses
// every attack rate above ~0x0C to its 0.07 ms floor, so 0xFC/0xFD/0xFE rows (6-24 ms hardware attacks) all
// sounded like instant clicks, and the hardware's 8 ms key-off release became 17.7 ms. The S-DSP generator
// states the true segment lengths, so simulate it directly and let the lane carry seconds.
//
// `driverAdsr1 == 0` means the row has no raw bytes (the AKAO families), and the PSX inverse stays correct.
inline HubAdsrLane envelopeLaneFromSdspRegisters(std::uint8_t adsr1, std::uint8_t adsr2) noexcept {
  chip::SdspEnvelope env;
  chip::SdspEnvelope::Registers registers;
  registers.attackRate = adsr1 & 0x0F;
  registers.decayRate = (adsr1 >> 4) & 0x07;
  registers.sustainLevel = (adsr2 >> 5) & 0x07;
  registers.sustainRate = adsr2 & 0x1F;
  env.configure(registers);

  constexpr int kRate = 32000;          // the S-DSP envelope's own sample clock
  constexpr int kMaxAttack = kRate * 8; // AR0 is ~4.1 s
  constexpr int kMaxDecay = kRate * 60;
  constexpr int kMaxSustain = kRate * 120;
  constexpr int kMaxRelease = kRate * 2;

  int attackFrames = 0;
  while (env.stage() == chip::SdspEnvelopeStage::Attack && attackFrames < kMaxAttack) {
    env.step();
    ++attackFrames;
  }
  int decayFrames = 0;
  while (env.stage() == chip::SdspEnvelopeStage::Decay && decayFrames < kMaxDecay) {
    env.step();
    ++decayFrames;
  }
  const double sustainLevel = static_cast<double>(env.level()) / 2047.0;
  int sustainFrames = 0;
  if (registers.sustainRate > 0) {
    while (!env.silent() && sustainFrames < kMaxSustain) {
      env.step();
      ++sustainFrames;
    }
  }
  env.keyOff();
  int releaseFrames = 0;
  while (!env.silent() && releaseFrames < kMaxRelease) {
    env.step();
    ++releaseFrames;
  }

  HubAdsrLane lane;
  lane.attackSeconds = std::max(0.0001, static_cast<double>(attackFrames) / kRate);
  lane.decaySeconds = static_cast<double>(decayFrames) / kRate;
  lane.sustainLevel = std::clamp(sustainLevel, 0.0, 1.0);
  // SR=0 is the hardware's HOLD: the sustain segment never falls, which the lane states as no sustain decay
  // rather than as an invented 120 s.
  lane.sustainDecaySeconds = registers.sustainRate == 0
                                 ? 0.0
                                 : std::min(60.0, static_cast<double>(sustainFrames) / kRate);
  lane.releaseSeconds = static_cast<double>(releaseFrames) / kRate;
  lane.exponentialAttack = false;  // the S-DSP attack segment is linear (docs/46 §2.3)
  return lane;
}

// THE ROW'S ENVELOPE, THROUGH WHICHEVER LAW ITS BANK ACTUALLY CARRIES.
// THE S-DSP GAIN REGISTER AS A LANE. Bit 7 clear is direct gain (a fixed level); bit 7 set is
// exponential decrease at `rate`, whose -60 dB time is `gainDecayToSilenceMs(rate)`. The live
// MMX2 SFX row is GAIN $B2 (rate 18, ~2.65 s), which the old ADSR-only path read as an 8 ms
// release / canned 0xFF row.
inline HubAdsrLane envelopeLaneFromSdspGain(std::uint8_t gain) noexcept {
  HubAdsrLane lane = neutralEnvelopeLane();
  lane.sustainLevel = 1.0;
  lane.decaySeconds = 0.0;
  lane.sustainDecaySeconds = 0.0;
  if ((gain & 0x80u) != 0u) {
    const unsigned rate = gain & 0x1Fu;
    const double ms = chip::snes::gainDecayToSilenceMs(rate);
    if (std::isfinite(ms) && ms > 0.0) {
      lane.sustainDecaySeconds = ms / 1000.0;
      lane.releaseSeconds = lane.sustainDecaySeconds;
    }
  } else {
    lane.sustainLevel = std::clamp(static_cast<double>(gain & 0x7Fu) / 127.0, 0.0, 1.0);
  }
  return lane;
}

inline HubAdsrLane envelopeLaneForArticulation(const play::AkaoArticulation& articulation) noexcept {
  if (articulation.driverGain != 0) return envelopeLaneFromSdspGain(articulation.driverGain);
  if (articulation.driverAdsr1 != 0) {
    return envelopeLaneFromSdspRegisters(articulation.driverAdsr1, articulation.driverAdsr2);
  }
  return envelopeLaneFromArticulation(articulation);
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
