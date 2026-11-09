// Akao Sequencer — N64 MML sequence walker (implementation).
//
// STATUS: SCAFFOLD (N1 in flight, docs/168 §168.4). The contract is `mml_seq.h`; the walk law is restated in
// that header's top comment and in docs/167 §167.2.3. This stub returns a named refusal so callers can be
// wired and tested before the walker lands — it never fabricates a decoded value.

#include "akseq/codec/n64/mml_seq.h"

namespace akseq::codec::n64 {

Result<MmlSequence> decodeMmlSequence(std::span<const std::uint8_t> stream, MmlAbiId abi,
                                      const MmlDecodeOptions& options, MmlDecodeStats* stats) {
  if (stats != nullptr) *stats = MmlDecodeStats{};
  Result<MmlSequence> result;
  result.error.code = Code::UnsupportedValue;
  result.error.detail = "N64 MML decoder is not implemented yet (docs/168 N1)";
  result.error.offset = 0;
  (void)stream;
  (void)abi;
  (void)options;
  return result;
}

}  // namespace akseq::codec::n64
