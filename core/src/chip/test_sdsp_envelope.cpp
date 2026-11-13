// Tests for the S-DSP envelope generator (docs/189 P3c), pinned to docs/46's MEASURED tables.
//
// What is pinned, and why each value is the measured one:
//   * the 32-entry rate table (§2.2): periods in 32 kHz samples;
//   * AR 15 instant attack: peak on the third sample (§2.3), AR 0 = 131,072 samples = 4096 ms;
//   * DR decay duration to SL 0 (§2.5): 28,160 samples for DR 0 (880 ms) down to 880 for DR 7 (27.5 ms);
//   * SL 7 makes decay zero-length (the peak's top bits already satisfy the target);
//   * the hardware KOFF release: exactly 256 samples from the peak (§2.7);
//   * SR 0 holds the level; SR > 0 decays it (the exact SR timing column is NOT pinned here — the measured
//     vectors for it are a later increment, and pinning our own arithmetic would prove nothing).
//
// Synthetic only: no fixtures, no allocation in the hot path.

#include "akseq/chip/snes_sdsp_envelope.h"

#include <cstdio>
#include <cstdint>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what);
  }
}

using akseq::chip::SdspEnvelope;
using akseq::chip::SdspEnvelopeStage;

// Steps until the envelope leaves the given stage, capped so a hang fails instead of looping for ever.
std::uint32_t stepsUntilStageChanges(SdspEnvelope* envelope, SdspEnvelopeStage stage,
                                     std::uint32_t cap) {
  for (std::uint32_t step = 0; step < cap; ++step) {
    if (envelope->stage() != stage) return step;
    envelope->step();
  }
  return cap;
}

}  // namespace

int main() {
  std::printf("== S-DSP envelope: the measured rate table (docs/46 §2.2) ==\n");
  check(SdspEnvelope::periodForRate(0) == 65535, "rate 0 is the hold (65535 samples)");
  check(SdspEnvelope::periodForRate(1) == 2048, "rate 1 is 2048 samples (64 ms)");
  check(SdspEnvelope::periodForRate(16) == 64, "rate 16 is 64 samples (2 ms)");
  check(SdspEnvelope::periodForRate(31) == 1, "rate 31 updates every sample");

  std::printf("== S-DSP envelope: attack (docs/46 §2.3) ==\n");
  {
    SdspEnvelope envelope;
    envelope.configure(SdspEnvelope::Registers{15, 7, 0, 0});
    envelope.step();
    check(envelope.level() == 1024, "AR 15: +1024 on the first sample");
    envelope.step();
    check(envelope.level() == 2047 && envelope.stage() == SdspEnvelopeStage::Decay,
          "AR 15: peak 2047 on the third sample and decay begins");
  }
  {
    SdspEnvelope envelope;
    envelope.configure(SdspEnvelope::Registers{0, 7, 0, 0});
    const std::uint32_t steps = stepsUntilStageChanges(&envelope, SdspEnvelopeStage::Attack, 200000);
    // Measured: AR 0 = 131,072 samples (4096 ms). One update per 2048 samples, 64 updates.
    check(steps >= 130000 && steps <= 132000,
          "AR 0: the attack lasts the measured 131,072 samples (within one update period)");
  }

  std::printf("== S-DSP envelope: decay and sustain level (docs/46 §2.5) ==\n");
  {
    SdspEnvelope envelope;
    envelope.configure(SdspEnvelope::Registers{15, 7, 0, 0});  // AR15 instant, DR7 fastest, SL0
    envelope.step();
    envelope.step();  // into decay
    const std::uint32_t steps = stepsUntilStageChanges(&envelope, SdspEnvelopeStage::Decay, 5000);
    // Measured: DR 7 = 880 samples to SL 0 (27.5 ms).
    check(steps >= 860 && steps <= 900, "DR 7: decay to SL 0 takes the measured 880 samples");
    check(envelope.stage() == SdspEnvelopeStage::Sustain, "decay hands over to sustain");
  }
  {
    SdspEnvelope envelope;
    envelope.configure(SdspEnvelope::Registers{15, 0, 3, 0});  // DR0 slow, SL3
    envelope.step();
    envelope.step();
    stepsUntilStageChanges(&envelope, SdspEnvelopeStage::Decay, 40000);
    // The phase ends when (E >> 8) == SL; SL 3 means E in 768..1023.
    check(envelope.level() >= 768 && envelope.level() <= 1023,
          "decay stops at the SL 3 target band (E in 768..1023)");
  }
  {
    SdspEnvelope envelope;
    envelope.configure(SdspEnvelope::Registers{15, 0, 7, 0});  // SL 7: the peak already satisfies it
    envelope.step();
    envelope.step();
    stepsUntilStageChanges(&envelope, SdspEnvelopeStage::Decay, 8);
    check(envelope.stage() == SdspEnvelopeStage::Sustain, "SL 7 makes the decay zero-length");
  }

  std::printf("== S-DSP envelope: release (docs/46 §2.7) ==\n");
  {
    SdspEnvelope envelope;
    envelope.configure(SdspEnvelope::Registers{15, 7, 7, 0});  // SL7 -> sustain at the peak
    envelope.step();
    envelope.step();
    stepsUntilStageChanges(&envelope, SdspEnvelopeStage::Decay, 8);
    envelope.keyOff();
    std::uint32_t steps = 0;
    while (!envelope.silent() && steps < 1024) {
      envelope.step();
      ++steps;
    }
    check(steps == 256, "the hardware KOFF release is exactly 256 samples (8.00 ms) from the peak");
  }

  std::printf("== S-DSP envelope: sustain rate ==\n");
  {
    SdspEnvelope hold;
    hold.configure(SdspEnvelope::Registers{15, 7, 7, 0});  // SR 0 = hold
    hold.step();
    hold.step();
    stepsUntilStageChanges(&hold, SdspEnvelopeStage::Decay, 8);
    const int held = hold.level();
    for (int i = 0; i < 10000; ++i) hold.step();
    check(hold.level() == held && hold.stage() == SdspEnvelopeStage::Sustain,
          "SR 0 holds the sustain level for ever");

    SdspEnvelope decay;
    decay.configure(SdspEnvelope::Registers{15, 7, 7, 31});  // SR 31 = fastest measured decay
    decay.step();
    decay.step();
    stepsUntilStageChanges(&decay, SdspEnvelopeStage::Decay, 8);
    check(decay.stage() == SdspEnvelopeStage::Sustain, "SR31 fixture reaches sustain");
    std::uint32_t steps = 0;
    while (decay.stage() == SdspEnvelopeStage::Sustain && steps < 10000) {
      decay.step();
      ++steps;
    }
    check(decay.silent() && steps < 10000, "SR 31 decays the sustain to silence");
  }

  std::printf("== S-DSP envelope: determinism and idempotence ==\n");
  {
    SdspEnvelope first;
    SdspEnvelope second;
    first.configure(SdspEnvelope::Registers{5, 3, 2, 9});
    second.configure(SdspEnvelope::Registers{5, 3, 2, 9});
    bool identical = true;
    for (int i = 0; i < 50000; ++i) {
      first.step();
      second.step();
      if (first.level() != second.level() || first.stage() != second.stage()) identical = false;
    }
    check(identical, "two identically configured envelopes stay sample-identical");
    // A second configure() restarts cleanly from the attack.
    first.keyOff();
    for (int i = 0; i < 100; ++i) first.step();
    first.configure(SdspEnvelope::Registers{15, 0, 0, 0});
    check(first.level() == 0 && first.stage() == SdspEnvelopeStage::Attack,
          "configure() after any phase restarts the attack from level 0");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
