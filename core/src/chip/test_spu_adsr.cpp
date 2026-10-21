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

#include <algorithm>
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

// "Reach the ceiling, then hold at the maximum sustain level": attack shift 3 step 3, decay shift 3,
// sustain level 0Fh, sustain rate zero. Register 0x00000F3F.
//
// Three register traps are baked into this constant, each of which the first runs of the pitch and
// mixer tests walked into:
//
//   1. The sustain level is bits 3-0 of the LOW half-word (1F801C08h). 0x000F0000 puts the nibble in
//      the wrong half-word and decodes to sustain level 0, which decays the voice to silence.
//   2. The decay step is applied as a single update, so it can OVERSHOOT the sustain level and land
//      BELOW it. The Sustain segment's step is always at least 1 (it is derived from 7 - step, and
//      7-n is never zero), so a level below the target then ramps back UP towards the ceiling and the
//      voice never settles. With decay shift 3 the exponential scaling keeps every decay update
//      above the target, so the level lands exactly on it.
//   3. Sustain level 0Fh is 0x8000, above the envelope ceiling, so Decay is skipped entirely and the
//      level is pinned at 0x7FFF; sustain shift 0 / step 0 then tries to increase but is already
//      clamped. That is the hold this constant relies on.
//
// Measured: the attack proceeds at 1024 per tick and reaches 0x7FFF at tick 31 (the step is
// 4 << (11-3) = 1024); the level then stays there for at least an hour of samples.
constexpr std::uint32_t kHoldAtMaximumRegister = 0x00000F3Fu;
constexpr std::int32_t kHoldAtMaximumLevel = 0x7FFF;
EnvelopeRegister holdAtMaximum() { return EnvelopeRegister::fromRegister(kHoldAtMaximumRegister); }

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
    // Attack: shift 0, step 0 -> step 14336, ceiling at tick 2.
    // Decay: shift 2 -> step -3584 at every tick, scaled by level/0x8000, down to sustain 03h
    //        (0x2000). A NON-maximum sustain level is essential here: with sustain 0Fh the target is
    //        0x8000, above the ceiling, and Decay is skipped entirely, which is correct behaviour but
    //        means this cycle would never exercise the segment.
    // Sustain: increasing (bit 14 clear), shift 4, step 0 -> +8 per tick against a level already at
    //          the target, i.e. a hold.
    // Release: shift 6, linear -> step 15, taking about 550 samples down from 0x2000. Shift 6 rather
    //          than 2 matters: at shift 2 the release step is 1020 and collapse is immediate, making
    //          "did Release happen" a one-sample question.
    const std::uint16_t low =
        static_cast<std::uint16_t>((0x00u << 10) | (0x00u << 8) | (0x02u << 4) | 0x03u);
    const std::uint16_t high = static_cast<std::uint16_t>((0x04u << 8) | (0x06u << 0));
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
    int sawReleaseTicks = 0;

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
      if (envelope.phase == Phase::Release) ++sawReleaseTicks;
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
      // The release must actually take time, not collapse to Off in the first tick.
      AKSEQ_CHECK(sawReleaseTicks > 1);
      std::printf("    full cycle: Release lasted %d samples\n", sawReleaseTicks);
    } else {
      std::printf("    only %d segments observed: ", observedCount);
      for (int i = 0; i < observedCount; ++i) std::printf("%s ", phaseName(observed[i]));
      std::printf("\n");
    }
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Off));
    AKSEQ_CHECK_EQ(envelope.level, 0);
  }

  std::printf("test_spu_adsr: individual segments\n");

  // Attack: shift 0, step 0, all other fields zero. The step is (7 << 11) = 14336 with an update
  // every tick, so the level goes 0 -> 14336 -> 28672 -> 32767: the first sample at the ceiling is
  // tick 2, and the transition out of Attack happens there.
  //
  // The register is 0x00000000, which means sustain level 0 -> target 0x800, NOT the 0x8000 that a
  // "sustain 0Fh" reading would give. The envelope therefore enters Decay (not Sustain) and the next
  // update takes it from 32767 straight to 0x800 in one step. That is the correct behaviour for this
  // register and it is asserted as such; the maximum-sustain case is covered by kHoldAtMaximumRegister
  // and the "holds at the ceiling" check below.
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
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Decay));
    AKSEQ_CHECK_EQ(envelope.level, kEnvelopeMax);

    // Decay converges on the sustain target 0x800 and hands over to Sustain there.
    int decaySamples = 0;
    while (envelope.phase == Phase::Decay && decaySamples < 44100) {
      envelope.tick();
      checkLevelInRange(envelope, decaySamples, "decay to 0x800");
      ++decaySamples;
    }
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Sustain));
    AKSEQ_CHECK_EQ(envelope.level, 0x7FF);  // one step (224) below the 0x800 target
  }

  // Attack into the ceiling, then hold: the holdAtMaximum register has sustain level 0Fh, i.e.
  // 0x8000, which is above the ceiling, so Decay has nowhere to go and the envelope goes straight to
  // Sustain pinned at 0x7FFF. Its attack shift is 3 rather than 0, so the step is 4 << (11-3) = 1024
  // and the ceiling arrives at tick 31 rather than in three ticks.
  {
    Envelope envelope;
    envelope.configure(holdAtMaximum());

    envelope.keyOn();
    int samplesToMax = -1;
    for (int sample = 0; sample < 20000; ++sample) {
      envelope.tick();
      checkLevelInRange(envelope, sample, "attack to ceiling");
      if (envelope.phase != Phase::Attack) {
        samplesToMax = sample;
        break;
      }
    }
    AKSEQ_CHECK_EQ(samplesToMax, 31);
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
    envelope.configure(holdAtMaximum());
    envelope.keyOn();

    int guard = 0;
    while (envelope.phase != Phase::Sustain && guard < 20000) {
      envelope.tick();
      ++guard;
    }
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Sustain));

    const std::int32_t held = envelope.level;
    AKSEQ_CHECK_EQ(held, kHoldAtMaximumLevel);
    AKSEQ_CHECK_EQ(held, std::min(sustainLevelOf(envelope.reg.sustainLevel), kEnvelopeMax));
    AKSEQ_CHECK(held > 0x6000);
    for (int sample = 0; sample < 44100; ++sample) {
      envelope.tick();
      checkLevelInRange(envelope, sample, "sustain hold");
    }
    AKSEQ_CHECK_EQ(envelope.level, held);
  }

  // Decay: exponential, always decreasing, down to the sustain level, then Sustain. Sustain level 6
  // means target 0x3800. Attack (all zero) reaches the ceiling in three ticks and this time does NOT
  // skip decay. Decay shift 6 gives a base step of 7 << 5 = 224, scaled by level/0x8000 in the
  // exponential mode. The fine step matters: with a coarse step the last update overshoots BELOW the
  // target (decay shift 4 lands on 13896 against a target of 14336), and Sustain then ramps back up
  // because its step is always at least 1. With shift 6 the landing is 14229, which is one step (224)
  // below the target rather than two dozen, and Sustain's +8 per tick cannot cover that difference
  // over any practical duration either — which is exactly why the pitch and mixer tests pin the
  // envelope at the ceiling instead of relying on a decay that settles.
  {
    const std::uint8_t sustainLevel = 0x06;  // (6+1)*0x800 = 0x3800
    const std::uint16_t low =
        static_cast<std::uint16_t>((0x00u << 10) | (0x00u << 8) | (0x06u << 4) | sustainLevel);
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
    std::int32_t landing = -1;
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
    landing = envelope.level;
    AKSEQ_CHECK(samples < 44100);
    AKSEQ_CHECK(decreasing > 10);
    AKSEQ_CHECK_EQ(static_cast<int>(envelope.phase), static_cast<int>(Phase::Sustain));
    // It must land at the target or within one step below it, never crash through: a decay that
    // overshot to near-silence and then had Sustain climb all the way back would be a defect.
    const std::int32_t target = sustainLevelOf(sustainLevel);
    const std::int32_t tolerance = 0x3800 / 64;  // one shift-6 step at full level
    AKSEQ_CHECK(landing <= target);
    AKSEQ_CHECK(landing >= target - tolerance);
    AKSEQ_CHECK(landing > target / 2);
  }

  // Release ramps to zero and then the voice is Off, with the level exactly zero.
  {
    Envelope envelope;
    envelope.configure(holdAtMaximum());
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

  // Exponential increase quarters the update INTERVAL above 0x6000 [S1]; the threshold is tested
  // against the level in force when the update is due. With the fastest ramp (shift 0 / step bits 0,
  // step 14336) the level is 28672 after two updates, so only the last stretch pays the quarter rate:
  // the linear ramp reaches the ceiling at tick 2, the exponential one at tick 5. An earlier model
  // quartered the rate from sample 0 and pinned 9; the hardware law is 5.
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
    AKSEQ_CHECK_EQ(exponentialSamples, 5);
    AKSEQ_CHECK(exponentialSamples >= linearSamples);
    AKSEQ_CHECK_EQ(linearLevel, kEnvelopeMax);
    AKSEQ_CHECK_EQ(exponentialLevel, kEnvelopeMax);
  }

  // The threshold slowdown in the case where it is clearly measurable: shift 4 / step bits 0 gives a
  // base step of 7 << 7 = 896 per update. The linear ramp reaches the ceiling at tick 36; the
  // exponential one climbs at 1 sample/update until the level passes 0x6000 (28 updates, tick 27)
  // and then continues at the quarter rate (4 samples/update) for the remaining 9 updates, landing
  // at tick 63. Both the direction and the magnitude are asserted, so a change that inverted the
  // slow-down, or one that applied it from sample 0 (the old 146), is caught rather than noted.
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
    AKSEQ_CHECK_EQ(linearSamples, 36);
    AKSEQ_CHECK_EQ(exponentialSamples, 63);
    AKSEQ_CHECK(exponentialSamples > linearSamples);
    AKSEQ_CHECK_EQ(linearLevel, kEnvelopeMax);
    AKSEQ_CHECK_EQ(exponentialLevel, kEnvelopeMax);
  }

  // THE MEASURED SLOW-PAD CASE (the user's "Ruined World's sy77 sample's attack is far too slow").
  // SNTp record 0 of CT 201 writes ADSR1 = 0xB9FF: attack shift 14, step 3, exponential. The PSF-SPU
  // oracle's ENVX trace rises from 0 at key-on 0.672 s to the ceiling at ~3.3 s; the [S1] law gives
  // 0x6000 at 49,152 samples and the last stretch at the quarter interval, 114,664 samples total
  // (2.60 s). The previous model (quarter rate from sample 0) took 262,136 samples = 5.95 s, which
  // is the reported symptom. The band rejects that value and accepts only the hardware law.
  {
    Envelope envelope;
    EnvelopeRegister reg;
    reg.attackExponential = true;
    reg.attackShift = 14;
    reg.attackStep = 3;
    reg.sustainLevel = 0x0F;  // decay is a no-op: the ceiling is the target
    envelope.configure(reg);
    envelope.keyOn();
    int samples = 0;
    while (envelope.phase == Phase::Attack && samples < 400000) {
      envelope.tick();
      ++samples;
    }
    AKSEQ_CHECK(envelope.phase != Phase::Attack);
    AKSEQ_CHECK(samples >= 113000 && samples <= 116000);
    AKSEQ_CHECK_EQ(envelope.level, kEnvelopeMax);
  }

  // Exponential decrease halves the step every time the level halves (step = step * level >> 15), so
  // each update must remove a STRICTLY SMALLER amount than the one before it, and the level must
  // still reach exactly zero. Measured deltas: 16384, 8192, 4096, 2048, ... 2, 1 over 14 updates.
  {
    Ramp ramp;
    ramp.reset(0x00, 0x7F, true, true);
    std::int32_t level = 0x7FFF;
    std::int32_t lastDelta = 0;
    bool deltasShrink = true;
    bool firstDelta = true;
    int updates = 0;
    for (int sample = 0; sample < 20000; ++sample) {
      const std::int32_t before = level;
      if (!ramp.tick(level)) {
        if (level == 0) break;
        continue;
      }
      ++updates;
      const std::int32_t delta = before - level;
      if (!firstDelta && delta > lastDelta) deltasShrink = false;
      firstDelta = false;
      lastDelta = delta;
    }
    AKSEQ_CHECK_EQ(level, 0);
    AKSEQ_CHECK_EQ(updates, 14);
    AKSEQ_CHECK(deltasShrink);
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
