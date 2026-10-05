// Akao Sequencer — ADSR envelope tests.
//
// What is asserted here is only what spu_adsr.h documents as established: the register decoding, the
// segment order, the level remaining in range, and the direction of every segment. The exact partial
// update timing is NOT asserted, because it is the part that could not be pinned to a source
// (uncertainty U-1 there) — pretending otherwise would convert an open question into a false claim.
//
// The full attack -> decay -> sustain -> release cycle is driven sample by sample with an explicit
// frame budget and the transitions are recorded, so a segment transition that never happens is a
// failure rather than a hang.
//
// The update cadence used by the expectations below (see Ramp::reset):
//   step  = (7 - (stepBits)) << (11 - shift)      for shift < 44>>2 ... see the code
//   every tick advances a 16-bit counter by 0x8000 and wraps when bit 15 gets set
// The counter therefore lets bit 15 through on every tick, so an update happens every sample, and
// the whole rate is expressed in the step magnitude. Concretely, shift 0 / step bits 0 gives a step
// of 14336 and reaches the ceiling in three ticks; shift 0 / step bits 3 gives 8192; smaller steps
// come from larger shifts. This is the counter model behind the hardware-tested implementations (see
// U-1 in spu_adsr.h) and is deliberately not a literal reading of the psx-spx pseudocode. The tests
// pin OUR model so that changing it is a visible regression rather than a silent drift.

#include <cstdint>

#include "akseq/chip/spu_adsr.h"
#include "test_harness.h"

using akseq::chip::spu::Envelope;
using akseq::chip::spu::EnvelopeRegister;
using akseq::chip::spu::kEnvelopeMax;
using akseq::chip::spu::Phase;
using akseq::chip::spu::Ramp;
using akseq::chip::spu::sustainLevelOf;

namespace {

constexpr std::uint32_t kOneSecond = 44100;

// "Attack fast, hold near the maximum for ever": sustain level 0Eh, everything else zero.
//
// The sustain level lives in bits 3-0 of the LOW half-word (1F801C08h), so the register word is
// 0x000E000E — the value that looks right at a glance, 0x000F0000, puts the nibble in the wrong
// half-word and decodes to sustain level 0, which decays the voice to silence. That mistake is what
// the pitch and mixer tests caught the first time they ran.
//
// Attack (all zero) reaches the ceiling in three ticks, then decays to the sustain level
// (0Eh + 1) * 0x800 = 0x7800 = 30720 and holds there: the sustain rate's shift and step are both
// zero, so its step is positive but the level is at its target and stays within 6% of it. Sustain
// level 0Fh would be 0x8000, above the ceiling, and would instead route attack straight to sustain —
// also a hold, but one that depends on a special case rather than on the decay ramp, so it is not
// what the pitch and mixer tests want.
constexpr std::uint32_t kHoldNearMaximumRegister = 0x000E000Eu;
constexpr std::int32_t kHoldNearMaximumLevel = 0x7800;
EnvelopeRegister holdNearMaximum() { return EnvelopeRegister::fromRegister(kHoldNearMaximumRegister); }

void checkLevelInRange(const Envelope& envelope, int sample, const char* what) {
  AKSEQ_CHECK(envelope.level >= 0);
  AKSEQ_CHECK(envelope.level <= kEnvelopeMax);
  if (envelope.level < 0 || envelope.level > kEnvelopeMax) {
    std::printf("    %s: level %d out of range at sample %d\n", what, envelope.level, sample);
  }
}

}  // namespace

int main() {
  std::printf("test_spu_adsr: register decoding\n");

  // Register decoding: attack/decay in the low half-word, sustain/release in the high half-word.
  // Attack: bit15 exponential, bits14-10 shift, bits9-8 step, bits7-4 decay shift, bits3-0 sustain.
  // High:   bit31 sustain exponential, bit30 sustain direction, bits28-24 sustain shift,
  //         bits23-22 sustain step, bit21 release exponential, bits20-16 release shift.
  {
    const std::uint16_t low = static_cast<std::uint16_t>(
        (1u << 15) | (0x15u << 10) | (0x02u << 8) | (0x0Bu << 4) | 0x07u);
    const std::uint16_t high =
        static_cast<std::uint16_t>((1u << 15) | (1u << 14) | (0x11u << 8) | (0x01u << 6) |
                                   (1u << 5) | 0x13u);
    const EnvelopeRegister reg = EnvelopeRegister::fromRegister(
        static_cast<std::uint32_t>(low) | (static_cast<std::uint32_t>(high) << 16));

    AKSEQ_CHECK(reg.attackExponential);
    AKSEQ_CHECK_EQ(reg.attackShift, 0x15);
    AKSEQ_CHECK_EQ(reg.attackStep, 0x02);
    AKSEQ_CHECK_EQ(reg.decayShift, 0x0B);
    AKSEQ_CHECK_EQ(reg.sustainLevel, 0x07);

    AKSEQ_CHECK(reg.sustainExponential);
    AKSEQ_CHECK(reg.sustainDecreasing);
    AKSEQ_CHECK_EQ(reg.sustainShift, 0x11);
    AKSEQ_CHECK_EQ(reg.sustainStep, 0x01);
    AKSEQ_CHECK(reg.releaseExponential);
    AKSEQ_CHECK_EQ(reg.releaseShift, 0x13);
  }

  // Sustain level encoding: level = (N+1) * 0x800, including the documented 0Fh -> 0x8000 case.
  AKSEQ_CHECK_EQ(sustainLevelOf(0), 0x800);
  AKSEQ_CHECK_EQ(sustainLevelOf(7), 0x4000);
  AKSEQ_CHECK_EQ(sustainLevelOf(15), 0x8000);

  std::printf("test_spu_adsr: segment order and range\n");

  // A full cycle. Every segment is fast enough to complete well inside a second of samples, so
  // "did this transition ever happen" is a real question rather than a very long wait. The expected
  // result is a monotone sequence of segment phases with no skipped or repeated segment, ending back
  // at Off with the level at zero.
  {
    const std::uint16_t low =
        static_cast<std::uint16_t>((0x00u << 10) | (0x03u << 8) | (0x02u << 4) | 0x03u);
    // Sustain: decreasing, linear (bit 14 set, bit 31 clear), shift 4, step 2 -> step 561.
    // Release: shift 2, linear (bit 21 clear) -> step 24, reaching zero from the ceiling in about
    // 1400 samples, comfortably inside the budget below.
    const std::uint16_t high = static_cast<std::uint16_t>((1u << 14) | (0x04u << 8) | (0x02u << 6) |
                                                          (0x02u << 0));
    Envelope envelope;
    envelope.configure(EnvelopeRegister::fromRegister(
        static_cast<std::uint32_t>(low) | (static_cast<std::uint32_t>(high) << 16)));

    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Off));
    envelope.keyOn();
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Attack));
    AKSEQ_CHECK_EQ(envelope.level, 0);

    // Ordered list of the segments actually observed. Attack -> Decay -> Sustain -> Release -> Off
    // is the only legal order, so recording the order is a stronger check than counting samples.
    constexpr int kMaxObserved = 16;
    Phase observed[kMaxObserved] = {};
    int observedCount = 0;
    auto record = [&](Phase phase) {
      if (observedCount > 0 && observed[observedCount - 1] == phase) return;
      if (observedCount < kMaxObserved) observed[observedCount++] = phase;
    };
    record(envelope.phase);

    bool attackStrictlyIncreasing = true;
    int previousLevel = envelope.level;
    int releaseStartSample = -1;

    for (std::uint32_t sample = 0; sample < kOneSecond; ++sample) {
      if (sample == 4410) {
        envelope.keyOff();
        releaseStartSample = static_cast<int>(sample);
      }
      envelope.tick();
      checkLevelInRange(envelope, static_cast<int>(sample), "full cycle");

      if (envelope.phase == Phase::Attack && envelope.level < previousLevel) {
        attackStrictlyIncreasing = false;
      }
      previousLevel = envelope.level;
      record(envelope.phase);
    }

    AKSEQ_CHECK(attackStrictlyIncreasing);
    AKSEQ_CHECK(releaseStartSample == 4410);
    AKSEQ_CHECK(observedCount >= 5);
    if (observedCount >= 5) {
      AKSEQ_CHECK_EQ(static_cast<int>(observed[0]), static_cast<int>(Phase::Attack));
      AKSEQ_CHECK_EQ(static_cast<int>(observed[1]), static_cast<int>(Phase::Decay));
      AKSEQ_CHECK_EQ(static_cast<int>(observed[2]), static_cast<int>(Phase::Sustain));
      AKSEQ_CHECK_EQ(static_cast<int>(observed[3]), static_cast<int>(Phase::Release));
      AKSEQ_CHECK_EQ(static_cast<int>(observed[4]), static_cast<int>(Phase::Off));
    } else {
      std::printf("    only %d segments observed: ", observedCount);
      for (int i = 0; i < observedCount; ++i) std::printf("%s ", phaseName(observed[i]));
      std::printf("\n");
    }
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Off));
    AKSEQ_CHECK_EQ(envelope.level, 0);
  }

  std::printf("test_spu_adsr: individual segments\n");

  // Attack: shift 0, step 0, linear. The step is (7 << 11) = 14336 and an update lands on every
  // tick, so the level goes 0 -> 14336 -> 28672 -> 32767: the first sample at the ceiling is tick 2
  // and the transition to Decay happens there. Sustain level 0Fh means 0x8000, above the ceiling, so
  // the Decay phase is skipped and the envelope is in Sustain at the ceiling from tick 3 onward.
  {
    Envelope envelope;
    envelope.configure(EnvelopeRegister::fromRegister(0x0000u));

    envelope.keyOn();
    int samplesToMax = -1;
    for (int sample = 0; sample < 20000; ++sample) {
      envelope.tick();
      checkLevelInRange(envelope, sample, "attack");
      if (envelope.phase != Phase::Attack) {
        samplesToMax = sample;
        break;
      }
    }
    AKSEQ_CHECK_EQ(samplesToMax, 2);
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Sustain));
    AKSEQ_CHECK_EQ(envelope.level, kEnvelopeMax);

    // It holds there: sustain with mode/direction bits clear and step 0 tries to increase, but the
    // level is already clamped at the ceiling.
    for (int sample = 0; sample < 44100; ++sample) {
      envelope.tick();
      checkLevelInRange(envelope, sample, "sustain at ceiling");
    }
    AKSEQ_CHECK_EQ(envelope.level, kEnvelopeMax);
  }

  // Sustain hold: the envelope decays to the sustain level and then stays there for a whole second.
  // This is the "hold" case the pitch and mixer tests rely on, so it is asserted here explicitly: the
  // level must not drift, and it must stay well above silence.
  {
    Envelope envelope;
    envelope.configure(holdNearMaximum());
    envelope.keyOn();

    int guard = 0;
    while (envelope.phase != Phase::Sustain && guard < 20000) {
      envelope.tick();
      ++guard;
    }
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Sustain));

    const std::int32_t held = envelope.level;
    AKSEQ_CHECK_EQ(held, kHoldNearMaximumLevel);
    AKSEQ_CHECK(held > 0x6000);
    for (int sample = 0; sample < 44100; ++sample) {
      envelope.tick();
      checkLevelInRange(envelope, sample, "sustain hold");
    }
    AKSEQ_CHECK_EQ(envelope.level, held);
  }

  // Decay: exponential, always decreasing, down to the sustain level, then Sustain. Sustain level 6
  // means target 0x3800. Attack (all zero) reaches the ceiling in three ticks and this time does NOT
  // skip decay. Decay shift 4 gives step -561 at every tick, scaled by level/0x8000 in the
  // exponential mode, so the ramp is monotone decreasing by construction and terminates quickly.
  {
    const std::uint8_t sustainLevel = 0x06;  // (6+1)*0x800 = 0x3800
    const std::uint16_t low =
        static_cast<std::uint16_t>((0x00u << 10) | (0x00u << 8) | (0x04u << 4) | sustainLevel);
    Envelope envelope;
    envelope.configure(EnvelopeRegister::fromRegister(low));
    envelope.keyOn();

    // Run out the attack: with sustain level 6 the attack really does reach the ceiling first.
    int guard = 0;
    while (envelope.phase == Phase::Attack && guard < 40000) {
      envelope.tick();
      ++guard;
    }
    AKSEQ_CHECK(guard < 40000);
    AKSEQ_CHECK_EQ(envelope.level, kEnvelopeMax);

    int previous = envelope.level;
    int decreasing = 0;
    int samples = 0;
    while (envelope.phase == Phase::Decay && samples < 44100) {
      envelope.tick();
      checkLevelInRange(envelope, samples, "decay");
      if (envelope.level < previous) ++decreasing;
      if (envelope.level > previous) {
        std::printf("    decay increased: %d -> %d at sample %d\n", previous, envelope.level, samples);
      }
      previous = envelope.level;
      ++samples;
    }
    AKSEQ_CHECK(samples < 44100);
    AKSEQ_CHECK(decreasing > 10);
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Sustain));
    AKSEQ_CHECK(envelope.level <= sustainLevelOf(sustainLevel));
  }

  // Release ramps to zero and then the voice is Off, with the level exactly zero.
  {
    Envelope envelope;
    envelope.configure(holdNearMaximum());
    envelope.keyOn();

    int guard = 0;
    while (envelope.phase != Phase::Sustain && guard < 20000) {
      envelope.tick();
      ++guard;
    }
    envelope.keyOff();
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Release));

    int samples = 0;
    while (envelope.phase == Phase::Release && samples < 44100) {
      envelope.tick();
      checkLevelInRange(envelope, samples, "release");
      ++samples;
    }
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Off));
    AKSEQ_CHECK_EQ(envelope.level, 0);
    // Key off while already off is a no-op, not a restart of attack.
    envelope.keyOff();
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Off));
    // And key on restarts from zero.
    envelope.keyOn();
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Attack));
    AKSEQ_CHECK_EQ(envelope.level, 0);
  }

  // Force off (the End+Mute path) silences immediately from any phase.
  {
    Envelope envelope;
    envelope.configure(EnvelopeRegister::fromRegister(0x0000u));
    envelope.keyOn();
    envelope.tick();
    envelope.tick();
    AKSEQ_CHECK(envelope.level > 0);
    envelope.forceOff();
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Off));
    AKSEQ_CHECK_EQ(envelope.level, 0);
  }

  std::printf("test_spu_adsr: ramp behaviour\n");

  // Exponential increase is faked by quartering the update rate above 0x6000, but the level at
  // which that threshold is crossed depends on the step: with a step of 14336 the level is already
  // 28672 after the second update, so the slowdown only applies to the final update and the
  // exponential ramp reaches the ceiling on the same tick as the linear one. The rate difference is
  // therefore asserted through the *rounding* case, where the threshold is crossed exactly: shift
  // 0 / step bits 0 gives 14336 and crosses 0x6000 on the way to 28672, so a test that only compared
  // final sample counts would be measuring almost nothing. What is asserted here is the pair of
  // documented behaviours: both ramps reach the ceiling, and the exponential one is never faster.
  {
    Ramp linear;
    Ramp exponential;
    linear.reset(0x00, 0x7F, false, false);
    exponential.reset(0x00, 0x7F, false, true);

    std::int32_t linearLevel = 0;
    std::int32_t exponentialLevel = 0;
    int linearSamples = -1;
    int exponentialSamples = -1;
    for (int sample = 0; sample < 40000; ++sample) {
      linear.tick(linearLevel);
      exponential.tick(exponentialLevel);
      if (linearSamples < 0 && linearLevel >= kEnvelopeMax) linearSamples = sample;
      if (exponentialSamples < 0 && exponentialLevel >= kEnvelopeMax) exponentialSamples = sample;
    }
    AKSEQ_CHECK_EQ(linearSamples, 2);
    AKSEQ_CHECK_EQ(exponentialSamples, 2);
    AKSEQ_CHECK(exponentialSamples <= linearSamples);
    AKSEQ_CHECK_EQ(linearLevel, kEnvelopeMax);
    AKSEQ_CHECK_EQ(exponentialLevel, kEnvelopeMax);
  }

  // The threshold really does slow the ramp down, and this is the case where it is measurable: a
  // small step (shift 4 / step bits 0 -> base 7 << 7 = 896 per update) crosses 0x6000 partway up, so
  // the last stretch runs at half the update rate and the exponential ramp takes measurably longer
  // than the linear one. Crossing 0x6000 needs 0x6001/896 = 28 updates, then the remaining
  // 0x7FFF-0x6000 = 8191 needs 10 more at twice the interval on average, so the exponential ramp
  // lands roughly 10 ticks later.
  {
    Ramp linear;
    Ramp exponential;
    const std::uint8_t rate = static_cast<std::uint8_t>(4u << 2);  // shift 4, step bits 0
    linear.reset(rate, 0x7F, false, false);
    exponential.reset(rate, 0x7F, false, true);

    std::int32_t linearLevel = 0;
    std::int32_t exponentialLevel = 0;
    int linearSamples = -1;
    int exponentialSamples = -1;
    for (int sample = 0; sample < 20000; ++sample) {
      linear.tick(linearLevel);
      exponential.tick(exponentialLevel);
      if (linearSamples < 0 && linearLevel >= kEnvelopeMax) linearSamples = sample;
      if (exponentialSamples < 0 && exponentialLevel >= kEnvelopeMax) exponentialSamples = sample;
    }
    AKSEQ_CHECK(linearSamples > 0);
    AKSEQ_CHECK(exponentialSamples > linearSamples);
    AKSEQ_CHECK_EQ(linearLevel, kEnvelopeMax);
    AKSEQ_CHECK_EQ(exponentialLevel, kEnvelopeMax);
  }

  // Exponential decrease gets steeper as the level falls (step = step * level >> 15): each update
  // must take off a strictly larger amount than the one before it, right down to zero.
  {
    Ramp ramp;
    ramp.reset(0x00, 0x7F, true, true);
    std::int32_t level = 0x7FFF;
    std::int32_t lastDelta = 0;
    bool deltasGrow = true;
    int updates = 0;
    for (int sample = 0; sample < 200000 && level > 0; ++sample) {
      const std::int32_t before = level;
      if (!ramp.tick(level)) continue;
      ++updates;
      const std::int32_t delta = before - level;
      if (delta < lastDelta) deltasGrow = false;
      lastDelta = delta;
    }
    AKSEQ_CHECK_EQ(level, 0);
    AKSEQ_CHECK(updates > 100);
    AKSEQ_CHECK(deltasGrow);
  }

  // A decreasing ramp always terminates: the floored exponential step must never be zero while the
  // level is above the target, or release would hang. This is the guard's whole purpose. Rates of
  // shift 12 and up advance by 1 every 2^12 samples or more (about 340,000 ticks for shift 12 even
  // with the guard), so they are legal but deliberately outside this test's budget.
  {
    for (std::uint8_t shift = 0; shift <= 11; ++shift) {
      for (std::uint8_t step = 0; step < 4; ++step) {
        Ramp ramp;
        ramp.reset(static_cast<std::uint8_t>((shift << 2) | step), 0x7F, true, true);
        std::int32_t level = 0x7FFF;
        int samples = 0;
        while (level > 0 && samples < 200000) {
          ramp.tick(level);
          ++samples;
        }
        AKSEQ_CHECK(level == 0);
        if (level != 0) {
          std::printf("    decreasing ramp stuck: shift=%u step=%u level=%d\n", shift, step, level);
        }
      }
    }
  }

  // All-bits-set rate never updates (uncertainty U-4; implemented because it is the safe direction).
  {
    Ramp ramp;
    ramp.reset(0x7F, 0x7F, true, true);
    std::int32_t level = 1234;
    for (int sample = 0; sample < 1000; ++sample) ramp.tick(level);
    AKSEQ_CHECK_EQ(level, 1234);
  }

  return akseq::chip::test::finish("test_spu_adsr");
}
