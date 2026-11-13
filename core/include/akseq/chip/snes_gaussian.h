// Akao Sequencer — the S-DSP's 4-point Gaussian interpolation kernel (docs/189 P3c-5).
//
// THE HARDWARE's RESAMPLER, NOT LINEAR INTERPOLATION. A voice that plays its BRR samples at a rate other than the
// S-DSP's 32 kHz is resampled with a 4-point Gaussian kernel whose coefficients come from the chip's 512-entry
// 12-bit table (see snes_gaussian_table.h for the table and its documented source). It is a SMOOTHING filter, not
// an interpolating spline: it does not pass through the sample points, and its DC gain is exactly 1 (the four
// weights sum to 2048, hence the >>11).
//
// THE KERNEL SHAPE, as this project pins it (test_sdsp_gaussian.cpp): with phase p in 0..255 and the four decoded
// samples y0..y3 = [i-1, i, i+1, i+2], the four table lanes are (table[255-p], table[511-p], table[256+p],
// table[p]) applied to y0..y3 and summed >>11. That assignment is SYMMETRIC under p <-> 255-p (with the sample
// order reversed), peaks on y1 at p=0 and on y2 at p=255, and preserves DC: the properties are asserted, and the
// table's own values are checked against the samples the documentation page prints (0, 58, 370, 374, 969, 1305).
//
// WHAT THIS IS NOT YET: the engine steps this kernel on the HOST sample clock (the S-DSP counter's 12-bit phase is
// approximated by the fractional position), and it does not yet implement the chip's per-voice sample pipeline
// (the hardware interpolates its last four fetched samples at the 32 kHz voice clock). Those are named gaps in
// docs/189, not claims.

#ifndef AKSEQ_CHIP_SNES_GAUSSIAN_H
#define AKSEQ_CHIP_SNES_GAUSSIAN_H

#include <cstdint>

namespace akseq::chip::snes {

class SdspGaussian {
 public:
  // The chip's phase counter gives 256 interpolation phases (bits 4..11 of the pitch counter).
  static constexpr int kPhaseCount = 256;

  // The documented coefficient, 0..511 (12-bit unsigned values, 0..1305).
  [[nodiscard]] static int table(int index) noexcept;

  // One interpolated SAMPLE from four signed 16-bit decoded samples, phase 0..255. Returns a signed 16-bit value
  // clamped to the hardware's output range.
  [[nodiscard]] static std::int16_t interpolatePcm(int y0, int y1, int y2, int y3, int phase) noexcept;

  // The same kernel for the engine's double-precision pipeline: `fraction` is the fractional sample position in
  // [0, 1), converted to the phase p = round(fraction * 256) clamped to 0..255.
  [[nodiscard]] static double interpolate(double y0, double y1, double y2, double y3, double fraction) noexcept;
};

}  // namespace akseq::chip::snes

#endif  // AKSEQ_CHIP_SNES_GAUSSIAN_H
