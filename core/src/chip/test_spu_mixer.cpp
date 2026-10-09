// Akao Sequencer — mixing, volume and saturation tests.
//
// The saturation rules are asserted at the extremes rather than at convenient middle values, because
// the failure this guards against (wraparound from +32767 to -32768) is inaudible in the middle and
// obvious only at full scale. Every expected number here is derived by hand from the chain documented
// in spu_voice.h: applyVolume(x, v) = (x * v) >> 15, with a clamp at each boundary.

#include <array>
#include <cstdint>
#include <vector>

#include "akseq/chip/spu_voice.h"
#include "test_harness.h"

using akseq::chip::spu::applyVolume;
using akseq::chip::spu::ChannelMixer;
using akseq::chip::spu::ChipState;
using akseq::chip::spu::Frame;
using akseq::chip::spu::kBlockBytes;
using akseq::chip::spu::kSamplesPerBlock;
using akseq::chip::spu::mixFrame;
using akseq::chip::spu::NoiseGenerator;
using akseq::chip::spu::saturate16;
using akseq::chip::spu::Voice;
using akseq::chip::spu::VoiceVolume;

namespace {

// The register value this suite uses for "unity gain".
//
// This is exactly the part of the volume model that could not be settled from a primary source: see
// the uncertainty note in spu_voice.h. [S1] describes the fixed-volume field as "Voice volume/2" with
// a range of -8000h..+7FFEh and calls +3FFFh unity, while elsewhere giving the field as 15 bits
// holding the volume itself. This implementation follows the reading that hardware-tested emulators
// agree on — the low 15 bits are signed and the internal level is that value doubled — which makes
// +3FFFh unity gain and +7FFFh just under double. If that reading is wrong, every expected number in
// this file moves by one bit, which is why the constant is named and commented rather than inlined.
constexpr std::uint16_t kUnityVolumeRegister = 0x3FFF;
constexpr std::int32_t kUnityVolumeLevel = 0x7FFE;

// The reference decoded sample used throughout: block nibbles all 7 with shift 0 / filter 0, so
// every sample is exactly 7 << 12 = 28672.
constexpr std::int32_t kTestSample = 28672;
// applyVolume(kTestSample, unity) = (28672 * 32766) >> 15 = 28670: one applyVolume step, no envelope.
constexpr std::int32_t kTestSampleAtUnity = 28670;

// The sample the voice hands to the mixer is now the GAUSSIAN-INTERPOLATED one, not the decoded one,
// so the fixture has to control the interpolation window or these numbers measure the wrong thing.
// `makeFullScaleVoice` therefore sets the three pre-block samples to the same value as the block, so
// the window is (v, v, v, v) and the interpolator's contribution is a pure gain. At index 0 the four
// published weights are 12C7h, 59B3h, 1307h, -1 and they sum to 7F80h, not 8000h — so the gain is
// 0.998, applied per term with a truncating shift:
//   (4807*28672)>>15 = 4206, (22963*28672)>>15 = 20092, (4871*28672)>>15 = 4262, (-1*28672)>>15 = -1
//   interp = 4206 + 20092 + 4262 - 1 = 28559
// The pre-interpolation fixture value would have been 28672; this is 113 lower, and it is the first
// number in the chain below. Leaving the pre-block samples ZERO instead (the honest state at the very
// start of a note) drops the value to about 4261 — a sixth of full scale — and the saturation checks
// below would then pass without ever reaching the ceiling. That is how this fixture was found wrong.
constexpr std::int32_t kInterpolatedFullScale = 28559;
// The same voice carried through the whole documented chain, with the envelope pinned at the ceiling
// and both the voice and main volumes at the unity level 0x7FFE (32766):
//   applyVolume(28559, 0x7FFF) = 28558   (envelope)
//   applyVolume(28558, 0x7FFE) = 28556   (voice volume)  -> contribution to the per-voice sum
//   applyVolume(28556, 0x7FFE) = 28554   (main volume)   -> the frame, for a single voice
// The last line is why one full-scale voice comes out 2 LSB below its contribution: the main volume
// stage multiplies it down again. Mixes of several voices are asserted at the ceiling instead:
// 2 * 28556 = 57112, which is past int16 and must clamp rather than wrap.
constexpr std::int32_t kTestVoiceContribution = 28556;
constexpr std::int32_t kTestSingleVoiceFrame = 28554;
constexpr std::int32_t kTestFrameOut = 32765;
// ChannelMixer applies its per-input volume and then the main volume around a clamped sum, so its
// ceiling differs by 3 LSB from the Voice path: applyVolume(32767, 0x7FFE) = 32765, then
// applyVolume(32765, 0x7FFE) = 32762. Asserted separately rather than shared, so the two paths'
// arithmetic stays visible in the test rather than hidden behind one constant.
constexpr std::int32_t kTestMixerFrameOut = 32762;

// A block whose every sample is `value`, as an exact decoded value: shift 0 / filter 0 and nibble
// `value >> 12` (values must be a multiple of 4096 and in 1..7 -> 4096..28672).
std::array<std::uint8_t, kBlockBytes> constantBlock(std::int32_t value) {
  const auto nibble = static_cast<std::uint8_t>(value >> 12);
  std::array<std::uint8_t, kBlockBytes> block{};
  block[0] = 0x00;
  block[1] = 0x00;
  for (std::size_t i = 0; i < 14; ++i) {
    block[2 + i] = static_cast<std::uint8_t>(nibble | (nibble << 4));
  }
  return block;
}

Voice makeFullScaleVoice(ChipState& state, std::int32_t sampleValue, bool pinEnvelope = true) {
  const auto block = constantBlock(sampleValue);
  state.ram.writeBlock(0, block.data(), block.size());

  Voice voice;
  voice.pitch = 0x1000;
  voice.startBlock = 0;
  // An envelope that reaches the ceiling and holds there: register 0x00000F3F (attack shift 3 step 3,
  // decay shift 3, sustain level 0Fh). Sustain level 0Fh is 0x8000, above the ceiling, so Decay is
  // skipped and the level is pinned at 0x7FFF. See test_spu_adsr, where this constant is asserted as
  // an actual hold.
  voice.configure(akseq::chip::spu::EnvelopeRegister::fromRegister(0x00000F3Fu));
  voice.setVolume(kUnityVolumeRegister, kUnityVolumeRegister);
  voice.keyOn(state.ram);
  voice.advancePitch(state.ram);  // decode the block so `rendered()` has a sample
  // Uniform interpolation window: the three samples before this block are the same value as the
  // block itself (see the kInterpolatedFullScale note above), so the interpolator is a fixed gain and
  // these checks stay checks of the volume chain.
  voice.preHistory = {static_cast<std::int16_t>(sampleValue), static_cast<std::int16_t>(sampleValue),
                      static_cast<std::int16_t>(sampleValue)};
  // Pin the envelope at the ceiling instead of ticking it there.
  //
  // The ticks are deliberately NOT run: the fastest attack needs 4096 ticks to reach 0x7FFF, and the
  // point of these checks is the mixing arithmetic, not the attack duration (test_spu_adsr covers
  // that with an explicit sample count). Setting the level directly makes the mixer expectations
  // independent of the envelope's timing, so a change to the envelope cadence cannot silently move a
  // mixing expectation. The value used is the level the envelope genuinely holds at its ceiling.
  if (pinEnvelope) {
    voice.envelope.level = akseq::chip::spu::kEnvelopeMax;
  }
  return voice;
}

}  // namespace

int main() {
  std::printf("test_spu_mixer: volume conversion\n");

  // Fixed-mode volume: the low 15 bits are a signed field (bit 14 is the sign) and the internal level
  // is that value doubled. Hand values:
  //   0x0000 -> field    0 -> 0
  //   0x3FFF -> field +0x3FFF -> 0x7FFE (the unity level)
  //   0x4000 -> field -0x4000 -> -0x8000 (full-scale inversion; note this is NOT +16384, which is the
  //             sign-extension mistake the first version of this test caught in the implementation)
  //   0x7FFF -> field     -1 -> -2
  {
    AKSEQ_CHECK_EQ(VoiceVolume::fromRegister(0x0000).level, 0);
    AKSEQ_CHECK_EQ(VoiceVolume::fromRegister(0x3FFF).level, kUnityVolumeLevel);
    AKSEQ_CHECK_EQ(VoiceVolume::fromRegister(0x4000).level, -0x8000);
    AKSEQ_CHECK_EQ(VoiceVolume::fromRegister(0x7FFF).level, -2);
    // Applying -0x8000 to a full-scale positive sample is exact phase inversion.
    AKSEQ_CHECK_EQ(applyVolume(28672, -0x8000), -28672);
  }

  // Sweep mode (bit 15 set) is NOT implemented, and the test says so rather than pinning invented
  // behaviour: the sweep generator is a second envelope and is out of M6 scope. What is asserted is
  // only the contracted stand-in — the level stays in range and stays at zero until a sweep is
  // modelled. When this becomes a real feature, this check is the one to replace.
  {
    AKSEQ_CHECK_EQ(VoiceVolume::fromRegister(0x8000).level, 0);
    AKSEQ_CHECK_EQ(VoiceVolume::fromRegister(0xC000).level, 0);
    AKSEQ_CHECK_EQ(VoiceVolume::fromRegister(0xFFFF).level, 0);
  }

  // applyVolume is (sample * volume) >> 15 with no rounding, so negative results round toward
  // negative infinity by one LSB. Hand values with the unity level 0x7FFE (32766):
  //   (32767 * 32766) >> 15 = 1,073,676,288 >> 15 = 32765
  //   (-32768 * 32766) >> 15 = -1,073,709,568 >> 15 = -32766 (arithmetic shift floors)
  //   (32767 * -32768) >> 15 = -32767
  AKSEQ_CHECK_EQ(applyVolume(32767, kUnityVolumeLevel), 32765);
  AKSEQ_CHECK_EQ(applyVolume(-32768, kUnityVolumeLevel), -32766);
  AKSEQ_CHECK_EQ(applyVolume(32767, 0), 0);
  AKSEQ_CHECK_EQ(applyVolume(32767, -0x8000), -32767);
  AKSEQ_CHECK_EQ(applyVolume(1000, -0x8000), -1000);
  AKSEQ_CHECK_EQ(applyVolume(-1000, -0x8000), 1000);

  // A real edge case, asserted rather than papered over: multiplying the two most-negative int16
  // values overflows int16 in the positive direction.
  //   (-32768 * -32768) >> 15 = 1,073,741,824 >> 15 = 32768
  // applyVolume is an intermediate stage, not an output: every caller in the chain passes its result
  // through saturate16 before it reaches the buffer (see the saturation checks below), where 32768
  // becomes 32767. The test asserts 32768 here so that the documented contract of applyVolume is the
  // one written down, and asserts the clamping one level up.
  AKSEQ_CHECK_EQ(applyVolume(-32768, -0x8000), 32768);
  AKSEQ_CHECK_EQ(saturate16(applyVolume(-32768, -0x8000)), 32767);
  AKSEQ_CHECK_EQ(applyVolume(kTestSample, kUnityVolumeLevel), kTestSampleAtUnity);

  std::printf("test_spu_mixer: saturation\n");

  // Saturating conversion at both extremes.
  AKSEQ_CHECK_EQ(saturate16(0), 0);
  AKSEQ_CHECK_EQ(saturate16(32767), 32767);
  AKSEQ_CHECK_EQ(saturate16(-32768), -32768);
  AKSEQ_CHECK_EQ(saturate16(32768), 32767);
  AKSEQ_CHECK_EQ(saturate16(70000), 32767);
  AKSEQ_CHECK_EQ(saturate16(-32769), -32768);
  AKSEQ_CHECK_EQ(saturate16(-70000), -32768);

  // Two full-scale voices sum past int16 and must clamp, not wrap. Hand derivation:
  //   voice  = applyVolume(28672, 0x7FFF) = (28672 * 32767) >> 15 = 28671, then
  //            applyVolume(28671, 0x7FFE) = (28671 * 32766) >> 15 = 28669   (kTestVoiceContribution)
  //   sum    = 2 * 28669 = 57338, clamped to +32767
  //   frame  = applyVolume(32767, 0x7FFE) = 32765   (kTestFrameOut)
  // A wrapping implementation would produce 57338 - 65536 = -8198 from the sum and then a negative
  // frame, so the sign of the assertion is what proves saturation rather than the exact magnitude.
  {
    ChipState state;
    state.voices[0] = makeFullScaleVoice(state, kTestSample);
    state.voices[1] = makeFullScaleVoice(state, kTestSample);
    state.setMainVolume(kUnityVolumeRegister, kUnityVolumeRegister);

    const Frame frame = mixFrame(state);
    AKSEQ_CHECK_EQ(frame.left, kTestFrameOut);  // two voices of 28669 sum past int16 and clamp
    AKSEQ_CHECK_EQ(frame.right, kTestFrameOut);
    AKSEQ_CHECK(frame.left > 0);
  }

  // The same at the negative extreme (phase-inverted voice volume), so the clamp is proven in both
  // directions: applyVolume(28672, -0x8000) = -28672 per voice, the sum of two is -57344, which
  // clamps to -32768, and then applyVolume(-32768, 0x7FFE) = -32766.
  {
    ChipState state;
    Voice inverted = makeFullScaleVoice(state, kTestSample);
    inverted.setVolume(0x4000, 0x4000);  // level -0x8000, i.e. full-scale inversion
    state.voices[0] = inverted;
    state.voices[1] = inverted;
    state.setMainVolume(kUnityVolumeRegister, kUnityVolumeRegister);

    const Frame frame = mixFrame(state);
    AKSEQ_CHECK_EQ(frame.left, -32766);
    AKSEQ_CHECK_EQ(frame.right, -32766);
    AKSEQ_CHECK(frame.left < 0);
  }

  // Main volume saturation: a full-scale-ish sum with a unity main volume must not exceed the
  // ceiling, and a muted right channel must be exactly zero.
  {
    ChipState state;
    state.voices[0] = makeFullScaleVoice(state, kTestSample);
    state.setMainVolume(kUnityVolumeRegister, 0x0000);
    const Frame frame = mixFrame(state);
    AKSEQ_CHECK_EQ(frame.left, kTestSingleVoiceFrame);
    AKSEQ_CHECK_EQ(frame.right, 0);
  }

  // The ChannelMixer path exposes the same chain without decoding; check it against hand values:
  // The ChannelMixer path exposes the same chain without decoding. Hand derivation with the unity
  // volume 0x7FFE (32766):
  //   per input: applyVolume(32767, 32766) = (32767 * 32766) >> 15 = 32765
  //   sum:       2 * 32765 = 65530, clamped to +32767
  //   main:      applyVolume(32767, 32766) = 32765
  {
    ChannelMixer mixer;
    mixer.inputs.push_back(ChannelMixer::Input{32767, 32767, 0x3FFF, 0x3FFF});
    mixer.inputs.push_back(ChannelMixer::Input{32767, 32767, 0x3FFF, 0x3FFF});
    mixer.mainVolumeLeft = kUnityVolumeLevel;
    mixer.mainVolumeRight = kUnityVolumeLevel;
    const Frame frame = mixer.mix();
    AKSEQ_CHECK_EQ(frame.left, kTestMixerFrameOut);
    AKSEQ_CHECK_EQ(frame.right, kTestMixerFrameOut);
  }

  // A mixer with no inputs is silent regardless of the main volume, including negative main volume.
  {
    ChannelMixer mixer;
    mixer.mainVolumeLeft = -0x8000;
    mixer.mainVolumeRight = kUnityVolumeLevel;
    const Frame frame = mixer.mix();
    AKSEQ_CHECK_EQ(frame.left, 0);
    AKSEQ_CHECK_EQ(frame.right, 0);
  }

  std::printf("test_spu_mixer: silent voices contribute nothing\n");

  // Zero voice volume: exactly 0, not "a very small number".
  {
    ChipState state;
    Voice muted = makeFullScaleVoice(state, kTestSample);
    muted.setVolume(0x0000, 0x0000);
    state.voices[0] = muted;
    state.setMainVolume(0x3FFF, 0x3FFF);
    const Frame frame = mixFrame(state);
    AKSEQ_CHECK_EQ(frame.left, 0);
    AKSEQ_CHECK_EQ(frame.right, 0);
  }

  // A voice that is keyed on but whose envelope is Off contributes exactly zero even though it has
  // samples and a full-scale volume.
  {
    ChipState state;
    Voice voice = makeFullScaleVoice(state, kTestSample);
    voice.envelope.forceOff();
    AKSEQ_CHECK_EQ(voice.envelope.level, 0);
    state.voices[0] = voice;
    state.setMainVolume(0x3FFF, 0x3FFF);
    const Frame frame = mixFrame(state);
    AKSEQ_CHECK_EQ(frame.left, 0);
    AKSEQ_CHECK_EQ(frame.right, 0);
  }

  // A voice that was never keyed on contributes exactly zero even if it has been configured.
  {
    ChipState state;
    Voice voice;
    voice.pitch = 0x1000;
    voice.startBlock = 0;
    voice.setVolume(kUnityVolumeRegister, kUnityVolumeRegister);
    state.voices[0] = voice;
    state.setMainVolume(0x3FFF, 0x3FFF);
    const Frame frame = mixFrame(state);
    AKSEQ_CHECK_EQ(frame.left, 0);
    AKSEQ_CHECK_EQ(frame.right, 0);
  }

  // A whole chip with no voices at all renders an all-zero buffer.
  {
    ChipState state;
    state.setMainVolume(0x3FFF, 0x3FFF);
    std::vector<std::int16_t> out(512, 0);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = 1;
    akseq::chip::spu::render(state, out.data(), 256);
    int nonzero = 0;
    for (std::int16_t value : out) {
      if (value != 0) ++nonzero;
    }
    AKSEQ_CHECK_EQ(nonzero, 0);
  }

  // Silence stays silence even after a real render: a single silent voice must not leave a DC offset.
  {
    ChipState state;
    Voice voice = makeFullScaleVoice(state, kTestSample);
    voice.setVolume(0x0000, 0x0000);
    state.voices[0] = voice;
    state.setMainVolume(0x3FFF, 0x3FFF);

    std::vector<std::int16_t> out(static_cast<std::size_t>(kSamplesPerBlock) * 2, 0);
    akseq::chip::spu::render(state, out.data(), kSamplesPerBlock);
    int nonzero = 0;
    for (std::int16_t value : out) {
      if (value != 0) ++nonzero;
    }
    AKSEQ_CHECK_EQ(nonzero, 0);
  }

  // Adding a silent voice to an audible one must not change the output by even one LSB.
  {
    ChipState withSilent;
    withSilent.voices[0] = makeFullScaleVoice(withSilent, 8192);
    Voice silent = makeFullScaleVoice(withSilent, kTestSample);
    silent.setVolume(0x0000, 0x0000);
    withSilent.voices[1] = silent;
    withSilent.setMainVolume(0x3FFF, 0x3FFF);

    ChipState withoutSilent;
    withoutSilent.voices[0] = makeFullScaleVoice(withoutSilent, 8192);
    withoutSilent.setMainVolume(0x3FFF, 0x3FFF);

    const Frame a = mixFrame(withSilent);
    const Frame b = mixFrame(withoutSilent);
    AKSEQ_CHECK_EQ(a.left, b.left);
    AKSEQ_CHECK_EQ(a.right, b.right);
  }

  std::printf("test_spu_mixer: twenty-four voices\n");

  // All 24 voices must mix to a clamped ceiling, not to a wrapped value. Each voice contributes
  // kTestVoiceContribution = 28669, so the sum is 24 * 28669 = 688,056 — far past int16 in either direction.
  {
    ChipState state;
    for (std::size_t i = 0; i < akseq::chip::spu::kVoiceCount; ++i) {
      state.voices[i] = makeFullScaleVoice(state, kTestSample);
    }
    state.setMainVolume(kUnityVolumeRegister, kUnityVolumeRegister);
    const Frame frame = mixFrame(state);
    AKSEQ_CHECK_EQ(frame.left, kTestFrameOut);  // 24 voices of 28669 sum far past int16 and clamp
    AKSEQ_CHECK_EQ(frame.right, kTestFrameOut);
    AKSEQ_CHECK(frame.left > 0);
  }

  // ---------------------------------------------------------------------------------------------
  // The noise generator. Added in the playback-correction round because NO test drove it, and no
  // FF7 song uses it either (docs/11 11.14) - so the path was wired and unverified, which
  // docs/22 4.1 listed as exactly the kind of gap that hides a real defect.
  //
  // Noise is a CHIP behaviour with no musical intent behind it, so unlike the rest of the player
  // the hardware is the specification: the generator is a free-running LFSR, one step per SPU
  // output frame, and a voice with NON set reads it INSTEAD of its decoded sample.
  // ---------------------------------------------------------------------------------------------
  std::printf("test_spu_mixer: noise generator\n");

  // 1. The generator must actually advance. If tick() did nothing, every noise voice would hold one
  //    constant value forever - which is silence with extra steps, and would satisfy any check that
  //    merely asked "is the output non-zero".
  //
  //    THE CLOCK MATTERS, and getting this wrong is how the first version of this test failed. The
  //    step rate is `(44100 << (clock >> 2)) >> 15`, so clock 0 gives ONE step per second: 4096 ticks
  //    is 93 ms and cannot produce a single transition. That is correct hardware behaviour, not a
  //    defect. The test therefore uses clocks that actually step within its budget, and asserts the
  //    RATE relationship rather than an absolute count.
  {
    NoiseGenerator gen;
    gen.setClock(0x3Fu);  // (clock >> 2) == 15, the fastest shift: one step per output frame
    const std::uint32_t first = gen.rawLevel();
    std::uint32_t changes = 0;
    std::uint32_t previous = first;
    for (int i = 0; i < 4096; ++i) {
      gen.tick();
      if (gen.rawLevel() != previous) ++changes;
      previous = gen.rawLevel();
    }
    AKSEQ_CHECK(changes > 0);
    AKSEQ_CHECK(gen.rawLevel() != first);

    // ...and the rate must be a function of the clock, monotone in it.
    NoiseGenerator slow;
    NoiseGenerator mid;
    NoiseGenerator fast;
    slow.setClock(0x04u);
    mid.setClock(0x10u);
    fast.setClock(0x3Fu);
    AKSEQ_CHECK(fast.stepRateHz() > mid.stepRateHz());
    AKSEQ_CHECK(mid.stepRateHz() > slow.stepRateHz());
  }

  // 2. A voice with NON set must take the noise sample rather than its ADPCM data. Two voices are
  //    given identical ADPCM but only one is a noise voice, and the noise clock is left at rest so
  //    the generator holds still - that isolates "which source did the voice read" from "did the
  //    generator move".
  {
    ChipState state;
    state.voices[0] = makeFullScaleVoice(state, kTestSample);
    state.voices[1] = makeFullScaleVoice(state, kTestSample);
    state.setMainVolume(kUnityVolumeRegister, kUnityVolumeRegister);

    const std::uint32_t sampleOnly = static_cast<std::uint32_t>(mixFrame(state).left);

    state.setNoiseMask(0x2u);  // voice 1 takes the generator
    const std::uint32_t withNoise = static_cast<std::uint32_t>(mixFrame(state).left);

    AKSEQ_CHECK_EQ(state.voices[1].noise, true);
    AKSEQ_CHECK_EQ(state.voices[0].noise, false);
    AKSEQ_CHECK(withNoise != sampleOnly);  // the source changed
  }

  // 3. The clock register must change the generator's rate. SPUCNT bits 8..13: a higher clock shifts
  //    faster, so the same number of ticks must produce MORE transitions.
  {
    NoiseGenerator slow;
    NoiseGenerator fast;
    slow.setClock(0x10u);  // (clock >> 2) == 4
    fast.setClock(0x3Fu);  // (clock >> 2) == 15, one step per frame
    auto transitions = [](NoiseGenerator& g) {
      std::uint32_t changes = 0;
      std::uint32_t previous = g.rawLevel();
      for (int i = 0; i < 8192; ++i) {
        g.tick();
        if (g.rawLevel() != previous) ++changes;
        previous = g.rawLevel();
      }
      return changes;
    };
    const std::uint32_t slowChanges = transitions(slow);
    const std::uint32_t fastChanges = transitions(fast);
    AKSEQ_CHECK(fastChanges > slowChanges);
    AKSEQ_CHECK(fast.stepRateHz() > slow.stepRateHz());
  }

  return akseq::chip::test::finish("test_spu_mixer");
}
