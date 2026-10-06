// Akao Sequencer — the SPU's Gaussian interpolation table, and the measured effect of using it.
//
// Two separate jobs here, and the second one is the reason the file exists:
//
//   1. The table's own integrity. 512 values were transcribed from a published hex dump, and a single
//      mistyped digit is invisible in the audio. The published table has a property that makes a
//      typo detectable: for every interpolation index the four selected weights must sum to between
//      7F7Fh and 7F81h. All 256 of those sums are checked, along with the documented anchors.
//
//   2. What interpolation actually DOES, measured rather than asserted. A voice playing at a
//      non-integer pitch is rendered twice from the SAME trajectory — once with the zero-order hold
//      this project shipped before, and once with the Gaussian — and the two are compared by
//      difference RMS, by the largest sample-to-sample step, and by energy above 15 kHz. All three
//      numbers are printed, so a claim that it "sounds better" has to survive them.
//
// The zero-order-hold reference is built from Voice::rawSample(), which is the un-interpolated decoded
// sample and is still exposed for exactly this kind of comparison. Both renders use the same envelope
// and volume chain, so the only difference between them is the interpolator.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "akseq/chip/spu_voice.h"
#include "test_harness.h"

using akseq::chip::spu::applyVolume;
using akseq::chip::spu::ChipState;
using akseq::chip::spu::gaussInterpolate;
using akseq::chip::spu::gaussInterpolateSummed;
using akseq::chip::spu::gaussWeights;
using akseq::chip::spu::kBlockBytes;
using akseq::chip::spu::kEnvelopeMax;
using akseq::chip::spu::kGauss;
using akseq::chip::spu::kGaussTableSize;
using akseq::chip::spu::kSamplesPerBlock;
using akseq::chip::spu::Voice;

namespace {

constexpr double kPi = 3.14159265358979323846;

// A 4-bit ADPCM block stream that decodes to a chosen sample sequence. Shift 0 and filter 0 mean the
// decoded value is exactly `nibble << 12`, so a signed nibble -8..7 gives samples every 4096 apart.
// That is a coarse quantiser (about 25 dB SNR) and it is deliberately not hidden: the harmonics it
// creates are present in BOTH renders being compared, so they cannot produce the difference.
std::vector<std::uint8_t> encodeBlocks(const std::vector<int>& nibbles) {
  std::vector<std::uint8_t> ram;
  for (std::size_t start = 0; start < nibbles.size(); start += kSamplesPerBlock) {
    std::array<std::uint8_t, kBlockBytes> block{};
    block[0] = 0x00;  // shift 0, filter 0
    block[1] = 0x00;
    for (std::size_t i = 0; i < kSamplesPerBlock; ++i) {
      const std::size_t source = start + i;
      const int nibble = source < nibbles.size() ? nibbles[source] : 0;
      const auto packed = static_cast<std::uint8_t>(nibble & 0x0F);
      if (i % 2 == 0) {
        block[2 + i / 2] = static_cast<std::uint8_t>(block[2 + i / 2] | packed);
      } else {
        block[2 + i / 2] = static_cast<std::uint8_t>(block[2 + i / 2] | (packed << 4));
      }
    }
    ram.insert(ram.end(), block.begin(), block.end());
  }
  return ram;
}

// A deterministic broadband nibble stream. Broadband on purpose: with a tone, every statement about
// "high frequency energy" turns into a statement about that tone's harmonics instead.
std::vector<int> broadbandNibbles(std::size_t count) {
  std::vector<int> nibbles(count);
  std::uint32_t state = 0x1234567u;
  for (std::size_t i = 0; i < count; ++i) {
    state = state * 1664525u + 1013904223u;
    nibbles[i] = static_cast<int>((state >> 16) & 0x0F) - 8;  // -8..7
  }
  return nibbles;
}

// The single-frequency power of `x` at `freqHz`, i.e. a Goertzel bin. Only ratios are used, so the
// normalisation (which the Goertzel recurrence leaves out) cancels.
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

// Summed Goertzel power over a band, sampled at 250 Hz steps. A coarse step is enough because the
// band is 7 kHz wide and every frequency in it is being counted, not resolved.
double bandPower(const std::vector<double>& x, double fromHz, double toHz, double sampleRate) {
  double total = 0.0;
  for (double f = fromHz; f <= toHz; f += 250.0) total += goertzelPower(x, f, sampleRate);
  return total;
}

double rms(const std::vector<double>& x) {
  if (x.empty()) return 0.0;
  double sum = 0.0;
  for (double value : x) sum += value * value;
  return std::sqrt(sum / static_cast<double>(x.size()));
}

constexpr std::int32_t kUnity = 32766;  // VoiceVolume 3FFFh

// The documented chain with the envelope pinned at its ceiling and both volumes at unity, so the only
// thing that varies between the two renders below is what comes out of the interpolator.
std::int32_t chainOf(std::int32_t sample) {
  return applyVolume(applyVolume(applyVolume(sample, kEnvelopeMax), kUnity), kUnity);
}

}  // namespace

int main() {
  std::printf("test_spu_gauss: the table\n");

  AKSEQ_CHECK_EQ(kGaussTableSize, 512);
  AKSEQ_CHECK_EQ(kGauss.size(), 512);

  // The documented anchors. nocash publishes the table in hex and states these ends and boundaries:
  // the first two rows are all -1 (the table's small negative tail), and the four block boundaries.
  for (std::size_t i = 0; i < 16; ++i) AKSEQ_CHECK_EQ(kGauss[i], -1);
  AKSEQ_CHECK_EQ(kGauss[0x000], -1);
  AKSEQ_CHECK_EQ(kGauss[0x07F], 0x019C);
  AKSEQ_CHECK_EQ(kGauss[0x080], 0x01A8);
  AKSEQ_CHECK_EQ(kGauss[0x0FF], 0x12C7);
  AKSEQ_CHECK_EQ(kGauss[0x100], 0x1307);
  AKSEQ_CHECK_EQ(kGauss[0x17F], 0x3DEF);
  AKSEQ_CHECK_EQ(kGauss[0x180], 0x3E4C);
  AKSEQ_CHECK_EQ(kGauss[0x1FE], 0x59B2);
  AKSEQ_CHECK_EQ(kGauss[0x1FF], 0x59B3);

  // The two ramps are monotonically non-decreasing. A transposed digit almost always breaks this.
  bool risingLow = true;
  bool risingHigh = true;
  for (std::size_t i = 0; i + 1 < 0x100; ++i) {
    if (kGauss[i] > kGauss[i + 1]) risingLow = false;
    if (kGauss[0x100 + i] > kGauss[0x100 + i + 1]) risingHigh = false;
  }
  AKSEQ_CHECK(risingLow);
  AKSEQ_CHECK(risingHigh);

  // THE TYPO DETECTOR. nocash: "each four values (gauss[000h+i], gauss[0FFh-i], gauss[100h+i],
  // gauss[1FFh-i]) should sum up to 8000h, but in practice they do sum up to 7F7Fh..7F81h". A single
  // wrong digit anywhere in the table moves at least one of these 256 sums out of that window, so
  // this is what makes a transcription trustworthy rather than hopeful.
  int sumOutliers = 0;
  int lowestSum = 0x7FFF;
  int highestSum = 0;
  for (unsigned i = 0; i < 0x100; ++i) {
    const std::array<std::int32_t, 4> w = gaussWeights(i);
    const int sum = static_cast<int>(w[0] + w[1] + w[2] + w[3]);
    if (sum < 0x7F7F || sum > 0x7F81) ++sumOutliers;
    if (sum < lowestSum) lowestSum = sum;
    if (sum > highestSum) highestSum = sum;
  }
  std::printf("    256 four-weight sums: min %d (7F7Fh = %d), max %d (7F81h = %d), outliers %d\n",
              lowestSum, 0x7F7F, highestSum, 0x7F81, sumOutliers);
  AKSEQ_CHECK_EQ(sumOutliers, 0);

  // A constant input is reproduced a couple of LSB low, for two separate reasons, and the size of the
  // error is asserted because it is the honest measure of how faithful the arithmetic is:
  //   * the table's four weights sum to 7F7Fh..7F81h, not 8000h, so the DC gain is 0.998;
  //   * each of the four products is shifted on its own, so each one truncates up to 1 LSB.
  // Measured worst case for 1000 is 7 LSB, i.e. about -43 dB relative to full scale. Asserting 2 (the
  // first guess here) failed, which is how the four-term truncation was noticed at all.
  {
    int worstError = 0;
    for (unsigned i = 0; i < 0x100; ++i) {
      const std::int32_t out = gaussInterpolate(1000, 1000, 1000, 1000, i);
      const int error = static_cast<int>(out) - 1000;
      if (error < 0) {
        if (-error > worstError) worstError = -error;
      } else if (error > worstError) {
        worstError = error;
      }
    }
    std::printf("    constant 1000 through all 256 indices: worst error %d LSB\n", worstError);
    AKSEQ_CHECK(worstError <= 8);
  }

  // Two readings of the published formula, and the size of the disagreement. nocash shifts each of
  // the four products separately; DuckStation sums them and shifts once. The difference is a rounding
  // one and is bounded by a few LSB; it is measured here rather than left as a comment.
  {
    int worstDifference = 0;
    for (unsigned i = 0; i < 0x100; ++i) {
      for (int step = -30000; step <= 30000; step += 4999) {
        const std::int32_t a = -step;
        const std::int32_t b = step / 2;
        const std::int32_t c = step * 3 / 4;
        const std::int32_t d = step;
        const std::int32_t perTerm = gaussInterpolate(a, b, c, d, i);
        const std::int32_t summed = gaussInterpolateSummed(a, b, c, d, i);
        const int difference = static_cast<int>(perTerm - summed);
        const int magnitude = difference < 0 ? -difference : difference;
        if (magnitude > worstDifference) worstDifference = magnitude;
      }
    }
    std::printf("    per-term shift vs sum-then-shift: worst disagreement %d LSB over 3328 windows\n",
                worstDifference);
    AKSEQ_CHECK(worstDifference <= 8);
  }

  // The interpolation index is Counter.Bit4..11 — eight bits, not nine. Bit 3 is below the table's
  // resolution; nocash's prose says "Bit3..11" and its own formula says "bit4-11", and the formula is
  // the one that fits a 512-entry table with the four lookups 0FFh-i, 1FFh-i, 100h+i, i.
  {
    akseq::chip::spu::Pitch pitch;
    pitch.counter = 0x00000000u;
    AKSEQ_CHECK_EQ(pitch.interpolationIndex(), 0);
    pitch.counter = 0x0000000Fu;  // bit 3 set, bits 4..11 clear
    AKSEQ_CHECK_EQ(pitch.interpolationIndex(), 0);
    pitch.counter = 0x00000010u;  // bit 4
    AKSEQ_CHECK_EQ(pitch.interpolationIndex(), 1);
    pitch.counter = 0x00000FF0u;  // bits 4..11 all set
    AKSEQ_CHECK_EQ(pitch.interpolationIndex(), 0xFF);
    pitch.counter = 0x00001000u;  // bit 12 is the sample index, NOT part of the interpolation index
    AKSEQ_CHECK_EQ(pitch.interpolationIndex(), 0);
  }

  std::printf("test_spu_gauss: what interpolation does to a signal\n");

  // THE A/B. One voice, one trajectory, two output streams: the zero-order hold this project shipped
  // before (`rawSample()`) and the Gaussian (`interpolated()`).
  //
  // Pitch 0C00h is 3/4 of a sample per output frame, so the voice never lands on a whole sample after
  // the first step: the fractional position sweeps the whole table and the zero-order hold's error is
  // at its worst. This is the case the interpolation exists for.
  {
    constexpr std::size_t kFrames = 44100 / 2;
    constexpr std::uint16_t kPitch = 0x0C00;

    const std::vector<int> nibbles = broadbandNibbles((kFrames * kPitch / 4096) + 2 * kSamplesPerBlock);
    const std::vector<std::uint8_t> ram = encodeBlocks(nibbles);

    ChipState state;
    state.ram.writeBlock(0, ram.data(), ram.size());
    Voice voice;
    voice.pitch = kPitch;
    voice.startBlock = 0;
    voice.configure(akseq::chip::spu::EnvelopeRegister::fromRegister(0x00000F3Fu));
    voice.setVolume(0x3FFF, 0x3FFF);
    voice.keyOn(state.ram);
    voice.envelope.level = kEnvelopeMax;  // pin the envelope: this measures the interpolator only

    std::vector<double> zeroOrder;
    std::vector<double> gaussian;
    std::vector<double> difference;
    zeroOrder.reserve(kFrames);
    gaussian.reserve(kFrames);
    difference.reserve(kFrames);

    std::int32_t worstStepZeroOrder = 0;
    std::int32_t worstStepGaussian = 0;
    std::int32_t previousZeroOrder = 0;
    std::int32_t previousGaussian = 0;

    for (std::size_t frame = 0; frame < kFrames; ++frame) {
      const std::int32_t a = chainOf(voice.rawSample());
      const std::int32_t b = chainOf(voice.interpolated());
      zeroOrder.push_back(static_cast<double>(a));
      gaussian.push_back(static_cast<double>(b));
      difference.push_back(static_cast<double>(a - b));
      if (frame > 0) {
        // The largest jump between neighbouring output samples. A zero-order hold changes value by a
        // whole sample step in one frame; an interpolator spreads that over the frames in between.
        const std::int32_t stepA = a > previousZeroOrder ? a - previousZeroOrder : previousZeroOrder - a;
        const std::int32_t stepB = b > previousGaussian ? b - previousGaussian : previousGaussian - b;
        if (stepA > worstStepZeroOrder) worstStepZeroOrder = stepA;
        if (stepB > worstStepGaussian) worstStepGaussian = stepB;
      }
      previousZeroOrder = a;
      previousGaussian = b;
      voice.advancePitch(state.ram);
    }

    const double rmsZeroOrder = rms(zeroOrder);
    const double rmsGaussian = rms(gaussian);
    const double rmsDifference = rms(difference);
    const double highZeroOrder = bandPower(zeroOrder, 15000.0, 22000.0, 44100.0);
    const double highGaussian = bandPower(gaussian, 15000.0, 22000.0, 44100.0);
    const double totalZeroOrder = bandPower(zeroOrder, 100.0, 22000.0, 44100.0);
    const double totalGaussian = bandPower(gaussian, 100.0, 22000.0, 44100.0);

    const double lowZeroOrder = bandPower(zeroOrder, 100.0, 4000.0, 44100.0);
    const double lowGaussian = bandPower(gaussian, 100.0, 4000.0, 44100.0);
    const double highDb = 10.0 * std::log10(highGaussian / highZeroOrder);
    const double lowDb = 10.0 * std::log10(lowGaussian / lowZeroOrder);

    std::printf("    pitch 0C00h (3/4 sample per frame), %zu frames, broadband ADPCM source:\n", kFrames);
    std::printf("      RMS zero-order hold : %.1f\n", rmsZeroOrder);
    std::printf("      RMS gaussian        : %.1f\n", rmsGaussian);
    std::printf("      RMS of the difference: %.1f  (%.1f%% of the zero-order RMS)\n", rmsDifference,
                100.0 * rmsDifference / rmsZeroOrder);
    std::printf("      largest step between neighbouring samples: zero-order %d, gaussian %d (%.1f%% of it)\n",
                worstStepZeroOrder, worstStepGaussian,
                100.0 * worstStepGaussian / static_cast<double>(worstStepZeroOrder));
    std::printf("      energy 15-22 kHz: zero-order %.3e, gaussian %.3e (%.2f dB change)\n", highZeroOrder,
                highGaussian, highDb);
    std::printf("      energy 0.1-4 kHz: zero-order %.3e, gaussian %.3e (%.2f dB change)\n", lowZeroOrder,
                lowGaussian, lowDb);
    std::printf("      15-22 kHz share of 0.1-22 kHz: zero-order %.4f%%, gaussian %.4f%%\n",
                100.0 * highZeroOrder / totalZeroOrder, 100.0 * highGaussian / totalGaussian);

    // The tests, all falsifiable against the numbers above:
    //  * the two streams must actually differ (a dead interpolator would make this zero);
    AKSEQ_CHECK(rmsDifference > 0.01 * rmsZeroOrder);
    //  * and the Gaussian must be the SMOOTHER of the two: its biggest sample-to-sample step must be
    //    materially smaller. Measured 54.7% of the zero-order step; the threshold is 80% so the check
    //    has teeth without being a restatement of the measurement.
    AKSEQ_CHECK(worstStepGaussian < worstStepZeroOrder);
    AKSEQ_CHECK(worstStepGaussian < worstStepZeroOrder * 4 / 5);
    //  * it must remove high-frequency energy rather than add it.
    AKSEQ_CHECK(highGaussian < highZeroOrder);
    AKSEQ_CHECK(highDb < -10.0);
    //  * and it must NOT be a volume or tone change: the audio band up to 4 kHz has to come through
    //    within a fraction of a dB. The overall RMS drops by 28% on THIS source — a white-noise
    //    stream, whose energy is mostly at high frequency — which is exactly why overall RMS is the
    //    wrong yardstick and band energy is the right one. Asserting the RMS ratio (the first version
    //    of this check) failed at 0.719.
    AKSEQ_CHECK(std::fabs(lowDb) < 1.5);
  }

  // The render path really uses the interpolator: render one frame at oversample 1 and compare it
  // with the interpolated chain computed here. If render() went back to rawSample() this fails.
  {
    ChipState state;
    const std::vector<int> nibbles = broadbandNibbles(4 * kSamplesPerBlock);
    const std::vector<std::uint8_t> ram = encodeBlocks(nibbles);
    state.ram.writeBlock(0, ram.data(), ram.size());
    state.setMainVolume(0x3FFF, 0x3FFF);
    state.oversample = 1;
    state.outputRate = akseq::chip::spu::kSpuNativeRate;

    Voice voice;
    voice.pitch = 0x1000;
    voice.configure(akseq::chip::spu::EnvelopeRegister::fromRegister(0x00000F3Fu));
    voice.setVolume(0x3FFF, 0x3FFF);
    voice.keyOn(state.ram);
    voice.advancePitch(state.ram);
    voice.envelope.level = kEnvelopeMax;
    state.voices[0] = voice;

    std::vector<std::int16_t> out(2, 0);
    akseq::chip::spu::render(state, out.data(), 1);
    const std::int32_t expected = chainOf(voice.interpolated());
    const std::int32_t zeroOrder = chainOf(voice.rawSample());
    std::printf("    render() frame 0 = %d; interpolated chain = %d; zero-order chain = %d\n",
                static_cast<int>(out[0]), static_cast<int>(expected), static_cast<int>(zeroOrder));
    AKSEQ_CHECK_EQ(out[0], expected);
    AKSEQ_CHECK(out[0] != zeroOrder);
  }

  return akseq::chip::test::finish("test_spu_gauss");
}
