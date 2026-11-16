// Akao Sequencer — PSX envelope times (docs/156 §156.6 increment 2).

#include "akseq/play/psx_envelope_law.h"

#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace akseq::play {
namespace {

constexpr std::int32_t kMaxLevel = chip::spu::kEnvelopeMax;
constexpr std::int32_t kExponentialThreshold = 0x6000;
constexpr double kCapSeconds = 120.0;

struct RampLaw {
  std::uint32_t cycles = 1;
  std::int32_t step = 0;
  bool frozen = false;  // the all-bits-set rate: no updates at all
};

// Ramp::reset's equations, in one place (the module measures the shipping law, so the formula must be the
// same one `chip::spu::Ramp` uses).
RampLaw rampLaw(std::uint8_t rate, bool decreasing, std::uint8_t rateMask) {
  RampLaw law;
  const std::uint8_t packed = static_cast<std::uint8_t>(rate & 0x7Fu);
  const std::int32_t base = 7 - (packed & 0x03);
  std::int32_t stepValue = decreasing ? ~base : base;
  const std::uint8_t shift = static_cast<std::uint8_t>(packed >> 2);
  if (shift < 11) {
    stepValue <<= (11 - shift);
    law.cycles = 1;
  } else {
    law.cycles = 1u << (shift - 11);
  }
  if (packed == rateMask) {
    law.frozen = true;
    law.cycles = 0;
  }
  law.step = stepValue;
  return law;
}

std::uint8_t packRate(std::uint8_t shift, std::uint8_t step) {
  return static_cast<std::uint8_t>((shift << 2) | (step & 0x03));
}

// Attack samples, exactly as `Envelope::tick` would spend them: `n` updates of `step` reach the ceiling, and
// an exponential increase pays 4x the interval once the level in force is above 0x6000.
std::uint64_t attackSamples(const chip::spu::EnvelopeRegister& reg, bool* holds) {
  *holds = false;
  const RampLaw law = rampLaw(packRate(reg.attackShift, reg.attackStep), false, 0x7F);
  if (law.frozen || law.step <= 0) {
    *holds = true;
    return 0;
  }
  const std::uint64_t updates =
      (static_cast<std::uint64_t>(kMaxLevel) + static_cast<std::uint64_t>(law.step) - 1) /
      static_cast<std::uint64_t>(law.step);
  std::uint64_t fastUpdates = updates;
  if (reg.attackExponential) {
    const std::uint64_t belowThreshold =
        std::min<std::uint64_t>(updates,
                                static_cast<std::uint64_t>(kExponentialThreshold) /
                                        static_cast<std::uint64_t>(law.step) +
                                    1);
    fastUpdates = belowThreshold;
  }
  const std::uint64_t slowUpdates = updates - fastUpdates;
  return fastUpdates * law.cycles + slowUpdates * law.cycles * 4;
}

// Decay/release: start at `level` in `phase`, tick the real envelope until the phase changes (decay ->
// sustain) or reaches Off (release). Returns samples spent, or `cap` when the cap was reached.
std::uint64_t simulateSegment(const chip::spu::EnvelopeRegister& reg, chip::spu::Phase phase,
                              std::int32_t level, std::uint64_t cap, bool* beyondCap) {
  chip::spu::Envelope envelope;
  envelope.configure(reg);
  envelope.level = level;
  envelope.phase = phase;
  envelope.updateRamp();
  std::uint64_t samples = 0;
  while (envelope.phase == phase && samples < cap) {
    envelope.tick();
    ++samples;
  }
  *beyondCap = samples >= cap && envelope.phase == phase;
  return samples;
}

PsxEnvelopeTimes measureRegister(const chip::spu::EnvelopeRegister& reg, double sampleRateHz) {
  PsxEnvelopeTimes times;
  times.sampleRateHz = sampleRateHz > 1.0 ? sampleRateHz : 44100.0;
  const std::uint64_t cap =
      static_cast<std::uint64_t>(times.sampleRateHz * kCapSeconds);

  // Sustain level (the same clamp `Envelope::updateRamp` applies when deciding whether decay can move).
  const std::int32_t sustainLevel =
      std::min(kMaxLevel, chip::spu::sustainLevelOf(reg.sustainLevel));
  times.sustainLevel =
      static_cast<double>(std::max(0, sustainLevel)) / static_cast<double>(kMaxLevel);

  const std::uint64_t attack = attackSamples(reg, &times.attackHolds);
  times.attackSeconds = static_cast<double>(attack) / times.sampleRateHz;

  if (sustainLevel >= kMaxLevel) {
    times.decaySeconds = 0.0;
    times.decayBeyondCap = false;
  } else {
    bool beyondCap = false;
    const std::uint64_t decay =
        simulateSegment(reg, chip::spu::Phase::Decay, kMaxLevel, cap, &beyondCap);
    times.decaySeconds = static_cast<double>(decay) / times.sampleRateHz;
    times.decayBeyondCap = beyondCap;
  }

  const std::int32_t releaseStart = std::max(0, std::min(kMaxLevel, sustainLevel));
  if (reg.sustainDecreasing && releaseStart > 0) {
    const RampLaw sustainLaw =
        rampLaw(packRate(reg.sustainShift, reg.sustainStep), true, 0x7F);
    if (!sustainLaw.frozen && sustainLaw.step < 0) {
      if (reg.sustainExponential) {
        // SdspEngine::releaseFactorFor takes a -60 dB exponential decay duration; measuring to
        // level==0 under the SPU's linear -1 clamp below ~-15 dB shortens the effective tau by ~3x.
        const double tauSeconds =
            (32768.0 * static_cast<double>(sustainLaw.cycles)) /
            (static_cast<double>(-sustainLaw.step) * times.sampleRateHz);
        times.sustainDecaySeconds = tauSeconds * std::log(1000.0);
      } else {
        chip::spu::Envelope envelope;
        envelope.configure(reg);
        envelope.level = releaseStart;
        envelope.phase = chip::spu::Phase::Sustain;
        envelope.updateRamp();
        std::uint64_t samples = 0;
        while (envelope.level > 0 && samples < cap) {
          envelope.tick();
          ++samples;
        }
        if (samples < cap) {
          times.sustainDecaySeconds = static_cast<double>(samples) / times.sampleRateHz;
        }
      }
    }
  }
  if (releaseStart == 0) {
    times.releaseSeconds = 0.0;
    times.releaseHolds = false;
  } else {
    bool beyondCap = false;
    const std::uint64_t release =
        simulateSegment(reg, chip::spu::Phase::Release, releaseStart, cap, &beyondCap);
    times.releaseSeconds = static_cast<double>(release) / times.sampleRateHz;
    times.releaseBeyondCap = beyondCap;
    // A release that never ticks leaves the phase at Release forever; distinguish it from the cap so a
    // report can say "this row holds its note" rather than "it took two minutes".
    if (beyondCap) {
      const RampLaw law = rampLaw(packRate(reg.releaseShift, 0), true, static_cast<std::uint8_t>(0x1Fu << 2));
      times.releaseHolds = law.frozen;
    }
  }
  return times;
}

}  // namespace

PsxEnvelopeTimes measurePsxEnvelope(const std::array<std::uint8_t, 8>& adsrFields,
                                    double sampleRateHz) {
  return measureRegister(adsrFromFields(adsrFields.data()), sampleRateHz);
}

PsxEnvelopeTimes measurePsxEnvelope(const chip::spu::EnvelopeRegister& reg, double sampleRateHz) {
  return measureRegister(reg, sampleRateHz);
}

}  // namespace akseq::play
