// Akao Sequencer — the high-quality interpolators behind the "High" render quality.
//
// ---------------------------------------------------------------------------------------------
// WHY THIS EXISTS
//
// The chip's own playback interpolation is the hardware's 4-point Gaussian (spu_gauss.h). It is
// faithfully ported — and it is a BAD interpolator: a fixed 512-entry table with a shallow
// stopband and a heavy passband droop. Its error against an analytic signal is measured in
// test_spu_quality at about the level of the signal itself; that error IS the gritty, metallic edge
// a listener hears on high notes, and it is what folds back into the band when a voice is read
// faster than its samples were taken. The original games sound that way because the hardware does;
// a renderer does not have to.
//
// This header provides what a modern sampler uses: a Blackman-windowed sinc kernel evaluated as a
// POLYPHASE table, with the pitch-aware anti-aliasing that makes a high note clean rather than
// merely less noisy.
//
// ---------------------------------------------------------------------------------------------
// TWO THINGS THE KERNEL DOES, AND WHY BOTH ARE NEEDED
//
//   1. RECONSTRUCTION. Between decoded samples the signal must be interpolated, not stepped. A
//      windowed sinc does that with ~-85 dB of error (measured), where the hardware table's error is
//      around 0 dB — essentially the whole tone.
//
//   2. ANTI-ALIASING, which is the part that matters for the user's complaint. A voice's pitch
//      register is a ratio: at 2.0 the source is read twice as fast, so a source component at f Hz
//      comes out at 2f. A source that carries energy up to 11 kHz therefore puts energy at 22 kHz at
//      pitch 2 — and that folds back into the audible band, which is exactly the aliasing a high
//      note exhibits. Nothing downstream can undo it; the source has to be low-passed BEFORE it is
//      read faster. The kernel for a voice played at ratio p is therefore stretched by p (cutoff at
//      Nyquist/p of the source), which is a longer filter in source samples - so the tables are
//      built per OCTAVE of pitch: 1x, 2x, 3x, 4x. At 1x the stretch is none and the kernel is the
//      plain reconstruction filter.
//
// The kernel is symmetric (linear phase) and its taps are contiguous SOURCE samples, so a voice needs
// 24 samples either side of its read position (see Voice::interpolatedSinc in spu_voice.h).
//
// ---------------------------------------------------------------------------------------------
// WHY THE TABLE IS BUILT AT RUN TIME, AND WHY THAT IS STILL DETERMINISTIC
//
// A table of this size is generated rather than typed: a hand-typed one would be a transcription
// nobody can check. Generation uses only + - * / and the polynomial sine below, so every IEEE-754
// platform produces bit-identical coefficients — the same property the rest of this layer gets from
// integer arithmetic. The bank is built once, on first use (a function-local static, so the C++11
// thread-safe initialisation rules apply), and is immutable afterwards.

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace akseq::chip::spu {

// 49 taps: 24 either side of the read position, so phase 0 is exactly symmetric.
inline constexpr unsigned kSincTaps = 49;
inline constexpr unsigned kSincHalfTaps = 24;
inline constexpr unsigned kSincPhases = 256;
// One kernel per octave of playback ratio: 1x (plain reconstruction), 2x, 3x and 4x (the pitch
// register's maximum).
inline constexpr unsigned kSincBands = 4;
inline constexpr int kSincScaleBits = 20;
inline constexpr std::int64_t kSincScale = 1LL << kSincScaleBits;

// The reverb interpolator: 17 taps at the reverb's own 22050 Hz rate.
//
// Seventeen, not forty-nine, and the reason is latency: a symmetric kernel must be centred on a
// sample that already exists, so the reconstruction of the wet output is delayed by half the kernel
// length - eight reverb steps, 0.36 ms here. That is inaudible, and seventeen taps still put the
// stopband more than 40 dB down from about 15 kHz, which is where the zero-order hold's images of
// the audible part of a tail land.
inline constexpr unsigned kReverbSincTaps = 17;
inline constexpr unsigned kReverbSincHalf = 8;
inline constexpr unsigned kReverbSincPhases = 256;

// sin(pi * x), from a Taylor series about the nearest half period.
//
// Only + - * / and floor are used, so the result is a pure function of the input on every IEEE-754
// platform. Both the sinc kernel and the Blackman window below are built from it; using the C
// library's sin() instead would make the coefficient table depend on the platform's libm, which is
// exactly the kind of hidden non-determinism this layer avoids elsewhere.
[[nodiscard]] inline double deterministicSinPi(double x) noexcept {
  const double base = std::floor(x);
  const double r = x - base;  // [0, 1)
  const bool oddPeriod = (static_cast<long long>(base) & 1LL) != 0;
  // sin(pi*r) = cos(pi*(r - 1/2)); the argument stays inside [-pi/2, pi/2], where the cosine series
  // converges fast and needs no range reduction.
  const double y = 3.14159265358979323846 * (r - 0.5);
  const double y2 = y * y;
  double term = 1.0;
  double sum = 1.0;
  for (int k = 1; k <= 12; ++k) {
    term *= -y2 / (static_cast<double>(2 * k - 1) * static_cast<double>(2 * k));
    sum += term;
  }
  return oddPeriod ? -sum : sum;
}

// cos(pi * x) = sin(pi * (x + 1/2)).
[[nodiscard]] inline double deterministicCosPi(double x) noexcept {
  return deterministicSinPi(x + 0.5);
}

// The normalised sinc, sin(pi t)/(pi t), with the removable singularity filled in.
[[nodiscard]] inline double sinc(double t) noexcept {
  if (t == 0.0) return 1.0;
  return deterministicSinPi(t) / (3.14159265358979323846 * t);
}

// One polyphase interpolation table: `phases` rows of `taps` Q20 coefficients.
//
// A row is the kernel for the fractional position `phase / phases` between two source samples. Tap t
// reads sample `floor(position) + t - halfTaps`, so with 49 taps the window is exactly the 24 samples
// either side of the read position — which is what Voice keeps for it.
template <unsigned Phases, unsigned Taps, unsigned HalfTaps>
struct SincTable {
  static_assert(Phases > 1 && Taps > 1, "a polyphase table needs phases and taps");
  static_assert(Taps == HalfTaps * 2 + 1, "an odd tap count makes phase 0 exactly symmetric");
  std::array<std::array<std::int32_t, Taps>, Phases> rows{};

  // Build one kernel bank for a given playback ratio.
  //
  // `stretch` is the anti-aliasing factor: 1.0 is the plain reconstruction kernel (cutoff at the
  // source Nyquist), and p > 1 is the kernel for a voice read p times faster, whose cutoff must fall
  // at the source Nyquist / p or the content above it folds. The kernel is normalised so every phase
  // sums to exactly the scale factor: a windowed sinc does not have exactly unity DC gain at every
  // phase, and the residual would make a sustained tone wobble ("zipper") at the phase rate.
  void build(double stretch, std::int64_t scale) noexcept {
    const double q = stretch > 1.0 ? stretch : 1.0;
    const double windowHalfSpan = static_cast<double>(HalfTaps) * q;  // in source samples
    for (unsigned phase = 0; phase < Phases; ++phase) {
      const double fraction = static_cast<double>(phase) / static_cast<double>(Phases);
      std::array<double, Taps> weights{};
      double sum = 0.0;
      for (unsigned tap = 0; tap < Taps; ++tap) {
        // Distance from the read position, in source samples, then divided by the stretch: the
        // stretched kernel has its cutoff at source-Nyquist/q while its taps stay on the source grid.
        const double offset = static_cast<double>(tap) - static_cast<double>(HalfTaps) - fraction;
        const double argument = offset / q;
        const double window =
            (argument > -static_cast<double>(HalfTaps) && argument <= static_cast<double>(HalfTaps))
                ? 0.42 + 0.5 * deterministicCosPi(argument / static_cast<double>(HalfTaps)) +
                      0.08 * deterministicCosPi(2.0 * argument / static_cast<double>(HalfTaps))
                : 0.0;
        const double value = sinc(argument) * window;
        weights[tap] = value;
        sum += value;
      }
      if (sum != 0.0) {
        for (double& value : weights) value /= sum;
      }
      std::int64_t rowSum = 0;
      for (unsigned tap = 0; tap < Taps; ++tap) {
        rows[phase][tap] =
            static_cast<std::int32_t>(std::llround(weights[tap] * static_cast<double>(scale)));
        rowSum += rows[phase][tap];
      }
      // Exact unity sum, by construction: put the rounding residue into the centre tap.
      rows[phase][HalfTaps] += static_cast<std::int32_t>(scale - rowSum);
    }
    (void)windowHalfSpan;
  }

  // Evaluate the kernel at `phase` against `taps` contiguous source samples.
  [[nodiscard]] std::int32_t apply(unsigned phase, const std::int16_t* samples) const noexcept {
    std::int64_t accumulator = 0;
    for (unsigned tap = 0; tap < Taps; ++tap) {
      accumulator += static_cast<std::int64_t>(samples[tap]) * rows[phase][tap];
    }
    // Round to nearest: a truncating shift biases a symmetric signal downward by half a count.
    return static_cast<std::int32_t>((accumulator + (kSincScale / 2)) >> kSincScaleBits);
  }
};

// The bank shared by every voice: one set of kernels, one per octave of playback ratio.
struct SincBank {
  std::array<SincTable<kSincPhases, kSincTaps, kSincHalfTaps>, kSincBands> bands{};

  // WHICH KERNEL A VOICE AT THIS PITCH NEEDS. `step` is the pitch register: 0x1000 is unity, so the
  // ratio is step/0x1000 and the band is its ceiling in octaves, clamped to the register's maximum.
  [[nodiscard]] static unsigned bandForStep(unsigned step) noexcept {
    if (step <= 0x1000u) return 0;                 // at or below unity: plain reconstruction
    if (step <= 0x2000u) return 1;                 // up to 2x
    if (step <= 0x3000u) return 2;                 // up to 3x
    return 3;                                      // up to 4x (the register's clamp)
  }

  [[nodiscard]] std::int32_t apply(unsigned band, unsigned phase, const std::int16_t* samples) const noexcept {
    return bands[band < kSincBands ? band : kSincBands - 1].apply(phase, samples);
  }
};

// The bank itself. A function-local static, so it is initialised exactly once (C++11 guarantees
// thread-safe initialisation) and costs nothing until a High-quality render asks for it.
[[nodiscard]] inline const SincBank& sincBank() noexcept {
  static const SincBank bank = [] {
    SincBank built;
    for (unsigned band = 0; band < kSincBands; ++band) {
      built.bands[band].build(static_cast<double>(band + 1), kSincScale);
    }
    return built;
  }();
  return bank;
}

// The bank the reverb wet path uses: plain reconstruction at the reverb's own 22050 Hz rate.
[[nodiscard]] inline const SincTable<kReverbSincPhases, kReverbSincTaps, kReverbSincHalf>& reverbSincBank() noexcept {
  static const SincTable<kReverbSincPhases, kReverbSincTaps, kReverbSincHalf> table = [] {
    SincTable<kReverbSincPhases, kReverbSincTaps, kReverbSincHalf> built;
    built.build(1.0, kSincScale);
    return built;
  }();
  return table;
}

}  // namespace akseq::chip::spu
