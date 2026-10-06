// Akao Sequencer — the integer decimation filter used when the chip is oversampled.
//
// ---------------------------------------------------------------------------------------------
// WHY A FILTER IS NEEDED AT ALL
//
// An SPU voice produces a 44100 Hz stream of decoded samples, and the Gaussian interpolation reads
// that stream at whatever position the pitch counter points at. Evaluating it 96000 times a second
// (2x oversampling) does NOT invent detail that was not there, but it does put the stream's images,
// and the images the ADPCM decode and the interpolation leave behind, at their true frequencies
// instead of letting them fold down on top of the audible band. Decimating 96000 -> 48000 without a
// low-pass would fold everything above 24000 Hz back into 0..24000 Hz, which is exactly the
// aliasing this is supposed to remove.
//
// So the internal signal is filtered at the OUTPUT Nyquist (24000 Hz at a 48000 Hz output, whatever
// the oversampling factor) before every M-th sample is kept. Measured effect: test_spu_rate prints
// the 18.9 kHz alias level of a 15 kHz tone at 1x and at 2x.
//
// ---------------------------------------------------------------------------------------------
// WHY FIXED POINT
//
// The rest of the chip is integer arithmetic so that bit-identical output across runs and machines
// is a property of the code rather than a hope (spu_voice.cpp, NFR-2). A float FIR would put that
// property in the hands of the compiler's contraction and reassociation rules. The coefficients are
// therefore Q20 integers, scaled so they sum to exactly 1<<20 (unity DC gain with no accumulated
// rounding), and the convolution accumulates in 64-bit integers.
//
// The two coefficient sets are windowed-sinc (Blackman) low-passes designed for a decimation factor
// of 2 and 4 respectively, with the passband edge at 19.4 kHz and better than 70 dB of stopband
// rejection by 28.6 kHz. They were generated, not typed: see the report for the design values, and
// test_spu_rate re-derives their two properties that matter — symmetry (linear phase) and an exact
// unity sum.

#pragma once

#include <array>
#include <cstdint>

namespace akseq::chip::spu {

inline constexpr unsigned kDecimScaleBits = 20;
inline constexpr std::int64_t kDecimScale = 1LL << kDecimScaleBits;
inline constexpr unsigned kDecimTaps2 = 63;
inline constexpr unsigned kDecimTaps4 = 127;
inline constexpr unsigned kMaxOversample = 4;

// Decimation by 2: cutoff at 1/4 of the internal rate, i.e. Nyquist for a 2x oversampled output.
inline constexpr std::array<std::int32_t, kDecimTaps2> kDecimTaps2x = {
           0,        0,       43,        0,     -193,        0,      499,        0,
       -1037,        0,     1912,        0,    -3261,        0,     5261,        0,
       -8138,        0,    12205,        0,   -17940,        0,    26183,        0,
      -38693,        0,    60045,        0,  -107111,        0,   332369,   524288,
      332369,        0,  -107111,        0,    60045,        0,   -38693,        0,
       26183,        0,   -17940,        0,    12205,        0,    -8138,        0,
        5261,        0,    -3261,        0,     1912,        0,    -1037,        0,
         499,        0,     -193,        0,       43,        0,        0,
};

// Decimation by 4: cutoff at 1/8 of the internal rate.
inline constexpr std::array<std::int32_t, kDecimTaps4> kDecimTaps4x = {
           0,       -1,       -3,        0,       15,       33,       34,        0,
         -65,     -120,     -108,        0,      167,      288,      245,        0,
        -346,     -575,     -474,        0,      636,     1033,      836,        0,
       -1081,    -1730,    -1380,        0,     1740,     2752,     2171,        0,
       -2684,    -4208,    -3293,        0,     4014,     6254,     4866,        0,
       -5877,    -9124,    -7080,        0,     8526,    13238,    10286,        0,
      -12469,   -19476,   -15254,        0,    18948,    30123,    24135,        0,
      -32068,   -53619,   -46013,        0,    77951,   166206,   235771,   262136,
      235771,   166206,    77951,        0,   -46013,   -53619,   -32068,        0,
       24135,    30123,    18948,        0,   -15254,   -19476,   -12469,        0,
       10286,    13238,     8526,        0,    -7080,    -9124,    -5877,        0,
        4866,     6254,     4014,        0,    -3293,    -4208,    -2684,        0,
        2171,     2752,     1740,        0,    -1380,    -1730,    -1081,        0,
         836,     1033,      636,        0,     -474,     -575,     -346,        0,
         245,      288,      167,        0,     -108,     -120,      -65,        0,
          34,       33,       15,        0,       -3,       -1,        0,
};

// Oversampling factors are limited to the powers of two the filter set covers. A request of 3 falls
// back to 2 rather than silently becoming an unfiltered 3x decimation.
[[nodiscard]] inline constexpr unsigned normalizeOversample(unsigned requested) noexcept {
  return requested >= 4 ? 4u : (requested >= 2 ? 2u : 1u);
}

// One linear-phase FIR decimator per output channel.
//
// `push` takes one INTERNAL sample; every `oversample`-th push completes an output frame, which is
// then read with left()/right(). State lives here, not in render(), so a render chopped into
// arbitrary chunks produces the same samples as one long render — the property test_spu_determinism
// already asserts for the unfiltered path.
struct Decimator {
  static constexpr unsigned kMaxTaps = kDecimTaps4;

  unsigned oversample = 1;
  unsigned tapCount = 0;
  const std::int32_t* taps = nullptr;
  unsigned phase = 0;
  unsigned write = 0;
  bool primed = false;
  bool haveHeld = false;
  std::array<std::array<std::int32_t, kMaxTaps>, 2> history{};
  std::int32_t heldLeft = 0;
  std::int32_t heldRight = 0;

  // (Re)select a factor. Resets the delay line, so call it before rendering, not between chunks.
  void configure(unsigned requested) noexcept {
    oversample = normalizeOversample(requested);
    if (oversample >= 4) {
      tapCount = kDecimTaps4;
      taps = kDecimTaps4x.data();
    } else if (oversample == 2) {
      tapCount = kDecimTaps2;
      taps = kDecimTaps2x.data();
    } else {
      tapCount = 0;
      taps = nullptr;
    }
    phase = 0;
    write = 0;
    primed = false;
    haveHeld = false;
    for (auto& channel : history) channel.fill(0);
  }

  void ensureConfigured(unsigned requested) noexcept {
    if (normalizeOversample(requested) != oversample) configure(requested);
  }

  // Nominal group delay of the filter, in internal samples. Linear phase, so it is exactly
  // (tapCount-1)/2; prefill() is what keeps a DC or slowly varying signal aligned anyway.
  [[nodiscard]] unsigned groupDelay() const noexcept { return tapCount == 0 ? 0u : (tapCount - 1u) / 2u; }

  // Returns true when this push completed an output frame.
  [[nodiscard]] bool push(std::int32_t left, std::int32_t right) noexcept {
    if (oversample <= 1) {
      heldLeft = left;
      heldRight = right;
      haveHeld = true;
      return true;
    }

    if (!primed) {
      // The delay line starts at ZERO, i.e. "the input was silent before this render began", which is
      // what is true at the start of a song or of any test that begins from a reset chip. It was
      // briefly filled with the first sample instead, to try to hide the filter's start-up ramp — and
      // that was WRONG, not merely a style choice: filling all 63 taps with sample0 tells the filter
      // the input has been constant for the preceding 63 internal samples, so the real signal did not
      // reach the output for another 63 internal samples. Measured on an 8-frame render of a rising
      // envelope, every output frame came back as the same 16 instead of a ramp from 18 to 2073.
      // The cost of starting at zero is the filter's own group delay, reported by groupDelay().
      primed = true;
      write = 0;
    }

    history[0][write] = left;
    history[1][write] = right;
    write = (write + 1u) % tapCount;

    if (++phase < oversample) return false;
    phase = 0;

    heldLeft = convolve(history[0]);
    heldRight = convolve(history[1]);
    haveHeld = true;
    return true;
  }

  [[nodiscard]] std::int16_t left() const noexcept { return clamp16(heldLeft); }
  [[nodiscard]] std::int16_t right() const noexcept { return clamp16(heldRight); }
  [[nodiscard]] bool hasFrame() const noexcept { return haveHeld; }

 private:
  [[nodiscard]] std::int32_t convolve(const std::array<std::int32_t, kMaxTaps>& channel) const noexcept {
    // `write` points at the oldest sample, so walking forward from it goes oldest -> newest.
    std::int64_t accumulator = 0;
    unsigned index = write;
    for (unsigned k = 0; k < tapCount; ++k) {
      accumulator += static_cast<std::int64_t>(channel[index]) * taps[k];
      index = (index + 1u) % tapCount;
    }
    // Round to nearest rather than truncating: a truncating FIR biases a symmetric signal downward.
    return static_cast<std::int32_t>((accumulator + (kDecimScale / 2)) >> kDecimScaleBits);
  }

  [[nodiscard]] static std::int16_t clamp16(std::int32_t value) noexcept {
    if (value > 0x7FFF) return 0x7FFF;
    if (value < -0x8000) return static_cast<std::int16_t>(-0x8000);
    return static_cast<std::int16_t>(value);
  }
};

}  // namespace akseq::chip::spu
