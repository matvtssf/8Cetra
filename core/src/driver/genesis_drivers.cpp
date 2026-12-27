#include "akseq/driver/genesis_drivers.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/genesis_export.h"
#include "akseq/driver/driver.h"
#include "akseq/hub/document.h"
#include "akseq/play/hub_schedule.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace akseq::driver {
namespace {

namespace genesis = akseq::codec::genesis;

class GenesisInputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "genesis"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::Genesis;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::ModuleFile; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    if (bytes.kind != InputKind::ModuleFile || bytes.image.size() < 2) return false;
    if (bytes.image.size() >= 4 && bytes.image[0] == 'V' && bytes.image[1] == 'g' &&
        bytes.image[2] == 'm' && bytes.image[3] == ' ') {
      return true;
    }
    return bytes.image[0] == 0x1F && bytes.image[1] == 0x8B;  // .vgz; read() validates the stream
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    if (bytes.kind != InputKind::ModuleFile) {
      return {.value = {},
              .error = {base::Code::UnsupportedValue,
                        "the genesis input driver reads a standalone VGM/VGZ file"}};
    }
    genesis::GenesisImportOptions importOptions;
    importOptions.maxSeconds = options.maxSeconds;
    auto imported = genesis::importGenesisVgm(bytes.image, importOptions);
    if (!imported.ok()) return imported;
    if (imported.value.sourceDriverId.empty()) imported.value.sourceDriverId = std::string(id());
    return imported;
  }
};

// The VGM/VGZ writer is the target's own format; its codec is declared with
// the other genesis codecs and wired in this adapter so the three catalogue
// targets (genesis, segacd, genesis32x) share one encoder.
class GenesisOutputDriver final : public OutputDriver {
 public:
  explicit GenesisOutputDriver(std::string_view id) : id_(id) {}

  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::Genesis;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return false; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return request.sequence != nullptr && request.bank != nullptr;
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    result.form = OutputForm::ModuleFile;
    if (!canEncode(request)) {
      return {.value = std::move(result),
              .error = {base::Code::UnsupportedValue,
                        "the Genesis VGM writer needs a sequence and the song's voice bank"}};
    }
    akseq::play::HubSchedule plan;
    if (request.hub != nullptr && !request.hub->tracks.empty()) {
      plan = akseq::play::scheduleFromHub(*request.hub);
    } else {
      akseq::hub::DocumentProjectionOptions projectionOptions;
      projectionOptions.sourceDriver = request.sourceDriverId.empty() ? std::string(id())
                                                                       : request.sourceDriverId;
      auto projection = akseq::hub::projectDocument(*request.sequence, request.bank, projectionOptions);
      if (!projection.projected) {
        return {.value = std::move(result),
                .error = {base::Code::NoSequence,
                          "the Genesis writer could not project the sequence: " + projection.reason}};
      }
      plan = akseq::play::scheduleFromHub(projection.score);
    }
    akseq::codec::genesis::GenesisExportOptions options;
    options.title = request.title;
    auto exported = akseq::codec::genesis::exportGenesisVgm(
        plan, *request.bank, request.instrumentModel, options);
    if (!exported.ok()) return {.value = std::move(result), .error = exported.error};
    result.bytes = std::move(exported.value.bytes);
    result.report.identity = exported.value.fmNotes + exported.value.psgNotes;
    result.report.dropped = exported.value.skippedNotes;
    result.report.diagnostics = std::move(exported.value.diagnostics);
    return {.value = std::move(result), .error = {}};
  }

 private:
  std::string_view id_;
};

const GenesisInputDriver kGenesisInput;
const std::array<GenesisOutputDriver, 3> kGenesisOutputs{{
    GenesisOutputDriver("genesis"),
    GenesisOutputDriver("segacd"),
    GenesisOutputDriver("genesis32x"),
}};

}  // namespace

const InputDriver* builtinGenesisInputDriver() noexcept { return &kGenesisInput; }
const OutputDriver* builtinGenesisOutputDriver(std::size_t index) noexcept {
  return index < kGenesisOutputs.size() ? &kGenesisOutputs[index] : nullptr;
}

}  // namespace akseq::driver
