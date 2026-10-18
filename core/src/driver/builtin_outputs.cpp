// Akao Sequencer — the built-in OUTPUT drivers.
//
// v1 ships the FF7 writer (VERSION_1_0) and the FF8/FF9 writers are added by the encoder round; the
// interface exists first so every consumer can be written against it (docs/83). The FF7 writer is a
// genuine adapter of the existing, byte-exact encoder: it produces the sequence block the caller patches
// into its host image, which is what `edit::exportSong` already did internally.
#include "akseq/driver/registry.h"

#include "akseq/codec/akao/akao_encode.h"

namespace akseq::driver {
namespace {

class Ff7OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff7"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V1_0;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return false; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    // The FF7 writer speaks the FF7 model: AKAO opcodes only. A NES-source model carries source bytes
    // (`Sequence::driver == Nes`) and has to be converted first (docs/39); refusing is the honest answer.
    return request.sequence != nullptr &&
           request.sequence->driver == codec::akao::SourceDriver::Akao;
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    if (!canEncode(request)) {
      result.report.diagnostics.emplace_back(
          "FF7 output: the model carries non-AKAO source opcodes; convert the song first");
      return {.value = std::move(result), .error = {.code = base::Code::UnsupportedValue,
                                                    .detail = "non-AKAO source opcodes"}};
    }
    auto encoded = codec::akao::encode(*request.sequence);
    if (!encoded.ok()) {
      result.report.diagnostics.emplace_back("FF7 output: encode failed: " + encoded.error.detail);
      return {.value = std::move(result), .error = encoded.error};
    }
    result.form = OutputForm::SequenceBlock;
    result.bytes = std::move(encoded.value);
    // The FF7 target's vocabulary IS the model's vocabulary, so every event is an identity write.
    for (const auto& track : request.sequence->tracks) result.report.identity += static_cast<int>(track.events.size());
    return {.value = std::move(result), .error = {}};
  }
};

const Ff7OutputDriver kFf7Output;

}  // namespace

std::span<const OutputDriver* const> builtinOutputDrivers() noexcept {
  static const OutputDriver* const kOutputs[] = {&kFf7Output};
  return kOutputs;
}

}  // namespace akseq::driver
