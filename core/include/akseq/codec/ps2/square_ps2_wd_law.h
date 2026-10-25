// Shared Square-PS2 WD/output laws (docs/123 §123.3/§123.5), used by BOTH the import
// (square_ps2_import.cpp) and the P4 output encoder (square_ps2_export.cpp) so the two
// sides of every conversion are one definition apart.
//
// The laws and their evidence tags are docs/123's; this header only holds the formulas.

#pragma once

#include "akseq/chip/spu_adsr.h"

#include <cmath>
#include <cstdint>

namespace akseq::codec::ps2 {

// WD finetune (VGMTrans WD.cpp formula; see the import's TODO about the exact table):
// cents = ceil((tbl[idx] - 0x10000) * 0.025766555011594949755217727389848 - 50). The
// linear approximation tbl[i] = 0x10000 + round(i * 14.136) reproduces the measured
// idx-136 -> 0-cents anchor.
inline double finetuneCents(std::uint8_t idx) {
  const double tableValue = 65536.0 + std::round(static_cast<double>(idx) * 14.136);
  return std::ceil((tableValue - 65536.0) * 0.025766555011594949755217727389848 - 50.0);
}

// The nearest finetune index for a cent offset — the export's inverse of finetuneCents.
inline std::uint8_t finetuneIndexFor(double cents) {
  int best = 0;
  double bestErr = 1e300;
  for (int i = 0; i <= 249; ++i) {
    const double err = std::fabs(finetuneCents(static_cast<std::uint8_t>(i)) - cents);
    if (err < bestErr) {
      bestErr = err;
      best = i;
    }
  }
  return static_cast<std::uint8_t>(best);
}

// The unity-key law: unity = (0x3A - byte) mod 256; the export's inverse is byte =
// (0x3A - unity) mod 256 (same subtraction, same modulus).
inline int unityKeyFor(std::uint8_t unityByte) { return (0x3A - static_cast<int>(unityByte)) & 0xFF; }
inline std::uint8_t unityByteFor(int unityKey) {
  return static_cast<std::uint8_t>((0x3A - unityKey) & 0xFF);
}

// ADSR1/ADSR2 reconstruction — the exact inverse of chip::spu::EnvelopeRegister::fromRegister
// (core/src/chip/spu_adsr.cpp), bit for bit, so a region written by the exporter decodes to the
// articulation's own register on re-import.
inline std::uint16_t packAdsR1(const chip::spu::EnvelopeRegister& r) {
  return static_cast<std::uint16_t>((r.attackExponential ? 0x8000u : 0u) |
                                    ((r.attackShift & 0x1Fu) << 10) |
                                    ((r.attackStep & 0x03u) << 8) |
                                    ((r.decayShift & 0x0Fu) << 4) | (r.sustainLevel & 0x0Fu));
}
inline std::uint16_t packAdsR2(const chip::spu::EnvelopeRegister& r) {
  return static_cast<std::uint16_t>((r.sustainExponential ? 0x8000u : 0u) |
                                    (r.sustainDecreasing ? 0x4000u : 0u) |
                                    ((r.sustainShift & 0x1Fu) << 8) | ((r.sustainStep & 0x03u) << 6) |
                                    (r.releaseExponential ? 0x0020u : 0u) | (r.releaseShift & 0x1Fu));
}

// THE PITCH-BEND LAW (docs/123 §123.3/§123.4, pinned by the P3 measurement): the driver stores
// value = b0 + (b1 << 7) - 0x2000 and applies a1 = (value * sensitivity) >> 5; 0x13E4 turns a1
// into 2^(a1/3072), i.e. a1/16 sixteenths of a semitone. So the model's total sixteenth-of-a-
// semitone offset is a1 / 16, and the EXACT inverse is value = total16 * 512 / sensitivity.
// (The old 0.001888 slope was a low fit to the oracle rows and made the ffx->PSF2->ffx bend
// round trip drift: 750 re-imported 0xA4 events against the source's 400.)

}  // namespace akseq::codec::ps2
