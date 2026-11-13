// Akao Sequencer — the S-DSP's 4-point Gaussian interpolation kernel (docs/189 P3c-5).
//
// THE HARDWARE's RESAMPLER, NOT LINEAR INTERPOLATION. A voice that plays its BRR samples at a rate other than the
// S-DSP's 32 kHz is resampled with a 4-point Gaussian kernel whose coefficients come from the chip's 512-entry
// 12-bit table (see snes_gaussian_table.h for the table and its documented source). It is a SMOOTHING filter, not
// an interpolating spline: it does not pass through the sample points, and its DC gain is 1.
//
// THE LAW, verbatim from fullsnes ("4-Point Gaussian Interpolation"): interpolation is applied to the 4 most recent
// 15-bit BRR samples (new, old, older, oldest) with i = bits 4..11 of the pitch counter (0x00..0xFF):
//   out  = (gauss[0FFh-i] * oldest) SAR 10
//   out += (gauss[1FFh-i] * older)  SAR 10
//   out += (gauss[100h+i] * old)    SAR 10
//   out += (gauss[000h+i] * new)    SAR 10
//   out  = out SAR 1                    (16-bit result -> 15-bit sample)
// The per-term shifts are part of the hardware arithmetic: the products are truncated individually and the sum is
// shifted once. `interpolatePcm` performs exactly that integer arithmetic.
//
// WHAT THIS IS NOT YET: the engine steps this kernel on the HOST sample clock, with the phase taken from the
// fractional sample position; it does not yet reproduce the chip's 32 kHz per-voice sample pipeline (or its 12-bit
// counter's low bits). That is a named gap in docs/189, not a claim.

#ifndef AKSEQ_CHIP_SNES_GAUSSIAN_H
#define AKSEQ_CHIP_SNES_GAUSSIAN_H

#include <cstdint>

namespace akseq::chip::snes {

class SdspGaussian {
 public:
  // Bits 4..11 of the pitch counter: 256 interpolation phases.
  static constexpr int kPhaseCount = 256;

  // The documented coefficient, 0..511 (12-bit unsigned values, 0..1305).
  [[nodiscard]] static int table(int index) noexcept;

  // The exact hardware law for four 15-bit decoded samples, in the documented order oldest, older, old, newest, and
  // a phase i in 0..255 (bits 4..11 of the pitch counter). Returns the 15-bit sample the chip produces.
  [[nodiscard]] static std::int16_t interpolatePcm(int oldest, int older, int old, int newest, int phase) noexcept;

  // The same kernel for a caller that has samples as doubles: identical arithmetic, converted to a double.
  [[nodiscard]] static double interpolate(double oldest, double older, double old, double newest,
                                          double fraction) noexcept;
};

}  // namespace akseq::chip::snes

#endif  // AKSEQ_CHIP_SNES_GAUSSIAN_H
