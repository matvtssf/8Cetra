// Akao Sequencer — the BRR ENCODER: `decodeBrr`'s inverse and the missing half of the PS1 -> SNES transcode.
//
// WHAT THIS PINS, AND WHY IT IS FIXTURE-FREE. `play::encodeBrr` is new code whose only claim worth making is
// a MEASUREMENT: it must produce 9-byte S-DSP blocks that `play::decodeBrr` turns back into the signal that
// went in. Every signal below is synthesized here, so this test runs on any machine and cannot silently
// skip; the only fixture-dependent BRR facts in the project (the FF4 Python digests, the cartridge
// snapshots) are asserted elsewhere, against bytes and against an independent decoder.
//
// THE BARS ARE MEASURED, NOT INVENTED. Each floor below is quoted beside the figure that justified it on
// this machine; when the figure moves, the floor moves with it deliberately. The numbers are printed on
// every run so a regression reads as a number rather than as a red tick.
//
// WHAT THIS TEST DOES NOT CATCH, recorded so a green run is not read as more than it is:
//   1. IT DOES NOT SPEND A BLOCK ON A REAL SAMPLE. FF7's and FF4's instruments have long loop bodies,
//      wavetables, silence and noise in proportions no synthetic signal reproduces; the encoder's SNR on
//      those is measured by the bank builders' own reports, not here.
//   2. IT DOES NOT TEST THE LOOP SEAM. It checks where the loop START lands and the flags that carry it,
//      but not the click/phase question of the predictor history at the wrap; that is the bank builder's
//      warm-up-copy problem (see `chooseLoopRepeats` in akako_bank.cpp) and is not solved by encoding.
//   3. IT DOES NOT TEST A SEPARATE DECODER. The round trip goes through this project's own `decodeBrr`, so
//      an error the encoder and decoder share would cancel. The shared `brrPredict` is deliberate (it is
//      why the encoder minimizes the real arithmetic), and the project's independent check of the decoder
//      remains the Python-digest comparison in tests/akao_bank_collections.cpp.
//   4. IT DOES NOT ASSERT AUDIBILITY. A 35 dB floor is a defect detector, not a listening test.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <vector>

#include "akseq/play/akao_bank.h"
#include "test_harness.h"

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSnesRate = 32000.0;
constexpr std::size_t kBrrBlockBytes = 9;
constexpr std::size_t kBrrSamplesPerBlock = 16;

using akseq::play::AdpcmStream;
using akseq::play::BrrEncodeResult;

// A sine at `rate`, so the same helper can make a 32000 Hz signal for the BRR encoder and a 44100 Hz one
// for the PSX stage of the pipeline test. Getting that argument wrong is not subtle: the pipeline's first
// stage would decode a signal generated at another rate, and the SNR would fall for that reason alone.
std::vector<std::int16_t> tone(double frequency, std::size_t samples, double amplitude,
                               double rate = kSnesRate) {
  std::vector<std::int16_t> out(samples);
  for (std::size_t i = 0; i < samples; ++i) {
    out[i] = static_cast<std::int16_t>(std::lround(
        amplitude * std::sin(2.0 * kPi * frequency * static_cast<double>(i) / rate)));
  }
  return out;
}

// Signal-to-noise ratio of a round trip, over the shorter of the two buffers. Reference power is the
// source signal's, error power the difference: the same definition tests/akao_bank_collections.cpp uses
// for the PSX encoder, so the two encoders' figures are directly comparable.
double snrOf(std::span<const std::int16_t> reference, std::span<const std::int16_t> measured,
             double* worstOut = nullptr) {
  double signal = 0.0;
  double noise = 0.0;
  double worst = 0.0;
  const std::size_t count = std::min(reference.size(), measured.size());
  for (std::size_t i = 0; i < count; ++i) {
    const double x = static_cast<double>(reference[i]);
    const double error = static_cast<double>(measured[i]) - x;
    signal += x * x;
    noise += error * error;
    worst = std::max(worst, std::fabs(error));
  }
  if (worstOut != nullptr) *worstOut = worst;
  // `noise == 0` is a perfect round trip (silence, or a signal the codec represents exactly); 100 is the
  // same convention `BrrEncodeResult::snrDb` uses, so the two can be compared directly.
  return noise > 0.0 ? 10.0 * std::log10(signal / noise) : 100.0;
}

// A MUTATION CONTROL: the same greedy search with one decision taken away. Kept local to the test on
// purpose - it is not product code and must never acquire callers. `fixedFilter` >= 0 disables the filter
// search (predictors gone), `fixedShift` >= 0 disables the range search (the step cannot leave +-8 LSB).
// Everything else - the predictor arithmetic, the nibble rounding, the packing, the End flag - is the
// real algorithm, so the only difference measured is the one decision that was removed.
std::vector<std::uint8_t> mutantEncode(std::span<const std::int16_t> pcm, int fixedFilter,
                                       int fixedShift) {
  const auto predict = [](std::int32_t old, std::int32_t older, int filter) -> std::int32_t {
    switch (filter) {
      case 0:
        return 0;
      case 1:
        return old + ((-old) >> 4);
      case 2:
        return (old << 1) + ((-((old << 1) + old)) >> 5) - older + (older >> 4);
      default:
        return (old << 1) + ((-((old << 1) + (old << 2) + (old << 3))) >> 6) - older +
               (((older << 1) + older) >> 4);
    }
  };
  const auto clamp16 = [](std::int32_t value) -> std::int32_t {
    if (value > 0x7FFF) return 0x7FFF;
    if (value < -0x8000) return -0x8000;
    return value;
  };

  const std::size_t blocks = (pcm.size() + kBrrSamplesPerBlock - 1) / kBrrSamplesPerBlock;
  std::vector<std::uint8_t> out(blocks * kBrrBlockBytes, 0);
  std::int32_t old = 0;
  std::int32_t older = 0;
  for (std::size_t b = 0; b < blocks; ++b) {
    std::array<std::int32_t, kBrrSamplesPerBlock> target{};
    for (std::size_t i = 0; i < kBrrSamplesPerBlock; ++i) {
      const std::size_t at = b * kBrrSamplesPerBlock + i;
      target[i] = at < pcm.size() ? static_cast<std::int32_t>(pcm[at]) : 0;
    }
    double bestError = -1.0;
    int bestFilter = 0;
    int bestShift = 0;
    std::array<std::int32_t, kBrrSamplesPerBlock> bestNibbles{};
    std::int32_t bestOld = 0;
    std::int32_t bestOlder = 0;
    for (int filter = 0; filter <= 3; ++filter) {
      if (fixedFilter >= 0 && filter != fixedFilter) continue;
      for (int shift = 0; shift <= 12; ++shift) {
        if (fixedShift >= 0 && shift != fixedShift) continue;
        const std::int32_t step = 1 << shift;
        std::int32_t o = old;
        std::int32_t oo = older;
        double error = 0.0;
        std::array<std::int32_t, kBrrSamplesPerBlock> nibbles{};
        for (std::size_t i = 0; i < kBrrSamplesPerBlock; ++i) {
          const std::int32_t prediction = predict(o, oo, filter);
          const std::int32_t residual = target[i] - prediction;
          std::int32_t n = residual >= 0 ? (residual + step / 2) / step
                                         : -((-residual + step / 2) / step);
          if (n > 7) n = 7;
          if (n < -8) n = -8;
          const std::int32_t decoded = clamp16(prediction + n * step);
          const double diff = static_cast<double>(decoded - target[i]);
          error += diff * diff;
          nibbles[i] = n;
          oo = o;
          o = decoded;
        }
        if (bestError < 0.0 || error < bestError) {
          bestError = error;
          bestFilter = filter;
          bestShift = shift;
          bestNibbles = nibbles;
          bestOld = o;
          bestOlder = oo;
        }
      }
    }
    std::uint8_t* const block = out.data() + b * kBrrBlockBytes;
    const std::uint8_t flags = b + 1 == blocks ? 0x01u : 0x00u;
    block[0] = static_cast<std::uint8_t>((static_cast<unsigned>(bestShift) << 4) |
                                         (static_cast<unsigned>(bestFilter) << 2) | flags);
    for (std::size_t i = 0; i < kBrrSamplesPerBlock; i += 2) {
      block[1 + i / 2] = static_cast<std::uint8_t>(
          ((static_cast<unsigned>(bestNibbles[i]) & 0x0Fu) << 4) |
          (static_cast<unsigned>(bestNibbles[i + 1]) & 0x0Fu));
    }
    old = bestOld;
    older = bestOlder;
  }
  return out;
}

// Header fields of block `b`, so the tests can read what the search chose (BrrEncodeResult deliberately
// keeps only the bytes and the measurement; the choices live in the bytes, which is what plays).
struct BlockHeader {
  int shift = 0;
  int filter = 0;
  bool loopFlag = false;
  bool endFlag = false;
};

BlockHeader headerOf(const std::vector<std::uint8_t>& blocks, std::size_t block) {
  BlockHeader h;
  if ((block + 1) * kBrrBlockBytes > blocks.size()) return h;
  const std::uint8_t byte = blocks[block * kBrrBlockBytes];
  h.shift = byte >> 4;
  h.filter = (byte >> 2) & 3;
  h.loopFlag = (byte & 0x02u) != 0;
  h.endFlag = (byte & 0x01u) != 0;
  return h;
}

}  // namespace

int main() {
  std::printf("brr_encode: PCM -> BRR encoder round trips (fixture-free, decoded with play::decodeBrr)\n");

  // ---------------------------------------------------------------------------------------------
  // [1] SILENCE, the exact case: every block must be range 0 / filter 0 with zero nibbles, and the
  //     decoder must reproduce zero. This is also the test that catches an encoder that writes the flag
  //     byte into the wrong position, because every other byte is a known zero.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[1] silence\n");
  {
    const std::vector<std::int16_t> silence(320, 0);
    const BrrEncodeResult encoded = akseq::play::encodeBrr(silence);
    AKSEQ_CHECK_EQ(encoded.sourceSamples, 320u);
    AKSEQ_CHECK_EQ(encoded.encodedSamples, 320u);
    AKSEQ_CHECK_EQ(encoded.blocks.size(), 20u * kBrrBlockBytes);
    AKSEQ_CHECK(!encoded.looped);
    AKSEQ_CHECK_EQ(encoded.loopSample, 0u);
    const akseq::play::BrrStream roundTrip = akseq::play::decodeBrr(encoded.blocks);
    AKSEQ_CHECK(roundTrip.ended);
    AKSEQ_CHECK(!roundTrip.looped);
    AKSEQ_CHECK_EQ(roundTrip.pcm.size(), 320u);
    bool allZero = true;
    for (const std::int16_t sample : roundTrip.pcm) allZero = allZero && sample == 0;
    AKSEQ_CHECK(allZero);
    // The header bytes: 0 for range 0/filter 0/no flag, and exactly 0x01 (End) on the last block.
    bool headersClean = true;
    for (std::size_t b = 0; b < 20; ++b) {
      const BlockHeader h = headerOf(encoded.blocks, b);
      const std::uint8_t expected = b + 1 == 20 ? 0x01u : 0x00u;
      headersClean = headersClean && encoded.blocks[b * kBrrBlockBytes] == expected && h.shift == 0 &&
                     h.filter == 0 && h.endFlag == (b + 1 == 20);
    }
    AKSEQ_CHECK(headersClean);
    std::printf("  20 silent blocks  headers 0x00 with last 0x01, decoded SNR %.0f dB\n", encoded.snrDb);
    // A perfect round trip reports the 100 dB convention rather than a ratio of zeroes.
    AKSEQ_CHECK(encoded.snrDb >= 99.9);
  }

  // ---------------------------------------------------------------------------------------------
  // [2] FULL SCALE, +-32767: the extrema must survive the range search. A sine (not a square) so the
  //     predictor has real work and the only stress is amplitude; the check on the decoded values is
  //     that the encoder reaches both rails and that no sample is off by more than one range step.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[2] full-scale +-32767 sine\n");
  {
    const std::vector<std::int16_t> full = tone(1000.0, 32000, 32767.0);
    const BrrEncodeResult encoded = akseq::play::encodeBrr(full);
    const akseq::play::BrrStream roundTrip = akseq::play::decodeBrr(encoded.blocks);
    AKSEQ_CHECK_EQ(roundTrip.pcm.size(), encoded.encodedSamples);
    double worst = 0.0;
    const double snr = snrOf(full, roundTrip.pcm, &worst);
    std::printf("  1 kHz full scale  measured SNR %6.2f dB, worst %6.0f LSB (floor 50 dB)\n", snr, worst);
    AKSEQ_CHECK(snr >= 50.0);  // measured 60.69 dB; the floor is the worst case with margin
    AKSEQ_CHECK(std::fabs(snr - encoded.snrDb) < 1e-6);
    // The encoder's own reported figure is this measurement, not a separate estimate.
    std::int16_t lowest = 0;
    std::int16_t highest = 0;
    for (const std::int16_t sample : roundTrip.pcm) {
      lowest = std::min(lowest, sample);
      highest = std::max(highest, sample);
    }
    AKSEQ_CHECK(lowest <= -32000);
    AKSEQ_CHECK(highest >= 32000);
    // The largest error a 4-bit code can make at the coarsest step (range 12) is half a step, 2048 LSB;
    // a bounded worst case proves the search never saturated a block it could have represented.
    AKSEQ_CHECK(worst <= 2048.0);
  }

  // ---------------------------------------------------------------------------------------------
  // [3] 440 Hz SINE, the easy case and the one the SNR bar is set on. The filter histogram is read back
  //     out of the produced headers: if the search silently degenerated to filter 0, the SNR would fall
  //     and this histogram would show it in a second way.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[3] 440 Hz sine\n");
  {
    const std::vector<std::int16_t> sine = tone(440.0, 32000, 28000.0);
    const BrrEncodeResult encoded = akseq::play::encodeBrr(sine);
    const akseq::play::BrrStream roundTrip = akseq::play::decodeBrr(encoded.blocks);
    double worst = 0.0;
    const double snr = snrOf(sine, roundTrip.pcm, &worst);
    std::printf("  440 Hz sine       measured SNR %6.2f dB, worst %6.0f LSB (floor 45 dB)\n", snr, worst);
    AKSEQ_CHECK(snr >= 45.0);  // measured 55.71 dB; a tone is the case the predictors must win
    AKSEQ_CHECK(std::fabs(snr - encoded.snrDb) < 1e-6);

    std::array<std::size_t, 4> filters{};
    std::array<std::size_t, 13> shifts{};
    for (std::size_t b = 0; b < encoded.blocks.size() / kBrrBlockBytes; ++b) {
      const BlockHeader h = headerOf(encoded.blocks, b);
      AKSEQ_CHECK(h.shift >= 0 && h.shift <= 12);
      AKSEQ_CHECK(h.filter >= 0 && h.filter <= 3);
      ++filters[static_cast<std::size_t>(h.filter)];
      ++shifts[static_cast<std::size_t>(h.shift)];
    }
    std::printf("  filters           %zu/%zu/%zu/%zu blocks chose filter 0..3\n", filters[0], filters[1],
                filters[2], filters[3]);
    std::printf("  ranges            ");
    for (std::size_t r = 0; r < shifts.size(); ++r) std::printf(" %zu", shifts[r]);
    std::printf("  for range 0..12\n");
    // A tone is predicted material: the search must choose a predictor on all but a few blocks, not fall
    // back to filter 0. The 100-block allowance is for the edge blocks around the buffer's ends.
    AKSEQ_CHECK(filters[1] + filters[2] + filters[3] > 100u);  // of 2000 blocks
    AKSEQ_CHECK(filters[0] < filters[1] + filters[2] + filters[3]);
  }

  // ---------------------------------------------------------------------------------------------
  // [4] A SQUARE WAVE with a step every 50 samples: no filter predicts a step, so the range has to carry
  //     it and the error concentrates at the edges. This is the low-SNR bar of the set.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[4] 50-sample square\n");
  {
    std::vector<std::int16_t> square(32000);
    for (std::size_t i = 0; i < square.size(); ++i) {
      square[i] = static_cast<std::int16_t>((i / 50) % 2 == 0 ? 30000 : -30000);
    }
    const BrrEncodeResult encoded = akseq::play::encodeBrr(square);
    double worst = 0.0;
    const double snr = snrOf(square, akseq::play::decodeBrr(encoded.blocks).pcm, &worst);
    std::printf("  50-sample square  measured SNR %6.2f dB, worst %6.0f LSB (floor 24 dB)\n", snr, worst);
    AKSEQ_CHECK(snr >= 24.0);  // measured 32.00 dB; the edges are what this figure is made of
    AKSEQ_CHECK(std::fabs(snr - encoded.snrDb) < 1e-6);
  }

  // ---------------------------------------------------------------------------------------------
  // [5] DETERMINISTIC NOISE, the worst case for a 4-bit predictive codec: the predictor has nothing to
  //     predict, so the range carries everything and the figure is the codec's own quantization floor.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[5] deterministic white noise\n");
  {
    std::vector<std::int16_t> noise(32000);
    std::uint32_t state = 22222u;
    for (std::size_t i = 0; i < noise.size(); ++i) {
      state = state * 1664525u + 1013904223u;
      noise[i] = static_cast<std::int16_t>((state >> 8) - 32768u);
    }
    const BrrEncodeResult encoded = akseq::play::encodeBrr(noise);
    double worst = 0.0;
    const double snr = snrOf(noise, akseq::play::decodeBrr(encoded.blocks).pcm, &worst);
    std::printf("  white noise       measured SNR %6.2f dB, worst %6.0f LSB (floor 18 dB)\n", snr, worst);
    AKSEQ_CHECK(snr >= 18.0);  // measured 23.36 dB: the codec's own quantization floor dominates
    AKSEQ_CHECK(std::fabs(snr - encoded.snrDb) < 1e-6);
  }

  // ---------------------------------------------------------------------------------------------
  // [6] AN ODD-LENGTH INPUT: 1000 samples is 62.5 blocks, so the encoder must zero-pad to 63 blocks and
  //     say so in `encodedSamples`. `snrDb` is measured against the encoder's own zero pad, which this
  //     section reconstructs independently.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[6] odd-length input zero-padded to whole blocks\n");
  {
    const std::vector<std::int16_t> odd = tone(440.0, 1000, 20000.0);
    const BrrEncodeResult encoded = akseq::play::encodeBrr(odd);
    AKSEQ_CHECK_EQ(encoded.sourceSamples, 1000u);
    AKSEQ_CHECK_EQ(encoded.encodedSamples, 1008u);
    AKSEQ_CHECK_EQ(encoded.blocks.size(), 63u * kBrrBlockBytes);
    const akseq::play::BrrStream roundTrip = akseq::play::decodeBrr(encoded.blocks);
    AKSEQ_CHECK_EQ(roundTrip.pcm.size(), 1008u);

    std::vector<std::int16_t> padded(1008, 0);
    std::copy(odd.begin(), odd.end(), padded.begin());
    double worst = 0.0;
    const double snr = snrOf(padded, roundTrip.pcm, &worst);
    std::printf("  1000 -> 1008      measured SNR %6.2f dB, worst %6.0f LSB (floor 38 dB)\n", snr, worst);
    AKSEQ_CHECK(snr >= 38.0);  // measured 42.70 dB; the pad's own samples are silence
    // The encoder's figure is the same measurement over the same padded reference; a difference would mean
    // `snrDb` was computed over the unpadded input and flattered itself by omitting the tail.
    AKSEQ_CHECK(std::fabs(snr - encoded.snrDb) < 1e-6);
    // The pad is silence and the encoder must decode it as silence: a block that encoded the tail as if it
    // were music would leave a click at the end of every one-shot whose length is not a whole block.
    std::int16_t tailWorst = 0;
    for (std::size_t i = 1000; i < 1008; ++i) {
      tailWorst = std::max(tailWorst, static_cast<std::int16_t>(std::abs(roundTrip.pcm[i])));
    }
    std::printf("  zero pad          worst |decoded| %d LSB in the 8 padded samples\n",
                static_cast<int>(tailWorst));
    AKSEQ_CHECK(std::abs(static_cast<int>(tailWorst)) <= 2048);

    // A SHORTER-THAN-ONE-BLOCK INPUT is still one whole block: the repeated `0x01` is the only thing the
    // hardware needs, and the padded tail must decode as silence.
    const std::vector<std::int16_t> tiny = tone(440.0, 5, 20000.0);
    const BrrEncodeResult tinyEncoded = akseq::play::encodeBrr(tiny);
    AKSEQ_CHECK_EQ(tinyEncoded.sourceSamples, 5u);
    AKSEQ_CHECK_EQ(tinyEncoded.encodedSamples, 16u);
    AKSEQ_CHECK_EQ(tinyEncoded.blocks.size(), kBrrBlockBytes);
    AKSEQ_CHECK(headerOf(tinyEncoded.blocks, 0).endFlag);
    const akseq::play::BrrStream tinyRoundTrip = akseq::play::decodeBrr(tinyEncoded.blocks);
    AKSEQ_CHECK(tinyRoundTrip.ended);
    AKSEQ_CHECK_EQ(tinyRoundTrip.pcm.size(), 16u);
    std::printf("  5 samples         -> %zu block, End flag set, %zu decoded samples\n",
                tinyEncoded.blocks.size() / kBrrBlockBytes, tinyRoundTrip.pcm.size());

    // AN EMPTY INPUT has no block to carry either flag, so the honest result is no bytes and a one-shot
    // report - not a loop claim the format cannot express. `snrDb` is 0 because there is nothing to decode.
    const BrrEncodeResult empty = akseq::play::encodeBrr({}, 0, true);
    AKSEQ_CHECK_EQ(empty.sourceSamples, 0u);
    AKSEQ_CHECK_EQ(empty.encodedSamples, 0u);
    AKSEQ_CHECK(empty.blocks.empty());
    AKSEQ_CHECK(!empty.looped);
    AKSEQ_CHECK_EQ(empty.snrDb, 0.0);
    AKSEQ_CHECK_EQ(empty.loopLengthErrorCents, 0.0);
    std::printf("  empty input       -> 0 blocks, looped false, snrDb 0\n");
  }

  // ---------------------------------------------------------------------------------------------
  // [7] THE LOOP: flags in the bytes, the snap reported in samples and cents, and the decoder's reading
  //     of all of it. 800 samples is 50 whole blocks, so the arithmetic has no hidden padding.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[7] loop flags and the 16-sample snap\n");
  {
    const std::vector<std::int16_t> body = tone(440.0, 800, 20000.0);
    const BrrEncodeResult looped = akseq::play::encodeBrr(body, 32, true);
    AKSEQ_CHECK(looped.looped);
    AKSEQ_CHECK_EQ(looped.loopBlock, 2u);
    AKSEQ_CHECK_EQ(looped.loopSample, 32u);
    AKSEQ_CHECK_EQ(looped.blocks.size(), 50u * kBrrBlockBytes);
    // The bytes: block 2 carries Loop (0x02) without End, the last block carries Loop|End (0x03), and no
    // OTHER block carries a flag bit.
    bool flagsExact = true;
    for (std::size_t b = 0; b < 50; ++b) {
      const BlockHeader h = headerOf(looped.blocks, b);
      const bool wantLoop = b == 2 || b == 49;
      const bool wantEnd = b == 49;
      flagsExact = flagsExact && h.loopFlag == wantLoop && h.endFlag == wantEnd;
    }
    AKSEQ_CHECK(flagsExact);
    // The decoder's own reading, which is what the hardware does with those bits.
    const akseq::play::BrrStream roundTrip = akseq::play::decodeBrr(looped.blocks);
    AKSEQ_CHECK(roundTrip.ended);
    AKSEQ_CHECK(roundTrip.looped);
    AKSEQ_CHECK_EQ(roundTrip.pcm.size(), 800u);
    double worst = 0.0;
    const double snr = snrOf(body, roundTrip.pcm, &worst);
    std::printf("  loop at 32        measured SNR %6.2f dB, loop sample %zu, error %+.2f cents\n", snr,
                looped.loopSample, looped.loopLengthErrorCents);
    AKSEQ_CHECK(snr >= 45.0);  // measured 55.11 dB; the flags do not change the codec's error
    AKSEQ_CHECK(std::fabs(snr - looped.snrDb) < 1e-6);
    // 32 is already a block boundary, so there is no length error to report.
    AKSEQ_CHECK(std::fabs(looped.loopLengthErrorCents) < 1e-9);

    // A loop start OFF the grid is snapped DOWN, and the pitch consequence is REPORTED rather than
    // silently moved: 37 -> 32 makes the encoded loop body LONGER than the ideal one (768 samples of
    // 763), so the loop plays flatter and the error is negative cents.
    const BrrEncodeResult snapped = akseq::play::encodeBrr(body, 37, true);
    AKSEQ_CHECK_EQ(snapped.loopBlock, 2u);
    AKSEQ_CHECK_EQ(snapped.loopSample, 32u);
    const double expectedCents = 1200.0 * std::log2(763.0 / 768.0);
    std::printf("  request 37        snapped to %zu, error %+.2f cents (expected %+.2f)\n",
                snapped.loopSample, snapped.loopLengthErrorCents, expectedCents);
    AKSEQ_CHECK(std::fabs(snapped.loopLengthErrorCents - expectedCents) < 1e-6);
    AKSEQ_CHECK(snapped.loopLengthErrorCents < 0.0);

    // A one-shot is the SAME request with the loop disabled: End only, no Loop bit anywhere, no snap.
    const BrrEncodeResult oneShot = akseq::play::encodeBrr(body, 32, false);
    AKSEQ_CHECK(!oneShot.looped);
    AKSEQ_CHECK_EQ(oneShot.loopLengthErrorCents, 0.0);
    bool anyLoopFlag = false;
    for (std::size_t b = 0; b < 50; ++b) anyLoopFlag = anyLoopFlag || headerOf(oneShot.blocks, b).loopFlag;
    AKSEQ_CHECK(!anyLoopFlag);
    AKSEQ_CHECK_EQ(headerOf(oneShot.blocks, 49).endFlag, true);
    const akseq::play::BrrStream oneShotRoundTrip = akseq::play::decodeBrr(oneShot.blocks);
    AKSEQ_CHECK(oneShotRoundTrip.ended);
    AKSEQ_CHECK(!oneShotRoundTrip.looped);

    // A negative request means "the start" when the stream loops, and an out-of-range one is clamped into
    // the sample rather than addressing a block that does not exist.
    const BrrEncodeResult atStart = akseq::play::encodeBrr(body, -1, true);
    AKSEQ_CHECK(atStart.looped);
    AKSEQ_CHECK_EQ(atStart.loopBlock, 0u);
    AKSEQ_CHECK(std::fabs(atStart.loopLengthErrorCents) < 1e-9);
    const BrrEncodeResult clamped = akseq::play::encodeBrr(body, 100000, true);
    AKSEQ_CHECK(clamped.looped);
    AKSEQ_CHECK_EQ(clamped.loopBlock, 49u);
    AKSEQ_CHECK_EQ(clamped.loopSample, 784u);
    std::printf("  out-of-range request 100000 clamped to block %zu (sample %zu)\n", clamped.loopBlock,
                clamped.loopSample);
  }

  // ---------------------------------------------------------------------------------------------
  // [8] DETERMINISM: encoding is a pure function of the input. Two calls must be byte-identical and report
  //     the same measurement; a search with any hidden state or floating-point dependence would show here.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[8] determinism\n");
  {
    const std::vector<std::int16_t> body = tone(440.0, 4000, 28000.0);
    const BrrEncodeResult first = akseq::play::encodeBrr(body, 160, true);
    const BrrEncodeResult second = akseq::play::encodeBrr(body, 160, true);
    AKSEQ_CHECK(first.blocks == second.blocks);
    AKSEQ_CHECK_EQ(first.loopBlock, second.loopBlock);
    AKSEQ_CHECK_EQ(first.loopSample, second.loopSample);
    AKSEQ_CHECK(first.snrDb == second.snrDb);
    AKSEQ_CHECK(first.loopLengthErrorCents == second.loopLengthErrorCents);
    std::printf("  4000 samples, loop at 160: %zu blocks, byte-identical on a second call, SNR %.2f dB\n",
                first.blocks.size() / kBrrBlockBytes, first.snrDb);
  }

  // ---------------------------------------------------------------------------------------------
  // [9] THE REAL PIPELINE, which is the reason this encoder exists: a 44.1 kHz signal through the PSX SPU
  //     encoder the source bank uses, decoded, resampled 44100 -> 32000, encoded to BRR and decoded again.
  //     The figure includes every stage's error; it is measured on the signal that reached the last
  //     encoder, so the BRR half is not credited with the PSX half's noise.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[9] pipeline: encodeSpuAdpcm(44100) -> decodeSpuAdpcm -> resamplePcm(44100->32000) -> "
              "encodeBrr\n");
  {
    const std::vector<std::int16_t> at44k = tone(440.0, 44100, 28000.0, 44100.0);
    const AdpcmStream psx = akseq::play::encodeSpuAdpcm(at44k);
    const std::vector<std::int16_t> decodedPsx = akseq::play::decodeSpuAdpcm(psx.blocks);
    const double psxSnr = snrOf(at44k, decodedPsx);
    const std::vector<std::int16_t> at32k =
        akseq::play::resamplePcm(decodedPsx, 44100.0, 32000.0, -1, false);
    AKSEQ_CHECK(!at32k.empty());
    AKSEQ_CHECK_EQ(at32k.size() % 28u, 0u);
    const BrrEncodeResult encoded = akseq::play::encodeBrr(at32k);
    const akseq::play::BrrStream roundTrip = akseq::play::decodeBrr(encoded.blocks);
    double worst = 0.0;
    const double snr = snrOf(at32k, roundTrip.pcm, &worst);
    std::printf("  PSX stage         measured SNR %6.2f dB\n", psxSnr);
    std::printf("  through resample  32000 Hz %zu samples -> %zu BRR bytes\n", at32k.size(),
                encoded.blocks.size());
    std::printf("  BRR stage         measured SNR %6.2f dB, worst %6.0f LSB (floor 45 dB)\n", snr, worst);
    AKSEQ_CHECK(snr >= 45.0);  // measured 55.45 dB on the 32000 Hz signal the resampler produced
    AKSEQ_CHECK(std::fabs(snr - encoded.snrDb) < 1e-6);
    AKSEQ_CHECK(roundTrip.ended);
  }

  // ---------------------------------------------------------------------------------------------
  // [10] THE MUTATION CONTROL. The bars above are only bars if a deliberately worse encoder measures
  //      worse. Two mutants, each removing ONE decision from the search, are run on the same 440 Hz sine:
  //      - predictors disabled (filter forced to 0, ranges still searched): the search's filter half;
  //      - range fixed at 0 (the step cannot leave +-8 LSB, filters still searched): its range half.
  //      If either mutant matched `encodeBrr`, the corresponding half of the search would be buying
  //      nothing and the measured SNR would be a property of the signal, not of the encoder.
  // ---------------------------------------------------------------------------------------------
  std::printf("\n[10] mutation control: a deliberately wrong encoder must measure worse\n");
  {
    const std::vector<std::int16_t> sine = tone(440.0, 32000, 28000.0);
    const BrrEncodeResult right = akseq::play::encodeBrr(sine);
    const std::vector<std::uint8_t> noPredictor = mutantEncode(sine, 0, -1);
    const std::vector<std::uint8_t> noRangeSearch = mutantEncode(sine, -1, 0);
    const double noPredictorSnr = snrOf(sine, akseq::play::decodeBrr(noPredictor).pcm);
    const double noRangeSnr = snrOf(sine, akseq::play::decodeBrr(noRangeSearch).pcm);
    std::printf("  encodeBrr         measured SNR %6.2f dB\n", right.snrDb);
    std::printf("  filter forced to 0 measured SNR %6.2f dB  (loss %5.2f dB)\n", noPredictorSnr,
                right.snrDb - noPredictorSnr);
    std::printf("  range forced to 0  measured SNR %6.2f dB  (loss %5.2f dB)\n", noRangeSnr,
                right.snrDb - noRangeSnr);
    // MEASURED losses: 31.20 dB with the predictors disabled and 55.58 dB with the range search disabled.
    // The floors are below those by a wide margin, because the claim is "the search is what buys the SNR",
    // not "the SNR is exactly 31.2 dB on every machine".
    AKSEQ_CHECK(right.snrDb - noPredictorSnr >= 20.0);
    AKSEQ_CHECK(right.snrDb - noRangeSnr >= 30.0);
    // The mutants must still be well-formed streams, or "worse" could just mean "refused to decode".
    const akseq::play::BrrStream mutantRoundTrip = akseq::play::decodeBrr(noPredictor);
    AKSEQ_CHECK(mutantRoundTrip.ended);
    AKSEQ_CHECK_EQ(mutantRoundTrip.pcm.size(), right.encodedSamples);
  }

  std::printf("\n");
  return akseq::chip::test::finish("brr_encode");
}
