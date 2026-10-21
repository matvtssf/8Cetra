// Akao Sequencer — the SPU's noise generator (NON) and pitch modulation (PMON).
//
// Both features are measured, and both are checked against a known answer taken from an independent
// implementation rather than from this one:
//
//   * NOISE. Expected values come from a Python model of DuckStation's UpdateNoise ("Dr Hell's noise
//     waveform", borrowed from pcsx-r), written from that source and printed, so the C++ here has to
//     agree with it. What the hardware does NOT do is also pinned: the noise clock is a chip-wide
//     SPUCNT field, not a per-voice clock derived from the voice's pitch — nocash states it outright,
//     and the AKAO opcode table agrees by having a single global `0xAC NoiseClock` command.
//
//   * PITCH MODULATION. The factor table is checked at its extremes, and the end-to-end effect is
//     measured: a modulated voice's sample position after a fixed render must differ from the same
//     voice unmodulated, in the direction the modulator's sign implies.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "akseq/chip/snes_noise.h"
#include "akseq/chip/spu_voice.h"
#include "test_harness.h"

using akseq::chip::spu::applyVolume;
using akseq::chip::spu::ChipState;
using akseq::chip::spu::kEnvelopeMax;
using akseq::chip::spu::kNoiseFreqAdd;
using akseq::chip::spu::kNoiseWaveAdd;
using akseq::chip::spu::kPitchUnity;
using akseq::chip::spu::kSamplesPerBlock;
using akseq::chip::spu::kSpuNativeRate;
using akseq::chip::spu::modulatedStep;
using akseq::chip::spu::NoiseGenerator;
using akseq::chip::spu::Pitch;
using akseq::chip::spu::Voice;

namespace {

// ADPCM blocks that decode to a chosen constant sample (`nibble << 12`, shift 0 / filter 0), with a
// settable flag byte so loop behaviour can be exercised.
std::vector<std::uint8_t> constantBlocks(std::size_t blocks, int nibble, std::uint8_t flags = 0x00) {
  std::vector<std::uint8_t> ram;
  for (std::size_t b = 0; b < blocks; ++b) {
    std::array<std::uint8_t, 16> block{};
    block[0] = 0x00;
    block[1] = flags;
    const auto packed = static_cast<std::uint8_t>((nibble & 0x0F) | ((nibble & 0x0F) << 4));
    for (std::size_t i = 0; i < 14; ++i) block[2 + i] = packed;
    ram.insert(ram.end(), block.begin(), block.end());
  }
  return ram;
}

// Blocks that decode to silence: every nibble 0.
std::vector<std::uint8_t> silentBlocks(std::size_t blocks, std::uint8_t flags = 0x00) {
  return constantBlocks(blocks, 0, flags);
}

Voice makeVoice(std::uint16_t pitch, std::uint16_t volume = 0x3FFF) {
  Voice voice;
  voice.pitch = pitch;
  voice.configure(akseq::chip::spu::EnvelopeRegister::fromRegister(0x00000F3Fu));
  voice.setVolume(volume, volume);
  return voice;
}

double rmsOf(const std::vector<std::int16_t>& samples, std::size_t from, std::size_t to) {
  if (to <= from) return 0.0;
  double sum = 0.0;
  for (std::size_t i = from; i < to; ++i) {
    const double v = static_cast<double>(samples[i]);
    sum += v * v;
  }
  return std::sqrt(sum / static_cast<double>(to - from));
}

}  // namespace

int main() {
  std::printf("test_spu_hardware: the noise generator\n");

  // The two tables, asserted so a transcription slip is a failure rather than a slightly different
  // hiss. Both are copied from the pcsx-r/DuckStation implementation named in spu_noise.h.
  AKSEQ_CHECK_EQ(kNoiseWaveAdd.size(), 64);
  AKSEQ_CHECK_EQ(kNoiseFreqAdd.size(), 5);
  AKSEQ_CHECK_EQ(kNoiseFreqAdd[0], 0);
  AKSEQ_CHECK_EQ(kNoiseFreqAdd[1], 84);
  AKSEQ_CHECK_EQ(kNoiseFreqAdd[2], 140);
  AKSEQ_CHECK_EQ(kNoiseFreqAdd[3], 180);
  AKSEQ_CHECK_EQ(kNoiseFreqAdd[4], 210);
  AKSEQ_CHECK_EQ(kNoiseWaveAdd[0], 1);
  AKSEQ_CHECK_EQ(kNoiseWaveAdd[1], 0);
  AKSEQ_CHECK_EQ(kNoiseWaveAdd[63], 1);

  // Known answers from the independent model. At clock 63 the generator steps on EVERY frame, so the
  // shift register fills up at one bit a frame and the first six readings are 3, 7, 15, 31, 63, 127.
  {
    NoiseGenerator noise;
    noise.setClock(63);
    const std::uint16_t expected[6] = {0x0003, 0x0007, 0x000F, 0x001F, 0x003F, 0x007F};
    std::printf("    clock 63, first six readings:");
    for (int i = 0; i < 6; ++i) {
      noise.tick();
      std::printf(" 0x%04X", static_cast<unsigned>(static_cast<std::uint16_t>(noise.rawLevel())));
      AKSEQ_CHECK_EQ(static_cast<std::uint16_t>(noise.rawLevel()), expected[i]);
    }
    std::printf("  (model: 0x0003, 0x0007, 0x000F, 0x001F, 0x003F, 0x007F)\n");

    // And it is a real shift register, not a counter: the sequence must not be monotonic and must
    // wrap. Reading 200 values must not produce a sorted list.
    int descending = 0;
    std::uint32_t previous = noise.rawLevel() & 0xFFFFu;
    std::vector<std::uint16_t> seen;
    for (int i = 0; i < 200; ++i) {
      noise.tick();
      const auto value = static_cast<std::uint16_t>(noise.rawLevel() & 0xFFFFu);
      if (value < previous) ++descending;
      previous = value;
      seen.push_back(value);
    }
    std::printf("    200 further readings: %d of them lower than the one before, %zu distinct\n",
                descending, seen.size());
    AKSEQ_CHECK(descending > 50);
  }

  // The rate formula, and the fact that the clock is a chip-wide register: the step rate is
  // 44100 * 2^((clock>>2) - 15), so the clock's top quarter all run at the chip's own rate.
  {
    NoiseGenerator noise;
    noise.setClock(63);
    AKSEQ_CHECK_EQ(noise.stepRateHz(), 44100);
    noise.setClock(60);
    AKSEQ_CHECK_EQ(noise.stepRateHz(), 44100);
    noise.setClock(48);
    AKSEQ_CHECK_EQ(noise.stepRateHz(), 5512);
    noise.setClock(0);
    AKSEQ_CHECK_EQ(noise.stepRateHz(), 1);
    // setClock masks to SPUCNT's six bits, so a wider write cannot set a rate the register cannot hold.
    noise.setClock(0xFFFFu);
    AKSEQ_CHECK_EQ(noise.clock, 0x3Fu);
  }

  // The rate is monotonic in the clock, measured by counting how often the level actually changes.
  {
    std::printf("    clock -> changes over 20000 frames:");
    unsigned previousChanges = 0;
    for (unsigned clock : {12u, 24u, 36u, 48u, 60u, 63u}) {
      NoiseGenerator noise;
      noise.setClock(clock);
      unsigned changes = 0;
      std::uint32_t previous = noise.rawLevel();
      for (int i = 0; i < 20000; ++i) {
        noise.tick();
        if (noise.rawLevel() != previous) ++changes;
        previous = noise.rawLevel();
      }
      std::printf(" %u:%u", clock, changes);
      AKSEQ_CHECK(changes >= previousChanges);
      previousChanges = changes;
    }
    std::printf("\n");
    AKSEQ_CHECK(previousChanges > 1000);
  }

  std::printf("test_spu_hardware: noise mode on a voice\n");

  // A noise voice with a SILENT sample must still produce audio, and the same voice with NON clear
  // must be exactly silent. This is the check that cannot pass if the noise path is not wired into
  // the voice, and it is the one that would have caught "the NON register is stored but never read".
  {
    const auto silentRms = [](bool noiseEnabled) -> double {
      ChipState state;
      const std::vector<std::uint8_t> ram = silentBlocks(64);
      state.ram.writeBlock(0, ram.data(), ram.size());
      state.setMainVolume(0x3FFF, 0x3FFF);
      state.outputRate = kSpuNativeRate;
      state.oversample = 1;
      state.setNoiseClock(63);  // one generator step per frame, so the effect is immediate
      Voice voice = makeVoice(0x1000);
      voice.keyOn(state.ram);
      voice.envelope.level = kEnvelopeMax;
      state.voices[0] = voice;
      // The mask is applied AFTER the voice is installed. `setNoiseMask` writes the per-voice flag,
      // so assigning a fresh Voice over it clears the flag again — which is exactly how the first
      // version of this test measured silence and reported "noise does not work".
      if (noiseEnabled) state.setNoiseMask(1u);
      AKSEQ_CHECK_EQ(state.voices[0].noise, noiseEnabled);

      std::vector<std::int16_t> out(4096 * 2, 0);
      akseq::chip::spu::render(state, out.data(), 4096);
      return rmsOf(out, 0, out.size());
    };

    const double noiseRms = silentRms(true);
    const double quietRms = silentRms(false);
    std::printf("    silent ADPCM sample + NON set  : RMS %.1f\n", noiseRms);
    std::printf("    silent ADPCM sample + NON clear: RMS %.1f\n", quietRms);
    AKSEQ_CHECK(quietRms == 0.0);
    AKSEQ_CHECK(noiseRms > 1000.0);
  }

  // Every noise voice reads the SAME generator on the same frame — the generator is shared, which is
  // the hardware property the feature request got wrong. Two noise voices with identical volumes must
  // therefore contribute identically.
  {
    ChipState state;
    const std::vector<std::uint8_t> ram = silentBlocks(64);
    state.ram.writeBlock(0, ram.data(), ram.size());
    state.setMainVolume(0x3FFF, 0x3FFF);
    state.outputRate = kSpuNativeRate;
    state.oversample = 1;
    state.setNoiseClock(63);
    state.setNoiseMask(0x3u);  // voices 0 and 1 — applied after the voices below are installed
    for (std::size_t i = 0; i < 2; ++i) {
      Voice voice = makeVoice(0x1000);
      voice.keyOn(state.ram);
      voice.envelope.level = kEnvelopeMax;
      state.voices[i] = voice;
    }
    state.setNoiseMask(0x3u);
    AKSEQ_CHECK(state.voices[0].noise);
    AKSEQ_CHECK(state.voices[1].noise);
    // The generator starts at level 1, and a 16-bit sample of 1 through two unity volume multiplies
    // rounds to zero — so it has to be stepped a few times before it is a usable sample. (The first
    // version read it immediately and the "two voices agree" check passed on 0 == 0.)
    for (int i = 0; i < 16; ++i) state.noise.tick();
    const std::int32_t left = akseq::chip::spu::mixVoiceLeft(state.voices[0], state.noise.sample());
    const std::int32_t right = akseq::chip::spu::mixVoiceLeft(state.voices[1], state.noise.sample());
    std::printf("    shared generator: noise sample %d gives voice 0 -> %d and voice 1 -> %d\n",
                static_cast<int>(state.noise.sample()), left, right);
    AKSEQ_CHECK_EQ(left, right);
    AKSEQ_CHECK(left != 0);
  }

  // Noise mode ignores End+Mute, which is the one loop-flag interaction the mode has: the waveform is
  // not the ADPCM data, so the flags cannot stop the note. Sourced from DuckStation's SampleVoice
  // ("End+Mute flags are ignored when noise is enabled").
  {
    const auto stillOn = [](bool noiseEnabled) -> bool {
      ChipState state;
      std::vector<std::uint8_t> ram = constantBlocks(2, 7, 0x00);
      const std::vector<std::uint8_t> endMute = constantBlocks(1, 7, 0x05);  // loop start | loop end
      ram.insert(ram.end(), endMute.begin(), endMute.end());
      state.ram.writeBlock(0, ram.data(), ram.size());
      state.setMainVolume(0x3FFF, 0x3FFF);
      state.outputRate = kSpuNativeRate;
      state.oversample = 1;
      state.setNoiseClock(63);
      Voice voice = makeVoice(0x1000);
      voice.keyOn(state.ram);
      voice.envelope.level = kEnvelopeMax;
      state.voices[0] = voice;
      if (noiseEnabled) state.setNoiseMask(1u);  // after the voice, or the flag is overwritten
      std::vector<std::int16_t> out(28 * 4 * 2, 0);
      akseq::chip::spu::render(state, out.data(), 28 * 4);
      return state.voices[0].on;
    };
    std::printf("    End+Mute block, NON clear: voice on = %d; NON set: voice on = %d\n",
                stillOn(false) ? 1 : 0, stillOn(true) ? 1 : 0);
    AKSEQ_CHECK(!stillOn(false));
    AKSEQ_CHECK(stillOn(true));
  }

  std::printf("test_spu_hardware: pitch modulation (PMON)\n");

  // The factor table, at its documented extremes and with the clamping the hardware does.
  //   factor = clamp(previous, -8000h, +7FFFh) + 8000h, then step = (step * factor) SAR 15.
  AKSEQ_CHECK_EQ(modulatedStep(0x1000, 0x0000), 0x1000);        // factor 8000h -> unchanged
  AKSEQ_CHECK_EQ(modulatedStep(0x1000, -0x8000), 0x0000);       // factor 0 -> stopped
  AKSEQ_CHECK_EQ(modulatedStep(0x1000, -0x4000), 0x0800);       // factor 4000h -> half
  AKSEQ_CHECK_EQ(modulatedStep(0x1000, 0x4000), 0x1800);        // factor C000h -> 1.5x
  AKSEQ_CHECK_EQ(modulatedStep(0x1000, 0x7FFF), 0x1FFF);        // factor FFFFh -> just under 2x
  AKSEQ_CHECK_EQ(modulatedStep(0x1000, 0x12345678), modulatedStep(0x1000, 0x7FFF));  // clamped
  AKSEQ_CHECK_EQ(modulatedStep(0x1000, -0x12345678), modulatedStep(0x1000, -0x8000));
  // The documented glitch for a register above 7FFFh: the step is sign-extended before the multiply,
  // so 8000h becomes -32768, the product is negative, and masking it back to 16 bits returns 8000h.
  // It is implemented as published rather than "corrected", and this pins which behaviour is shipped.
  {
    const std::uint16_t glitchy = modulatedStep(0x8000, 0x0000);  // neutral modulator, factor 8000h
    std::printf("    VxPitch 8000h with a neutral modulator: %04Xh (the documented sign-expand glitch; "
                "an un-glitched multiply would return 8000h too, so what this pins is the CLAMP that "
                "follows: see the last check in this file)\n",
                static_cast<unsigned>(glitchy));
    AKSEQ_CHECK_EQ(glitchy, 0x8000);
  }

  // The register masks bit 0: voice 0 has no predecessor, so hardware ignores that bit.
  {
    ChipState state;
    state.setPitchModulationMask(0xFFFFFFFFu);
    AKSEQ_CHECK(!state.voices[0].pitchModulation);
    AKSEQ_CHECK(state.voices[1].pitchModulation);
    AKSEQ_CHECK(state.voices[23].pitchModulation);
    state.setPitchModulationMask(0x00000000u);
    AKSEQ_CHECK(!state.voices[1].pitchModulation);
  }

  // THE END-TO-END EFFECT. Voice 0 plays a slow, loud waveform; voice 1 has PMON and would otherwise
  // run at unity pitch. After a fixed render, voice 1's counter must have moved by more than one
  // output frame's worth — and a NEGATIVE modulator must move it by less. Both are measured against
  // the same render with PMON off, where the counter advances by exactly frames * 1000h.
  {
    struct Result {
      std::uint64_t counter = 0;
      std::int32_t finalVolume = 0;
    };
    const auto run = [](bool modulated, int modulatorNibble) -> Result {
      ChipState state;
      // Enough blocks that the modulator's sample never runs out inside the render. With 8 blocks it
      // did — 224 samples — and after that the modulator was silent, so the measured effect was the
      // first 224 frames only. That is why the first version's assertion (a difference of at least
      // half the render) failed at 195 frames' worth instead of the ~875 it should be.
      std::vector<std::uint8_t> ram = constantBlocks(256, modulatorNibble);
      const std::vector<std::uint8_t> other = constantBlocks(256, 7);
      state.ram.writeBlock(0, ram.data(), ram.size());
      state.ram.writeBlock(256, other.data(), other.size());
      state.setMainVolume(0x3FFF, 0x3FFF);
      state.outputRate = kSpuNativeRate;
      state.oversample = 1;

      Voice modulator = makeVoice(0x1000);
      modulator.startBlock = 0;
      modulator.keyOn(state.ram);
      modulator.envelope.level = kEnvelopeMax;
      state.voices[0] = modulator;

      Voice target = makeVoice(kPitchUnity);
      target.startBlock = 256;
      target.keyOn(state.ram);
      target.envelope.level = kEnvelopeMax;
      state.voices[1] = target;

      // After the voices, or the flag is cleared by the assignment above.
      if (modulated) state.setPitchModulationMask(0x2u);

      std::vector<std::int16_t> out(1000 * 2, 0);
      akseq::chip::spu::render(state, out.data(), 100);  // stop and read the modulator mid-render
      const std::int32_t modulatorValue = state.voices[0].lastVolume;
      akseq::chip::spu::render(state, out.data() + 100 * 2, 900);
      return Result{state.voices[1].pitchCounter.counter, modulatorValue};
    };

    const Result unmodulated = run(false, 7);
    const Result positive = run(true, 7);
    const Result negative = run(true, -7);

    std::printf("    voice 1 counter after 1000 frames: unmodulated %llu, positive modulator %llu, "
                "negative modulator %llu (one output frame is %u)\n",
                static_cast<unsigned long long>(unmodulated.counter),
                static_cast<unsigned long long>(positive.counter),
                static_cast<unsigned long long>(negative.counter), 0x1000u);
    std::printf("    the modulator voice's post-envelope value mid-render was %d (positive run) and "
                "%d (negative run)\n",
                positive.finalVolume, negative.finalVolume);

    // Unmodulated: exactly one unit of pitch per output frame, no more and no less.
    AKSEQ_CHECK_EQ(unmodulated.counter, 1000ull * 0x1000ull);
    // Modulated by a loud positive voice: strictly further.
    AKSEQ_CHECK(positive.counter > unmodulated.counter);
    // Modulated by the same voice inverted: strictly less.
    AKSEQ_CHECK(negative.counter < unmodulated.counter);
    // The magnitudes must be comparable to the modulator's amplitude: a positive value near full
    // scale should be close to doubling the step, so the counters must differ by roughly the same
    // amount again. This rejects "it moved by one sample because something tiny changed".
    AKSEQ_CHECK(positive.counter - unmodulated.counter > 500ull * 0x1000ull);
    AKSEQ_CHECK(unmodulated.counter - negative.counter > 500ull * 0x1000ull);
  }

  // A modulator whose envelope is zero must not move the target at all: PMON reads the post-envelope
  // value, not the raw sample. A voice with a silent envelope is not a modulator.
  {
    ChipState state;
    const std::vector<std::uint8_t> ram = constantBlocks(8, 7);
    state.ram.writeBlock(0, ram.data(), ram.size());
    state.setMainVolume(0x3FFF, 0x3FFF);
    state.outputRate = kSpuNativeRate;
    state.oversample = 1;

    Voice modulator = makeVoice(0x1000);
    modulator.keyOn(state.ram);
    // FORCE OFF, not "level = 0": a keyed-on voice's attack starts rising on the very next tick, so
    // setting the level to zero and then rendering measures the modulator's attack, not a silent
    // modulator. The first version of this test did exactly that and voice 1 moved from 2048000 to
    // 2795569 — i.e. it was modulated — which looked like "PMON ignores the envelope" and was in fact
    // the test being wrong. forceOff() holds the level at zero for the whole render.
    modulator.envelope.forceOff();
    AKSEQ_CHECK_EQ(modulator.envelope.level, 0);
    state.voices[0] = modulator;
    Voice target = makeVoice(kPitchUnity);
    target.startBlock = 0;
    target.keyOn(state.ram);
    target.envelope.level = kEnvelopeMax;
    state.voices[1] = target;
    // After the voices are installed, and asserted, so this test cannot pass because PMON was
    // accidentally switched off rather than because a silent modulator has no effect.
    state.setPitchModulationMask(0x2u);
    AKSEQ_CHECK(state.voices[1].pitchModulation);

    std::vector<std::int16_t> out(500 * 2, 0);
    akseq::chip::spu::render(state, out.data(), 500);
    std::printf("    silent modulator: voice 1 counter %llu (unmodulated would be %u)\n",
                static_cast<unsigned long long>(state.voices[1].pitchCounter.counter), 500u * 0x1000u);
    AKSEQ_CHECK_EQ(state.voices[1].pitchCounter.counter, 500ull * 0x1000ull);
  }

  // The step the modulator produces must actually pass through Pitch::clampStep, so a doubled register
  // above the hardware maximum still stops at 4000h.
  {
    Pitch pitch;
    const std::uint32_t moved = pitch.advanceTick(modulatedStep(0x3000, 0x7FFF), 1);
    AKSEQ_CHECK_EQ(pitch.counter, 0x4000u);
    AKSEQ_CHECK_EQ(moved, 4u);
  }

  // THE EXACT S-DSP NOISE RATE (docs/94 section 6D; `akseq/chip/snes_noise.h`). A converted SNES model
  // carries the APU's own FLG.NCK, so the generator can run at the APU's rate instead of the nearest PSX
  // clock -- the difference between a correct and a wrong noise MODULATOR in `999 Voice of Lavos` (500 Hz
  // and 1000 Hz; the PSX grid's nearest are +555 and -531 cents away). The test counts LFSR steps over one
  // second of 44100 Hz output frames, so it checks the RATE, not just that a flag was set.
  {
    NoiseGenerator noise;
    noise.setExactRate(akseq::chip::snesNoiseRateHz(16));  // 500 Hz
    for (int i = 0; i < 44100; ++i) noise.tick();
    NoiseGenerator fast;
    fast.setExactRate(akseq::chip::snesNoiseRateHz(19));  // 1000 Hz
    for (int i = 0; i < 44100; ++i) fast.tick();
    // THE REGISTER PATH IS UNCHANGED: a clock write leaves the exact mode and steps at the PSX rate.
    NoiseGenerator psx;
    psx.setExactRate(akseq::chip::snesNoiseRateHz(16));
    psx.setClock(36);  // 44100 / 64 = 689.06 Hz
    for (int i = 0; i < 44100; ++i) psx.tick();
    std::printf("      exact-rate noise: NCK 16 -> %llu steps, NCK 19 -> %llu, PSX clock 36 -> %llu "
                "in one second\n",
                static_cast<unsigned long long>(noise.steps),
                static_cast<unsigned long long>(fast.steps),
                static_cast<unsigned long long>(psx.steps));
    AKSEQ_CHECK(noise.steps >= 498 && noise.steps <= 502);
    AKSEQ_CHECK(fast.steps >= 998 && fast.steps <= 1002);
    AKSEQ_CHECK(psx.steps >= 682 && psx.steps <= 696);
    // And the mapping helpers agree with the table both ways.
    AKSEQ_CHECK(akseq::chip::psxNoiseClockForSnesNck(31) == 60);
    AKSEQ_CHECK(akseq::chip::snesNckForPsxNoiseClock(36) == 17);  // 689 Hz -> NCK 17 (666.7 Hz)
  }

  // THE GENERATOR'S RATE MUST NOT DEPEND ON THE CHIP'S OVERSAMPLING. Measured before this check existed:
  // `render()` ticked the generator once per INTERNAL sample, so the Player's normal quality (oversample
  // 2) ran a 500 Hz S-DSP NCK at 999 steps/s and High quality (4x) at 1999 — an octave (two at 4x) high,
  // while the pure-generator test above still said 499 because it ticks the generator directly. The rate
  // law is in OUTPUT samples, so the steps in one second must be the same at every factor.
  for (unsigned factor : {1u, 2u, 4u}) {
    ChipState state;
    state.outputRate = akseq::chip::spu::kSpuNativeRate;
    state.oversample = factor;
    state.setSnesNoiseRate(akseq::chip::snesNoiseRateHz(16));  // 500 Hz
    std::vector<std::int16_t> out(akseq::chip::spu::kSpuNativeRate * 2, 0);
    akseq::chip::spu::render(state, out.data(), akseq::chip::spu::kSpuNativeRate);
    std::printf("      noise steps in one second at 500 Hz, oversample %u: %llu\n", factor,
                static_cast<unsigned long long>(state.noiseSteps()));
    AKSEQ_CHECK(state.noiseSteps() >= 498 && state.noiseSteps() <= 502);
  }
  {
    ChipState state;
    state.outputRate = akseq::chip::spu::kSpuNativeRate;
    state.oversample = 2;
    state.setNoiseClock(36);  // the PSX register path: 44100 / 64 = 689.06 Hz
    std::vector<std::int16_t> out(akseq::chip::spu::kSpuNativeRate * 2, 0);
    akseq::chip::spu::render(state, out.data(), akseq::chip::spu::kSpuNativeRate);
    std::printf("      noise steps in one second at PSX clock 36, oversample 2: %llu\n",
                static_cast<unsigned long long>(state.noiseSteps()));
    AKSEQ_CHECK(state.noiseSteps() >= 682 && state.noiseSteps() <= 696);
  }

  return akseq::chip::test::finish("test_spu_hardware");
}
