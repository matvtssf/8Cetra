// Akao Sequencer — the S-DSP envelope generator (docs/46 §2.2–§2.7). See snes_sdsp_envelope.h.

#include "akseq/chip/snes_sdsp_envelope.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace akseq::chip {
namespace {

// THE MEASURED RATE TABLE (docs/46 §2.2): samples per update at 32 kHz. Index 0 is "hold".
constexpr std::array<int, 32> kSdspRatePeriod = {
    65535, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64,    48,   40,   32,   24,   20,  16,  12,  10,  8,   6,   5,   4,   3,   2,  1};

int periodOf(int rateIndex) noexcept {
  return kSdspRatePeriod[static_cast<std::size_t>(std::clamp(rateIndex, 0, 31))];
}

// docs/46 §2.5: one update is E <- E - (((E - 1) >> 8) + 1); the "-1" makes the last step reach 0.
void decayStep(int* level) noexcept {
  const int decrement = (((*level) - 1) >> 8) + 1;
  *level = std::max(0, *level - std::max(1, decrement));
}

}  // namespace

int SdspEnvelope::periodForRate(int rateIndex) noexcept { return periodOf(rateIndex); }

void SdspEnvelope::configure(const Registers& registers) noexcept {
  registers_ = registers;
  registers_.attackRate = std::clamp(registers_.attackRate, 0, 15);
  registers_.decayRate = std::clamp(registers_.decayRate, 0, 7);
  registers_.sustainLevel = std::clamp(registers_.sustainLevel, 0, 7);
  registers_.sustainRate = std::clamp(registers_.sustainRate, 0, 31);
  level_ = 0;
  sincePhase = 0;
  stage_ = SdspEnvelopeStage::Attack;
}

void SdspEnvelope::keyOff() noexcept {
  if (stage_ == SdspEnvelopeStage::Off || stage_ == SdspEnvelopeStage::Release) return;
  stage_ = SdspEnvelopeStage::Release;
  sincePhase = 0;
}

void SdspEnvelope::stepAttack() noexcept {
  if (registers_.attackRate == 15) {
    // AR 15: rate 31 (period 1), +1024 per sample — peak on the third sample (docs/46 §2.3).
    level_ += 1024;
    if (level_ >= 2048) {
      level_ = 2047;
      stage_ = SdspEnvelopeStage::Decay;
      sincePhase = 0;
    }
    return;
  }
  const int rateIndex = (registers_.attackRate << 1) | 1;
  const int period = periodOf(rateIndex);
  // Each update lands ON the period boundary (docs/46: 64 updates x period samples = the measured duration).
  ++sincePhase;
  if (sincePhase % static_cast<std::uint32_t>(period) == 0) {
    level_ += 32;
    if (level_ >= 2048) {
      level_ = 2047;
      stage_ = SdspEnvelopeStage::Decay;
      sincePhase = 0;
    }
  }
}

void SdspEnvelope::stepDecayOrSustain(bool sustainPhase) noexcept {
  const int rateIndex = sustainPhase ? registers_.sustainRate : ((registers_.decayRate << 1) | 0x10);
  const int period = periodOf(rateIndex);
  // SL 7 is already satisfied by the peak: the decay is ZERO time (docs/46 §2.5 note) and hands straight over.
  if (!sustainPhase && (level_ >> 8) <= registers_.sustainLevel) {
    stage_ = SdspEnvelopeStage::Sustain;
    sincePhase = 0;
    return;
  }
  ++sincePhase;
  if (rateIndex != 0 && sincePhase % static_cast<std::uint32_t>(period) == 0) {
    decayStep(&level_);
  }
  if (sustainPhase) {
    // SR 0 holds; SR>0 decays to silence (the measured "silence" column is E reaching 0).
    if (registers_.sustainRate != 0 && level_ <= 0) {
      level_ = 0;
      stage_ = SdspEnvelopeStage::Off;
    }
    return;
  }
  // Decay ends when the level's top 8 bits equal SL (docs/46 §2.5).
  if ((level_ >> 8) <= registers_.sustainLevel) {
    stage_ = SdspEnvelopeStage::Sustain;
    sincePhase = 0;
  }
}

void SdspEnvelope::step() noexcept {
  switch (stage_) {
    case SdspEnvelopeStage::Attack:
      stepAttack();
      break;
    case SdspEnvelopeStage::Decay:
      stepDecayOrSustain(false);
      break;
    case SdspEnvelopeStage::Sustain:
      stepDecayOrSustain(true);
      break;
    case SdspEnvelopeStage::Release:
      // docs/46 §2.7: the hardware KOFF release is a fixed E -= 8 per 32 kHz sample.
      level_ = std::max(0, level_ - 8);
      if (level_ <= 0) {
        level_ = 0;
        stage_ = SdspEnvelopeStage::Off;
      }
      break;
    case SdspEnvelopeStage::Off:
      break;
  }
}

}  // namespace akseq::chip
