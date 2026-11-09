// Akao Sequencer — N64 VADPCM decoder (implementation).
//
// STATUS: SCAFFOLD (N2 in flight, docs/168 §168.5). The byte-exact law is docs/166 §8.2-§8.6 (transcribed
// from the decomp's CC0 reference decoder); the acceptance vectors are docs/166 §8.6 A-D. This stub returns
// a named refusal so the bank builder and tests can be wired before the decoder lands.

#include "akseq/codec/n64/vadpcm.h"

namespace akseq::codec::n64 {

std::size_t VadpcmBook::expectedCoefficients() const noexcept {
  if (order <= 0 || predictors <= 0) return 0;
  return static_cast<std::size_t>(8) * static_cast<std::size_t>(order) *
         static_cast<std::size_t>(predictors);
}

bool VadpcmBook::valid() const noexcept {
  return order > 0 && predictors > 0 && coefficients.size() == expectedCoefficients();
}

Result<VadpcmPcm> decodeVadpcm(std::span<const std::uint8_t> bytes, const VadpcmBook& book,
                               const VadpcmLoop* loop, const VadpcmDecodeOptions& options) {
  Result<VadpcmPcm> result;
  result.error.code = Code::UnsupportedValue;
  result.error.detail = "N64 VADPCM decoder is not implemented yet (docs/168 N2)";
  result.error.offset = 0;
  (void)bytes;
  (void)book;
  (void)loop;
  (void)options;
  return result;
}

}  // namespace akseq::codec::n64
