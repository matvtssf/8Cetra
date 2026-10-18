// Akao Sequencer — the built-in OUTPUT drivers.
//
// v1 ships the FF7 writer (VERSION_1_0) plus the FF8 (VERSION_3_1) and FF9 (VERSION_3_2) writers added by
// the V3.x encoder round (docs/83 Sections 5-6). The FF7 writer is a genuine adapter of the existing,
// byte-exact encoder: it produces the sequence block the caller patches into its host image, which is what
// `edit::exportSong` already did internally. The V3 writers are pure data writers: they call
// `codec::akao::mapEffects` (the FF7-model -> V3.x effect map) and then `codec::akao::encodeV3Song` (the
// shared FF8/FF9 sequence + collection writer), and hand back bytes only. They never emit Square's driver
// binary: FF8's output is a per-song overlay for a MiniPSF whose `_lib` is `ff8.psflib`, and FF9's is the
// text tail the caller prefixes with the user's own 0xF0000-byte driver base (docs/83 Section 6).
//
// THE IDS ARE STABLE (docs/83 Section 2 rule 2) and are what the export dialog and the settings file
// persist: "ff7", "ff8", "ff9".
#include "akseq/driver/registry.h"

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_v3_encode.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace akseq::driver {
namespace {

// FF9's measured text geometry (docs/69 Section 2): the sequence block is at text 0xF0000 and the
// collection at text 0x110000, so the driver base the encoder needs is the first 0xF0000 text bytes.
constexpr std::size_t kFf9BaseTextBytes = 0xF0000;
// The measured FF8 song-collection SPU destination (docs/62 Section 6.1: 0x2B000 for all 86 songs) and
// FF9's measured default (docs/72 Section 1: 0x3100 in 106/108 documents).
constexpr std::uint32_t kFf8CollectionSpuDest = 0x2B000;
constexpr std::uint32_t kFf9CollectionSpuDest = 0x3100;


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

// The two checks both V3.x writers share. They are deliberately separate from `canEncode` so the
// failure diagnostic can name the missing piece instead of a generic refusal.
struct V3Readiness {
  bool ok = false;
  std::string reason;
};

V3Readiness v3Readiness(const OutputRequest& request) {
  if (request.sequence == nullptr) {
    return {false, "no sequence was supplied"};
  }
  if (request.sequence->driver != codec::akao::SourceDriver::Akao) {
    return {false,
            "the model carries non-AKAO source opcodes; convert the song before exporting it to a "
            "V3.x driver"};
  }
  if (request.bank == nullptr || request.bank->articulations.empty()) {
    return {false, "the target needs a sample bank, and the song has none"};
  }
  return {true, {}};
}

// Copy the effect-map accounting into the output contract the export dialog reads.
void fillReport(const codec::akao::EffectMapReport& mapped, OutputReport& report) {
  report.identity = mapped.identity;
  report.relocated = mapped.relocated;
  report.converted = mapped.converted;
  report.approximated = mapped.approximated;
  report.dropped = mapped.dropped;
  report.diagnostics.insert(report.diagnostics.end(), mapped.diagnostics.begin(),
                            mapped.diagnostics.end());
}

// =============================================================================
// FF8 (VERSION_3_1) — a per-song MiniPSF overlay, `_lib=ff8.psflib`
// =============================================================================
class Ff8OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff8"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V3_1;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::LowestPriority;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    if (!v3Readiness(request).ok) return false;
    if (request.bank->samples.empty()) return false;
    // The user's own flattened FF8 container (the psflib/applied base). The marker check is the same
    // structural predicate the FF8 input driver uses; the app never embeds or emits the driver.
    return !request.driverBase.empty() && codec::akao::looksLikeFf8Image(request.driverBase);
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    const V3Readiness readiness = v3Readiness(request);
    if (!readiness.ok) {
      result.report.diagnostics.push_back("FF8 output: " + readiness.reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = readiness.reason}};
    }
    if (!canEncode(request)) {
      const std::string reason =
          "FF8 output needs the user's flattened ff8.psflib as the driver base (the container that "
          "carries the V3.1 driver); none was supplied or it does not carry the FF8 boot patch";
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }

    codec::akao::V3EncodeOptions options;
    options.version = config::AkaoVersion::V3_1;
    options.form = codec::akao::V3Form::Ff8Overlay;
    options.sequenceId = request.sequence->id == 0 ? 1 : request.sequence->id;
    options.reverbType = request.sequence->reverbType == 0 ? 4 : request.sequence->reverbType;
    options.collectionId = options.sequenceId;  // docs/62 Section 3: the sample-set id is the id
    options.spuDest = kFf8CollectionSpuDest;
    options.startArt = 0;
    options.masterVolume = 127;
    options.trimTrailingZeroBlocks = true;

    codec::akao::MappedSequence mapped =
        codec::akao::mapEffects(*request.sequence, config::AkaoVersion::V3_1, request.bank);
    fillReport(mapped.report, result.report);

    auto encoded = codec::akao::encodeV3Song(mapped.sequence, *request.bank, options);
    if (!encoded.ok()) {
      result.report.diagnostics.push_back("FF8 output: " + encoded.error.detail);
      return {.value = std::move(result), .error = encoded.error};
    }
    result.form = OutputForm::Overlay;
    result.libraryName = "ff8.psflib";
    result.bytes = std::move(encoded.value.bytes);
    for (const std::string& line : encoded.value.diagnostics) {
      result.report.diagnostics.push_back(line);
    }
    result.report.diagnostics.push_back(
        "FF8 overlay: sequence block " + std::to_string(encoded.value.sequence.bytes.size()) +
            " byte(s), collection at overlay offset " +
            std::to_string(encoded.value.collectionOffset) + ", " +
            std::to_string(encoded.value.collection.arts) + " art(s), " +
            std::to_string(encoded.value.collection.sampleSize) + " sample byte(s); place it in a " +
            "MiniPSF with _lib=ff8.psflib");
    return {.value = std::move(result), .error = {}};
  }
};

// =============================================================================
// FF9 (VERSION_3_2) — a text tail the caller prefixes with the user's 0xF0000-byte base
// =============================================================================
class Ff9OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff9"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V3_2;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::LowestPriority;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    if (!v3Readiness(request).ok) return false;
    if (request.bank->samples.empty()) return false;
    // The prefix's own content cannot be validated structurally (it carries no magic; the two AKAO
    // structures live at text 0xF0000 and 0x110000, docs/69 Section 8), so the driver's job is to
    // require the right SPAN and let the caller validate the template it extracted it from.
    return request.driverBase.size() >= kFf9BaseTextBytes;
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    const V3Readiness readiness = v3Readiness(request);
    if (!readiness.ok) {
      result.report.diagnostics.push_back("FF9 output: " + readiness.reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = readiness.reason}};
    }
    if (!canEncode(request)) {
      const std::string reason =
          "FF9 output needs the user's own driver base: the first 0xF0000 text bytes of a flattened "
          "FF9 document (psfinfo --ff9-extract-base); the base supplied is " +
          std::to_string(request.driverBase.size()) + " byte(s)";
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }

    codec::akao::V3EncodeOptions options;
    options.version = config::AkaoVersion::V3_2;
    options.form = codec::akao::V3Form::Ff9TextTail;
    options.sequenceId = request.sequence->id == 0 ? 1 : request.sequence->id;
    options.reverbType = request.sequence->reverbType == 0 ? 4 : request.sequence->reverbType;
    options.collectionId = 0;
    options.spuDest = kFf9CollectionSpuDest;
    options.startArt = 0;
    options.masterVolume = 127;

    codec::akao::MappedSequence mapped =
        codec::akao::mapEffects(*request.sequence, config::AkaoVersion::V3_2, request.bank);
    fillReport(mapped.report, result.report);

    auto encoded = codec::akao::encodeV3Song(mapped.sequence, *request.bank, options);
    if (!encoded.ok()) {
      result.report.diagnostics.push_back("FF9 output: " + encoded.error.detail);
      return {.value = std::move(result), .error = encoded.error};
    }
    result.form = OutputForm::TextImage;
    result.bytes = std::move(encoded.value.bytes);
    for (const std::string& line : encoded.value.diagnostics) {
      result.report.diagnostics.push_back(line);
    }
    result.report.diagnostics.push_back(
        "FF9 text tail: " + std::to_string(result.bytes.size()) +
            " byte(s); the caller prepends the first " + std::to_string(kFf9BaseTextBytes) +
            " byte(s) of the driver base and wraps the PSF header; " +
            std::to_string(encoded.value.collection.arts) + " art(s), " +
            std::to_string(encoded.value.collection.sampleSize) + " sample byte(s)");
    return {.value = std::move(result), .error = {}};
  }
};

const Ff7OutputDriver kFf7Output;
const Ff8OutputDriver kFf8Output;
const Ff9OutputDriver kFf9Output;

}  // namespace

std::span<const OutputDriver* const> builtinOutputDrivers() noexcept {
  static const OutputDriver* const kOutputs[] = {&kFf7Output, &kFf8Output, &kFf9Output};
  return kOutputs;
}

}  // namespace akseq::driver
