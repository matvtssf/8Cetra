// Tests for the PSX envelope in physical units (docs/156 §156.6 increment 2, psx_envelope_law.h).
//
// The module must measure THE SHIPPING MODEL, not a second law: the analytic attack is checked against a
// brute-force `chip::spu::Envelope` run for every rate whose update interval is small enough, and the decay /
// release / hold cases are pinned through the same state machine the Player runs.
//
// Fixture-free. A known articulation register (0xB9FF's attack half, the slow exponential pad case documented
// in chip/spu_adsr.h) is measured too, so a future change to either the envelope or this projection shows up.

#include "akseq/play/psx_envelope_law.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

std::array<std::uint8_t, 8> fields() {
  // AKAO encoding: [0] attack rate 7-bit, [1] decay shift 4-bit, [2] sustain level, [3] sustain rate 7-bit,
  // [4] release shift 5-bit, [5] attack mode, [6] sustain mode, [7] release mode (bit 2 = exponential).
  return {0, 0, 0, 0, 0, 0, 0, 0};
}

// Brute-force the attack through the shipping envelope and return its sample count.
std::uint64_t simulateAttack(const akseq::chip::spu::EnvelopeRegister& reg, std::uint64_t cap) {
  akseq::chip::spu::Envelope envelope;
  envelope.configure(reg);
  envelope.keyOn();
  std::uint64_t samples = 0;
  while (envelope.phase == akseq::chip::spu::Phase::Attack && samples < cap) {
    envelope.tick();
    ++samples;
  }
  return samples;
}

}  // namespace

int main() {
  using akseq::chip::spu::EnvelopeRegister;
  using akseq::chip::spu::Phase;
  using akseq::play::measurePsxEnvelope;
  constexpr double kRate = 44100.0;

  std::printf("== envelope: analytic attack equals the shipping state machine ==\n");
  {
    // Every shift whose interval stays small enough to brute-force, a few step values, both modes.
    int compared = 0;
    bool allEqual = true;
    for (const int shiftValue : {0, 4, 8, 11, 12, 14, 16, 17}) {
      for (const int stepValue : {0, 1, 3}) {
        const auto shift = static_cast<std::uint8_t>(shiftValue);
        const auto step = static_cast<std::uint8_t>(stepValue);
        for (const bool exponential : {false, true}) {
          EnvelopeRegister reg;
          reg.attackShift = shift;
          reg.attackStep = step;
          reg.attackExponential = exponential;
          const std::uint64_t brute = simulateAttack(reg, 4'000'000);
          if (brute >= 4'000'000) continue;  // too slow for this check; the analytic form still reports it
          const auto times = measurePsxEnvelope(reg, kRate);
          const std::uint64_t analytic =
              static_cast<std::uint64_t>(std::llround(times.attackSeconds * kRate));
          ++compared;
          if (analytic != brute) {
            allEqual = false;
            std::printf("      [shift %u step %u exp %d] analytic %llu brute %llu\n", shift, step,
                        exponential ? 1 : 0, static_cast<unsigned long long>(analytic),
                        static_cast<unsigned long long>(brute));
          }
        }
      }
    }
    check(compared >= 24, "attack: enough rates were brute-force compared, got " +
                              std::to_string(compared));
    check(allEqual, "attack: the analytic samples match the state machine exactly");
  }

  std::printf("== envelope: a fast neutral envelope ==\n");
  {
    const auto times = measurePsxEnvelope(fields(), kRate);
    check(times.attackSeconds < 0.001, "neutral: a rate-0 attack is essentially instant");
    check(times.decaySeconds > 0.0 && times.decaySeconds < 1.0,
          "neutral: the decay from full to the 0x800 sustain level is measured in seconds");
    check(std::abs(times.sustainLevel - (2048.0 / 32767.0)) < 1e-6,
          "neutral: sustain level 0 means 0x800/0x7FFF");
    check(times.releaseSeconds > 0.0 && times.releaseSeconds < 1.0,
          "neutral: the release to silence is measured in seconds");
    check(!times.attackHolds && !times.releaseHolds, "neutral: neither segment holds");
  }

  std::printf("== envelope: slow rates are longer and exponential attacks slower ==\n");
  {
    std::array<std::uint8_t, 8> slow = fields();
    slow[0] = static_cast<std::uint8_t>((16 << 2) | 0);  // shift 16, step 0
    const auto slowTimes = measurePsxEnvelope(slow, kRate);
    const auto fastTimes = measurePsxEnvelope(fields(), kRate);
    check(slowTimes.attackSeconds > fastTimes.attackSeconds,
          "attack: a higher shift takes longer than rate 0");

    std::array<std::uint8_t, 8> exponential = slow;
    exponential[5] = 4;  // attack mode bit 2 = exponential
    const auto expTimes = measurePsxEnvelope(exponential, kRate);
    check(expTimes.attackSeconds > slowTimes.attackSeconds,
          "attack: the exponential mode above 0x6000 is slower than linear");
  }

  std::printf("== envelope: the documented slow pad register (ADSR1 0xB9FF) ==\n");
  {
    // The header of chip/spu_adsr.h documents this CT PSX pad case and its ~2.6 s ceiling time. The exact
    // sample count is whatever the shipping machine does; assert it equals the brute force and is in the
    // documented order of magnitude, so a change on either side is caught.
    const EnvelopeRegister reg = EnvelopeRegister::fromRegister(0x0000B9FFu);
    const std::uint64_t brute = simulateAttack(reg, 4'000'000);
    const auto times = measurePsxEnvelope(reg, kRate);
    const std::uint64_t analytic =
        static_cast<std::uint64_t>(std::llround(times.attackSeconds * kRate));
    check(brute > 0 && brute < 4'000'000, "pad: the attack completes within the brute-force cap");
    check(analytic == brute, "pad: the analytic attack equals the state machine");
    check(times.attackSeconds > 1.0 && times.attackSeconds < 4.0,
          "pad: the slow exponential attack is in the documented 1..4 s band, got " +
              std::to_string(times.attackSeconds) + " s");
  }

  std::printf("== envelope: hold and clamp cases are named, not numeric lies ==\n");
  {
    std::array<std::uint8_t, 8> holdAttack = fields();
    holdAttack[0] = 0x7F;  // the 7-bit all-bits-set "never ticks" case
    const auto attackHold = measurePsxEnvelope(holdAttack, 1000.0);
    check(attackHold.attackHolds, "hold: attack rate 0x7F is reported as a hold");
    check(attackHold.attackSeconds == 0.0, "hold: the attack time is 0, not a fabricated number");

    std::array<std::uint8_t, 8> holdRelease = fields();
    holdRelease[4] = 0x1F;  // 5-bit release all bits set
    const auto releaseHold = measurePsxEnvelope(holdRelease, 1000.0);  // small rate keeps the cap cheap
    check(releaseHold.releaseHolds, "hold: release 0x1F is reported as a hold");
    check(releaseHold.releaseBeyondCap, "hold: a frozen release is also flagged as cap-reached");

    std::array<std::uint8_t, 8> maxSustain = fields();
    maxSustain[2] = 0x0F;  // sustain level above the maximum: decay has nowhere to go
    const auto maxTimes = measurePsxEnvelope(maxSustain, kRate);
    check(maxTimes.decaySeconds == 0.0, "clamp: sustain 0x0F makes decay instantaneous");
    check(maxTimes.sustainLevel == 1.0, "clamp: sustain 0x0F reads as 1.0");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
