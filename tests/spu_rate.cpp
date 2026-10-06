// Akao Sequencer — the output rate, the chip's own clock, and oversampling.
//
// Four claims are measured here, and each one is written so that it FAILS if the thing it describes is
// broken:
//
//   1. THE ENVELOPE IS CLOCKED BY THE CHIP, NOT BY THE OUTPUT. An ADSR register encodes a wall-clock
//      time, so an envelope must take the same number of SECONDS at 48000 as at 44100 — which means
//      8.84% more frames. The test measures the frame at which a slow attack first reaches its ceiling
//      at both rates and compares the ratio. Ticking the envelope once per output frame — the obvious
//      way to move to 48000, and what the code did before — fails it.
//
//   2. THE NATIVE CLOCK IS EXACT. 48000 output frames at 48000 Hz must complete exactly 44100 native
//      ticks, with no drift over a ten-minute render, and identically whether the render is one call
//      or thousands. A carried-remainder integer counter is compared against the float version, whose
//      drift is printed.
//
//   3. OVERSAMPLING DOES NOT CHANGE WHAT THE VOICE READS. `oversample` internal ticks must consume
//      exactly the same source samples as one output tick, for every oversampling factor, so the
//      pitch, the loops and the block boundaries are where they were. Without the carried remainder
//      this is false and the whole song drifts flat.
//
//   4. THE DECIMATION FILTER REMOVES FOLD-BACK, AND WHAT IT COSTS. A 30 kHz tone at the internal
//      96 kHz rate aliases to 18 kHz when decimated by two; the filter's job is to stop that. The
//      alias level with the filter and with plain sample-dropping is measured in dB, and the whole
//      chip's cost at 1x/2x/4x is timed against real time.

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "akseq/chip/spu_voice.h"
#include "test_harness.h"

using akseq::chip::spu::ChipState;
using akseq::chip::spu::Decimator;
using akseq::chip::spu::kDefaultOutputRate;
using akseq::chip::spu::kDefaultOversample;
using akseq::chip::spu::kDecimScale;
using akseq::chip::spu::kDecimTaps2x;
using akseq::chip::spu::kDecimTaps4x;
using akseq::chip::spu::kPitchUnity;
using akseq::chip::spu::kSamplesPerBlock;
using akseq::chip::spu::kSpuNativeRate;
using akseq::chip::spu::NativeClock;
using akseq::chip::spu::normalizeOversample;
using akseq::chip::spu::Pitch;
using akseq::chip::spu::Voice;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<std::uint8_t> encodeConstantBlocks(std::size_t blocks, int nibble) {
  std::vector<std::uint8_t> ram;
  for (std::size_t b = 0; b < blocks; ++b) {
    std::array<std::uint8_t, 16> block{};
    block[0] = 0x00;
    block[1] = 0x00;
    for (std::size_t i = 0; i < 14; ++i) {
      const auto packed = static_cast<std::uint8_t>((nibble & 0x0F) | ((nibble & 0x0F) << 4));
      block[2 + i] = packed;
    }
    ram.insert(ram.end(), block.begin(), block.end());
  }
  return ram;
}

std::vector<std::uint8_t> encodeBroadbandBlocks(std::size_t blocks) {
  std::vector<std::uint8_t> ram;
  std::uint32_t state = 0x2468ACEu;
  for (std::size_t b = 0; b < blocks; ++b) {
    std::array<std::uint8_t, 16> block{};
    block[0] = 0x00;
    block[1] = 0x00;
    for (std::size_t i = 0; i < 14; ++i) {
      state = state * 1664525u + 1013904223u;
      const auto low = static_cast<std::uint8_t>((state >> 16) & 0x0F);
      const auto high = static_cast<std::uint8_t>((state >> 20) & 0x0F);
      block[2 + i] = static_cast<std::uint8_t>(low | (high << 4));
    }
    ram.insert(ram.end(), block.begin(), block.end());
  }
  return ram;
}

// A chip with several voices at assorted pitches, used for the cost measurement. All synthetic.
ChipState makeBusyState(unsigned oversample) {
  ChipState state;
  const std::vector<std::uint8_t> ram = encodeBroadbandBlocks(16384);
  state.ram.writeBlock(0, ram.data(), ram.size());
  for (std::size_t i = 0; i < 16; ++i) {
    Voice& voice = state.voices[i];
    voice.pitch = static_cast<std::uint16_t>(0x0400u + i * 0x0173u);
    voice.configure(akseq::chip::spu::EnvelopeRegister::fromRegister(0x00000F3Fu));
    voice.setVolume(0x1FFF, 0x1FFF);
    voice.keyOn(state.ram);
    // Decode the first block, so a mixFrame() taken BEFORE any render sees a real sample rather than
    // an undecoded zero block. Without this the render-vs-mixFrame check at the end of this file
    // passes on (0, 0) == (0, 0) and proves nothing — which is how it was found.
    voice.advancePitch(state.ram);
    // Pin the envelope at its ceiling so the cost and the spectra below are of a steady signal rather
    // than of 16 simultaneous attacks.
    voice.envelope.level = akseq::chip::spu::kEnvelopeMax;
  }
  state.setMainVolume(0x3FFF, 0x3FFF);
  state.oversample = oversample;
  return state;
}

double goertzelPower(const std::vector<double>& x, double freqHz, double sampleRate) {
  const double w = 2.0 * kPi * freqHz / sampleRate;
  const double coeff = 2.0 * std::cos(w);
  double s1 = 0.0;
  double s2 = 0.0;
  for (double value : x) {
    const double s0 = value + coeff * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  return s1 * s1 + s2 * s2 - coeff * s1 * s2;
}

double bandPower(const std::vector<double>& x, double fromHz, double toHz, double sampleRate) {
  double total = 0.0;
  for (double f = fromHz; f <= toHz; f += 100.0) total += goertzelPower(x, f, sampleRate);
  return total;
}

// The magnitude response of one of the decimator's integer coefficient sets, at `fNorm` cycles per
// internal sample. Computed here in double from the SAME integer taps the chip uses, so it measures
// the shipped filter rather than a design formula.
double decimatorGain(const std::int32_t* taps, unsigned count, double fNorm) {
  const double center = (static_cast<double>(count) - 1.0) / 2.0;
  double re = 0.0;
  double im = 0.0;
  for (unsigned k = 0; k < count; ++k) {
    const double phase = 2.0 * kPi * fNorm * (static_cast<double>(k) - center);
    re += static_cast<double>(taps[k]) * std::cos(phase);
    im += static_cast<double>(taps[k]) * std::sin(phase);
  }
  return std::hypot(re, im) / static_cast<double>(kDecimScale);
}

}  // namespace

int main() {
  std::printf("test_spu_rate: configured defaults\n");

  // The requested defaults. 48000 is the output rate and oversampling is ON, and both are stated here
  // so that a silent change to either is a failing test rather than a surprise.
  AKSEQ_CHECK_EQ(kSpuNativeRate, 44100);
  AKSEQ_CHECK_EQ(kDefaultOutputRate, 48000);
  AKSEQ_CHECK_EQ(kDefaultOversample, 2);
  {
    ChipState defaults;
    AKSEQ_CHECK_EQ(defaults.outputRate, 48000);
    AKSEQ_CHECK_EQ(defaults.oversample, 2);
  }
  AKSEQ_CHECK_EQ(normalizeOversample(0), 1);
  AKSEQ_CHECK_EQ(normalizeOversample(1), 1);
  AKSEQ_CHECK_EQ(normalizeOversample(2), 2);
  AKSEQ_CHECK_EQ(normalizeOversample(3), 2);  // no 3x filter set; 2 rather than an unfiltered 3x
  AKSEQ_CHECK_EQ(normalizeOversample(4), 4);
  AKSEQ_CHECK_EQ(normalizeOversample(9), 4);

  std::printf("test_spu_rate: the native clock is exact\n");

  {
    // One second of output at each rate must be one second of the chip's clock.
    NativeClock clock;
    AKSEQ_CHECK_EQ(clock.advance(44100, 44100), 44100);
    clock.reset();
    AKSEQ_CHECK_EQ(clock.advance(48000, 48000), 44100);
    clock.reset();
    AKSEQ_CHECK_EQ(clock.advance(96000, 96000), 44100);
    clock.reset();
    AKSEQ_CHECK_EQ(clock.advance(192000, 192000), 44100);

    // Ten minutes at 48000, and the same ten minutes chopped into awkward chunks. Drift would show up
    // as a difference between the two totals.
    clock.reset();
    const unsigned oneShot = clock.advance(48000u * 600u, 48000);
    clock.reset();
    unsigned chunked = 0;
    const unsigned chunks[] = {1, 7, 13, 100, 977, 1234};
    unsigned remaining = 48000u * 600u;
    std::size_t which = 0;
    while (remaining > 0) {
      const unsigned take = chunks[which % 6] < remaining ? chunks[which % 6] : remaining;
      chunked += clock.advance(take, 48000);
      remaining -= take;
      ++which;
    }
    std::printf("    ten minutes at 48000 Hz: %u native ticks one-shot, %u chunked; exact is %u\n",
                oneShot, chunked, 44100u * 600u);
    AKSEQ_CHECK_EQ(oneShot, 44100u * 600u);
    AKSEQ_CHECK_EQ(chunked, oneShot);

    // The float version of the same counter, for comparison. This is the number that justifies the
    // carried remainder in integers: it is printed rather than asserted, because whether it drifts is
    // a property of the platform's float, not of this code.
    float floatAccumulator = 0.0f;
    unsigned floatTicks = 0;
    for (unsigned i = 0; i < 48000u * 600u; ++i) {
      floatAccumulator += 44100.0f;
      while (floatAccumulator >= 48000.0f) {
        floatAccumulator -= 48000.0f;
        ++floatTicks;
      }
    }
    std::printf("    the same counter in float32: %u ticks (exact would be %u, difference %d)\n",
                floatTicks, 44100u * 600u, static_cast<int>(floatTicks) - 44100 * 600);
  }

  std::printf("test_spu_rate: oversampling does not move the voice\n");

  {
    // For every oversampling factor, `oversample` internal ticks must land the counter exactly where
    // one `advance()` lands it — including the fractional part, which is what the interpolation index
    // is read from.
    const unsigned factors[] = {1, 2, 3, 4, 8};
    const std::uint16_t steps[] = {0x0001, 0x0100, 0x0800, 0x0FFF, 0x1000, 0x2000, 0x3FFF, 0x4000, 0xFFFF};
    int mismatches = 0;
    for (std::uint16_t step : steps) {
      for (unsigned factor : factors) {
        Pitch reference;
        Pitch oversampled;
        for (int frame = 0; frame < 5000; ++frame) {
          (void)reference.advance(step);
          for (unsigned sub = 0; sub < factor; ++sub) (void)oversampled.advanceTick(step, factor);
        }
        if (reference.counter != oversampled.counter) ++mismatches;
      }
    }
    std::printf("    45 step/factor combinations x 5000 output frames: %d counters disagree\n", mismatches);
    AKSEQ_CHECK_EQ(mismatches, 0);

    // A second of output at unity pitch consumes exactly `outputRate` source samples, whatever the
    // oversampling factor and whatever the output rate. This is the property that keeps every note in
    // tune when the rate moves from 44100 to 48000.
    for (unsigned rate : {44100u, 48000u}) {
      for (unsigned factor : factors) {
        Pitch pitch;
        std::uint32_t consumed = 0;
        for (unsigned frame = 0; frame < rate; ++frame) {
          for (unsigned sub = 0; sub < factor; ++sub) consumed += pitch.advanceTick(kPitchUnity, factor);
        }
        if (consumed != rate) {
          std::printf("    rate %u factor %u consumed %u samples, expected %u\n", rate, factor, consumed, rate);
        }
        AKSEQ_CHECK_EQ(consumed, rate);
      }
    }
  }

  // The register's nominal frequency: 1000h is 44100 Hz at the chip's clock, and the helper reports
  // the same ratio at any output rate. The register itself stays a RATIO (spu_rate.h).
  AKSEQ_CHECK_EQ(Pitch::hertz(0x1000), 44100);
  AKSEQ_CHECK_EQ(Pitch::hertz(0x0800), 22050);
  AKSEQ_CHECK_EQ(Pitch::hertzAt(0x1000, 48000), 48000);

  std::printf("test_spu_rate: the decimation filters\n");

  {
    // Both coefficient sets are symmetric (linear phase), and each sums to exactly 1<<20 so the pass
    // band has unity gain with no accumulated rounding.
    auto checkTapSet = [](const char* name, const std::int32_t* taps, unsigned count, double cutoffNorm) {
      bool symmetric = true;
      std::int64_t sum = 0;
      for (unsigned k = 0; k < count; ++k) {
        if (taps[k] != taps[count - 1 - k]) symmetric = false;
        sum += taps[k];
      }
      const double dc = decimatorGain(taps, count, 0.0);
      const double atCutoff = decimatorGain(taps, count, cutoffNorm);
      const double stopband = decimatorGain(taps, count, 2.0 * cutoffNorm);
      const double stopbandDb = 20.0 * std::log10(stopband > 0.0 ? stopband : 1e-12);
      std::printf("    %s: %u taps, symmetric=%d, sum=%lld (2^20=%lld), gain DC %.6f, at cutoff %.4f, "
                  "at 2x cutoff %.3e (%.1f dB)\n",
                  name, count, symmetric ? 1 : 0, static_cast<long long>(sum),
                  static_cast<long long>(kDecimScale), dc, atCutoff, stopband, stopbandDb);
      AKSEQ_CHECK(symmetric);
      AKSEQ_CHECK_EQ(sum, kDecimScale);
      AKSEQ_CHECK(std::fabs(dc - 1.0) < 1e-6);
      AKSEQ_CHECK(std::fabs(atCutoff - 0.5) < 0.01);
      AKSEQ_CHECK(stopbandDb < -60.0);
    };
    checkTapSet("decimate by 2", kDecimTaps2x.data(), static_cast<unsigned>(kDecimTaps2x.size()), 0.25);
    checkTapSet("decimate by 4", kDecimTaps4x.data(), static_cast<unsigned>(kDecimTaps4x.size()), 0.125);
  }

  {
    // THE FOLD-BACK MEASUREMENT. A 30 kHz tone at the internal 96 kHz rate is above the 24 kHz output
    // Nyquist, so decimating by two folds it to 96000 - 2*30000 = 18000 Hz... measured as
    // |48000 - 30000| = 18000 Hz in the output. Plain sample-dropping keeps all of it; the filter must
    // knock it down by tens of dB. This is the whole reason oversampling needs a filter.
    constexpr double kInternalRate = 96000.0;
    constexpr double kOutputRate = 48000.0;
    constexpr double kToneHz = 30000.0;
    constexpr std::size_t kInternalFrames = 96000;  // one second
    const double aliasHz = kOutputRate - kToneHz;   // 18000

    std::vector<double> tone(kInternalFrames);
    for (std::size_t i = 0; i < kInternalFrames; ++i) {
      tone[i] = 20000.0 * std::sin(2.0 * kPi * kToneHz * static_cast<double>(i) / kInternalRate);
    }

    std::vector<double> dropped;
    for (std::size_t i = 0; i < kInternalFrames; i += 2) dropped.push_back(tone[i]);

    Decimator decimator;
    decimator.configure(2);
    std::vector<double> filtered;
    for (std::size_t i = 0; i < kInternalFrames; ++i) {
      if (decimator.push(static_cast<std::int32_t>(tone[i]), 0)) {
        filtered.push_back(static_cast<double>(decimator.left()));
      }
    }

    const double droppedAlias = goertzelPower(dropped, aliasHz, kOutputRate);
    const double filteredAlias = goertzelPower(filtered, aliasHz, kOutputRate);
    const double reductionDb = 10.0 * std::log10(droppedAlias / filteredAlias);
    std::printf("    30 kHz tone at 96 kHz, decimated to 48 kHz -> %.0f Hz alias:\n", aliasHz);
    std::printf("      drop every 2nd sample : %.3e\n", droppedAlias);
    std::printf("      through the filter    : %.3e  (%.1f dB lower)\n", filteredAlias, reductionDb);
    AKSEQ_CHECK_EQ(dropped.size(), kInternalFrames / 2);
    AKSEQ_CHECK_EQ(filtered.size(), kInternalFrames / 2);
    AKSEQ_CHECK(reductionDb > 40.0);

    // The filter must not damage the pass band either: a 5 kHz tone has to come through at full level.
    std::vector<double> passband(kInternalFrames);
    for (std::size_t i = 0; i < kInternalFrames; ++i) {
      passband[i] = 20000.0 * std::sin(2.0 * kPi * 5000.0 * static_cast<double>(i) / kInternalRate);
    }
    Decimator passFilter;
    passFilter.configure(2);
    std::vector<double> passOut;
    for (std::size_t i = 0; i < kInternalFrames; ++i) {
      if (passFilter.push(static_cast<std::int32_t>(passband[i]), 0)) {
        passOut.push_back(static_cast<double>(passFilter.left()));
      }
    }
    const double inPower = goertzelPower(passband, 5000.0, kInternalRate);
    const double outPower = goertzelPower(passOut, 5000.0, kOutputRate);
    // The internal and output Goertzel sums run over different lengths, so compare the amplitudes,
    // each normalised by its own length.
    const double inAmplitude = std::sqrt(inPower) / static_cast<double>(passband.size());
    const double outAmplitude = std::sqrt(outPower) / static_cast<double>(passOut.size());
    const double passbandDb = 20.0 * std::log10(outAmplitude / inAmplitude);
    std::printf("      5 kHz through the pass band: %.2f dB (samples are dropped, so 0 dB is the target)\n",
                passbandDb);
    AKSEQ_CHECK(std::fabs(passbandDb) < 1.0);
  }

  // At oversample 1 there is no filter at all: push is a pass-through, so the unchanged 44100 Hz path
  // stays bit-identical to what this project shipped.
  {
    Decimator bypass;
    bypass.configure(1);
    AKSEQ_CHECK_EQ(bypass.groupDelay(), 0);
    AKSEQ_CHECK(bypass.push(-1234, 4321));
    AKSEQ_CHECK_EQ(bypass.left(), -1234);
    AKSEQ_CHECK_EQ(bypass.right(), 4321);
    AKSEQ_CHECK(bypass.push(32768, -32769));  // still clamps to int16
    AKSEQ_CHECK_EQ(bypass.left(), 32767);
    AKSEQ_CHECK_EQ(bypass.right(), -32768);  }

  std::printf("test_spu_rate: the envelope runs on the chip's clock, not the output rate\n");

  {
    // A slow attack. Measure how many output frames it takes to reach the ceiling at 44100 and at
    // 48000. The register encodes a TIME, so 48000 must take 48000/44100 as many frames. If the
    // envelope were ticked once per output frame both would take the same number and every attack and
    // release in the application would be 8.84% short.
    // A slow attack: 0x00002F0F is attack shift 11 / step 3 / not exponential, which steps the level
    // by 3 per native tick, so reaching the 0x7FFF ceiling takes about 10923 ticks. A fast attack
    // would finish in a few dozen frames and the 48000/44100 ratio would be lost in the rounding of
    // two small integers — measured first, then widened deliberately.
    constexpr std::uint32_t kSlowAttack = 0x00002F0Fu;
    const auto framesToCeiling = [](unsigned outputRate, unsigned oversample) -> std::size_t {
      ChipState state;
      const std::vector<std::uint8_t> ram = encodeConstantBlocks(8, 7);
      state.ram.writeBlock(0, ram.data(), ram.size());
      state.setMainVolume(0x3FFF, 0x3FFF);
      state.outputRate = outputRate;
      state.oversample = oversample;
      Voice voice;
      voice.configure(akseq::chip::spu::EnvelopeRegister::fromRegister(kSlowAttack));
      voice.setVolume(0x3FFF, 0x3FFF);
      voice.keyOn(state.ram);
      state.voices[0] = voice;

      std::int16_t frame[2] = {0, 0};
      std::size_t frames = 0;
      while (state.voices[0].envelope.level < akseq::chip::spu::kEnvelopeMax && frames < 40000) {
        akseq::chip::spu::render(state, frame, 1);
        ++frames;
      }
      return frames;
    };

    const std::size_t at44100 = framesToCeiling(44100, 1);
    const std::size_t at48000 = framesToCeiling(48000, 1);
    const std::size_t at48000Oversampled = framesToCeiling(48000, 2);
    const double expected = static_cast<double>(at44100) * 48000.0 / 44100.0;
    std::printf("    attack to the ceiling: %zu frames at 44100, %zu at 48000 (expected %.1f), "
                "%zu at 48000 with oversample 2\n",
                at44100, at48000, expected, at48000Oversampled);
    AKSEQ_CHECK(at48000 > at44100);  // the envelope did NOT follow the output rate
    const double error = static_cast<double>(at48000) - expected;
    AKSEQ_CHECK(error > -2.5 && error < 2.5);
    AKSEQ_CHECK(at48000Oversampled == at48000);  // oversampling must not change envelope timing
  }

  std::printf("test_spu_rate: the end-to-end effect of oversampling, and its cost\n");

  {
    // The same busy state rendered at 1x, 2x and 4x. Reported: how much the output differs, where the
    // difference lives, and what it costs.
    constexpr std::size_t kFrames = 48000 * 4;  // four seconds of output
    std::vector<std::vector<double>> rendered(3);
    std::vector<double> milliseconds(3);
    const unsigned factors[3] = {1, 2, 4};

    for (std::size_t index = 0; index < 3; ++index) {
      ChipState state = makeBusyState(factors[index]);
      state.outputRate = 48000;
      std::vector<std::int16_t> out(kFrames * 2, 0);
      const auto start = std::chrono::steady_clock::now();
      akseq::chip::spu::render(state, out.data(), kFrames);
      const auto stop = std::chrono::steady_clock::now();
      milliseconds[index] = std::chrono::duration<double, std::milli>(stop - start).count();
      rendered[index].reserve(kFrames);
      for (std::size_t f = 0; f < kFrames; ++f) rendered[index].push_back(static_cast<double>(out[f * 2]));
    }

    const auto differenceRms = [](const std::vector<double>& a, const std::vector<double>& b,
                                  std::size_t offset) {
      // Skip the first 64 frames AND the filter's group delay. The 2x and 4x paths are delayed by
      // groupDelay()/oversample output frames — 15.5 at 2x, 15.75 at 4x — so comparing them index for
      // index measures the delay, not the filter: the number came out at 117% of the signal, which is
      // nonsense as a "how much did the filter change the audio" figure. The delay is not a whole
      // number of frames, so a sub-sample residual always remains; both the aligned and the raw figure
      // are printed so neither can be mistaken for the other.
      double sum = 0.0;
      std::size_t counted = 0;
      for (std::size_t i = 64; i + offset < a.size(); ++i) {
        const double d = a[i] - b[i + offset];
        sum += d * d;
        ++counted;
      }
      return std::sqrt(sum / static_cast<double>(counted));
    };
    const auto rmsOf = [](const std::vector<double>& a) {
      double sum = 0.0;
      for (std::size_t i = 64; i < a.size(); ++i) sum += a[i] * a[i];
      return std::sqrt(sum / static_cast<double>(a.size() - 64));
    };

    const double rms1 = rmsOf(rendered[0]);
    const double diff21Raw = differenceRms(rendered[0], rendered[1], 0);
    const double diff21 = differenceRms(rendered[0], rendered[1], 16);  // 15.5 frames of delay -> 16
    const double diff41 = differenceRms(rendered[0], rendered[2], 16);  // 15.75 frames -> 16
    const double diff41Raw = differenceRms(rendered[0], rendered[2], 0);
    const double high1 = bandPower(rendered[0], 20000.0, 23500.0, 48000.0);
    const double high2 = bandPower(rendered[1], 20000.0, 23500.0, 48000.0);
    const double high4 = bandPower(rendered[2], 20000.0, 23500.0, 48000.0);
    const double audible1 = bandPower(rendered[0], 100.0, 16000.0, 48000.0);
    const double audible2 = bandPower(rendered[1], 100.0, 16000.0, 48000.0);

    std::printf("    four seconds of a 16-voice bus, output 48000 Hz:\n");
    std::printf("      oversample 1: %.1f ms (%.1fx realtime)  RMS %.1f  energy 20-23.5 kHz %.3e\n",
                milliseconds[0], 4000.0 / milliseconds[0], rms1, high1);
    std::printf("      oversample 2: %.1f ms (%.1fx realtime)  RMS %.1f  energy 20-23.5 kHz %.3e\n",
                milliseconds[1], 4000.0 / milliseconds[1], rmsOf(rendered[1]), high2);
    std::printf("      oversample 4: %.1f ms (%.1fx realtime)  RMS %.1f  energy 20-23.5 kHz %.3e\n",
                milliseconds[2], 4000.0 / milliseconds[2], rmsOf(rendered[2]), high4);
    std::printf("      difference from 1x, UNALIGNED (the filter's delay dominates it): 2x RMS %.1f, "
                "4x RMS %.1f\n",
                diff21Raw, diff41Raw);
    std::printf("      difference from 1x, aligned by the integer part of the delay: 2x RMS %.1f "
                "(%.2f%% of signal), 4x RMS %.1f (%.2f%%)\n",
                diff21, 100.0 * diff21 / rms1, diff41, 100.0 * diff41 / rms1);
    std::printf("      20-23.5 kHz: 2x vs 4x %.3f dB (what the second step of oversampling buys); 4x vs 1x total %.2f dB\n", 10.0 * std::log10(high4 / high2), 10.0 * std::log10(high4 / high1));
    std::printf("      20-23.5 kHz change vs 1x: 2x %.2f dB, 4x %.2f dB; 0.1-16 kHz change: 2x %.2f dB\n",
                10.0 * std::log10(high2 / high1), 10.0 * std::log10(high4 / high1),
                10.0 * std::log10(audible2 / audible1));
    {
      Decimator two;
      two.configure(2);
      Decimator four;
      four.configure(4);
      std::printf("      filter group delay: %u internal samples (%u taps) at 2x = %.2f output frames, "
                  "%u internal samples (%u taps) at 4x = %.2f output frames\n",
                  two.groupDelay(), two.tapCount, static_cast<double>(two.groupDelay()) / 2.0,
                  four.groupDelay(), four.tapCount, static_cast<double>(four.groupDelay()) / 4.0);
    }

    // Falsifiable claims:
    //  * oversampling changes the output (a dead code path would give an identical stream);
    AKSEQ_CHECK(diff21 > 0.0);
    AKSEQ_CHECK(diff41 > 0.0);
    //  * it removes energy from the top of the band, which is where the fold-back lives;
    AKSEQ_CHECK(high2 < high1);
    AKSEQ_CHECK(high4 < high2);
    //  * and it leaves the audible band alone to within a fraction of a dB, so it is not simply a
    //    volume or tone change.
    AKSEQ_CHECK(std::fabs(10.0 * std::log10(audible2 / audible1)) < 0.5);
    //  * and the cost is bounded: 4x oversampling must still render four seconds faster than it plays.
    AKSEQ_CHECK(milliseconds[2] < 4000.0);
    std::printf("    (a realtime factor below 1.0 would mean the feature cannot be used live)\n");
  }

  // render() at oversample 1 must reproduce mixFrame() exactly: the mixing chain inside render is a
  // second copy of the one mixFrame uses, and this is what stops the two drifting apart.
  {
    ChipState state = makeBusyState(1);
    state.outputRate = 48000;
    const akseq::chip::spu::Frame expected = akseq::chip::spu::mixFrame(state);
    std::vector<std::int16_t> out(2, 0);
    akseq::chip::spu::render(state, out.data(), 1);
    std::printf("    render() vs mixFrame() at oversample 1: (%d, %d) vs (%d, %d)\n",
                static_cast<int>(out[0]), static_cast<int>(out[1]), static_cast<int>(expected.left),
                static_cast<int>(expected.right));
    // Non-zero as well as equal: (0, 0) == (0, 0) would prove nothing, and that is exactly how the
    // first version of this check passed while the fixture had never decoded a block.
    AKSEQ_CHECK(expected.left != 0);
    AKSEQ_CHECK_EQ(out[0], expected.left);
    AKSEQ_CHECK_EQ(out[1], expected.right);
  }

  // A REWIND. This is the player's loop wrap in miniature, and it is here rather than left to
  // tests/playback_window.cpp because the chip layer is where the state that breaks it lives.
  //
  // The first pass is rendered; then the caller does exactly what Player::resetToFrame does (restore
  // the voices to their initial state) and renders again. WITHOUT resetRenderState the second pass
  // still carries the decimation filter's delay line, so the replay is not bit-identical. WITH it, it
  // is. Both are measured, because the "without" figure is the evidence that the reset is needed
  // rather than decorative.
  {
    constexpr std::size_t kPassFrames = 20000;

    ChipState fresh = makeBusyState(2);
    fresh.outputRate = 48000;
    const std::array<Voice, akseq::chip::spu::kVoiceCount> initialVoices = fresh.voices;

    std::vector<std::int16_t> firstPass(kPassFrames * 2, 0);
    akseq::chip::spu::render(fresh, firstPass.data(), kPassFrames);

    // (a) WITHOUT the reset: restore the voices only, exactly as the player does.
    fresh.voices = initialVoices;
    std::vector<std::int16_t> withoutReset(kPassFrames * 2, 0);
    akseq::chip::spu::render(fresh, withoutReset.data(), kPassFrames);
    int differencesWithout = 0;
    for (std::size_t i = 0; i < firstPass.size(); ++i) {
      if (firstPass[i] != withoutReset[i]) ++differencesWithout;
    }

    // (b) WITH the reset.
    fresh.voices = initialVoices;
    fresh.resetRenderState();
    std::vector<std::int16_t> withReset(kPassFrames * 2, 0);
    akseq::chip::spu::render(fresh, withReset.data(), kPassFrames);
    int differencesWith = 0;
    for (std::size_t i = 0; i < firstPass.size(); ++i) {
      if (firstPass[i] != withReset[i]) ++differencesWith;
    }

    std::printf("    replay after restoring the voices: %d samples differ without resetRenderState, "
                "%d with it\n",
                differencesWithout, differencesWith);
    {
      std::size_t firstWithout = firstPass.size();
      std::size_t firstWith = firstPass.size();
      for (std::size_t i = 0; i < firstPass.size(); ++i) {
        if (firstWithout == firstPass.size() && firstPass[i] != withoutReset[i]) firstWithout = i;
        if (firstWith == firstPass.size() && firstPass[i] != withReset[i]) firstWith = i;
      }
      std::printf("    first difference at sample %zu (without) and %zu (with); that is output frame "
                  "%zu and %zu\n",
                  firstWithout, firstWith, firstWithout / 2, firstWith / 2);
      if (firstWith < firstPass.size()) {
        std::printf("      first: %d %d %d ... | without: %d %d %d | with: %d %d %d\n",
                    static_cast<int>(firstPass[firstWith]), static_cast<int>(firstPass[firstWith + 1]),
                    static_cast<int>(firstPass[firstWith + 2]),
                    static_cast<int>(withoutReset[firstWith]), static_cast<int>(withoutReset[firstWith + 1]),
                    static_cast<int>(withoutReset[firstWith + 2]), static_cast<int>(withReset[firstWith]),
                    static_cast<int>(withReset[firstWith + 1]), static_cast<int>(withReset[firstWith + 2]));
      }
    }
    // The failure is real and bounded: about the filter's own length in output samples (63 taps / 2).
    AKSEQ_CHECK(differencesWithout > 0);
    AKSEQ_CHECK(differencesWith == 0);

    // And the reset must not throw away a register: the noise clock and the masks survive it.
    fresh.setNoiseClock(48);
    fresh.setNoiseMask(0x0005u);
    fresh.resetRenderState();
    AKSEQ_CHECK_EQ(fresh.noise.clock, 48u);
    AKSEQ_CHECK(fresh.voices[0].noise);
    AKSEQ_CHECK(fresh.voices[2].noise);
    AKSEQ_CHECK(!fresh.voices[1].noise);
  }

  // Every requested frame is written, at every factor. A sentinel alone is not proof — 0x7A5A is a
  // legal sample value — so the number of surviving sentinels is compared against how many a render
  // into a ZERO-filled buffer produces at the same indices. Equal counts mean every sentinel survivor
  // is a coincidence, not a hole.
  for (unsigned factor : {1u, 2u, 4u}) {
    ChipState filled = makeBusyState(factor);
    filled.outputRate = 48000;
    std::vector<std::int16_t> out(1001 * 2, 0x7A5A);
    akseq::chip::spu::render(filled, out.data(), 1001);

    ChipState blank = makeBusyState(factor);
    blank.outputRate = 48000;
    std::vector<std::int16_t> reference(1001 * 2, 0);
    akseq::chip::spu::render(blank, reference.data(), 1001);

    int survivors = 0;
    int coincidences = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
      if (out[i] != 0x7A5A) continue;
      ++survivors;
      if (out[i] == reference[i]) ++coincidences;
    }
    std::printf("    oversample %u: %d sample(s) equal the sentinel, %d of them also produced by a "
                "zero-filled render\n",
                factor, survivors, coincidences);
    AKSEQ_CHECK_EQ(survivors, coincidences);
  }

  return akseq::chip::test::finish("test_spu_rate");
}
