// Akao Sequencer — SPU ADSR envelope generator.
//
// Model, sources and uncertainties are documented in spu_adsr.h; read that first. In short: the
// register fields and the rate equations come from nocash's psx-spx SPU page, and the update interval
// is taken literally from that page's `AdsrCycles` (uncertainty U-1 there is the largest
// approximation in this file).

#include "akseq/chip/spu_adsr.h"

namespace akseq::chip::spu {
namespace {

// Rate packing: rate = (shift << 2) | step, for both the 7-bit register fields and the 5-bit ones.
[[nodiscard]] inline std::uint8_t packRate(std::uint8_t shift, std::uint8_t step) noexcept {
  return static_cast<std::uint8_t>((shift << 2) | (step & 0x03u));
}

// 7-bit rate fields (attack, sustain): rate 0x7F is the "all bits set" case that never ticks.
constexpr std::uint8_t kRateMask7 = 0x7Fu;
// 5-bit rate fields (decay, release) are stored in bits 7-4 / 20-16, so their step is always 0 and
// they are packed as shift<<2; the mask covers the 5 bits when shifted into rate position.
constexpr std::uint8_t kRateMask5 = static_cast<std::uint8_t>(0x1Fu << 2);

}  // namespace

EnvelopeRegister EnvelopeRegister::fromRegister(std::uint32_t word) noexcept {
  EnvelopeRegister reg;
  const std::uint16_t low = static_cast<std::uint16_t>(word & 0xFFFFu);
  const std::uint16_t high = static_cast<std::uint16_t>((word >> 16) & 0xFFFFu);

  reg.attackExponential = (low & 0x8000u) != 0;
  reg.attackShift = static_cast<std::uint8_t>((low >> 10) & 0x1Fu);
  reg.attackStep = static_cast<std::uint8_t>((low >> 8) & 0x03u);
  reg.decayShift = static_cast<std::uint8_t>((low >> 4) & 0x0Fu);
  reg.sustainLevel = static_cast<std::uint8_t>(low & 0x0Fu);

  reg.sustainExponential = (high & 0x8000u) != 0;
  reg.sustainDecreasing = (high & 0x4000u) != 0;
  reg.sustainShift = static_cast<std::uint8_t>((high >> 8) & 0x1Fu);
  reg.sustainStep = static_cast<std::uint8_t>((high >> 6) & 0x03u);
  reg.releaseExponential = (high & 0x0020u) != 0;
  reg.releaseShift = static_cast<std::uint8_t>(high & 0x1Fu);
  return reg;
}

void Ramp::reset(std::uint8_t rate_, std::uint8_t rateMask, bool decreasing_, bool exponential_) noexcept {
  rate = static_cast<std::uint8_t>(rate_ & 0x7Fu);
  decreasing = decreasing_;
  exponential = exponential_;

  counter = 0;
  cycles = 1;

  // Base step: +7,+6,+5,+4 when increasing; the two's complement of that gives -8,-7,-6,-5 when
  // decreasing (a fixed -8 step with a step field is not what the hardware does, but ~(7-n) is).
  const std::int32_t base = 7 - (rate & 0x03u);
  std::int32_t stepValue = decreasing ? ~base : base;

  // AdsrCycles = 1 SHL Max(0, ShiftValue-11) and AdsrStep = StepValue SHL Max(0, 11-ShiftValue).
  // The two are exact inverses around shift 11, so a segment's total rate is roughly independent of
  // the shift and only its granularity changes.
  const std::uint8_t shift = static_cast<std::uint8_t>(rate >> 2);
  if (shift < 11) {
    stepValue <<= (11 - shift);
    cycles = 1;
  } else {
    cycles = 1u << (shift - 11);
  }
  // Exponential increase quarters the update rate above 0x6000 [S1]. With a coarse step the level
  // jumps to the threshold in one or two updates, so the slow-down has to land in the STEP (the
  // interval is already one sample); with a fine step the interval can carry it. Deciding this once
  // here — rather than re-scaling on every update — is what keeps the ramp finite: compounding the
  // scaling would eventually push the interval past the remaining distance and stall part-way up.
  if (exponential_ && !decreasing_) {
    if (shift < 10) {
      stepValue = stepValue > 4 ? stepValue >> 2 : 1;
    } else {
      cycles *= 4;
    }
  }

  // A rate of all bits set never updates. It is not in [S1]; it is in hardware-tested emulators and
  // it is the safe direction (a segment that cannot run away). Recorded as uncertainty U-4.
  if (rate == rateMask) {
    cycles = 0;
  }

  step = stepValue;
}

bool Ramp::tick(std::int32_t& level) noexcept {
  if (cycles == 0) return false;  // segment frozen (all-bits-set rate, or Off)

  ++counter;
  if (counter < cycles) return false;  // the update interval has not elapsed yet
  counter = 0;

  std::int32_t thisStep = step;

  if (exponential && decreasing) {
    // AdsrStep = AdsrStep * AdsrLevel / 8000h, floored (uncertainty U-2).
    thisStep = (thisStep * level) >> 15;
    // Guard: a floored scaling can reach 0 while the level is still above the target, which would
    // freeze the segment forever. Every tested implementation steps at least 1.
    if (thisStep == 0) thisStep = -1;
  }

  if (decreasing) {
    level = level + thisStep;
    if (level < 0) level = 0;
    return level > 0;
  }

  level = level + thisStep;
  if (level > kEnvelopeMax) level = kEnvelopeMax;

  // Exponential increase is faked: above 0x6000 the update rate is quartered [S1]. Which quantity
  // carries the quartering was decided in reset() and is already baked into `step` or `cycles`, so
  // there is nothing to do here — the level simply keeps climbing at the slower effective rate.
  return level < kEnvelopeMax;
}

std::int32_t Envelope::target() const noexcept {
  switch (phase) {
    case Phase::Off: return 0;
    case Phase::Attack: return kEnvelopeMax;
    case Phase::Decay: return sustainLevelOf(reg.sustainLevel);
    case Phase::Sustain: return ramp.decreasing ? 0 : kEnvelopeMax;
    case Phase::Release: return 0;
  }
  return 0;
}

void Envelope::keyOn() noexcept {
  level = 0;
  phase = Phase::Attack;
  updateRamp();
}

void Envelope::keyOff() noexcept {
  if (phase == Phase::Off || phase == Phase::Release) return;
  phase = Phase::Release;
  updateRamp();
}

void Envelope::forceOff() noexcept {
  level = 0;
  phase = Phase::Off;
  updateRamp();
}

void Envelope::updateRamp() noexcept {
  switch (phase) {
    case Phase::Off:
      ramp.reset(0, kRateMask7, false, false);
      ramp.cycles = 0;  // Off produces no updates at all
      break;

    case Phase::Attack:
      ramp.reset(packRate(reg.attackShift, reg.attackStep), kRateMask7, false, reg.attackExponential);
      break;

    case Phase::Decay: {
      // Decay is always exponential decreasing; its step field is fixed and not stored, so the
      // packed rate has step 0 (which is exactly what the hardware's fixed -8 step means in the
      // ~base encoding).
      if (sustainLevelOf(reg.sustainLevel) > kEnvelopeMax) {
        // sustain level 0Fh means 0x8000, above the maximum level, so decay has nowhere to go and
        // the envelope goes straight to sustain (recorded in [S3] and consistent with every model).
        phase = Phase::Sustain;
        updateRamp();
        return;
      }
      ramp.reset(packRate(reg.decayShift, 0), kRateMask5, true, true);
      break;
    }

    case Phase::Sustain:
      ramp.reset(packRate(reg.sustainShift, reg.sustainStep), kRateMask7, reg.sustainDecreasing,
                 reg.sustainExponential);
      break;

    case Phase::Release:
      ramp.reset(packRate(reg.releaseShift, 0), kRateMask5, true, reg.releaseExponential);
      break;
  }
}

void Envelope::tick() noexcept {
  if (phase == Phase::Off) return;

  ramp.tick(level);

  if (phase == Phase::Sustain) {
    // Sustain holds until key off unless its direction is decreasing, in which case it floors at 0
    // and stays there.
    return;
  }

  const bool reached = ramp.decreasing ? (level <= target()) : (level >= target());
  if (!reached) return;

  switch (phase) {
    case Phase::Attack: phase = Phase::Decay; break;
    case Phase::Decay: phase = Phase::Sustain; break;
    case Phase::Release: phase = Phase::Off; break;
    case Phase::Sustain:
    case Phase::Off: return;
  }
  updateRamp();
}

}  // namespace akseq::chip::spu
